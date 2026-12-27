#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/price_lookup.h"   // EffRate: the head's price, from orch::priceFor

// cache_tips - the daily check's suggestion of the cache lifetime that pays off (lane E2-DRM1, v6.1.0 item D1).
// Portable, host-tested (test/test_cache_tips). Engine 2 only: the device glue is src/agent/cache_tips_device.cpp.
// It suggests; it never applies (no setter is reachable from here).
//
// The records: one per turn of an Anthropic-wire chat binding whose own head answered (it used the chat's cache; a
// turn that moved to a stand-in or fall-back, or whose every request failed, never refreshed it): when it
// started, how long it ran, a hash of its chat and of its head model (no chat id, no text), its first request's cached
// prefix (cache read plus cache write, tokens) and the part read, whether its stable marks were 1 hour, and whether it
// COUNTS: a person's message (Trigger::Owner) whose first request went out once and clean on the head it started on.
// The others (routine and wake-up fires in the chat, sub-agent reports, resumes, a resent first request) are TOUCHES:
// they keep the chat's cache warm, so the next counted turn's gap is measured from them; between two counted turns of
// a chat only the newest touch is kept.
//
// The model (plain_plan.cpp messageMarks: the stable mark is the last block of the PREVIOUS turn, the moving mark the
// last block; both lifetimes write the moving block at the 5-minute price). For a counted turn with prefix P, its own
// new blocks u (P - read when it ran warm, else 0: unknown, charged with the rest), and the same chat's and model's
// previous request (prefix Pp, own blocks up) ended `gap` seconds before it started:
//   either lifetime, gap <= kWarmS: P - u read, u written at the 5-minute price;
//   5 minutes, longer gap:          P written at the 5-minute price;
//   1 hour, gap <= kHourWarmS:      the prefix up to the previous turn's stable mark, min(Pp - up, P - u), read; the
//                                   rest of P - u written at the 1-hour price; u at the 5-minute price;
//   1 hour, longer gap:             P - u written at the 1-hour price, u at the 5-minute price.
// kWarmS and kHourWarmS keep the engine's own 30-second margin (tx::kColdGapS 270 for 300). A counted turn whose gap
// was warm under the lifetime it ran, with no setting change since the previous request, that read almost nothing
// (under a tenth of P) had its prefix rewritten for another reason (a compaction, a refreeze): it is left out.
// A read goes about 20 blocks back from a mark (Anthropic's lookback). After a turn with more than that behind its last entry
// the next request can use, the stable mark stands on that entry instead (plain_plan.cpp storedEnd); a turn with more tool
// blocks than that after the stable mark still reads less than this model says, under both lifetimes alike.
// Every turn is priced at the head's CURRENT price (what the setting would cost from now on); only records of the
// current head model count.
namespace nimbus {
namespace orch {
namespace cachetips {

inline constexpr size_t kRecords = 512;
inline constexpr uint32_t kWindowDays = 14;      // the records the check reads
inline constexpr uint32_t kMinTurns = 30;        // counted turns
inline constexpr uint32_t kMinSpanS = 2 * 86400; // from the first counted turn to the last
inline constexpr uint32_t kMinDays = 3;          // distinct local days with a counted turn
inline constexpr uint32_t kCoolDays = 30;        // after a suggestion, or after the owner changed the lifetime
inline constexpr uint64_t kMinSaveMicro = 1000000;   // 1 USD a month
inline constexpr uint32_t kMinSavePercent = 10;      // of the monthly cache cost under the setting in force
inline constexpr uint32_t kWarmS = 270, kHourWarmS = 3570;
inline constexpr uint16_t kFromMinute = 9 * 60, kToMinute = 21 * 60;   // the local hours a suggestion may go out
inline constexpr uint32_t kQuietMs = 10u * 60u * 1000u;                  // no turn ended within 10 minutes

struct Rec {
  uint32_t start = 0;    // epoch seconds the turn started
  uint32_t prefix = 0;   // its first request's cache read plus cache write, tokens (0: not known)
  uint32_t read = 0;     // of which read
  uint32_t chat = 0;     // hash32 of the chat
  uint16_t dur = 0;      // seconds the turn ran (saturating)
  uint16_t model = 0;    // modelTag of its head
  bool hour = false;     // its stable marks were 1 hour
  bool counted = false;  // a person's message with a clean first request
};
uint32_t hash32(const char* s, uint32_t h = 2166136261u);   // FNV-1a
uint16_t modelTag(const char* provider, const char* model);

// A finished turn as the device saw it.
struct TurnOf {
  uint64_t start = 0;          // epoch seconds it started
  uint32_t durS = 0;           // seconds it ran
  uint32_t chat = 0;           // hash32 of the chat id
  uint16_t model = 0;          // modelTag of its head
  uint32_t firstPrefix = 0;    // its first clean request's cache read plus write (plain::TurnOutcome::first; 0: none)
  uint32_t firstRead = 0;
  bool firstHour = false;      // that request's stable marks kept 1 hour
  bool anthropicWire = false;  // the binding's dialect is Anthropic Messages (direct or routed)
  bool answered = false;       // a request of the turn was answered (plain::TurnOutcome::rounds)
  bool person = false;         // a person's message (Trigger::Owner)
  bool switched = false;       // it moved to another head (a stand-in, a fail-over, the router's ladder)
};
// The record of a turn, or false: off the Anthropic wire, no request answered, answered by another head than the one
// the tag names (switched), or a clock that was not set. It counts only as a person's turn with a clean first request.
bool makeRec(const TurnOf& t, Rec& out);

// The RAM set, oldest first, at most kRecords (the oldest leaves first). A touch replaces the chat's newest record when
// that is a touch too.
struct Ring {
  std::vector<Rec> recs;
  void add(const Rec& r);
  std::string file() const;          // "NCU2" then 20 B per record (about 10 KB full)
  bool load(const char* f, size_t n);   // false (and empty): not a whole file this code wrote
};

struct Check {
  uint64_t now = 0;
  int32_t offsetMin = 0;   // the local offset (distinct local days)
  uint16_t inForce = 5;    // the lifetime in force, 5 or 60
  uint16_t model = 0;      // the current head's modelTag
};
struct Finding {
  bool enough = false;         // kMinTurns counted turns over kMinSpanS and kMinDays local days
  uint16_t turns = 0, days = 0;   // counted turns; days the span covers (rounded up)
  uint16_t mid = 0, cold = 0;  // gaps to kHourWarmS (over kWarmS), longer (or no earlier request); the rest warm
  uint32_t avgGapS = 0;        // with a tip: the mean gap of the band it speaks about (a longer one counts as a day)
  uint64_t month5 = 0, month60 = 0;   // micro-USD a month of the first requests' cache under each lifetime
  uint16_t tip = 0;            // the lifetime to suggest (5 or 60), 0: none
};
Finding analyze(const std::vector<Rec>& recs, const Check& c, const EffRate& price);
// The lifetime to suggest for figures already worked out (0: none): enough data, a cache price, a saving of at least
// kMinSaveMicro AND kMinSavePercent a month.
uint16_t tipFor(const Finding& f, uint16_t inForce, const EffRate& price);

// The owner's line for a finding with a tip ("" without one).
std::string tipText(const Finding& f);

// The suggestion state (/data/cache_tips.txt): the day the cool-off started (0: none) and the lifetime seen at the
// last check (0: none yet). A missing or unreadable file is the fresh state.
struct TipState {
  int64_t cool = 0;
  uint16_t seen = 0;
};
std::string stateText(const TipState& s);   // "<cool> <seen>"
TipState parseState(const char* text);

// One daily check: `next` is the state to keep once the tip went out (save when `save`); `send` when the tip goes out
// today. The owner's own change of the lifetime starts the cool-off as a suggestion does. A send that is refused keeps
// decide(st, today, inForce, false, f).next instead (nothing used up).
struct Day {
  TipState next;
  bool save = false, send = false;
};
Day decide(const TipState& st, int64_t today, uint16_t inForce, bool on, const Finding& f);

// Whether the check may run now: the clock set (epoch at least the spend ceiling's valid mark), the local minute inside
// the daytime hours, not already checked today, no turn running and none ended within kQuietMs.
bool dueNow(uint64_t epoch, uint16_t localMinute, int64_t today, int64_t checkedDay, bool inTurn, uint32_t quietMs);

}  // namespace cachetips
}  // namespace orch
}  // namespace nimbus
