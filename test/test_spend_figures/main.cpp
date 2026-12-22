#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

#include "nimbus/orch/budget_command.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/provider_caps.h"
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/spend_guard.h"
#include "nimbus/orch/usage_ledger.h"

// Lane E2-SPD1 (v6.1.0 item S1): the owner's four spending figures. The daily warning (DaySpend's threshold) and
// the monthly cap (the overall ceiling, spendCeil) were there; this lane adds the daily cap (it stops every paid
// call until the local day changes) and the monthly warning (it blocks nothing), both kept in the spend file
// (a group an earlier reader skips). One decision,
// spendStopFor, answers the paid-call gate (the device's agent::spend::frozen through stopLocked); every seam asks
// that gate (test_spend_seams).
//
// The store (src/agent/spend_ceiling_store.cpp) runs these steps in this order: a commit adds the spend to the
// month (SpendCeiling::add) and the day (DaySpend::add), then writes serializeCeilingFile + serializeSpendFigures;
// a restart reads both back; the gate asks spendStopFor over the counts and the turn in flight. The Device below
// runs the same calls.

using namespace nimbus::orch;

void setUp() {
  setenv("TZ", "UTC0", 1);
  tzset();
}
void tearDown() {
  setenv("TZ", "UTC0", 1);
  tzset();
}

namespace {

constexpr uint64_t kUsd = 1000000ULL;
constexpr uint64_t kCent = 10000ULL;

// The store's state, through the product calls in the store's order.
struct Device {
  SpendCeiling c;
  DaySpend d;
  ProviderCaps p;
  MonthSpend m;
  uint64_t pending = 0;

  std::string file() { return spendFileText(c, d, p, m); }   // the store's persistLocked
  void commit(uint64_t micro, uint32_t month, uint32_t day) {
    pending = 0;
    c.add(micro, month);
    d.add(micro, day);
  }
  // A restart: the file is the store; RAM (the turn in flight) is gone.
  void restart() {
    const std::string text = file();
    Device fresh;
    TEST_ASSERT_TRUE(readSpendFileText(text, fresh.c, fresh.d, fresh.p, fresh.m));   // the store's readStateLocked
    *this = fresh;
  }
  SpendStop stop() const { return spendStopFor(c, d, pending); }
};

// 1 to 2 December 2026 around local midnight in a zone with an offset (UTC+5:30, no daylight saving).
void zoneIndia() {
  setenv("TZ", "IST-5:30", 1);
  tzset();
}
// 2026-12-21 18:29:59 UTC = 23:59:59 local (UTC+5:30); one second later is 22 December locally.
constexpr time_t kBeforeMidnight = 1797877799;
constexpr time_t kAfterMidnight = kBeforeMidnight + 1;

}  // namespace

// ---- the one decision ---------------------------------------------------------------------------------------

// Every combination of the figures at the boundary (one cent under, at, one cent over), with the turn in flight:
// a cap stops paid calls exactly at count + in flight >= cap, a warning never stops anything, the monthly cap
// wins the stop's name, and no figure set stops nothing.
static void test_the_stop_is_exactly_count_plus_in_flight_at_a_cap() {
  for (int dayCapSet = 0; dayCapSet < 2; ++dayCapSet)
    for (int monthCapSet = 0; monthCapSet < 2; ++monthCapSet)
      for (int warns = 0; warns < 2; ++warns)
        for (int64_t delta = -1; delta <= 1; ++delta)
          for (uint64_t inFlight : {uint64_t(0), uint64_t(3 * kCent)}) {
            SpendCeiling c;
            c.setLimit(monthCapSet ? 20 * kUsd : 0);   // 0: the owner turned the monthly cap off
            DaySpend d;
            if (warns) d.setThreshold(1 * kCent);
            MonthSpend m;
            if (warns) m.setWarn(1 * kCent, 202612, 0);
            if (dayCapSet) d.setCap(5 * kUsd);
            const uint64_t spentDay = (uint64_t)((int64_t)(5 * kUsd) + delta * (int64_t)kCent) - inFlight;
            d.add(spentDay, 20000);
            c.add(spentDay, 202612);
            const SpendStop s = spendStopFor(c, d, inFlight);
            const bool dayAt = dayCapSet && spentDay + inFlight >= 5 * kUsd;
            const bool monthAt = monthCapSet && spentDay + inFlight >= 20 * kUsd;   // never here: 5 USD a day
            char what[96];
            snprintf(what, sizeof what, "dayCap %d monthCap %d warns %d delta %lld inFlight %llu", dayCapSet,
                     monthCapSet, warns, (long long)delta, (unsigned long long)inFlight);
            TEST_ASSERT_FALSE_MESSAGE(monthAt, what);
            TEST_ASSERT_EQUAL_MESSAGE((int)(dayAt ? SpendStop::Day : SpendStop::None), (int)s, what);
          }
  // The monthly cap reached names the month, the daily cap reached too or not.
  SpendCeiling c;
  c.setLimit(20 * kUsd);
  c.add(20 * kUsd, 202612);
  DaySpend d;
  d.setCap(5 * kUsd);
  d.add(20 * kUsd, 20000);
  TEST_ASSERT_EQUAL((int)SpendStop::Month, (int)spendStopFor(c, d, 0));
  TEST_ASSERT_EQUAL_STRING("month", spendStopSlug(SpendStop::Month));
  TEST_ASSERT_EQUAL_STRING("day", spendStopSlug(SpendStop::Day));
  TEST_ASSERT_EQUAL_STRING("", spendStopSlug(SpendStop::None));
}

// Money math saturates: a count near the top of uint64 plus a turn in flight never wraps to "under the cap".
static void test_the_count_saturates_and_never_wraps_under_a_cap() {
  DaySpend d;
  d.setCap(5 * kUsd);
  d.add(UINT64_MAX - 10, 20000);
  d.add(UINT64_MAX, 20000);
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, d.spentMicro);
  TEST_ASSERT_TRUE(d.capWith(UINT64_MAX));
  SpendCeiling c;
  c.setLimit(0);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)spendStopFor(c, d, UINT64_MAX));
}

// ---- the day: midnight, a turn across it, a clock set back -------------------------------------------------

// In a zone with an offset the day changes at LOCAL midnight: the daily cap's stop lifts then, the monthly cap's
// does not (only a later month lifts it); a turn that started before midnight and commits after counts to the day
// of its commit; a clock set back keeps the count.
static void test_the_daily_cap_lifts_at_local_midnight_and_the_monthly_cap_does_not() {
  zoneIndia();
  const uint32_t day1 = localDayKeyOf(kBeforeMidnight), day2 = localDayKeyOf(kAfterMidnight);
  TEST_ASSERT_EQUAL_UINT32(civilDayKey(2026, 12, 21), day1);
  TEST_ASSERT_EQUAL_UINT32(civilDayKey(2026, 12, 22), day2);
  // UTC calls both instants 21 December: the local day is the one that counts.
  TEST_ASSERT_EQUAL_UINT32((uint32_t)(kBeforeMidnight / 86400), (uint32_t)(kAfterMidnight / 86400));
  TEST_ASSERT_EQUAL_UINT32(0, localDayKeyOf(1000));   // no clock: no day
  const uint32_t month = ceilingMonthKey(kBeforeMidnight);
  Device dev;
  dev.c.setLimit(100 * kUsd);
  dev.d.setCap(5 * kUsd);
  dev.commit(5 * kUsd, month, day1);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  // A turn in flight across midnight: its billed rounds count before it commits (the gate holds).
  dev.pending = 2 * kUsd;
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  dev.d.roll(day2);   // the store's frozen() rolls the day first
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)dev.stop());   // the stop lifts at midnight
  dev.commit(2 * kUsd, ceilingMonthKey(kAfterMidnight), day2);   // committed after midnight: the new day's
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, dev.d.spentMicro);
  TEST_ASSERT_EQUAL_UINT64(7 * kUsd, dev.c.spentMicro);   // the month has both
  // A clock set back (to the earlier day) keeps today's count and today's day: when it comes back, the same real
  // day is not a new one (never a second allowance under the cap).
  dev.d.setCap(2 * kUsd);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  dev.d.roll(day1);   // the clock steps back across midnight
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, dev.d.spentMicro);
  TEST_ASSERT_EQUAL_UINT32(day2, dev.d.dayKey);
  dev.d.roll(day2);   // and forward again
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, dev.d.spentMicro);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  dev.restart();
  dev.d.roll(day1);
  dev.d.roll(day2);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  // However far back the clock steps, the day never moves back: its return is never a new day.
  DaySpend far;
  far.setCap(3 * kUsd);
  far.add(3 * kUsd, day2);
  far.roll(day2 - 30);
  TEST_ASSERT_EQUAL_UINT32(day2, far.dayKey);
  far.roll(day2);
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, far.spentMicro);
  TEST_ASSERT_TRUE(far.capWith(0));
  dev.d.setCap(5 * kUsd);
  // No clock: nothing rolls; the count stays and a stop holds (fail closed).
  dev.d.add(3 * kUsd, 0);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  // The monthly cap: midnight does not lift it, the month's change does.
  Device mon;
  mon.c.setLimit(10 * kUsd);
  mon.commit(10 * kUsd, month, day1);
  TEST_ASSERT_EQUAL((int)SpendStop::Month, (int)mon.stop());
  mon.d.roll(day2);
  TEST_ASSERT_EQUAL((int)SpendStop::Month, (int)mon.stop());
  mon.c.roll(nextMonthKey(month));
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)mon.stop());
}

// The month in the same zone: the monthly cap lifts at LOCAL midnight of the 1st (31 December 18:30 UTC), not at
// UTC's; the day's count starts again there too.
static void test_the_monthly_cap_lifts_at_the_local_month_change() {
  zoneIndia();
  constexpr time_t kLastSecond = 1798741799;   // 2026-12-31 23:59:59 local (18:29:59 UTC)
  const uint32_t dec = ceilingMonthKey(kLastSecond), jan = ceilingMonthKey(kLastSecond + 1);
  TEST_ASSERT_EQUAL_UINT32(202612, dec);
  TEST_ASSERT_EQUAL_UINT32(202701, jan);
  Device dev;
  dev.c.setLimit(30 * kUsd);
  dev.d.setCap(20 * kUsd);
  dev.commit(30 * kUsd, dec, localDayKeyOf(kLastSecond));
  TEST_ASSERT_EQUAL((int)SpendStop::Month, (int)dev.stop());
  dev.restart();   // a restart on the last evening changes nothing
  TEST_ASSERT_EQUAL((int)SpendStop::Month, (int)dev.stop());
  dev.c.roll(jan);
  dev.d.roll(localDayKeyOf(kLastSecond + 1));
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)dev.stop());
  dev.restart();
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)dev.stop());
}

// A restart with no clock and yesterday's file: the spend made before the clock is set counts toward the day the clock
// then reads (never zeroed by that day's roll).
static void test_spend_before_the_clock_counts_toward_the_day_it_learns() {
  const uint32_t yesterday = civilDayKey(2026, 12, 20), today = civilDayKey(2026, 12, 21);
  Device dev;
  dev.d.setCap(5 * kUsd);
  dev.commit(1 * kUsd, 202612, yesterday);
  dev.restart();
  dev.commit(5 * kUsd, 0, 0);   // no clock: the store's dayNow() reads 0
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  dev.d.roll(today);            // the clock is set
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, dev.d.spentMicro);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
}

// The store's recount (a main line that will not read) starts today's count from the ledger's today, so a daily cap
// that stopped paid calls before the restart still stops them; the cap itself is read from its own group.
static void test_a_recount_keeps_a_daily_cap_stop() {
  const uint32_t today = civilDayKey(2026, 12, 21);
  Device dev;
  dev.d.setCap(5 * kUsd);
  dev.commit(520 * kCent, 202612, today);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  const std::string text = dev.file();
  Device back;
  TEST_ASSERT_FALSE(readSpendFileText("garbage" + text.substr(text.find(';')), back.c, back.d, back.p, back.m));
  recountDay(back.d, 520 * kCent, today);   // the store's recountLocked: store::todayMicro()
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)back.stop());
}

// A file that would not open, read again later: the owner's figures and ceiling come back, the larger count stays.
static void test_a_reopened_file_brings_the_figures_back() {
  const uint32_t today = civilDayKey(2026, 12, 21);
  Device file;
  file.c.setLimit(40 * kUsd);
  file.d.setThreshold(2 * kUsd);
  file.d.setCap(6 * kUsd);
  file.m.setWarn(30 * kUsd, 202612, 0);
  file.commit(7 * kUsd, 202612, today);
  Device ram;   // the recount: the default ceiling, the ledger's counts
  ram.commit(3 * kUsd, 202612, today);
  file.d.markCap(NoticeChannel::Telegram);   // the file says today's cap notice went out on Telegram
  file.c.noticesSent = 1;
  adoptReopenedFile(ram.c, ram.d, ram.m, ram.p, SpendFileState{file.c, file.d, file.m, file.p}, 0);
  TEST_ASSERT_EQUAL_UINT64(40 * kUsd, ram.c.limitMicro);
  TEST_ASSERT_EQUAL_UINT64(7 * kUsd, ram.c.spentMicro);
  TEST_ASSERT_EQUAL_UINT64(7 * kUsd, ram.d.spentMicro);
  TEST_ASSERT_EQUAL_UINT64(6 * kUsd, ram.d.capMicro);
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, ram.d.thresholdMicro);
  TEST_ASSERT_EQUAL_UINT64(30 * kUsd, ram.m.warnMicro);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)ram.stop());
  TEST_ASSERT_TRUE(std::string(figuresUnreadText()).find("daily cap") != std::string::npos);
  // The notices the file says were sent are kept (the ceiling's episode, the day's cap notice): not told again.
  TEST_ASSERT_EQUAL(1, (int)ram.c.noticesSent);
  TEST_ASSERT_FALSE(ram.d.capOwed(NoticeChannel::Telegram));
  // A figure the owner set while the file was unread keeps none of the file's bits for it: his cap is told afresh.
  Device fresh;
  fresh.commit(7 * kUsd, 202612, today);
  fresh.d.setCap(5 * kUsd);
  adoptReopenedFile(fresh.c, fresh.d, fresh.m, fresh.p, SpendFileState{file.c, file.d, file.m, file.p}, kSetDayCap);
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, fresh.d.capMicro);
  TEST_ASSERT_TRUE(fresh.d.capOwed(NoticeChannel::Telegram));
}

// Every line a stop is worded in names the daily cap when it is the rule that stopped: the helpers' line, the park's
// words, the paused and frozen lines; the monthly ones otherwise.
static void test_every_stop_line_names_its_rule() {
  noteSpendStop(SpendStop::Day);
  TEST_ASSERT_TRUE(helpersStoppedText({"report"}, true, {}).find("your daily cap") != std::string::npos);
  ParkVerdict v;
  v.open = false;
  v.paused = kPauseSpendCeiling;
  TEST_ASSERT_EQUAL_STRING("paid requests to Anthropic are paused: today's spending cap is reached",
                           parkWords("anthropic", v).c_str());
  noteSpendStop(SpendStop::Month);
  TEST_ASSERT_TRUE(helpersStoppedText({"report"}, true, {}).find("your limit for everything") != std::string::npos);
  TEST_ASSERT_TRUE(parkWords("anthropic", v).find("monthly spend limit") != std::string::npos);
  noteSpendStop(SpendStop::None);
}

// A fresh device whose first spend came before its clock was set: the count sits on day 0 and moves to the first
// day the clock reads (never reset to zero by that first read).
static void test_spend_before_the_clock_keeps_counting_into_the_first_day() {
  DaySpend d;
  d.setCap(5 * kUsd);
  d.add(5 * kUsd, 0);
  TEST_ASSERT_TRUE(d.capWith(0));
  d.roll(civilDayKey(2026, 12, 21));
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, d.spentMicro);
  TEST_ASSERT_TRUE(d.capWith(0));
}

// ---- notices: once a day, once a month, no storm after a restart --------------------------------------------

// Per channel: the cap's notice once a day and the monthly warning once a month, however many turns commit and
// restarts come between; the next day (cap) or month (warning) tells again; a raised figure tells again when
// reached; a warning never stops anything.
static void test_each_notice_goes_once_per_channel_and_survives_a_restart() {
  const uint32_t month = 202612, day = civilDayKey(2026, 12, 21);
  Device dev;
  dev.c.setLimit(100 * kUsd);
  dev.d.setCap(5 * kUsd);
  dev.m.setWarn(3 * kUsd, month, 0);
  int capTold[2] = {0, 0}, warnTold[2] = {0, 0};
  const NoticeChannel chans[2] = {NoticeChannel::Telegram, NoticeChannel::Web};
  for (int turn = 0; turn < 40; ++turn) {
    dev.commit(25 * kCent, month, day);
    for (int ch = 0; ch < 2; ++ch) {   // the store's nextNotice and delivered
      std::string text;
      if (figureNoticeOwed(FigureNotice::DayCap, dev.c, dev.d, dev.m, chans[ch], text) == FigureNotice::DayCap) {
        ++capTold[ch];
        TEST_ASSERT_TRUE(text.find("daily cap") != std::string::npos);
        markFigureNotice(FigureNotice::DayCap, chans[ch], dev.c, dev.d, dev.m);
      }
      if (figureNoticeOwed(FigureNotice::MonthWarn, dev.c, dev.d, dev.m, chans[ch], text) == FigureNotice::MonthWarn) {
        ++warnTold[ch];
        TEST_ASSERT_TRUE(text.find("monthly alert") != std::string::npos);
        markFigureNotice(FigureNotice::MonthWarn, chans[ch], dev.c, dev.d, dev.m);
      }
    }
    if (turn % 3 == 0) dev.restart();
  }
  for (int ch = 0; ch < 2; ++ch) {
    TEST_ASSERT_EQUAL(1, capTold[ch]);
    TEST_ASSERT_EQUAL(1, warnTold[ch]);
  }
  TEST_ASSERT_FALSE(dev.d.capOwed(NoticeChannel::Screen));   // the screen draws its own line
  TEST_ASSERT_FALSE(dev.m.owed(NoticeChannel::Screen, month, 50 * kUsd));
  // The next day: the cap tells again when reached, the monthly warning does not (same month).
  dev.commit(6 * kUsd, month, day + 1);
  TEST_ASSERT_TRUE(dev.d.capOwed(NoticeChannel::Telegram));
  TEST_ASSERT_FALSE(dev.m.owed(NoticeChannel::Telegram, dev.c.monthKey, dev.c.spentMicro));
  // A raised cap past today's spend lifts the stop and tells again when reached; a raised warning the same.
  dev.d.markCap(NoticeChannel::Telegram);
  dev.d.setCap(7 * kUsd);
  TEST_ASSERT_FALSE(dev.d.capOwed(NoticeChannel::Telegram));
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)dev.stop());
  dev.commit(1 * kUsd, month, day + 1);
  TEST_ASSERT_TRUE(dev.d.capOwed(NoticeChannel::Telegram));
  dev.m.setWarn(40 * kUsd, month, dev.c.spentMicro);
  TEST_ASSERT_FALSE(dev.m.owed(NoticeChannel::Web, month, dev.c.spentMicro));
  // A warning told in one month is owed again in the next, never twice in the same one.
  MonthSpend once;
  once.setWarn(1 * kUsd, 202611, 0);
  TEST_ASSERT_TRUE(once.owed(NoticeChannel::Telegram, 202611, 2 * kUsd));
  once.mark(NoticeChannel::Telegram, 202611);
  TEST_ASSERT_FALSE(once.owed(NoticeChannel::Telegram, 202611, 3 * kUsd));
  TEST_ASSERT_TRUE(once.owed(NoticeChannel::Telegram, 202612, 2 * kUsd));
  TEST_ASSERT_FALSE(once.owed(NoticeChannel::Telegram, 0, 2 * kUsd));   // no clock: never
  // The next month tells the warning again.
  dev.commit(41 * kUsd, nextMonthKey(month), day + 12);
  TEST_ASSERT_TRUE(dev.m.owed(NoticeChannel::Web, dev.c.monthKey, dev.c.spentMicro));
}

// The owner's monthly warning stands in for the ceiling's built-in 80 percent one while it is set, and never uses up
// its latch: set back to 0 the same month, the built-in warning still comes.
static void test_the_owner_warning_replaces_the_builtin_one_without_using_it_up() {
  Device dev;
  dev.c.setLimit(20 * kUsd);
  dev.commit(17 * kUsd, 202612, civilDayKey(2026, 12, 21));
  TEST_ASSERT_TRUE(dev.c.nextNotice(NoticeChannel::Telegram) == SpendCeiling::Notice::Warn);
  TEST_ASSERT_FALSE(builtinWarnGivesWay(dev.m));
  dev.m.setWarn(10 * kUsd, 202612, dev.c.spentMicro);
  TEST_ASSERT_TRUE(builtinWarnGivesWay(dev.m));
  std::string text;
  TEST_ASSERT_TRUE(figureNoticeOwed(FigureNotice::MonthWarn, dev.c, dev.d, dev.m, NoticeChannel::Telegram, text) ==
                   FigureNotice::MonthWarn);
  markFigureNotice(FigureNotice::MonthWarn, NoticeChannel::Telegram, dev.c, dev.d, dev.m);
  dev.restart();
  dev.m.setWarn(0, 202612, dev.c.spentMicro);
  TEST_ASSERT_FALSE(builtinWarnGivesWay(dev.m));
  TEST_ASSERT_TRUE(dev.c.nextNotice(NoticeChannel::Telegram) == SpendCeiling::Notice::Warn);   // still owed
}

// A spend file whose main line will not read is recounted by the store, but the owner's figures in it are kept.
static void test_a_torn_main_line_keeps_the_figures() {
  Device dev;
  dev.d.setCap(8 * kUsd);
  dev.m.setWarn(25 * kUsd, 202612, 0);
  const std::string text = dev.file();
  const std::string torn = "garbage" + text.substr(text.find(';'));
  Device back;
  TEST_ASSERT_FALSE(readSpendFileText(torn, back.c, back.d, back.p, back.m));
  TEST_ASSERT_EQUAL_UINT64(8 * kUsd, back.d.capMicro);
  TEST_ASSERT_EQUAL_UINT64(25 * kUsd, back.m.warnMicro);
}

// ---- the file -----------------------------------------------------------------------------------------------

// A device that never set a new figure writes the earlier file byte for byte; an earlier file (no figures) reads as no daily cap and the built-in monthly warning, exactly as before.
static void test_an_old_file_reads_as_today_and_a_new_file_keeps_every_figure() {
  Device old;
  old.c.setLimit(30 * kUsd);
  old.d.setThreshold(5 * kUsd);
  old.commit(4 * kUsd, 202612, civilDayKey(2026, 12, 21));
  const std::string earlierFile = serializeCeilingFile(old.c, old.d, old.p);
  TEST_ASSERT_EQUAL_STRING("", serializeSpendFigures(old.d, MonthSpend()).c_str());
  Device back;
  TEST_ASSERT_TRUE(deserializeCeilingFile(earlierFile, back.c, back.d, back.p));
  deserializeSpendFigures(earlierFile, back.d, back.m);
  TEST_ASSERT_EQUAL_UINT64(0, back.d.capMicro);
  TEST_ASSERT_EQUAL_UINT64(0, back.m.warnMicro);
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, back.d.thresholdMicro);
  TEST_ASSERT_EQUAL((int)SpendStop::None, (int)back.stop());
  // Every figure and latch survives the file.
  Device dev;
  dev.c.setLimit(30 * kUsd);
  dev.d.setThreshold(5 * kUsd);
  dev.d.setCap(8 * kUsd);
  dev.m.setWarn(25 * kUsd, 202612, 0);
  dev.commit(9 * kUsd, 202612, civilDayKey(2026, 12, 21));
  dev.d.markCap(NoticeChannel::Web);
  dev.m.mark(NoticeChannel::Telegram, 202612);
  dev.restart();
  TEST_ASSERT_EQUAL_UINT64(8 * kUsd, dev.d.capMicro);
  TEST_ASSERT_TRUE(dev.d.capTold & 2);
  TEST_ASSERT_EQUAL_UINT64(25 * kUsd, dev.m.warnMicro);
  TEST_ASSERT_EQUAL_UINT32(202612, dev.m.warnMonth);
  TEST_ASSERT_TRUE(dev.m.warnTold & 1);
  TEST_ASSERT_EQUAL((int)SpendStop::Day, (int)dev.stop());
  // A malformed figures group leaves no cap (the earlier file's meaning), never a stray value.
  Device bad;
  const std::string text = serializeCeilingFile(dev.c, dev.d, dev.p) + ";f|8x|0|0|0|0";
  TEST_ASSERT_TRUE(deserializeCeilingFile(text, bad.c, bad.d, bad.p));
  deserializeSpendFigures(text, bad.d, bad.m);
  TEST_ASSERT_EQUAL_UINT64(0, bad.d.capMicro);
  // A figure past the largest a cap may be is held at it.
  Device big;
  const std::string huge = serializeCeilingFile(dev.c, dev.d, dev.p) + ";f|999999999999999|0|0|0|0";
  TEST_ASSERT_TRUE(deserializeCeilingFile(huge, big.c, big.d, big.p));
  deserializeSpendFigures(huge, big.d, big.m);
  TEST_ASSERT_EQUAL_UINT64(SpendCeiling::kMaxLimitMicro, big.d.capMicro);
}

// The rollback: the earlier release's reader (this same deserializeCeilingFile, unchanged by this lane: it reads
// the main line and only "p" groups) reads a new file exactly as the same file without the new groups.
static void test_an_earlier_reader_skips_the_new_groups() {
  Device dev;
  dev.c.setLimit(30 * kUsd);
  dev.d.setCap(8 * kUsd);
  dev.m.setWarn(25 * kUsd, 202612, 0);
  dev.p.setRules({{"anthropic", 50 * kUsd, 1}}, LocalDate{2026, 12, 21});
  dev.p.add("anthropic", 2 * kUsd, LocalDate{2026, 12, 21});
  dev.commit(9 * kUsd, 202612, civilDayKey(2026, 12, 21));
  const std::string plain = serializeCeilingFile(dev.c, dev.d, dev.p);
  const std::string full = dev.file();
  TEST_ASSERT_TRUE(full.size() > plain.size());
  SpendCeiling c1, c2;
  DaySpend d1, d2;
  ProviderCaps p1, p2;
  TEST_ASSERT_TRUE(deserializeCeilingFile(plain, c1, d1, p1));
  TEST_ASSERT_TRUE(deserializeCeilingFile(full, c2, d2, p2));
  TEST_ASSERT_EQUAL_STRING(serializeCeilingFile(c1, d1, p1).c_str(), serializeCeilingFile(c2, d2, p2).c_str());
  TEST_ASSERT_EQUAL(1, (int)p2.n);
}

// ---- the property: a cap is overshot by at most one in-flight call ------------------------------------------

// Random streams of turns, each a run of paid calls of random cost, gated before every call exactly as the
// device's gate (spendStopFor over the counts plus the turn in flight), with restarts and day changes between:
// today's spend never passes the daily cap by more than the largest single call; the month the same for its cap.
static void test_a_cap_is_overshot_by_at_most_one_call() {
  std::mt19937 rng(20261221);
  for (int run = 0; run < 200; ++run) {
    Device dev;
    const uint64_t dayCap = (1 + rng() % 20) * kUsd, monthCap = (5 + rng() % 200) * kUsd;
    dev.d.setCap(dayCap);
    dev.c.setLimit(monthCap);
    uint32_t day = civilDayKey(2026, 12, 1);
    uint64_t maxCall = 0;
    for (int turn = 0; turn < 60; ++turn) {
      if (rng() % 7 == 0) ++day;
      if (rng() % 9 == 0) dev.restart();
      dev.d.roll(day);
      uint64_t billed = 0;
      for (int call = 0; call < 6; ++call) {
        dev.pending = billed;
        if (spendStopFor(dev.c, dev.d, dev.pending) != SpendStop::None) break;   // the gate: the NEXT call stops
        const uint64_t cost = (rng() % 300) * kCent + 1;
        if (cost > maxCall) maxCall = cost;
        billed += cost;
      }
      dev.commit(billed, 202612, day);
      TEST_ASSERT_TRUE(dev.d.spentMicro <= dayCap + maxCall);
      TEST_ASSERT_TRUE(dev.c.spentMicro <= monthCap + maxCall);
    }
  }
}

// ---- copy ---------------------------------------------------------------------------------------------------

static std::string slurp(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static void test_copy_goldens() {
  std::string out;
  out += "[daily cap reached]\n" + dayCapText(1012 * kCent, 10 * kUsd) + "\n";
  installBudgetCommands(true);   // the device: the notice ends with the command that lifts it
  out += "[daily cap reached, the device]\n" + dayCapText(1012 * kCent, 10 * kUsd) + "\n";
  installBudgetCommands(false);
  out += "[monthly warning]\n" + monthWarnText(5120 * kCent, 50 * kUsd) + "\n";
  CeilingFacts f;
  f.dayCapMicro = 10 * kUsd;
  f.dayStop = true;
  out += "[frozen reply, daily cap]\n" + frozenReplyText(f) + "\n";
  out += "[screen, daily cap]\n" + freezeScreenLine(f) + " / " + freezeScreenDetail(f) + "\n";
  out += "[paused line, daily cap]\n" + std::string(dayStopLine()) + "\n";
  for (int k = 0; k < kSpendFigureCount; ++k) {
    out += "[assistant change, " + std::string(kSpendFigureKeys[k]) + "]\n" + figureChangeText(k, 1234 * kCent) + "\n";
    out += "[assistant change, " + std::string(kSpendFigureKeys[k]) + " 0]\n" + figureChangeText(k, 0) + "\n";
  }
  for (char ch : out) TEST_ASSERT_TRUE_MESSAGE(ch == '\n' || (ch >= 0x20 && ch < 0x7f), "printable ASCII");
  const char* path = "test/golden/spend_figures_copy.txt";
  if (getenv("GOLDEN_UPDATE")) {
    std::ofstream(path, std::ios::binary) << out;
    TEST_PASS_MESSAGE("golden written");
    return;
  }
  TEST_ASSERT_EQUAL_STRING(slurp(path).c_str(), out.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_stop_is_exactly_count_plus_in_flight_at_a_cap);
  RUN_TEST(test_the_count_saturates_and_never_wraps_under_a_cap);
  RUN_TEST(test_the_daily_cap_lifts_at_local_midnight_and_the_monthly_cap_does_not);
  RUN_TEST(test_the_monthly_cap_lifts_at_the_local_month_change);
  RUN_TEST(test_spend_before_the_clock_keeps_counting_into_the_first_day);
  RUN_TEST(test_spend_before_the_clock_counts_toward_the_day_it_learns);
  RUN_TEST(test_a_recount_keeps_a_daily_cap_stop);
  RUN_TEST(test_a_reopened_file_brings_the_figures_back);
  RUN_TEST(test_every_stop_line_names_its_rule);
  RUN_TEST(test_each_notice_goes_once_per_channel_and_survives_a_restart);
  RUN_TEST(test_the_owner_warning_replaces_the_builtin_one_without_using_it_up);
  RUN_TEST(test_a_torn_main_line_keeps_the_figures);
  RUN_TEST(test_an_old_file_reads_as_today_and_a_new_file_keeps_every_figure);
  RUN_TEST(test_an_earlier_reader_skips_the_new_groups);
  RUN_TEST(test_a_cap_is_overshot_by_at_most_one_call);
  RUN_TEST(test_copy_goldens);
  return UNITY_END();
}
