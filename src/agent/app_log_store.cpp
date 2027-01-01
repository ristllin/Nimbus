// app_log_store.cpp - the device's record of connected apps' tools (app_log_store.h).
#include "app_log_store.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "app_log_store.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include <time.h>

#include <mutex>

#include "../sys/agent_log.h"
#include "asks_device.h"
#include "connectors.h"                       // kMaxConnectors
#include "fs_atomic.h"
#include "nimbus/harness/turn_memory.h"       // PsramFirstScope
#include "nimbus/orch/app_log.h"
#include "nimbus/orch/loops.h"                // daysFromCivil

namespace agent::applog {
namespace {

constexpr char kPath[] = "/data/app_log.txt";
std::mutex s_mx;
nimbus::orch::AppLog s_log;
bool s_loaded = false;

// The log, for one short step. The file is read here once, at the first use.
struct Held {
  PsramFirstScope psram;
  std::lock_guard<std::mutex> lk{s_mx};
  __attribute__((noinline)) Held() {
    if (s_loaded || !flashMounted()) return;
    s_loaded = true;
    readSmallFile(kPath, s_log.text);
    s_log.wholeLines();
  }
  __attribute__((noinline)) ~Held() {}
};

uint32_t today() {
  const time_t now = time(nullptr);
  if (now < 1600000000) return 0;   // the clock is not set yet
  struct tm t;
  localtime_r(&now, &t);
  return nimbus::orch::daysFromCivil(t.tm_year + 1900, (unsigned)t.tm_mon + 1, (unsigned)t.tm_mday);
}

}  // namespace

void listRead(const char* server, const std::vector<nimbus::orch::mcp::ToolDef>& tools) {
  const std::string sum = nimbus::orch::mcp::toolListSum(tools);   // outside the lock: up to 160 KB of schemas
  bool other;
  {
    Held h;
    other = s_log.listRead(server, tools, sum);
  }
  if (!other) return;
  alogf("mcp: %s has other tools than when it was approved", server);
  asksdev::dirty();   // the desk asks him (E2-ASK2)
}

void approvals(const char* connectors) {
  {
    Held h;
    std::vector<nimbus::orch::ConnectorInfo> now;
    nimbus::orch::parseConnectorsJson(connectors, now, connectors::kMaxConnectors);
    s_log.approvals(now);
  }
  writeOwed();   // now: a restart before the next reply would find the old approval's list
}

bool known(const char* server) {
  Held h;
  return s_log.known(server);
}

void forget(const char* server) {
  {
    Held h;
    s_log.forget(server);
  }
  writeOwed();
}
std::string listSum(const char* server) {
  Held h;
  return s_log.sum(server);
}
bool listChanged(const char* server) {
  Held h;
  return s_log.changed(server);
}
bool anyChanged() {
  Held h;
  return s_log.anyChanged();
}
std::string otherList(const char* server) {
  Held h;
  return s_log.otherList(server);
}
char mark(const char* server, const char* tool) {
  Held h;
  return s_log.mark(server, tool);
}
bool reading(const char* server, std::vector<std::string>& tools) {
  Held h;
  return s_log.reading(server, tools);
}

void ran(const char* server, const std::string& tool) {
  Held h;
  s_log.ran(today(), server, tool.c_str());
}

void ranAtProvider(const std::string& name) { ran(nullptr, name); }

void writeOwed() {
  Held h;
  if (s_log.owed) s_log.owed = !overwriteFileWhole(kPath, s_log.text, "app log", false);   // refused: tried after the next turn
}

std::string counts() {
  Held h;
  s_log.trim(today());
  return s_log.text;
}

std::string says() {
  Held h;
  return s_log.says;
}

}  // namespace agent::applog
