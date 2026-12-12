#include "connector_discovery_dev.h"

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

namespace agent {
namespace discovery {
namespace {

constexpr char kPath[] = "/data/conn_reg.txt";

// The job's own registry (pump and step task only, never both at once: see the header).
nimbus::orch::ConnectorRegistry s_reg;
nimbus::orch::DiscoveryJob s_job(s_reg);
bool s_loaded = false;
std::string s_lastDump;   // what the file holds ("" unknown)

// Raised by any task, applied by the pump or the step task.
std::atomic<bool> s_wantSweep{false};
std::atomic<bool> s_wantReset{false};

// The published copy the web task reads (a short mutex, never held across I/O).
nimbus::orch::ConnectorRegistry s_view;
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
  ViewLock lk;
  s_view = s_reg;
}

void persist() {
  const std::string dump = nimbus::orch::dumpRegistry(s_reg);
  if (dump == s_lastDump) return;
  if (writeFileAtomic(kPath, dump, "connector registry")) s_lastDump = dump;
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
  if (nimbus::orch::loadRegistry(text, keyTag(), s_reg)) {
    s_lastDump = text;
    s_job.resume();   // a sweep a restart cut short goes on where it stood
    alogf("discovery: registry restored (%u connectors, %u accounts)", (unsigned)s_reg.connectors.size(),
          (unsigned)s_reg.accountCount());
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
    s_view = nimbus::orch::ConnectorRegistry();   // the old key's connectors leave the page now
  }
  if (store::hasMistralKey()) s_wantSweep = true;
}

bool applyFlags() {
  loadOnce();
  bool changed = false;
  if (s_wantReset.exchange(false)) {
    changed = true;
    s_job.abandon();
    s_reg = nimbus::orch::ConnectorRegistry();
    s_reg.keyTag = keyTag();
    s_lastDump.clear();
    if (flashMounted()) LittleFS.remove(kPath);
    publish();
  }
  if (s_wantSweep.exchange(false) && store::hasMistralKey()) {
    changed = true;
    s_reg.keyTag = keyTag();
    s_job.start();
    publish();
  }
  return changed;
}

bool active() { return s_job.running(); }

bool nextPath(std::string& path) { return s_job.next(path); }

void beginAnswer() { s_job.begin(); }

void feed(const char* p, size_t n) { s_job.feed(p, n); }

bool finishAnswer(int status, bool complete, uint32_t keyGeneration) {
  using Step = nimbus::orch::DiscoveryJob::Step;
  const Step step = s_job.finish(status, complete, epochNow());
  if (s_wantReset.load() || keyGeneration != connectors::mistralProbeGeneration()) {
    (void)applyFlags();   // the key changed during the request: its answer is dropped
    return active();
  }
  if (step == Step::Stopped) alogf("discovery: sweep stopped (%s)", s_reg.stopped.c_str());
  if (step == Step::Done) {
    alogf("discovery: sweep done (%u connectors, %u with accounts, %u accounts)",
          (unsigned)s_reg.connectors.size(), (unsigned)s_reg.connectedCount(), (unsigned)s_reg.accountCount());
  }
  if (step != Step::Retry) {
    persist();
    publish();
    // The hand-entered Mistral cards tick from what the sweep found (it replaces the single
    // /v1/connectors probe); never mid-list, when only a partial page is known.
    if (s_reg.phase != nimbus::orch::SweepPhase::List && !s_reg.connectors.empty()) {
      nimbus::orch::MistralWorkspace ws;
      nimbus::orch::workspaceFromRegistry(s_reg, ws);
      connectors::noteMistralWorkspace(ws, keyGeneration);
    }
  }
  return active();
}

std::string json(bool checking) {
  ViewLock lk;
  return nimbus::orch::registryJson(s_view, checking);
}

void counts(size_t& connected, size_t& accounts, bool& known) {
  ViewLock lk;
  connected = s_view.connectedCount();
  accounts = s_view.accountCount();
  known = s_view.refreshed != 0 || !s_view.connectors.empty();
}

}  // namespace discovery
}  // namespace agent
