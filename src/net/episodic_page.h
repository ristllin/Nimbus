#pragma once
// episodic_page - the answer of GET /api/mem/episodic (web_memory.cpp) from the store's rows, apart from the request, so
// that a host test holds its bytes and its memory (test_episodic_page). The caller holds the card lock.
#include <ArduinoJson.h>

#include <string>

#include "nimbus/orch/episodic.h"
#include "nimbus/orch/episodic_log.h"   // civilDate + EpiQueryInfo (deep history)
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#define NIMBUS_PAGE_LARGE_MEMORY 1
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope
#endif

namespace nimbus::net {

// While one stands, what a page copies out of a store goes into the large memory (engine 2; engine 1 stays as it was).
#ifdef NIMBUS_PAGE_LARGE_MEMORY
using PageRowsScope = agent::PsramFirstScope;
#else
struct PageRowsScope { PageRowsScope() {} };
#endif

// Channel is DERIVED from the sessionId (== the routing chatId): the pseudo channels are literal, anything else is a
// Telegram chat id. Serves the unified chat view's per-bubble channel chip with zero storage change.
inline const char* episodicChannel(const std::string& session) {
  for (const char* own : {"web", "voice", "serial", "system"})
    if (session == own) return own;
  return "telegram";
}

inline void episodicPage(const orch::EpisodicStore& store, const orch::MsgQuery& q, bool indexComplete,
                         ArduinoJson::JsonDocument& d) {
  // Lane E2-FIX650 (item 109): up to 200 rows are held at once, and each text, tag or sender of 16 to 128 B in them was a
  // block of the small internal memory: 20,656 B for 200 short messages, measured on a board.
  const PageRowsScope largeFirst;
  ArduinoJson::JsonArray arr = d["messages"].to<ArduinoJson::JsonArray>();
  orch::EpiQueryInfo qinfo;
  for (const auto& m : store.query(q, &qinfo)) {
    ArduinoJson::JsonObject o = arr.add<ArduinoJson::JsonObject>();
    o["id"] = m.id; o["session"] = m.sessionId; o["ts"] = m.tsHours;
    o["role"] = m.role; o["kind"] = orch::kindName(m.kind);
    o["text"] = m.text; o["blob"] = m.blobPath;
    o["tags"] = m.tags;   // "from:<sender>" on user rows (unified chat label)
    o["channel"] = episodicChannel(m.sessionId);
  }
  d["total"] = store.messageCount();
  // false while older rows on the card are still being indexed after a restart
  // (or the index stopped at its cap): `total` is then a lower bound, not the store.
  d["indexComplete"] = indexComplete;
  // Say how far back this answer actually looked - "no results" from a bounded
  // read is not the same claim as "it never happened".
  d["searchedTo"]  = orch::AppendLogEpisodicStore::civilDate(qinfo.searchedToDay);
  d["olderExists"] = qinfo.olderExists;
  d["nextBefore"]  = qinfo.nextBefore;
  d["coldFiles"]   = qinfo.coldFiles;   // what the deep read actually cost
  d["coldBytes"]   = (unsigned long)qinfo.coldBytes;
  // `text` uses the shared word rule (any word matches; 2+ words rank best-first
  // and keep only the best `limit`): rows that matched in the range searched,
  // which can exceed the rows returned.
  d["matched"]     = qinfo.matched;
}

}  // namespace nimbus::net
