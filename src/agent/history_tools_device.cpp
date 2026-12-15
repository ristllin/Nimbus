// The device binding of engine 2's search and view (history_tools_device.h), lane E2-SRCH.
#include "history_tools_device.h"

#include "nimbus/fault.h"   // FAULT sd: a fitted card that is faulted is not "no card"

#include <Arduino.h>

#include <memory>
#include <new>
#include <string>
#include <vector>

#include "../sys/agent_log.h"
#include "../sys/poll_watch.h"   // lane E2-SRCH3: the pace beats the poll task's guard
#include "engine_api.h"                       // utcOffsetAt
#include "files_subsystem.h"                  // files::searchText, readsOthersFile (lane E2-P-MEM)
#include "memory_subsystem.h"                 // memory::Lock, memory::episodic, haveSd, dataFs
#include "connector_tools_dev.h"   // lane E2-C2: share (the owner's switch)
#include "nimbus/harness/plain/history.h"
#include "nimbus/harness/plain/texts.h"   // kMemBadArgs (G38)
#include "nimbus/harness/plain/rails.h"       // readsOutsidePath
#include "nimbus/harness/turn_memory.h"       // PsramFirstScope
#include "nimbus/orch/blob_store.h"           // blobPath
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/tx/old_engine.h"        // dayRowOf, rowIdString
#include "notes_device.h"                     // notesdev::notebook
#include "tx_store_device.h"                  // txdev::cardTxFiles

namespace agent::historydev {

namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;

namespace {

// The earlier engine's rows of one chat through the import's own forward reader (EpisodicRowSource:
// the store's `after` query, cold scan on, ring and cold regions alike, a stale byte cursor re-read
// from the row id), each store query one card-lock hold; a span it could not read is skipped and said (lane
// E2-Z73; it was Io), the store not reading it again this boot (lane E2-SRCH2: the newest-first page query stopped
// after one page on a ring-resident store).
struct OldBinding {
  std::string chat;
  std::unique_ptr<tx::EpisodicRowSource> src;
  std::unique_ptr<tx::RowSourceRows> rows;
};
OldBinding s_old;   // tg_poll only

tx::OldRows* oldRowsOf(const std::string& chat) {
  if (!memory::haveSd()) return nullptr;
  if (s_old.rows && s_old.chat == chat) return s_old.rows.get();
  s_old.rows.reset();
  s_old.src.reset(new (std::nothrow) tx::EpisodicRowSource(chat, [](const orch::MsgQuery& q, orch::EpiQueryInfo& info) {
    std::vector<orch::EpisodicMessage> rows;
    memory::Lock lk;
    rows = memory::episodic().query(q, &info);
    return rows;
  }));
  if (!s_old.src) return nullptr;
  tx::EpisodicRowSource* src = s_old.src.get();
  s_old.rows.reset(new (std::nothrow) tx::RowSourceRows(
      *src, [] { return (uint32_t)millis(); }, [src] { return src->unreadable().size(); }));
  s_old.chat = chat;
  return s_old.rows.get();
}

bool photoOnCard(const std::string& ref) {
  if (ref.size() < 2 || ref[0] != 'p' || !memory::haveSd()) return false;
  const std::string hash = ref.substr(1);
  memory::Lock lk;
  for (const char* ext : {"jpg", "bin"})
    if (memory::dataFs().exists(orch::blobPath("/mem/blobs", hash, ext).c_str())) return true;
  return false;
}

// Lane E2-P-MEM: the memory engine's context, kept from registerHistory (memory::begin's).
nimbus::orch::MemoryContext s_mem;
bool s_memBound = false;

// Scope files: engine 1's files.search scan; a hit under inbox/ or agents/, or another person's file,
// is outside content (file_tools_device.cpp's rule for read_file).
bool fileSearchIn(const orch::Principal& who, const std::string& query, const std::string& project,
                  agent::plain::FileSearch& out) {
  files::TextSearch found;
  if (!files::searchText(query, project, who, found)) return false;   // G95: "" is every project
  out.scanned = found.scanned;
  out.candidates = found.candidates;
  out.oldestT = found.oldestAt;
  for (const files::TextHit& h : found.hits) {
    agent::plain::FileHit f;
    f.path = h.project + "/" + h.name;
    f.excerpt = h.snippet;
    ArduinoJson::JsonDocument args;
    args["path"] = f.path;
    std::string json;
    serializeJson(args, json);
    f.outside = agent::plain::readsOutsidePath("read_file", json) || files::readsOthersFile(who, f.path);
    out.hits.push_back(std::move(f));
  }
  return true;
}

// Scope memories: engine 1's memory.search under the card lock, as engine 1 dispatched it (its embedding
// request releases the lock, CardRelease). The embedding provider is picked from the keys the device
// holds first (memory::noteProviderKeysChanged: engine 1's pick, QW5), as engine 1's recall does.
bool memoriesSearch(const orch::Principal& who, const std::string& query, std::string& out) {
  memory::noteProviderKeysChanged();
  orch::ToolResult r;
  {
    memory::Lock lk;
    r = orch::searchMemories(s_mem, query, who);
  }
  out = r.success ? r.output : r.error;
  return r.success;
}

bool fileSearch(const orch::Principal& who, const std::string& query, agent::plain::FileSearch& out) {
  return fileSearchIn(who, query, std::string(), out);
}

// G38 (E2-Z8): memory.edit through engine 1's handlers under the card lock, as engine 1 dispatched them.
bool memoryEdit(const orch::Principal& who, const std::string& op, const std::string& id, const std::string& text,
                std::string& out) {
  memory::noteProviderKeysChanged();   // a replace embeds the new text (engine 1's pick of provider)
  orch::ToolResult r;
  bool ran = false;
  {
    memory::Lock lk;
    ran = orch::editMemory(s_mem, op, id, text, who, r);
  }
  if (!ran) {   // no such op here (a restore with no cold store): memory.edit's own refusal
    out = agent::plain::texts::tool_results::kMemBadArgs;
    return false;
  }
  out = r.success ? r.output : r.error;
  return r.success;
}

agent::plain::HistoryTools& tools() {
  static agent::plain::HistoryTools* t = [] {
    agent::plain::HistoryDeps d;
    // G61 (E2-Z8): with no card fitted at boot the conversation is on the flash tier, searched there.
    d.files = txdev::flashThisBoot() ? &txdev::flashTxFiles() : &txdev::cardTxFiles();   // E2-Z15: ruling 133
    d.oldRows = oldRowsOf;
    d.notes = [](const orch::Principal& who, std::vector<orch::notes::Note>& out) {
      return notesdev::notebook().unpinned(who, out);
    };
    d.tzAt = [](uint64_t t) { return (int16_t)orchestrator::utcOffsetAt((uint32_t)t); };
    d.connectorShown = [](const std::string& p, const agent::plain::TurnCtx& t) {   // E2-C2 (ruling 158 A1)
      return agent::plain::connectorAnswerShown(p, t, agent::connectortools::share);
    };
    d.nowMs = [] { return (uint32_t)millis(); };
    // Lane E2-Z72 (P-A): a search yields one tick at each chunk boundary and stops a window at 2.5 s with its cursor.
    // Lane E2-SRCH3: a call with nothing found yet reads on, window after window, for up to 15 s in all; the pace also
    // tells the poll task's guard that the task is at work in a tool.
    d.pace = [] {
      vTaskDelay(1);
      nimbus::pollwatch::beat("tool");
    };
    d.limits.wallMs = tx::kSearchDeviceWallMs;
    d.limits.totalMs = tx::kSearchDeviceTotalMs;
    d.photoReadable = photoOnCard;
    d.fileSearch = fileSearch;
    d.fileSearchIn = fileSearchIn;   // G95
    if (s_memBound) d.memories = memoriesSearch;
    if (s_memBound) d.memoryEdit = memoryEdit;   // G38
    return new agent::plain::HistoryTools(d);
  }();
  return *t;
}

}  // namespace

void registerHistory(orch::ToolRegistry& reg, const orch::MemoryContext& mem) {
  s_mem = mem;
  s_memBound = mem.vec && mem.embed;
  tools().registerInto(reg);
}

bool lanMemorySearch(const orch::Principal& who, const std::string& query, std::string& out) {
  if (!s_memBound) return (out = agent::plain::texts::tool_results::kMemBadArgs, false);
  return memoriesSearch(who, query, out);
}

bool lanFileSearch(const orch::Principal& who, const std::string& query, const std::string& project, std::string& out) {
  if (query.empty()) return (out = "need 'query'", false);
  files::TextSearch found;
  if (!files::searchText(query, project, who, found)) return (out = "no SD card - artifact store absent", false);
  out.clear();
  if (found.scanned < found.candidates)
    out += "(scanned the newest " + std::to_string(found.scanned) + " of " + std::to_string(found.candidates) +
           " text docs; older docs not scanned)\n";
  if (found.hits.empty()) return (out += "no documents matched", true);
  size_t n = 0;
  for (const files::TextHit& h : found.hits) {
    if (n++ >= 8) break;   // engine 1's top matches
    out += h.project + "/" + h.name + "  (score " + std::to_string(h.score) + ")\n  ..." + h.snippet + "...\n";
  }
  return true;
}

bool lanReadMemory(const orch::Principal& who, const std::string& name, const std::string& argsJson, std::string& out) {
  if (!s_memBound) return (out = agent::plain::texts::tool_results::kMemBadArgs, false);
  memory::noteProviderKeysChanged();   // a search embeds its query
  ArduinoJson::JsonDocument args;
  if (deserializeJson(args, argsJson, ArduinoJson::DeserializationOption::NestingLimit(8)) || !args.is<ArduinoJson::JsonObject>())
    args.to<ArduinoJson::JsonObject>();
  orch::ToolResult r;
  bool ran = false;
  {
    memory::Lock lk;
    ran = orch::lanReadMemory(s_mem, name, args.as<ArduinoJson::JsonObjectConst>(), who, r);
  }
  if (!ran) return (out = agent::plain::texts::tool_results::kMemBadArgs, false);
  out = r.success ? r.output : r.error;
  return r.success;
}

bool answer(const agent::plain::ToolCall& call, const agent::plain::TurnCtx& turn, agent::plain::ToolOutput& out) {
  if (call.name != "search" && call.name != "view") return false;
  const uint32_t t0 = millis();
  {
    const PsramFirstScope psram;
    (void)tools().answer(call, turn, out);
  }
  const tx::ReadStats& c = tools().lastCard();
  alogf("e2: %s done ms=%u card reads=%u bytes=%u ms=%u longest=%u out=%u stackFree=%u intLargest=%u",
        call.name.c_str(), (unsigned)(millis() - t0), (unsigned)c.reads, (unsigned)c.bytes, (unsigned)c.totalMs,
        (unsigned)c.longestMs, (unsigned)out.text.size(), (unsigned)uxTaskGetStackHighWaterMark(nullptr),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  return true;
}

}  // namespace agent::historydev
