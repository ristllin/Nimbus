#include "nimbus/orch/usage_ledger.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "nimbus/orch/loops.h"           // civilFromDays - a history day's period (L19-52)
#include "nimbus/orch/model_choices.h"   // cheapestChoice - the built-in ranking (CUM-708)
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/provider_park.h"   // the daily warning latch (L19-2)
#include "nimbus/orch/request_budget.h"  // kRoutedBudgetLift - the cumulo cache split waits for it

namespace nimbus {
namespace orch {

uint32_t usagePeriodKey(int year, int month, int day, uint8_t resetDay) {
  if (resetDay < 1) resetDay = 1;
  if (resetDay > 28) resetDay = 28;
  // months-since-year-0; a period that starts on resetDay means days before it still
  // belong to the previous month's window.
  long m0 = (long)year * 12 + (month - 1);
  if (day < (int)resetDay) m0 -= 1;
  if (m0 < 0) m0 = 0;
  return (uint32_t)m0;
}

static uint64_t satAddU(uint64_t a, uint64_t b) { return UINT64_MAX - a < b ? UINT64_MAX : a + b; }

ProviderBudget* UsageLedger::findMut(const std::string& name) {
  for (auto& e : entries_)
    if (e.name == name) return &e;
  return nullptr;
}

const ProviderBudget* UsageLedger::find(const std::string& name) const {
  for (const auto& e : entries_)
    if (e.name == name) return &e;
  return nullptr;
}

uint32_t UsageLedger::periodOf(const void* self, const char* prov) {
  for (const auto& e : static_cast<const UsageLedger*>(self)->entries_)
    if (e.name == prov) return e.periodKey;
  return 0;   // no entry: keep the row's period
}

ProviderBudget* UsageLedger::ensure(const std::string& name) {
  ProviderBudget* e = findMut(name);
  if (e) return e;
  if (entries_.size() >= kMaxProviders) return nullptr;
  entries_.push_back(ProviderBudget{});
  entries_.back().name = name;
  return &entries_.back();
}

// Roll the counters to `periodKey` if the stored period differs (a new month zeroes
// the period counters; limits/resetDay/rates/all-time totals persist).
// Clock-sanity guards (review 2026-07-16 - the owner's monthly cap must survive a
// reboot): key 0 means "wall clock not synced yet".
//  - stored P, incoming 0: KEEP counting in the stored period - a pre-SNTP record
//    after a power-cycle must never wipe month-to-date spend (it was durably
//    re-opening a nearly-closed budget gate).
//  - stored 0, incoming P (first sync): CARRY the accumulated counters into the
//    real period - that spend just happened, it belongs to the current window.
static void rollTo(ProviderBudget* e, uint32_t periodKey) {
  if (e->periodKey == periodKey) return;
  if (periodKey == 0) return;                            // unsynced: keep the stored period
  if (e->periodKey == 0) { e->periodKey = periodKey; return; }  // first sync: carry
  e->periodKey = periodKey;
  e->tokens = 0;
  e->calls = 0;
  e->tokensIn = 0;
  e->tokensOut = 0;
  e->cacheRead = 0;
  e->cacheWrite = 0;
  e->cacheWrite1h = 0;   // E2-FIX6: kept past a roll it outgrew cacheWrite (estCents wrapped)
}

// The 1-hour part of a provider's writes, added and kept within its writes (E2-FIX6).
static void addLongWrites(ProviderBudget* e, uint64_t n) {
  if (!e || !n) return;
  const uint64_t sum = e->cacheWrite1h + n < e->cacheWrite1h ? UINT64_MAX : e->cacheWrite1h + n;
  e->cacheWrite1h = sum < e->cacheWrite ? sum : e->cacheWrite;
}

void UsageLedger::recordTokens(const std::string& name, uint64_t n, uint32_t periodKey) {
  recordTokens(name, n, 0, periodKey);   // splitless caller: count as input-side
}

void UsageLedger::recordTokens(const std::string& name, uint64_t tokIn, uint64_t tokOut,
                               uint32_t periodKey) {
  ProviderBudget* e = ensure(name);
  if (!e) return;
  rollTo(e, periodKey);
  e->tokens    += tokIn + tokOut;   // the budget-limit counter stays the total
  e->tokensIn  += tokIn;
  e->tokensOut += tokOut;
  e->totalIn   += tokIn;            // all-time - never rolls
  e->totalOut  += tokOut;
}

namespace {

// How a host's usage counts its cache traffic (usage_ledger.h ledgerDelta).
enum class CacheShape : uint8_t { Excluded, Included, Unsplit };

CacheShape upstreamShape(const char* up) {
  if (std::strcmp(up, "anthropic") == 0) return CacheShape::Excluded;
  for (const char* h : {"openai", "mistral", "zai"})
    if (std::strcmp(up, h) == 0) return CacheShape::Included;
  return CacheShape::Unsplit;
}

// A Cumulo slot's model is the router selector ("<upstream>/<model>"; a bare id runs on
// the default upstream, openai).
CacheShape shapeOf(const SpendSlot& s, bool routedLift) {
  if (std::strcmp(s.host, "cumulo") != 0) return upstreamShape(s.host);
  if (!routedLift) return CacheShape::Unsplit;   // the router bills cached input whole until CUM-R1
  const char* slash = std::strchr(s.model, '/');
  if (!slash || slash == s.model) return CacheShape::Included;
  char up[kProvKeyCap] = {0};
  const size_t n = (size_t)(slash - s.model) < sizeof(up) - 1 ? (size_t)(slash - s.model) : sizeof(up) - 1;
  std::memcpy(up, s.model, n);
  return upstreamShape(up);
}

}  // namespace

TokenDelta ledgerDelta(const SpendSlot& s) { return ledgerDelta(s, routedBudgetLift()); }

TokenDelta ledgerDelta(const SpendSlot& s, bool routedLift) {
  TokenDelta d;
  d.out = s.out;
  switch (shapeOf(s, routedLift)) {
    case CacheShape::Excluded: {
      d.in = s.in;
      d.cacheR = s.cacheR;
      d.cacheW = s.cacheW;
      d.cacheW1h = s.cacheW1h < s.cacheW ? s.cacheW1h : s.cacheW;   // R3: the TTL split
      break;
    }
    case CacheShape::Included: {
      // Both cache counts are PART of the input count: never more than it (a malformed
      // usage object must not wrap the remainder).
      d.cacheR = s.cacheR < s.in ? s.cacheR : s.in;
      const uint64_t left = s.in - d.cacheR;
      d.cacheW = s.cacheW < left ? s.cacheW : left;
      d.in = left - d.cacheW;
      break;
    }
    case CacheShape::Unsplit:
      d.in = s.in;   // cache traffic not split: billed at the input rate (fail-closed)
      break;
  }
  return d;
}

// Every provider whose input count includes its cache tokens (the Included shape).
bool cacheFoldedInNvs(const std::string& prov) {
  if (prov == "cumulo") return routedBudgetLift();
  return prov == "openai" || prov == "mistral" || prov == "zai";
}

void UsageLedger::recordTokens(const std::string& name, uint64_t tokIn, uint64_t tokOut,
                               uint64_t cacheRead, uint64_t cacheWrite,
                               uint32_t periodKey, const std::string& tag) {
  // A folded provider's input count includes its cache tokens natively: the budget-limit
  // counter and the attribution tag keep that count (cached tokens still count toward a
  // token ceiling, as before R4); only the period split below takes them out of tokensIn.
  const bool folded = cacheFoldedInNvs(name);
  uint64_t native = tokIn;
  if (folded) native = satAddU(satAddU(native, cacheRead), cacheWrite);
  recordTokens(name, native, tokOut, periodKey, tag);
  if (cacheRead == 0 && cacheWrite == 0) return;
  ProviderBudget* e = ensure(name);
  if (!e) return;
  // No rollTo here: the call above already rolled to this periodKey.
  if (folded) e->tokensIn -= native - tokIn;   // added just above, so this never wraps
  e->cacheRead += cacheRead;
  e->cacheWrite += cacheWrite;
}

void UsageLedger::recordTokens(const std::string& name, const TokenDelta& d,
                               uint32_t periodKey, const std::string& tag,
                               const char* model, uint32_t dayKey) {
  // The first record with a model starts tracking: what every provider counted so far
  // is earlier usage, kept before this record adds to it.
  if (model && *model && !models_.tracking()) startTracking();
  const char* key = models_.spendKey(model);
  recordTokens(name, d.in, d.out, d.cacheR, d.cacheW, periodKey, tag);
  if (d.cacheW1h) addLongWrites(ensure(name), d.cacheW1h);   // R3: the 1-hour-TTL part, priced at 2x
  // Every row follows its own provider's period: a provider that rolled zeroes its
  // rows' period counters, one that first synced carries its pre-sync rows along.
  models_.syncPeriods(&UsageLedger::periodOf, this);
  if (!*key) return;   // before tracking: provider level only (earlier usage)
  // The model row follows its provider's period (already rolled above): when the
  // provider kept its stored period on an unsynced record (key 0), the row files
  // under that same period, so the two never disagree about "this period".
  const ProviderBudget* e = find(name);
  if (!e) return;   // the provider ledger is full: nothing to attribute against
  models_.record(name.c_str(), key, d, e->periodKey, dayKey, cacheFoldedInNvs(name));
}

void UsageLedger::recordTokens(const std::string& name, uint64_t tokIn, uint64_t tokOut,
                               uint32_t periodKey, const std::string& tag) {
  recordTokens(name, tokIn, tokOut, periodKey);   // budget math is unchanged
  if (tag.empty()) return;                        // untagged spend: no attribution row
  for (auto& t : tags_) {
    if (t.prov == name && t.tag == tag) {
      t.tokIn  += tokIn;
      t.tokOut += tokOut;
      return;
    }
  }
  if (!allowNewTags_) return;                     // no new audit row while it costs NVS
  if (tags_.size() >= kMaxTags) return;           // bounded audit trail, never a crash
  TagUsage t;
  t.prov = name;
  t.tag = tag;
  t.tokIn = tokIn;
  t.tokOut = tokOut;
  tags_.push_back(std::move(t));
}

void UsageLedger::recordCall(const std::string& name, uint32_t periodKey) {
  ProviderBudget* e = ensure(name);
  if (!e) return;
  rollTo(e, periodKey);
  e->calls += 1;
  e->totalCalls += 1;   // all-time - never rolls
}

void UsageLedger::setRates(const std::string& name, uint32_t centsPerMIn,
                           uint32_t centsPerMOut, uint32_t centsPerKCalls) {
  ProviderBudget* e = ensure(name);
  if (!e) return;
  e->centsPerMIn = centsPerMIn;
  e->centsPerMOut = centsPerMOut;
  e->centsPerKCalls = centsPerKCalls;
}

void UsageLedger::setLimits(const std::string& name, uint64_t tokenLimit,
                            uint32_t callLimit, uint8_t resetDay,
                            uint64_t centsLimit) {
  ProviderBudget* e = ensure(name);
  if (!e) return;
  e->tokenLimit = tokenLimit;
  e->callLimit = callLimit;
  if (resetDay < 1) resetDay = 1;
  if (resetDay > 28) resetDay = 28;
  e->resetDay = resetDay;
  e->centsLimit = centsLimit;
}

bool UsageLedger::overTokenBudget(const std::string& name) const {
  const ProviderBudget* e = find(name);
  return e && e->tokenLimit > 0 && e->tokens >= e->tokenLimit;
}

bool UsageLedger::overCallBudget(const std::string& name) const {
  const ProviderBudget* e = find(name);
  return e && e->callLimit > 0 && e->calls >= e->callLimit;
}

bool UsageLedger::overCostBudget(const std::string& name) const {
  const ProviderBudget* e = find(name);
  if (!e || e->centsLimit == 0) return false;
  // D1 (2026-10): every price tier counts, the built-in estimates included; only a
  // provider whose whole spend resolves to no price at all ("cannot tell") gates
  // nothing. Reversing D1 is this one line: test the provider's own rates instead.
  PriceSummary sum;
  const uint64_t cents = priceProvider(name, &sum);
  return sum.anyPriced && cents >= e->centsLimit;
}

// ---- per-model pricing (2026-10) ------------------------------------------------

namespace {

constexpr uint64_t kM = 1000000ULL;

uint64_t mulSat(uint64_t a, uint64_t b, bool& sat) {
  if (a != 0 && b > UINT64_MAX / a) { sat = true; return UINT64_MAX; }
  return a * b;
}
uint64_t addSat(uint64_t a, uint64_t b, bool& sat) {
  if (UINT64_MAX - a < b) { sat = true; return UINT64_MAX; }
  return a + b;
}

// floor(t * r / 1e6) without an intermediate overflow: with t = a*M + b and
// r = c*M + d it is a*r + b*c + floor(b*d / M) (b, d < M, so b*c and b*d fit).
uint64_t costMicroSat(uint64_t t, uint64_t r, bool& sat) {
  const uint64_t a = t / kM, b = t % kM, c = r / kM, d = r % kM;
  uint64_t v = mulSat(a, r, sat);
  v = addSat(v, mulSat(b, c, sat), sat);
  return addSat(v, b * d / kM, sat);
}

// Pick one field through the tiers: the first non-zero value wins.
void pickField(uint64_t& v, RateSrc& src, uint64_t cand, RateSrc candSrc) {
  if (v == 0 && cand != 0) { v = cand; src = candSrc; }
}

// Raise one field to a higher candidate (a tie keeps the tier offered first).
void raiseField(uint64_t& v, RateSrc& src, uint64_t cand, RateSrc candSrc) {
  if (cand > v) { v = cand; src = candSrc; }
}

// The running micro-USD total of one provider's estimate. Each component's cents are
// floor(running total) - floor(running total before it), so the parts add up
// exactly to the one floor of the whole; a saturated total reads UINT64_MAX.
struct MicroSum {
  uint64_t micro = 0, cents = 0;
  bool     sat = false;
  // Tokens at a rate, cache reads and writes at the rate's own resolved prices (R4, E2-PRC1).
  void addTokens(const TokenDelta& t, const EffRate& r) {
    micro = addSat(micro, costMicroSat(t.in, r.in, sat), sat);
    micro = addSat(micro, costMicroSat(t.out, r.out, sat), sat);
    // Cache reads, 5-minute and 1-hour writes at the rate's own prices: every rate the ledger
    // prices with is resolved by the one lookup (priceFor, resolveCacheShares, highestCacheShares).
    micro = addSat(micro, costMicroSat(t.cacheR, r.cacheR, sat), sat);
    micro = addSat(micro, costMicroSat(t.cacheW - t.cacheW1h, r.cacheW, sat), sat);
    micro = addSat(micro, costMicroSat(t.cacheW1h, r.cacheW1h, sat), sat);
  }
  void addCalls(uint64_t calls, uint64_t microPerK) {
    micro = addSat(micro, mulSat(calls, microPerK, sat) / 1000ULL, sat);
  }
  uint64_t take() {   // this component's cents
    const uint64_t now = sat ? UINT64_MAX : micro / 10000ULL;
    const uint64_t part = now - cents;
    cents = now;
    return part;
  }
};

}  // namespace

void billBeyond(const std::string& prov, const std::string& model, uint32_t counted, TokenUsage& bill) {
  if (!counted) return;
  SpendSlot s;
  std::strncpy(s.host, prov.c_str(), sizeof(s.host) - 1);
  s.in = bill.promptTokens, s.out = bill.completionTokens;
  s.cacheR = bill.cacheReadTokens, s.cacheW = bill.cacheWriteTokens, s.cacheW1h = bill.cacheWrite1hTokens;
  const EffRate rate = priceOf(prov, model).rate;
  MicroSum whole;
  whole.addTokens(ledgerDelta(s), rate);
  const uint64_t had = costMicro(counted, rate.in);
  const uint64_t rest = whole.micro > had ? whole.micro - had : 0;
  for (uint32_t* t : {&bill.promptTokens, &bill.completionTokens, &bill.cacheReadTokens, &bill.cacheWriteTokens, &bill.cacheWrite1hTokens})
    *t = rest ? (uint32_t)(*t * rest / whole.micro) : 0;
  bill.responses = 0;   // the count before was this run's
}

namespace {

// Whether a built-in price is in what this spend costs.
bool estPriced(const TokenDelta& t, const EffRate& r) {
  return ((t.in || t.cacheR || t.cacheW) && r.in && rateSrcIsEstimate(r.srcIn)) ||
         (t.out && r.out && rateSrcIsEstimate(r.srcOut));
}

// Whether part of it is priced only by a guess: a model nobody has a price for, at its provider's highest.
bool guessPriced(const TokenDelta& t, const EffRate& r) {
  return ((t.in || t.cacheR || t.cacheW) && r.srcIn == RateSrc::UnknownHighest) ||
         (t.out && r.srcOut == RateSrc::UnknownHighest);
}

// Whether a component with this spend resolved to a price, and whether that price
// leaned on a built-in estimate.
void notePriced(PriceSummary& s, const TokenDelta& t, const EffRate& r) {
  const bool inSide = (t.in || t.cacheR || t.cacheW) && r.in;
  const bool outSide = t.out && r.out;
  if (inSide || outSide) s.anyPriced = true;
  if (estPriced(t, r)) s.approx = true;
}

// The legacy formula's terms cannot wrap (so the fast path stays exact).
bool legacyFits(const ProviderBudget& e) {
  const uint64_t r = e.centsPerMIn > e.centsPerMOut ? e.centsPerMIn : e.centsPerMOut;
  const uint64_t lim = r ? UINT64_MAX / (r * 5ULL) : UINT64_MAX;
  return e.tokensIn <= lim && e.tokensOut <= lim && e.cacheRead <= lim && e.cacheWrite <= lim;
}

TokenDelta periodTokens(const ProviderBudget& e) {
  TokenDelta t;
  t.in = e.tokensIn;
  t.out = e.tokensOut;
  t.cacheR = e.cacheRead;
  t.cacheW = e.cacheWrite;
  t.cacheW1h = e.cacheWrite1h < e.cacheWrite ? e.cacheWrite1h : e.cacheWrite;   // E2-FIX6: priced at 2x
  return t;
}

uint64_t minU(uint64_t a, uint64_t b) { return a < b ? a : b; }

// a - b per field, floored at 0.
TokenDelta minus(const TokenDelta& a, const TokenDelta& b) {
  TokenDelta t;
  t.in = a.in > b.in ? a.in - b.in : 0;
  t.out = a.out > b.out ? a.out - b.out : 0;
  t.cacheR = a.cacheR > b.cacheR ? a.cacheR - b.cacheR : 0;
  t.cacheW = a.cacheW > b.cacheW ? a.cacheW - b.cacheW : 0;
  t.cacheW1h = minU(a.cacheW1h > b.cacheW1h ? a.cacheW1h - b.cacheW1h : 0, t.cacheW);
  return t;
}

bool sameDelta(const TokenDelta& a, const TokenDelta& b) {
  return a.in == b.in && a.out == b.out && a.cacheR == b.cacheR && a.cacheW == b.cacheW;
}

// A row's share, clamped field by field to what its provider still has unclaimed.
TokenDelta claim(const ModelSpend& r, TokenDelta& rem) {
  TokenDelta t;
  t.in = minU(r.tokIn, rem.in);
  t.out = minU(r.tokOut, rem.out);
  t.cacheR = minU(r.cacheR, rem.cacheR);
  t.cacheW = minU(r.cacheW, rem.cacheW);
  t.cacheW1h = minU(minU(r.cacheW1h, rem.cacheW1h), t.cacheW);   // E2-FIX6: the row's 1-hour part
  rem.in -= t.in;
  rem.out -= t.out;
  rem.cacheR -= t.cacheR;
  rem.cacheW -= t.cacheW;
  rem.cacheW1h = minU(rem.cacheW1h - t.cacheW1h, rem.cacheW);   // never more than the writes left
  return t;
}

// The bit-exact fast path: the provider's own rates fully price its spend and no
// model row claims any of it -> ProviderBudget::estCents(), verbatim.
bool fastPathApplies(const ProviderBudget& e, bool anyRow) {
  const bool noTokens = periodTokens(e).empty();
  const bool tokensPriced = (e.centsPerMIn && e.centsPerMOut) || noTokens;
  const bool callsPriced = e.calls == 0 || e.centsPerKCalls != 0;
  return !anyRow && tokensPriced && callsPriced && legacyFits(e);
}

void fillFastPath(const ProviderBudget& e, PriceSummary& s) {
  s.fastPath = true;
  s.cents = e.estCents();
  s.callCents = (uint64_t)e.calls * e.centsPerKCalls / 1000ULL;
  s.resCents = s.cents - s.callCents;
  const TokenDelta t = periodTokens(e);
  s.resIn = t.in;
  s.resOut = t.out;
  s.resCr = t.cacheR;
  s.resCw = t.cacheW;
  s.resRate.in = (uint64_t)e.centsPerMIn * 10000ULL;
  s.resRate.out = (uint64_t)e.centsPerMOut * 10000ULL;
  s.resRate.srcIn = e.centsPerMIn ? RateSrc::Provider : RateSrc::None;
  s.resRate.srcOut = e.centsPerMOut ? RateSrc::Provider : RateSrc::None;
  resolveCacheShares(e.name.c_str(), s.resRate);   // shown beside the estimate (the same shares estCents bills)
  s.anyPriced = !t.empty() || (e.calls && e.centsPerKCalls);
}

}  // namespace

uint64_t costMicro(uint64_t tokens, uint64_t microPerM) {
  bool sat = false;
  const uint64_t v = costMicroSat(tokens, microPerM, sat);
  return sat ? UINT64_MAX : v;
}

PriceRow UsageLedger::priceRow(const std::string& prov, const char* model) const {
  PriceTiers t;
  t.models = &models_;
  if (const ProviderBudget* e = find(prov)) {
    t.provIn = (uint64_t)e->centsPerMIn * 10000ULL;
    t.provOut = (uint64_t)e->centsPerMOut * 10000ULL;
  }
  return priceFor(prov.c_str(), model, t);
}

EffRate UsageLedger::effectiveRate(const std::string& prov, const char* model) const {
  return priceRow(prov, model).rate;
}

EffRate UsageLedger::residualRate(const std::string& prov) const {
  EffRate r;
  const char* p = prov.c_str();
  if (const ProviderBudget* e = find(prov)) {
    pickField(r.in, r.srcIn, (uint64_t)e->centsPerMIn * 10000ULL, RateSrc::Provider);
    pickField(r.out, r.srcOut, (uint64_t)e->centsPerMOut * 10000ULL, RateSrc::Provider);
  }
  // Fail-closed: the HIGHEST model price the owner (or the router) set for this
  // provider, per field, so earlier usage is never priced below one of those.
  uint64_t hiIn = 0, hiOut = 0;
  RateSrc hiInSrc = RateSrc::None, hiOutSrc = RateSrc::None;
  auto scan = [&](const std::vector<ModelRate>& v, RateSrc src) {
    for (const ModelRate& m : v) {
      if (std::strcmp(m.prov, p) != 0) continue;
      if (m.microIn > hiIn) { hiIn = m.microIn; hiInSrc = src; }
      if (m.microOut > hiOut) { hiOut = m.microOut; hiOutSrc = src; }
    }
  };
  scan(models_.ownerRates(), RateSrc::Owner);
  if (prov == "cumulo") scan(models_.routerRates(), RateSrc::Router);
  pickField(r.in, r.srcIn, hiIn, hiInSrc);
  pickField(r.out, r.srcOut, hiOut, hiOutSrc);
  const EffRate b = priceFor(p, "", PriceTiers{}).rate;   // the slot's built-in default (one lookup)
  pickField(r.in, r.srcIn, b.in, RateSrc::BuiltinProv);
  pickField(r.out, r.srcOut, b.out, RateSrc::BuiltinProv);
  resolveCacheShares(p, r);
  return r;
}

EffRate UsageLedger::otherRate(const std::string& prov) const {
  EffRate r;
  const char* p = prov.c_str();
  auto raise = [&r](uint64_t in, uint64_t out, RateSrc s) {
    raiseField(r.in, r.srcIn, in, s);
    raiseField(r.out, r.srcOut, out, s);
  };
  for (const ModelRate& m : models_.ownerRates())
    if (std::strcmp(m.prov, p) == 0) raise(m.microIn, m.microOut, RateSrc::Owner);
  if (prov == "cumulo")
    for (const ModelRate& m : models_.routerRates()) raise(m.microIn, m.microOut, RateSrc::Router);
  if (const ProviderBudget* e = find(prov))
    raise((uint64_t)e->centsPerMIn * 10000ULL, (uint64_t)e->centsPerMOut * 10000ULL,
          RateSrc::Provider);
  const EffRate hi = builtinHighestRate(p);
  raise(hi.in, hi.out, RateSrc::BuiltinModel);
  const EffRate b = priceFor(p, "", PriceTiers{}).rate;
  raise(b.in, b.out, RateSrc::BuiltinProv);
  highestCacheShares(p, r);   // ~other may be the dearest model: its cached tokens at the highest share too
  return r;
}

EffRate UsageLedger::rowRate(const std::string& prov, const char* model) const {
  if (model && std::strcmp(model, kOtherModel) == 0) return otherRate(prov);
  return effectiveRate(prov, model);
}

void UsageLedger::startTracking() {
  models_.markTracking();
  for (const auto& e : entries_) {
    const TokenDelta t = periodTokens(e);
    if (t.empty() && !e.totalIn && !e.totalOut) continue;
    ProvTrack* tr = models_.trackFor(e.name.c_str());
    if (!tr) continue;
    tr->periodKey = e.periodKey;
    tr->pre = t;
    tr->lost = TokenDelta{};
    tr->preTotIn = e.totalIn;
    tr->preTotOut = e.totalOut;
  }
}

TokenDelta UsageLedger::earlierUsage(const ProviderBudget& e) const {
  const TokenDelta all = periodTokens(e);
  if (!models_.tracking()) return all;
  TokenDelta pre;
  const ProvTrack* t = models_.track(e.name.c_str());
  if (!t || t->periodKey != e.periodKey) return pre;
  pre.in = minU(t->pre.in, all.in);
  pre.out = minU(t->pre.out, all.out);
  pre.cacheR = minU(t->pre.cacheR, all.cacheR);
  pre.cacheW = minU(t->pre.cacheW, all.cacheW);
  pre.cacheW1h = minU(minU(t->pre.cacheW1h, all.cacheW1h), pre.cacheW);
  return pre;
}

uint64_t UsageLedger::callRate(const std::string& prov, RateSrc* src) const {
  uint64_t v = 0;
  RateSrc s = RateSrc::None;
  if (const ProviderBudget* e = find(prov))
    pickField(v, s, (uint64_t)e->centsPerKCalls * 10000ULL, RateSrc::Provider);
  pickField(v, s, builtinCallRate(prov.c_str()), RateSrc::BuiltinProv);
  if (src) *src = s;
  return v;
}

namespace {
bool isFold(const char* model) { return std::strcmp(model, kOtherModel) == 0; }

SpendPrice priceAt(const UsageLedger& L, const std::string& prov, const TokenDelta& d, const EffRate& rate, uint64_t calls) {
  MicroSum m;
  m.addTokens(d, rate);
  RateSrc callSrc = RateSrc::None;
  if (calls) m.addCalls(calls, L.callRate(prov, &callSrc));
  SpendPrice p;
  p.micro = m.sat ? UINT64_MAX : m.micro;
  p.est = estPriced(d, rate) || rateSrcIsEstimate(callSrc);
  return p;
}

TokenDelta tokensOf(const DayUsage& e) {
  TokenDelta t;
  t.in = e.tokIn;
  t.out = e.tokOut;
  t.cacheR = e.cacheR;
  t.cacheW = e.cacheW;
  t.cacheW1h = minU(e.cacheW1h, e.cacheW);   // E2-FIX6
  return t;
}
}  // namespace

SpendPrice UsageLedger::priceDelta(const std::string& prov, const char* model, const TokenDelta& d,
                                   uint64_t calls) const {
  if (!model) model = "";
  const EffRate rate = d.empty() ? EffRate{} : *model ? rowRate(prov, model) : otherRate(prov);
  SpendPrice p = priceAt(*this, prov, d, rate, calls);
  // Nothing priced it: 0, and no "highest price".
  p.dear = p.micro && !d.empty() && (!*model || isFold(model) || guessPriced(d, rate));
  return p;
}

SpendPrice UsageLedger::bucketPrice(const DayUsage& e) const {
  const SpendPrice kept{e.cost.micro, e.cost.est != 0, e.cost.dear != 0};   // all 0 where no cost was kept
  // A named model with no known price when it was used: its figure is a guess, and is priced again until a price is known.
  const bool guess = kept.dear && e.model[0] && !isFold(e.model);
  if (e.cost.known && !guess) return kept;
  // Earlier usage (no model) at the residual price, as the period's estimate takes it.
  SpendPrice p = e.model[0] ? priceDelta(e.prov, e.model, tokensOf(e), e.calls)
                            : priceAt(*this, e.prov, tokensOf(e), residualRate(e.prov), e.calls);
  if (!p.micro) return kept;   // nothing prices it now (a custom endpoint at home): a guess stays
  p.est = true;
  return p;
}

uint64_t UsageLedger::limitMicro(const DayUsage& e) const {
  return std::max(bucketPrice(e).micro, priceDeltaMicro(e.prov, e.model, tokensOf(e), e.calls));
}

uint64_t UsageLedger::priceTurnMicro(const TurnSpend& spend) const {
  uint64_t micro = 0;
  for (size_t i = 0; i < spend.n; ++i) {
    const SpendSlot& sl = spend.slot[i];
    micro = satAddU(micro, priceDeltaMicro(sl.host, sl.model, ledgerDelta(sl)));
  }
  return micro;
}

namespace {

bool rowOf(const ModelSpend& r, const ProviderBudget& e) {
  return std::strcmp(r.prov, e.name.c_str()) == 0 && UsageLedger::inPeriod(e, r);
}

bool anyInPeriodRow(const UsageLedger& L, const ProviderBudget& e) {
  for (const auto& r : L.models().rows())
    if (rowOf(r, e) && (r.tokIn || r.tokOut || r.cacheR || r.cacheW)) return true;
  return false;
}

// The in-period model rows of one provider, each at its own price, clamped to what
// the provider recorded since tracking began (a row can never claim more). `rem`
// leaves with what no row claimed: spend whose model was lost.
void priceRows(const UsageLedger& L, const ProviderBudget& e, MicroSum& m, TokenDelta& rem,
               PriceSummary& s, RowPrice* out) {
  const auto& rows = L.models().rows();
  for (size_t i = 0; i < rows.size() && i < ModelLedger::kMaxRows; ++i) {
    if (!rowOf(rows[i], e)) continue;
    const TokenDelta t = claim(rows[i], rem);
    if (t.empty()) continue;
    const EffRate rate = L.rowRate(e.name, rows[i].model);
    m.addTokens(t, rate);
    notePriced(s, t, rate);
    const uint64_t part = m.take();
    if (out) {
      out[i].take = t;
      out[i].rate = rate;
      out[i].cents = part;
    }
  }
}

// One part of the spend no row prices, at one rate; its cents are the running floor's step.
uint64_t pricePart(MicroSum& m, PriceSummary& s, const TokenDelta& t, const EffRate& r) {
  m.addTokens(t, r);
  notePriced(s, t, r);
  return m.take();
}

void priceCalls(MicroSum& m, PriceSummary& s) {
  if (s.calls) {
    m.addCalls(s.calls, s.callRate);
    if (s.callRate) {
      s.anyPriced = true;
      if (rateSrcIsEstimate(s.callSrc)) s.approx = true;
    }
  }
  s.callCents = m.take();
}

}  // namespace

uint64_t UsageLedger::priceProvider(const std::string& name, PriceSummary* out,
                                    RowPrice* rows) const {
  PriceSummary s;
  if (rows)
    for (size_t i = 0; i < ModelLedger::kMaxRows; ++i) rows[i] = RowPrice{};
  const ProviderBudget* e = find(name);
  if (e) {
    s.calls = e->calls;
    s.callRate = callRate(name, &s.callSrc);
    const TokenDelta pre = earlierUsage(*e);
    TokenDelta rem = minus(periodTokens(*e), pre);   // spend since tracking began
    if (rem.empty() && fastPathApplies(*e, anyInPeriodRow(*this, *e))) {
      fillFastPath(*e, s);
    } else {
      MicroSum m;
      priceRows(*this, *e, m, rem, s, rows);
      // What no row accounts for lost its model (gate G1-G3): any model's price.
      s.othIn = rem.in;
      s.othOut = rem.out;
      s.othCr = rem.cacheR;
      s.othCw = rem.cacheW;
      if (!rem.empty()) s.othRate = otherRate(name);
      s.othCents = pricePart(m, s, rem, s.othRate);
      s.resIn = pre.in;
      s.resOut = pre.out;
      s.resCr = pre.cacheR;
      s.resCw = pre.cacheW;
      s.resRate = residualRate(name);
      s.resCents = pricePart(m, s, pre, s.resRate);
      priceCalls(m, s);
      s.cents = m.cents;
    }
  }
  if (out) *out = s;
  return s.cents;
}

bool UsageLedger::anyPriced(const std::string& name) const {
  PriceSummary s;
  priceProvider(name, &s);
  return s.anyPriced;
}

// ---- CUM-708: rank models by the price the ledger charges --------------------------

uint64_t UsageLedger::rankPrice(const std::string& prov, const char* model) const {
  return rankPriceOf(priceRow(prov, model));
}

namespace {
RankPriceFn& rankSource() {
  static RankPriceFn fn;
  return fn;
}
}  // namespace

void setRankPriceSource(RankPriceFn fn) { rankSource() = std::move(fn); }

std::string cheapestByEffectivePrice(const char* slug, const std::string& csv) {
  if (!rankSource()) return cheapestChoice(slug, csv);
  std::string best;
  uint64_t bestCost = UINT64_MAX;
  size_t at = 0;
  while (at <= csv.size()) {
    size_t end = csv.find(',', at);
    if (end == std::string::npos) end = csv.size();
    std::string m = csv.substr(at, end - at);
    while (!m.empty() && m.front() == ' ') m.erase(m.begin());
    while (!m.empty() && m.back() == ' ') m.pop_back();
    if (!m.empty()) {
      const uint64_t cost = rankSource()(slug ? slug : "", m);
      if (cost < bestCost) {
        best = m;
        bestCost = cost;
      }
    }
    at = end + 1;
  }
  return best;
}

// ---- the default daily spend warning (L19-2) ---------------------------------------

uint64_t UsageLedger::priceDay(const UsageHistory& h, const std::string& prov, uint32_t dayKey) const {
  uint64_t micro = 0;
  for (const DayUsage& e : h.entries())
    if (e.dayKey == dayKey && e.prov == prov) micro = satAddU(micro, bucketPrice(e).micro);
  return micro == UINT64_MAX ? UINT64_MAX : micro / 10000ULL;
}

uint64_t UsageLedger::medianDayCents(const UsageHistory& h, const std::string& prov, uint32_t todayKey,
                                     uint32_t days) const {
  // One pass over the history (it runs at the start of every turn): each of the `days` days before today sums what its
  // buckets cost. A "~other" bucket with a guess in it is left out (an earlier release's, also once the day of the update
  // has kept its costs): at the provider's highest price it would lift the threshold, and the warning would come too late.
  std::vector<uint64_t> day(days + 1);
  for (const DayUsage& e : h.entries()) {
    if (e.prov != prov || e.dayKey >= todayKey || todayKey - e.dayKey > days) continue;
    const SpendPrice p = bucketPrice(e);
    if (!(p.dear && isFold(e.model))) day[todayKey - e.dayKey] = satAddU(day[todayKey - e.dayKey], p.micro);
  }
  std::vector<uint64_t> spent;
  for (uint32_t back = 1; back <= days; ++back) {
    const uint64_t c = day[back] / 10000ULL;
    if (c) spent.push_back(c);
  }
  if (spent.empty()) return 0;
  std::sort(spent.begin(), spent.end());
  const size_t n = spent.size();
  return n % 2 ? spent[n / 2] : (spent[n / 2 - 1] + spent[n / 2]) / 2;
}

DailyWarn UsageLedger::dailyWarnCheck(const UsageHistory& h, const std::string& prov, uint32_t todayKey) const {
  DailyWarn w;
  w.spentCents = priceDay(h, prov, todayKey);
  const ProviderBudget* e = find(prov);
  if (e && e->centsLimit) {   // the owner's own limit replaces the default
    w.thresholdCents = e->centsLimit;
    w.ownerLimit = true;
    return w;
  }
  w.medianCents = medianDayCents(h, prov, todayKey);
  const uint64_t usual = w.medianCents > UINT64_MAX / kDailyWarnMedianFactor
                             ? UINT64_MAX
                             : w.medianCents * kDailyWarnMedianFactor;
  w.thresholdCents = usual > kDailyWarnFloorCents ? usual : kDailyWarnFloorCents;
  return w;
}

uint32_t civilDayKey(int year, int month, int day) {
  // Days from 1970-01-01 (the proleptic Gregorian civil-from-days inverse).
  year -= month <= 2;
  const long era = (year >= 0 ? year : year - 399) / 400;
  const long yoe = year - era * 400;
  const long doy = (153L * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const long days = era * 146097 + doe - 719468;
  return days > 0 ? (uint32_t)days : 0u;
}

namespace {
std::string dollars(uint64_t cents) {
  char b[32];
  snprintf(b, sizeof(b), "$%llu.%02u", (unsigned long long)(cents / 100), (unsigned)(cents % 100));
  return b;
}
}  // namespace

bool dailyWarnDue(const UsageLedger& L, const UsageHistory& h, const std::string& prov, uint32_t todayKey,
                  uint32_t localDayKey, std::string& notice) {
  if (!todayKey || !localDayKey || providerPark().warnedOn(prov.c_str(), localDayKey)) return false;
  const DailyWarn w = L.dailyWarnCheck(h, prov, todayKey);
  if (!w.crossed() || !providerPark().dailyWarningDue(prov.c_str(), localDayKey)) return false;
  notice = dailyWarnNotice(prov, w);
  return true;
}

std::string dailyWarnNotice(const std::string& prov, const DailyWarn& w) {
  std::string s = prov + " has cost about " + dollars(w.spentCents) + " today, past its daily warning of " +
                  dollars(w.thresholdCents);
  if (w.ownerLimit) s += " (the limit you set)";
  else if (w.thresholdCents > kDailyWarnFloorCents) s += " (three times a usual day)";
  s += ". Spending continues; set a limit in Usage & Budget to cap it.";
  return s;
}

namespace {
// Whether the in-period rows of `e` add up exactly to its spend since tracking began
// that is not already lost spend: every record files under a row once tracking has
// started, so they always do unless a store failed.
// How a provider's in-period rows compare with its spend since tracking began that is
// not already lost spend (every record files under a row once tracking has started,
// so they match unless the stores diverged).
enum class RowsVs : uint8_t {
  Match,    // the same, field by field
  Behind,   // no field above it (`gap` = what the rows miss): a stale spend file
  Ahead,    // some field above it (or saturated): the counters lack spend the rows hold
};
RowsVs rowsVsCounters(const UsageLedger& L, const ProviderBudget& e, TokenDelta& gap) {
  bool sat = false;
  TokenDelta have;
  for (const auto& r : L.models().rows()) {
    if (!rowOf(r, e)) continue;
    have.in = addSat(have.in, r.tokIn, sat);
    have.out = addSat(have.out, r.tokOut, sat);
    have.cacheR = addSat(have.cacheR, r.cacheR, sat);
    have.cacheW = addSat(have.cacheW, r.cacheW, sat);
  }
  TokenDelta want = minus(periodTokens(e), L.earlierUsage(e));
  const ProvTrack* t = L.models().track(e.name.c_str());
  if (t && t->periodKey == e.periodKey) want = minus(want, t->lost);
  if (!sat && sameDelta(have, want)) return RowsVs::Match;
  if (sat || !minus(have, want).empty()) return RowsVs::Ahead;
  gap = minus(want, have);
  return RowsVs::Behind;
}

// Drops the track of every provider with no entry. Returns whether one was dropped (a
// settings-only reset): that must not outlive this boot (the caller stores the result).
bool dropOrphanTracks(UsageLedger& L) {
  ModelLedger& M = L.models();
  bool orphaned = false;
  for (size_t i = M.tracks().size(); i-- > 0;) {
    const std::string prov = M.tracks()[i].prov;   // load time only
    if (L.find(prov)) continue;
    M.dropTrack(prov.c_str());
    orphaned = true;
  }
  return orphaned;
}

uint64_t subSat(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }

// What the spend file recorded of one direction of a provider's stored counters.
struct StoredFloor {
  uint64_t known = 0;    // all-time as of the latest usgLedger write that landed (a spend
                         // file from before that field: as of when tracking started)
  uint64_t before = 0;   // the part of it from before that write's period
};

// The least all-time spend that direction of the stored counters holds if they are
// the ones the spend file describes: never below `known`; and never below `before`
// plus their period spend now (period spend counts only since their latest roll, or
// the first sync that carried it, so their all-time minus it never shrinks).
uint64_t leastAllTime(const StoredFloor& f, uint64_t total, uint64_t period) {
  if (total < period) return f.known;   // a pre-2026-07-16 group: all-time counted later
  bool sat = false;
  const uint64_t least = addSat(f.before, period, sat);
  return least > f.known ? least : f.known;
}

// Whether the stored counters cannot be the ones the spend file describes (gate M1: a
// settings-only reset, on this release or an earlier one, re-created them).
// The period input in the all-time total's own meaning: a folded provider's all-time
// input counts its cache tokens (its native input), split out of tokensIn or not.
uint64_t periodInLikeTotal(const ProviderBudget& e) {
  if (!cacheFoldedInNvs(e.name)) return e.tokensIn;
  bool sat = false;
  return addSat(addSat(e.tokensIn, e.cacheRead, sat), e.cacheWrite, sat);
}

bool countersRecreated(const UsageLedger& L, const ProviderBudget& e) {
  const ProvTrack* t = L.models().track(e.name.c_str());
  if (!t) return false;
  const StoredFloor in{t->storedTotIn > t->preTotIn ? t->storedTotIn : t->preTotIn,
                       t->storedBeforeIn};
  const StoredFloor out{t->storedTotOut > t->preTotOut ? t->storedTotOut : t->preTotOut,
                        t->storedBeforeOut};
  return e.totalIn < leastAllTime(in, e.totalIn, periodInLikeTotal(e)) ||
         e.totalOut < leastAllTime(out, e.totalOut, e.tokensOut);
}

// The latest UTC day a row recorded on (0 = none, or only before the clock synced):
// any row, also one whose period spend was cleared (a provider an earlier release reset
// and did not use again has no entry, and its rows lose their period spend).
uint32_t latestRowDay(const ModelLedger& M) {
  uint32_t d = 0;
  for (const auto& r : M.rows())
    if (r.lastDay > d) d = r.lastDay;
  return d;
}
}  // namespace

bool UsageHistory::hasModelOn(uint32_t dayKey) const {
  for (const auto& b : entries_)
    if (b.dayKey == dayKey && b.model[0]) return true;
  return false;
}

bool UsageHistory::hasBucketOn(uint32_t dayKey) const {
  for (const auto& b : entries_)
    if (b.dayKey == dayKey) return true;
  return false;
}

// Every record with a model writes a model bucket for its day, and an earlier release
// rewrites the whole history without models; so with tracking on, a history that has
// buckets on the latest day a row recorded on, none of them with a model, was rewritten
// by an earlier release. No bucket at all on that day is positive evidence of nothing
// but a history write that did not land (a power cut mid-write on this release): the
// rows then follow the ordinary behind-the-counters rule (the gap at otherRate), so the
// period is not repriced and the per-model all-time totals are kept.
bool UsageLedger::earlierReleaseRecorded(const UsageHistory* history) const {
  if (!history || !models_.tracking()) return false;
  const uint32_t d = latestRowDay(models_);
  return d != 0 && history->hasBucketOn(d) && !history->hasModelOn(d);
}

// Nothing the spend file says about the provider is about these counters (gate M1):
// every row of the provider loses its period spend and its all-time, and all of the
// provider's spend this period is lost spend (no earlier usage), priced at otherRate.
void UsageLedger::resetProvider(const ProviderBudget& e) {
  const auto& rows = models_.rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (std::strcmp(rows[i].prov, e.name.c_str()) == 0) models_.forgetRow(i);
  ProvTrack* t = models_.trackFor(e.name.c_str());
  if (!t) return;   // a provider id the ledger cannot carry: priced the same anyway
  t->periodKey = e.periodKey;
  t->pre = TokenDelta{};
  t->preTotIn = t->preTotOut = 0;
  t->lost = periodTokens(e);
}

// A track's period parts count only in its provider's period (a pre-sync track cannot
// tell which period its spend was carried into: they are dropped).
void UsageLedger::alignTrack(const ProviderBudget& e) {
  if (!models_.track(e.name.c_str())) return;
  ProvTrack* t = models_.trackFor(e.name.c_str());   // present: found, never made
  if (t->periodKey == e.periodKey) return;
  t->periodKey = e.periodKey;
  t->pre = t->lost = TokenDelta{};
}

// The rows may hold spend the stored counters lack (gate G1, G3): no row's
// attribution can be trusted, so all of the provider's spend since tracking began is
// lost spend, priced at otherRate.
void UsageLedger::loseAttribution(const ProviderBudget& e) {
  const auto& rows = models_.rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (rowOf(rows[i], e)) models_.dropAttribution(i);
  const TokenDelta lost = minus(periodTokens(e), earlierUsage(e));
  ProvTrack* t = models_.trackFor(e.name.c_str());
  if (!t) return;   // a provider id the ledger cannot carry: priced the same anyway
  t->periodKey = e.periodKey;
  t->lost = lost;
}

// The rows are only behind the counters (gate G3: a spend-file write that did not
// land, or spend an earlier release recorded after a downgrade): every row is still
// true, so the rows stay and only what they miss is lost spend.
void UsageLedger::addLost(const ProviderBudget& e, const TokenDelta& gap) {
  ProvTrack* t = models_.trackFor(e.name.c_str());
  if (!t) return;   // a provider id the ledger cannot carry: priced the same anyway
  t->periodKey = e.periodKey;   // tracks are already aligned (alignTrack); a new one starts here
  bool sat = false;
  t->lost.in = addSat(t->lost.in, gap.in, sat);
  t->lost.out = addSat(t->lost.out, gap.out, sat);
  t->lost.cacheR = addSat(t->lost.cacheR, gap.cacheR, sat);
  t->lost.cacheW = addSat(t->lost.cacheW, gap.cacheW, sat);
  t->lost.cacheW1h = minU(addSat(t->lost.cacheW1h, gap.cacheW1h, sat), t->lost.cacheW);   // E2-FIX6
}

// The usgLedger blob carries a folded provider's period input with its cache tokens
// folded back in (cacheFoldedInNvs); the split is put back from what the model rows and
// the track hold of this period's cache (every record files its cache under a row once
// tracking has started, so they add up to it). When they hold more than the stored input
// the stores diverged: the folded form stays (cache billed at the input rate, never
// lower) and the row check below decides the rest. A provider whose blob already carries
// cache fields was not folded and is left alone.
void UsageLedger::resplitFoldedCache() {
  for (auto& e : entries_) {
    if (!cacheFoldedInNvs(e.name) || e.cacheRead || e.cacheWrite) continue;
    bool sat = false;
    uint64_t cr = 0, cw = 0;
    for (const auto& r : models_.rows()) {
      if (!rowOf(r, e)) continue;
      cr = addSat(cr, r.cacheR, sat);
      cw = addSat(cw, r.cacheW, sat);
    }
    const ProvTrack* t = models_.track(e.name.c_str());
    if (t && t->periodKey == e.periodKey) {
      cr = addSat(addSat(cr, t->pre.cacheR, sat), t->lost.cacheR, sat);
      cw = addSat(addSat(cw, t->pre.cacheW, sat), t->lost.cacheW, sat);
    }
    const uint64_t cache = addSat(cr, cw, sat);
    if (sat || cache == 0 || cache > e.tokensIn) continue;
    e.tokensIn -= cache;
    e.cacheRead = cr;
    e.cacheWrite = cw;
  }
}

bool UsageLedger::rebaseModelRows(const UsageHistory* history) {
  const auto& rows = models_.rows();
  for (size_t i = 0; i < rows.size(); ++i) {
    const ProviderBudget* e = find(std::string(rows[i].prov));   // load time only
    if (e && inPeriod(*e, rows[i])) continue;
    models_.clearPeriodSpend(i);
    // A row of an existing provider follows that provider's period (its next record
    // then lands in the period the provider counts in, even before the clock syncs).
    if (e) models_.setRowPeriod(i, e->periodKey);
  }
  bool forgot = dropOrphanTracks(*this);
  if (!models_.tracking()) return forgot;
  resplitFoldedCache();
  const bool earlierRelease = earlierReleaseRecorded(history);
  for (const auto& e : entries_) {
    if (countersRecreated(*this, e)) {
      resetProvider(e);
      forgot = true;
      continue;
    }
    alignTrack(e);
    TokenDelta gap;
    const RowsVs v = rowsVsCounters(*this, e, gap);
    if (v == RowsVs::Match) continue;
    // An earlier release that recorded since may have reset the counters first (gate
    // M1). Otherwise rows only behind the counters are kept when the counters hold
    // every record the rows hold: their latest store landed (a later landed write is a
    // superset).
    if (earlierRelease) {
      resetProvider(e);
      forgot = true;
    } else if (v == RowsVs::Behind && !models_.countersBehind()) {
      addLost(e, gap);
    } else {
      loseAttribution(e);
    }
  }
  return forgot;
}

// ---- catching the counters up (C2) ---------------------------------------------------
namespace {
// A folded provider (cacheFoldedInNvs) whose cache split was not put back carries its
// cache tokens inside tokensIn: compare and add in that form.
bool foldedForm(const ProviderBudget& e) {
  return cacheFoldedInNvs(e.name) && e.cacheRead == 0 && e.cacheWrite == 0;
}
uint64_t gapOf(uint64_t want, uint64_t have) { return want > have ? want - have : 0; }

// The history's totals for provider `prov` over the days whose period (resetDay) is
// `periodKey`.
struct HistTotals {
  TokenDelta d;
  uint64_t   calls = 0;
};
HistTotals historyFor(const UsageHistory& h, const std::string& prov, uint8_t resetDay,
                      uint32_t periodKey) {
  HistTotals t;
  bool sat = false;
  for (const auto& b : h.entries()) {
    if (b.prov != prov || b.dayKey == 0) continue;
    const CivilTime c = civilFromDays(b.dayKey);
    if (usagePeriodKey(c.year, c.month, c.day, resetDay) != periodKey) continue;
    t.d.in = addSat(t.d.in, b.tokIn, sat);
    t.d.out = addSat(t.d.out, b.tokOut, sat);
    t.d.cacheR = addSat(t.d.cacheR, b.cacheR, sat);
    t.d.cacheW = addSat(t.d.cacheW, b.cacheW, sat);
    t.d.cacheW1h = addSat(t.d.cacheW1h, b.cacheW1h, sat);
    t.calls = addSat(t.calls, b.calls, sat);
  }
  return t;
}
}  // namespace

void UsageLedger::addSpend(const std::string& name, const TokenDelta& d, uint32_t calls,
                           uint32_t periodKey) {
  if (!d.empty()) {
    recordTokens(name, d.in, d.out, d.cacheR, d.cacheW, periodKey, std::string());
    if (d.cacheW1h) addLongWrites(ensure(name), d.cacheW1h);   // E2-FIX6
    const ProviderBudget* e = find(name);
    if (e && models_.tracking()) addLost(*e, d);
  }
  if (!calls) return;
  ProviderBudget* e = ensure(name);
  if (!e) return;
  rollTo(e, periodKey);
  e->calls += calls;
  e->totalCalls += calls;
}

namespace {
// What the history holds beyond `e`'s counters (`e` null: a provider the ledger lacks)
// for the period `period` (`current`: the counters are of that period).
UsageLedger::HistoryGap gapFor(const std::string& prov, const ProviderBudget* e, bool current,
                               const HistTotals& t, uint32_t period) {
  UsageLedger::HistoryGap g;
  g.name = prov;
  g.periodKey = period;
  if (current && foldedForm(*e)) {
    bool sat = false;
    g.d.in = gapOf(addSat(addSat(t.d.in, t.d.cacheR, sat), t.d.cacheW, sat), e->tokensIn);
  } else {
    g.d.in = gapOf(t.d.in, current ? e->tokensIn : 0);
    g.d.cacheR = gapOf(t.d.cacheR, current ? e->cacheRead : 0);
    g.d.cacheW = gapOf(t.d.cacheW, current ? e->cacheWrite : 0);
    const uint64_t longGap = gapOf(t.d.cacheW1h, current ? e->cacheWrite1h : 0);
    g.d.cacheW1h = longGap < g.d.cacheW ? longGap : g.d.cacheW;   // E2-FIX6
  }
  g.d.out = gapOf(t.d.out, current ? e->tokensOut : 0);
  g.calls = (uint32_t)gapOf(t.calls, current ? e->calls : 0);
  return g;
}
}  // namespace

std::vector<UsageLedger::HistoryGap> UsageLedger::historyGaps(const UsageHistory& h,
                                                              uint32_t todayKey) const {
  std::vector<HistoryGap> out;
  if (!todayKey) return out;
  const CivilTime today = civilFromDays(todayKey);
  std::vector<std::string> provs;
  for (const auto& b : h.entries())
    if (std::find(provs.begin(), provs.end(), b.prov) == provs.end()) provs.push_back(b.prov);
  for (const auto& prov : provs) {
    const ProviderBudget* e = find(prov);
    if (e && e->periodKey == 0) continue;   // counting before the clock synced: no period to match
    const uint8_t rd = e ? e->resetDay : 1;
    const uint32_t period = usagePeriodKey(today.year, today.month, today.day, rd);
    // Counters of an older period roll to zero at the next record: compare against zero.
    const bool current = e && e->periodKey == period;
    HistoryGap g = gapFor(prov, e, current, historyFor(h, prov, rd, period), period);
    if (!g.d.empty() || g.calls) out.push_back(std::move(g));
  }
  return out;
}

size_t UsageLedger::reconcileWithHistory(const UsageHistory& h, uint32_t todayKey) {
  const std::vector<HistoryGap> gaps = historyGaps(h, todayKey);
  for (const auto& g : gaps) addSpend(g.name, g.d, g.calls, g.periodKey);
  return gaps.size();
}

void UsageLedger::mergeSpendSince(const UsageLedger& base, const UsageLedger& now) {
  for (const auto& e : now.entries_) {
    const ProviderBudget* b = base.find(e.name);
    const bool same = b && b->periodKey == e.periodKey;
    TokenDelta d;
    if (same && foldedForm(e) != foldedForm(*b)) {
      bool sat = false;   // compare the two in native input terms
      const uint64_t ni = addSat(addSat(e.tokensIn, e.cacheRead, sat), e.cacheWrite, sat);
      const uint64_t bi = addSat(addSat(b->tokensIn, b->cacheRead, sat), b->cacheWrite, sat);
      d.in = gapOf(ni, bi);
    } else {
      d.in = gapOf(e.tokensIn, same ? b->tokensIn : 0);
      d.cacheR = gapOf(e.cacheRead, same ? b->cacheRead : 0);
      d.cacheW = gapOf(e.cacheWrite, same ? b->cacheWrite : 0);
      d.cacheW1h = minU(gapOf(e.cacheWrite1h, same ? b->cacheWrite1h : 0), d.cacheW);   // E2-FIX6
    }
    d.out = gapOf(e.tokensOut, same ? b->tokensOut : 0);
    const uint32_t calls = (uint32_t)gapOf(e.calls, same ? b->calls : 0);
    addSpend(e.name, d, calls, e.periodKey);
  }
}

void UsageLedger::noteCountersStored() {
  if (!models_.tracking()) return;
  for (const auto& e : entries_) {
    ProvTrack* t = models_.trackFor(e.name.c_str());   // capacity reserved: no growth
    if (!t) continue;
    t->storedTotIn = e.totalIn;
    t->storedTotOut = e.totalOut;
    t->storedBeforeIn = subSat(e.totalIn, periodInLikeTotal(e));
    t->storedBeforeOut = subSat(e.totalOut, e.tokensOut);
  }
}

UsageLedger::Settled UsageLedger::settleModels(const UsageHistory& history) {
  Settled s;
  s.inferred = !models_.tracking() && historyShowsTracking(history);
  if (s.inferred) models_.markTracking();
  // No spend file and nothing shows tracking ever started (an update from an earlier
  // release, or a first boot): it starts now, before any turn records (gate M2), so
  // the earlier usage it keeps is exactly what the stored counters hold.
  s.started = !models_.tracking();
  if (s.started) startTracking();
  s.forgot = rebaseModelRows(&history);
  s.removable = s.forgot && historyShowsTracking(history);
  noteCountersStored();   // the counters just loaded are, by definition, stored
  return s;
}

// No spend file says tracking started, but the history shows it did: a bucket names
// a model (the file was lost or never written, gate G3), or the history is gone while
// the counters hold token spend (/data erased with NVS kept, e.g. Erase Storage on a
// device with no SD card; a device updating from an earlier release has the history
// that release wrote). Then none of this period's spend is taken for earlier usage.
bool UsageLedger::historyShowsTracking(const UsageHistory& history) const {
  const auto& days = history.entries();
  for (const auto& b : days)
    if (b.model[0]) return true;
  if (!days.empty()) return false;
  for (const auto& e : entries_)
    if (e.tokensIn || e.tokensOut || e.cacheRead || e.cacheWrite) return true;
  return false;
}

// ---- serialization -----------------------------------------------------------
// Fields are fixed-order and numeric except the leading name, so a truncated/garbled
// blob (NVS wear, older firmware) parses defensively: a short group is skipped, never
// crashes. name is assumed free of '|' and ';' (provider ids are [a-z0-9_-]).

static void appendU64(std::string& out, uint64_t v) {
  char buf[24];
  int i = 0;
  if (v == 0) buf[i++] = '0';
  while (v) { buf[i++] = char('0' + (v % 10)); v /= 10; }
  while (i > 0) out.push_back(buf[--i]);
}

// Shared '|' splitter: fills up to maxParts, returns the count. Extra bars beyond
// maxParts are folded into the last part (callers never read past their count).
static int splitBars(const std::string& group, std::string* parts, int maxParts) {
  int np = 0;
  size_t p = 0;
  while (np < maxParts) {
    size_t bar = group.find('|', p);
    if (bar == std::string::npos) { parts[np++] = group.substr(p); break; }
    parts[np++] = group.substr(p, bar - p);
    p = bar + 1;
  }
  return np;
}

std::string UsageLedger::serialize() const {
  std::string out;
  for (const auto& e : entries_) {
    if (!out.empty()) out.push_back(';');
    out += e.name;
    out.push_back('|'); appendU64(out, e.periodKey);
    out.push_back('|'); appendU64(out, e.tokens);
    out.push_back('|'); appendU64(out, e.calls);
    out.push_back('|'); appendU64(out, e.tokenLimit);
    out.push_back('|'); appendU64(out, e.callLimit);
    out.push_back('|'); appendU64(out, (uint64_t)e.resetDay);
    // R4 / critique D2: a folded provider's period cache split stays out of the blob
    // (it would grow it); its input goes back in its native, cache-included form.
    const bool folded = cacheFoldedInNvs(e.name);
    uint64_t nvsIn = e.tokensIn;
    if (folded) nvsIn = satAddU(satAddU(nvsIn, e.cacheRead), e.cacheWrite);
    // Cost-extension tail (2026-07-16): absent in old blobs, reads as 0.
    out.push_back('|'); appendU64(out, nvsIn);
    out.push_back('|'); appendU64(out, e.tokensOut);
    out.push_back('|'); appendU64(out, e.totalIn);
    out.push_back('|'); appendU64(out, e.totalOut);
    out.push_back('|'); appendU64(out, e.totalCalls);
    out.push_back('|'); appendU64(out, e.centsPerMIn);
    out.push_back('|'); appendU64(out, e.centsPerMOut);
    out.push_back('|'); appendU64(out, e.centsPerKCalls);
    // W16 tail: the $ ceiling (cents). Absent in older blobs -> reads 0 (no
    // limit); an OLDER deserializer's fixed parts[] simply ignores it.
    out.push_back('|'); appendU64(out, e.centsLimit);
    // v4.1.3 tail: period prompt-cache counters (same append-only compat rules).
    out.push_back('|'); appendU64(out, folded ? 0 : e.cacheRead);
    out.push_back('|'); appendU64(out, folded ? 0 : e.cacheWrite);
    // R3 tail: the 1-hour-TTL part of cacheWrite. Absent in older blobs -> 0.
    out.push_back('|'); appendU64(out, e.cacheWrite1h);
  }
  // Attribution tail: '#'-prefixed 4-field groups. tag is [a-z0-9_:-] by
  // construction ("turn"/"synthesis"/"loop:<id>"/"spawn:<backend>") - no '|'/';'.
  for (const auto& t : tags_) {
    if (!out.empty()) out.push_back(';');
    out.push_back('#');
    out += t.prov;
    out.push_back('|'); out += t.tag;
    out.push_back('|'); appendU64(out, t.tokIn);
    out.push_back('|'); appendU64(out, t.tokOut);
  }
  return out;
}

void UsageLedger::deserialize(const std::string& s) {
  entries_.clear();
  tags_.clear();
  size_t i = 0, n = s.size();
  while (i < n) {
    size_t semi = s.find(';', i);
    if (semi == std::string::npos) semi = n;
    std::string group = s.substr(i, semi - i);
    i = semi + 1;
    if (group.empty()) continue;
    if (group[0] == '#') {   // attribution tag group: #prov|tag|tokIn|tokOut
      std::string tp[4];
      int tn = splitBars(group.substr(1), tp, 4);
      if (tn < 4 || tp[0].empty() || tp[1].empty()) continue;
      if (tags_.size() >= kMaxTags) continue;
      TagUsage t;
      t.prov   = tp[0];
      t.tag    = tp[1];
      t.tokIn  = (uint64_t)strtoull(tp[2].c_str(), nullptr, 10);
      t.tokOut = (uint64_t)strtoull(tp[3].c_str(), nullptr, 10);
      tags_.push_back(std::move(t));
      continue;
    }
    // 19 fields since R3's 1-hour tail (field 18): an array of 18 never read it, so the 1-hour part
    // was lost at every load and priced at the 5-minute rate after a restart (lane E2-FIX6).
    std::string parts[19];
    int np = splitBars(group, parts, 19);
    if (np < 7 || parts[0].empty()) continue;   // malformed group -> skip
    if (entries_.size() >= kMaxProviders) break;
    ProviderBudget e;
    e.name       = parts[0];
    e.periodKey  = (uint32_t)strtoul(parts[1].c_str(), nullptr, 10);
    e.tokens     = (uint64_t)strtoull(parts[2].c_str(), nullptr, 10);
    e.calls      = (uint32_t)strtoul(parts[3].c_str(), nullptr, 10);
    e.tokenLimit = (uint64_t)strtoull(parts[4].c_str(), nullptr, 10);
    e.callLimit  = (uint32_t)strtoul(parts[5].c_str(), nullptr, 10);
    unsigned rd  = (unsigned)strtoul(parts[6].c_str(), nullptr, 10);
    e.resetDay   = (uint8_t)(rd < 1 ? 1 : (rd > 28 ? 28 : rd));
    // Cost-extension tail - tolerate its absence (an old 7-field blob) so the
    // upgrade needs no NVS migration; missing fields read 0. EXCEPT the period
    // split: a legacy blob's `tokens` is real period spend, so attribute it to
    // the input side - otherwise the "This period" tile reads 0 while the budget
    // bar on the same page shows the true total (review: contradictory surfaces).
    if (np == 7) e.tokensIn = e.tokens;
    if (np > 7)  e.tokensIn       = (uint64_t)strtoull(parts[7].c_str(),  nullptr, 10);
    if (np > 8)  e.tokensOut      = (uint64_t)strtoull(parts[8].c_str(),  nullptr, 10);
    if (np > 9)  e.totalIn        = (uint64_t)strtoull(parts[9].c_str(),  nullptr, 10);
    if (np > 10) e.totalOut       = (uint64_t)strtoull(parts[10].c_str(), nullptr, 10);
    if (np > 11) e.totalCalls     = (uint64_t)strtoull(parts[11].c_str(), nullptr, 10);
    if (np > 12) e.centsPerMIn    = (uint32_t)strtoul(parts[12].c_str(),  nullptr, 10);
    if (np > 13) e.centsPerMOut   = (uint32_t)strtoul(parts[13].c_str(),  nullptr, 10);
    if (np > 14) e.centsPerKCalls = (uint32_t)strtoul(parts[14].c_str(),  nullptr, 10);
    if (np > 15) e.centsLimit     = (uint64_t)strtoull(parts[15].c_str(), nullptr, 10);
    if (np > 16) e.cacheRead      = (uint64_t)strtoull(parts[16].c_str(), nullptr, 10);
    if (np > 17) e.cacheWrite     = (uint64_t)strtoull(parts[17].c_str(), nullptr, 10);
    if (np > 18) {
      e.cacheWrite1h = (uint64_t)strtoull(parts[18].c_str(), nullptr, 10);
      if (e.cacheWrite1h > e.cacheWrite) e.cacheWrite1h = e.cacheWrite;   // never negative spend
    }
    entries_.push_back(std::move(e));
  }
}

// ---- UsageHistory --------------------------------------------------------------

namespace {
bool histModelOk(const char* m) {
  return m && (!*m || std::strcmp(m, kOtherModel) == 0 || modelKeySafe(m));
}
uint64_t bucketTokens(const DayUsage& e) { return e.tokIn + e.tokOut + e.cacheR + e.cacheW; }
constexpr uint64_t kDayCostMax = (1ULL << 61) - 1;
// Before `cost`'s tokens go into `dst`: its figure grows by theirs, or is dropped when either is not known.
void addCost(DayUsage& dst, const DayCost& cost) {
  const bool empty = bucketTokens(dst) == 0 && dst.calls == 0;
  if (!cost.known || !(empty || dst.cost.known)) {
    dst.cost = DayCost();
    return;
  }
  dst.cost.known = 1;
  dst.cost.micro = minU(kDayCostMax, satAddU(dst.cost.micro, cost.micro));
  dst.cost.est |= cost.est;
  dst.cost.dear |= cost.dear;
}
DayCost keptCost(const SpendPrice* p) {
  DayCost c;
  if (!p) return c;
  c.known = 1;
  c.micro = minU(kDayCostMax, p->micro);
  c.est = p->est;
  c.dear = p->dear;
  return c;
}
void mergeInto(DayUsage& dst, const DayUsage& src) {
  addCost(dst, src.cost);
  dst.tokIn += src.tokIn;
  dst.tokOut += src.tokOut;
  dst.calls += src.calls;
  dst.cacheR += src.cacheR;
  dst.cacheW += src.cacheW;
  dst.cacheW1h += src.cacheW1h;
}
void setModel(DayUsage& e, const char* m) {
  const size_t n = std::strlen(m);
  const size_t k = n < kModelKeyCap - 1 ? n : kModelKeyCap - 1;
  std::memcpy(e.model, m, k);
  e.model[k] = 0;
}
}  // namespace

DayUsage* UsageHistory::find(uint32_t dayKey, const std::string& prov, const char* model) {
  for (auto& e : entries_)
    if (e.dayKey == dayKey && e.prov == prov && std::strcmp(e.model, model) == 0) return &e;
  return nullptr;
}

size_t UsageHistory::countDay(uint32_t dayKey) const {
  size_t n = 0;
  for (const auto& e : entries_)
    if (e.dayKey == dayKey) ++n;
  return n;
}

DayUsage* UsageHistory::push(const std::string& prov, const char* model, uint32_t dayKey) {
  if (entries_.size() >= kMaxEntries) {
    // Evict the OLDEST bucket to make room (the graphs only show recent windows).
    size_t oldest = 0;
    for (size_t i = 1; i < entries_.size(); ++i)
      if (entries_[i].dayKey < entries_[oldest].dayKey) oldest = i;
    entries_.erase(entries_.begin() + (std::ptrdiff_t)oldest);
  }
  entries_.emplace_back();
  DayUsage& d = entries_.back();
  d.dayKey = dayKey;
  d.prov = prov;   // a provider id fits the string's inline buffer: no allocation
  setModel(d, model);
  return &d;
}

// Free one bucket on a full day: the provider with the most buckets that day folds
// its smallest named bucket into its ~other bucket (or, with no ~other bucket yet,
// its two smallest named buckets become one ~other bucket). Provider totals per day
// are unchanged; only model attribution is coarsened.
size_t UsageHistory::countDayProv(uint32_t dayKey, const std::string& prov) const {
  size_t n = 0;
  for (const auto& e : entries_)
    if (e.dayKey == dayKey && e.prov == prov) ++n;
  return n;
}

namespace {
bool isOtherBucket(const DayUsage& e) { return std::strcmp(e.model, kOtherModel) == 0; }

// The two smallest named buckets of (day, prov), as indexes (n = none).
void twoSmallest(const std::vector<DayUsage>& v, uint32_t day, const std::string& prov,
                 size_t& a, size_t& b) {
  const size_t n = v.size();
  a = b = n;
  for (size_t i = 0; i < n; ++i) {
    if (v[i].dayKey != day || v[i].prov != prov || isOtherBucket(v[i])) continue;
    if (a == n || bucketTokens(v[i]) < bucketTokens(v[a])) { b = a; a = i; }
    else if (b == n || bucketTokens(v[i]) < bucketTokens(v[b])) b = i;
  }
}
}  // namespace

bool UsageHistory::foldOnePair(uint32_t dayKey) {
  const DayUsage* busiest = nullptr;   // the provider with the most buckets that day
  size_t most = 0;
  for (const auto& e : entries_) {
    if (e.dayKey != dayKey) continue;
    const size_t n = countDayProv(dayKey, e.prov);
    if (n > most) { most = n; busiest = &e; }
  }
  if (most < 2) return false;
  const std::string prov = busiest->prov;   // a provider id: inline, no allocation
  size_t a, b;
  twoSmallest(entries_, dayKey, prov, a, b);
  if (a == entries_.size()) return false;
  if (DayUsage* other = find(dayKey, prov, kOtherModel)) {
    mergeInto(*other, entries_[a]);
    entries_.erase(entries_.begin() + (std::ptrdiff_t)a);
    return true;
  }
  if (b == entries_.size()) return false;
  mergeInto(entries_[a], entries_[b]);
  setModel(entries_[a], kOtherModel);
  entries_.erase(entries_.begin() + (std::ptrdiff_t)b);
  return true;
}

// The bucket a (day, prov, model) record lands in, creating it within the per-day
// cap: a 13th distinct (prov, model) on a day goes to (day, prov, ~other).
DayUsage* UsageHistory::bucketFor(const std::string& prov, const char* model, uint32_t dayKey) {
  if (DayUsage* e = find(dayKey, prov, model)) return e;
  if (countDay(dayKey) < kMaxPerDay) return push(prov, model, dayKey);
  if (DayUsage* o = find(dayKey, prov, kOtherModel)) return o;
  // No ~other bucket for this provider yet and no room: its smallest named bucket
  // that day becomes it (spend kept, attribution coarsened).
  DayUsage* smallest = nullptr;
  for (auto& e : entries_) {
    if (e.dayKey != dayKey || e.prov != prov) continue;
    if (!smallest || bucketTokens(e) < bucketTokens(*smallest)) smallest = &e;
  }
  if (smallest) {
    setModel(*smallest, kOtherModel);
    return smallest;
  }
  // The provider has no bucket that day at all: fold another provider's pair to
  // make room (only impossible with more than kMaxPerDay providers in one day, when
  // the bucket is created anyway - spend is never dropped).
  foldOnePair(dayKey);
  return push(prov, model, dayKey);
}

void UsageHistory::record(const std::string& prov, const char* model, uint32_t dayKey,
                          const TokenDelta& d, uint32_t calls, const SpendPrice* cost) {
  if (prov.empty() || dayKey == 0) return;   // no sane clock -> no dated bucket
  if (!histModelOk(model)) model = "";       // an unsafe key records unattributed
  if (entries_.capacity() < kMaxEntries) entries_.reserve(kMaxEntries);   // once
  DayUsage* e = bucketFor(prov, model, dayKey);
  addCost(*e, keptCost(cost));
  e->tokIn += d.in;
  e->tokOut += d.out;
  e->calls += calls;
  e->cacheR += d.cacheR;
  e->cacheW += d.cacheW;
  e->cacheW1h += d.cacheW1h < d.cacheW ? d.cacheW1h : d.cacheW;
}

void UsageHistory::keepCosts(uint32_t dayKey, const UsageLedger& L) {
  for (DayUsage& e : entries_) {
    if (e.dayKey != dayKey || e.cost.known) continue;
    const SpendPrice p = L.bucketPrice(e);
    e.cost = keptCost(&p);
  }
}

int UsageHistory::prune(uint32_t todayKey, uint32_t keepDays) {
  if (keepDays == 0) keepDays = 1;
  const uint32_t cutoff = (todayKey > keepDays) ? (todayKey - keepDays) : 0;
  int removed = 0;
  for (size_t i = entries_.size(); i-- > 0;) {
    if (entries_[i].dayKey < cutoff) {
      entries_.erase(entries_.begin() + i);
      ++removed;
    }
  }
  return removed;
}

std::string UsageHistory::serialize() const { return serializeFrom(0); }

uint32_t UsageHistory::newestDay() const {
  uint32_t d = 0;
  for (const auto& e : entries_) d = std::max(d, e.dayKey);
  return d;
}

namespace {
uint64_t dayTokens(const std::vector<DayUsage>& rows, uint32_t day) {
  uint64_t n = 0;
  for (const auto& e : rows)
    if (e.dayKey == day) n += bucketTokens(e);
  return n;
}
void dropDay(std::vector<DayUsage>& rows, uint32_t day) {
  rows.erase(std::remove_if(rows.begin(), rows.end(), [day](const DayUsage& e) { return e.dayKey == day; }), rows.end());
}
}  // namespace

uint32_t UsageHistory::overlayDays(const std::string& s) {
  UsageHistory over;
  over.deserialize(s);
  std::vector<uint32_t> days;
  for (const auto& e : over.entries_)
    if (std::find(days.begin(), days.end(), e.dayKey) == days.end()) days.push_back(e.dayKey);
  if (days.empty()) return 0;
  for (const uint32_t day : days) {
    const bool loadedHasMore = dayTokens(entries_, day) > dayTokens(over.entries_, day);
    dropDay(loadedHasMore ? over.entries_ : entries_, day);
  }
  if (entries_.capacity() < kMaxEntries) entries_.reserve(kMaxEntries);   // once
  for (const auto& e : over.entries_) *push(e.prov, e.model, e.dayKey) = e;   // at the cap the oldest goes
  return *std::min_element(days.begin(), days.end());
}

namespace {
// Field 10: "1234e", micro-USD, then the marks.
void appendCost(std::string& out, const DayCost& c) {
  out.push_back('|');
  appendU64(out, c.micro);
  if (c.est) out.push_back('e');
  if (c.dear) out.push_back('h');
}
DayCost parseCost(const std::string& s) {
  DayCost c;
  if (s.empty() || s[0] < '0' || s[0] > '9') return c;   // no figure: the bucket is priced when asked
  c.known = 1;
  c.micro = minU(kDayCostMax, strtoull(s.c_str(), nullptr, 10));
  c.est = s.find('e') != std::string::npos;
  c.dear = s.find('h') != std::string::npos;
  return c;
}
}  // namespace

std::string UsageHistory::serializeFrom(uint32_t from) const {
  std::string out;
  for (const auto& e : entries_) {
    if (e.dayKey < from) continue;
    if (!out.empty()) out.push_back(';');
    appendU64(out, e.dayKey);
    out.push_back('|'); out += e.prov;
    out.push_back('|'); appendU64(out, e.tokIn);
    out.push_back('|'); appendU64(out, e.tokOut);
    out.push_back('|'); appendU64(out, e.calls);
    // 2026-10 tail (fields 6-8), each present only when it or a later one is set; field 9 the
    // 1-hour part of the writes (E2-FIX6); field 10 what it cost, micro-USD, then "e" (est) and "h" (dear).
    const int tail = e.cost.known ? 5 : e.cacheW1h ? 4 : e.cacheW ? 3 : e.cacheR ? 2 : e.model[0] ? 1 : 0;
    if (tail >= 1) { out.push_back('|'); out += e.model; }
    if (tail >= 2) { out.push_back('|'); appendU64(out, e.cacheR); }
    if (tail >= 3) { out.push_back('|'); appendU64(out, e.cacheW); }
    if (tail >= 4) { out.push_back('|'); appendU64(out, e.cacheW1h); }
    if (tail >= 5) appendCost(out, e.cost);
  }
  return out;
}

void UsageHistory::deserialize(const std::string& s) {
  entries_.clear();
  if (entries_.capacity() < kMaxEntries) entries_.reserve(kMaxEntries);   // once
  size_t i = 0, n = s.size();
  while (i < n) {
    size_t semi = s.find(';', i);
    if (semi == std::string::npos) semi = n;
    std::string group = s.substr(i, semi - i);
    i = semi + 1;
    if (group.empty()) continue;
    std::string parts[10];
    int np = splitBars(group, parts, 10);
    if (np < 5 || parts[1].empty()) continue;   // malformed group -> skip
    if (entries_.size() >= kMaxEntries) break;
    DayUsage d;
    d.dayKey = (uint32_t)strtoul(parts[0].c_str(), nullptr, 10);
    d.prov   = parts[1];
    d.tokIn  = (uint64_t)strtoull(parts[2].c_str(), nullptr, 10);
    d.tokOut = (uint64_t)strtoull(parts[3].c_str(), nullptr, 10);
    d.calls  = (uint32_t)strtoul(parts[4].c_str(), nullptr, 10);
    if (np > 5 && histModelOk(parts[5].c_str())) setModel(d, parts[5].c_str());
    if (np > 6) d.cacheR = (uint64_t)strtoull(parts[6].c_str(), nullptr, 10);
    if (np > 7) d.cacheW = (uint64_t)strtoull(parts[7].c_str(), nullptr, 10);
    if (np > 8) d.cacheW1h = (uint64_t)strtoull(parts[8].c_str(), nullptr, 10);
    if (d.cacheW1h > d.cacheW) d.cacheW1h = d.cacheW;
    d.cost = parseCost(parts[9]);
    if (d.dayKey == 0) continue;
    entries_.push_back(std::move(d));
  }
}

size_t historyEntryJson(const DayUsage& e, const SpendPrice& cost, bool first, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  int n = snprintf(out, cap, "%s{\"d\":%lu,\"prov\":\"%.15s\",\"in\":%llu,\"out\":%llu,\"calls\":%lu",
                   first ? "" : ",", (unsigned long)e.dayKey, e.prov.c_str(),
                   (unsigned long long)e.tokIn, (unsigned long long)e.tokOut,
                   (unsigned long)e.calls);
  if (n < 0 || (size_t)n >= cap) return 0;
  size_t off = (size_t)n;
  auto more = [&](int k) {
    if (k < 0 || off + (size_t)k >= cap) return false;
    off += (size_t)k;
    return true;
  };
  if (e.model[0] && !more(snprintf(out + off, cap - off, ",\"m\":\"%s\"", e.model))) return 0;
  // The cache counters, each only when set (cw1h: the 1-hour part of the writes, lane E2-PRC1).
  // What it cost (c, micro-USD), e: an estimate, h: no known model or price, the provider's highest price.
  const std::pair<const char*, uint64_t> cache[] = {{"cr", e.cacheR}, {"cw", e.cacheW}, {"cw1h", e.cacheW1h},
                                                    {"c", cost.micro}, {"e", cost.est}, {"h", cost.dear}};
  for (const auto& c : cache)
    if (c.second && !more(snprintf(out + off, cap - off, ",\"%s\":%llu", c.first, (unsigned long long)c.second)))
      return 0;
  if (!more(snprintf(out + off, cap - off, "}"))) return 0;
  return off;
}

// ---- bounded attribution (v4.5.14) -----------------------------------------------

size_t UsageLedger::pruneTags(const std::function<bool(const std::string& tag)>& keep) {
  if (!keep) return 0;
  const size_t before = tags_.size();
  tags_.erase(std::remove_if(tags_.begin(), tags_.end(),
                             [&](const TagUsage& t) { return !keep(t.tag); }),
              tags_.end());
  return before - tags_.size();
}

size_t UsageLedger::fitSerialized(size_t maxBytes,
                                  const std::function<bool(const std::string& tag)>& keep) {
  if (serialize().size() < maxBytes) return 0;
  size_t dropped = pruneTags(keep);
  while (!tags_.empty() && serialize().size() >= maxBytes) {
    auto smallest = std::min_element(tags_.begin(), tags_.end(),
                                     [](const TagUsage& a, const TagUsage& b) {
                                       return a.tokIn + a.tokOut < b.tokIn + b.tokOut;
                                     });
    tags_.erase(smallest);
    ++dropped;
  }
  return dropped;
}

}  // namespace orch
}  // namespace nimbus
