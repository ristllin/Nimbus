#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "nimbus/orch/caps.h"
#include "nimbus/orch/token_usage.h"

// Local Loops - the PURE, host-tested core. Owns every decision: schedule parsing,
// next-fire math, the fire/skip/block circuit-breaker + cost state machine, and
// (de)serialization. NO Arduino, NO libc tz - the device subsystem converts
// epoch<->local civil time (libc localtime_r/mktime) and drives this. Schedule
// math for Daily/Weekly is done in LOCAL civil space so it stays tz/DST-free and
// trivially testable; the device supplies the local CivilTime + the epoch it maps
// to. See docs plan "Local Loops".

namespace nimbus {
namespace orch {

// --- schedule spec ---------------------------------------------------------
enum class SchedKind : uint8_t { Interval = 0, Daily = 1, Weekly = 2, Once = 3 };

// --- one-shot wakeups (W20, owner design) -----------------------------------
// "it runs something and wants to follow up... a single wakeup... shouldn't
// need user approval, just a tool call" - a Once loop fires ONE turn carrying
// the model's own note, then retires. Bounds: at least 2 minutes out (the tick
// is 20 s-gated; anything sooner is a busy-loop), at most 7 days (past that it
// is a routine and should be one), and at most 4 armed at a time.
constexpr uint32_t kWakeupMinSec     = 120;
constexpr uint32_t kWakeupMaxSec     = 7u * 24 * 3600;
constexpr int      kWakeupMaxPending = 4;

// Approval policy in ONE testable place: agent-created RECURRING loops start
// unapproved (a persistent standing instruction is a prompt-injection
// persistence channel - the owner must bless it), but an agent-created ONCE
// wakeup is auto-approved BY DESIGN: it is a single bounded fire, visible in
// /loops and the web Routines list, cancellable, and it consumes the same
// daily fire/token governor as everything else - chaining wakeups cannot
// outrun the caps a recurring loop lives under.
//
// `wakeupsAskFirst` is the owner's "Wake-ups: ask me first" policy (CUM-27):
// when set, an agent-created wakeup is NOT auto-approved - it lands pending and
// the owner gets a SINGLE approval card at arm time (createLoop raises it once;
// evaluate() then blocks it without re-asking, so there is no re-ask loop).
// Owner-created loops are always auto-approved regardless; recurring agent loops
// always await approval regardless. Default false keeps the shipped behavior.
inline bool autoApproved(SchedKind kind, bool byAgent, bool wakeupsAskFirst = false) {
  if (!byAgent) return true;                        // owner-created: always
  if (kind == SchedKind::Once) return !wakeupsAskFirst;  // agent wakeup: auto unless ask-first
  return false;                                     // agent recurring: owner must bless
}

struct SchedSpec {
  SchedKind kind        = SchedKind::Interval;
  uint32_t  intervalSec = 21600;   // Interval: >= caps.minIntervalSec (default 6 h)
  uint16_t  minuteOfDay = 510;     // Daily/Weekly: 0..1439 LOCAL wall-clock (08:30)
  uint8_t   weekMask    = 0x7F;    // Weekly: bit0=Sun .. bit6=Sat; Daily ignores it
};

// --- record ----------------------------------------------------------------
enum class LastResult : uint8_t { None = 0, Ok, Fail, Skipped, Paused };
enum class CreatedBy  : uint8_t { Owner = 0, Agent = 1 };

// Why a loop is paused (enabled=false). Persisted so the Routines pane and /loops
// can state the reason for a routine that is not firing, not just a bare "paused":
// the auto-pause paths only sent a one-time Telegram alert, which the pane never saw.
// Owner = a deliberate pause from the web/Telegram surface (no fault). The order is
// frozen (serialized as an int); append new reasons, never renumber.
enum class PauseReason : uint8_t {
  None = 0,        // running (or paused before this field existed - shown as generic)
  Owner,           // owner paused it (Pause button / /loop off)
  ConsecFails,     // auto-paused after N consecutive failed turns
  LoopTokens,      // auto-paused: hit its per-loop daily token ceiling
  ChatRevoked,     // auto-paused: its target chat left the allow-list
  Repeated,        // auto-paused: it kept returning the same result
};

struct LoopRecord {
  std::string id;       // "lp" + 6 hex - stable, owner/model-facing
  std::string name;     // <= kLoopNameMax
  std::string prompt;   // <= kLoopPromptMax - fired as the turn input
  std::string chatId;   // target channel ("" => owner default)
  SchedSpec   sched;
  CreatedBy   createdBy = CreatedBy::Owner;
  bool        enabled   = true;
  bool        approved  = true;    // agent-created loops start false (owner must approve)
  PauseReason pauseReason = PauseReason::None;   // why enabled==false (surfaced in the UI)

  // runtime state (persisted; survives reboot)
  uint64_t    nextRun     = 0;     // UTC epoch s; 0 => (re)compute at begin/boot
  uint64_t    lastRun     = 0;     // UTC epoch s
  LastResult  lastResult  = LastResult::None;
  uint16_t    firesToday  = 0;
  uint32_t    tokensToday = 0;
  uint32_t    lastSyncedDay = 0;   // wall-day the today-counters belong to (0 = never synced)
  uint8_t     consecFails = 0;     // circuit breaker
  uint64_t    lastReplyHash = 0;   // FNV-64 of last reply (semantic-repeat guard)
  uint8_t     repeatRun   = 0;     // consecutive identical replies
  std::string lastErr;             // why the last fire failed (<= kLoopErrMax; "" after an ok fire)
};

// The longest routine failure cause kept on the record (/data/loops.json, loop.list).
inline constexpr size_t kLoopErrMax = 120;

// --- caps (runtime; seeded from caps.h. Owner may only TIGHTEN.) ------------
struct LoopCaps {
  int      maxCount        = kLoopMaxCount;
  uint32_t minIntervalSec  = kLoopMinIntervalSec;
  int      maxFiresPerDay  = kLoopMaxFiresPerDay;
  uint32_t maxTokensPerDay = kLoopMaxTokensPerDay;
  uint32_t devTokensPerDay = kLoopDevTokensPerDay;
  int      devFiresWindow  = kLoopDevFiresWindow;
  uint32_t windowSec       = kLoopWindowSec;
  int      maxConsecFails  = kLoopMaxConsecFails;
  int      maxRepeats      = kLoopMaxRepeats;
};

// --- owner NVS overrides for the caps (clamped; may only TIGHTEN) -----------
// The owner may make the Local-Loops governor STRICTER than the caps.h defaults
// (fewer loops, longer minimum interval, lower daily/rate ceilings); it may
// NEVER loosen one, and the model can never touch any of it. Convention: a field
// left 0 means "no override, keep the default". clampLoopCaps folds each present
// override toward the safe side - ceilings can only move DOWN (min with the
// default), the interval floor can only move UP (max with the default) - so a
// looser value is silently ignored rather than trusted. Pure + host-tested;
// device glue reads the raw NVS ints and calls this once at loops begin().
struct LoopCapOverrides {
  int      maxCount        = 0;
  uint32_t minIntervalSec  = 0;
  int      maxFiresPerDay  = 0;
  uint32_t maxTokensPerDay = 0;
  uint32_t devTokensPerDay = 0;
  int      devFiresWindow  = 0;
  int      maxConsecFails  = 0;
  int      maxRepeats      = 0;
};
LoopCaps clampLoopCaps(const LoopCaps& base, const LoopCapOverrides& ov);

// --- device-wide counters (rolled daily / per rate-window) -----------------
struct DeviceCounters {
  uint32_t tokensToday   = 0;
  uint16_t firesInWindow = 0;
  uint64_t windowStart   = 0;   // epoch s the current rate window opened
  uint32_t dayNumber     = 0;   // wall-day the device counters belong to
};

// --- the pure fire decision (HARD-CODED breakers, never LLM-judged) --------
enum class FireDecision : uint8_t {
  Fire = 0,
  SkipNotDue,
  BlockedDisabled,
  BlockedUnapproved,     // agent-created, awaiting owner approval
  BlockedChatRevoked,    // target chat no longer allowlisted (fire-time re-check)
  BlockedConsecFails,    // auto-disabled after N failures
  BlockedLoopFires,      // per-loop daily fire ceiling hit
  BlockedLoopTokens,     // per-loop daily token ceiling hit
  BlockedDeviceTokens,   // device-wide daily token ceiling hit
  BlockedRateWindow,     // device-wide rate window full
  BlockedNoClock,        // Daily/Weekly loop but the clock isn't synced yet
};

// The device supplies the fire-relevant facts (clockValid, chatAllowed) so the
// core stays pure. Returns the single decision for THIS loop at THIS tick.
FireDecision evaluate(const LoopRecord& l, const DeviceCounters& dev,
                      const LoopCaps& caps, uint64_t nowEpoch,
                      bool clockValid, bool chatAllowed);

// --- why a routine is / isn't firing (the visible-deferral surface) ----------
// One place maps a decision to a STABLE machine slug (read by the web pane + HIL)
// and a copy-compliant human sentence (US English, no em dash, no space-hyphen-
// space; benefit-first; names the next step). Both are host-tested over every enum
// value so a new FireDecision/PauseReason with no reason FAILS the suite (test the
// class - AGENTS.md). `Fire` and `SkipNotDue` have empty text (nothing is wrong;
// the pane shows the next-run countdown instead). Pointers are static string
// literals, valid for the program's lifetime.
const char* fireReasonSlug(FireDecision d);
const char* fireReasonText(FireDecision d);
const char* pauseReasonSlug(PauseReason p);
const char* pauseReasonText(PauseReason p);

// --- executor seam (Local now; Remote deployment later drops in here) ------
struct LoopFireRequest {
  std::string id, name, chatId, prompt;
  uint64_t scheduledFor = 0;
  bool once = false;   // Once wakeup - the executor renders a [WAKEUP] preamble
                       // (the recurring "[SCHEDULED LOOP]" text would LIE here)
  bool ownerReminder = false;  // owner-set one-time /remind - [REMINDER] framing
                               // (the OWNER scheduled it, not the model itself)
  bool selfWakeup = false;     // a self-wakeup record (id prefix "sw", owner design
                               // 9/11 Nov): the executor renders a [SELF-WAKEUP]
                               // preamble, one short turn, no tools that change
                               // anything (see nimbus/orch/self_wakeup.h)
};

// Parse a human duration ("45s", "30m", "2h", "1d", or a bare number = minutes)
// to seconds. Returns -1 on a malformed/empty/unknown-unit string, and clamps a
// clearly-oversized value to just past the 7-day ceiling so the caller's bounds
// check rejects it cleanly (never an overflow). Powers the /remind command.
long parseDurationSecs(const std::string& s);
struct FireOutcome {
  bool        ok = false;
  bool        deferred = false;  // CUM-404/403: the executor refused to run this fire
                                 // for memory pressure (a low largest block or a
                                 // low total-free floor), BEFORE any provider call. A
                                 // defer is NOT a failure: the tick must not count it
                                 // as a fire, roll the consec-fail breaker, or burn a
                                 // daily fire; it retries on the next tick.
  TokenUsage  tokens;    // real provider spend for the fire - THIS fire's, on every exit
  std::string detail;    // reply text / error - feeds the semantic-repeat hash
  std::string error;     // why the fire's turn failed: the first cause first ("" when ok)
  // Lane M: > 0 asks the scheduler to fire this loop again in that many seconds
  // instead of at its next slot (RAM only). Only a fire whose pre-work is
  // idempotent may set it - today a one-time wakeup or reminder deferred for memory
  // (the nightly upkeep, which retried its reflection turn, makes no model call since
  // v5.2.0).
  uint32_t    retryAfterSec = 0;
  // CUM-826: the fire's turn reached the owner (its answer was delivered, or a tool
  // replied mid-loop) - also when the fire then failed. Such a fire is never run again
  // early: a retry would send the owner the same message twice.
  bool        answered = false;
  // Lane E2-SML3 N12: a limit of the owner's stopped the run partway: its fire and tokens count, it is no failure, and its
  // record says skipped (noteFireCut), not worked.
  bool        cut = false;
};
// A fire was ATTEMPTED (reached a provider) unless it was deferred for memory. Only
// an attempt rolls the outcome (consecFails / daily fire / semantic-repeat); a memory
// defer reschedules and retries, exactly like the pre-fire idle-gate defer. Pure +
// host-tested so "a defer is not a failure" is a class rule, not a call-site habit.
inline bool fireWasAttempted(const FireOutcome& o) { return !o.deferred; }
struct LoopExecutor {
  virtual ~LoopExecutor() = default;
  virtual FireOutcome fire(const LoopFireRequest&) = 0;
};

// --- civil-time math (pure; Howard Hinnant algorithms) ---------------------
// wday: 0=Sunday .. 6=Saturday.
struct CivilTime { int year = 1970, month = 1, day = 1, hour = 0, min = 0, sec = 0, wday = 4; };
uint32_t  daysFromCivil(int y, unsigned m, unsigned d);   // y/m/d -> epoch-day number
CivilTime civilFromDays(uint32_t dayNum);                 // epoch-day -> y/m/d (+wday)

// --- schedule math (pure) --------------------------------------------------
uint64_t  nextIntervalEpoch(const SchedSpec& s, uint64_t base);
// Next Daily/Weekly LOCAL civil occurrence STRICTLY AFTER nowLocal. The device
// maps the result to epoch via libc mktime. No-backfill lives here: the result
// is always in the future, so a stale target skips to its next occurrence.
CivilTime nextWallClockLocal(const SchedSpec& s, const CivilTime& nowLocal);
bool      isDue(uint64_t nextRun, uint64_t nowEpoch);

// --- validation + state machine (pure) -------------------------------------
// Parse+validate a `schedule` JSON object into a SchedSpec (min-interval floor,
// ranges, non-empty weekMask). Returns false + err on a bad spec.
// What to do with a Once loop after its single fire: retire it - except ONE
// short retry when the turn itself failed before it reached the owner (a wakeup
// silently lost to a transient provider error would break the model's follow-up
// promise); a second failure retires it and the caller alerts the owner. A fire
// that failed AFTER its turn reached the owner (o.answered) retires at once: the
// retry would repeat the message (CUM-826).
enum class OnceAfterFire : uint8_t { NotOnce = 0, Retire, RetryShort };
inline OnceAfterFire onceAfterFire(const LoopRecord& l, const FireOutcome& o) {
  if (l.sched.kind != SchedKind::Once) return OnceAfterFire::NotOnce;
  if (!o.ok && !o.answered && l.consecFails <= 1) return OnceAfterFire::RetryShort;
  return OnceAfterFire::Retire;
}
constexpr uint32_t kWakeupRetrySec = 300;
// A recurring fire that failed runs again before its next slot only when it asked
// to (retryAfterSec: idempotent pre-work, the dream) and its turn never reached the
// owner (CUM-826); otherwise it keeps its next slot. The failure still counts.
inline bool retriesSoon(const FireOutcome& o) { return !o.ok && o.retryAfterSec > 0 && !o.answered; }
// The owner's line when a one-shot failed twice before it reached anyone and is dropped (ref L02), by who created it
// (lane E2-COPYB, third read): the owner's own /remind, or the assistant's follow-up. One that reached the owner and
// then failed is only logged by both engines and the hosted daemon.
std::string droppedOneShotLine(const LoopRecord& l);

bool parseSpec(ArduinoJson::JsonObjectConst schedule, const LoopCaps& caps,
               SchedSpec& out, std::string& err);
// Roll a loop's daily counters - CLOCK-SAFE: only when the clock is valid AND the
// new wall-day strictly exceeds lastSyncedDay (never resets in the boot-relative
// window, so a reboot can't wipe the daily ceiling - prism fix).
void rollDayIfNeeded(LoopRecord& l, uint32_t curDayNum, bool clockValid);
// TIMEZONE change: adopt the new local-day frame with counters UNTOUCHED.
// Westward the day number decreases (strict-`>` roll would stall the daily
// counters for a day); eastward it jumps (a roll would grant a free daily
// budget). Adoption keeps a tz edit budget-neutral either way.
void adoptLocalDay(LoopRecord& l, uint32_t curDayNum);
void rollDeviceDayIfNeeded(DeviceCounters& dev, const LoopCaps& caps,
                           uint32_t curDayNum, uint64_t nowEpoch, bool clockValid);
// Apply a fire's outcome (POST-fire): tokensToday += real usage, lastResult,
// consecFails (reset on ok / ++ on fail), and the semantic-repeat run. The tick
// bumps firesToday + device counters PRE-fire (at-most-once); this handles the result.
void onFireResult(LoopRecord& l, bool ok, const TokenUsage& used, uint64_t replyHash, uint64_t nowEpoch);
// Keep a fire's failure cause on the record (lane T): `error` (FireOutcome.error, the
// first cause first) cut to kLoopErrMax on a character boundary; an ok fire clears it.
void noteFireError(LoopRecord& l, bool ok, const std::string& error);
// After them, for a run that was cut (FireOutcome::cut): kept as skipped, with the reason where it did not run at all.
void noteFireCut(LoopRecord& l, const FireOutcome& o);
// For a page, of a routine that waits for its next time: why its last one did not happen ("" when it did, or nothing is known).
inline std::string lastRunText(const LoopRecord& l) {
  return l.lastResult != LastResult::Skipped || l.lastErr.empty() ? std::string() : "The last run didn't happen: " + l.lastErr;
}
// The consec-fail breaker after a failed fire (lane M). A normal loop trips at
// maxConsecFails: the caller disables it and alerts once. A RESERVED firmware loop
// (the dream) never trips - its failures are counted and reported by its own glue -
// and its consecFails is clamped below the cap so evaluate() never blocks it either.
bool breakerTrips(LoopRecord& l, int maxConsecFails, bool reserved);
// A reserved loop the breaker paused before this rule existed is resumed (enabled,
// counter clamped). An owner pause is never touched. Returns true when it changed.
bool reviveReservedLoop(LoopRecord& l, int maxConsecFails);
// A reserved loop's name and prompt are the firmware's, not the owner's: a stored
// record takes the shipped ones (capped like any loop) and keeps everything else (its
// schedule, an owner pause, its counters). True when the record changed. (v5.2.0: the
// "dream" record of earlier firmware still described a reflection turn.)
bool refreshReservedText(LoopRecord& stored, const LoopRecord& shipped);
// Reschedule a due loop WITHOUT counting a fire (the pre-fire idle gate's defer,
// e.g. the dream loop while the device is busy): nextRun moves strictly after
// now; firesToday / lastRun / device counters are deliberately untouched, so a
// deferred tick never consumes any daily ceiling. Clock-rollover-safe by
// construction: it only ever moves nextRun forward from `nowEpoch`.
void deferLoop(LoopRecord& l, uint64_t nowEpoch, uint32_t deferSec);
// Lane DEF: the executor deferred a fire because paid calls are paused (the monthly
// spend ceiling), never for memory. The caller has already un-claimed the fire; this
// marks the record Skipped, keeps a recurring loop's next slot, and keeps a one-time
// wakeup armed kWakeupRetrySec out, so it fires soon after the pause lifts (a raised
// ceiling or a new month) instead of waiting its whole delay again. True on the first
// skip of a run (the caller logs one line, never one per retry).
bool onCeilingSkip(LoopRecord& l, uint64_t nowEpoch);

// --- the at-most-once fire claim (C2: /data/loops.json written atomically) ----------
// A fire is claimed by its ADVANCE (lastRun, nextRun, the fire counters), stored in
// loops.json BEFORE the fire. When that write does not land the claim is undone and
// the fire skipped (the next tick retries): a fire whose advance did not persist never
// runs, so a restart can never fire the same occurrence twice.
struct FireClaim {
  uint64_t lastRun = 0, nextRun = 0;
  uint16_t firesToday = 0;
  uint16_t firesInWindow = 0;
};
// The state the claim changes, taken before the advance.
inline FireClaim claimSnapshot(const LoopRecord& l, const DeviceCounters& dev) {
  return FireClaim{l.lastRun, l.nextRun, l.firesToday, dev.firesInWindow};
}
// The advance itself: `nextRun` is the next occurrence the device computed.
inline void claimFire(LoopRecord& l, DeviceCounters& dev, uint64_t nowEpoch, uint64_t nextRun) {
  l.lastRun = nowEpoch;
  l.nextRun = nextRun;
  l.firesToday++;
  dev.firesInWindow++;
}
// The advance did not persist: put everything back as it was before the claim.
inline void undoClaim(LoopRecord& l, DeviceCounters& dev, const FireClaim& c) {
  l.lastRun = c.lastRun;
  l.nextRun = c.nextRun;
  l.firesToday = c.firesToday;
  dev.firesInWindow = c.firesInWindow;
}
// The clock just landed (boot-relative `oldNow` -> real `realNow`): the nextRun for
// an armed one-shot Once that PRESERVES its remaining delay across the jump, instead
// of resetting to the full interval. A Once that already failed a pre-sync fire
// (consecFails > 0) keeps its short retry (realNow + kWakeupRetrySec); otherwise it
// keeps whatever delay remained (realNow + (nextRun - oldNow), floored at 1s). Both
// `nextRun` and `oldNow` are in the same boot-relative base, so their difference is
// the true remaining delay regardless of the absolute epoch jump.
uint64_t onceRebaseNextRun(const LoopRecord& l, uint64_t realNow, uint64_t oldNow);
bool isSemanticRepeat(const LoopRecord& l, int maxRepeats);
uint64_t fnv64(const std::string& s);

// --- serialization (pure, ArduinoJson) -------------------------------------
std::string dumpLoops(const std::vector<LoopRecord>& loops);
bool        loadLoops(const std::string& json, std::vector<LoopRecord>& out);

// --- /api/wakeups contract (pure; the read surface shared with lane N1) ------
// The wake-up view of the loop table: ONLY Once loops, plus the arm state and the
// owner's approval mode. Stable JSON contract (see docs/tools-and-commands.md):
//   {
//     "approvalMode": "auto" | "ask",   // the "Wake-ups: ask me first" policy
//     "armed":   <int>,                 // enabled wakeups right now
//     "maxArmed":<int>,                 // kWakeupMaxPending
//     "wakeups": [ {
//        "id","name","note",            // note = the prompt fired on wake
//        "createdBy":"agent"|"owner",
//        "enabled","approved",
//        "pending": <bool>,             // enabled && !approved (awaiting the card)
//        "nextRun": <epoch s>, "inSec": <int, >=0>,
//        "lastResult":"none|ok|fail|skipped|paused"
//     } ],
//     "quietEnd": <int, minute of day>   // the owner's quiet-hours-end setting
//   }                                    // (self-wakeups fire at it; 0xFFFF => omit)
// `nowEpoch` lets the pure function report `inSec` without a clock dep (0 => omit).
std::string dumpWakeupsApi(const std::vector<LoopRecord>& loops,
                           bool wakeupsAskFirst, uint64_t nowEpoch = 0,
                           uint16_t quietEndMinute = 0xFFFFu);

}  // namespace orch
}  // namespace nimbus
