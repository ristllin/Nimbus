#include "nimbus/orch/spend_guard.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "nimbus/orch/caps.h"            // kLoopMaxCount
#include "nimbus/orch/provider_caps.h"   // kSpendFigures (lane E2-SPD1)
#include "nimbus/orch/connectors_wire.h"   // urlRoutableToProviderHead - the one private-host rule
#include "nimbus/orch/seam_meter.h"        // kEstimateCharsPerToken, kImageEstimateChars
#include "nimbus/orch/place_text.h"   // placed (E2-FIX650, 52)

namespace nimbus {
namespace orch {

namespace {

// The host the custom adapter dials from a base URL, read the way it reads it (custom.cpp
// parseBase: "http(s)://host[:port][/path]", "host", "host:port"), or "" when the base is
// anything this simple shape does not cover: userinfo, a query or fragment marker, an IPv6
// literal, a second ':' or a non-numeric port. "" is never local (lane QW4 review: a base
// the classifier and the dialer read differently, "http://a.com:80@192.168.1.5", must
// price as the public host the adapter dials).
std::string dialedHost(const std::string& base) {
  if (base.find_first_of("@?#[] \t\r\n\\") != std::string::npos) return std::string();
  std::string rest = base;
  const size_t sch = rest.find("://");
  if (sch != std::string::npos) {
    const std::string scheme = rest.substr(0, sch);
    if (scheme != "http" && scheme != "https") return std::string();
    rest = rest.substr(sch + 3);
  }
  rest = rest.substr(0, rest.find('/'));
  const size_t colon = rest.find(':');
  if (colon == std::string::npos) return rest;
  const std::string port = rest.substr(colon + 1);
  if (port.empty() || port.find_first_not_of("0123456789") != std::string::npos) return std::string();
  return rest.substr(0, colon);
}

}  // namespace

bool customEndpointIsLocal(const std::string& baseUrl) {
  const std::string host = dialedHost(baseUrl);
  // The one private-host rule (loopback, private and link-local addresses in any IPv4
  // spelling, localhost, .local): a host a provider's cloud could not dial.
  return !host.empty() && !urlRoutableToProviderHead("http://" + host);
}

bool customEndpointIsFree(const std::string& baseUrl, bool hasKey) {
  return !hasKey && customEndpointIsLocal(baseUrl);
}

std::string frozenReplyText(const CeilingFacts& f) {
#if NIMBUS_SPEND_FIGURES
  if (f.dayStop) return dayStopLine();   // the one sentence of a stop by the daily cap
#endif
  const std::string d = resetDateText(f.monthKey);
  // Lane E2-COPYB (the owner's copy pass of 15 Dec 2026).
  return "Not answered: your " + formatUsd(f.limitMicro) +
         placed(" limit for everything is reached for this month. Raise it on the device's web page under Assistant > Usage, "
                "or replies start again ") +
         (d.empty() ? std::string(placed("once the device has set its clock and the month changes.")) : "on " + d + ".");
}

std::string frozenReplyTextOther() {
  return placed("The assistant is paused for now. Ask the device's owner, or try again later.");
}
std::string helperNotStartedTextOther() {
  return placed("Couldn't start that helper right now. Ask the device's owner, or try again later.");
}
std::string helperStoppedTextOther() {
  return placed("A helper was stopped before it finished, so its result won't arrive. Ask the device's owner, or try again later.");
}

bool FrozenReplyThrottle::allow(const std::string& chat, bool owner, uint32_t episode, uint32_t nowMs) {
  uint32_t h = 2166136261u;
  for (unsigned char ch : chat) h = (h ^ ch) * 16777619u;
  Slot* slot = nullptr;
  Slot* oldest = &slots_[0];
  for (Slot& s : slots_) {
    if (s.used && s.chat == h) slot = &s;
    if (!s.used || (oldest->used && (uint32_t)(nowMs - s.atMs) > (uint32_t)(nowMs - oldest->atMs))) oldest = &s;
  }
  if (slot) {
    const bool newFreeze = slot->episode != episode;
    if (!newFreeze && (!owner || (uint32_t)(nowMs - slot->atMs) < kFrozenReplyEveryMs)) return false;
  } else {
    slot = oldest;
  }
  *slot = Slot{h, episode, nowMs, true};
  return true;
}

namespace {
// Days since 1970-01-01 of a civil date (Howard Hinnant's days_from_civil).
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}
}  // namespace

bool parseHttpDate(const char* s, int64_t& epoch) {
  static const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char wd[4] = {}, mon[4] = {};
  int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
  if (!s || std::sscanf(s, "%3s, %d %3s %d %d:%d:%d", wd, &d, mon, &y, &hh, &mm, &ss) != 7) return false;
  unsigned m = 0;
  for (unsigned i = 0; i < 12; ++i)
    if (std::strcmp(mon, kMonths[i]) == 0) m = i + 1;
  if (!m || d < 1 || d > 31 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) return false;
  epoch = daysFromCivil(y, m, (unsigned)d) * 86400 + hh * 3600 + mm * 60 + ss;
  return epoch >= (int64_t)kCeilingClockValid;
}

namespace {
std::mutex& serverClockMx() {
  static std::mutex mx;
  return mx;
}
}  // namespace

// Re-anchored on every sample (so the uptime counted on top stays short, never near its
// 49-day wrap): at the sample, or at the time already known when that is later (never
// back). A sample past kServerDateMax, or a jump of more than kServerDateMaxJumpS, is
// refused.
void ServerClock::note(int64_t epoch, uint32_t nowMs) {
  if (epoch < (int64_t)kCeilingClockValid || epoch > kServerDateMax) return;
  std::lock_guard<std::mutex> lk(serverClockMx());
  if (date_ > 0) {
    const int64_t known = date_ + (int64_t)((uint32_t)(nowMs - atMs_) / 1000);
    if (epoch > known + kServerDateMaxJumpS) return;
    epoch = epoch > known ? epoch : known;
  }
  date_ = epoch;
  atMs_ = nowMs;
}

int64_t ServerClock::epoch(int64_t systemNow, uint32_t nowMs) const {
  if (systemNow >= (int64_t)kCeilingClockValid) return systemNow;
  std::lock_guard<std::mutex> lk(serverClockMx());
  if (date_ <= 0) return systemNow;
  return date_ + (int64_t)((uint32_t)(nowMs - atMs_) / 1000);
}

ServerClock& serverClock() {
  static ServerClock c;
  return c;
}

void noteServerDate(int64_t epoch, uint32_t nowMs) { serverClock().note(epoch, nowMs); }

bool trustedDateHost(const std::string& host) {
  static const char* const kHosts[] = {"openai.com", "anthropic.com", "mistral.ai", "z.ai",
                                       "bigmodel.cn", "cumulo-nimbus.ai", "telegram.org"};
  for (const char* d : kHosts) {
    const std::string dom(d);
    if (host == dom) return true;
    if (host.size() > dom.size() && host.compare(host.size() - dom.size(), dom.size(), dom) == 0 &&
        host[host.size() - dom.size() - 1] == '.')
      return true;
  }
  return false;
}

void noteHttpDateHeader(const char* value, uint32_t nowMs) {
  while (value && *value == ' ') ++value;
  int64_t e = 0;
  if (parseHttpDate(value, e)) noteServerDate(e, nowMs);
}

bool frozenReplyDue(bool telegramChat, bool frozen, bool answered) {
  return telegramChat && frozen && !answered;
}

bool reconcileProvisional(SpendCeiling& c, uint32_t month, bool seedOwed,
                          uint64_t ledgerMonthToDateMicro, uint64_t provisionalMicro) {
  if (month == 0) return false;
  const bool newMonth = c.monthKey != 0 && month > c.monthKey;   // a count from an earlier month
  bool changed = c.roll(month);
  if (newMonth && provisionalMicro) changed = c.add(provisionalMicro, month) || changed;
  if (seedOwed) changed = c.add(ledgerMonthToDateMicro, month) || changed;
  return changed;
}

std::string ClockDebt::serialize() const {
  if (!seed && !provisional) return std::string();
  return std::to_string((unsigned)seed) + "|" + std::to_string((unsigned long long)provisional);
}

bool ClockDebt::deserialize(const std::string& text) {
  *this = ClockDebt();
  const size_t bar = text.find('|');
  const std::string s = text.substr(0, bar), p = bar == std::string::npos ? "" : text.substr(bar + 1);
  const bool sOk = s.size() == 1 && s[0] >= '0' && s[0] <= '2';
  const bool pOk = p.find_first_not_of("0123456789") == std::string::npos && p.size() <= 19;
  if (!sOk || !pOk) {
    seed = 1;   // unreadable: owe the seed (fail-closed)
    return false;
  }
  seed = (uint8_t)(s[0] - '0');
  provisional = p.empty() ? 0 : std::strtoull(p.c_str(), nullptr, 10);
  return true;
}

void ClockDebt::noteCommit(uint64_t micro, bool clock) {
  if (!clock) provisional = addSatMicro(provisional, micro);
}

ClockDebt::Settled ClockDebt::settle(SpendCeiling& c, uint32_t month, uint64_t ledgerMonthToDateMicro, bool prices) {
  Settled out;
  if (month == 0) return out;
  out.changed = reconcileProvisional(c, month, seed != 0, ledgerMonthToDateMicro, provisional);
  provisional = 0;
  if (seed) {
    out.seeded = true;
    out.migration = seed == 2;
    out.changed = true;
  } else if (floor && prices) {
    out.changed = floorFromLedger(c, month, ledgerMonthToDateMicro) || out.changed;
  }
  floor = floor && !seed && !prices;
  seed = 0;
  return out;
}

bool floorFromLedger(SpendCeiling& c, uint32_t month, uint64_t ledgerMonthToDateMicro) {
  if (month == 0 || c.monthKey != month || ledgerMonthToDateMicro <= c.spentMicro) return false;
  return c.add(ledgerMonthToDateMicro - c.spentMicro, month);
}

bool verifyProbeAllowed(bool ownerAsked, bool frozen, bool parkOpen) {
  return ownerAsked || (!frozen && parkOpen);
}

std::string httpBodyOf(const std::string& raw) {
  const size_t at = raw.find("\r\n\r\n");
  return at == std::string::npos ? std::string() : raw.substr(at + 4);
}

std::string helpersStoppedText(const std::vector<std::string>& labels, bool ceiling,
                               const std::vector<std::string>& providers) {
  if (labels.empty()) return std::string();
  std::string list;
  for (size_t i = 0; i < labels.size(); ++i)
    list += std::string(i == 0 ? "" : (i + 1 == labels.size() ? " and " : ", ")) + "\"" + labels[i] + "\"";
  std::string why = "your limit for everything";
#if NIMBUS_SPEND_FIGURES
  if (ceiling && spendStop() == SpendStop::Day) why = "your daily cap";   // lane E2-SPD1: the rule that stopped
#endif
  if (!ceiling) {
    std::string names;
    for (size_t i = 0; i < providers.size(); ++i)
      names += (i == 0 ? "" : (i + 1 == providers.size() ? " and " : ", ")) + providers[i];
    why = (providers.size() == 1 ? "the limit for " : "the limits for ") + names;
  }
  const bool one = labels.size() == 1;
  return "Your spending limit is reached (" + why + "), so the assistant stopped " + list + " and " +
         (one ? "its result won't" : "their results won't") +
         " arrive. Ask again after raising the limit if you still need it.";
}

bool sentWithoutAnswer(int status, const std::string& transportError) {
  if (transportError.empty() || (status != 0 && (status < 200 || status >= 300))) return false;
  // The request went out and no status line came back (the deadline, a peer close), or
  // an answer began and was cut (headers, or a body that did not parse whole or was too
  // large to hold). A refused request (4xx, 5xx) bills nothing and is not counted.
  static const char* const kSent[] = {"no response", "response headers cut short", "response parse failed",
                                      "IncompleteInput", "NoMemory", "too large"};
  for (const char* k : kSent)
    if (transportError.find(k) != std::string::npos) return true;
  return false;
}

TokenUsage unansweredEstimate(const UnansweredRequest& r) {
  TokenUsage u = sentRequestEstimate(r.bodyChars, r.images);
  if (r.startsRun && u.promptTokens < kSessionInputEstimateTokens) u.promptTokens = kSessionInputEstimateTokens;
  uint64_t out = (uint64_t)r.heldMs * kEstimateOutputTokensPerSec / 1000;
  if (r.outputCap && out > r.outputCap) out = r.outputCap;
  u.completionTokens = out > UINT32_MAX ? UINT32_MAX : (uint32_t)out;
  return u;
}

uint32_t bodyOutputCap(const std::string& body) {
  for (const char* key : {"\"max_output_tokens\":", "\"max_completion_tokens\":", "\"max_tokens\":"}) {
    const size_t at = body.find(key);
    if (at == std::string::npos) continue;
    size_t i = at + std::strlen(key);
    while (i < body.size() && body[i] == ' ') ++i;
    uint64_t v = 0;
    for (; i < body.size() && body[i] >= '0' && body[i] <= '9' && v <= UINT32_MAX; ++i) v = v * 10 + (uint64_t)(body[i] - '0');
    if (v) return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
  }
  return 0;
}

bool bodyStartsRun(const std::string& path, const std::string& body) {
  if (path.find("/v1/responses") != std::string::npos && body.find("\"background\":true") != std::string::npos)
    return true;
  return path.size() >= 17 && path.compare(path.size() - 17, 17, "/v1/conversations") == 0;
}

TokenUsage sentRequestEstimate(size_t bodyChars, size_t images) {
  TokenUsage u;
  const uint64_t chars = (uint64_t)bodyChars + (uint64_t)images * kImageEstimateChars;
  const uint64_t tokens = (chars + kEstimateCharsPerToken - 1) / kEstimateCharsPerToken;
  u.promptTokens = tokens > UINT32_MAX ? UINT32_MAX : (uint32_t)tokens;
  u.completionTokens = 0;
  u.responses = 1;
  return u;
}

// ---- breakers (lane RB-X3) ----------------------------------------------------------------------
uint64_t blendedTurnMicro(uint64_t warmRequestMicro, uint64_t coldRequestMicro) {
  // One first request (cold at the measured share, warm otherwise) and the rest of the turn's
  // requests warm.
  const uint64_t first = (coldRequestMicro * kColdTurnPermille + warmRequestMicro * (1000 - kColdTurnPermille)) / 1000;
  const uint64_t rest = warmRequestMicro * (kRequestsPerTurnMilli - 1000) / 1000;
  return first + rest;
}

uint64_t spendRateCapMicro(uint64_t monthlyCeilingMicro, uint64_t blendedTurnMicro) {
  const uint64_t share = monthlyCeilingMicro / 1000 * kSpendRateCeilingPermille;
  return std::max<uint64_t>({kSpendRateFloorMicro, share, (uint64_t)kSpendRateTurns * blendedTurnMicro});
}

const char* breakerTripSlug(BreakerTrip t) {
  switch (t) {
    case BreakerTrip::TurnRate: return "turn-rate";
    case BreakerTrip::SpendRate: return "spend-rate";
    case BreakerTrip::None: break;
  }
  return "none";
}

// Follow-ups held through a pause wait in the schedule's table (kLoopMaxCount entries at most) and are fired one a
// tick once it ends: all of them on top of what a release leaves in the window stay under the limit.
static_assert(kTurnRateReleaseTurns + kLoopMaxCount < kTurnRateMaxTurns, "the held follow-ups would pause the chat again");

BreakerTrip ChatBreaker::why(uint32_t atMs) const {
  const bool holds = why_ == BreakerTrip::SpendRate  ? windowSpendMicro(atMs) > cap_ / 2
                     : why_ == BreakerTrip::TurnRate ? windowTurns(atMs) > kTurnRateReleaseTurns
                                                     : false;
  return holds ? why_ : BreakerTrip::None;
}

uint32_t ChatBreaker::minutesLeft(uint32_t nowMs) const {
  uint32_t m = 0;
  while (why(nowMs + m * 60000u) != BreakerTrip::None) ++m;   // at 60 minutes both windows are empty
  return m;
}

void ChatBreaker::settle(uint32_t nowMs) {
  why_ = why(nowMs);
  for (Bucket& b : spend_)
    if ((uint32_t)(nowMs - b.atMs) >= kSpendRateWindowMs) b = Bucket{};
  if (!windowTurns(nowMs)) nStarts_ = next_ = 0;
}

BreakerVerdict ChatBreaker::admit(bool person, uint32_t nowMs) {
  BreakerVerdict v;
  settle(nowMs);
  if (person) return v;   // an owner's own messages never pause his chat (ruling 84 item 10)
  if (why_ == BreakerTrip::None) {
    why_ = windowSpendMicro(nowMs) > cap_                ? BreakerTrip::SpendRate
           : windowTurns(nowMs) >= kTurnRateMaxTurns ? BreakerTrip::TurnRate
                                                     : BreakerTrip::None;
    lineSent_ = false;
    if (why_ == BreakerTrip::SpendRate) passed_ = cap_;
  }
  v.why = why_;
  v.run = why_ == BreakerTrip::None;
  v.lineDue = !v.run && !lineSent_;
  if (!v.run) return v;
  starts_[next_] = nowMs;
  next_ = (uint8_t)((next_ + 1) % kTurnRateMaxTurns);
  if (nStarts_ < kTurnRateMaxTurns) ++nStarts_;
  return v;
}

void ChatBreaker::spent(bool person, uint64_t micro, uint32_t nowMs) {
  if (person || !micro) return;
  settle(nowMs);
  if (!spend_[cur_].micro || (uint32_t)(nowMs - spend_[cur_].atMs) >= 60000u) {
    cur_ = (uint8_t)((cur_ + 1) % kBuckets);   // the oldest, never one still in the hour (also where the clock wraps)
    spend_[cur_] = Bucket{nowMs, 0};
  }
  spend_[cur_].micro = addSatMicro(spend_[cur_].micro, micro);
}

uint64_t ChatBreaker::windowSpendMicro(uint32_t nowMs) const {
  uint64_t sum = 0;
  for (const Bucket& b : spend_)
    if (b.micro && (uint32_t)(nowMs - b.atMs) < kSpendRateWindowMs) sum = addSatMicro(sum, b.micro);
  return sum;
}

uint8_t ChatBreaker::windowTurns(uint32_t nowMs) const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < nStarts_; ++i)
    if ((uint32_t)(nowMs - starts_[i]) < kTurnRateWindowMs) ++n;
  return n;
}

std::string breakerPausedText(BreakerTrip why, uint64_t capMicro, uint32_t minutes) {
  char span[24] = "a minute", what[96] = "it did too much here on its own within an hour", line[320];
  if (minutes > 1) std::snprintf(span, sizeof span, "%u minutes", (unsigned)minutes);
  if (why == BreakerTrip::TurnRate)
    std::snprintf(what, sizeof what, "it started %u times here on its own within 10 minutes", (unsigned)kTurnRateMaxTurns);
  else if (capMicro)
    std::snprintf(what, sizeof what, "what it did here on its own cost more than %s within an hour", formatUsd(capMicro).c_str());
  std::snprintf(line, sizeof line,
                "The assistant's follow-ups in this chat are paused for about %s: %s. Until they start again, reminders "
                "arrive as plain text and helpers' results without a summary.",
                span, what);
  return line;
}

}  // namespace orch
}  // namespace nimbus
