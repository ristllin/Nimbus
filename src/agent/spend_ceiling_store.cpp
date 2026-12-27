#include "spend_ceiling_store.h"

#include <Arduino.h>
#include <LittleFS.h>

#include <esp_heap_caps.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#include "fs_atomic.h"
#if NIMBUS_SPEND_FIGURES
#include "degraded_device.h"   // othersAnswer
#endif
#include "nimbus/orch/loop_delivery.h"   // deliveryChannelOf - which chats get the paused reply
#include "nimbus/orch/model_price_defaults.h"   // setCustomEndpointPaid - the custom endpoint's estimate
#include "nimbus/orch/provider_park.h"   // the one per-provider park: its pause switch
#include "nimbus/orch/price_file.h"      // pricesKnown: a floor waits for the stored price file
#include "nimbus/orch/seam_meter.h"      // installCallMeter
#include "nimbus/orch/spend_guard.h"     // customEndpointIsLocal, the provisional month, the ledger floor
#include "nimbus/orch/usage_ledger.h"    // civilDayKey - the daily warning's local day
#include "store.h"
#include "../sys/agent_log.h"
#include "../sys/config_nvs.h"   // notePersist: an owner edit that did not store answers 507
#include "../sys/web_task.h"     // webTake: the web task never waits out a commit's flash write
#include "../sys/lock_within.h"  // takeWithin: the figures before a planned restart

namespace agent {
namespace spend {

namespace {

using nimbus::orch::NoticeChannel;
using nimbus::orch::ProviderCaps;
using nimbus::orch::SpendCeiling;

constexpr const char* kPath = "/data/spend_ceiling.txt";
constexpr size_t kFileMax = 2048;   // the main line and a row per provider; longer is not ours
// Lane QW4: what a start without a clock owes the counts once it is set (ClockDebt in
// spend_guard.h: the ledger's estimate of this month, and the spend made meanwhile), kept
// in a file of its own (the ceiling file's format is shared with earlier releases),
// written before the ceiling file and removed once a save holds no debt.
constexpr const char* kSeedPath = "/data/spend_seed.txt";

struct PendingRow {
  char     provider[16];
  uint64_t micro;
};

// The state behind g_mx lives in PSRAM (docs/memory.md): only the locks and the atomics
// the main loop reads stay in internal RAM.
struct State {
  SpendCeiling          c;
  nimbus::orch::DaySpend day;
  ProviderCaps          caps;
  nimbus::orch::MonthSpend months;          // lane E2-SPD1: the owner's monthly warning
  bool                  loaded = false;
  bool                  dirty = false;      // RAM holds a state the file does not
  bool                  held = false;       // ... because a turn runs (writeHeld; lane E2-LAT2)
  uint64_t              pendingInFile = 0;  // the running turn's rounds the file counts already
  // Lane E2-SPD1: the file exists but would not open: nothing is written over it (the owner's figures are in it), the
  // counts run on the ledger's estimates, the open is tried again (each tick, then every tenth), and the owner is told
  // once. A figure he sets meanwhile applies in RAM at once and wins over the file's when it reads (unreadSet).
  bool                  unread = false;
  uint8_t               unreadTold = 0;     // bit per NoticeChannel
  uint32_t              reopenTries = 0;
  uint8_t               unreadSet = 0;      // nimbus::orch::kSet* bits
  nimbus::orch::ClockDebt debt;             // owed once the clock is set (kSeedPath)
  bool                  debtOnDisk = false; // kSeedPath exists
  uint32_t              debtHash = 0;       // the marker content last written (no rewrite of the same)
  uint32_t              reportSeq = 0;      // each report's order (a stale one never lands)
  uint64_t              pending = 0;        // the turn in flight's billed rounds (RAM only)
  PendingRow            pend[ProviderCaps::kMaxRows] = {};   // ... by provider
  uint32_t              lastLog = 0;        // the last "write failed" log line (rate limit)
};
State& psramState() {
  void* p = heap_caps_calloc(1, sizeof(State), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_calloc(1, sizeof(State), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) abort();   // cannot happen at static-init time; a static never fails either
  return *new (p) State();
}

std::mutex g_mx;
State&     g_st = psramState();   // guarded by g_mx
// The screen line's view, read lock-free by the watched main loop (it never waits for
// g_mx: a commit holds it across a flash write).
std::atomic<bool>     g_frozenView{false};
std::atomic<uint64_t> g_limitView{SpendCeiling::kDefaultLimitMicro};
std::atomic<uint64_t> g_dailyView{0};
std::atomic<bool>     g_loadedView{false};   // the file is loaded and the park holds its freezes
#if NIMBUS_SPEND_FIGURES
std::atomic<uint64_t> g_dayCapView{0};        // lane E2-SPD1: the daily cap the screen line names
#endif

#if defined(NIMBUS_NATIVE)
int64_t g_testClock = 0;   // lane E2-SPD1: the host test's system clock (0 = not set)
int64_t systemNow() { return g_testClock; }
#else
int64_t systemNow() { return (int64_t)time(nullptr); }
#endif

// Lane QW4 round 3 (merge review major 5): the clock, else the newest server date seen
// plus the uptime since (a network that blocks NTP never sets the clock), so the month
// rolls and the provisional count settles either way.
time_t spendNow() { return (time_t)nimbus::orch::serverClock().epoch(systemNow(), millis()); }
uint32_t monthNow() { return nimbus::orch::ceilingMonthKey(nimbus::orch::serverClock().epoch(systemNow(), millis())); }
nimbus::orch::LocalDate dateNow() { return nimbus::orch::localDateOf(spendNow()); }
#if NIMBUS_SPEND_FIGURES
uint32_t dayNow() { return nimbus::orch::localDayKeyOf(spendNow()); }   // lane E2-SPD1: the tested day rule
#else
uint32_t dayNow() {
  const nimbus::orch::LocalDate d = dateNow();
  return d.valid() ? nimbus::orch::civilDayKey(d.year, d.month, d.day) : 0;
}
#endif

// Lane QW4: a missing file is the first boot; a file that exists but would not open is
// asked again a few times (a transient LittleFS failure, short of memory for its buffer,
// must never pass for a torn file and have the good one recounted and overwritten). Only
// a file that keeps failing, or whose body is not ours, is recounted from the ledger.
enum class FileRead : uint8_t { Missing, Read, Unreadable };
FileRead readFile(std::string& out) {
  out.clear();
  if (!LittleFS.exists(kPath)) return FileRead::Missing;
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (attempt) delay(50);
    File f = LittleFS.open(kPath, "r");
    if (!f) continue;
    if (f.size() <= kFileMax) {   // longer is not ours: read as torn
      const String s = f.readString();
      out.assign(s.c_str(), s.length());
    }
    f.close();
    return FileRead::Read;
  }
  return FileRead::Unreadable;
}

uint32_t textHash(const std::string& s) {
  uint32_t h = 2166136261u;
  for (char ch : s) h = (h ^ (uint8_t)ch) * 16777619u;
  return h;
}

// Caller holds g_mx. The clock debt's marker (kSeedPath), read once at load: a marker
// that is there but unreadable owes the seed (fail-closed).
void loadDebtLocked() {
  g_st.debt = nimbus::orch::ClockDebt();
  g_st.debtOnDisk = LittleFS.exists(kSeedPath);
  if (!g_st.debtOnDisk) return;
  File f = LittleFS.open(kSeedPath, "r");
  const String text = f ? f.readString() : String();
  if (f) f.close();
  g_st.debt.deserialize(std::string(text.c_str(), text.length()));
  g_st.debtHash = textHash(std::string(text.c_str(), text.length()));
}

// Caller holds g_mx. The marker follows the debt: written (before the ceiling file, so a
// restart in between still owes it) while anything must survive a restart, removed once
// a ceiling file holding no debt is saved (afterSave).
void saveDebtLocked(bool afterSave) {
  const std::string m = g_st.debt.serialize();
  if (m.empty()) {
    if (afterSave && g_st.debtOnDisk && LittleFS.remove(kSeedPath)) g_st.debtOnDisk = false;
    return;
  }
  if (afterSave || (g_st.debtOnDisk && textHash(m) == g_st.debtHash)) return;
  LittleFS.mkdir("/data");
  if (!agent::writeFileAtomic(kSeedPath, m, "spend_seed", false)) {
    alogf("spend: the clock-wait record was not saved - the counts hold in RAM");
    return;
  }
  g_st.debtOnDisk = true;
  g_st.debtHash = textHash(m);
}

#if NIMBUS_SPEND_FIGURES
// Caller holds g_mx: the file's text. The running turn's billed rounds are counted in it (they are RAM only until the
// turn is filed), so a restart inside a long turn still knows what it cost (lane E2-LAT2).
std::string fileTextLocked() {
  if (!g_st.pending) return nimbus::orch::spendFileText(g_st.c, g_st.day, g_st.caps, g_st.months);
  SpendCeiling c = g_st.c;
  nimbus::orch::DaySpend day = g_st.day;
  std::unique_ptr<ProviderCaps> caps(new ProviderCaps(g_st.caps));   // off the turn's stack
  c.add(g_st.pending, monthNow());
  day.add(g_st.pending, dayNow());
  for (const PendingRow& r : g_st.pend)
    if (r.provider[0]) caps->add(r.provider, r.micro, dateNow());
  return nimbus::orch::spendFileText(c, day, *caps, g_st.months);
}
#endif

// Caller holds g_mx. A failed write leaves the state dirty (tick retries).
bool persistLocked() {
#if NIMBUS_SPEND_FIGURES
  if (g_st.unread) {   // never over a file that would not open (lane E2-SPD1): it holds the owner's figures
    saveDebtLocked(/*afterSave=*/false);   // the clock-wait record is its own file: it is still owed across a restart
    g_st.dirty = true;
    return false;
  }
#endif
  LittleFS.mkdir("/data");
  saveDebtLocked(/*afterSave=*/false);
#if NIMBUS_SPEND_FIGURES
  // Lane E2-SPD1: the owner's figures ride the same file.
  const bool ok = agent::overwriteFileWhole(kPath, fileTextLocked(), "spend_ceiling", false);
#else
  const bool ok = agent::writeFileAtomic(
      kPath, nimbus::orch::serializeCeilingFile(g_st.c, g_st.day, g_st.caps), "spend_ceiling", false);
#endif
  g_st.dirty = !ok;
  g_st.held = false;
  if (ok) g_st.pendingInFile = g_st.pending;
  if (ok) saveDebtLocked(/*afterSave=*/true);
  if (!ok) {
    const uint32_t now = millis();
    if (g_st.lastLog == 0 || now - g_st.lastLog > 60000) {
      g_st.lastLog = now ? now : 1;
      alogf("spend: limits file write failed - the freezes hold in RAM, retrying");
    }
  }
  return ok;
}

// Caller holds g_mx. Lane E2-SPD1: a change that could not be saved because the spend file would not open is kept in
// RAM (it applies now and is saved once the file reads, his figure winning); false otherwise (the caller undoes it).
bool keptUnreadLocked(uint8_t figure) {
#if NIMBUS_SPEND_FIGURES
  if (g_st.unread) {
    g_st.unreadSet |= figure;
    return true;
  }
#endif
  (void)figure;
  return false;
}

// Caller holds g_mx. The owner's provider limits (the usage ledger's budget cents) into
// the counts; with any limit set the overall ceiling is off unless the owner chose one.
bool applyRulesLocked() {
  std::vector<nimbus::orch::CapRule> rules;
  store::providerCapRules(rules);
  bool changed = g_st.caps.setRules(rules, dateNow());
  changed = g_st.c.setProviderCaps(g_st.caps.anyCap()) || changed;
  return changed;
}

// Caller holds g_mx. Each provider's count starts from the ledger's estimate for its
// current period (fail-closed: the period, not "since the update"), on top of whatever
// the row counted meanwhile (a provisional count made while the clock was unset).
void seedProvidersLocked() {
  std::vector<std::pair<std::string, uint64_t>> seeds;
  store::providerPeriodSeeds(seeds);
  for (const auto& s : seeds) {
    const int row = g_st.caps.find(s.first.c_str());
    const uint64_t had = row >= 0 ? g_st.caps.rows[row].spentMicro : 0;
    g_st.caps.seed(s.first.c_str(), nimbus::orch::addSatMicro(had, s.second), dateNow());
  }
}

// Caller holds g_mx. Lane QW4: the ledger's estimates need the date. Without a clock the
// counts start provisionally (month 0, enforced at once) and owe the seed (kSeedPath).
void oweSeedLocked(bool migration) {
  const uint8_t v = migration ? 2 : (g_st.debt.seed ? g_st.debt.seed : 1);
  if (g_st.debt.seed == v) return;
  g_st.debt.seed = v;   // saved by the caller's persistLocked
  alogf("spend: the clock is not set - counting from zero and enforcing the ceiling now; "
        "this month's earlier spend is added once the clock is set");
}

bool floorLocked();
void refreshCustomPricing();

// Caller holds g_mx. The first valid clock after counts made without one settles what
// they owe (ClockDebt::settle: the provisional count moves into this month, a count
// still filed under an earlier month starts the new month with the spend made
// meanwhile, an owed seed adds the ledger's estimates on top, a load made with no clock
// is floored at the ledger), with the first-boot notice of a device that spent before
// this release. False when nothing is owed or the clock is still unset.
// Lane E2-SML4: a floor waits for the stored price file; and in a commit (`floor` false) for the frozen() behind it: the
// ledger holds that bill already, and a floor taken before it is counted would count it twice.
bool reconcileLocked(bool floor = true) {
  const uint32_t month = monthNow();
  const bool prices = floor && nimbus::orch::pricesKnown();
  if (month == 0 || !g_st.debt.owed(prices)) return false;
  const uint64_t mtd = g_st.debt.needsLedger() ? store::monthToDateMicro() : 0;
  const nimbus::orch::ClockDebt::Settled done = g_st.debt.settle(g_st.c, month, mtd, prices);
  const bool changed = g_st.caps.roll(dateNow()) || done.changed;
  if (!done.seeded) return changed;
  seedProvidersLocked();
  g_st.day.add(store::todayMicro(), dayNow());
  if (done.migration) g_st.c.owesMigration(store::telegramToken().length() > 0);
  alogf("spend: the clock is set - this month's earlier spend added (so far %s)",
        nimbus::orch::formatUsd(g_st.c.spentMicro).c_str());
  return true;
}

// The first boot on this release (no file): a device that already spent starts this
// month's counts from the ledger's estimates and owes the owner one notice. Lane QW4:
// with no clock yet the counts start at once (month 0, the ceiling enforced) and the
// ledger's part is added when the clock is set (reconcileLocked).
void firstLoadLocked() {
  const bool spentBefore = store::usageHasHistory();
  const bool clock = monthNow() != 0;
  if (clock) g_st.debt = nimbus::orch::ClockDebt();   // the first file starts from the ledger itself
  g_st.c = SpendCeiling::firstBoot(monthNow(), spentBefore && clock,
                                   spentBefore && clock ? store::monthToDateMicro() : 0,
                                   store::telegramToken().length() > 0);
  g_st.day = nimbus::orch::DaySpend();
  g_st.day.add(spentBefore && clock ? store::todayMicro() : 0, dayNow());
  g_st.caps = ProviderCaps();
  if (spentBefore && clock) seedProvidersLocked();
  if (spentBefore && !clock) oweSeedLocked(/*migration=*/true);
  applyRulesLocked();
  alogf("spend: limits file created (overall %s, month %lu, so far %s, provider limits %s%s)",
        g_st.c.active() ? nimbus::orch::formatUsd(g_st.c.limitMicro).c_str() : "off",
        (unsigned long)g_st.c.monthKey, nimbus::orch::formatUsd(g_st.c.spentMicro).c_str(),
        g_st.caps.anyCap() ? "set" : "none",
        !spentBefore ? "" : clock ? ", first-boot notice owed" : ", first-boot notice owed once the clock is set");
  persistLocked();
}

// Caller holds g_mx. A torn, foreign or unopenable file: the default ceiling over a zero
// count would un-freeze a frozen device, so the counts restart from the ledger's
// estimates (with no clock: provisionally, owing that seed).
void recountLocked(const char* why) {
  g_st.c = SpendCeiling();
  g_st.c.monthKey = monthNow();
  g_st.c.add(store::monthToDateMicro(), g_st.c.monthKey);
  g_st.caps = ProviderCaps();
  if (monthNow() != 0) {
    seedProvidersLocked();
    g_st.debt.seed = 0;   // the recount is the ledger's estimate already
  } else {
    oweSeedLocked(/*migration=*/false);
  }
#if NIMBUS_SPEND_FIGURES
  nimbus::orch::recountDay(g_st.day, store::todayMicro(), dayNow());   // lane E2-SPD1: a daily cap's stop holds
#endif
  alogf("spend: limits file %s - recounted this month from the usage ledger", why);
  persistLocked();
}

// Caller holds g_mx: the file into the state (or the first file, or a recount). True for
// a file from the release before provider limits were counted here.
bool readStateLocked() {
  std::string text;
  const FileRead r = readFile(text);
  bool earlier = false;
  if (r == FileRead::Missing) {
    firstLoadLocked();
  } else if (r == FileRead::Unreadable) {
#if NIMBUS_SPEND_FIGURES
    g_st.unread = true;   // lane E2-SPD1: the recount below writes nothing over it
#endif
    recountLocked("would not open");
#if NIMBUS_SPEND_FIGURES
  } else if (!nimbus::orch::readSpendFileText(text, g_st.c, g_st.day, g_st.caps, g_st.months, &earlier)) {
    recountLocked("unreadable");   // lane E2-SPD1: the figures were read all the same (the recount keeps them)
#else
  } else if (!nimbus::orch::deserializeCeilingFile(text, g_st.c, g_st.day, g_st.caps, &earlier)) {
    recountLocked("unreadable");
#endif
  }
  if (earlier && store::usageHasHistory()) {   // only a file that read (deserializeCeilingFile) sets it
    if (monthNow() == 0) {
      oweSeedLocked(/*migration=*/false);
    } else {
      seedProvidersLocked();
      g_st.day.add(store::todayMicro(), dayNow());
    }
  }
  return earlier;
}

// Caller holds g_mx. Lane QW4: the count read back never sits below the usage ledger's
// estimate of this month (a commit whose file write failed before a restart is still
// counted). Needs the clock; a provisional count is floored when it is reconciled.
bool floorLocked() {
  const uint32_t month = monthNow();
  if (month == 0 || g_st.debt.seed || g_st.debt.floor) return false;
  const uint64_t before = g_st.c.spentMicro;
  if (!nimbus::orch::floorFromLedger(g_st.c, month, store::monthToDateMicro())) return false;
  alogf("spend: this month's count raised to the usage ledger's estimate (%s, was %s)",
        nimbus::orch::formatUsd(g_st.c.spentMicro).c_str(), nimbus::orch::formatUsd(before).c_str());
  return true;
}

// Caller holds g_mx. Lane QW4: the counts load with or without a clock. Without one they
// count into a provisional month and the ceiling holds at once (fail-closed); the first
// valid clock reconciles them (reconcileLocked). False only while the file area is not
// mounted. The custom endpoint is classified first: a recount or seed prices the
// ledger's history with it.
bool loadedLocked() {
  if (g_st.loaded) return true;
  if (!agent::flashMounted()) return false;
  refreshCustomPricing();
  g_st.loaded = true;
  loadDebtLocked();
  g_st.debt.floor = monthNow() == 0 || !nimbus::orch::pricesKnown();
  const bool earlier = readStateLocked();
  bool changed = applyRulesLocked() || earlier;
  // The owner's provider limits now stop paid calls (and the overall ceiling is off for
  // them): one notice saying which limits apply.
  if (earlier && g_st.caps.anyCap()) g_st.c.owesMigration(store::telegramToken().length() > 0);
  changed = reconcileLocked() || changed;
  changed = g_st.c.roll(monthNow()) || changed;
  changed = g_st.caps.roll(dateNow()) || changed;
  changed = g_st.day.roll(dayNow()) || changed;
  changed = floorLocked() || changed;
  if (changed) persistLocked();
  g_dailyView.store(g_st.day.thresholdMicro);
  return true;
}

uint64_t pendingOfLocked(const char* provider) {
  for (const PendingRow& r : g_st.pend)
    if (r.provider[0] && std::strncmp(r.provider, provider, sizeof(r.provider) - 1) == 0) return r.micro;
  return 0;
}

// ---- the park ------------------------------------------------------------------------
// The freezes ride the one per-provider park (lane K2). The overall one pauses every
// provider (cause "spend ceiling"); a provider's own limit pauses that provider alone
// (cause "provider limit"), so every seam that consults the park (the chat fabric, the
// sub-agent picker, embeddings, the caption step, speech, the download scan, image
// generation) answers "paused" for it while the others keep working. The park keeps the
// pauses in RAM only: this file is the source of truth, re-applied at every report.

void freezeToPark(bool isFrozen) {
  if (isFrozen)
    nimbus::orch::providerPark().pause(nimbus::orch::kPauseAllProviders, nimbus::orch::kPauseSpendCeiling);
  else
    nimbus::orch::providerPark().resume(nimbus::orch::kPauseAllProviders, nimbus::orch::kPauseSpendCeiling);
}

struct ProviderFreezes {
  char     provider[ProviderCaps::kMaxRows][16] = {};
  bool     frozen[ProviderCaps::kMaxRows] = {};
  uint8_t  n = 0;
  uint32_t seq = 0;   // lane QW4: taken under g_mx, so the reports land in state order
};

// Caller holds g_mx: each tracked provider's freeze (its count plus its turn in flight).
ProviderFreezes freezesLocked() {
  ProviderFreezes f;
  for (int i = 0; i < (int)g_st.caps.n; ++i) {
    const ProviderCaps::Row& r = g_st.caps.rows[i];
    std::strncpy(f.provider[f.n], r.provider, sizeof(f.provider[0]) - 1);
    f.frozen[f.n] = g_st.caps.frozenWith(r.provider, pendingOfLocked(r.provider));
    ++f.n;
  }
  return f;
}

std::mutex g_parkMx;   // the applied pauses (never held with g_mx)
ProviderFreezes g_applied;

// Hands each change of a provider's freeze to the park (a change only: the park is not
// asked again for a pause it already holds).
void applyProviderFreezes(const ProviderFreezes& want) {
  std::lock_guard<std::mutex> lk(g_parkMx);
  for (int i = 0; i < (int)want.n; ++i) {
    int at = -1;
    for (int j = 0; j < (int)g_applied.n; ++j)
      if (std::strcmp(g_applied.provider[j], want.provider[i]) == 0) at = j;
    if (at < 0 && g_applied.n < ProviderCaps::kMaxRows) {
      at = g_applied.n++;
      std::strncpy(g_applied.provider[at], want.provider[i], sizeof(g_applied.provider[0]) - 1);
      g_applied.frozen[at] = !want.frozen[i];   // force the first report through
    }
    if (at < 0 || g_applied.frozen[at] == want.frozen[i]) continue;
    g_applied.frozen[at] = want.frozen[i];
    if (want.frozen[i]) {
      nimbus::orch::providerPark().pause(want.provider[i], nimbus::orch::kPauseProviderLimit);
      alogf("spend: %s paused - its monthly limit is reached", want.provider[i]);
    } else {
      nimbus::orch::providerPark().resume(want.provider[i], nimbus::orch::kPauseProviderLimit);
    }
  }
}

// ---- notices ---------------------------------------------------------------------------

// Caller holds g_mx. Lane E2-SPD1: the one stop decision over the stored counts and the turn
// in flight (the monthly ceiling, then the daily cap); an engine-1 image reads the ceiling alone.
nimbus::orch::SpendStop stopLocked() {
#if NIMBUS_SPEND_FIGURES
  return nimbus::orch::spendStopFor(g_st.c, g_st.day, g_st.pending);
#else
  return g_st.c.frozenWith(g_st.pending) ? nimbus::orch::SpendStop::Month : nimbus::orch::SpendStop::None;
#endif
}

nimbus::orch::CeilingFacts factsLocked() {
  nimbus::orch::CeilingFacts f;
  f.limitMicro = g_st.c.limitMicro;
  f.spentMicro = g_st.c.spentMicro;
  f.monthKey = g_st.c.monthKey;
  const nimbus::orch::LocalDate d = dateNow();
  if (d.valid()) f.dayOfMonth = d.day;
  const String host = store::resolvedOrchHost();
  if (host.length()) f.headModel = store::orchModel(host).c_str();
#if NIMBUS_SPEND_FIGURES
  f.dayCapMicro = g_st.day.capMicro;   // lane E2-SPD1: a stop by the daily cap is worded as one
  f.dayStop = stopLocked() == nimbus::orch::SpendStop::Day;
#endif
  return f;
}

nimbus::orch::CapFacts capFactsLocked(int row) {
  nimbus::orch::CapFacts f;
  const ProviderCaps::Row& r = g_st.caps.rows[row];
  f.provider = r.provider;
  f.capMicro = r.capMicro;
  f.spentMicro = r.spentMicro;
  f.periodKey = r.periodKey;
  f.resetDay = r.resetDay;
  return f;
}

// The first-boot text: the provider limits when the owner set any, else the ceiling's.
std::string migrationTextLocked() {
  if (!g_st.caps.anyCap()) return nimbus::orch::migrationNoticeText(factsLocked());
  std::vector<nimbus::orch::CapRule> rules;
  for (int i = 0; i < (int)g_st.caps.n; ++i) {
    const ProviderCaps::Row& r = g_st.caps.rows[i];
    if (!r.capMicro) continue;
    nimbus::orch::CapRule c;
    c.provider = r.provider;
    c.capMicro = r.capMicro;
    c.resetDay = r.resetDay;
    rules.push_back(c);
  }
  return nimbus::orch::capsMigrationText(rules, g_st.c.active(), g_st.c.limitMicro);
}

// The meter's sink: a paid call outside a turn (nimbus::orch::meterSeamUsage /
// meterSeamMicro). A sub-agent's spend is filed in the usage ledger like a turn's (the
// Usage page and the budgets show it under "spawn:<provider>"), and so is a picture's by
// the new engine, for a limit on tokens; every other seam (an embedding runs several
// times a turn) counts toward the limits alone, so it never adds a settings-store write
// per call.
std::string ledgerTag(nimbus::orch::SpendSeam seam, const char* provider) {
  if (seam == nimbus::orch::SpendSeam::Sub) return std::string("spawn:") + provider;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  if (seam == nimbus::orch::SpendSeam::ImageGen) return "image";
#endif
  return std::string();
}
void meterSink(nimbus::orch::SpendSeam seam, const char* provider,
               const nimbus::orch::TurnSpend& spend, uint64_t estimateMicro) {
  const std::string tag = ledgerTag(seam, provider);
  if (!tag.empty() && !spend.empty()) {
    store::recordSideSpend(spend, tag.c_str());
  } else if (!spend.empty()) {
    Part parts[nimbus::orch::TurnSpend::kSlots];
    const size_t n = store::priceSpendParts(spend, parts, nimbus::orch::TurnSpend::kSlots);
    commit(parts, n, false);
  }
  if (estimateMicro) {
    const Part est{provider, estimateMicro};
    commit(&est, 1, false);
  }
}

// Lane QW4: a report runs outside g_mx, so two tasks can race to the park. Each carries
// the order its state was read in, and one read before a report that already landed is
// dropped: a stale "not frozen" can never undo a newer freeze.
std::mutex g_reportMx;      // orders the reports (never held with g_mx)
uint32_t   g_reportedSeq = 0;

void report(nimbus::orch::SpendStop stop, const ProviderFreezes& providers) {
  const bool global = stop != nimbus::orch::SpendStop::None;
  std::lock_guard<std::mutex> lk(g_reportMx);
  if (g_reportedSeq != 0 && (int32_t)(providers.seq - g_reportedSeq) <= 0) return;   // stale
  g_reportedSeq = providers.seq;
#if NIMBUS_SPEND_FIGURES
  nimbus::orch::noteSpendStop(stop);   // before the park hears it: a paused line names the right rule
#endif
  g_frozenView.store(global);
  nimbus::orch::noteFreeze(global);   // the overall freeze pauses every provider
  applyProviderFreezes(providers);
  g_loadedView.store(true);   // reports run only on a loaded state: the park holds its freezes
}

// Lane QW4: the custom endpoint's estimate follows its configuration: a keyless host on
// the device's own network is a local model (free until priced), anything else a paid
// service (the highest built-in price until priced; model_price_defaults.h). Read at the
// first load and then at most every few seconds from the paid-call gate (frozen() runs
// before every paid request), so a base or key changed on the web page is priced right
// within seconds, and the hot path does not read (allocate) the settings on every call.
constexpr uint32_t kCustomRefreshMs = 3000;
void refreshCustomPricing() {
  static std::mutex mx;
  static uint32_t lastHash = 0, lastAt = 0;
  static bool seen = false;
  {
    std::lock_guard<std::mutex> lk(mx);
    const uint32_t now = millis();
    if (seen && now - lastAt < kCustomRefreshMs) return;
    lastAt = now;
  }
  const String base = store::customBase();
  const bool keyed = store::customKey().length() > 0;
  uint32_t h = keyed ? 0x9e3779b9u : 2166136261u;   // FNV-1a: the base itself is not kept
  for (size_t i = 0; i < base.length(); ++i) h = (h ^ (uint8_t)base[i]) * 16777619u;
  std::lock_guard<std::mutex> lk(mx);
  if (seen && h == lastHash) return;
  seen = true;
  lastHash = h;
  const bool paid = !nimbus::orch::customEndpointIsFree(std::string(base.c_str()), keyed);
  nimbus::orch::setCustomEndpointPaid(paid);
  if (base.length())
    alogf("spend: the custom endpoint is priced as %s until you set its price",
          paid ? "a paid service (the highest built-in estimate)" : "a local model (free)");
}

}  // namespace

void install() {
  nimbus::orch::installSpendFreeze(&frozen);
  nimbus::orch::installPendingSpend(&store::priceSpendMicro, &addPending);
  nimbus::orch::installSeamMeter(&meterSink);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  nimbus::orch::installCallMeter(+[](const char* provider) { store::recordProviderCall(provider); });
#endif
  nimbus::orch::installFreezeListener(&freezeToPark);
}

bool frozen() {
  refreshCustomPricing();
  nimbus::orch::SpendStop stop;
  ProviderFreezes p;
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!loadedLocked()) return false;
    // Lane QW4: what a start without a clock owed lands before the first paid call the
    // clock allows (not a minute later at the tick).
    bool changed = reconcileLocked();
#if NIMBUS_SPEND_FIGURES
    // Lane E2-SPD1: the local day's change lifts a daily cap's stop at the first paid call after midnight.
    changed = g_st.day.roll(dayNow()) || changed;
    g_dayCapView.store(g_st.day.capMicro);
#endif
    if (changed) persistLocked();
    stop = stopLocked();
    g_limitView.store(g_st.c.limitMicro);
    p = freezesLocked();
    p.seq = ++g_st.reportSeq;
  }
  report(stop, p);
  return stop != nimbus::orch::SpendStop::None;
}

namespace {
// Caller holds g_mx: one provider's share into its count; whether the state changed.
bool addPartLocked(const Part& part, const nimbus::orch::LocalDate& today) {
  const int row = g_st.caps.find(part.provider);
  const bool wasFrozen = row >= 0 && g_st.caps.rows[row].frozen;
  const bool changed = g_st.caps.add(part.provider, part.micro, today);
  const int now = g_st.caps.find(part.provider);
  if (now >= 0 && g_st.caps.rows[now].frozen && !wasFrozen)
    alogf("spend: %s monthly limit reached (%s of %s) - paid calls to it paused", part.provider,
          nimbus::orch::formatUsd(g_st.caps.rows[now].spentMicro).c_str(),
          nimbus::orch::formatUsd(g_st.caps.rows[now].capMicro).c_str());
  return changed;
}

// Caller holds g_mx: the turn in flight is filed, so its rounds count no more on their own. True when the file counts
// some of them (its next write takes them out for the turn's own total).
bool endRoundsLocked() {
  const bool inFile = g_st.pendingInFile != 0;
  hold().roundsFiled(g_st.pending);
  g_st.pending = g_st.pendingInFile = 0;
  for (PendingRow& r : g_st.pend) r = PendingRow{};
  return inFile;
}

// Caller holds g_mx: the state changed: written now, or when the running turn ends (writeHeld).
void saveOrHoldLocked() {
  if (hold().open()) g_st.held = true;
  else persistLocked();
}
}  // namespace

void commit(const Part* parts, size_t n, bool turn) {
  uint64_t total = 0;
  {
    std::lock_guard<std::mutex> lk(g_mx);
    const bool roundsInFile = turn && endRoundsLocked();
    if (!loadedLocked()) return;
    const nimbus::orch::LocalDate today = dateNow();
    const bool wasFrozen = g_st.c.frozen;
    // Lane QW4: a commit right after the clock is set must not roll the count past what
    // the start without a clock still owes.
    bool changed = reconcileLocked(/*floor=*/false);
    for (size_t i = 0; i < n; ++i) {
      if (!parts[i].micro) continue;
      total = nimbus::orch::addSatMicro(total, parts[i].micro);
      changed = addPartLocked(parts[i], today) || changed;
    }
    if (total) {
      g_st.debt.noteCommit(total, monthNow() != 0);
      changed = g_st.c.add(total, monthNow()) || changed;
      changed = g_st.day.add(total, dayNow()) || changed;
    }
    if (changed || roundsInFile) saveOrHoldLocked();
    if (g_st.c.frozen && !wasFrozen)
      alogf("spend: monthly ceiling reached (%s of %s) - paid calls paused",
            nimbus::orch::formatUsd(g_st.c.spentMicro).c_str(),
            nimbus::orch::formatUsd(g_st.c.limitMicro).c_str());
  }
  frozen();   // report the change (outside the lock)
  if (hold().billed(total)) store::writeTurnFigures();
}

nimbus::orch::SpendHold& hold() {
  static nimbus::orch::SpendHold h;
  return h;
}

static void writeHeldLocked() {  // caller holds g_mx
  if (g_st.loaded && (g_st.held || g_st.pending != g_st.pendingInFile)) persistLocked();
}
void writeHeld() {
  std::lock_guard<std::mutex> lk(g_mx);
  writeHeldLocked();
}
void writeHeldWithin(uint32_t ms) {
  std::unique_lock<std::mutex> lk(g_mx, std::defer_lock);
  if (nimbus::sys::takeWithin(lk, ms)) writeHeldLocked();
}

void addPending(const char* host, uint64_t micro) {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    g_st.pending = nimbus::orch::addSatMicro(g_st.pending, micro);
    if (host && *host) {
      PendingRow* slot = nullptr;
      for (PendingRow& r : g_st.pend) {
        if (r.provider[0] && std::strncmp(r.provider, host, sizeof(r.provider) - 1) == 0) { slot = &r; break; }
        if (!slot && !r.provider[0]) slot = &r;
      }
      if (slot) {
        if (!slot->provider[0]) std::strncpy(slot->provider, host, sizeof(slot->provider) - 1);
        slot->micro = nimbus::orch::addSatMicro(slot->micro, micro);
      }
    }
  }
  frozen();
  if (hold().billed(micro)) store::writeTurnFigures();
}

uint64_t limitMicro() {
  std::lock_guard<std::mutex> lk(g_mx);
  loadedLocked();
  return g_st.c.limitMicro;
}

uint64_t ceilingInForceMicro() {
  std::lock_guard<std::mutex> lk(g_mx);
  loadedLocked();
  return g_st.c.inForceMicro();
}

static bool setLimitLocked(uint64_t micro);

bool setLimitMicro(uint64_t micro) {
  bool ok;
  {
    std::lock_guard<std::mutex> lk(g_mx);
    ok = setLimitLocked(micro);
  }
  frozen();   // a raised (or switched off) ceiling lifts the park's pause at once
  return ok;
}

// Caller holds g_mx.
static bool setLimitLocked(uint64_t micro) {
  if (!loadedLocked()) return nimbus::sys::notePersist(false, "lfs_spend");
  const SpendCeiling before = g_st.c;
  const bool wasDirty = g_st.dirty;
  if (!g_st.c.setLimit(micro)) return keptUnreadLocked(nimbus::orch::kSetCeiling) || true;   // unchanged
  if (!persistLocked() && !keptUnreadLocked(nimbus::orch::kSetCeiling)) {
    g_st.c = before;   // a 507 means nothing changed
    g_st.dirty = wasDirty;   // an earlier failed write is still owed its retry
    nimbus::sys::notePersist(false, "lfs_spend");
    return false;
  }
  if (!g_st.c.active())
    alogf("spend: the overall monthly ceiling is off");
  else
    alogf("spend: monthly ceiling set to %s (%s)", nimbus::orch::formatUsd(g_st.c.limitMicro).c_str(),
          g_st.c.frozen ? "still paused" : "paid calls allowed");
  return true;
}

bool setDailyWarnMicro(uint64_t micro) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!loadedLocked()) return nimbus::sys::notePersist(false, "lfs_spend");
  const nimbus::orch::DaySpend before = g_st.day;
  const bool wasDirty = g_st.dirty;
  if (!g_st.day.setThreshold(micro)) return keptUnreadLocked(nimbus::orch::kSetDailyWarn) || true;   // unchanged
  if (!persistLocked() && !keptUnreadLocked(nimbus::orch::kSetDailyWarn)) {
    g_st.day = before;
    g_st.dirty = wasDirty;   // an earlier failed write is still owed its retry
    nimbus::sys::notePersist(false, "lfs_spend");
    return false;
  }
  g_dailyView.store(micro);
  alogf("spend: daily warning %s", micro ? nimbus::orch::formatUsd(micro).c_str() : "back to the default rule");
  return true;
}

uint64_t dailyWarnMicro() { return g_dailyView.load(); }

#if NIMBUS_SPEND_FIGURES
namespace {
// Lane E2-SPD1: one figure set and stored, or nothing changed (a 507, as setDailyWarnMicro); the caller then
// reports the stop (a lowered cap can stop paid calls, a raised one lift them).
bool setFigureLocked(bool cap, uint64_t micro) {
  if (!loadedLocked()) return nimbus::sys::notePersist(false, "lfs_spend");
  const nimbus::orch::DaySpend dayBefore = g_st.day;
  const nimbus::orch::MonthSpend monthBefore = g_st.months;
  const uint8_t figure = cap ? nimbus::orch::kSetDayCap : nimbus::orch::kSetMonthWarn;
  const bool changed = cap ? g_st.day.setCap(micro) : g_st.months.setWarn(micro, g_st.c.monthKey, g_st.c.spentMicro);
  if (!changed) return keptUnreadLocked(figure) || true;   // unchanged (while unread: still his figure)
  const bool wasDirty = g_st.dirty;
  if (!persistLocked() && !keptUnreadLocked(figure)) {
    g_st.day = dayBefore;
    g_st.months = monthBefore;
    g_st.dirty = wasDirty;   // an earlier failed write is still owed its retry
    nimbus::sys::notePersist(false, "lfs_spend");
    return false;
  }
  return true;
}
}  // namespace

bool setDayCapMicro(uint64_t micro) {
  bool ok;
  {
    std::lock_guard<std::mutex> lk(g_mx);
    ok = setFigureLocked(true, micro);
  }
  frozen();
  return ok;
}

bool setMonthWarnMicro(uint64_t micro) {
  std::lock_guard<std::mutex> lk(g_mx);
  return setFigureLocked(false, micro);
}

Figures figures() {
  std::lock_guard<std::mutex> lk(g_mx);
  Figures f;
  f.loaded = loadedLocked();
  f.dailyWarn = g_st.day.thresholdMicro;
  f.monthWarn = g_st.months.warnMicro;
  f.dayCap = g_st.day.capMicro;
  f.monthCap = g_st.c.inForceMicro();
  return f;
}
#endif

bool providerAtLimit(const char* provider, bool& known) {
  known = g_loadedView.load();
  return known && provider && *provider &&
         (nimbus::orch::providerPark().pausedBy(provider) & nimbus::orch::kPauseProviderLimit) != 0;
}

void capsChanged() {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!loadedLocked()) return;
    if (applyRulesLocked()) persistLocked();
  }
  frozen();   // a raised limit lifts that provider's pause at once
}

#if NIMBUS_SPEND_FIGURES
namespace {
// Caller holds g_mx. Lane E2-SPD1: a file that would not open is tried again, at each tick for the first hour, then at
// every tenth (never given up); once it reads, the owner's figures and ceiling come back from it (those he set meanwhile
// win) and the larger counts stay, and the merged state is saved. Whether the state changed.
bool reopenLocked() {
  if (!g_st.unread) return false;
  if (++g_st.reopenTries > 60 && g_st.reopenTries % 10) return false;
  std::string text;
  if (readFile(text) != FileRead::Read) return false;
  nimbus::orch::SpendFileState f;
  nimbus::orch::readSpendFileText(text, f.c, f.d, f.p, f.m);
  nimbus::orch::adoptReopenedFile(g_st.c, g_st.day, g_st.months, g_st.caps, f, g_st.unreadSet);
  g_st.unread = false;
  g_st.unreadSet = 0;
  g_dailyView.store(g_st.day.thresholdMicro);   // the daily warning's check reads it lock-free
  alogf("spend: limits file read again - your figures apply");
  return true;
}
}  // namespace
#endif

void tick() {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!loadedLocked()) return;
    const bool wasFrozen = g_st.c.frozen;
    bool changed = applyRulesLocked();
    // Lane QW4: the first valid clock after a provisional start adds what it owed
    // before the rollover below can take the count into the month without it.
    changed = reconcileLocked() || changed;
    if (g_st.c.roll(monthNow())) {
      changed = true;
      if (wasFrozen) alogf("spend: a new month started - paid calls allowed again");
    }
    changed = g_st.caps.roll(dateNow()) || changed;
    changed = g_st.day.roll(dayNow()) || changed;
#if NIMBUS_SPEND_FIGURES
    changed = reopenLocked() || changed;
#endif
    if (changed || g_st.dirty) persistLocked();
  }
  frozen();   // the state at boot and after a rollover reaches the park
}

#if NIMBUS_SPEND_FIGURES
namespace {
// Caller holds g_mx. Lane E2-SPD1: the spend file would not open: the owner is told once per chat channel.
bool unreadOwedLocked(NoticeChannel ch, Owed& o, std::string& text) {
  const uint8_t bit = (uint8_t)(1u << (unsigned)ch);
  if (!g_st.unread || ch == NoticeChannel::Screen || (g_st.unreadTold & bit)) return false;
  o.unread = true;
  text = nimbus::orch::figuresUnreadText();
  return true;
}

// Caller holds g_mx. The ceiling's notice owed on `ch`; the owner's monthly warning replaces the built-in 80 percent
// one (never marked: set back to 0, it still fires).
SpendCeiling::Notice globalNoticeLocked(NoticeChannel ch) {
  const SpendCeiling::Notice n = g_st.c.nextNotice(ch);
  return n == SpendCeiling::Notice::Warn && nimbus::orch::builtinWarnGivesWay(g_st.months) ? SpendCeiling::Notice::None
                                                                                          : n;
}
}  // namespace
#endif

Owed nextNotice(NoticeChannel ch, std::string& text) {
  std::unique_lock<std::mutex> lk(g_mx);
  Owed o;
  if (!loadedLocked()) return o;
#if NIMBUS_SPEND_FIGURES
  if (unreadOwedLocked(ch, o, text)) return o;   // lane E2-SPD1: the unread file, told once per chat channel
  o.global = globalNoticeLocked(ch);
#else
  o.global = g_st.c.nextNotice(ch);
#endif
  if (o.global == SpendCeiling::Notice::Migration) {
    text = migrationTextLocked();
    return o;
  }
  if (o.global != SpendCeiling::Notice::None) {
    text = nimbus::orch::noticeText(o.global, factsLocked());
    return o;
  }
#if NIMBUS_SPEND_FIGURES
  using nimbus::orch::FigureNotice;
  o.figure = nimbus::orch::figureNoticeOwed(FigureNotice::DayCap, g_st.c, g_st.day, g_st.months, ch, text);
  if (o.figure != FigureNotice::None) return o;   // lane E2-SPD1: once a day per channel
#endif
  o.provider = g_st.caps.nextOwed(ch);
  if (o.provider.kind == ProviderCaps::Owed::Freeze) {
    nimbus::orch::CapFacts f = capFactsLocked(o.provider.row);
#if NIMBUS_SPEND_FIGURES
    lk.unlock();   // who else can answer is the park's to say, under its own lock: never one inside the other
    f.othersAnswer = degraded::othersAnswer(f.provider);
#endif
    text = nimbus::orch::providerFreezeText(f);
    return o;
  }
  if (o.provider.kind == ProviderCaps::Owed::Warn) {
    text = nimbus::orch::providerWarnText(capFactsLocked(o.provider.row));
    return o;
  }
#if NIMBUS_SPEND_FIGURES
  o.figure = nimbus::orch::figureNoticeOwed(FigureNotice::MonthWarn, g_st.c, g_st.day, g_st.months, ch, text);
  if (o.figure != FigureNotice::None) return o;   // once a month per channel
#endif
  if (g_st.day.owed(ch)) {
    o.daily = true;
    text = nimbus::orch::dailyWarnText(g_st.day.spentMicro, g_st.day.thresholdMicro);
  }
  return o;
}

void delivered(NoticeChannel ch, const Owed& owed) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!loadedLocked()) return;
  bool changed = false;
  if (owed.global != SpendCeiling::Notice::None) changed = g_st.c.markDelivered(ch, owed.global);
#if NIMBUS_SPEND_FIGURES
  if (owed.unread) g_st.unreadTold |= (uint8_t)(1u << (unsigned)ch);   // RAM: a restart tells once more
#endif
  if (owed.provider.kind != ProviderCaps::Owed::None)
    changed = g_st.caps.markDelivered(ch, owed.provider) || changed;
  if (owed.daily) changed = g_st.day.mark(ch) || changed;
#if NIMBUS_SPEND_FIGURES
  changed = nimbus::orch::markFigureNotice(owed.figure, ch, g_st.c, g_st.day, g_st.months) || changed;
#endif
  if (changed) persistLocked();
}

std::string screenLine(std::string& detail) {
  if (!g_frozenView.load()) return std::string();
  nimbus::orch::CeilingFacts f;
  f.limitMicro = g_limitView.load();
#if NIMBUS_SPEND_FIGURES
  f.dayCapMicro = g_dayCapView.load();
  f.dayStop = nimbus::orch::spendStop() == nimbus::orch::SpendStop::Day;
#endif
  detail = nimbus::orch::freezeScreenDetail(f);
  return nimbus::orch::freezeScreenLine(f);
}

std::string frozenReplyFor(const std::string& chatId, bool answered, bool owner) {
  const bool tg = nimbus::orch::deliveryChannelOf(chatId) == nimbus::orch::DeliveryChannel::Telegram;
  if (!tg || answered) return std::string();
  std::lock_guard<std::mutex> lk(g_mx);
  const bool paused = loadedLocked() && stopLocked() != nimbus::orch::SpendStop::None;
  if (!nimbus::orch::frozenReplyDue(tg, paused, answered)) return std::string();
  // Round 3 (merge review 7): the owner at most once per 30 minutes, any other chat one
  // neutral line per freeze (named by its month and ceiling).
  static nimbus::orch::FrozenReplyThrottle throttle;   // guarded by g_mx
#if NIMBUS_SPEND_FIGURES
  // A daily cap's stop is its own episode each day (lane E2-SPD1).
  const uint32_t episode = g_st.c.frozenWith(g_st.pending)
                               ? g_st.c.monthKey * 2654435761u ^ (uint32_t)(g_st.c.limitMicro / 10000ULL)
                               : g_st.day.dayKey * 40503u ^ (uint32_t)(g_st.day.capMicro / 10000ULL) ^ 0x5bd1e995u;
#else
  const uint32_t episode = g_st.c.monthKey * 2654435761u ^ (uint32_t)(g_st.c.limitMicro / 10000ULL);
#endif
  if (!throttle.allow(chatId, owner, episode, millis())) return std::string();
  return owner ? nimbus::orch::frozenReplyText(factsLocked()) : nimbus::orch::frozenReplyTextOther();
}

std::string stateJson() {
  std::unique_lock<std::mutex> lk(g_mx, std::defer_lock);
  if (!nimbus::sys::webTake(lk)) return std::string();   // a commit is writing flash
  const bool loaded = loadedLocked();
  char buf[320];
  snprintf(buf, sizeof(buf),
           "{\"limitCents\":%llu,\"spentCents\":%llu,\"frozen\":%s,\"ownerSet\":%s,\"active\":%s,"
           "\"month\":%lu,\"resetsOn\":\"%s\",\"saved\":%s,\"loaded\":%s,\"dailyWarnCents\":%llu,"
           "\"todayCents\":%llu,\"providers\":[",
           (unsigned long long)(g_st.c.limitMicro / 10000ULL),
           (unsigned long long)(g_st.c.spentMicro / 10000ULL),
           g_st.c.frozenWith(g_st.pending) ? "true" : "false", g_st.c.ownerSet ? "true" : "false",
           g_st.c.active() ? "true" : "false", (unsigned long)g_st.c.monthKey,
           nimbus::orch::resetDateText(g_st.c.monthKey).c_str(), g_st.dirty ? "false" : "true",
           loaded ? "true" : "false", (unsigned long long)(g_st.day.thresholdMicro / 10000ULL),
           (unsigned long long)(g_st.day.spentMicro / 10000ULL));
  std::string out = buf;
#if NIMBUS_SPEND_FIGURES
  // Lane E2-SPD1: the daily cap, the monthly warning and the rule that stops paid calls now ("", "month", "day").
  snprintf(buf, sizeof(buf), ",\"dayCapCents\":%llu,\"monthWarnCents\":%llu,\"stop\":\"%s\"%s",
           (unsigned long long)(g_st.day.capMicro / 10000ULL), (unsigned long long)(g_st.months.warnMicro / 10000ULL),
           nimbus::orch::spendStopSlug(stopLocked()), g_st.unread ? ",\"figuresUnread\":true" : "");
  out.insert(out.size() - 14, buf);   // before ,"providers"
#endif
  for (int i = 0; i < (int)g_st.caps.n; ++i) {
    const ProviderCaps::Row& r = g_st.caps.rows[i];
    snprintf(buf, sizeof(buf),
             "%s{\"p\":\"%s\",\"capCents\":%llu,\"spentCents\":%llu,\"frozen\":%s,\"resetsOn\":\"%s\"}",
             i ? "," : "", r.provider, (unsigned long long)(r.capMicro / 10000ULL),
             (unsigned long long)(r.spentMicro / 10000ULL),
             g_st.caps.frozenWith(r.provider, pendingOfLocked(r.provider)) ? "true" : "false",
             nimbus::orch::capResetText(r.periodKey, r.resetDay).c_str());
    out += buf;
  }
  out += "]}";
  return out;
}

std::string setupText() {
  std::unique_lock<std::mutex> lk(g_mx, std::defer_lock);
  if (!nimbus::sys::webTake(lk)) return std::string();   // a commit is writing flash
  loadedLocked();
  return nimbus::orch::setupDefaultsText(g_st.c.limitMicro);
}

#if defined(NIMBUS_NATIVE)
// Lane E2-SPD1: the host test drives this store against a directory (test/support/device_fakes): its clock, and a
// restart (RAM gone, the file kept).
void testSetClock(int64_t epoch) { g_testClock = epoch; }
void testRestart() {
  std::lock_guard<std::mutex> lk(g_mx);
  g_st = State();
  g_frozenView.store(false);
  g_dailyView.store(0);
  g_loadedView.store(false);
  g_dayCapView.store(0);
  std::lock_guard<std::mutex> rk(g_reportMx);
  g_reportedSeq = 0;
  std::lock_guard<std::mutex> pk(g_parkMx);
  g_applied = ProviderFreezes();
}
uint64_t testDaySpent() {
  std::lock_guard<std::mutex> lk(g_mx);
  loadedLocked();
  return g_st.day.spentMicro;
}
#endif

#if defined(NIMBUS_TEST)
void testSetSpent(uint64_t micro) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!loadedLocked()) return;
  g_st.c.roll(monthNow());
  g_st.c.spentMicro = 0;
  g_st.c.frozen = false;
  g_st.c.noticesSent = 0;
  g_st.c.add(micro, monthNow());
  persistLocked();
}

void testSetProviderSpent(const char* provider, uint64_t micro) {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!loadedLocked()) return;
    g_st.caps.seed(provider, micro, dateNow());
    applyRulesLocked();
    persistLocked();
  }
  frozen();   // the park takes the freeze (or its end) now, like every other change
}

std::string testFileText() {
  std::lock_guard<std::mutex> lk(g_mx);
  std::string text;
  readFile(text);
  return text;
}

void testSetDaySpent(uint64_t micro) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (!loadedLocked()) return;
  g_st.day.roll(dayNow());
  g_st.day.spentMicro = micro;
  g_st.day.told = 0;
  persistLocked();
}
#endif

}  // namespace spend
}  // namespace agent
