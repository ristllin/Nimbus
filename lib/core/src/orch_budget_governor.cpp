#include "nimbus/orch/budget_governor.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nimbus/orch/budget_command.h"  // budgetCommandsInstalled
#include "nimbus/orch/day_start.h"       // runningDay, calendarDay, clockSet
#include "nimbus/orch/loops.h"           // civilFromDays
#include "nimbus/orch/spend_ceiling.h"   // addSatMicro
#include "nimbus/orch/tx/budget.h"       // engine 2's own profile sizes

// Size matters here (the esp32s3-cyd image has a few KB to spare): the owner's words are
// formatted with snprintf and the file is read by a small parser of the one shape this code
// writes, not through ArduinoJson's templates.

namespace nimbus {
namespace orch {

namespace {

const char* slug(HistoryProfile p) { return historyProfileSlug(p); }

uint8_t daysIn(int year, int month) {
  static const uint8_t kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 30;
  const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  return month == 2 && leap ? 29 : kDays[month - 1];
}

// Money figures are held under 10^15 micro-USD (a billion dollars) before they are scaled, so
// no product here wraps on a 32-bit target.
constexpr uint64_t kMicroCap = 1000000000000000ull;
uint64_t capped(uint64_t v) { return v < kMicroCap ? v : kMicroCap; }
bool over(uint64_t projected, uint64_t ceiling) {
  return capped(projected) * 1000 > capped(ceiling) * kGovernorAdvicePermille;
}

// The mean nightly spend observed, micro-USD (0 under kGovernorMinObs nights).
uint64_t meanNight(const BudgetFile& f) {
  if (f.nObs < kGovernorMinObs) return 0;
  uint64_t sum = 0;
  for (uint8_t i = 0; i < f.nObs; i++) sum = addSatMicro(sum, f.obs[i]);
  return sum / f.nObs;
}

uint64_t rateUnder(const BudgetFile& f, HistoryProfile p) {
  return capped(meanNight(f)) * profileCostPermille(p) / profileCostPermille(f.effective());
}

uint32_t daysLeft(const GovernorFacts& g) {
  return g.daysInMonth >= g.dayOfMonth ? (uint32_t)(g.daysInMonth - g.dayOfMonth + 1) : 1;
}

// The calendar day the ceiling is reached at `perDay` (0 = not this month).
int64_t clampDayAt(const GovernorFacts& g, uint64_t perDay) {
  if (g.spentMicro >= g.ceilingMicro) return g.calendarDay;
  if (!perDay) return 0;
  const uint64_t k = (g.ceilingMicro - g.spentMicro + perDay - 1) / perDay;   // days, today counted
  return k <= daysLeft(g) ? g.calendarDay + (int64_t)k - 1 : 0;
}

void observe(BudgetFile& f, const GovernorFacts& g) {
  // A night that crosses into a new spend month observes nothing: the old month's last hours
  // are not in the new count (the observations it had stay).
  if (!f.night || f.month != g.monthKey || !g.monthKey) return;
  const int64_t elapsed = g.runningDay - f.night;
  const uint64_t delta = g.spentMicro >= f.snapMicro ? g.spentMicro - f.snapMicro : 0;
  const uint64_t perNight = delta / (uint64_t)elapsed;   // nights the device slept share the spend
  const int64_t pushes = elapsed < kGovernorObsNights ? elapsed : kGovernorObsNights;
  for (int64_t i = 0; i < pushes; i++) {
    if (f.nObs == kGovernorObsNights) {
      std::memmove(f.obs, f.obs + 1, sizeof(f.obs[0]) * (kGovernorObsNights - 1));
      f.nObs--;
    }
    f.obs[f.nObs++] = perNight;
  }
}

std::string fmt(const char* f, ...) {
  char b[480];
  va_list ap;
  va_start(ap, f);
  std::vsnprintf(b, sizeof b, f, ap);
  va_end(ap);
  return b;
}

struct Usd {
  char s[24];
  explicit Usd(uint64_t micro) {
    const uint64_t cents = (capped(micro) + 5000) / 10000;
    std::snprintf(s, sizeof s, "$%llu.%02llu", (unsigned long long)(cents / 100), (unsigned long long)(cents % 100));
  }
};

// Lane E2-COPYB (the owner's copy pass of 15 Dec 2026): the advice opens with what happens to the person.
std::string clampClause(int64_t clampDay, uint64_t projected, const GovernorFacts& g) {
  if (g.spentMicro >= g.ceilingMicro)
    return fmt("Heads-up: your %s limit for everything is already reached, so the assistant is paused until the month "
               "ends.", Usd(g.ceilingMicro).s);
  if (clampDay)
    return fmt("Heads-up: at this pace you'll reach your %s limit for everything on ", Usd(g.ceilingMicro).s) +
           dayMonthText(clampDay) + ", and the assistant pauses until the month ends.";
  return fmt("Heads-up: at this pace you'll spend about %s this month, just under your %s limit for everything.",
             Usd(projected).s, Usd(g.ceilingMicro).s);
}

// The largest profile smaller than the one in force that keeps the month under 0.9 of the
// ceiling; false when none does.
bool largestFit(const BudgetFile& f, const GovernorFacts& g, HistoryProfile& out) {
  for (int i = (int)f.effective() - 1; i >= 0; i--)
    if (!over(projectedMonthMicro(f, g, (HistoryProfile)i), g.ceilingMicro)) {
      out = (HistoryProfile)i;
      return true;
    }
  return false;
}

// " (about 24,000 tokens)": a profile's size after its plain words ("" when it is not known). Ruling 82: the owner
// reads budgets in tokens when he chooses a profile (lane E2-COPYB, the coordinator's word of 15 Dec 2026).
std::string tokensNote(uint32_t tokens) { return tokens ? " (" + tokensText(tokens) + ")" : std::string(); }

std::string fitClause(const BudgetAdvice& a, const GovernorFacts& g) {
  // Lane E2-FIX650: a Virtual Nimbus has no /budget command, so there no step of it is named.
  if (a.fits && budgetCommandsInstalled())
    return fmt(" To make it last, reply /budget profile %s: replies remember a little less of the conversation%s and "
               "cost less. Nothing changes unless you do.",
               slug(a.fit), tokensNote(g.dueTokens[(uint8_t)a.fit]).c_str());
  if (a.fits || a.profile == HistoryProfile::Tiny) return " Nothing changes unless you raise the limit.";
  return " Remembering less of the conversation wouldn't be enough to stay under it. Nothing changes unless you raise "
         "the limit.";
}

// ---- the file's reader: the shape budgetFileJson writes, whitespace allowed ----------------

// Where `key`'s value starts, or nullptr.
const char* valueOf(const std::string& t, const char* key) {
  const std::string k = std::string("\"") + key + "\"";
  const size_t at = t.find(k);
  if (at == std::string::npos) return nullptr;
  const char* p = t.c_str() + at + k.size();
  while (*p == ' ') p++;
  if (*p++ != ':') return nullptr;
  while (*p == ' ') p++;
  return p;
}

// A whole decimal number at `p` (a sign only where `neg` is allowed); false for anything else.
bool numberAt(const char*& p, bool neg, int64_t& out) {
  char* end = nullptr;
  if (!neg && *p == '-') return false;
  if (!(*p == '-' || (*p >= '0' && *p <= '9'))) return false;
  out = std::strtoll(p, &end, 10);
  if (end == p) return false;
  p = end;
  return true;
}

// `key` as a number in [lo, hi]; absent = 0. False for a value of any other shape.
bool numberField(const std::string& t, const char* key, int64_t lo, int64_t hi, int64_t& out) {
  out = 0;
  const char* p = valueOf(t, key);
  if (!p) return true;
  return numberAt(p, lo < 0, out) && out >= lo && out <= hi && (*p == ',' || *p == '}' || *p == ' ');
}

bool stringField(const std::string& t, const char* key, std::string& out) {
  const char* p = valueOf(t, key);
  if (!p || *p != '"') return false;
  const char* end = std::strchr(p + 1, '"');
  if (!end) return false;
  out.assign(p + 1, end);
  return true;
}

bool profileField(const std::string& t, const char* key, HistoryProfile& out) {
  std::string s;
  return stringField(t, key, s) && parseHistoryProfile(s, out);
}

}  // namespace

uint32_t profileCostPermille(HistoryProfile p) {
  static const uint16_t kPermille[] = {578, 793, 1000, 1448, 1448};   // tiny, small, medium, large, full
  return (uint8_t)p <= (uint8_t)HistoryProfile::Full ? kPermille[(uint8_t)p] : 1448;
}

// ---- the file -------------------------------------------------------------------------

namespace {

// The object's braces around the text.
bool wholeObject(const std::string& text) {
  const size_t first = text.find_first_not_of(" \n\r\t"), last = text.find_last_not_of(" \n\r\t");
  return first != std::string::npos && text[first] == '{' && text[last] == '}';
}

// "obs": [n, n, ...], at most seven; absent = none.
bool obsField(const std::string& text, BudgetFile& f) {
  const char* p = valueOf(text, "obs");
  if (!p) return true;
  if (*p++ != '[') return false;
  while (*p == ' ') p++;
  while (*p != ']') {
    int64_t n = 0;
    if (f.nObs >= kGovernorObsNights || !numberAt(p, false, n)) return false;
    f.obs[f.nObs++] = (uint64_t)n;
    while (*p == ' ') p++;
    if (*p == ',') p++;
    while (*p == ' ') p++;
    if (*p == '\0') return false;
  }
  return true;
}

// The numbers, each in its range.
bool numberFields(const std::string& text, BudgetFile& f) {
  int64_t v = 0, set = 0, night = 0, month = 0, snap = 0, warned = 0;
  if (!(numberField(text, "v", 1, 1, v) && v == 1 && numberField(text, "set", 0, INT32_MAX, set) &&
        numberField(text, "night", 0, INT32_MAX, night) && numberField(text, "month", 0, 999912, month) &&
        numberField(text, "snap", 0, INT64_MAX, snap) && numberField(text, "warned", 0, 999912, warned)))
    return false;
  f.setDay = set;
  f.night = night;
  f.month = (uint32_t)month;
  f.snapMicro = (uint64_t)snap;
  f.warnedMonth = (uint32_t)warned;
  return true;
}

}  // namespace

BudgetFileRead parseBudgetFile(const std::string& text, BudgetFile& out) {
  out = BudgetFile();
  if (text.empty()) return BudgetFileRead::Missing;
  // The owner's choice is kept even when the rest does not read: it is never lost to a damaged
  // field (the advice stays off while the file reads as corrupt).
  const bool profileRead = profileField(text, "profile", out.profile);
  BudgetFile f = out;
  const bool ok = wholeObject(text) && profileRead && numberFields(text, f) && obsField(text, f);
  if (!ok) return BudgetFileRead::Corrupt;
  out = f;
  return BudgetFileRead::Ok;
}

std::string budgetFileJson(const BudgetFile& f) {
  std::string obs;
  for (uint8_t i = 0; i < f.nObs && i < kGovernorObsNights; i++)
    obs += (i ? "," : "") + std::to_string((unsigned long long)f.obs[i]);
  return fmt("{\"v\":1,\"profile\":\"%s\",\"set\":%lld,\"night\":%lld,\"month\":%lu,\"snap\":%llu,\"obs\":[%s],"
             "\"warned\":%lu}",
             slug(f.profile), (long long)f.setDay, (long long)f.night, (unsigned long)f.month,
             (unsigned long long)f.snapMicro, obs.c_str(), (unsigned long)f.warnedMonth);
}

// ---- the facts and the night ----------------------------------------------------------

bool governorFactsAt(uint64_t epoch, int32_t offsetMin, uint16_t startMin, const SpendFacts& spend,
                     GovernorFacts& out) {
  if (!day::clockSet(epoch)) return false;
  GovernorFacts g;
  g.runningDay = day::runningDay(epoch, offsetMin, startMin);
  g.calendarDay = day::calendarDay(epoch, offsetMin);
  if (g.runningDay <= 0 || g.calendarDay <= 0) return false;
  const CivilTime c = civilFromDays((uint32_t)g.calendarDay);
  g.dayOfMonth = (uint8_t)c.day;
  g.daysInMonth = daysIn(c.year, c.month);
  g.monthKey = spend.monthKey;
  g.spentMicro = spend.spentMicro;
  g.ceilingActive = spend.ceilingActive && spend.ceilingMicro > 0;
  g.ceilingMicro = spend.ceilingMicro;
  out = g;
  return true;
}

uint64_t projectedMonthMicro(const BudgetFile& f, const GovernorFacts& g, HistoryProfile p) {
  if (f.nObs < kGovernorMinObs) return 0;
  return addSatMicro(g.spentMicro, capped(rateUnder(f, p)) * daysLeft(g));
}

BudgetAdvice governorNight(BudgetFile& f, const GovernorFacts& g) {
  BudgetAdvice a;
  a.profile = f.effective();
  if (g.runningDay <= 0) return a;
  if (f.night && g.runningDay + kGovernorObsNights < f.night) {
    // The clock was far ahead when the last night ran (a bad time sync, then the right one):
    // start again from tonight rather than wait for that day to come round.
    f.night = 0;
    f.nObs = 0;
  }
  if (f.night && g.runningDay <= f.night) return a;   // ran tonight, or the clock went back a little
  observe(f, g);
  f.night = g.runningDay;
  f.month = g.monthKey;
  f.snapMicro = g.spentMicro;
  a.kind = BudgetAdvice::Kind::Observed;
  const bool ceiling = g.ceilingActive && g.ceilingMicro > 0;
  if (!ceiling || f.nObs < kGovernorMinObs || f.warnedMonth == g.monthKey) return a;
  a.projectedMicro = projectedMonthMicro(f, g, a.profile);
  if (!over(a.projectedMicro, g.ceilingMicro)) return a;
  f.warnedMonth = g.monthKey;   // once a month
  a.kind = BudgetAdvice::Kind::Advice;
  a.clampDay = clampDayAt(g, rateUnder(f, a.profile));
  a.fits = largestFit(f, g, a.fit);
  a.line = clampClause(a.clampDay, a.projectedMicro, g) + fitClause(a, g);
  a.record = fmt("Heads-up sent: on course for %s of the %s limit (%s)", Usd(a.projectedMicro).s,
                 Usd(g.ceilingMicro).s,
                 a.fits ? (std::string("memory setting ") + slug(a.fit) + " would keep it under").c_str()
                        : "no smaller memory setting keeps it under");
  return a;
}

void chooseProfile(BudgetFile& f, HistoryProfile p, int64_t day) {
  f.profile = p;
  f.setDay = day;
  f.nObs = 0;   // the rate under the new profile is observed afresh
}

bool profileCommandChanges(const BudgetFile& f, const std::string& arg) {
  HistoryProfile p;
  return parseHistoryProfile(arg, p) && p != f.profile;
}

// ---- words ----------------------------------------------------------------------------

std::string usdText(uint64_t micro) { return Usd(micro).s; }

std::string dayMonthText(int64_t calendarDay) {
  static const char* const kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                                        "July",    "August",   "September", "October", "November", "December"};
  if (calendarDay <= 0 || calendarDay > 0xFFFFFFFFll) return std::string();
  const CivilTime c = civilFromDays((uint32_t)calendarDay);
  if (c.month < 1 || c.month > 12) return std::string();
  return fmt("%d %s", c.day, kMonths[c.month - 1]);
}

ProfileMarks engine2ProfileMarks(const std::string& host, const std::string& model, HistoryProfile p) {
  ProfileMarks m;
  tx::HeadBudget b;
  if (host.empty() || !tx::budgetFor(tx::HeadKey{host, model, host == "cumulo"}, tx::toTxProfile(p), b).ok()) return m;
  // Third read copyb3-01: one quantity for every profile, the conversation's own size (the history's high mark through
  // the head's wire ratio), Full too; the request's due mark would add the system part and the tools.
  if (b.bodyMilliBytesPerToken) m.dueTokens = (uint32_t)((uint64_t)b.marks.high * 1000u / b.bodyMilliBytesPerToken);
  return m;
}

std::string tokensText(uint32_t tokens) {
  const uint32_t r = (tokens + 50) / 100 * 100;
  char b[32];
  if (r >= 1000) std::snprintf(b, sizeof b, "about %u,%03u tokens", (unsigned)(r / 1000), (unsigned)(r % 1000));
  else std::snprintf(b, sizeof b, "about %u tokens", (unsigned)r);
  return b;
}

// Lane E2-COPYB: "conversation memory" for the history profile, the plain words first and the size after them in
// tokens (ruling 82); no byte sizes, no internal names.
std::string profileStatusText(const BudgetFile& f, BudgetFileRead read, const ProfileMarks& now) {
  const bool chosen = f.profile != kDefaultHistoryProfile;
  const std::string size = tokensNote(now.dueTokens);
  if (read == BudgetFileRead::Corrupt)
    return fmt("Your conversation memory setting couldn't be read, so %s%s is in use. Send /budget profile with your "
               "choice to set it again. (ref B02)", slug(f.profile), size.c_str());
  if (!chosen)
    return "Conversation memory: full, the default" + size + ": replies remember as much of the chat as possible.";
  const std::string when = f.setDay ? " on " + dayMonthText(f.setDay) : std::string();
  return fmt("Conversation memory: %s%s, chosen by you%s. Send /budget profile full for the default.", slug(f.profile),
             size.c_str(), when.c_str());
}

std::string profileReplyText(const BudgetFile& f, const std::string& arg, bool ok, const ProfileMarks* all) {
  if (!ok)
    return "There's no conversation memory setting called \"" + arg.substr(0, 20) +
           "\". Choose tiny, small, medium, large or full (the default).";
  const ProfileMarks none;
  const ProfileMarks& now = all ? all[(uint8_t)f.profile] : none;
  auto size = [all](HistoryProfile p) { return all ? tokensNote(all[(uint8_t)p].dueTokens) : std::string(); };
  if (arg.empty())
    return profileStatusText(f, BudgetFileRead::Ok, now) +
           "\nChoose one, for example /budget profile medium: full, the default, remembers the most" +
           size(HistoryProfile::Full) + "; large" + size(HistoryProfile::Large) + "; medium" +
           size(HistoryProfile::Medium) + "; small" + size(HistoryProfile::Small) +
           "; tiny, remembers least and costs least" + size(HistoryProfile::Tiny) + ".";
  const std::string mine = tokensNote(now.dueTokens);
  if (f.profile == kDefaultHistoryProfile)
    return "Done. Replies remember as much of the conversation as possible again" + mine + ".";
  return fmt("Done. Replies now remember less of the conversation and cost less (%s%s). Send /budget profile full to go "
             "back.", slug(f.profile), mine.empty() ? "" : (", " + tokensText(now.dueTokens)).c_str());
}

}  // namespace orch
}  // namespace nimbus
