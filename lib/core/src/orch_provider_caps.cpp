#include "nimbus/orch/provider_caps.h"

#include "nimbus/orch/budget_command.h"   // liftSentence: the freeze notice names the command
#include "nimbus/orch/degraded.h"         // kNoOtherAnswers

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/usage_ledger.h"   // usagePeriodKey - the budget's own period
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

namespace nimbus {
namespace orch {

namespace {
uint8_t bitOf(NoticeChannel c) { return (uint8_t)(1u << (uint8_t)c); }
bool chatChannel(NoticeChannel c) { return c == NoticeChannel::Telegram || c == NoticeChannel::Web; }
}  // namespace

LocalDate localDateOf(time_t now) {
  LocalDate d;
  struct tm tmv;
  if (now < kCeilingClockValid || !localtime_r(&now, &tmv)) return d;
  d.year = tmv.tm_year + 1900;
  d.month = tmv.tm_mon + 1;
  d.day = tmv.tm_mday;
  return d;
}

uint32_t localDayKeyOf(time_t now) {
  const LocalDate d = localDateOf(now);
  return d.valid() ? civilDayKey(d.year, d.month, d.day) : 0;
}

// ---- the provider caps -----------------------------------------------------------

int ProviderCaps::find(const char* provider) const {
  if (!provider || !*provider) return -1;
  for (int i = 0; i < (int)n; ++i)
    if (std::strncmp(rows[i].provider, provider, sizeof(rows[i].provider) - 1) == 0) return i;
  return -1;
}

int ProviderCaps::ensure(const char* provider) {
  const int at = find(provider);
  if (at >= 0 || !provider || !*provider) return at;
  if (n >= kMaxRows) return -1;   // more providers than rows: never a cap we lost (setRules first)
  Row& r = rows[n];
  r = Row();
  std::strncpy(r.provider, provider, sizeof(r.provider) - 1);
  return n++;
}

int ProviderCaps::ensureRuled(const char* provider, const std::vector<CapRule>& rules) {
  const int at = ensure(provider);
  if (at >= 0 || !provider || !*provider) return at;
  for (int i = 0; i < (int)n; ++i) {
    if (rows[i].frozen) continue;
    bool ruled = false;
    for (const CapRule& c : rules) ruled = ruled || (c.capMicro && c.provider == rows[i].provider);
    if (ruled) continue;
    rows[i] = Row();
    std::strncpy(rows[i].provider, provider, sizeof(rows[i].provider) - 1);
    return i;
  }
  return -1;
}

bool ProviderCaps::anyCap() const {
  for (int i = 0; i < (int)n; ++i)
    if (rows[i].capMicro) return true;
  return false;
}

uint32_t ProviderCaps::periodOf(const Row& r, const LocalDate& today) {
  return today.valid() ? usagePeriodKey(today.year, today.month, today.day, r.resetDay) : 0;
}

bool ProviderCaps::settle(Row& r) {
  const bool over = r.capMicro && r.spentMicro >= r.capMicro;
  if (over == r.frozen) return false;
  r.frozen = over;
  r.noticesSent = 0;   // a new episode owes every notice; a closed one owes none
  return true;
}

bool ProviderCaps::setRules(const std::vector<CapRule>& rules, const LocalDate& today) {
  bool changed = false;
  for (int i = 0; i < (int)n; ++i) rows[i].capMicro = 0;   // a cap removed: uncapped
  for (const CapRule& c : rules) {
    if (!c.capMicro) continue;
    const int at = ensureRuled(c.provider.c_str(), rules);
    if (at < 0) continue;
    Row& r = rows[at];
    const uint64_t before = r.capMicro;
    r.capMicro = c.capMicro;
    r.resetDay = c.resetDay ? c.resetDay : 1;
    // A cap moved above the warning line owes a fresh warning when it is reached.
    if (before != r.capMicro && r.spentMicro < r.capMicro / 100 * kWarnPercent && r.warned) {
      r.warned = false;
      changed = true;
    }
  }
  changed = roll(today) || changed;
  for (int i = 0; i < (int)n; ++i) changed = settle(rows[i]) || changed;
  return changed;
}

bool ProviderCaps::roll(const LocalDate& today) {
  if (!today.valid()) return false;
  bool changed = false;
  for (int i = 0; i < (int)n; ++i) {
    Row& r = rows[i];
    const uint32_t now = periodOf(r, today);
    if (now == r.periodKey) continue;
    changed = true;
    if (r.periodKey == 0 || now < r.periodKey) {   // the clock's first read, or set back
      r.periodKey = now;
      continue;
    }
    r.periodKey = now;   // a later period: a new count, quietly
    r.spentMicro = 0;
    r.frozen = false;
    r.noticesSent = 0;
    r.warned = false;
  }
  return changed;
}

bool ProviderCaps::add(const char* provider, uint64_t micro, const LocalDate& today) {
  if (micro == 0) return false;
  const int at = ensure(provider);
  if (at < 0) return false;
  roll(today);
  Row& r = rows[at];
  if (r.periodKey == 0) r.periodKey = periodOf(r, today);
  r.spentMicro = addSatMicro(r.spentMicro, micro);
  settle(r);
  return true;
}

bool ProviderCaps::seed(const char* provider, uint64_t micro, const LocalDate& today) {
  const int at = ensure(provider);
  if (at < 0) return false;
  Row& r = rows[at];
  r.periodKey = periodOf(r, today);
  r.spentMicro = micro;
  settle(r);
  return true;
}

bool ProviderCaps::frozenWith(const char* provider, uint64_t pendingMicro) const {
  const int at = find(provider);
  if (at < 0) return false;
  const Row& r = rows[at];
  if (!r.capMicro) return false;
  return r.frozen || addSatMicro(r.spentMicro, pendingMicro) >= r.capMicro;
}

ProviderCaps::Owed ProviderCaps::nextOwed(NoticeChannel ch) const {
  Owed o;
  if (!chatChannel(ch)) return o;
  for (int i = 0; i < (int)n; ++i)
    if (rows[i].frozen && rows[i].capMicro && !(rows[i].noticesSent & bitOf(ch))) {
      o.kind = Owed::Freeze;
      o.row = i;
      return o;
    }
  for (int i = 0; i < (int)n; ++i) {
    const Row& r = rows[i];
    if (r.capMicro && !r.frozen && !r.warned && r.spentMicro >= r.capMicro / 100 * kWarnPercent) {
      o.kind = Owed::Warn;
      o.row = i;
      return o;
    }
  }
  return o;
}

bool ProviderCaps::markDelivered(NoticeChannel ch, const Owed& o) {
  if (o.row < 0 || o.row >= (int)n) return false;
  Row& r = rows[o.row];
  if (o.kind == Owed::Freeze) {
    if (r.noticesSent & bitOf(ch)) return false;
    r.noticesSent |= bitOf(ch);
    return true;
  }
  if (o.kind == Owed::Warn && !r.warned) {
    r.warned = true;
    return true;
  }
  return false;
}

// ---- the day ---------------------------------------------------------------------

bool DaySpend::roll(uint32_t today) {
#if NIMBUS_SPEND_FIGURES
  // Lane E2-SPD1: spend made while the clock was unset is in spentMicro already; once the clock reads, it belongs to
  // the day the clock reads (this day, or the held one), so it is owed to no later day.
  if (today == 0) return false;
  const uint64_t undated = undatedMicro;
  undatedMicro = 0;
  if (dayKey != 0 && today <= dayKey) return undated != 0;   // the same day, or a clock set back: the count stays
  if (dayKey != 0) {
    told = 0;
    capTold = 0;
    spentMicro = undated;   // a new day: only the spend made with no clock counts toward it
  }
  dayKey = today;
  return true;
#else
  if (today == 0 || today == dayKey) return false;
  if (dayKey == 0 || today > dayKey) {   // a new day (a clock set back keeps the count)
    if (dayKey != 0) {
      spentMicro = 0;
      told = 0;
    }
    dayKey = today;
    return true;
  }
  dayKey = today;
  return true;
#endif
}

bool DaySpend::add(uint64_t micro, uint32_t today) {
  const bool changed = roll(today);
  if (micro == 0) return changed;
  spentMicro = addSatMicro(spentMicro, micro);
#if NIMBUS_SPEND_FIGURES
  if (today == 0) undatedMicro = addSatMicro(undatedMicro, micro);   // no clock: owed to the day it learns
#endif
  return true;
}

bool DaySpend::owed(NoticeChannel ch) const {
  return chatChannel(ch) && thresholdMicro && spentMicro >= thresholdMicro && !(told & bitOf(ch));
}

bool DaySpend::mark(NoticeChannel ch) {
  if (told & bitOf(ch)) return false;
  told |= bitOf(ch);
  return true;
}

bool DaySpend::setThreshold(uint64_t micro) {
  if (micro == thresholdMicro) return false;
  thresholdMicro = micro;
  if (spentMicro < thresholdMicro) told = 0;   // a raised threshold warns again when reached
  return true;
}

bool DaySpend::capWith(uint64_t pendingMicro) const {
  return capMicro && addSatMicro(spentMicro, pendingMicro) >= capMicro;
}

bool DaySpend::capOwed(NoticeChannel ch) const {
  return chatChannel(ch) && capWith(0) && !(capTold & bitOf(ch));
}

bool DaySpend::markCap(NoticeChannel ch) {
  if (capTold & bitOf(ch)) return false;
  capTold |= bitOf(ch);
  return true;
}

bool DaySpend::setCap(uint64_t micro) {
  if (micro == capMicro) return false;
  capMicro = micro;
  if (!capWith(0)) capTold = 0;   // a raised (or removed) cap tells again when reached
  return true;
}

// ---- the month: the owner's warning ----------------------------

bool MonthSpend::owed(NoticeChannel ch, uint32_t month, uint64_t spentMicro) const {
  if (!chatChannel(ch) || !warnMicro || !month || spentMicro < warnMicro) return false;
  return warnMonth != month || !(warnTold & bitOf(ch));
}

bool MonthSpend::mark(NoticeChannel ch, uint32_t month) {
  if (warnMonth != month) {
    warnMonth = month;
    warnTold = 0;
  }
  if (warnTold & bitOf(ch)) return false;
  warnTold |= bitOf(ch);
  return true;
}

bool MonthSpend::setWarn(uint64_t micro, uint32_t month, uint64_t spentMicro) {
  if (micro == warnMicro) return false;
  warnMicro = micro;
  if (warnMonth == month && spentMicro < micro) warnTold = 0;   // a raised warning tells again
  return true;
}


// ---- the one stop decision ----------------------------------------------------------

SpendStop spendStopFor(const SpendCeiling& c, const DaySpend& d, uint64_t pendingMicro) {
  if (c.frozenWith(pendingMicro)) return SpendStop::Month;
  return d.capWith(pendingMicro) ? SpendStop::Day : SpendStop::None;
}

namespace {
std::atomic<uint8_t> g_stop{0};
}  // namespace

void noteSpendStop(SpendStop s) { g_stop.store((uint8_t)s); }
SpendStop spendStop() { return (SpendStop)g_stop.load(); }
const char* spendStopSlug(SpendStop s) {
  return s == SpendStop::Month ? "month" : s == SpendStop::Day ? "day" : "";
}

// ---- the file --------------------------------------------------------------------

std::string serializeCeilingFile(const SpendCeiling& c, const DaySpend& d, const ProviderCaps& p) {
  std::string s = c.serialize();
  char buf[160];
  snprintf(buf, sizeof(buf), "|%llu|%lu|%llu|%u", (unsigned long long)d.thresholdMicro,
           (unsigned long)d.dayKey, (unsigned long long)d.spentMicro, (unsigned)d.told);
  s += buf;
  for (int i = 0; i < (int)p.n; ++i) {
    const ProviderCaps::Row& r = p.rows[i];
    snprintf(buf, sizeof(buf), ";p|%s|%lu|%llu|%d|%u|%d", r.provider, (unsigned long)r.periodKey,
             (unsigned long long)r.spentMicro, r.frozen ? 1 : 0, (unsigned)r.noticesSent,
             r.warned ? 1 : 0);
    s += buf;
  }
  return s;
}

std::string serializeSpendFigures(const DaySpend& d, const MonthSpend& m) {
  std::string s;
  char buf[96];
  // Nothing set: the earlier file byte for byte. The sixth field is the spend made while the clock was unset (it
  // survives a restart before the clock is set, so the day it lands on still counts it).
  if (d.capMicro || d.capTold || m.warnMicro || m.warnTold || d.undatedMicro) {
    snprintf(buf, sizeof(buf), ";f|%llu|%u|%llu|%lu|%u|%llu", (unsigned long long)d.capMicro, (unsigned)d.capTold,
             (unsigned long long)m.warnMicro, (unsigned long)m.warnMonth, (unsigned)m.warnTold,
             (unsigned long long)d.undatedMicro);
    s += buf;
  }
  return s;
}

namespace {
// The '|'-separated fields of one group (no empty-field rejection: a missing tail is "").
std::vector<std::string> splitFields(const std::string& g) {
  std::vector<std::string> out;
  size_t start = 0;
  for (;;) {
    const size_t bar = g.find('|', start);
    out.push_back(g.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
    if (bar == std::string::npos) break;
    start = bar + 1;
  }
  return out;
}

// A whole unsigned decimal; false on anything else (an empty field reads 0).
bool parseU64(const std::string& f, uint64_t& out) {
  out = 0;
  for (char ch : f) {
    if (ch < '0' || ch > '9') return false;
    const uint64_t d = (uint64_t)(ch - '0');
    if (out > (UINT64_MAX - d) / 10) return false;
    out = out * 10 + d;
  }
  return true;
}

bool validProvider(const std::string& s) {
  if (s.empty() || s.size() >= sizeof(ProviderCaps::Row().provider)) return false;
  for (char ch : s)
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return false;
  return true;
}

// False for a day tail that is there but damaged (the day keeps its defaults).
bool parseDay(const std::vector<std::string>& main, DaySpend& d) {
  uint64_t v[4] = {0, 0, 0, 0};
  for (int i = 0; i < 4; ++i)
    if ((size_t)(9 + i) < main.size() && !parseU64(main[9 + i], v[i])) return false;   // a bad tail: defaults
  d.thresholdMicro = v[0] > SpendCeiling::kMaxLimitMicro ? SpendCeiling::kMaxLimitMicro : v[0];
  d.dayKey = (uint32_t)v[1];
  d.spentMicro = v[2];
  d.told = (uint8_t)(v[3] & 0x07);
  return true;
}

// Lane E2-SPD1: `n` '|'-separated whole decimals after `at` (a group's tag), the group's end next (';', a line end or
// the end); false for anything else (the group is skipped).
bool groupNumbers(const char* at, uint64_t* v, int n) {
  for (int i = 0; i < n; ++i) {
    if (*at++ != '|' || *at < '0' || *at > '9') return false;
    v[i] = 0;
    for (; *at >= '0' && *at <= '9'; ++at) {
      if (v[i] > (UINT64_MAX - 9) / 10) return false;
      v[i] = v[i] * 10 + (uint64_t)(*at - '0');
    }
  }
  return *at == ';' || *at == '\n' || *at == '\r' || *at == '\0';
}

void parseRow(const std::string& g, ProviderCaps& p) {
  const std::vector<std::string> f = splitFields(g);
  if (f.size() < 7 || f[0] != "p" || !validProvider(f[1]) || p.n >= ProviderCaps::kMaxRows) return;
  if (p.find(f[1].c_str()) >= 0) return;   // one row per provider
  uint64_t v[5];
  for (int i = 0; i < 5; ++i)
    if (!parseU64(f[2 + i], v[i])) return;
  ProviderCaps::Row& r = p.rows[p.n++];
  r = ProviderCaps::Row();
  std::strncpy(r.provider, f[1].c_str(), sizeof(r.provider) - 1);
  r.periodKey = (uint32_t)v[0];
  r.spentMicro = v[1];
  r.frozen = v[2] != 0;   // re-decided against the cap once the cap table is known
  r.noticesSent = (uint8_t)(v[3] & 0x07);
  r.warned = v[4] != 0;
}
}  // namespace

bool deserializeCeilingFile(const std::string& text, SpendCeiling& c, DaySpend& d, ProviderCaps& p,
                            bool* earlier) {
  d = DaySpend();
  p = ProviderCaps();
  if (earlier) *earlier = false;
  if (!c.deserialize(text)) return false;
  std::string body = text;
  while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) body.pop_back();
  std::vector<std::string> groups;
  size_t start = 0;
  for (;;) {
    const size_t semi = body.find(';', start);
    groups.push_back(body.substr(start, semi == std::string::npos ? std::string::npos : semi - start));
    if (semi == std::string::npos) break;
    start = semi + 1;
  }
  if (groups.size() >= 2) {
    const std::vector<std::string> main = splitFields(groups[1]);
    if (earlier) *earlier = main.size() <= 9;
#if NIMBUS_SPEND_FIGURES
    // Lane E2-SPD1: a damaged day tail is a torn line: the file is recounted (today's count from the ledger), never
    // read as a day of zero under a daily cap.
    if (!parseDay(main, d)) return false;
#else
    parseDay(main, d);
#endif
  }
  for (size_t i = 2; i < groups.size(); ++i) parseRow(groups[i], p);
  return true;
}

void deserializeSpendFigures(const std::string& text, DaySpend& d, MonthSpend& m) {
  m = MonthSpend();
  d.capMicro = 0;
  d.capTold = 0;
  d.undatedMicro = 0;
  for (const char* g = std::strchr(text.c_str(), ';'); g; g = std::strchr(g + 1, ';')) {
    uint64_t v[6] = {};
    // A bad figures group: no cap, the built-in warning. A group of five (written before the sixth field) owes none.
    if (g[1] == 'f' && (groupNumbers(g + 2, v, 6) || groupNumbers(g + 2, v, 5))) {
      d.capMicro = v[0] > SpendCeiling::kMaxLimitMicro ? SpendCeiling::kMaxLimitMicro : v[0];
      d.capTold = (uint8_t)(v[1] & 0x07);
      m.warnMicro = v[2] > SpendCeiling::kMaxLimitMicro ? SpendCeiling::kMaxLimitMicro : v[2];
      m.warnMonth = (uint32_t)v[3];
      m.warnTold = (uint8_t)(v[4] & 0x07);
      d.undatedMicro = v[5] > d.spentMicro ? d.spentMicro : v[5];   // never more than the day's count it is part of
    }
  }
}

// ---- copy ------------------------------------------------------------------------

std::string providerName(const std::string& slug) {
  const ProviderSlot* s = findProviderSlot(slug.c_str());
  if (s) return s->label;
  if (slug == "custom") return "your custom endpoint";
  if (slug == "tavily") return "Tavily";
  return slug;
}

std::string capResetText(uint32_t periodKey, uint8_t resetDay) {
  static const char* kMonths[] = {"January", "February", "March",     "April",
                                  "May",     "June",     "July",      "August",
                                  "September", "October", "November", "December"};
  if (periodKey == 0) return std::string();
  const uint32_t next = periodKey + 1;   // months since year 0
  return std::to_string(resetDay ? resetDay : 1) + " " + kMonths[next % 12];
}

// The provider's name in brackets or in a list: "Custom endpoint", as every other line of engine 2 writes it (lane E2-FIX650,
// 116); never "your custom endpoint".
std::string spendNoun(const std::string& slug) {
#if NIMBUS_SPEND_FIGURES
  if (slug == "custom") return "Custom endpoint";
#endif
  const std::string n = providerName(slug);
  return n.rfind("your ", 0) == 0 ? n.substr(5) : n;
}

// The owner's copy pass of 15 Dec 2026 (lane E2-COPYA): the notices say what stopped for the person, the date it
// starts again, and the one way to change it, with the /budget command filled with real values (lane BUD: a paused
// device away from its web page is never stuck).
namespace {
std::string servicePhrase(const std::string& slug) { return "your AI service (" + spendNoun(slug) + ")"; }
#if NIMBUS_SPEND_FIGURES
// Lane E2-FIX650 (116): Tavily serves the web search alone; its limit stops that and no answer.
bool searchOnly(const std::string& slug) { return slug == "tavily"; }
#endif
}  // namespace

std::string providerFreezeText(const CapFacts& f) {
  std::string s = "Replies, voice, photos and memory through " + servicePhrase(f.provider) +
                  " are paused: this month's spending reached the " + formatUsd(f.capMicro) +
#if NIMBUS_SPEND_FIGURES
                  " limit you set." + (f.othersAnswer ? " The other AI services keep working." : kNoOtherAnswers);
  if (s.back() == ' ') s.pop_back();   // the card's words end with one
  if (searchOnly(f.provider))
    s = "Web search through " + spendNoun(f.provider) + " is paused: this month's spending reached the " +
        formatUsd(f.capMicro) + " limit you set.";
#else
                  " limit you set. The other AI services keep working.";
#endif
  const std::string d = capResetText(f.periodKey, f.resetDay);
  s += d.empty() ? " It starts again next month." : " It starts again on " + d + ".";
  // The command filled with this service's own name and the next step up (E2-COPYB's shared liftSentence), else the
  // web page.
  const std::string lift = liftSentence(f.provider, "its monthly limit", f.capMicro, f.spentMicro);
  return s + (lift.empty() ? placed(" To raise it now, use the device's web page under Assistant > Usage.") : lift);
}

std::string providerWarnText(const CapFacts& f) {
#if NIMBUS_SPEND_FIGURES
  if (searchOnly(f.provider))
    return "Heads-up: about " + formatUsd(f.spentMicro) + " spent on web search through " + spendNoun(f.provider) +
           " this month, " + std::to_string(ProviderCaps::kWarnPercent) + "% of the " + formatUsd(f.capMicro) +
           placed(" limit you set. At the limit, it pauses until next month. Change it on the device's web page under "
                  "Assistant > Usage.");
#endif
  return "Heads-up: about " + formatUsd(f.spentMicro) + " spent on " + servicePhrase(f.provider) + " this month, " +
         std::to_string(ProviderCaps::kWarnPercent) + "% of the " + formatUsd(f.capMicro) +
         placed(" limit you set. At the limit, replies through it pause until next month. Change it on the device's web page "
                "under Assistant > Usage.");
}

std::string dailyWarnText(uint64_t spentMicro, uint64_t thresholdMicro) {
  return "Heads-up: about " + formatUsd(spentMicro) + " spent on AI today, more than your " + formatUsd(thresholdMicro) +
         placed(" daily alert. Nothing has been stopped. To change the alert, go to Assistant > Usage on the device's web page.");
}

std::string capsMigrationText(const std::vector<CapRule>& rules, bool overallActive,
                              uint64_t overallLimitMicro) {
  std::string caps;
  for (const CapRule& c : rules) {
    if (!c.capMicro) continue;
    if (!caps.empty()) caps += ", ";
    caps += spendNoun(c.provider) + " " + formatUsd(c.capMicro);
  }
  std::string s = "New: the monthly limits you set for each AI service now apply (" + caps +
                  "). When one is reached, the assistant stops using that service and the others keep working.";
  s += overallActive ? " An overall monthly limit of " + formatUsd(overallLimitMicro) + " also applies."
                     : std::string(" No overall monthly limit applies.");
  return s + placed(" Change them on the device's web page under Assistant > Usage.");
}

}  // namespace orch
}  // namespace nimbus
