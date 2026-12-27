#include "nimbus/orch/cache_tips.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nimbus/orch/budget_governor.h"   // usdText
#include "nimbus/orch/usage_ledger.h"      // costMicro: saturating
#include "nimbus/orch/spend_ceiling.h"     // kCeilingClockValid

namespace nimbus {
namespace orch {
namespace cachetips {

namespace {

constexpr char kMagic[4] = {'N', 'C', 'U', '2'};
constexpr size_t kRecBytes = 20;
constexpr uint32_t kHourBit = 0x80000000u, kCountBit = 0x40000000u, kFlags = kHourBit | kCountBit;
constexpr uint32_t kNoGap = 0xFFFFFFFFu;
constexpr uint64_t kMonthS = 30ull * 86400;

uint64_t addSat(uint64_t a, uint64_t b) { return a + b < a ? UINT64_MAX : a + b; }

// The same chat's and head model's request before recs[i] (any kind), or -1.
__attribute__((noinline)) long prevOf(const std::vector<Rec>& recs, size_t i) {
  for (size_t j = i; j-- > 0;)
    if (recs[j].chat == recs[i].chat && recs[j].model == recs[i].model) return (long)j;
  return -1;
}

// The gap before recs[i] from the end of request j (kNoGap: none, or a clock that went back).
__attribute__((noinline)) uint32_t gapFrom(const std::vector<Rec>& recs, size_t i, long j) {
  if (j < 0) return kNoGap;
  const uint64_t end = (uint64_t)recs[(size_t)j].start + recs[(size_t)j].dur;
  return recs[i].start < end ? kNoGap : recs[i].start - (uint32_t)end;
}

// The prefix up to a turn's stable mark: all of it but its own new blocks, known from a warm read (what it wrote past
// the read); otherwise the whole prefix stands (its own blocks are charged with the rest).
uint32_t stableOf(const Rec& r, uint32_t gap) { return gap <= kWarmS && r.read ? r.read : r.prefix; }

// Tokens by how each lifetime bills them (summed over the window, priced once: costMicro saturates), the gaps of each
// band (a cold one at most a day), the span and the days.
struct Sums {
  uint64_t read5 = 0, write5 = 0, read60 = 0, write60 = 0, moving = 0, gapMid = 0, gapCold = 0;
  uint32_t first = UINT32_MAX, last = 0, days = 0;   // days: a bit per local day back from today with a counted turn
};

void tokensOf(const std::vector<Rec>& recs, size_t i, long j, uint32_t gap, Sums& s) {
  const Rec& r = recs[i];
  const uint32_t body = stableOf(r, gap);
  s.moving += r.prefix - body;   // the moving mark: 5 minutes under both
  if (gap <= kWarmS) {
    s.read5 += body;
    s.read60 += body;
    return;
  }
  s.write5 += body;
  uint32_t kept = 0;   // the prefix up to the previous turn's stable mark, alive under 1 hour
  if (gap <= kHourWarmS && j >= 0)
    kept = std::min(stableOf(recs[(size_t)j], gapFrom(recs, (size_t)j, prevOf(recs, (size_t)j))), body);
  s.read60 += kept;
  s.write60 += body - kept;
}

void collect(const std::vector<Rec>& recs, const Check& c, Finding& f, Sums& s) {
  const uint64_t from = c.now > (uint64_t)kWindowDays * 86400 ? c.now - (uint64_t)kWindowDays * 86400 : 0;
  const uint32_t shift = (uint32_t)(c.offsetMin * 60), today = ((uint32_t)c.now + shift) / 86400;
  for (size_t i = 0; i < recs.size(); i++) {
    const Rec& r = recs[i];
    if (!r.counted || r.model != c.model || r.start < from || r.start > c.now) continue;
    const long j = prevOf(recs, i);
    const uint32_t gap = gapFrom(recs, i, j);
    // Read almost nothing on a gap warm under the lifetime it ran, no setting change since the chat's previous
    // request: its prefix was rewritten for another reason (a compaction). Left out.
    if (gap <= (r.hour ? kHourWarmS : kWarmS) && (uint64_t)r.read * 10 < r.prefix && recs[(size_t)j].hour == r.hour)
      continue;
    tokensOf(recs, i, j, gap, s);
    s.first = std::min(s.first, r.start);
    s.last = std::max(s.last, r.start);
    (gap > kHourWarmS ? s.gapCold : s.gapMid) += gap > kWarmS ? std::min<uint32_t>(gap, 86400) : 0;
    s.days |= 1u << std::min<uint32_t>(31, today - (r.start + shift) / 86400);
    f.turns++;
    f.mid += gap > kWarmS && gap <= kHourWarmS;
    f.cold += gap > kHourWarmS;
  }
}

// Micro-USD a month of what the window billed: three saturating costs, extrapolated by `per` seconds.
uint64_t monthOf(uint64_t a, uint64_t b, uint64_t c, uint64_t per) {
  const uint64_t sum = addSat(addSat(a, b), c);
  return sum > UINT64_MAX / kMonthS ? UINT64_MAX : sum * kMonthS / per;
}

}  // namespace

uint32_t hash32(const char* s, uint32_t h) {
  while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
  return h;
}

uint16_t modelTag(const char* provider, const char* model) {
  const uint32_t h = hash32(model, hash32("/", hash32(provider)));
  return (uint16_t)(h ^ (h >> 16));
}

bool makeRec(const TurnOf& t, Rec& out) {
  if (!t.anthropicWire || !t.answered || t.switched || t.start < (uint64_t)kCeilingClockValid || t.start > UINT32_MAX)
    return false;
  out.start = (uint32_t)t.start;
  out.prefix = t.firstPrefix & ~kFlags;
  out.read = std::min(t.firstRead, out.prefix);
  out.dur = (uint16_t)std::min<uint32_t>(t.durS, 0xFFFF);
  out.chat = t.chat;
  out.model = t.model;
  out.hour = t.firstHour;
  out.counted = t.person && out.prefix;
  return true;
}

void Ring::add(const Rec& r) {
  if (!r.counted) {   // only the chat's newest touch matters for the next counted turn's gap
    for (size_t j = recs.size(); j-- > 0;) {
      if (recs[j].chat != r.chat || recs[j].model != r.model) continue;
      if (!recs[j].counted) recs.erase(recs.begin() + (long)j);
      break;
    }
  }
  if (recs.size() >= kRecords) recs.erase(recs.begin());   // one at a time: never more than kRecords
  recs.push_back(r);
}

std::string Ring::file() const {
  std::string s(kMagic, 4);
  for (const Rec& r : recs) {
    const uint32_t w[5] = {r.start, r.prefix, (r.read & ~kFlags) | (r.hour ? kHourBit : 0) | (r.counted ? kCountBit : 0),
                           r.chat, (uint32_t)r.dur | (uint32_t)r.model << 16};
    s.append((const char*)w, sizeof w);   // the device's own byte order (the file never leaves it)
  }
  return s;
}

bool Ring::load(const char* f, size_t size) {
  recs.clear();
  const size_t n = size < 4 ? 0 : (size - 4) / kRecBytes;
  if (size < 4 || std::memcmp(f, kMagic, 4) || size != 4 + n * kRecBytes || n > kRecords) return false;
  for (size_t i = 0; i < n; i++) {
    uint32_t w[5];
    std::memcpy(w, f + 4 + i * kRecBytes, sizeof w);
    Rec r;
    r.start = w[0];
    r.prefix = w[1];
    r.read = w[2] & ~kFlags;
    r.hour = w[2] & kHourBit;
    r.counted = w[2] & kCountBit;
    r.chat = w[3];
    r.dur = (uint16_t)w[4];
    r.model = (uint16_t)(w[4] >> 16);
    if (r.start < (uint64_t)kCeilingClockValid || r.read > r.prefix || r.prefix & kFlags) {   // not ours
      recs.clear();
      return false;
    }
    recs.push_back(r);
  }
  return true;
}

uint16_t tipFor(const Finding& f, uint16_t inForce, const EffRate& price) {
  if (!f.enough || !price.cacheR || !price.cacheW || !price.cacheW1h) return 0;   // no cache price: nothing to say
  const bool hourNow = inForce == 60;
  const uint64_t cur = hourNow ? f.month60 : f.month5, other = hourNow ? f.month5 : f.month60;
  if (other >= cur) return 0;
  // At least kMinSavePercent (10) of cur: save x 10 >= cur, with no product that can wrap.
  const uint64_t save = cur - other;
  static_assert(kMinSavePercent == 10, "the check below is for a tenth");
  const bool tenth = save > UINT64_MAX / 10 || save * 10 >= cur;
  return save >= kMinSaveMicro && tenth ? (hourNow ? 5 : 60) : 0;
}

Finding analyze(const std::vector<Rec>& recs, const Check& c, const EffRate& price) {
  Finding f;
  Sums s;
  collect(recs, c, f, s);
  if (!f.turns) return f;
  const uint32_t span = s.last - s.first;
  f.days = (uint16_t)((span + 86399u) / 86400u);
  // Extrapolated by the span the counted turns cover (at least a day: a status figure, never a tip below kMinSpanS).
  const uint64_t per = std::max<uint32_t>(span, 86400), moving = costMicro(s.moving, price.cacheW);
  f.month5 = monthOf(costMicro(s.read5, price.cacheR), costMicro(s.write5, price.cacheW), moving, per);
  f.month60 = monthOf(costMicro(s.read60, price.cacheR), costMicro(s.write60, price.cacheW1h), moving, per);
  f.enough = f.turns >= kMinTurns && span >= kMinSpanS && (uint32_t)__builtin_popcount(s.days) >= kMinDays;
  f.tip = tipFor(f, c.inForce, price);
  // The gaps the tip speaks about: 5 to 60 minutes for 1 hour, longer for 5 minutes.
  if (f.tip) f.avgGapS = (uint32_t)(f.tip == 60 ? s.gapMid / std::max<uint16_t>(f.mid, 1) : s.gapCold / std::max<uint16_t>(f.cold, 1));
  return f;
}

std::string tipText(const Finding& f) {
  if (!f.tip) return std::string();
  const bool hour = f.tip == 60, hours = f.avgGapS >= 2 * 3600;
  char b[320];
  std::snprintf(b, sizeof b,
                "Over the last %u days, %u of your %u messages came %s after the one before (average gap %u %s). The "
                "cache would cost about %s a month at %s, against %s now. Say so and I will change it, or change it "
                "under Assistant > Abilities > Tool use.",
                (unsigned)f.days, (unsigned)(hour ? f.mid : f.cold), (unsigned)f.turns,
                hour ? "5 to 60 minutes" : "more than an hour",
                (unsigned)(hours ? f.avgGapS / 3600 : std::max<uint32_t>(f.avgGapS / 60, 1)), hours ? "hours" : "minutes",
                usdText(hour ? f.month60 : f.month5).c_str(), hour ? "1 hour" : "5 minutes",
                usdText(f.tip == 60 ? f.month5 : f.month60).c_str());
  return b;
}

std::string stateText(const TipState& s) {
  char b[32];
  std::snprintf(b, sizeof b, "%lld %u", (long long)s.cool, (unsigned)s.seen);
  return b;
}

TipState parseState(const char* text) {
  TipState s;
  char* end = nullptr;
  const long long cool = std::strtoll(text, &end, 10);
  const long seen = end && *end == ' ' ? std::strtol(end + 1, &end, 10) : 0;
  if (!end || end == text || (*end && *end != '\n') || cool < 0 || (seen != 5 && seen != 60)) return TipState{};
  s.cool = cool;
  s.seen = (uint16_t)seen;
  return s;
}

Day decide(const TipState& st, int64_t today, uint16_t inForce, bool on, const Finding& f) {
  Day d;
  d.next = st;
  if (st.seen != inForce) {   // the first check, or the owner changed the lifetime: a change starts the cool-off
    if (st.seen) d.next.cool = today;
    d.next.seen = inForce;
    d.save = true;
  }
  // A cool-off dated more than its own length ahead was written under a clock that was wrong: it starts again today
  // (never a silence for years). A day a little before it (the clock moved back) is inside it: fail closed.
  if (d.next.cool > today + (int64_t)kCoolDays) {
    d.next.cool = today;
    d.save = true;
  }
  const bool cooling = d.next.cool && (today < d.next.cool || today - d.next.cool < (int64_t)kCoolDays);
  if (!on || !f.tip || f.tip == inForce || cooling) return d;
  d.next.cool = today;
  d.save = d.send = true;
  return d;
}

bool dueNow(uint64_t epoch, uint16_t localMinute, int64_t today, int64_t checkedDay, bool inTurn, uint32_t quietMs) {
  return epoch >= (uint64_t)kCeilingClockValid && localMinute >= kFromMinute && localMinute < kToMinute &&
         today != checkedDay && !inTurn && quietMs >= kQuietMs;
}

}  // namespace cachetips
}  // namespace orch
}  // namespace nimbus
