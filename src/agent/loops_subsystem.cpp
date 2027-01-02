#include "loops_subsystem.h"

#include <LittleFS.h>
#include <esp_sntp.h>              // esp_sntp_* - restart the client without touching TZ
#include <time.h>
#include <esp_heap_caps.h>       // heap_caps_get_largest_free_block (CUM-404 fragmentation gate)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <atomic>
#include <list>
#include <vector>

#include "../sys/agent_log.h"
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "asks_device.h"          // the desk of what waits for the owner (E2-ASK2)
#endif
#include "agent_config.h"         // ORCH_AUTO_TURN_MIN_HEAP
#include "memory_subsystem.h"     // memory::clockSynced - the strict "clock is real" test
#include "fs_atomic.h"            // writeFileAtomic - loops.json tmp + rename, with a verdict
#include "nimbus/store/moved_store.h"   // FailureLog - one refused-write line a minute
#include "nimbus/orch/loop_delivery.h"   // resolveDelivery - where a fire delivers (CUM-505)
#include "nimbus/orch/self_wakeup.h"      // armSelfWakeup / wakeupRecheck - the owner design (9/11 Nov)
#include "nimbus/orch/spend_ceiling.h"   // isSpendFrozenError - a ceiling defer (lane DEF)
#include "nimbus/orch/staged_batch.h"   // StagedBatch, withQueued (E2-FIX650)
#include "nimbus/wifi/net_up.h"   // SntpKick - the pure SNTP kick schedule (CUM-504)
#include "store.h"
#include "../sys/config_nvs.h"    // (device name - unused directly, kept for parity)
#include "net/wifi_portal.h"      // net::staConnected
#include "prefs_subsystem.h"     // prefs::activeRuleTexts - the standing gate (lane POL2)
#include "nimbus/orch/owner_prefs.h"   // standingBlocksFire - a rule binds a routine (lane POL2)
#include <memory>   // unique_ptr: the fire outcome off the poll task stack (lane STACK)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "nimbus/harness/plain/chat_commands.h"   // routineHidden: the upkeep record (G103)
#include "schedule_device.h"                        // forget: a web-deleted routine's state (G81)
#include "orchestrator.h"                           // accessEnded: a revoked owner gets no routine (E2-SML2 Y5)
#endif

namespace agent {
namespace loops {

namespace orch = nimbus::orch;
using orch::LoopRecord;
using orch::CivilTime;

// ---- state (single-writer on tg_poll) -------------------------------------
static std::vector<LoopRecord> g_loops;
static orch::DeviceCounters    g_dev;
static orch::LoopCaps          g_caps;   // caps.h defaults, tightened by owner NVS overrides (reloadCaps)
static FireHook                g_fire;
static ChatAllowedHook         g_chatAllowed;
static AlertHook               g_alert;
static GateHook                g_gate;          // pre-fire idle gate (dream)
static OriginHook              g_origin;        // the creating turn's chat (CUM-505)
static std::vector<std::string> g_reservedIds;  // never-deletable loop ids
static bool                    g_loaded = false;

// g_loops is written on tg_poll (checkDue/drainWebMutations) but ALSO read on the
// AsyncTCP task (loopsJson/loopsText for GET /api/loops) and written there (the MCP
// loop.create/cancel tools run synchronously in the /mcp handler). On the dual-core
// S3 those are true concurrent accesses -> a push_back realloc mid-iteration is a
// use-after-free. Guard every g_loops touch with a recursive mutex. The lock is held
// only for SHORT sections; checkDue RELEASES it across the (5-30 s) fire so a turn
// never blocks the web reader.
static SemaphoreHandle_t       g_mux = nullptr;
struct Lock {
  Lock()  { if (g_mux) xSemaphoreTakeRecursive(g_mux, portMAX_DELAY); }
  ~Lock() { if (g_mux) xSemaphoreGiveRecursive(g_mux); }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
};

static const char* kLoopPath  = "/data/loops.json";
static const uint32_t LOOP_TICK_MS = 20000;   // 20 s sweep (cf. tickSdHealth / attn sweep)
// Lane POL2: how long the standing gate defers a blocked routine - bounded log
// noise, and the routine self-heals within the hour after the rule is removed.
static const uint32_t kStandingBlockDeferSec = 3600;

// ---- persistence -----------------------------------------------------------
static std::string loadRaw() {
  return agent::readSmallFile(kLoopPath);
}
// Atomic (tmp + rename) and reported: a write the file system refuses keeps the
// previous loops.json whole, and the fire path skips a fire whose advance did not land
// (orch::claimFire). Every other caller's change is carried by the next write that
// lands; a failure line is logged at most once a minute.
static bool persist() {
  static nimbus::store::FailureLog s_fail;
  if (agent::writeFileAtomic(kLoopPath, orch::dumpLoops(g_loops), "loops", false)) return true;
  if (const uint32_t n = s_fail.noteFailure(millis()))
    alogf("loops: routines not saved (%u write(s) refused) - keeping the previous copy", (unsigned)n);
  return false;
}

// "Wake-ups: ask me first" policy (CUM-27). Off by default = an agent-armed wakeup
// is auto-approved (shipped behavior); on = it lands pending and the owner gets one
// approval card. Persisted in its own tiny file so the loops.json array shape (and
// its roundtrip test) is untouched.
// Its second character is the owner's routine switch (RB-Q2a, ruling 76 item 7: no new NVS
// key): "1" lets his routines use his connectors and start sub-agents. Off by default.
static const char* kWakeupModePath = "/data/wakeup_mode";
static bool g_wakeupsAskFirst = false;
static bool g_routineGrants = false;
static void loadWakeupMode() {
  const std::string s = agent::readSmallFile(kWakeupModePath);
  g_wakeupsAskFirst = (s.length() > 0 && s[0] == '1');
  g_routineGrants = (s.length() > 1 && s[1] == '1');
}
static void persistWakeupMode() {
  const char mode[3] = {g_wakeupsAskFirst ? '1' : '0', g_routineGrants ? '1' : '0', 0};
  if (!agent::writeFileAtomic(kWakeupModePath, mode, "wakeup_mode"))
    alog("loops: wakeup-mode write failed");
}

// Quiet hours (owner design, 9/11 Nov): the END of quiet hours is the owner's
// setting (local minute of day, default 09:00 = 540); the night begins at 22:00
// local (orch::kQuietHoursStart, firmware constant). Persisted in its own tiny
// file so the loops.json array shape (and its roundtrip test) is untouched.
static const char* kQuietEndPath = "/data/quiet_end";
static uint16_t g_quietEnd = orch::kQuietHoursEndDefault;
static void loadQuietEnd() {
  const std::string s = agent::readSmallFile(kQuietEndPath);
  const long v = s.length() ? atol(s.c_str()) : -1;
  g_quietEnd = (v < 0 || v > 1439) ? orch::kQuietHoursEndDefault : (uint16_t)v;
}
static bool persistQuietEnd() {
  char b[8];
  snprintf(b, sizeof b, "%u", (unsigned)g_quietEnd);
  if (agent::writeFileAtomic(kQuietEndPath, b, "quiet_end")) return true;
  alog("loops: quiet-end write failed");
  return false;
}

uint16_t quietHoursEndMinute() { Lock lk; return g_quietEnd; }
bool setQuietHoursEndMinute(uint16_t minuteOfDay) {
  Lock lk;
  g_quietEnd = minuteOfDay > 1439u ? 1439u : minuteOfDay;
  const bool saved = persistQuietEnd();   // in force either way until a restart, as before
  alogf("loops: quiet hours now end at %02u:%02u local", (unsigned)(g_quietEnd / 60),
        (unsigned)(g_quietEnd % 60));
  return saved;
}

// ---- time helpers (the ONLY tz-aware code; libc, on tg_poll) --------------
static bool clockValid() { time_t t = time(nullptr); return t > 1000000000; }

static CivilTime nowCivilLocal(uint64_t epoch) {
  time_t t = (time_t)epoch;
  struct tm lt;
  localtime_r(&t, &lt);
  CivilTime c;
  c.year = lt.tm_year + 1900; c.month = lt.tm_mon + 1; c.day = lt.tm_mday;
  c.hour = lt.tm_hour; c.min = lt.tm_min; c.sec = lt.tm_sec; c.wday = lt.tm_wday;
  return c;
}
static uint64_t civilToEpoch(const CivilTime& c) {
  struct tm lt = {};
  lt.tm_year = c.year - 1900; lt.tm_mon = c.month - 1; lt.tm_mday = c.day;
  lt.tm_hour = c.hour; lt.tm_min = c.min; lt.tm_sec = c.sec; lt.tm_isdst = -1;
  return (uint64_t)mktime(&lt);
}
static uint32_t curLocalDay(uint64_t epoch) {
  CivilTime c = nowCivilLocal(epoch);
  return orch::daysFromCivil(c.year, (unsigned)c.month, (unsigned)c.day);
}

// Quiet hours right now (the engine's Hooks.quietHoursNow): false when the
// clock is not synced - no local minute is real yet, so nothing is "quiet".
bool quietHoursNow() {
  if (!clockValid()) return false;
  const CivilTime c = nowCivilLocal((uint64_t)time(nullptr));
  return orch::inQuietHours((uint16_t)(c.hour * 60 + c.min), g_quietEnd);
}

// Arm ONE self-wakeup for `note` over the persisted table (owner design, 9/11
// Nov). The pure rule owns every bound: not quiet hours => "" (and no hold - the
// caller delivers by its normal path), one pending per kind => "", due within
// 24 h at the end of quiet hours, auto-approved, listed with the routines.
std::string armSelfWakeupNote(const orch::WakeNote& note) {
  Lock lk;
  if (!clockValid()) return "";
  const uint64_t now = (uint64_t)time(nullptr);
  const CivilTime c = nowCivilLocal(now);
  const uint16_t minute = (uint16_t)(c.hour * 60 + c.min);
  const std::string id = orch::armSelfWakeup(g_loops, note, now, minute, g_quietEnd);
  if (!id.empty()) {
    persist();
    alogf("loops: self-wakeup %s armed (%s, due in %u s)", id.c_str(),
          orch::wakeKindSlug(note.kind),
          (unsigned)orch::selfWakeupDelaySec(now, minute, g_quietEnd));
  }
  return id;
}

// Next-fire: Interval off epoch (boot-relative pre-sync = monotonic uptime);
// Daily/Weekly off local civil (needs a valid clock).
static uint64_t nextRunFor(const LoopRecord& l, uint64_t nowEpoch, bool clk) {
  if (l.sched.kind == orch::SchedKind::Interval ||
      l.sched.kind == orch::SchedKind::Once)   // Once: armed for now+N; the
                                               // post-fire path retires it
    return orch::nextIntervalEpoch(l.sched, nowEpoch);
  if (clk) return civilToEpoch(orch::nextWallClockLocal(l.sched, nowCivilLocal(nowEpoch)));
  return 0;   // recomputed on clock sync
}
static void advanceNextRun(LoopRecord& l, uint64_t nowEpoch, bool clk) {
  l.nextRun = nextRunFor(l, nowEpoch, clk);
}

// Lane DEF: a fire deferred because paid calls are paused (orch::onCeilingSkip), not for
// memory: never the "low memory" line or the memory-wait state. Caller holds the lock.
static void ceilingSkip(LoopRecord& l, uint64_t nowEpoch) {
  const bool first = orch::onCeilingSkip(l, nowEpoch);
  persist();
  if (first)
    alogf("loops: '%s' skipped - paid calls are paused (monthly spend ceiling)%s", l.name.c_str(),
          l.sched.kind == orch::SchedKind::Once ? "; kept until they resume" : "");
}

// ---- id-gen ----------------------------------------------------------------
static std::string genId() {
  char b[10];
  snprintf(b, sizeof b, "lp%06x", (unsigned)(esp_random() & 0xFFFFFF));
  return std::string(b);
}

// The owner's line for a routine the breaker paused (lane E2-COPYB; ref L01).
static std::string failingAlert(const LoopRecord& l) {
  alogf("loops: '%s' (%s) paused after repeated failures (ref L01)", l.name.c_str(), l.id.c_str());
  return "Your routine \"" + l.name + "\" didn't work several times in a row, so it's paused. Reply /loop on " + l.id +
         " to try again. (ref L01)";
}

static LoopRecord* findById(const std::string& id) {
  for (auto& l : g_loops) if (l.id == id) return &l;
  return nullptr;
}

// Where a fire delivers (CUM-505): the loop's remembered channel, the owner default,
// or the web chat for the owner's own Telegram loop while the bot is off. The pure rule
// is orch::resolveDelivery; this seam only reads the Telegram facts (once per tick,
// `world`) and asks the allow hook (allowlist + tenant role) about a Telegram chat. A
// Revoked verdict is the "chat revoked" pause rail; no fire is ever aimed at "".
static orch::DeliveryWorld readDeliveryWorld() {
  orch::DeliveryWorld w = orch::deliveryWorld(std::string(store::telegramToken().c_str()),
                                              std::string(store::telegramAllowlist().c_str()),
                                              std::string(store::telegramOwners().c_str()));
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (orchestrator::accessEnded(String(w.ownerTelegram.c_str()))) w.ownerTelegram.clear();   // E2-SML2 Y5: goes to the web chat
#endif
  return w;
}
static orch::Delivery deliveryFor(const LoopRecord& l, const orch::DeliveryWorld& world) {
  const bool telegramChat = orch::deliveryChannelOf(l.chatId) == orch::DeliveryChannel::Telegram;
  const bool allowed = !telegramChat || !g_chatAllowed || g_chatAllowed(l.chatId);
  return orch::resolveDelivery(l.chatId, world, allowed);
}

// ---- SNTP-landed rebase (prism correctness fix: no 0->epoch burst) ---------
static bool s_wasClockValid = false;
static uint64_t s_prevTickNow = 0;    // last pre-sync now() - the boot-relative base for the rebase
static uint32_t s_critAlertDay = 0;   // "device ceiling" alert de-dupe (once/day)
// CUM-404/403: the last tick deferred all fires for memory pressure (low total-free
// OR a low largest contiguous internal block). Transient, not persisted: it reflects
// the most recent tick's heap so the Routines pane can honestly say a due routine is
// "waiting for working memory" instead of a bare next-run countdown. Cleared the tick
// the device clears both floors.
static bool s_memDefer = false;
// A loop's scheduled turn is running (CUM-505). Set and cleared around g_fire on
// tg_poll, read on tg_poll by the turn-completion wiring (orchestrator.cpp).
static bool s_firing = false;

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Engine 2 (lane E2-Z3, G103): engine 1's upkeep record is kept for the way back but never listed.
static bool listed(const LoopRecord& l) { return !agent::plain::routineHidden(l.id); }
#else
static bool listed(const LoopRecord&) { return true; }
#endif
// What counts against the most entries a device holds (engine 2: not the hidden record, lane E2-SAY1).
static size_t countedLoops() {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return (size_t)std::count_if(g_loops.begin(), g_loops.end(), listed);
#else
  return g_loops.size();
#endif
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Engine 2 (lane RB-U1b): a one-time record whose next run is a real epoch (a reminder set for a
// wall-clock moment, schedule_tool.h) keeps it across a restart and the clock sync; engine 1
// re-arms every one-time record from its delay.
static bool keepsWallTime(const LoopRecord& l) {
  return l.sched.kind == orch::SchedKind::Once && l.nextRun > 1000000000ull;
}
#endif

static void onClockSynced(uint64_t realNow, uint64_t oldNow) {
  const uint32_t day = curLocalDay(realNow);
  for (auto& l : g_loops) {
    if (l.sched.kind == orch::SchedKind::Interval)
      l.nextRun = realNow + l.sched.intervalSec;      // restart, no retro burst
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    else if (keepsWallTime(l))
      continue;                                       // engine 2: a reminder keeps its wall time
#endif
    else if (l.sched.kind == orch::SchedKind::Once)
      l.nextRun = orch::onceRebaseNextRun(l, realNow, oldNow);   // keep the remaining/retry delay
    else
      advanceNextRun(l, realNow, true);               // compute the real next occurrence
    if (l.lastSyncedDay == 0) l.lastSyncedDay = day;   // adopt, don't wipe
  }
  g_dev.dayNumber = day;
  g_dev.windowStart = realNow;
  alogf("loops: clock synced (day=%u) - %u loop(s) rebased", (unsigned)day, (unsigned)g_loops.size());
  persist();
}

// The owner's POSIX timezone from NVS ("" => UTC0).
static String deviceTzOrUtc() {
  String tz = store::deviceTz();
  return tz.length() ? tz : String("UTC0");
}

// Apply the timezone (setenv + tzset). Only in setup() (begin) and on tg_poll (a tz
// edit), the task that runs localtime_r/mktime here: never from the main task, whose
// SNTP restarts deliberately leave TZ alone (CUM-504).
static String applyTz() {
  const String tz = deviceTzOrUtc();
  setenv("TZ", tz.c_str(), 1);
  tzset();
  return tz;
}

// ---- live TIMEZONE change (web Settings -> Timezone; drained on tg_poll) ----
// Deliberately NOT onClockSynced: that path restarts Interval loops (now+interval
// - wrong here, intervals are epoch-based and tz-independent) and only adopts the
// day frame when lastSyncedDay==0 (exactly the westward-stall hazard). A tz edit
// recomputes ONLY wall-clock schedules and adopts the day budget-neutrally.
static void onTzChanged() {
  alogf("loops: timezone applied (tz=%s)", applyTz().c_str());   // local: no network needed
  if (!clockValid()) return;   // nextRun stays 0; onClockSynced rebases at sync
  const uint64_t now = (uint64_t)time(nullptr);
  const uint32_t day = curLocalDay(now);   // day under the NEW tz
  Lock lk;
  for (auto& l : g_loops) {
    // Leave a DUE-but-unfired wall-clock loop alone: its pending fire happens
    // this tick and its own post-fire advanceNextRun recomputes under the new
    // tz. Rebasing it here would strictly-after-now it and skip the fire (prism).
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (orch::schedule::movesWithTimeZone(l, now))   // E2-SAY1: a reminder set for one moment stays, as on hosted
#else
    if (l.sched.kind != orch::SchedKind::Interval &&
        !(l.nextRun != 0 && l.nextRun <= now))
#endif
      advanceNextRun(l, now, true);        // next occurrence on the NEW local clock
    orch::adoptLocalDay(l, day);           // counters untouched, both directions
  }
  g_dev.dayNumber = day;                   // same adoption for the device window
  alogf("loops: tz changed - wall-clock loops rebased (day=%u)", (unsigned)day);
  persist();
}

// ---- lifecycle -------------------------------------------------------------
// Fold the owner's NVS overrides onto the caps.h defaults (tighten-only; the
// clamp lives in the pure core). Called at begin() and whenever the web config
// path writes a governor key, so a tightened cap takes effect without a reboot.
void reloadCaps() {
  orch::LoopCapOverrides ov;
  ov.maxCount        = store::loopCapMaxCount();
  ov.minIntervalSec  = (uint32_t)store::loopCapMinIntervalS();
  ov.maxFiresPerDay  = store::loopCapFiresPerDay();
  ov.maxTokensPerDay = (uint32_t)store::loopCapTokensPerDay();
  ov.devTokensPerDay = (uint32_t)store::loopCapDevTokensPerDay();
  ov.devFiresWindow  = store::loopCapDevFiresWindow();
  g_caps = orch::clampLoopCaps(orch::LoopCaps{}, ov);
}

void begin(FireHook fire, ChatAllowedHook chatAllowed, AlertHook alert) {
  if (!g_mux) g_mux = xSemaphoreCreateRecursiveMutex();   // before any g_loops access
  Lock lk;
  reloadCaps();   // honour owner NVS cap overrides (clamped, tighten-only)
  g_fire = fire; g_chatAllowed = chatAllowed; g_alert = alert;
  orch::loadLoops(loadRaw(), g_loops);
  loadWakeupMode();
  loadQuietEnd();
  g_loaded = true;
  // The timezone is a local setting: apply it before any wall-clock math below, not on
  // the first SNTP kick (CUM-504: that lands on the first loop tick, after setup). A
  // soft restart keeps the RTC clock valid, so daily/weekly next runs are computed right
  // here and must use local time. Runs in setup(), before tg_poll exists.
  applyTz();
  // CUM-505 repair: the old fire-time check paused loops that remembered the web chat or
  // the device as "chat revoked". Resume the recurring ones (a stale reminder stays).
  int lifted = 0;
  for (auto& l : g_loops) lifted += orch::liftDeviceChannelRevoke(l) ? 1 : 0;
  if (lifted) {
    alogf("loops: resumed %d routine(s) wrongly paused as chat-revoked", lifted);
    persist();
  }
  const bool clk = clockValid();
  const uint64_t now = (uint64_t)time(nullptr);
  s_wasClockValid = clk;
  // Recompute nextRun at boot: raw millis-based nextRun never survives reboot.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  for (auto& l : g_loops)
    if (!keepsWallTime(l)) advanceNextRun(l, now, clk);   // engine 2: a reminder keeps its time
#else
  for (auto& l : g_loops) advanceNextRun(l, now, clk);
#endif
  if (clk) { g_dev.dayNumber = curLocalDay(now); }
  g_dev.windowStart = now;
  alogf("loops: begin - %u loop(s), clock=%d", (unsigned)g_loops.size(), (int)clk);
}

// ---- reserved system loops (DREAMING) --------------------------------------
static bool isReservedStd(const std::string& id) {
  for (const auto& r : g_reservedIds)
    if (r == id) return true;
  return false;
}

void ensureLoop(const orch::LoopRecord& record, bool reserved) {
  Lock lk;
  if (reserved && !isReservedStd(record.id)) g_reservedIds.push_back(record.id);
  if (LoopRecord* have = findById(record.id)) {   // persisted owner state (incl. paused) wins
    // ... except a breaker pause of a reserved loop, which is firmware's own decision,
    // not the owner's: the dream is never left off by repeated failures (lane M).
    if (reserved && orch::reviveReservedLoop(*have, g_caps.maxConsecFails)) {
      persist();
      alogf("loops: resumed reserved loop '%s' (paused by failures, not by the owner)",
            have->name.c_str());
    }
    if (reserved && orch::refreshReservedText(*have, record)) {   // the shipped text, not a stale one
      persist();
      alogf("loops: reserved loop '%s' takes this firmware's text", have->name.c_str());
    }
    return;
  }
  LoopRecord l = record;             // insert fresh: compute the first nextRun
  l.name.resize(std::min(l.name.size(), (size_t)orch::kLoopNameMax));      // cap on ensure too
  l.prompt.resize(std::min(l.prompt.size(), (size_t)orch::kLoopPromptMax));
  advanceNextRun(l, (uint64_t)time(nullptr), clockValid());
  g_loops.push_back(l);
  persist();
  alogf("loops: ensured %sloop '%s' (%s)", reserved ? "reserved " : "",
        l.name.c_str(), l.id.c_str());
}

bool isReservedId(const String& id) {
  Lock lk;
  return isReservedStd(std::string(id.c_str()));
}

// Standing work for a chat: an enabled, approved, non-reserved loop that DELIVERS
// to that chat (the same resolveDelivery a fire uses). An owner-default loop
// (empty chatId) delivers to the owner's Telegram, or the web chat when no owner
// Telegram exists - never to another chat: counting it for a member's chat told
// the promise check the member's "I'll report back" was backed, silencing the
// correction for a report that never reaches them.
bool hasStanding(const std::string& chatId) {
  Lock lk;
  const orch::DeliveryWorld world = readDeliveryWorld();
  for (const auto& l : g_loops)
    if (l.enabled && l.approved && !isReservedStd(l.id) && deliveryFor(l, world).target == chatId)
      return true;
  return false;
}

void setFireGate(GateHook gate) {
  Lock lk;
  g_gate = std::move(gate);
}

void setOriginHook(OriginHook origin) {
  Lock lk;
  g_origin = std::move(origin);
}

bool firing() { return s_firing; }

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// ---- engine 2: a due entry (lane E2-SAY1, ruling 695; the rules are schedule_tool.h's) ------
// A standing rule holds `l` back: tried again within the hour while its day lasts (the rule may go), else at its next
// slot, never shortly after midnight because a rule names another day (its slot's day counts, not the tick's: the device may
// have been off or busy over midnight). The owner hears of it once.
__attribute__((noinline)) static void holdForRule(LoopRecord& l, uint64_t nowEpoch, bool clk, const std::string& rule,
                                                  const std::vector<std::string>& standing, const std::vector<uint32_t>& ids) {
  uint64_t retryAt = nowEpoch + kStandingBlockDeferSec;
  const bool wallClock = l.sched.kind == orch::SchedKind::Daily || l.sched.kind == orch::SchedKind::Weekly;
  if (wallClock && clk && curLocalDay(retryAt) != curLocalDay(l.nextRun)) retryAt = nextRunFor(l, nowEpoch, clk);
  const bool tell = orch::schedule::holdByRule(l, retryAt, standing);
  persist();
  alogf("loops: '%s' held - a standing rule stops its topic (%.60s)%s", l.name.c_str(), rule.c_str(),
        tell ? "; the owner is told" : "");
  if (!tell || !g_alert) return;
  const size_t at = (size_t)(std::find(standing.begin(), standing.end(), rule) - standing.begin());
  g_alert(AlertLevel::Warn, l.id, orch::schedule::heldByRuleLine(l, rule, at < ids.size() ? ids[at] : 0));
}
#endif

// ---- the tick --------------------------------------------------------------
void checkDue(uint64_t nowEpoch, bool turnInFlight, uint32_t heap) {
  if (!g_loaded) return;
  // Apply web-staged mutations (create/approve/pause/delete) on EVERY tick, before
  // the fire-cadence gate - a loop created in the web UI must appear promptly, not
  // wait out the 20 s fire interval. (drainWebMutations locks g_loops itself.)
  drainWebMutations();

  static uint32_t s_last = 0;
  if ((uint32_t)(millis() - s_last) < LOOP_TICK_MS) return;
  s_last = millis();

  const bool clk = clockValid();
  { Lock lk;   // rebase on the 0->epoch SNTP jump (touches g_loops)
    if (clk && !s_wasClockValid) onClockSynced(nowEpoch, s_prevTickNow);
    s_wasClockValid = clk;
  }
  s_prevTickNow = nowEpoch;   // remember this tick's clock as the next rebase's oldNow

  if (turnInFlight) return;
  // CUM-404/403: defer BEFORE selecting/advancing (round 0) on BOTH floors, so a
  // memory defer never advances nextRun, bumps firesToday, or burns the breaker - it
  // simply retries next tick. Total-free is the conservative backstop; the largest
  // contiguous internal block is the real gate (fragmentation, not total free, is
  // what fails the scheduled turn's mbedTLS handshake on a fragmented CYD).
  const uint32_t largest =
      (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (heap < (uint32_t)ORCH_AUTO_TURN_MIN_HEAP ||
      largest < (uint32_t)ORCH_TURN_MIN_LARGEST_BLOCK) {
    if (!s_memDefer)
      alogf("loops: fires deferred (low memory: heap %u/%u largest %u/%u)",
            (unsigned)heap, (unsigned)ORCH_AUTO_TURN_MIN_HEAP,
            (unsigned)largest, (unsigned)ORCH_TURN_MIN_LARGEST_BLOCK);
    s_memDefer = true;
    return;
  }
  s_memDefer = false;   // both floors clear this tick
  if (!nimbus::net::staConnected()) return;   // no network => can't fire or deliver

  const uint32_t day = clk ? curLocalDay(nowEpoch) : 0;

  // Lane POL2: the owner's standing rules, snapshotted BEFORE the loops lock
  // (the prefs store takes its own lock; the two never nest). A stop rule whose
  // subject is the routine's topic defers the fire - the owner's own words bind
  // their routines too.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  std::vector<uint32_t> ruleIds;
  const std::vector<std::string> standingRules = prefs::activeRuleTexts(&ruleIds);
#else
  const std::vector<std::string> standingRules = prefs::activeRuleTexts();
#endif

  // --- SELECT + advance + persist, all under the lock (fast); release before firing.
  // The request lives on the heap (lane STACK): the routine's turn runs below this frame.
  // nothrow: nothing up this chain (pollTask -> orchTick -> pollJobs -> checkDue)
  // catches std::bad_alloc, and an uncaught one aborts the device - a failed box
  // just defers the fire this tick.
  const std::unique_ptr<LoopFireRequest> fireReq(new (std::nothrow) LoopFireRequest());
  if (!fireReq) {
    s_memDefer = true;
    alogf("loops: fires deferred (low memory) - the fire request could not be allocated");
    return;
  }
  LoopFireRequest& req = *fireReq;
  bool haveFire = false;
  bool isReminder = false;    // engine 2, ruling 695 c: the person's own words, counted as no run
  uint64_t prevLastRun = 0;   // restored if the fire turns out to be a memory defer
  {
    Lock lk;
    if (g_loops.empty()) return;
    const orch::DeliveryWorld world = readDeliveryWorld();   // Telegram facts, once per tick
    for (auto& l : g_loops) orch::rollDayIfNeeded(l, day, clk);
    orch::rollDeviceDayIfNeeded(g_dev, g_caps, day, nowEpoch, clk);

    // Pick AT MOST ONE due loop (smallest nextRun); act on blocked ones inline.
    LoopRecord* due = nullptr;
    bool devCeiling = false;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    const auto reminder = [nowEpoch](const LoopRecord& l) { return orch::schedule::dueReminder(scheduledev::host(), l, nowEpoch); };
#endif
    for (auto& l : g_loops) {
      const bool deliverable = deliveryFor(l, world).verdict != orch::DeliveryVerdict::Revoked;
      orch::FireDecision d = orch::evaluate(l, g_dev, g_caps, nowEpoch, clk, deliverable);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      if (orch::schedule::reminderDecision(d) != d && reminder(l)) d = orch::FireDecision::Fire;
#endif
      switch (d) {
        case orch::FireDecision::Fire:
          if (!due || l.nextRun < due->nextRun) due = &l;
          break;
        case orch::FireDecision::BlockedConsecFails:
          if (!orch::breakerTrips(l, g_caps.maxConsecFails, isReservedStd(l.id))) { persist(); break; }
          if (l.enabled) { l.enabled = false; l.lastResult = orch::LastResult::Paused;
            l.pauseReason = orch::PauseReason::ConsecFails;
            if (g_alert) g_alert(AlertLevel::Warn, l.id, failingAlert(l));
            persist(); }
          break;
        case orch::FireDecision::BlockedLoopTokens:
          if (l.enabled) { l.enabled = false; l.lastResult = orch::LastResult::Paused;
            l.pauseReason = orch::PauseReason::LoopTokens;
            if (g_alert) g_alert(AlertLevel::Warn, l.id, "Your routine \"" + l.name + "\" reached its daily limit, so "
                                 "it's paused. Reply /loop on " + l.id + " to turn it back on.");
            persist(); }
          break;
        case orch::FireDecision::BlockedChatRevoked:
          if (l.enabled) { l.enabled = false; l.lastResult = orch::LastResult::Paused;
            l.pauseReason = orch::PauseReason::ChatRevoked;
            // CUM-505: also a revoked tenant, an emptied allowlist, or a member's chat
            // while the bot is off - not only an allowlist removal.
            if (g_alert) g_alert(AlertLevel::Warn, l.id, "Your routine \"" + l.name + "\" is paused because the chat it "
                                 "was sending to was removed. If you still want it, the assistant can set it up again here.");
            persist(); }
          break;
        case orch::FireDecision::BlockedDeviceTokens:
          devCeiling = true;
          break;
        default:
          break;   // SkipNotDue / BlockedDisabled / BlockedUnapproved / BlockedRateWindow / BlockedNoClock - silent
      }
    }
    if (devCeiling) {   // device-wide daily token ceiling -> alert once/day, don't fire
      if (day != s_critAlertDay) { s_critAlertDay = day;
        if (g_alert) g_alert(AlertLevel::Critical, "", "Routines are paused until tomorrow: they reached the device's daily "
                                                       "limit for routines. Your own messages still get answers."); }
    }
    if (!due) return;   // under that ceiling nothing but a reminder (engine 2) is due
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    isReminder = reminder(*due);
#endif

    // --- self-wakeup re-check (owner design, 9/11 Nov): a self-wakeup record
    // (id prefix "sw") fires ONE short turn whose only job is to re-check and
    // deliver its one note. The firmware re-check is deterministic here: a note
    // that is stale (its window passed) or already delivered by a routine (its
    // dedup key is some other loop's lastReplyHash) is DROPPED - the record
    // retires without running a turn at all. A surviving note fires with
    // req.selfWakeup=true (buildFireRequest sets it from the id), and the turn
    // re-checks time-sensitive content semantically before sending.
    if (orch::isSelfWakeupId(due->id)) {
      orch::WakeNote note;
      const bool parsed = orch::parseWakeNote(due->prompt, note);
      const std::string verdict = parsed
          ? orch::wakeupRecheck(note, nowEpoch, orch::deliveredNoteKeys(g_loops, due->id))
          : std::string();
      if (!parsed || verdict.empty()) {
        const char* why = !parsed ? "unreadable note envelope"
                          : orch::wakeNoteStale(note, nowEpoch) ? "stale (its window passed)"
                          : "already delivered by a routine";
        const std::string wid = due->id;
        const std::string wname = due->name;
        // No fire ran, so no claim: the record is simply retired (Once) and the
        // table persisted - it can never fire again.
        for (auto it = g_loops.begin(); it != g_loops.end(); ++it)
          if (it->id == wid) { g_loops.erase(it); break; }   // Once: gone after firing
        persist();
        alogf("loops: self-wakeup '%s' (%s) dropped at fire time: %s - retired, no turn ran",
              wname.c_str(), wid.c_str(), why);
        return;
      }
      alogf("loops: self-wakeup '%s' (%s) survives the re-check - firing the one-note turn",
            due->name.c_str(), due->id.c_str());
    }

    // --- lane POL2: the standing gate. "never ask about duolingo" defers a
    // "check the Duolingo streak" routine. A defer is not a fire (no counter
    // moves, lastRun stays) and it self-heals: remove the rule and the routine
    // fires again within the hour. A rule that names its days ("stop the train
    // brief on workdays") binds only on those days; with no clock the day is
    // unknown and the rule still blocks.
    if (!standingRules.empty() && !isReminder && listed(*due)) {
      const int dow = clk ? (int)orch::civilFromDays(day).wday : -1;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      const orch::StandingBlock block = orch::schedule::ruleHolds(   // E2-SAY1: its slot's day may be over by now
          *due, standingRules, dow, clk ? (int)orch::civilFromDays(curLocalDay(due->nextRun)).wday : -1);
#else
      const orch::StandingBlock block = orch::standingBlocksFire(standingRules, due->prompt,
                                                                 due->name, dow);
#endif
      if (block.blocked) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
        holdForRule(*due, nowEpoch, clk, block.rule, standingRules, ruleIds);
#else
        orch::deferLoop(*due, nowEpoch, kStandingBlockDeferSec);
        persist();
        alogf("loops: '%s' deferred %us - a standing rule stops its topic (%.60s)",
              due->name.c_str(), (unsigned)kStandingBlockDeferSec, block.rule.c_str());
#endif
        return;
      }
    }

    // --- pre-fire idle gate (DREAMING): a busy device defers the loop instead
    // of firing - nextRun slips, NO fire/ceiling counter moves (deferLoop).
    if (g_gate) {
      const uint32_t deferSec = g_gate(*due);
      if (deferSec) {
        orch::deferLoop(*due, nowEpoch, deferSec);
        persist();
        alogf("loops: '%s' deferred %us (gate: device not idle)",
              due->name.c_str(), (unsigned)deferSec);
        return;
      }
    }

    // --- fire: advance + persist BEFORE (at-most-once, no double-fire) ---
    // The request carries the RESOLVED target (never "": the executor would aim that at
    // the first Telegram allowlist entry, which is "" on a web-only device), the
    // [WAKEUP]/[REMINDER] framing flags, and on a fallback the instruction to say so.
    const orch::Delivery dl = deliveryFor(*due, world);
    req = orch::buildFireRequest(*due, dl, nowEpoch);
    if (dl.verdict == orch::DeliveryVerdict::FellBack)
      alogf("loops: '%s' delivers to %s (%s is not available)", due->name.c_str(),
            orch::deliveryChannelLabel(dl.to), orch::deliveryChannelLabel(dl.from));
    prevLastRun = due->lastRun;   // so a memory defer can un-claim this "run"
    const orch::FireClaim before = orch::claimSnapshot(*due, g_dev);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    orch::schedule::claimDue(*due, g_dev, nowEpoch, nextRunFor(*due, nowEpoch, clk), isReminder);
#else
    orch::claimFire(*due, g_dev, nowEpoch, nextRunFor(*due, nowEpoch, clk));
#endif
    if (!persist()) {   // the advance did not land: never fire it (no double fire)
      orch::undoClaim(*due, g_dev, before);
      alogf("loops: '%s' not fired - its schedule could not be saved, retrying next tick",
            due->name.c_str());
      return;
    }
    haveFire = true;
  }   // <-- lock RELEASED here: the (5-30 s) fire must not block the web reader.
  if (!haveFire) return;

  const std::string id = req.id;
  s_firing = true;    // tg_poll only: read by the turn-completion wiring (firing())
  // The outcome lives on the heap (lane STACK): the routine's turn runs below this
  // frame on the Telegram poll task. Built in place from the fire hook's result.
  // nothrow: nothing up this chain catches std::bad_alloc, and the allocation runs
  // BEFORE g_fire(req), so a failed box means the fire never ran - the claim made
  // above is undone below exactly like a memory defer, never an abort.
  std::unique_ptr<FireOutcome> fired(new (std::nothrow) FireOutcome(g_fire ? g_fire(req) : FireOutcome{}));
  s_firing = false;
  if (!fired) {
    Lock lk;
    LoopRecord* l = findById(id);
    if (l) {
      if (l->firesToday > 0 && !isReminder) l->firesToday--;
      if (g_dev.firesInWindow > 0 && !isReminder) g_dev.firesInWindow--;
      l->lastRun = prevLastRun;   // the fire did not happen; do not claim it did
      persist();
    }
    s_memDefer = true;
    alogf("loops: fire deferred (low memory) - the outcome could not be allocated, retrying next tick");
    return;
  }
  FireOutcome& o = *fired;

  // Re-acquire: the turn (and any concurrent MCP/web mutation) may have changed
  // g_loops, so re-find by id - the earlier pointer is not safe to reuse.
  Lock lk;
  LoopRecord* l = findById(id);
  if (l) {
    // CUM-404/403: the executor refused this fire for memory pressure (the largest
    // block dropped between the pre-fire gate above and the fire - e.g. the dream
    // loop's phase-1 maintenance itself consumed the heap before its phase-2 turn).
    // A defer is NOT a fire: undo the pre-fire counter bump and un-claim the run, so
    // it never rolls the consec-fail breaker or burns a daily fire.
    // Deliberately leave nextRun at its advanced slot rather than pulling it back to a
    // short retry: a fire's pre-work is not always idempotent (the dream loop decays,
    // prunes, dedups + persists BEFORE its turn), so a 20 s re-fire would re-run that
    // maintenance every tick on a fragmented board. Prompt, pre-work-free retry is the
    // PRIMARY tick gate's job (it defers before selecting any loop while memory is low).
    if (!orch::fireWasAttempted(o)) {
      if (l->firesToday > 0 && !isReminder) l->firesToday--;
      if (g_dev.firesInWindow > 0 && !isReminder) g_dev.firesInWindow--;
      l->lastRun = prevLastRun;   // the fire did not happen; do not claim it did
      if (nimbus::orch::isSpendFrozenError(o.error)) {
        ceilingSkip(*l, nowEpoch);
        return;
      }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      // Lane E2-FIX2B (finding P15): engine 2's fire names why it waits (no card, the chat could not
      // start): that is not working memory, and the log says the real reason.
      if (!o.error.empty()) {
        if (o.retryAfterSec) l->nextRun = nowEpoch + o.retryAfterSec;
        persist();
        alogf("loops: '%s' fire deferred (%s) - not counted, retries %s", l->name.c_str(), o.error.c_str(),
              o.retryAfterSec ? "soon" : "next slot");
        return;
      }
#endif
      s_memDefer = true;
      // A fire whose pre-work is idempotent (the dream runs maintenance once per local
      // day) asks for a same-night retry instead of waiting for its next slot; so does a
      // one-shot reminder or wakeup (L24: its next slot is its whole delay again).
      if (o.retryAfterSec) l->nextRun = nowEpoch + o.retryAfterSec;
      persist();
      alogf("loops: '%s' fire deferred (low memory) - not counted, retries %s",
            l->name.c_str(), o.retryAfterSec ? "soon" : "next slot");
      return;
    }
    // NOTE (prism finding #2, partial): o.tokens is the scheduled turn's REAL
    // spend incl. all its tool-loop rounds (Phase 0). Sub-agents the turn spawns
    // dispatch on later ticks and their synthesis turn runs outside this path, so
    // their tokens are NOT yet attributed here - a follow-up (tag the JobRecord
    // with loopId, roll usage on completion). Until then the FIRE-COUNT caps
    // (kLoopMaxFiresPerDay + the device rate window) bound the fan-out blast radius.
    orch::onFireResult(*l, o.ok, o.tokens, orch::fnv64(o.detail), nowEpoch);
    orch::noteFireError(*l, o.ok, o.error);   // why it failed, on the record (lane T)
    orch::noteFireCut(*l, o);
    g_dev.tokensToday += o.tokens.total();
    // W20: a one-shot wakeup fires ONCE then retires. Exception: if the TURN
    // failed (provider outage) before it reached the owner, one short retry - a
    // silently lost wakeup would break the model's follow-up promise; a second
    // failure retires it and the owner hears about it once. A turn that failed
    // after it reached the owner retires at once (CUM-826: a retry repeats it).
    switch (orch::onceAfterFire(*l, o)) {
      case orch::OnceAfterFire::RetryShort:
        l->nextRun = nowEpoch + orch::kWakeupRetrySec;
        persist();
        return;
      case orch::OnceAfterFire::Retire: {
        const std::string wid = l->id;
        const std::string wname = l->name;
        const std::string dropped = orch::droppedOneShotLine(*l);
        const bool failed = !o.ok;
        for (auto it = g_loops.begin(); it != g_loops.end(); ++it)
          if (it->id == wid) { g_loops.erase(it); break; }
        persist();
        if (failed && o.answered) {   // it reached the owner, then failed: retired, not repeated
          // Lane E2-COPYB (the owner's copy pass, row background:routine.answered_failure_*): the reminder already
          // arrived, so the retirement is logged and nothing more is said.
          alogf("loops: '%s' failed after it reached the owner (%s) - retired, not repeated", wname.c_str(),
                o.error.c_str());
        } else if (failed && g_alert) {
          alogf("loops: one-shot '%s' failed twice and was dropped (ref L02)", wname.c_str());
          g_alert(AlertLevel::Warn, wid, dropped);
        }
        return;
      }
      case orch::OnceAfterFire::NotOnce: break;
    }
    // A transiently failed fire with idempotent pre-work retries soon (lane M), unless
    // its turn reached the owner (CUM-826).
    if (orch::retriesSoon(o)) l->nextRun = nowEpoch + o.retryAfterSec;
    if (orch::isSemanticRepeat(*l, g_caps.maxRepeats)) {
      l->enabled = false; l->lastResult = orch::LastResult::Paused;
      l->pauseReason = orch::PauseReason::Repeated;
      if (g_alert) g_alert(AlertLevel::Warn, l->id, "Your routine \"" + l->name + "\" sent the same thing several times, "
                           "so it's paused. Reply /loop on " + l->id + " if you want it back.");
    } else if (!o.ok && orch::breakerTrips(*l, g_caps.maxConsecFails, isReservedStd(l->id))) {
      l->enabled = false; l->lastResult = orch::LastResult::Paused;
      l->pauseReason = orch::PauseReason::ConsecFails;
      if (g_alert) g_alert(AlertLevel::Warn, l->id, failingAlert(*l));
    }
    persist();
    alogf("loops: fired '%s' ok=%d tokens=%u next=%llu", l->name.c_str(), (int)o.ok,
          (unsigned)o.tokens.total(), (unsigned long long)l->nextRun);
  }
}

// The SNTP kick schedule. MAIN TASK ONLY (the net::link hook), and the ONLY thing that
// restarts the SNTP client: two producers interleaving stop/mode/init on the lwIP
// thread can trip lwIP's "mode set while running" assert. "Sync now" on tg_poll only
// raises s_sntpRequested; sntpTick consumes it.
static nimbus::wifi::SntpKick s_sntpKick;
static std::atomic<bool>      s_sntpRequested{false};

// Restart the SNTP client WITHOUT touching TZ (see applyTz). esp_sntp_* queue onto the
// lwIP thread in order.
static void restartSntpClient() {
  if (esp_sntp_enabled()) esp_sntp_stop();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, "pool.ntp.org");
  esp_sntp_setservername(1, "time.nist.gov");
  esp_sntp_setservername(2, "time.google.com");
  esp_sntp_init();
}

void sntpTick(uint32_t nowMs, bool netUp, bool upEdge) {
  using nimbus::wifi::SntpKick;
  if (s_sntpRequested.exchange(false)) s_sntpKick.request();
  const bool synced = memory::clockSynced();
  const SntpKick::Why w = s_sntpKick.tick(nowMs, netUp, upEdge, synced);
  if (w == SntpKick::Why::None) return;
  restartSntpClient();
  // Durable only for the evidence a bench reads: a link-up kick while the clock is still
  // unsynced (the boot join, or a reconnect before the first sync) and the owner's Sync
  // now. Backstop retries and re-syncs of a synced clock can repeat for hours on a
  // flapping or NTP-blocking network, so they stay RAM + serial only (flash wear).
  const bool durable = w == SntpKick::Why::Requested || (w == SntpKick::Why::LinkUp && !synced);
  const char* why = nimbus::wifi::sntpWhyName(w);
  const String tz = deviceTzOrUtc();
  if (durable) alogf("loops: SNTP kicked (tz=%s, %s)", tz.c_str(), why);
  else         alogif("loops: SNTP kicked (tz=%s, %s)", tz.c_str(), why);
}

// ---- mutations -------------------------------------------------------------
// The chat of the turn creating an agent loop ("" for an owner surface or no turn).
static std::string creatingTurnChat(bool byAgent) {
  if (!byAgent || !g_origin) return std::string();
  return g_origin();
}

// True (and sets `err`) if arming another one-shot wakeup would exceed the cap.
// Call with the loops lock held (createLoop does).
static bool wakeupArmedCapReached(std::string& err) {
  int armed = 0;
  for (const auto& e : g_loops)
    if (e.sched.kind == orch::SchedKind::Once && e.enabled) armed++;
  if (armed < orch::kWakeupMaxPending) return false;
  err = "you already have " + std::to_string(orch::kWakeupMaxPending) +
        " wakeups armed - cancel one (loop.cancel) or let one fire first";
  return true;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The page's own create, before it is staged (E2-SAY1): the sentence it shows, "" when the routine may be made.
std::string createRefusal(const String& prompt, ArduinoJson::JsonObjectConst schedule) {
  Lock lk;
  return agent::plain::routineRefusalLine(schedule, prompt.length(), g_caps, countedLoops());
}
#endif

CreateResult createLoop(const String& name, const String& prompt, const String& chatId,
                        ArduinoJson::JsonObjectConst schedule, bool byAgent,
                        bool inScheduledTurn) {
  Lock lk;
  CreateResult r;
  // Parse FIRST so the scheduled-turn rail can exempt one-shot wakeups: a
  // wakeup chaining another wakeup ("not done yet - check again in 30") is the
  // owner-designed follow-up pattern, bounded by the same daily governor;
  // creating a RECURRING loop from a scheduled turn stays refused (persistence).
  orch::SchedSpec probe;
  {
    std::string perr;
    if (!orch::parseSpec(schedule, g_caps, probe, perr)) { r.err = perr; return r; }
  }
  if (byAgent && inScheduledTurn && probe.kind != orch::SchedKind::Once) {
    r.err = "a scheduled loop cannot create loops"; return r;
  }
  if (probe.kind == orch::SchedKind::Once && wakeupArmedCapReached(r.err)) return r;
  if ((int)countedLoops() >= g_caps.maxCount) { r.err = "too many loops (max " + std::to_string(g_caps.maxCount) + ")"; return r; }
  if (prompt.length() == 0) { r.err = "prompt is required"; return r; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (prompt.length() > (size_t)orch::kLoopPromptMax) { r.err = createRefusal(prompt, schedule); return r; }   // never cut (E2-SAY1)
#endif
  orch::SchedSpec spec = probe;   // parsed once above

  LoopRecord l;
  l.id = genId();
  l.name = std::string(name.c_str()).substr(0, orch::kLoopNameMax);
  l.prompt = std::string(prompt.c_str()).substr(0, orch::kLoopPromptMax);
  // Remember the channel it was created from (CUM-505): an explicit chat wins, else
  // an agent-created loop takes the creating turn's chat (web chat, Telegram chat,
  // hold-to-talk), so it delivers where it was asked for.
  l.chatId = orch::originChat(std::string(chatId.c_str()), creatingTurnChat(byAgent));
  l.sched = spec;
  l.createdBy = byAgent ? orch::CreatedBy::Agent : orch::CreatedBy::Owner;
  l.enabled = true;
  l.approved = orch::autoApproved(l.sched.kind, byAgent, g_wakeupsAskFirst);
                            // Once wakeups are auto-approved even byAgent UNLESS
                            // the owner turned on "Wake-ups: ask me first" (CUM-27);
                            // recurring agent loops always await the owner.
  const uint64_t now = (uint64_t)time(nullptr);
  advanceNextRun(l, now, clockValid());
  g_loops.push_back(l);
  persist();
  // Raise the SINGLE approval card only when the loop actually lands pending - an
  // auto-approved wakeup must not tell the owner to approve something already
  // live, and evaluate() blocks a pending loop each tick without re-asking, so
  // there is no re-ask loop.
  if (byAgent && !l.approved) alertWaiting(l.id, l.name);
  r.ok = true; r.id = l.id; r.approved = l.approved;
  return r;
}

void alertWaiting(const std::string& id, const std::string& name) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  asksdev::dirty();   // the desk's card tells him, with buttons (E2-ASK2)
#else
  if (g_alert)
    g_alert(AlertLevel::Warn, id, "The assistant wants to set up a routine, \"" + name + "\". Reply /loop approve " + id +
            " to allow it, or /loop deny " + id + ".");
#endif
}

void alertOwner(const std::string& id, const std::string& msg) {
  if (g_alert) g_alert(AlertLevel::Warn, id, msg);
}

bool approveLoop(const String& id) {
  Lock lk;
  LoopRecord* l = findById(std::string(id.c_str()));
  if (!l) return false;
  l->approved = true;
  persist();
  return true;
}
bool setEnabled(const String& id, bool on) {
  Lock lk;
  LoopRecord* l = findById(std::string(id.c_str()));
  if (!l) return false;
  l->enabled = on;
  if (on) { l->consecFails = 0;                         // resume clears the breaker,
            l->tokensToday = 0;                          // ... the daily token budget (so a
                                                         // token-capped resume actually runs, not
                                                         // re-pause+re-alert - the "Resume to run it
                                                         // again" copy is now true),
            l->pauseReason = orch::PauseReason::None; }  // ... and the paused-reason badge
  else      l->pauseReason = orch::PauseReason::Owner;   // a deliberate owner pause (no fault)
  persist();
  return true;
}
bool cancelLoop(const String& id) {
  Lock lk;
  const std::string sid(id.c_str());
  if (isReservedStd(sid)) return false;   // reserved (dream): pause-only, never deletable
  for (auto it = g_loops.begin(); it != g_loops.end(); ++it)
    if (it->id == sid) { g_loops.erase(it); persist(); return true; }
  return false;
}

int count() { Lock lk; return (int)g_loops.size(); }

// Authoritative "why is this routine (not) firing" for the read surfaces
// (loopsJson + loopsText). An enabled+approved loop is evaluated live against the
// current clock + governor; a paused loop reports its persisted PauseReason so the
// pane can state WHY, not a bare "paused". chatAllowed is passed true here: a
// revoked chat auto-pauses the loop within a tick, so it surfaces via PauseReason
// rather than a cross-task allow-list call on the web reader. Call with the lock held.
static void loopReason(const LoopRecord& l, uint64_t now, bool clk,
                       const char*& slug, const char*& text) {
  if (!l.enabled) {
    slug = orch::pauseReasonSlug(l.pauseReason);
    text = orch::pauseReasonText(l.pauseReason);
    return;
  }
  orch::FireDecision d = orch::evaluate(l, g_dev, g_caps, now, clk, /*chatAllowed=*/true);
  // CUM-404/403: a routine that WOULD fire but is held back this tick by device
  // memory pressure (a fragmented heap) is not "scheduled" and not "failing" - say so
  // honestly. Transient (s_memDefer reflects the last tick), so it clears on its own
  // when memory frees. Only overrides the would-fire case; a not-due loop keeps its
  // countdown. (Copy: US English, no em dash, no space-hyphen-space.)
  if (d == orch::FireDecision::Fire && s_memDefer) {
    slug = "low-memory";
    text = "Waiting: the device is busy. It runs as soon as it can.";
    return;
  }
  slug = orch::fireReasonSlug(d);
  text = orch::fireReasonText(d);
}

String loopsJson() {
  Lock lk;
  const uint64_t now = (uint64_t)time(nullptr);
  const bool clk = clockValid();
  ArduinoJson::JsonDocument d;
  ArduinoJson::JsonArray arr = d.to<ArduinoJson::JsonArray>();
  static const char* kSched[] = {"interval", "daily", "weekly", "once"};
  static const char* kRes[]   = {"none", "ok", "fail", "skipped", "paused"};
  for (const LoopRecord& l : g_loops) {
    if (!listed(l)) continue;
    ArduinoJson::JsonObject o = arr.add<ArduinoJson::JsonObject>();
    o["id"] = l.id; o["name"] = l.name; o["prompt"] = l.prompt;
    o["chatId"] = l.chatId;
    o["kind"] = kSched[(int)l.sched.kind % 4];
    if (l.sched.kind == orch::SchedKind::Interval ||
        l.sched.kind == orch::SchedKind::Once) o["everySec"] = l.sched.intervalSec;
    else { char at[6]; snprintf(at, sizeof at, "%02u:%02u", l.sched.minuteOfDay / 60, l.sched.minuteOfDay % 60); o["at"] = at; o["weekMask"] = l.sched.weekMask; }
    o["byAgent"]   = (l.createdBy == orch::CreatedBy::Agent);
    o["reserved"]  = isReservedStd(l.id);   // system loop: web UI hides delete
    o["enabled"]   = l.enabled;
    o["approved"]  = l.approved;
    o["nextRun"]   = l.nextRun;
    o["lastRun"]   = l.lastRun;
    o["lastResult"] = kRes[(int)l.lastResult % 5];
    o["firesToday"]  = l.firesToday;
    o["tokensToday"] = l.tokensToday;
    o["consecFails"] = l.consecFails;
    if (!l.lastErr.empty()) o["lastErr"] = l.lastErr;   // why the last fire failed
    // Why it is / isn't firing right now (empty text = firing or simply scheduled;
    // the pane shows the next-run countdown for those). whyCode is the stable slug.
    const char* rslug; const char* rtext;
    loopReason(l, now, clk, rslug, rtext);
    o["why"]     = rtext;
    o["whyCode"] = rslug;
  }
  String out; ArduinoJson::serializeJson(d, out);
  return out;
}

String wakeupsJson() {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  const bool queued = webMutationsWaiting();   // asked first: what is no longer waiting now stands in the table below
#else
  constexpr bool queued = false;
#endif
  Lock lk;
  return String(orch::withQueued(orch::dumpWakeupsApi(g_loops, g_wakeupsAskFirst, (uint64_t)time(nullptr), g_quietEnd),
                                 queued).c_str());
}

bool wakeupsAskFirst() { Lock lk; return g_wakeupsAskFirst; }

bool routineGrants() { Lock lk; return g_routineGrants; }

void setRoutineGrants(bool on) {
  Lock lk;
  if (g_routineGrants == on) return;
  g_routineGrants = on;
  persistWakeupMode();
}

bool hasRoutines() {
  Lock lk;
  for (const auto& l : g_loops)
    if (l.sched.kind != orch::SchedKind::Once && !isReservedStd(l.id) && listed(l)) return true;
  return false;
}

void setWakeupsAskFirst(bool on) {
  Lock lk;
  if (g_wakeupsAskFirst == on) return;
  g_wakeupsAskFirst = on;
  persistWakeupMode();
}

// /loops's words for a paused routine's way back (lane E2-COPYB): what /loop on does for it.
static const char* resumeHint(orch::PauseReason p) {
  if (p == orch::PauseReason::ConsecFails) return " to try again)";
  if (p == orch::PauseReason::LoopTokens) return " to turn it back on)";
  return " to start it again)";
}

// "once, in about 12 min", "every 30 min", "every day at 08:00", "every Mon, Thu at 08:00".
static String scheduleWords(const LoopRecord& l, uint64_t now) {
  if (l.sched.kind == orch::SchedKind::Once)
    return "once, in about " + String((uint32_t)((l.nextRun > now) ? (l.nextRun - now) / 60 : 0)) + " min";
  if (l.sched.kind == orch::SchedKind::Interval) return "every " + String(l.sched.intervalSec / 60) + " min";
  static const char kDayNames[] = "SunMonTueWedThuFriSat";
  char at[6];
  snprintf(at, sizeof at, "%02u:%02u", l.sched.minuteOfDay / 60, l.sched.minuteOfDay % 60);
  String days;
  for (int d = 0; d < 7 && l.sched.kind != orch::SchedKind::Daily; ++d)
    if (l.sched.weekMask & (1u << d)) days += (days.length() ? ", " : "") + String(kDayNames + d * 3).substring(0, 3);
  return "every " + (days.length() ? days : String("day")) + " at " + at;
}

// A reason sentence as a clause after the schedule: "Paused after ..." -> "paused after ...", no full stop.
static String clause(const char* text) {
  String c = text;
  if (c.length() && c[0] >= 'A' && c[0] <= 'Z') c.setCharAt(0, (char)(c[0] + 32));
  if (c.endsWith(".")) c.remove(c.length() - 1);
  return c;
}

String loopsText() {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  asksdev::look();   // the number of each one that waits (E2-ASK2)
  Lock lk;
  bool none = true;
  for (const LoopRecord& l : g_loops) none = none && !listed(l);
#else
  Lock lk;
  const bool none = g_loops.empty();
#endif
  if (none) return "No routines yet. Just ask, for example: \"every morning at 8, send me the weather\".";
  const uint64_t now = (uint64_t)time(nullptr);
  const bool clk = clockValid();
  String s = "Your routines:\n";
  for (const LoopRecord& l : g_loops) {
    if (!listed(l)) continue;
    const char* const id = l.id.c_str();
    for (const char* piece : {"\xE2\x80\xA2 ", l.name.c_str(), " (", id, "): "}) s += piece;
    s += scheduleWords(l, now);
    if (l.createdBy == orch::CreatedBy::Agent && !l.approved) {
      s += ", waiting for your OK: send /loop approve ";
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      const uint32_t n = asksdev::number(plain::AskKind::Routine, l.id);
      s += n ? String((unsigned)n) : l.id.c_str();
#else
      s += id;
#endif
    } else if (!l.enabled) {
      s += ", ";
      s += clause(orch::pauseReasonText(l.pauseReason));
      s += " (send /loop on ";
      s += id;
      s += resumeHint(l.pauseReason);
    } else {
      // Enabled + approved: surface a live block reason (no clock, rate window,
      // caps) so a routine that is not firing never looks simply idle.
      const char* rslug; const char* rtext;
      loopReason(l, now, clk, rslug, rtext);
      if (rtext[0]) (s += ". ") += rtext;
    }
    s += "\n";
  }
  return s;
}

// ---- web staging (AsyncTCP task -> drained on tg_poll) --------------------
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static std::list<std::string> s_pending;   // guarded by s_mux; a list, so staging only links a node in

void stageWebMutation(const String& json) {
  std::list<std::string> one(1, std::string(json.c_str()));   // its memory is made before the lock
  portENTER_CRITICAL(&s_mux);
  s_pending.splice(s_pending.end(), one);
  portEXIT_CRITICAL(&s_mux);
}

// "quiet_end" staged value ("HH:MM" local) -> the setting; refuses anything else.
static void applyQuietEndValue(const char* v) {
  int h = -1, m = -1;
  if (sscanf(v, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60)
    setQuietHoursEndMinute((uint16_t)(h * 60 + m));
  else
    alogf("loops: refused quiet_end value '%.12s' (want HH:MM)", v);
}

// A web delete (lane E2-Z3, G81): on engine 2 the id cancelLoop removed is recorded, and its state
// file is forgotten once the batch has released the loops lock (forget takes the card lock), as
// /loop delete does. tg_poll only, like the drain.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static std::vector<String> s_forgotten;
static void webDelete(const char* id) {
  if (cancelLoop(id)) s_forgotten.push_back(id);
}
static void forgetStates() {
  for (const String& fid : s_forgotten) scheduledev::forget(std::string(fid.c_str()));
  s_forgotten.clear();
}
#else
static void webDelete(const char* id) { cancelLoop(id); }
static void forgetStates() {}
#endif

void drainWebMutations() {
  std::list<std::string> done;
  orch::StagedBatch batch;   // a change stays in s_pending until it is applied (webMutationsWaiting)
  portENTER_CRITICAL(&s_mux);
  batch.open(s_pending);
  portEXIT_CRITICAL(&s_mux);
  const std::string* j = batch.next();
  if (!j) return;
  {
  Lock lk;   // apply the batch atomically vs AsyncTCP readers (recursive: the
             // create/approve/… sub-calls re-take it harmlessly)
  for (; j; j = batch.next()) {
    ArduinoJson::JsonDocument d;
    if (ArduinoJson::deserializeJson(d, *j)) continue;
    const char* action = d["action"] | "";
    const char* id = d["id"] | "";
    if (!strcmp(action, "create")) {
      const CreateResult made = createLoop(d["name"] | "", d["prompt"] | "", d["chatId"] | "",
                                           d["schedule"].as<ArduinoJson::JsonObjectConst>(), false, false);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2   // the page asked first (createRefusal): two for the last place
      if (!made.ok) alogf("loops: a routine from the page was not made: %s", made.err.c_str());
#endif
    } else if (!strcmp(action, "approve")) { approveLoop(id);
    } else if (!strcmp(action, "pause"))   { setEnabled(id, false);
    } else if (!strcmp(action, "resume"))  { setEnabled(id, true);
    } else if (!strcmp(action, "delete"))  { webDelete(id);
    } else if (!strcmp(action, "wakeup_mode")) {
      // "Wake-ups: ask me first" toggle from the web surface (CUM-27).
      const char* v = d["value"] | "";
      setWakeupsAskFirst(!strcmp(v, "ask"));
    } else if (!strcmp(action, "quiet_end")) {
      // "Quiet hours end at" from the web surface (owner design, 9/11 Nov):
      // value is "HH:MM" local; self-wakeups fire at this minute.
      applyQuietEndValue(d["value"] | "");
    } else if (!strcmp(action, "tzapply")) {
      // devTz was already persisted on the AsyncTCP task (NVS is mutexed);
      // the tz APPLY must run here - g_loops is single-writer on tg_poll, and
      // setenv/tzset must not race this task's own localtime_r/mktime calls.
      onTzChanged();
    } else if (!strcmp(action, "sntp")) {
      // "Sync now": ask the main-task kick schedule for a restart (it is the one
      // SNTP producer, and it rate-limits to one kick per 10 s). The badge flips via
      // the normal /api/state poll.
      s_sntpRequested.store(true);
    }
  }
  }   // the loops lock is released here
  portENTER_CRITICAL(&s_mux);
  batch.close(s_pending, done);
  portEXIT_CRITICAL(&s_mux);
  forgetStates();
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
bool webMutationsWaiting() {
  portENTER_CRITICAL(&s_mux);
  const bool waiting = !s_pending.empty();
  portEXIT_CRITICAL(&s_mux);
  return waiting;
}

// ---- engine 2: the schedule tool's view of the table (lane RB-U1b, schedule_device.cpp) -------
void withTable(const std::function<void(std::vector<LoopRecord>&)>& fn) {
  Lock lk;
  fn(g_loops);
}
bool saveTable(const std::vector<LoopRecord>& loops) {
  return agent::writeFileAtomic(kLoopPath, orch::dumpLoops(loops), "loops", false);
}
uint64_t firstRun(const LoopRecord& l, uint64_t nowEpoch) { return nextRunFor(l, nowEpoch, clockValid()); }
bool wallClockValid() { return clockValid(); }
CivilTime localOf(uint64_t epoch) { return nowCivilLocal(epoch); }
uint64_t epochOfLocal(const CivilTime& c) { return civilToEpoch(c); }
std::string freshId(const std::vector<LoopRecord>& loops) {
  for (;;) {
    const std::string id = genId();
    bool taken = false;
    for (const auto& l : loops) taken = taken || l.id == id;
    if (!taken) return id;
  }
}
int maxCount() {
  Lock lk;
  return g_caps.maxCount;
}
uint32_t minIntervalSec() {
  Lock lk;
  return g_caps.minIntervalSec;
}
int maxRunsPerDay() {
  Lock lk;
  return g_caps.maxFiresPerDay;
}
#endif

}  // namespace loops
}  // namespace agent
