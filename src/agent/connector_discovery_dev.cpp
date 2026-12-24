#include "connector_discovery_dev.h"

// Lane E2-C1: engine 2 only (an engine-1 image keeps the CUM-537 single probe, unchanged).
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2

#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <time.h>

#include <atomic>

#include "../sys/agent_log.h"
#include "connectors.h"   // noteMistralWorkspace: the hand-entered cards tick from the registry
#include "fs_atomic.h"
#include "nimbus/orch/connector_discovery.h"
#include "nimbus/orch/connectors_wire.h"   // mistralKeyTag, MistralWorkspace
#include "store.h"
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope

#include <functional>   // std::hash

namespace agent {
namespace discovery {
namespace {

constexpr char kPath[] = "/data/conn_reg.txt";

// The job and its registry (pump and step task only, never both at once: see the header). Every
// block of them is made under PsramFirstScope (the verify task's run, and applyFlags here), so
// the registry lives in PSRAM, not in the internal SRAM turns need.
// Made on first use (no static RAM held by a device that never sees a Mistral key).
struct State {
  nimbus::orch::ConnectorRegistry reg;
  nimbus::orch::DiscoveryJob job{reg};
  agent::plain::DiscoveryExtras extras;   // lane E2-C2: whoami at a sweep's start, the page's checks
  bool extraCur = false;                  // the request in flight is an extra one
};
State* s_st = nullptr;
State& st() {
  if (!s_st) s_st = new State();
  return *s_st;
}
bool s_loaded = false;
size_t s_lastHash = 0;   // of what the file holds (0 unknown)

// Raised by any task, applied by the pump or the step task.
std::atomic<bool> s_wantSweep{false};
std::atomic<bool> s_wantReset{false};
std::atomic<bool> s_wantPass{false};
std::atomic<uint8_t> s_wantShare{0};   // lane E2-C2: the page's switch, 1 on, 2 off (applied by the pump)   // lane E2-C2: a check was queued: the pump runs a pass

// Lane E2-C2: the registry's own mutex. The step task and the pump hold it while they change the registry (one
// chunk's parse, a finish, a flag); the turn task (connector_call's marks and states) and the web task (the
// switch) take it for a copy or one small change. Never held across a network read.
StaticSemaphore_t s_regMuxBuf;
SemaphoreHandle_t s_regMux = xSemaphoreCreateRecursiveMutexStatic(&s_regMuxBuf);
struct RegLock {
  RegLock() { xSemaphoreTakeRecursive(s_regMux, portMAX_DELAY); }
  ~RegLock() { xSemaphoreGiveRecursive(s_regMux); }
  RegLock(const RegLock&) = delete;
  RegLock& operator=(const RegLock&) = delete;
};
// The last finished sweep's registry, the line's only source (published with the view, under its lock).
nimbus::orch::ConnectorRegistry* s_finished = nullptr;

// The published copy the web task reads (a short mutex, never held across I/O): the route's JSON.
std::string s_viewJson;
StaticSemaphore_t s_viewMuxBuf;
SemaphoreHandle_t s_viewMux = xSemaphoreCreateMutexStatic(&s_viewMuxBuf);
struct ViewLock {
  ViewLock() { xSemaphoreTake(s_viewMux, portMAX_DELAY); }
  ~ViewLock() { xSemaphoreGive(s_viewMux); }
  ViewLock(const ViewLock&) = delete;
  ViewLock& operator=(const ViewLock&) = delete;
};

std::string keyTag() { return nimbus::orch::mistralKeyTag(store::mistralKey().c_str()); }

uint64_t epochNow() {
  const time_t t = time(nullptr);
  return t > 1600000000 ? (uint64_t)t : 1;   // 1: refreshed, before the clock was set
}

void publish() {
  std::string j = nimbus::orch::registryJson(st().reg, false);   // built outside the lock
  // Lane E2-C2: a registry at rest (no sweep running) is the line's new source; a running sweep keeps the last.
  nimbus::orch::ConnectorRegistry* fin = nullptr;
  if (st().reg.phase == nimbus::orch::SweepPhase::Idle) fin = new nimbus::orch::ConnectorRegistry(st().reg);
  ViewLock lk;
  s_viewJson.swap(j);
  if (fin) {
    delete s_finished;
    s_finished = fin;
  }
}

void persist() {
  const std::string dump = nimbus::orch::registryJson(st().reg, true);
  const size_t h = std::hash<std::string>{}(dump);
  if (h == s_lastHash) return;   // unchanged: no flash write
  if (writeFileAtomic(kPath, dump, "connector registry")) s_lastHash = h;
}

void loadOnce() {
  if (s_loaded || !flashMounted()) return;
  s_loaded = true;
  std::string text;
  File f = LittleFS.open(kPath, FILE_READ);
  if (f) {
    if (f.size() <= nimbus::orch::kRegistryMaxBytes) {
      String s = f.readString();
      text.assign(s.c_str(), s.length());
    }
    f.close();
  }
  if (nimbus::orch::loadRegistry(text, keyTag(), st().reg)) {
    s_lastHash = std::hash<std::string>{}(text);
    if (st().reg.refreshed) {   // ruling 158 A6: a refresh a restart cut short: the last finished one serves on
      nimbus::orch::ConnectorRegistry* fin = new nimbus::orch::ConnectorRegistry(st().reg);
      ViewLock lk;
      delete s_finished;
      s_finished = fin;
    }
    st().job.resume();   // a sweep a restart cut short goes on where it stood
    alogf("discovery: registry restored (%u connectors, %u accounts)", (unsigned)st().reg.connectors.size(),
          (unsigned)st().reg.accountCount());
  } else if (!text.empty()) {
    LittleFS.remove(kPath);   // another key's, or unreadable: never shown
    alog("discovery: stored registry dropped (other key or unreadable)");
  }
  publish();
}

}  // namespace

bool requestSweep() {
  if (!store::hasMistralKey()) return false;
  s_wantSweep = true;
  return true;
}

void onKeyChanged() {
  s_wantReset = true;
  {
    ViewLock lk;
    s_viewJson.clear();   // the old key's connectors leave the page now
  }
  if (store::hasMistralKey()) s_wantSweep = true;
}

// Lane E2-C2: the page's switch, on the key's own registry only, persisted and published.
void applyShare() {
  uint8_t share = s_wantShare.load();
  if (!share) return;
  if (s_st && store::hasMistralKey() && st().reg.keyTag == keyTag()) {
    st().reg.shareOtherHeads = share == 1;
    persist();
    publish();
  }
  s_wantShare.compare_exchange_strong(share, 0);   // E2-FBK1: json() says the wish until the view does; a newer one stays
}

bool applyFlags() {
  if ((s_loaded || !flashMounted()) && !s_wantReset.load() && !s_wantSweep.load() && !s_wantPass.load() &&
      !s_wantShare.load())
    return false;   // most passes
  const PsramFirstScope psramFirst;
  RegLock rl;   // the registry's small blocks go to PSRAM (see st().reg)
  loadOnce();
  bool changed = false;
  if (s_wantReset.exchange(false)) {
    changed = true;
    st().job.abandon();
    st().reg = nimbus::orch::ConnectorRegistry();
    st().reg.keyTag = keyTag();
    s_lastHash = 0;
    if (flashMounted()) LittleFS.remove(kPath);
    {
      ViewLock lk;   // lane E2-C2: the old key's connectors leave the line too (the switch goes with them)
      delete s_finished;
      s_finished = nullptr;
    }
    publish();
  }
  if (s_wantSweep.exchange(false) && store::hasMistralKey()) {
    changed = true;
    st().reg.keyTag = keyTag();
    st().job.start();
    st().extras.sweepStarted();   // lane E2-C2: the key's organization and workspace first
    publish();
  }
  if (s_wantPass.exchange(false)) changed = true;
  applyShare();
  return changed;
}

bool active() {
  RegLock rl;
  return s_st && (st().job.running() || st().extras.pending());
}

bool nextRequest(agent::plain::ConnectorRequest& q) {
  RegLock rl;
  if (!s_st) return false;
  st().extraCur = st().extras.next(st().reg, q);   // `q` comes as made: the sweep's GET bounds
  if (st().extraCur) return true;
  q.method = "GET";
  return st().job.next(q.path);
}

bool requestCheck(const std::string& connector, const std::string& cred) {
  bool queued = false;
  {
    RegLock rl;
    queued = s_st && st().extras.askCheck(st().reg, connector, cred);
    if (queued) publish();   // the page reads the account's checking flag (no file is touched)
  }
  if (queued) s_wantPass = true;
  return queued;
}

bool nextPath(std::string& path) {
  RegLock rl;
  return s_st && st().job.next(path);
}

void beginAnswer() {
  RegLock rl;
  if (st().extraCur) st().extras.begin();
  else st().job.begin();
}

void feed(const char* p, size_t n) {
  RegLock rl;
  if (st().extraCur) st().extras.feed(p, n);
  else st().job.feed(p, n);
}

static bool s_taken = false;
bool answerTaken() { return s_taken; }

bool finishAnswer(int status, bool complete, uint32_t keyGeneration) {
  using Step = nimbus::orch::DiscoveryJob::Step;
  RegLock rl;
  if (st().extraCur) {   // lane E2-C2: whoami or a check; a yielded one is asked again
    st().extraCur = false;
    if (status == nimbus::orch::kYielded) return active();
    st().extras.finish(status, complete, st().reg);
    s_taken = true;   // an extra request is asked once a press (or once a sweep): never a retry on the fast clock
    if (s_wantReset.load() || keyGeneration != connectors::mistralProbeGeneration()) {
      (void)applyFlags();
      return active();
    }
    alogf("discovery: extra request -> %d", status);   // the status only, never a name or a text
    persist();
    publish();
    return active();
  }
  const Step step = st().job.finish(status, complete, epochNow());
  s_taken = step != Step::Retry && step != Step::Stopped;
  if (s_wantReset.load() || keyGeneration != connectors::mistralProbeGeneration()) {
    (void)applyFlags();   // the key changed during the request: its answer is dropped
    return active();
  }
  if (step == Step::Stopped) alogf("discovery: sweep stopped (%s)", st().reg.stopped.c_str());
  if (step == Step::Done) {
    alogf("discovery: sweep done (%u connectors, %u with accounts, %u accounts)",
          (unsigned)st().reg.connectors.size(), (unsigned)st().reg.connectedCount(), (unsigned)st().reg.accountCount());
  }
  if (step != Step::Retry) {
    persist();
    publish();
    // The hand-entered Mistral cards tick from what the sweep found (it replaces the single
    // /v1/connectors probe); never mid-list, when only a partial page is known.
    // Once a list has landed (an empty one is an answer too).
    if (st().reg.phase != nimbus::orch::SweepPhase::List && (st().reg.refreshed || !st().reg.connectors.empty())) {
      nimbus::orch::MistralWorkspace ws;
      nimbus::orch::workspaceFromRegistry(st().reg, ws);
      connectors::noteMistralWorkspace(ws, keyGeneration);
    }
  }
  return active();
}

std::string json() {
  ViewLock lk;
  return s_viewJson.empty() ? std::string("null") : nimbus::orch::shareAsWished(s_viewJson, s_wantShare.load());
}

bool snapshot(nimbus::orch::ConnectorRegistry& out) {
  if (applyFlags()) s_wantPass = true;   // loads the file once; a raised key change empties it first. The pump asks the pass (E2-FBK1)
  if (!store::hasMistralKey()) return false;
  const std::string tag = keyTag();
  RegLock rl;
  if (!s_st || st().reg.keyTag != tag) return false;
  out = st().reg;
  return true;
}

void update(const std::function<void(nimbus::orch::ConnectorRegistry&)>& fn) {
  const PsramFirstScope psramFirst;
  RegLock rl;
  if (!s_st) return;
  fn(st().reg);
  persist();
  publish();
}

agent::plain::ConnectorFacts facts(std::vector<agent::plain::HandCard> cards) {
  if (applyFlags()) s_wantPass = true;   // as in snapshot
  const std::string tag = store::hasMistralKey() ? keyTag() : std::string();
  nimbus::orch::ConnectorRegistry cur;
  {
    RegLock rl;
    if (s_st) {
      cur.keyTag = st().reg.keyTag;
      cur.phase = st().reg.phase;
      cur.stopped = st().reg.stopped;
    }
  }
  ViewLock lk;   // the finished copy is read under the view's lock (publish replaces it there)
  const agent::plain::FoundState state = agent::plain::foundState(cur, s_finished, tag);
  return agent::plain::connectorFacts(s_finished, state, std::move(cards));
}

bool keyNames(std::string& org, std::string& ws, bool& accepted) {
  org.clear();
  ws.clear();
  accepted = false;
  if (!store::hasMistralKey()) return false;
  const std::string tag = keyTag();
  RegLock rl;   // no file is touched: a copy of two short fields (any task, the web task included)
  if (!s_st || st().reg.keyTag != tag) return false;
  org = st().reg.orgName;
  ws = st().reg.workspaceName;
  accepted = st().reg.accepted;   // lane E2-Z79
  return !org.empty() || !ws.empty();
}

bool shareOtherHeads() {
  if (const uint8_t wish = s_wantShare.load()) return wish == 1;   // E2-FBK1: what the page says holds
  RegLock rl;
  return s_st && st().reg.shareOtherHeads;
}

void setShareOtherHeads(bool on) { s_wantShare = on ? 1 : 2; }

bool waiting() { return s_wantSweep.load() || s_wantPass.load(); }

}  // namespace discovery
}  // namespace agent

#endif   // NIMBUS_ENGINE == 2
