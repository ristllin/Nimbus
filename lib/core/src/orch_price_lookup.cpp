// The one price lookup (nimbus/orch/price_lookup.h; lane E2-PRC1).
#include "nimbus/orch/price_lookup.h"

#include <cstring>

#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/price_file.h"   // lane E2-PRC2: the signed price file's rows
#ifndef NIMBUS_PRICE_FILE
#error "price_file.h defines NIMBUS_PRICE_FILE: an #if on it must never read an undefined name as 0"
#endif

namespace nimbus {
namespace orch {

const char* rateSrcName(RateSrc s) {
  switch (s) {
    case RateSrc::Owner:          return "owner";
    case RateSrc::Router:         return "router";
    case RateSrc::Provider:       return "provider";
    case RateSrc::PriceFile:      // a list price like the table's: the page and the tools show it '~'
    case RateSrc::BuiltinModel:
    case RateSrc::BuiltinProv:
    case RateSrc::UnknownHighest: return "est";
    case RateSrc::None:           break;
  }
  return "none";
}

namespace {

// Pick one field through the tiers: the first non-zero value wins.
void pick(uint64_t& v, RateSrc& src, uint64_t cand, RateSrc candSrc) {
  if (v == 0 && cand != 0) {
    v = cand;
    src = candSrc;
  }
}

// Saturating arithmetic (the ledger's mulSat pattern): a huge owner or provider price never wraps
// into a cheap one (review F1: 3,689,348,815 cents per 1M wrapped the long tier to 0.013 USD).
uint64_t mulSat(uint64_t a, uint64_t b) { return a && b > UINT64_MAX / a ? UINT64_MAX : a * b; }
// ceil(a * b / d), saturating; exact while a * b fits.
uint64_t mulDivCeil(uint64_t a, uint64_t b, uint64_t d) {
  if (!d) return 0;
  const uint64_t p = mulSat(a, b);
  if (p == UINT64_MAX) {
    const uint64_t q = mulSat(a / d + 1, b);   // never below the true value
    return q;
  }
  return p / d + (p % d ? 1 : 0);
}
uint64_t sharePrice(uint64_t in, uint16_t permille) { return mulDivCeil(in, permille, 1000); }
uint64_t orShare(uint64_t own, uint64_t in, uint16_t permille) { return own ? own : sharePrice(in, permille); }

// The slot a (provider, model key) is priced from (a Cumulo key reads its upstream's rows).
struct SlotOf {
  char        up[kModelKeyCap];
  const char* bare = "";
  const char* slot = nullptr;
  SlotOf(const char* prov, const char* key) { slot = builtinSlotFor(prov, key, &bare, up); }
};

// The row pricing (provider, model key) and where it came from: the built-in row, or the signed price
// file's (lane E2-PRC2). A model no built-in row prices (exactly or by the version-suffix rule) takes the file's
// row whatever its date: the main use. A model a built-in row prices takes the file's row only when the file is
// NEWER than the table and the file's row is at least as specific (the review of da57a4607: a longer, dated
// family in an older file never beats the table; its 1/10x..10x bound is the parser's, price_file.h).
struct RowPick {
  const BuiltinPrice* row = nullptr;
  RateSrc             src = RateSrc::BuiltinModel;
};
RowPick modelRow(const char* prov, const char* key) {
  RowPick p;
  if (!key || !*key) return p;
  p.row = builtinModelPrice(prov, key);
#if NIMBUS_PRICE_FILE
  const PriceFile* f = activePriceFile();
  if (!f) return p;
  const SlotOf s(prov, key);
  size_t fl = 0;
  const BuiltinPrice* fr = priceFileRow(*f, s.slot, s.bare, &fl);
  const size_t bl = p.row ? std::strlen(p.row->family) : 0;
  if (fr && (!p.row || (fl >= bl && priceFileNewer(*f)))) {
    p.row = fr;
    p.src = RateSrc::PriceFile;
  }
#endif
  return p;
}

// Every field of a row, its cache columns resolved by the slot's stated share.
EffRate rowRate(const BuiltinPrice& row, const char* slot, RateSrc src) {
  const CacheShare& sh = cacheShareOf(slot);
  EffRate r;
  r.in = row.microIn;
  r.out = row.microOut;
  r.cacheR = orShare(row.microCacheR, r.in, sh.readPermille);
  r.cacheW = orShare(row.microCacheW, r.in, sh.write5mPermille);
  r.cacheW1h = orShare(row.microCacheW1h, r.in, sh.write1hPermille);
  r.srcIn = row.microIn ? src : RateSrc::None;
  r.srcOut = row.microOut ? src : RateSrc::None;
  return r;
}

// One cache field's highest share among the rows a model with no row is priced from, as a
// ratio num/den of the input price (never under the slot's stated share).
struct Share {
  uint64_t num, den;
};
Share highestShare(const char* from, bool anySlot, uint64_t EffRate::*field) {
  const CacheShare& sh = cacheShareOf(from);
  Share best{0, 1};
  auto offer = [&best](uint64_t num, uint64_t den) {
    if (den && num * best.den > best.num * den) best = Share{num, den};
  };
  for (const BuiltinPrice& p : kBuiltinPrices) {
    if (!p.microIn || (!anySlot && std::strcmp(p.slot, from) != 0)) continue;
    const EffRate r = rowRate(p, p.slot, RateSrc::BuiltinModel);
    offer(r.*field, r.in);
  }
  const uint16_t floor = field == &EffRate::cacheR ? sh.readPermille
                         : field == &EffRate::cacheW ? sh.write5mPermille
                                                     : sh.write1hPermille;
  offer(floor, 1000);
  return best;
}

// The cache prices of a model with no row: the highest share of its slot (every slot for an
// unknown Cumulo upstream or a paid custom endpoint) at the input price in use.
void highestCacheFrom(const char* from, EffRate& r) {
  if (!from) return;
  const bool anySlot = std::strcmp(from, "cumulo") == 0 || isCustomSlot(from);
  for (uint64_t EffRate::*f : {&EffRate::cacheR, &EffRate::cacheW, &EffRate::cacheW1h}) {
    const Share s = highestShare(from, anySlot, f);
    r.*f = mulDivCeil(r.in, s.num, s.den);
  }
}

// The slot's stated share of the input price, every cache field.
void applyShares(const char* slot, EffRate& r) {
  const CacheShare& sh = cacheShareOf(slot);
  r.cacheR = sharePrice(r.in, sh.readPermille);
  r.cacheW = sharePrice(r.in, sh.write5mPermille);
  r.cacheW1h = sharePrice(r.in, sh.write1hPermille);
}

void unknownCache(const char* prov, const char* model, EffRate& r) {
  char up[kModelKeyCap];
  highestCacheFrom(builtinUnknownSlot(prov, model, up), r);
}

// Fill the cache prices once the input price is settled.
void resolveCache(const char* prov, const char* model, const ModelRate* owner, const BuiltinPrice* row,
                  EffRate& r) {
  if (!r.in) return;
  const SlotOf s(prov, model);
  if ((r.srcIn == RateSrc::BuiltinModel || r.srcIn == RateSrc::PriceFile) && row) {
    const EffRate b = rowRate(*row, s.slot, r.srcIn);
    r.cacheR = b.cacheR;
    r.cacheW = b.cacheW;
    r.cacheW1h = b.cacheW1h;
  } else if (r.srcIn == RateSrc::UnknownHighest) {
    unknownCache(prov, model, r);
  } else {
    applyShares(s.slot, r);
  }
  // The owner's cache prices win whenever set, whoever priced the input (review F5: a cache-only
  // owner price was stored and shown but never charged).
  if (!owner) return;
  if (owner->microCacheR) r.cacheR = owner->microCacheR;
  if (owner->microCacheW5m) r.cacheW = owner->microCacheW5m;
  if (owner->microCacheW1h) r.cacheW1h = owner->microCacheW1h;
}

// Input and output through the tiers.
EffRate resolveRate(const char* prov, const char* model, const PriceTiers& t, const ModelRate* owner,
                    const RowPick& rp) {
  const BuiltinPrice* row = rp.row;
  EffRate r;
  if (owner) {
    pick(r.in, r.srcIn, owner->microIn, RateSrc::Owner);
    pick(r.out, r.srcOut, owner->microOut, RateSrc::Owner);
  }
  if (t.models && std::strcmp(prov, "cumulo") == 0)
    if (const ModelRate* rt = t.models->routerRate(prov, model)) {
      pick(r.in, r.srcIn, rt->microIn, RateSrc::Router);
      pick(r.out, r.srcOut, rt->microOut, RateSrc::Router);
    }
  pick(r.in, r.srcIn, t.provIn, RateSrc::Provider);
  pick(r.out, r.srcOut, t.provOut, RateSrc::Provider);
  if (row) {
    pick(r.in, r.srcIn, row->microIn, rp.src);
    pick(r.out, r.srcOut, row->microOut, rp.src);
  } else if (*model) {
    uint32_t hiIn = 0, hiOut = 0;
    builtinUnknownPrice(prov, model, hiIn, hiOut);
    pick(r.in, r.srcIn, hiIn, RateSrc::UnknownHighest);
    pick(r.out, r.srcOut, hiOut, RateSrc::UnknownHighest);
  }
  if (const BuiltinPrice* b = builtinDefaultPrice(prov, model)) {
    pick(r.in, r.srcIn, b->microIn, RateSrc::BuiltinProv);
    pick(r.out, r.srcOut, b->microOut, RateSrc::BuiltinProv);
  }
  return r;
}

// One field of the long tier: the price in use scaled as the ":long" row is to the row.
uint64_t scaled(uint64_t use, uint64_t longRow, uint64_t baseRow) {
  if (!baseRow) return longRow;
  const uint64_t v = mulDivCeil(use, longRow, baseRow);
  return v < use ? use : v;   // a long tier never bills under the price in use
}

// The long tier of a row with one: its ":long" row, scaled by the price in use.
// The rate of (provider, model key) through the tiers, its cache prices resolved; no long tier.
EffRate ownRate(const char* prov, const char* model, const PriceTiers& t) {
  const ModelRate* owner = t.models ? t.models->ownerRate(prov, model) : nullptr;
  const RowPick rp = modelRow(prov, model);
  EffRate r = resolveRate(prov, model, t, owner, rp);
  resolveCache(prov, model, owner, rp.row, r);
  return r;
}

// "<model>:long" into `out` (kModelKeyCap bytes); false when it cannot grow.
bool longKeyOf(const char* model, char* out) {
  const size_t kl = std::strlen(model), sl = std::strlen(kLongTierSuffix);
  if (kl + sl >= kModelKeyCap) return false;
  std::memcpy(out, model, kl);
  std::memcpy(out + kl, kLongTierSuffix, sl + 1);
  return true;
}

void longTier(const char* prov, const char* model, const PriceTiers& t, const BuiltinPrice* row, PriceRow& p) {
  char key[kModelKeyCap];
  if (!row || !row->longOver || !longKeyOf(model, key)) return;
  if (t.models && t.models->ownerRate(prov, key)) {   // the owner priced the tier itself (review finding 1)
    p.longOver = row->longOver;
    p.longRate = ownRate(prov, key, t);
    return;
  }
  const BuiltinPrice* lr = modelRow(prov, key).row;
  if (!lr || !lr->microIn || !lr->microOut) return;
  const SlotOf s(prov, model);
  const EffRate b = rowRate(*row, s.slot, RateSrc::BuiltinModel);
  const EffRate l = rowRate(*lr, s.slot, RateSrc::BuiltinModel);
  const EffRate& u = p.rate;
  p.longOver = row->longOver;
  p.longRate.in = scaled(u.in, l.in, b.in);
  p.longRate.out = scaled(u.out, l.out, b.out);
  p.longRate.cacheR = scaled(u.cacheR, l.cacheR, b.cacheR);
  p.longRate.cacheW = scaled(u.cacheW, l.cacheW, b.cacheW);
  p.longRate.cacheW1h = scaled(u.cacheW1h, l.cacheW1h, b.cacheW1h);
  p.longRate.srcIn = u.srcIn;
  p.longRate.srcOut = u.srcOut;
}

// "<base>:long" with a base whose row has a tier: copied into `base` (kModelKeyCap bytes).
}  // namespace

// The ledger's tier is the request budget's (orch_request_budget.cpp reads the same priceFor longOver): a tier
// exists only when its ":long" row prices it (review of be51a8c54, finding 1).
bool longTierKey(const char* prov, const char* key, uint32_t promptTokens, char* out) {
  const uint32_t over = priceFor(prov, key, PriceTiers{}).longOver;
  return over && promptTokens > over && longKeyOf(key, out);
}

namespace {

bool longKeyBase(const char* prov, const char* model, char* base) {
  const size_t ml = std::strlen(model), sl = std::strlen(kLongTierSuffix);
  if (ml <= sl || std::strcmp(model + ml - sl, kLongTierSuffix) != 0 || ml - sl >= kModelKeyCap) return false;
  std::memcpy(base, model, ml - sl);
  base[ml - sl] = 0;
  // The tier's own row must exist (longTier's rule); else "<base>:long" is an unpriced key and takes the
  // fail-closed unknown-model price, never the zero of a tier that has no row.
  const BuiltinPrice* row = modelRow(prov, base).row;
  const BuiltinPrice* lr = modelRow(prov, model).row;
  return row && row->longOver && lr && lr->microIn && lr->microOut;
}

PriceRow priceOwn(const char* prov, const char* model, const PriceTiers& t) {
  PriceRow p;
  p.rate = ownRate(prov, model, t);
  longTier(prov, model, t, modelRow(prov, model).row, p);
  return p;
}

}  // namespace

PriceRow priceFor(const char* prov, const char* model, const PriceTiers& t) {
  if (!prov) prov = "";
  if (!model) model = "";
  char base[kModelKeyCap];
  const bool ownLong = t.models && t.models->ownerRate(prov, model);
  if (!ownLong && longKeyBase(prov, model, base)) {
    const PriceRow b = priceOwn(prov, base, t);
    PriceRow p;
    p.rate = b.longRate;
    return p;
  }
  return priceOwn(prov, model, t);
}

void resolveCacheShares(const char* prov, EffRate& r) {
  if (!r.in) return;
  const SlotOf s(prov, "");
  const CacheShare& sh = cacheShareOf(s.slot);
  if (!r.cacheR) r.cacheR = sharePrice(r.in, sh.readPermille);
  if (!r.cacheW) r.cacheW = sharePrice(r.in, sh.write5mPermille);
  if (!r.cacheW1h) r.cacheW1h = sharePrice(r.in, sh.write1hPermille);
}

EffRate builtinHighestRate(const char* prov) {
  EffRate r;
  uint32_t in = 0, out = 0;
  builtinHighestPrice(prov, in, out);
  r.in = in;
  r.out = out;
  r.srcIn = in ? RateSrc::BuiltinModel : RateSrc::None;
  r.srcOut = out ? RateSrc::BuiltinModel : RateSrc::None;
  return r;
}

void highestCacheShares(const char* prov, EffRate& r) {
  if (r.in) highestCacheFrom(prov, r);
}

uint64_t builtinCallRate(const char* prov) {
  const BuiltinPrice* b = builtinSlotDefault(prov);
  return b ? b->microPerKCalls : 0;
}

namespace {
PriceSourceFn g_source = nullptr;   // set once at boot (the device's ledger), read on any task
}  // namespace

void setPriceSource(PriceSourceFn fn) { g_source = fn; }

PriceRow priceOf(const std::string& prov, const std::string& model) {
  if (g_source) return g_source(prov, model);
  return priceFor(prov.c_str(), model.c_str(), PriceTiers{});
}

const char* priceFamily(const char* prov, const char* model) {
  const BuiltinPrice* row = builtinModelPrice(prov, model);
  return row ? row->family : nullptr;
}

uint64_t rankPriceOf(const PriceRow& p) {
  auto own = [](RateSrc s) { return s != RateSrc::None && s != RateSrc::BuiltinProv && s != RateSrc::UnknownHighest; };
  const EffRate& r = p.rate;
  if (!own(r.srcIn) || !own(r.srcOut)) return UINT64_MAX;
  return r.in > UINT64_MAX - r.out ? UINT64_MAX - 1 : r.in + r.out;
}

}  // namespace orch
}  // namespace nimbus
