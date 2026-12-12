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
  ViewLock lk;
  s_viewJson.swap(j);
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

bool applyFlags() {
  if ((s_loaded || !flashMounted()) && !s_wantReset.load() && !s_wantSweep.load()) return false;   // most passes
  const PsramFirstScope psramFirst;   // the registry's small blocks go to PSRAM (see st().reg)
  loadOnce();
  bool changed = false;
  if (s_wantReset.exchange(false)) {
    changed = true;
    st().job.abandon();
    st().reg = nimbus::orch::ConnectorRegistry();
    st().reg.keyTag = keyTag();
    s_lastHash = 0;
    if (flashMounted()) LittleFS.remove(kPath);
    publish();
  }
  if (s_wantSweep.exchange(false) && store::hasMistralKey()) {
    changed = true;
    st().reg.keyTag = keyTag();
    st().job.start();
    publish();
  }
  return changed;
}

bool active() { return s_st && st().job.running(); }

bool nextPath(std::string& path) { return s_st && st().job.next(path); }

void beginAnswer() { st().job.begin(); }

void feed(const char* p, size_t n) { st().job.feed(p, n); }

static bool s_taken = false;
bool answerTaken() { return s_taken; }

bool finishAnswer(int status, bool complete, uint32_t keyGeneration) {
  using Step = nimbus::orch::DiscoveryJob::Step;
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
  return s_viewJson.empty() ? std::string("null") : s_viewJson;
}

}  // namespace discovery
}  // namespace agent

#endif   // NIMBUS_ENGINE == 2
