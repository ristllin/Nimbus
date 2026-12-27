// Lane E2-SPD1 (engine 2): the owner-facing words of the daily cap and the monthly warning (provider_caps.h). An
// engine-1 image never calls them (kSpendFigures), so the linker leaves them out of it.
#include <cstdio>
#include <string>

#include "nimbus/orch/budget_command.h"   // liftSentence, kBudgetDay
#include "nimbus/orch/provider_caps.h"
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

#if NIMBUS_SPEND_FIGURES   // an engine-1 image has none of it
namespace nimbus {
namespace orch {

namespace {
// One line with up to two amounts.
std::string usd2(const char* f, uint64_t a, uint64_t b = 0) {
  char buf[224];
  snprintf(buf, sizeof buf, f, formatUsd(a).c_str(), formatUsd(b).c_str());
  return buf;
}
}  // namespace

std::string dayCapText(uint64_t spentMicro, uint64_t capMicro) {
  const std::string lift = liftSentence(kBudgetDay, "today's cap", capMicro, spentMicro);
  return usd2("The assistant is paused for today: today's spending (%s) reached your %s daily cap. It starts again at "
              "midnight.",
              spentMicro, capMicro) +
         (lift.empty() ? placed(" To keep going now, raise the cap on the device's web page under Assistant > Usage.")
                       : lift + placed(" Or raise it on the device's web page under Assistant > Usage."));
}

std::string monthWarnText(uint64_t spentMicro, uint64_t warnMicro) {
  return usd2(placed("Heads-up: about %s spent on AI this month, more than your %s monthly alert. Nothing has been stopped. To "
                     "change the alert, go to Assistant > Usage on the device's web page."),
              spentMicro, warnMicro);
}

std::string dayStopScreenDetail(uint64_t capMicro) {
  return usd2("Today's %s cap is reached. It starts again at midnight.", capMicro);
}

std::string figureChangeText(int k, uint64_t micro) {
  static const char* const kNames[kSpendFigureCount] = {"Daily spend warning", "Monthly spend warning",
                                                         "Daily spend cap", "Monthly spend ceiling"};
  static const char* const kZero[kSpendFigureCount] = {
      " back to the built-in rule (a provider past $5 or 3 times its usual day), by the assistant",
      " back to the built-in rule (80% of the monthly ceiling), by the assistant", " removed by the assistant",
      " removed by the assistant"};
  const int i = k >= 0 && k < kSpendFigureCount ? k : kFigSpendCeil;
  return std::string(kNames[i]) + (micro ? usd2(" set to %s by the assistant", micro) : std::string(kZero[i]));
}


std::string dayPlanText(DayText t, const BudgetPlan& p) {
  // [text][off, change, set]: off and change name the cap before (then after), set the new one.
  static const char* const kF[4][3] = {
      {"Remove the daily cap of %s?", "Change the daily cap from %s to %s?", "Set a daily cap of %s for everything?"},
      {"Done. The daily cap of %s is removed.", "Done. The daily cap is now %s (it was %s).",
       "Done. The daily cap is now %s (it had none)."},
      {"Daily cap of %s removed", "Daily cap changed from %s to %s", "Daily cap changed from none to %s"},
      {"Spend so far today: %s.", "Spend so far today: %s.", "Spend so far today: %s."}};
  const int form = p.req.verb == BudgetVerb::Off ? 0 : p.fromMicro ? 1 : 2;
  if (t == DayText::Spent) return usd2(kF[3][0], p.spentMicro);
  const bool newFirst = form == 2 || (t == DayText::Done && form == 1);   // the new cap named first
  return usd2(kF[(int)t][form], newFirst ? p.toMicro : p.fromMicro, newFirst ? p.fromMicro : p.toMicro);
}

std::string dayCapClause(uint64_t capMicro, bool stopped) {
  return usd2(stopped ? "; your daily cap of %s is reached until midnight" : "; replies pause at your daily cap of %s",
              capMicro);
}

const char* dayStopLine() { return placed(NIMBUS_DAY_STOP_LINE); }

std::string dayStopParkWords(const std::string& provider) {
  return "paid requests to " + provider + " are paused: today's spending cap is reached";
}

std::string spendFileText(const SpendCeiling& c, const DaySpend& d, const ProviderCaps& p, const MonthSpend& m) {
  return serializeCeilingFile(c, d, p) + serializeSpendFigures(d, m);
}

bool readSpendFileText(const std::string& text, SpendCeiling& c, DaySpend& d, ProviderCaps& p, MonthSpend& m,
                       bool* earlier) {
  const bool ok = deserializeCeilingFile(text, c, d, p, earlier);
  deserializeSpendFigures(text, d, m);
  return ok;
}

void recountDay(DaySpend& d, uint64_t ledgerTodayMicro, uint32_t today) {
  if (d.dayKey == 0 || d.dayKey != today) d.told = d.capTold = 0;   // notices of a day not known to be today
  d.add(ledgerTodayMicro, today);
}

namespace {
// The file's notices already sent, kept for every figure the owner did not set while it was unread (so a told stop or
// warning is not told again), for the same day, month and period only.
void keepToldNotices(SpendCeiling& c, DaySpend& d, ProviderCaps& p, const SpendFileState& f, uint8_t ownerSet) {
  const bool sameDay = f.d.dayKey == d.dayKey;
  if (sameDay && !(ownerSet & kSetDayCap)) d.capTold |= f.d.capTold;
  if (sameDay && !(ownerSet & kSetDailyWarn)) d.told |= f.d.told;
  if (f.c.monthKey == c.monthKey && !(ownerSet & kSetCeiling)) {
    c.noticesSent |= f.c.noticesSent;
    c.warned = c.warned || f.c.warned;
  }
  for (int i = 0; i < (int)f.p.n; ++i) {
    const int r = p.find(f.p.rows[i].provider);
    if (r < 0 || p.rows[r].periodKey != f.p.rows[i].periodKey) continue;
    p.rows[r].noticesSent |= f.p.rows[i].noticesSent;
    p.rows[r].warned = p.rows[r].warned || f.p.rows[i].warned;
  }
}
}  // namespace

void adoptReopenedFile(SpendCeiling& c, DaySpend& d, MonthSpend& m, ProviderCaps& p, const SpendFileState& f,
                       uint8_t ownerSet) {
  // The owner's own ceiling (0: off) over the recount's default, unless he set one meanwhile.
  if (f.c.ownerSet && !(ownerSet & kSetCeiling)) c.setLimit(f.c.limitMicro);
  if (f.c.monthKey == c.monthKey && f.c.spentMicro > c.spentMicro) c.add(f.c.spentMicro - c.spentMicro, c.monthKey);
  if (f.d.dayKey == d.dayKey && f.d.spentMicro > d.spentMicro) d.spentMicro = f.d.spentMicro;
  if (!(ownerSet & kSetDailyWarn)) d.thresholdMicro = f.d.thresholdMicro;
  if (!(ownerSet & kSetDayCap)) d.capMicro = f.d.capMicro;
  if (!(ownerSet & kSetMonthWarn)) m = f.m;
  keepToldNotices(c, d, p, f, ownerSet);
}

const char* figuresUnreadText() {
  return placed("The device couldn't read its saved spending settings: your daily cap and monthly warning wait until it can. A "
                "figure you set now applies at once.");
}

FigureNotice figureNoticeOwed(FigureNotice which, const SpendCeiling& c, const DaySpend& d, const MonthSpend& m,
                              NoticeChannel ch, std::string& text) {
  if (which == FigureNotice::DayCap && d.capOwed(ch)) {
    text = dayCapText(d.spentMicro, d.capMicro);
    return which;
  }
  if (which == FigureNotice::MonthWarn && m.owed(ch, c.monthKey, c.spentMicro)) {
    text = monthWarnText(c.spentMicro, m.warnMicro);
    return which;
  }
  return FigureNotice::None;
}

bool markFigureNotice(FigureNotice n, NoticeChannel ch, const SpendCeiling& c, DaySpend& d, MonthSpend& m) {
  if (n == FigureNotice::DayCap) return d.markCap(ch);
  if (n == FigureNotice::MonthWarn) return m.mark(ch, c.monthKey);
  return false;
}

}  // namespace orch
}  // namespace nimbus
#endif
