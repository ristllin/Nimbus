#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "nimbus/orch/model_ledger.h"   // ModelLedger, ModelRate: the owner's and the router's prices

// The ONE price lookup (lane E2-PRC1, v6.1.0 item P1). Every reader of a model's price calls it:
// the per-turn line and its guards (plain::headRatesFor), the ledger and every money stop
// (UsageLedger::effectiveRate), the price the owner sees (the model list, the Prices table), the
// default-model pick (roleDefaultModel), the cheapest-model ranking and the request budget's
// price tier. Before it, six readers kept their own rules and disagreed on a model with no row
// (2.5x low on the turn line, the highest row on the ledger, "none" on the page).
// Portable (NO Arduino), allocation-free, no lock and no file: it runs on any task.
//
// Order, field by field (input and output resolve separately, the first non-zero wins):
//   the owner's model price -> the Cumulo router's price (cumulo keys) -> the owner's
//   provider price -> the signed price file's row (lane E2-PRC2, nimbus/orch/price_file.h: only when
//   the file is newer than the built-in table, or the table has no row for the model) -> the
//   built-in model row -> for a named model with no row: the HIGHEST
//   built-in price of its slot (fail-closed money) -> the slot's built-in default ("*").
// Cache prices are always resolved (never 0 while the input price is set): the owner's own
// cache fields when the owner priced the input, the row's columns when the row priced it, else
// the slot's stated share of the input price (kCacheShares); a model with no row takes the
// HIGHEST share any row of its slot bills, so its cached tokens never read cheaper either.
// The long-prompt tier (claude-haiku-5-5 over 100K tokens) is the row's ":long" row scaled by
// the price in use, field by field, so an owner price on the model reaches its tier too.

namespace nimbus {
namespace orch {

// Where a resolved price came from, strongest first. 0 in any tier means "unset" and the next
// tier is asked.
enum class RateSrc : uint8_t {
  None = 0,         // nothing priced it
  Owner,            // the owner's price for this model
  Router,           // the Cumulo router's price (cumulo keys only, verify harvest)
  Provider,         // the owner's provider fallback (centsPerM x 10000)
  PriceFile,        // the signed price file's row (lane E2-PRC2; shown '~': a list price like the table's)
  BuiltinModel,     // built-in row for this model (always shown '~')
  BuiltinProv,      // built-in provider default (always shown '~')
  UnknownHighest,   // a model with no row: its slot's highest built-in price (shown '~')
};
// Wire name for the UI badge: "owner" | "router" | "provider" | "est" (the price file's row too) | "none".
const char* rateSrcName(RateSrc s);
inline bool rateSrcIsEstimate(RateSrc s) {
  return s == RateSrc::PriceFile || s == RateSrc::BuiltinModel || s == RateSrc::BuiltinProv || s == RateSrc::UnknownHighest;
}

// A resolved price: micro-USD per 1M tokens (u64 so the provider tier's cents x 10000 never
// wraps). cacheR, cacheW (the 5-minute write) and cacheW1h: set by priceFor and by the ledger's fold
// rates (resolveCacheShares, highestCacheShares); the ledger bills exactly these, so every rate it
// prices with comes through this lookup.
struct EffRate {
  uint64_t in = 0, out = 0;
  uint64_t cacheR = 0, cacheW = 0, cacheW1h = 0;
  RateSrc  srcIn = RateSrc::None, srcOut = RateSrc::None;
  bool approx() const { return rateSrcIsEstimate(srcIn) || rateSrcIsEstimate(srcOut); }
  // One badge for the pair: the weakest tier that priced a field (an estimate in either field
  // marks the whole price '~'); None only when neither field is priced.
  RateSrc src() const {
    if (srcIn == RateSrc::None) return srcOut;
    if (srcOut == RateSrc::None) return srcIn;
    return srcIn > srcOut ? srcIn : srcOut;
  }
};

// A model's whole price: its rate and its long-prompt tier.
struct PriceRow {
  EffRate  rate;
  uint32_t longOver = 0;   // a request whose whole prompt is over it bills at longRate (0: none)
  EffRate  longRate;
};

// The owner's and the router's prices (nullptr: none) and the owner's provider price.
struct PriceTiers {
  const ModelLedger* models = nullptr;
  uint64_t provIn = 0, provOut = 0;   // micro-USD per 1M tokens; 0 = unset
};

// The price of (provider, model key). An empty model is the provider's default. A key ending in
// kLongTierSuffix is its base model's long tier (unless the owner priced that key itself).
PriceRow priceFor(const char* prov, const char* model, const PriceTiers& tiers);

// The device's prices (its ledger: the owner's and the router's prices) for any reader that
// cannot reach the ledger itself (the engine's turn line). With none registered, the built-in
// layer (priceFor with no tiers). The device registers its ledger once; the source takes the
// ledger's own lock, so a caller never holds that lock.
using PriceSourceFn = PriceRow (*)(const std::string& prov, const std::string& model);   // nullptr: none
void setPriceSource(PriceSourceFn fn);
PriceRow priceOf(const std::string& prov, const std::string& model);

// The ledger's fold rates (spend no model is known for: earlier usage, "~other"), from the same
// tables and shares as priceFor (review finding 3):
//   resolveCacheShares  fills each unset cache price at the slot's stated share of r.in;
//   builtinHighestRate  the highest built-in input and output of any row `prov` is priced from;
//   highestCacheShares  every cache price at the highest share any of those rows bills;
//   builtinCallRate     the slot's built-in price per 1000 calls (search).
void resolveCacheShares(const char* prov, EffRate& r);
EffRate builtinHighestRate(const char* prov);
void highestCacheShares(const char* prov, EffRate& r);
uint64_t builtinCallRate(const char* prov);

// The key a request's spend files under when its prompt is over the model's size tier: "<key>:long" (out:
// kModelKeyCap bytes), from the same row priceFor reads (the price file's included). False when there is no tier,
// the prompt is within it, or the key cannot grow (out untouched).
bool longTierKey(const char* prov, const char* key, uint32_t promptTokens, char* out);

// The built-in row family pricing (provider, model key), or nullptr (no row of its own). For
// the default-model classes (model_defaults.h), not a price.
const char* priceFamily(const char* prov, const char* model);
// The list price a model is ranked by: input plus output of its own price (owner, router,
// provider or its row); UINT64_MAX when only an estimate for another model prices it (a model
// with no row, the provider default), so an unknown model is never the cheapest.
uint64_t rankPriceOf(const PriceRow& p);

}  // namespace orch
}  // namespace nimbus
