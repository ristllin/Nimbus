#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/spend_ceiling.h"

// provider_caps - each provider's monthly spend cap as a hard freeze, and the owner's
// daily spend warning (lane DEF2, owner request 22 Oct 2026). Portable (NO Arduino),
// host-tested in test/test_provider_caps.
//
// The cap is the owner's existing per-provider budget field (cents per period, the
// "budget=prov:tok:call:resetDay:cents" setting kept by the usage ledger). This module
// counts every metered call of each provider over that budget's period (the calendar
// month for reset day 1, in the device's time zone), and at the cap the provider is
// frozen: every paid seam of THAT provider refuses (the store hands the freeze to the
// per-provider park's pause switch with its own cause), while the others keep working.
// One owner notice per channel per freeze episode names the provider and the cap; an
// early warning goes out at 80 percent; raising the cap lifts the freeze at once; the
// next period starts a new count quietly. A provider with no cap is never frozen here.
//
// The owner's daily warning: once today's spend across every provider (device date)
// reaches the owner's threshold, one notice per channel that day. It replaces the
// default per-provider daily rule while it is set.
namespace nimbus {
namespace orch {

// A local calendar date (the device's time zone); year 0 = the clock is not set.
struct LocalDate {
  int year = 0, month = 0, day = 0;
  bool valid() const { return year > 0 && month >= 1 && month <= 12 && day >= 1; }
};
LocalDate localDateOf(time_t now);   // the process time zone; invalid when unset
// Lane E2-SPD1: the local day the daily figures count in (civilDayKey of localDateOf; 0 = clock unset). The
// day changes at local midnight in the process time zone; the setting day_starts does not move it.
uint32_t localDayKeyOf(time_t now);

// One owner cap: the provider, its cap (micro-USD, 0 = none) and the budget's reset day.
struct CapRule {
  std::string provider;
  uint64_t capMicro = 0;
  uint8_t resetDay = 1;
};

struct ProviderCaps {
  static constexpr size_t kMaxRows = 8;
  static constexpr uint64_t kWarnPercent = 80;

  struct Row {
    char     provider[16] = {};
    uint32_t periodKey = 0;     // the budget period the count belongs to (0 = clock unset)
    uint64_t spentMicro = 0;    // this period, every metered call of the provider
    bool     frozen = false;    // a freeze episode is open
    uint8_t  noticesSent = 0;   // bit per NoticeChannel: this episode's notices
    bool     warned = false;    // the 80 percent warning went out this period
    // From the cap table (not stored: the usage ledger's budgets own it).
    uint64_t capMicro = 0;
    uint8_t  resetDay = 1;
  };
  Row     rows[kMaxRows];
  uint8_t n = 0;

  int find(const char* provider) const;   // -1 when absent
  bool anyCap() const;                    // some provider has a cap
  // The owner's cap table. A capped provider gets a row; a cap removed leaves the row
  // (its count) uncapped. Returns whether the stored state changed.
  bool setRules(const std::vector<CapRule>& rules, const LocalDate& today);
  // Committed spend of `provider` (rolls its period first; makes the row).
  bool add(const char* provider, uint64_t micro, const LocalDate& today);
  // Every row's period rollover (a later period: a new count, no notice).
  bool roll(const LocalDate& today);
  // The provider's count starts from `micro` (the first load: the ledger's estimate).
  bool seed(const char* provider, uint64_t micro, const LocalDate& today);
  // The freeze decision for the stored count plus `pendingMicro` (its turn in flight).
  bool frozenWith(const char* provider, uint64_t pendingMicro) const;

  // The provider notice owed on `ch`: a freeze episode's (Telegram and the web chat),
  // then an 80 percent warning (once per period, on the first channel that takes it).
  struct Owed {
    enum Kind : uint8_t { None = 0, Freeze, Warn } kind = None;
    int row = -1;
  };
  Owed nextOwed(NoticeChannel ch) const;
  bool markDelivered(NoticeChannel ch, const Owed& o);

 private:
  int  ensure(const char* provider);
  // A full table gives a limited provider the row of one no rule limits (and not paused).
  int  ensureRuled(const char* provider, const std::vector<CapRule>& rules);
  bool settle(Row& r);   // frozen follows the cap; an edge resets the notices
  static uint32_t periodOf(const Row& r, const LocalDate& today);
};

// Lane E2-SPD1: the daily cap, the monthly warning and the usage graph's year are engine 2's
// (an engine-1 image compiles their branches out: its behavior and bytes stay as they were).
inline constexpr bool kSpendFigures = NIMBUS_SPEND_FIGURES;

// The owner's daily spend warning and daily cap: today's spend across every provider.
struct DaySpend {
  uint64_t thresholdMicro = 0;   // the owner's daily warning (0 = the default rule)
  uint32_t dayKey = 0;           // the local day the count belongs to (civilDayKey; 0 = unset)
  uint64_t spentMicro = 0;       // today's spend, every provider, every metered call
  uint8_t  told = 0;             // bit per NoticeChannel: today's warning went out
  // Lane E2-SPD1: the owner's daily cap (0 = none). At it every paid call stops until the
  // local day changes (spendStopFor); one notice per chat channel per day.
  uint64_t capMicro = 0;
  uint8_t  capTold = 0;          // bit per NoticeChannel: today's cap notice went out
  // Spend counted while the clock was unset (part of spentMicro, kept in the ;f group): once the clock reads it is the
  // day's it reads (a new day starts from it), owed to no later day.
  uint64_t undatedMicro = 0;

  bool add(uint64_t micro, uint32_t today);   // rolls to `today` first
  bool roll(uint32_t today);
  bool owed(NoticeChannel ch) const;          // Telegram and the web chat
  bool mark(NoticeChannel ch);
  bool setThreshold(uint64_t micro);          // 0 = back to the default rule
  // The cap holds for the stored count plus `pendingMicro` (the turn in flight).
  bool capWith(uint64_t pendingMicro) const;
  bool capOwed(NoticeChannel ch) const;       // the count reached the cap, not told on `ch`
  bool markCap(NoticeChannel ch);
  bool setCap(uint64_t micro);                // 0 = no daily cap; a raise past the count tells again
};

// Lane E2-SPD1: the owner's monthly warning (it blocks nothing): once per chat channel per month.
struct MonthSpend {
  uint64_t warnMicro = 0;   // 0 = the built-in rule: the ceiling's 80 percent warning
  uint32_t warnMonth = 0;   // the month (YYYYMM) `warnTold` belongs to
  uint8_t  warnTold = 0;    // bit per NoticeChannel

  // The warning is owed on `ch` for `month` (YYYYMM, 0 = clock unset: never) at `spentMicro`.
  bool owed(NoticeChannel ch, uint32_t month, uint64_t spentMicro) const;
  bool mark(NoticeChannel ch, uint32_t month);
  // A new warning; a raise past this month's spend tells again.
  bool setWarn(uint64_t micro, uint32_t month, uint64_t spentMicro);
};

// Lane E2-SPD1: the ONE spend stop decision (the paid-call gate, the paused lines, the
// state): the monthly ceiling first, then the daily cap, each over its count plus the turn
// in flight (`pendingMicro`).
enum class SpendStop : uint8_t { None = 0, Month, Day };
SpendStop spendStopFor(const SpendCeiling& c, const DaySpend& d, uint64_t pendingMicro);
// The stop the device's gate decided last (process-wide, lock-free): the words of a pause
// read it ("today's cap" or "this month's limit"). Unset = None.
void noteSpendStop(SpendStop s);
SpendStop spendStop();
const char* spendStopSlug(SpendStop s);   // "" | "month" | "day"

// The one file holds the global ceiling, the day and the provider counts:
// SpendCeiling's line, then "|<daily>|<dayKey>|<daySpent>|<dayTold>" (append-only main
// fields, so an earlier build still reads its own nine), then one
// ";p|<provider>|<period>|<spent>|<frozen>|<notices>|<warned>" group per provider.
std::string serializeCeilingFile(const SpendCeiling& c, const DaySpend& d, const ProviderCaps& p);
// False when the main line is malformed (the provider and day parts never fail it: a
// bad group is skipped). `earlier` (optional): the file is from a release before these
// parts (its main line has no daily fields).
bool deserializeCeilingFile(const std::string& text, SpendCeiling& c, DaySpend& d,
                            ProviderCaps& p, bool* earlier = nullptr);
// Lane E2-SPD1 (engine 2): the group appended after the provider groups, which a reader of
// an earlier release skips (its rows read only "p" groups): ";f|<dayCap>|<capTold>|
// <monthWarn>|<warnMonth>|<warnTold>", only when one is set (a device that never set a
// figure keeps the earlier file byte for byte).
std::string serializeSpendFigures(const DaySpend& d, const MonthSpend& m);
// The figures of a file (after deserializeCeilingFile filled `d`): an absent or malformed
// group leaves no cap and the built-in warning.
void deserializeSpendFigures(const std::string& text, DaySpend& d, MonthSpend& m);

// ---- owner-facing copy ---------------------------------------------------------------

// The provider's display name ("Anthropic"; an unknown slug as it is).
std::string providerName(const std::string& slug);
// "1 November" for the period after `periodKey` with `resetDay` ("" for 0).
std::string capResetText(uint32_t periodKey, uint8_t resetDay);

struct CapFacts {
  std::string provider;   // slug
  uint64_t capMicro = 0;
  uint64_t spentMicro = 0;
  uint32_t periodKey = 0;
  uint8_t  resetDay = 1;
#if NIMBUS_SPEND_FIGURES
  bool othersAnswer = true;   // lane E2-FIX650 (116): another provider with a key answers meanwhile
#endif
};
std::string providerFreezeText(const CapFacts& f);
std::string providerWarnText(const CapFacts& f);
std::string dailyWarnText(uint64_t spentMicro, uint64_t thresholdMicro);
// Lane E2-SPD1: the daily cap's stop notice and the monthly warning.
std::string dayCapText(uint64_t spentMicro, uint64_t capMicro);
std::string monthWarnText(uint64_t spentMicro, uint64_t warnMicro);
// The device screen's detail line while the daily cap holds (freezeScreenDetail's day form).
std::string dayStopScreenDetail(uint64_t capMicro);
// Lane E2-SPD1: the change record's line (and the owner's device line) for a figure the assistant set at once
// (budget_command.h SpendFigure `k`, micro-USD): a warning back to 0 names the built-in rule it restores.
std::string figureChangeText(int k, uint64_t micro);
// The line a message gets while the daily cap stops paid calls (the monthly limit's own line is the caller's); the
// macro serves a literal built at compile time (the web chat's JSON answer).
#define NIMBUS_DAY_STOP_LINE                                                                                     \
  "Not answered: today's spending cap is reached. Replies start again at midnight, or raise the cap on the device's " \
  "web page under Assistant > Usage."
const char* dayStopLine();
// Lane E2-SPD1: the park's words for a provider while the daily cap stops paid calls (parkWords' day form).
std::string dayStopParkWords(const std::string& provider);

// ---- the spend file and the figures' notices (lane E2-SPD1; the device store calls these, in this order) --------

// The file's whole text: the ceiling file, then on engine 2 the figures.
std::string spendFileText(const SpendCeiling& c, const DaySpend& d, const ProviderCaps& p, const MonthSpend& m);
// The text back: false when the main line does not read (the caller recounts the month). The figures are read
// either way, so a recount keeps the owner's daily cap and monthly warning.
bool readSpendFileText(const std::string& text, SpendCeiling& c, DaySpend& d, ProviderCaps& p, MonthSpend& m,
                       bool* earlier = nullptr);

// The figures' notices: the daily cap's (asked right after the ceiling's own) and the monthly warning (after the
// providers'), once per chat channel per day or month; `text` filled when one is owed.
enum class FigureNotice : uint8_t { None = 0, DayCap, MonthWarn };
FigureNotice figureNoticeOwed(FigureNotice which, const SpendCeiling& c, const DaySpend& d, const MonthSpend& m,
                              NoticeChannel ch, std::string& text);
bool markFigureNotice(FigureNotice n, NoticeChannel ch, const SpendCeiling& c, DaySpend& d, MonthSpend& m);
// A recount (the spend file's main line would not read): today's count starts from the ledger's estimate of today,
// so a daily cap that stopped paid calls before the restart still stops them (fail closed); notices filed under a day
// that is not known to be today are owed again.
void recountDay(DaySpend& d, uint64_t ledgerTodayMicro, uint32_t today);
// The spend file opened again after it would not (the device ran on the ledger's counts meanwhile, writing nothing over
// it): the owner's figures and ceiling come back from the file (`f*`), and each count is the larger of the two.
// `ownerSet`: the figures the owner set while the file would not open (kSet* bits): his win over the file's.
enum : uint8_t { kSetDailyWarn = 1, kSetDayCap = 2, kSetMonthWarn = 4, kSetCeiling = 8 };
struct SpendFileState {   // what the reopened file holds
  SpendCeiling c;
  DaySpend d;
  MonthSpend m;
  ProviderCaps p;
};
// The notices the file says were sent (the day's, the ceiling's, each provider's for its period) are kept, except for
// a figure the owner set meanwhile.
void adoptReopenedFile(SpendCeiling& c, DaySpend& d, MonthSpend& m, ProviderCaps& p, const SpendFileState& f,
                       uint8_t ownerSet);
// The owner's one line while the spend file cannot be opened (the figures are not applied meanwhile).
const char* figuresUnreadText();

// The ceiling's built-in 80 percent warning gives way while the owner's own monthly warning is set (never marked:
// back to 0, it still fires that month).
inline bool builtinWarnGivesWay(const MonthSpend& m) { return kSpendFigures && m.warnMicro; }
// The first-boot line on a device with provider caps: which caps apply, that every
// other provider has none, and whether the overall ceiling applies.
std::string capsMigrationText(const std::vector<CapRule>& rules, bool overallActive,
                              uint64_t overallLimitMicro);

}  // namespace orch
}  // namespace nimbus
