// app_log_store.cpp - the device's record of connected apps' tools (app_log_store.h).
#include "app_log_store.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "app_log_store.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include <LittleFS.h>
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
constexpr char kToolsPath[] = "/data/app_tools.txt";   // AppLog::tools
std::mutex s_mx;
nimbus::orch::AppLog s_log;
bool s_loaded = false;
bool s_unread = false;   // the file is there and could not be read: nothing is written over it, and no list counts as the approved one

// All of a file ("" when it is not there). False: it is there and could not be read.
bool readWhole(const char* path, std::string& out) {
  if (!LittleFS.exists(path)) return true;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  const size_t size = f.size();
  out.resize(size);
  const bool all = f.read(reinterpret_cast<uint8_t*>(&out[0]), size) == size;
  f.close();
  return all;
}

// The log, for one short step. The files are read here once, at the first use; one that could not be read, at the next again.
struct Held {
  PsramFirstScope psram;
  std::lock_guard<std::mutex> lk{s_mx};
  __attribute__((noinline)) Held() {
    if (s_loaded || !flashMounted()) return;
    std::string file, tools;
    s_unread = !readWhole(kPath, file);
    if (s_unread) return;
    s_loaded = true;
    if (!readWhole(kToolsPath, tools)) tools.clear();   // made anew from the servers
    s_log.load(file, tools);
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
    if (s_unread) return;   // known() stays false: it is read again before the next message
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

void accept(const char* server) {
  {
    Held h;
    s_log.accept(server);
  }
  writeOwed();
}
std::string listSum(const char* server) {
  Held h;
  return s_log.sum(server);
}
std::vector<std::string> news(const char* server) {
  Held h;
  return s_log.news(server);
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
bool reads(const char* server, const char* tool) {
  Held h;
  return s_log.reads(server, tool);
}
bool lets(const char* server, const char* tool, const std::vector<std::string>& ticked) {
  Held h;
  return s_log.lets(server, tool, ticked);
}
bool reading(const char* server, std::vector<std::string>& tools) {
  Held h;
  return s_log.reading(server, tools);
}

std::vector<std::string> named(const char* server, bool given) {
  Held h;
  return s_log.named(server, given);
}

void ran(const char* server, const std::string& tool) {
  Held h;
  s_log.ran(today(), server, tool.c_str());
}

void ranAtProvider(const std::string& name) { ran(nullptr, name); }

void writeOwed() {
  Held h;
  if (s_unread) return;
  if (s_log.owed) s_log.owed = !overwriteFileWhole(kPath, s_log.text, "app log", false);   // refused: tried after the next turn
  if (!s_log.owed && s_log.toolsOwed) s_log.toolsOwed = !overwriteFileWhole(kToolsPath, s_log.tools(), "app tools", false);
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
