#include <unity.h>

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "nimbus/orch/loops.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

// --- civil math ------------------------------------------------------------

static void test_civil_roundtrip() {
  // 2026-07-14 -> day number -> back.
  uint32_t d = daysFromCivil(2026, 7, 14);
  CivilTime c = civilFromDays(d);
  TEST_ASSERT_EQUAL_INT(2026, c.year);
  TEST_ASSERT_EQUAL_INT(7, c.month);
  TEST_ASSERT_EQUAL_INT(14, c.day);
  // epoch day 0 = 1970-01-01 = Thursday (wday 4).
  CivilTime e = civilFromDays(0);
  TEST_ASSERT_EQUAL_INT(1970, e.year);
  TEST_ASSERT_EQUAL_INT(1, e.month);
  TEST_ASSERT_EQUAL_INT(1, e.day);
  TEST_ASSERT_EQUAL_INT(4, e.wday);
  // 2026-07-14 is a Tuesday (wday 2).
  TEST_ASSERT_EQUAL_INT(2, c.wday);
}

// --- interval ---------------------------------------------------------------

static void test_next_interval() {
  SchedSpec s; s.kind = SchedKind::Interval; s.intervalSec = 3600;
  TEST_ASSERT_EQUAL_UINT64(1000 + 3600, nextIntervalEpoch(s, 1000));
}

static void test_is_due() {
  TEST_ASSERT_FALSE(isDue(0, 100));          // nextRun 0 = never
  TEST_ASSERT_FALSE(isDue(200, 100));        // future
  TEST_ASSERT_TRUE(isDue(100, 100));         // exactly due
  TEST_ASSERT_TRUE(isDue(100, 150));         // overdue
}

// --- wall clock (Daily / Weekly), strictly-after + no-backfill -------------

static CivilTime at(int y, int mo, int d, int h, int mi) {
  CivilTime c; c.year = y; c.month = mo; c.day = d; c.hour = h; c.min = mi; c.sec = 0;
  c.wday = (int)((daysFromCivil(y, mo, d) + 4) % 7);
  return c;
}

static void test_daily_same_day_vs_tomorrow() {
  SchedSpec s; s.kind = SchedKind::Daily; s.minuteOfDay = 8 * 60 + 30;  // 08:30
  // now 07:00 -> fires today 08:30
  CivilTime n1 = nextWallClockLocal(s, at(2026, 7, 14, 7, 0));
  TEST_ASSERT_EQUAL_INT(14, n1.day); TEST_ASSERT_EQUAL_INT(8, n1.hour); TEST_ASSERT_EQUAL_INT(30, n1.min);
  // now 08:30 exactly -> NOT strictly after -> tomorrow 08:30 (no double-fire)
  CivilTime n2 = nextWallClockLocal(s, at(2026, 7, 14, 8, 30));
  TEST_ASSERT_EQUAL_INT(15, n2.day); TEST_ASSERT_EQUAL_INT(8, n2.hour);
  // now 09:00 -> tomorrow (across midnight, month boundary sanity)
  CivilTime n3 = nextWallClockLocal(s, at(2026, 7, 31, 9, 0));
  TEST_ASSERT_EQUAL_INT(8, n3.month); TEST_ASSERT_EQUAL_INT(1, n3.day);  // -> Aug 1
}

static void test_weekly_next_matching_day() {
  SchedSpec s; s.kind = SchedKind::Weekly; s.minuteOfDay = 9 * 60;  // 09:00
  s.weekMask = (1u << 1) | (1u << 3);  // Mon + Wed
  // 2026-07-14 is Tuesday 07:00 -> next Mon/Wed at 09:00 is Wed 2026-07-15
  CivilTime n = nextWallClockLocal(s, at(2026, 7, 14, 7, 0));
  TEST_ASSERT_EQUAL_INT(15, n.day);  // Wednesday
  TEST_ASSERT_EQUAL_INT(3, n.wday);
  TEST_ASSERT_EQUAL_INT(9, n.hour);
}

// --- parseSpec -------------------------------------------------------------

static bool parse(const char* json, SchedSpec& out, std::string& err) {
  JsonDocument d; deserializeJson(d, json);
  LoopCaps caps;
  return parseSpec(d.as<JsonObjectConst>(), caps, out, err);
}

static void test_parse_valid_and_invalid() {
  SchedSpec s; std::string err;
  TEST_ASSERT_TRUE(parse(R"({"kind":"interval","every_seconds":3600})", s, err));
  TEST_ASSERT_EQUAL_UINT32(3600, s.intervalSec);
  // below the 300 s floor -> rejected
  TEST_ASSERT_FALSE(parse(R"({"kind":"interval","every_seconds":60})", s, err));
  // daily
  TEST_ASSERT_TRUE(parse(R"({"kind":"daily","at":"08:30"})", s, err));
  TEST_ASSERT_EQUAL_INT(SchedKind::Daily, (int)s.kind);
  TEST_ASSERT_EQUAL_UINT16(510, s.minuteOfDay);
  // bad time
  TEST_ASSERT_FALSE(parse(R"({"kind":"daily","at":"25:00"})", s, err));
  // weekly needs days
  TEST_ASSERT_FALSE(parse(R"({"kind":"weekly","at":"09:00","days":[]})", s, err));
  TEST_ASSERT_TRUE(parse(R"({"kind":"weekly","at":"09:00","days":["mon","fri"]})", s, err));
  TEST_ASSERT_EQUAL_UINT8((1u << 1) | (1u << 5), s.weekMask);
  // unknown kind
  TEST_ASSERT_FALSE(parse(R"({"kind":"hourly"})", s, err));
}

// --- evaluate() decision table ---------------------------------------------

static LoopRecord dueLoop() {
  LoopRecord l;
  l.id = "lp000001"; l.enabled = true; l.approved = true;
  l.sched.kind = SchedKind::Interval; l.sched.intervalSec = 3600;
  l.nextRun = 100;  // due at now>=100
  return l;
}

static void test_evaluate_decisions() {
  LoopCaps caps; DeviceCounters dev;
  const uint64_t now = 200;

  // happy path: due, enabled, approved, allowed, under caps -> Fire
  TEST_ASSERT_EQUAL_INT(FireDecision::Fire, (int)evaluate(dueLoop(), dev, caps, now, true, true));

  { LoopRecord l = dueLoop(); l.enabled = false;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedDisabled, (int)evaluate(l, dev, caps, now, true, true)); }
  { LoopRecord l = dueLoop(); l.approved = false;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedUnapproved, (int)evaluate(l, dev, caps, now, true, true)); }
  { LoopRecord l = dueLoop(); l.consecFails = caps.maxConsecFails;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedConsecFails, (int)evaluate(l, dev, caps, now, true, true)); }
  { LoopRecord l = dueLoop(); l.sched.kind = SchedKind::Daily;   // needs a clock
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedNoClock, (int)evaluate(l, dev, caps, now, false, true)); }
  { LoopRecord l = dueLoop(); l.sched.kind = SchedKind::Weekly;  // also needs a clock
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedNoClock, (int)evaluate(l, dev, caps, now, false, true)); }
  { LoopRecord l = dueLoop(); l.sched.kind = SchedKind::Once;    // epoch-relative: fires w/o a clock
    TEST_ASSERT_EQUAL_INT(FireDecision::Fire, (int)evaluate(l, dev, caps, now, false, true)); }
  // Interval likewise fires with no clock (unchanged; guards the class both ways).
  TEST_ASSERT_EQUAL_INT(FireDecision::Fire, (int)evaluate(dueLoop(), dev, caps, now, false, true));
  { LoopRecord l = dueLoop(); l.nextRun = 500;                   // not yet due
    TEST_ASSERT_EQUAL_INT(FireDecision::SkipNotDue, (int)evaluate(l, dev, caps, now, true, true)); }
  { LoopRecord l = dueLoop();                                    // chat revoked
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedChatRevoked, (int)evaluate(l, dev, caps, now, true, false)); }
  { LoopRecord l = dueLoop(); l.firesToday = (uint16_t)caps.maxFiresPerDay;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedLoopFires, (int)evaluate(l, dev, caps, now, true, true)); }
  { LoopRecord l = dueLoop(); l.tokensToday = caps.maxTokensPerDay;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedLoopTokens, (int)evaluate(l, dev, caps, now, true, true)); }
  { DeviceCounters d2; d2.firesInWindow = (uint16_t)caps.devFiresWindow;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedRateWindow, (int)evaluate(dueLoop(), d2, caps, now, true, true)); }
  { DeviceCounters d2; d2.tokensToday = caps.devTokensPerDay;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedDeviceTokens, (int)evaluate(dueLoop(), d2, caps, now, true, true)); }
}

// --- clock-safe rollover (the reboot-wipe regression) ----------------------

static void test_clock_safe_rollover() {
  LoopRecord l; l.firesToday = 5; l.tokensToday = 9000; l.lastSyncedDay = 20649;

  // invalid clock -> NEVER roll (reboot mid-day must not wipe the ceiling)
  rollDayIfNeeded(l, 0, false);
  TEST_ASSERT_EQUAL_UINT16(5, l.firesToday);
  TEST_ASSERT_EQUAL_UINT32(20649, l.lastSyncedDay);

  // same wall-day, valid clock -> keep (a reboot rejoining the same day)
  rollDayIfNeeded(l, 20649, true);
  TEST_ASSERT_EQUAL_UINT16(5, l.firesToday);

  // a genuine new wall-day -> reset
  rollDayIfNeeded(l, 20650, true);
  TEST_ASSERT_EQUAL_UINT16(0, l.firesToday);
  TEST_ASSERT_EQUAL_UINT32(0, l.tokensToday);
  TEST_ASSERT_EQUAL_UINT32(20650, l.lastSyncedDay);

  // first-ever sync (lastSyncedDay 0) -> adopt, don't wipe carried counters
  LoopRecord fresh; fresh.firesToday = 3; fresh.lastSyncedDay = 0;
  rollDayIfNeeded(fresh, 20650, true);
  TEST_ASSERT_EQUAL_UINT16(3, fresh.firesToday);
  TEST_ASSERT_EQUAL_UINT32(20650, fresh.lastSyncedDay);
}

// --- fire-result state machine ---------------------------------------------

// ---- timezone-change day adoption (adoptLocalDay) ---------------------------
// A tz edit moves the local CALENDAR, not time. The counters must survive the
// move in both directions and the next REAL midnight must still roll them.

static void test_adopt_westward_then_real_midnight_rolls() {
  LoopRecord l; l.firesToday = 3; l.tokensToday = 4000; l.lastSyncedDay = 20650;
  adoptLocalDay(l, 20649);                 // e.g. UTC -> US/Pacific near midnight
  TEST_ASSERT_EQUAL_UINT32(20649, l.lastSyncedDay);
  TEST_ASSERT_EQUAL_UINT16(3, l.firesToday);      // budget-neutral
  TEST_ASSERT_EQUAL_UINT32(4000, l.tokensToday);
  rollDayIfNeeded(l, 20649, true);         // still the same (new) local day
  TEST_ASSERT_EQUAL_UINT16(3, l.firesToday);
  rollDayIfNeeded(l, 20650, true);         // the next REAL local midnight
  TEST_ASSERT_EQUAL_UINT16(0, l.firesToday);
  TEST_ASSERT_EQUAL_UINT32(0, l.tokensToday);
  TEST_ASSERT_EQUAL_UINT32(20650, l.lastSyncedDay);
}

static void test_adopt_eastward_keeps_counters() {
  LoopRecord l; l.firesToday = 6; l.tokensToday = 12000; l.lastSyncedDay = 20650;
  adoptLocalDay(l, 20651);                 // eastward: the local day jumped ahead
  TEST_ASSERT_EQUAL_UINT32(20651, l.lastSyncedDay);
  TEST_ASSERT_EQUAL_UINT16(6, l.firesToday);      // NO free daily budget
  rollDayIfNeeded(l, 20651, true);         // same adopted day -> no roll
  TEST_ASSERT_EQUAL_UINT16(6, l.firesToday);
  rollDayIfNeeded(l, 20652, true);         // real next midnight -> rolls
  TEST_ASSERT_EQUAL_UINT16(0, l.firesToday);
}

// Documents the hazard adoptLocalDay exists for: without adoption, a westward
// tz change leaves lastSyncedDay AHEAD of the calendar and the strict-`>` roll
// never fires at the (earlier) new day number - counters stall.
static void test_westward_without_adopt_stalls() {
  LoopRecord l; l.firesToday = 3; l.lastSyncedDay = 20650;
  rollDayIfNeeded(l, 20649, true);         // westward day, no adoption
  TEST_ASSERT_EQUAL_UINT16(3, l.firesToday);      // did NOT roll
  TEST_ASSERT_EQUAL_UINT32(20650, l.lastSyncedDay);  // frame still ahead
}

static void test_on_fire_result() {
  LoopRecord l;
  TokenUsage u; u.add(1000, 200);

  onFireResult(l, true, u, 0xABCD, 500);
  TEST_ASSERT_EQUAL_INT(LastResult::Ok, (int)l.lastResult);
  TEST_ASSERT_EQUAL_UINT32(1200, l.tokensToday);
  TEST_ASSERT_EQUAL_UINT8(0, l.consecFails);
  TEST_ASSERT_EQUAL_UINT8(0, l.repeatRun);       // first reply, no repeat yet

  onFireResult(l, true, u, 0xABCD, 600);          // identical reply -> repeat++
  TEST_ASSERT_EQUAL_UINT8(1, l.repeatRun);
  TEST_ASSERT_EQUAL_UINT32(2400, l.tokensToday);  // accumulates

  onFireResult(l, false, u, 0, 700);              // failure -> consecFails++, repeat untouched
  TEST_ASSERT_EQUAL_INT(LastResult::Fail, (int)l.lastResult);
  TEST_ASSERT_EQUAL_UINT8(1, l.consecFails);
  TEST_ASSERT_EQUAL_UINT8(1, l.repeatRun);

  onFireResult(l, true, u, 0x1234, 800);          // new reply -> repeat resets, consecFails resets
  TEST_ASSERT_EQUAL_UINT8(0, l.consecFails);
  TEST_ASSERT_EQUAL_UINT8(0, l.repeatRun);

  // semantic-repeat gate
  LoopRecord r; r.repeatRun = 5;
  TEST_ASSERT_TRUE(isSemanticRepeat(r, 5));
  TEST_ASSERT_FALSE(isSemanticRepeat(r, 6));
}

// CUM-404/403: a memory DEFER is not a fire attempt - it must not roll the outcome
// (consecFails / daily fire / semantic-repeat). Prove the class rule at the seam:
// fireWasAttempted decides whether the tick counts the outcome at all. It is FALSE
// only for a deferred outcome (whatever ok is) and TRUE for every real attempt, so
// the tick routes a defer AWAY from onFireResult and a real failure INTO it.
static void test_memory_defer_is_not_a_fire_attempt() {
  FireOutcome deferred; deferred.deferred = true; deferred.ok = false;
  FireOutcome failed;   failed.deferred = false; failed.ok = false;
  FireOutcome okRun;    okRun.deferred = false; okRun.ok = true;
  TEST_ASSERT_FALSE(fireWasAttempted(deferred));   // defer: retry, count nothing
  TEST_ASSERT_TRUE(fireWasAttempted(failed));      // real failure: rolls the breaker
  TEST_ASSERT_TRUE(fireWasAttempted(okRun));       // success: counts

  // The counting primitive the tick reaches ONLY for a real attempt: a genuine fire
  // failure rolls consecFails (so chronic real failures still auto-pause), while an
  // ok run resets it. The tick never calls this on a defer (fireWasAttempted==false).
  LoopRecord l; l.consecFails = 1; l.firesToday = 3;
  TokenUsage u;
  onFireResult(l, /*ok=*/false, u, 0, 700);
  TEST_ASSERT_EQUAL_UINT8(2, l.consecFails);        // real failure advanced the breaker
  onFireResult(l, /*ok=*/true, u, 0x99, 800);
  TEST_ASSERT_EQUAL_UINT8(0, l.consecFails);        // a real success reset it
}

// --- persistence round-trip -------------------------------------------------

static void test_persistence_roundtrip() {
  std::vector<LoopRecord> loops;
  LoopRecord a; a.id = "lpaaaa01"; a.name = "digest"; a.prompt = "summarize my day";
  a.chatId = "12345"; a.sched.kind = SchedKind::Daily; a.sched.minuteOfDay = 1290;  // 21:30
  a.createdBy = CreatedBy::Agent; a.approved = false; a.enabled = true;
  a.pauseReason = PauseReason::ChatRevoked;   // survives a reboot -> the pane can still say why
  a.nextRun = 1800000000ULL; a.firesToday = 2; a.tokensToday = 5000; a.consecFails = 1;
  a.lastReplyHash = 0xDEADBEEFCAFEULL; a.repeatRun = 1; a.lastSyncedDay = 20650;
  LoopRecord b; b.id = "lpbbbb02"; b.name = "watch"; b.prompt = "check the build";
  b.sched.kind = SchedKind::Interval; b.sched.intervalSec = 7200;
  loops.push_back(a); loops.push_back(b);

  std::string json = dumpLoops(loops);
  std::vector<LoopRecord> back;
  TEST_ASSERT_TRUE(loadLoops(json, back));
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)back.size());

  const LoopRecord& r = back[0];
  TEST_ASSERT_EQUAL_STRING("lpaaaa01", r.id.c_str());
  TEST_ASSERT_EQUAL_STRING("summarize my day", r.prompt.c_str());
  TEST_ASSERT_EQUAL_INT(SchedKind::Daily, (int)r.sched.kind);
  TEST_ASSERT_EQUAL_UINT16(1290, r.sched.minuteOfDay);
  TEST_ASSERT_EQUAL_INT(CreatedBy::Agent, (int)r.createdBy);
  TEST_ASSERT_FALSE(r.approved);
  TEST_ASSERT_EQUAL_INT(PauseReason::ChatRevoked, (int)r.pauseReason);
  TEST_ASSERT_EQUAL_UINT64(1800000000ULL, r.nextRun);
  TEST_ASSERT_EQUAL_UINT32(5000, r.tokensToday);
  TEST_ASSERT_EQUAL_UINT64(0xDEADBEEFCAFEULL, r.lastReplyHash);
  TEST_ASSERT_EQUAL_UINT32(20650, r.lastSyncedDay);
  TEST_ASSERT_EQUAL_UINT32(7200, back[1].sched.intervalSec);

  // empty input = zero loops, not an error
  std::vector<LoopRecord> none;
  TEST_ASSERT_TRUE(loadLoops("", none));
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)none.size());
}


// ---- W20: one-shot wakeups --------------------------------------------------

// The once spec has its OWN bounds (2 min..7 days) and is exempt from the
// recurring 5-min-x-6h interval floor - "check back in 30 minutes" is its job.
static void test_once_spec_parses_with_own_bounds() {
  LoopCaps caps;
  SchedSpec sp; std::string err;
  JsonDocument d;
  d["kind"] = "once"; d["in_seconds"] = 1800;
  TEST_ASSERT_TRUE(parseSpec(d.as<ArduinoJson::JsonObjectConst>(), caps, sp, err));
  TEST_ASSERT_EQUAL((int)SchedKind::Once, (int)sp.kind);
  TEST_ASSERT_EQUAL(1800, sp.intervalSec);
  d["in_seconds"] = 60;                          // below the 2-min floor
  TEST_ASSERT_FALSE(parseSpec(d.as<ArduinoJson::JsonObjectConst>(), caps, sp, err));
  d["in_seconds"] = 8u * 24 * 3600;              // past 7 days: that's a routine
  TEST_ASSERT_FALSE(parseSpec(d.as<ArduinoJson::JsonObjectConst>(), caps, sp, err));
}

// Approval policy in one place: agent RECURRING loops await the owner; an agent
// ONCE wakeup is auto-approved (bounded single fire under the same governor).
// ⚠ Mutation-sensitive: flipping autoApproved to `!byAgent` alone goes red here.
static void test_once_wakeups_skip_owner_approval() {
  TEST_ASSERT_TRUE(autoApproved(SchedKind::Once, /*byAgent=*/true));
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Interval, true));
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Daily, true));
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Weekly, true));
  TEST_ASSERT_TRUE(autoApproved(SchedKind::Interval, false));   // owner: always
  TEST_ASSERT_TRUE(autoApproved(SchedKind::Once, false));
}

// CUM-27: the "Wake-ups: ask me first" gate table. The whole approval policy lives
// in autoApproved(); this pins every cell so a refactor can't quietly change who
// needs a card.
static void test_wakeup_ask_first_gate_table() {
  // Auto mode (shipped default): agent Once auto; owner always; agent recurring never.
  TEST_ASSERT_TRUE (autoApproved(SchedKind::Once,     true,  false));
  TEST_ASSERT_TRUE (autoApproved(SchedKind::Once,     false, false));
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Interval, true,  false));
  // Ask-first: agent Once now lands PENDING; owner still auto; recurring still pending.
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Once,     true,  true));
  TEST_ASSERT_TRUE (autoApproved(SchedKind::Once,     false, true));   // owner unaffected
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Interval, true,  true));
  TEST_ASSERT_FALSE(autoApproved(SchedKind::Weekly,   true,  true));
}

// CUM-27: the /api/wakeups contract (shared with lane N1). Only Once loops appear;
// arm state, approval mode, pending flag, and inSec are all present and correct.
static void test_wakeups_api_contract() {
  std::vector<LoopRecord> loops;
  { LoopRecord l; l.id = "lp1"; l.name = "wakeup"; l.prompt = "check the report";
    l.sched.kind = SchedKind::Once; l.sched.intervalSec = 600;
    l.createdBy = CreatedBy::Agent; l.enabled = true; l.approved = true;
    l.nextRun = 1000; l.lastResult = LastResult::Ok; loops.push_back(l); }
  { LoopRecord l; l.id = "lp2"; l.name = "wakeup"; l.prompt = "follow up";
    l.sched.kind = SchedKind::Once; l.createdBy = CreatedBy::Agent;
    l.enabled = true; l.approved = false; l.nextRun = 2000; loops.push_back(l); }
  { LoopRecord l; l.id = "lp3"; l.name = "digest"; l.sched.kind = SchedKind::Daily;
    l.enabled = true; l.approved = true; loops.push_back(l); }   // recurring: excluded

  std::string js = dumpWakeupsApi(loops, /*askFirst=*/true, /*now=*/940);
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(ArduinoJson::deserializeJson(d, js));
  TEST_ASSERT_EQUAL_STRING("ask", d["approvalMode"]);
  TEST_ASSERT_EQUAL_INT(4, d["maxArmed"].as<int>());
  TEST_ASSERT_EQUAL_INT(2, d["armed"].as<int>());          // both Once loops enabled
  ArduinoJson::JsonArrayConst arr = d["wakeups"].as<ArduinoJson::JsonArrayConst>();
  TEST_ASSERT_EQUAL_INT(2, arr.size());                    // recurring loop excluded
  TEST_ASSERT_EQUAL_STRING("lp1", arr[0]["id"]);
  TEST_ASSERT_EQUAL_STRING("check the report", arr[0]["note"]);
  TEST_ASSERT_EQUAL_STRING("agent", arr[0]["createdBy"]);
  TEST_ASSERT_EQUAL_STRING("ok", arr[0]["lastResult"]);
  TEST_ASSERT_FALSE(arr[0]["pending"].as<bool>());
  TEST_ASSERT_EQUAL_INT(60, arr[0]["inSec"].as<int>());    // 1000 - 940
  TEST_ASSERT_TRUE(arr[1]["pending"].as<bool>());          // lp2 enabled && !approved

  // Auto mode + no clock supplied: mode string flips, inSec omitted.
  std::string js2 = dumpWakeupsApi(loops, /*askFirst=*/false, /*now=*/0);
  ArduinoJson::JsonDocument d2;
  ArduinoJson::deserializeJson(d2, js2);
  TEST_ASSERT_EQUAL_STRING("auto", d2["approvalMode"]);
  TEST_ASSERT_TRUE(d2["wakeups"][0]["inSec"].isNull());    // no clock => omitted
}

// After its single fire a wakeup retires - except ONE short retry when the turn
// itself failed (a silently lost wakeup breaks the model's follow-up promise);
// the second failure retires it.
static void test_once_after_fire_retires_with_one_retry() {
  FireOutcome ok, failed;
  ok.ok = true;
  LoopRecord l;
  l.sched.kind = SchedKind::Once;
  TEST_ASSERT_EQUAL((int)OnceAfterFire::Retire, (int)onceAfterFire(l, ok));
  l.consecFails = 1;                            // first failure just recorded
  TEST_ASSERT_EQUAL((int)OnceAfterFire::RetryShort, (int)onceAfterFire(l, failed));
  l.consecFails = 2;                            // second failure
  TEST_ASSERT_EQUAL((int)OnceAfterFire::Retire, (int)onceAfterFire(l, failed));
  l.sched.kind = SchedKind::Interval;           // recurring loops: not ours
  TEST_ASSERT_EQUAL((int)OnceAfterFire::NotOnce, (int)onceAfterFire(l, failed));
}

// CUM-826: a one-shot whose turn reached the owner and THEN failed retires at once -
// the short retry would send the same message again. Recurring loops keep their next
// slot after such a fire (no early re-fire), while a failed fire that asked for a
// retry (the dream's idempotent pre-work) and reached nobody still retries soon.
static void test_a_fire_that_answered_then_failed_is_never_run_again_early() {
  FireOutcome answered;
  answered.answered = true;
  answered.retryAfterSec = 120;
  LoopRecord l;
  l.sched.kind = SchedKind::Once;
  l.consecFails = 1;   // its failure just recorded
  TEST_ASSERT_EQUAL((int)OnceAfterFire::Retire, (int)onceAfterFire(l, answered));
  TEST_ASSERT_FALSE(retriesSoon(answered));
  FireOutcome quiet;   // failed before it reached anyone
  quiet.retryAfterSec = 120;
  TEST_ASSERT_EQUAL((int)OnceAfterFire::RetryShort, (int)onceAfterFire(l, quiet));
  TEST_ASSERT_TRUE(retriesSoon(quiet));
  FireOutcome okRun;   // a served fire never retries
  okRun.ok = true;
  okRun.retryAfterSec = 120;
  TEST_ASSERT_FALSE(retriesSoon(okRun));
  FireOutcome noAsk;   // a failure that asked for no retry keeps its next slot
  TEST_ASSERT_FALSE(retriesSoon(noAsk));
  // Lane E2-COPYB (the copy pass's row background:routine.answered_failure_*): a one-shot that reached the owner and
  // then failed is retired and logged, and nothing more is said (the reminder already arrived); both engines' loops
  // and the hosted daemon follow it (nimbusd tests/test_hosted_schedule.cpp: no alert, one log line). One dropped
  // before it reached anyone is said by who created it (third read): the owner's own reminder, or the assistant's.
  LoopRecord mine, its;
  mine.createdBy = CreatedBy::Owner;
  mine.name = "call Sam";
  its.createdBy = CreatedBy::Agent;
  its.name = "the parcel";
  TEST_ASSERT_EQUAL_STRING("Your reminder \"call Sam\" couldn't be delivered, so it was cancelled. If you still need it, "
                           "set it again. (ref L02)",
                           droppedOneShotLine(mine).c_str());
  TEST_ASSERT_TRUE(droppedOneShotLine(its).find("The assistant planned to get back to you about \"the parcel\"") == 0);
}

// W22: /remind's duration parser. Bare number = minutes; s/m/h/d units;
// malformed -> -1; over 7 days -> just past the ceiling so the caller rejects.
static void test_parse_duration_secs() {
  using nimbus::orch::parseDurationSecs;
  TEST_ASSERT_EQUAL(30 * 60, parseDurationSecs("30m"));
  TEST_ASSERT_EQUAL(30 * 60, parseDurationSecs("30"));        // bare = minutes
  TEST_ASSERT_EQUAL(45, parseDurationSecs("45s"));
  TEST_ASSERT_EQUAL(2 * 3600, parseDurationSecs("2h"));
  TEST_ASSERT_EQUAL(24 * 3600, parseDurationSecs("1d"));
  TEST_ASSERT_EQUAL(90 * 60, parseDurationSecs("90MIN"));     // case-insensitive
  // Malformed / empty / unknown unit -> -1.
  TEST_ASSERT_EQUAL(-1, parseDurationSecs(""));
  TEST_ASSERT_EQUAL(-1, parseDurationSecs("soon"));
  TEST_ASSERT_EQUAL(-1, parseDurationSecs("m"));              // no number
  TEST_ASSERT_EQUAL(-1, parseDurationSecs("30w"));            // unknown unit
  TEST_ASSERT_EQUAL(-1, parseDurationSecs("0m"));             // zero rejected
  // Over the 7-day ceiling saturates to just past it (never overflows) so the
  // /remind bounds check refuses it deterministically.
  TEST_ASSERT_EQUAL(7 * 24 * 3600 + 1, parseDurationSecs("8d"));
  TEST_ASSERT_EQUAL(7 * 24 * 3600 + 1, parseDurationSecs("99999999999d"));
}

static void test_clamp_loop_caps() {
  LoopCaps def;  // caps.h defaults
  // No overrides (all 0): identity.
  LoopCaps id = clampLoopCaps(def, LoopCapOverrides{});
  TEST_ASSERT_EQUAL_INT(def.maxCount, id.maxCount);
  TEST_ASSERT_EQUAL_UINT32(def.minIntervalSec, id.minIntervalSec);
  TEST_ASSERT_EQUAL_INT(def.maxFiresPerDay, id.maxFiresPerDay);
  TEST_ASSERT_EQUAL_UINT32(def.maxTokensPerDay, id.maxTokensPerDay);

  // Stricter overrides win: fewer loops, longer interval, lower ceilings.
  LoopCapOverrides strict;
  strict.maxCount        = 3;
  strict.minIntervalSec  = 600;      // longer than the 300 default (stricter)
  strict.maxFiresPerDay  = 10;
  strict.maxTokensPerDay = 50000;
  strict.devTokensPerDay = 100000;
  strict.devFiresWindow  = 2;
  strict.maxConsecFails  = 2;
  strict.maxRepeats      = 3;
  LoopCaps t = clampLoopCaps(def, strict);
  TEST_ASSERT_EQUAL_INT(3, t.maxCount);
  TEST_ASSERT_EQUAL_UINT32(600, t.minIntervalSec);
  TEST_ASSERT_EQUAL_INT(10, t.maxFiresPerDay);
  TEST_ASSERT_EQUAL_UINT32(50000, t.maxTokensPerDay);
  TEST_ASSERT_EQUAL_UINT32(100000, t.devTokensPerDay);
  TEST_ASSERT_EQUAL_INT(2, t.devFiresWindow);
  TEST_ASSERT_EQUAL_INT(2, t.maxConsecFails);
  TEST_ASSERT_EQUAL_INT(3, t.maxRepeats);

  // Looser overrides are ignored (owner may only TIGHTEN, never loosen).
  LoopCapOverrides loose;
  loose.maxCount        = 999;       // more loops -> ignored
  loose.minIntervalSec  = 60;        // faster than 300 -> ignored (shorter = looser)
  loose.maxFiresPerDay  = 1000;
  loose.maxTokensPerDay = 9999999;
  loose.devTokensPerDay = 9999999;
  loose.devFiresWindow  = 100;
  LoopCaps l = clampLoopCaps(def, loose);
  TEST_ASSERT_EQUAL_INT(def.maxCount, l.maxCount);
  TEST_ASSERT_EQUAL_UINT32(def.minIntervalSec, l.minIntervalSec);
  TEST_ASSERT_EQUAL_INT(def.maxFiresPerDay, l.maxFiresPerDay);
  TEST_ASSERT_EQUAL_UINT32(def.maxTokensPerDay, l.maxTokensPerDay);
  TEST_ASSERT_EQUAL_UINT32(def.devTokensPerDay, l.devTokensPerDay);
  TEST_ASSERT_EQUAL_INT(def.devFiresWindow, l.devFiresWindow);

  // Mixed: one stricter, one looser -> each resolved independently.
  LoopCapOverrides mix;
  mix.maxCount = 2;        // stricter
  mix.maxFiresPerDay = 99; // looser -> ignored
  LoopCaps m = clampLoopCaps(def, mix);
  TEST_ASSERT_EQUAL_INT(2, m.maxCount);
  TEST_ASSERT_EQUAL_INT(def.maxFiresPerDay, m.maxFiresPerDay);
}

// --- CUM-403: the scheduler gates the Routines pane must make visible ---------

// A wall-clock routine created while the clock is unsynced defers (BlockedNoClock,
// never silently "idle"), then recomputes its next fire and runs once time lands.
static void test_wallclock_defers_unsynced_then_recovers() {
  LoopCaps caps; DeviceCounters dev;
  LoopRecord l; l.id = "lpwc0001"; l.enabled = true; l.approved = true;
  l.sched.kind = SchedKind::Daily; l.sched.minuteOfDay = 8 * 60 + 30;  // 08:30 local
  l.nextRun = 0;   // exactly what createLoop stores when clockValid() is false

  const uint64_t someNow = 1700000000ULL;
  TEST_ASSERT_EQUAL_INT(FireDecision::BlockedNoClock,
                        (int)evaluate(l, dev, caps, someNow, /*clockValid=*/false, true));

  // Clock lands: the device recomputes nextRun from the next local 08:30. Reproduce
  // that pure step in UTC civil space (the device uses libc; the math is identical).
  CivilTime nowC = civilFromDays((uint32_t)(someNow / 86400));
  const uint32_t rem = (uint32_t)(someNow % 86400);
  nowC.hour = rem / 3600; nowC.min = (rem % 3600) / 60; nowC.sec = rem % 60;
  CivilTime fire = nextWallClockLocal(l.sched, nowC);
  const uint64_t fireEpoch =
      (uint64_t)daysFromCivil(fire.year, (unsigned)fire.month, (unsigned)fire.day) * 86400ULL +
      (uint64_t)fire.hour * 3600ULL + (uint64_t)fire.min * 60ULL;
  TEST_ASSERT_TRUE(fireEpoch > someNow);   // strictly future - no backfill burst on sync
  l.nextRun = fireEpoch;

  // Clock valid, before the fire time: scheduled (not blocked). At the fire time: fires.
  TEST_ASSERT_EQUAL_INT(FireDecision::SkipNotDue,
                        (int)evaluate(l, dev, caps, someNow, true, true));
  TEST_ASSERT_EQUAL_INT(FireDecision::Fire,
                        (int)evaluate(l, dev, caps, fireEpoch, true, true));
}

// Each governor cap blocks a fire, then its daily/window rollover resets and the
// routine fires again - the "silently exhausted governor" path, now testable.
static void test_caps_block_then_reset() {
  LoopCaps caps;

  { DeviceCounters dev; LoopRecord l = dueLoop();     // per-loop daily fire ceiling
    l.firesToday = (uint16_t)caps.maxFiresPerDay; l.lastSyncedDay = 20649;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedLoopFires,
                          (int)evaluate(l, dev, caps, 200, true, true));
    rollDayIfNeeded(l, 20650, true);                  // next real wall-day
    TEST_ASSERT_EQUAL_UINT16(0, l.firesToday);
    TEST_ASSERT_EQUAL_INT(FireDecision::Fire,
                          (int)evaluate(l, dev, caps, 200, true, true)); }

  { DeviceCounters dev; dev.firesInWindow = (uint16_t)caps.devFiresWindow;  // rate window
    dev.windowStart = 1000;
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedRateWindow,
                          (int)evaluate(dueLoop(), dev, caps, 1100, true, true));
    rollDeviceDayIfNeeded(dev, caps, 0, 1000 + caps.windowSec, false);  // window elapsed
    TEST_ASSERT_EQUAL_UINT16(0, dev.firesInWindow);
    TEST_ASSERT_EQUAL_INT(FireDecision::Fire,
                          (int)evaluate(dueLoop(), dev, caps, 1000 + caps.windowSec, true, true)); }

  { DeviceCounters dev; dev.tokensToday = caps.devTokensPerDay; dev.dayNumber = 20649;  // device tokens
    TEST_ASSERT_EQUAL_INT(FireDecision::BlockedDeviceTokens,
                          (int)evaluate(dueLoop(), dev, caps, 200, true, true));
    rollDeviceDayIfNeeded(dev, caps, 20650, 200, true);
    TEST_ASSERT_EQUAL_UINT32(0, dev.tokensToday);
    TEST_ASSERT_EQUAL_INT(FireDecision::Fire,
                          (int)evaluate(dueLoop(), dev, caps, 200, true, true)); }
}

// An agent-created recurring routine is blocked until the owner approves it.
static void test_approval_gate() {
  LoopCaps caps; DeviceCounters dev;
  LoopRecord l = dueLoop(); l.createdBy = CreatedBy::Agent; l.approved = false;
  TEST_ASSERT_EQUAL_INT(FireDecision::BlockedUnapproved,
                        (int)evaluate(l, dev, caps, 200, true, true));
  l.approved = true;   // owner approves -> it can fire
  TEST_ASSERT_EQUAL_INT(FireDecision::Fire,
                        (int)evaluate(l, dev, caps, 200, true, true));
}

// Every FireDecision and PauseReason maps to a real slug + a copy-clean sentence.
// A new enum value with no mapping FAILS here (test the class, not the instance).
static void test_reason_mappings_cover_every_case() {
  auto clean = [](const char* c) {
    std::string s(c);
    TEST_ASSERT_TRUE(s.find(" - ") == std::string::npos);            // no space-hyphen-space
    TEST_ASSERT_TRUE(s.find("\xE2\x80\x94") == std::string::npos);   // no em dash (U+2014)
  };
  const FireDecision all[] = {
    FireDecision::Fire, FireDecision::SkipNotDue, FireDecision::BlockedDisabled,
    FireDecision::BlockedUnapproved, FireDecision::BlockedChatRevoked,
    FireDecision::BlockedConsecFails, FireDecision::BlockedLoopFires,
    FireDecision::BlockedLoopTokens, FireDecision::BlockedDeviceTokens,
    FireDecision::BlockedRateWindow, FireDecision::BlockedNoClock,
  };
  for (FireDecision d : all) {
    const char* slug = fireReasonSlug(d);
    const char* text = fireReasonText(d);
    TEST_ASSERT_TRUE(std::strlen(slug) > 0);
    TEST_ASSERT_TRUE(std::strcmp(slug, "unknown") != 0);   // every value has a real slug
    clean(text);
    if (d == FireDecision::Fire || d == FireDecision::SkipNotDue)
      TEST_ASSERT_EQUAL_UINT(0, (unsigned)std::strlen(text));   // nothing wrong -> no text
    else
      TEST_ASSERT_TRUE(std::strlen(text) > 0);                 // a block always explains itself
  }
  const PauseReason ps[] = { PauseReason::None, PauseReason::Owner,
    PauseReason::ConsecFails, PauseReason::LoopTokens, PauseReason::ChatRevoked,
    PauseReason::Repeated };
  for (PauseReason p : ps) {
    TEST_ASSERT_TRUE(std::strlen(pauseReasonSlug(p)) > 0);
    TEST_ASSERT_TRUE(std::strlen(pauseReasonText(p)) > 0);
    clean(pauseReasonText(p));
  }
}

// A one-shot Once that fired pre-clock-sync and FAILED holds a 5-minute retry.
// When the clock lands, onceRebaseNextRun must KEEP that ~300s retry, not reset it
// to the full interval (which could push it up to 7 days out).
static void test_once_rebase_preserves_retry_across_sync() {
  const uint64_t realNow = 1700000000ULL;

  // Failed pre-sync fire: RetryShort set nextRun = bootNow + kWakeupRetrySec.
  LoopRecord l; l.sched.kind = SchedKind::Once; l.sched.intervalSec = 7 * 24 * 3600;
  l.enabled = true; l.approved = true; l.consecFails = 1;
  const uint64_t bootNow = 95;                       // boot-relative seconds
  l.nextRun = bootNow + kWakeupRetrySec;             // 395 (the RetryShort deadline)
  const uint64_t nr = onceRebaseNextRun(l, realNow, bootNow);
  TEST_ASSERT_EQUAL_UINT64(realNow + kWakeupRetrySec, nr);   // ~300s out, NOT +7d
  TEST_ASSERT_EQUAL_UINT64(kWakeupRetrySec, nr - realNow);

  // Armed-but-not-yet-fired Once (consecFails 0): preserve the remaining delay.
  LoopRecord a; a.sched.kind = SchedKind::Once; a.sched.intervalSec = 600;
  a.consecFails = 0; a.nextRun = 200;                        // armed at boot for t=200
  TEST_ASSERT_EQUAL_UINT64(realNow + 50, onceRebaseNextRun(a, realNow, 150));  // 50s remained
  // Deadline already passed on the old clock -> fire on the next tick (floored at 1s).
  TEST_ASSERT_EQUAL_UINT64(realNow + 1, onceRebaseNextRun(a, realNow, 500));
}

// Lane DEF: a fire deferred by the monthly spend ceiling is "skipped", never a fire and
// never lost. Every schedule kind: a recurring loop keeps its next slot; a one-time
// wakeup stays armed a short retry out (not its whole delay again), so it fires soon
// after the pause lifts. Only the first skip of a run asks for a log line.
static void test_ceiling_skip_keeps_wakeups_and_logs_once() {
  const uint64_t now = 1700000000ULL;
  for (SchedKind k : {SchedKind::Interval, SchedKind::Daily, SchedKind::Weekly, SchedKind::Once}) {
    LoopRecord l;
    l.sched.kind = k;
    l.sched.intervalSec = 3 * 24 * 3600;
    l.nextRun = now + 5000;   // the slot the pre-fire advance gave it
    l.lastResult = LastResult::Ok;
    TEST_ASSERT_TRUE(onCeilingSkip(l, now));
    TEST_ASSERT_EQUAL((int)LastResult::Skipped, (int)l.lastResult);
    TEST_ASSERT_EQUAL_UINT64(k == SchedKind::Once ? now + kWakeupRetrySec : now + 5000, l.nextRun);
    TEST_ASSERT_FALSE(onCeilingSkip(l, now + 300));   // still paused: no second log line
    TEST_ASSERT_EQUAL(0, (int)l.consecFails);          // never a failure
    TEST_ASSERT_EQUAL(0, (int)l.firesToday);           // never a fire
    // Lane E2-SAY1: a skip for the money is no longer a rule's; another error stays.
    l.lastErr = "a standing rule stops it";
    (void)onCeilingSkip(l, now);
    TEST_ASSERT_EQUAL_STRING("", l.lastErr.c_str());
    l.lastErr = "no card";
    (void)onCeilingSkip(l, now);
    TEST_ASSERT_EQUAL_STRING("no card", l.lastErr.c_str());
  }
}

// ---- C2: loops.json atomic write, a fire whose advance did not persist is skipped ----
// A scheduler model built from the device's pieces: each tick evaluates the loop, and a
// due fire is claimed by its advance, persisted to "loops.json" (a flaky store), and run
// only when that write landed. Random restarts reload the last image that landed. The
// property: every occurrence (keyed by the nextRun it was due at) runs at most once, and
// a fire never runs without its advance on flash.
namespace {
struct FlakyFile {
  std::string landed;    // what a restart reads
  uint32_t rng = 1;
  int failPct = 0;
  bool write(const std::string& v) {
    rng = rng * 1103515245u + 12345u;
    if ((int)((rng >> 16) % 100) < failPct) return false;   // tmp + rename: old file stays
    landed = v;
    return true;
  }
};

struct Run {
  std::map<uint64_t, int> fires;   // occurrence (due nextRun) -> times run
  int skipped = 0;
};

// `undo` = false is the counter-model: the advance is kept in RAM and the fire runs even
// though the write failed (the pre-C2 device).
Run simulate(uint32_t seed, int failPct, bool undo) {
  FlakyFile f;
  f.rng = seed;
  f.failPct = failPct;
  LoopCaps caps;
  caps.minIntervalSec = 60;
  caps.maxFiresPerDay = 1000;
  caps.devFiresWindow = 1000;
  std::vector<LoopRecord> loops(1);
  LoopRecord& l0 = loops[0];
  l0.id = "lp000001";
  l0.sched.kind = SchedKind::Interval;
  l0.sched.intervalSec = 60;
  l0.nextRun = 1000;
  f.landed = dumpLoops(loops);
  DeviceCounters dev;
  Run out;
  uint64_t now = 1000;
  uint32_t r = seed * 2654435761u;
  for (int tick = 0; tick < 400; ++tick, now += 20) {
    r = r * 1664525u + 1013904223u;
    if ((r >> 24) % 23 == 0) {   // a restart: RAM state is what the file held
      std::vector<LoopRecord> back;
      TEST_ASSERT_TRUE(loadLoops(f.landed, back));
      loops = back;
      dev = DeviceCounters{};
    }
    LoopRecord& l = loops[0];
    if (evaluate(l, dev, caps, now, /*clockValid=*/true, /*chatAllowed=*/true) != FireDecision::Fire)
      continue;
    const uint64_t occurrence = l.nextRun;
    const FireClaim before = claimSnapshot(l, dev);
    claimFire(l, dev, now, nextIntervalEpoch(l.sched, now));
    if (!f.write(dumpLoops(loops))) {
      if (undo) {
        undoClaim(l, dev, before);
        ++out.skipped;
        continue;
      }
    }
    out.fires[occurrence]++;
  }
  return out;
}
}  // namespace

static void test_loops_json_a_fire_whose_advance_did_not_persist_is_skipped() {
  int skippedTotal = 0, firedTotal = 0;
  for (uint32_t seed = 1; seed <= 200; ++seed) {
    const int failPct = (int)(seed % 5) * 20;   // 0..80 %
    const Run run = simulate(seed, failPct, /*undo=*/true);
    for (const auto& kv : run.fires) {
      char msg[80];
      std::snprintf(msg, sizeof(msg), "seed %u: occurrence %llu ran %d times", (unsigned)seed,
                    (unsigned long long)kv.first, kv.second);
      TEST_ASSERT_EQUAL_INT_MESSAGE(1, kv.second, msg);
      ++firedTotal;
    }
    skippedTotal += run.skipped;
    if (failPct == 0) TEST_ASSERT_EQUAL_INT(0, run.skipped);
  }
  TEST_ASSERT_TRUE(skippedTotal > 0);   // the failure legs really were exercised
  TEST_ASSERT_TRUE(firedTotal > 0);
  // The counter-model fires an occurrence twice once a write fails and a restart
  // reloads the old schedule: the class this guards.
  bool doubled = false;
  for (uint32_t seed = 1; seed <= 200 && !doubled; ++seed)
    for (const auto& kv : simulate(seed, 60, /*undo=*/false).fires) doubled = doubled || kv.second > 1;
  TEST_ASSERT_TRUE(doubled);
}

// undoClaim puts back exactly what claimFire changed.
static void test_undo_claim_restores_the_record_and_counters() {
  LoopRecord l;
  l.lastRun = 11;
  l.nextRun = 22;
  l.firesToday = 3;
  DeviceCounters dev;
  dev.firesInWindow = 4;
  const FireClaim c = claimSnapshot(l, dev);
  claimFire(l, dev, 100, 160);
  TEST_ASSERT_EQUAL_UINT64(100, l.lastRun);
  TEST_ASSERT_EQUAL_UINT64(160, l.nextRun);
  TEST_ASSERT_EQUAL_UINT16(4, l.firesToday);
  TEST_ASSERT_EQUAL_UINT16(5, dev.firesInWindow);
  undoClaim(l, dev, c);
  TEST_ASSERT_EQUAL_UINT64(11, l.lastRun);
  TEST_ASSERT_EQUAL_UINT64(22, l.nextRun);
  TEST_ASSERT_EQUAL_UINT16(3, l.firesToday);
  TEST_ASSERT_EQUAL_UINT16(4, dev.firesInWindow);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_civil_roundtrip);
  RUN_TEST(test_next_interval);
  RUN_TEST(test_is_due);
  RUN_TEST(test_daily_same_day_vs_tomorrow);
  RUN_TEST(test_weekly_next_matching_day);
  RUN_TEST(test_parse_valid_and_invalid);
  RUN_TEST(test_evaluate_decisions);
  RUN_TEST(test_clock_safe_rollover);
  RUN_TEST(test_adopt_westward_then_real_midnight_rolls);
  RUN_TEST(test_adopt_eastward_keeps_counters);
  RUN_TEST(test_westward_without_adopt_stalls);
  RUN_TEST(test_on_fire_result);
  RUN_TEST(test_memory_defer_is_not_a_fire_attempt);
  RUN_TEST(test_persistence_roundtrip);
  RUN_TEST(test_once_spec_parses_with_own_bounds);
  RUN_TEST(test_once_wakeups_skip_owner_approval);
  RUN_TEST(test_wakeup_ask_first_gate_table);
  RUN_TEST(test_wakeups_api_contract);
  RUN_TEST(test_once_after_fire_retires_with_one_retry);
  RUN_TEST(test_a_fire_that_answered_then_failed_is_never_run_again_early);
  RUN_TEST(test_parse_duration_secs);
  RUN_TEST(test_clamp_loop_caps);
  RUN_TEST(test_wallclock_defers_unsynced_then_recovers);
  RUN_TEST(test_caps_block_then_reset);
  RUN_TEST(test_approval_gate);
  RUN_TEST(test_reason_mappings_cover_every_case);
  RUN_TEST(test_once_rebase_preserves_retry_across_sync);
  RUN_TEST(test_ceiling_skip_keeps_wakeups_and_logs_once);
  RUN_TEST(test_loops_json_a_fire_whose_advance_did_not_persist_is_skipped);
  RUN_TEST(test_undo_claim_restores_the_record_and_counters);
  return UNITY_END();
}
