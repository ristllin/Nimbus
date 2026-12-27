#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

#include "nimbus/orch/model_key.h"
#include "nimbus/orch/router_route.h"   // kRouterDefaultUpstream

// Built-in price estimates (owner 2026-10-13: per-model prices). Portable, in flash
// (constexpr), and ALWAYS shown as an estimate ('~'): they are what an unpriced model
// costs until the owner enters a price or the Cumulo router reports one.
//
// Seeded from the Cumulo router's MODEL_PRICES seed (cumulo-nimbus
// packages/shared/src/router.ts) for every cold-start id in model_choices.h, plus
// gpt-4o-mini (vision, image scans) and text-embedding-3-small (memory embeddings).
// Units: micro-USD per 1M tokens (the router's own unit), micro-USD per 1000 calls.
// A per-slot '*' row is that provider's default for any other model: it carries the
// per-provider defaults the web page used to hold client-side (openai 2.5/10,
// anthropic 3/15, mistral 2/6, zai glm-5.3 1.4/4.4, tavily $8 per 1000 searches).
// A custom endpoint has no row of its own: one on a paid host is estimated at the
// highest price of every row (builtinCustomPaidRow) until the owner prices it, and
// one on the device's own network (a LAN model, often free) costs nothing.

namespace nimbus {
namespace orch {

// The table's date, a full ISO date (lane E2-PRC2): a signed price file replaces a row of this
// table only when the file's own date is NEWER (price_file.h), compared as text. Bump it with
// every price change; tools/release/gen_price_file.py stamps the file with it.
inline constexpr const char* kBuiltinPricesAsOf = "2026-12-22";

// A model row's request-size tier (claude-haiku-5-5 bills a request whose prompt is
// over 100K tokens at its own, higher rates): the spend of such a request files under
// "<model>:long", a row of its own (TurnSpend::add).
inline constexpr const char* kLongTierSuffix = ":long";

struct BuiltinPrice {
  const char* slot;        // provider slot ("openai", ..., "tavily")
  const char* family;      // model family, or "*" for the provider default
  uint32_t    microIn;     // micro-USD per 1M input tokens
  uint32_t    microOut;    // micro-USD per 1M output tokens
  uint32_t    microPerKCalls;   // micro-USD per 1000 calls (search providers)
  // Prompt-cache rates (owner ruling R4, 16 Oct 2026): micro-USD per 1M cached
  // (read) tokens, 5-minute written and 1-hour written input tokens. 0 = the slot's
  // stated share of the input rate (kCacheShares; priceFor resolves it).
  uint32_t    microCacheR = 0;
  uint32_t    microCacheW = 0;
  uint32_t    microCacheW1h = 0;
  // A request whose prompt is OVER this many tokens bills at the "<family>:long" row
  // (0 = no size tier).
  uint32_t    longOver = 0;
  const char* note = nullptr;   // shown beside the estimate (a promotional price, ...)
};

// Prices are list prices as of kBuiltinPricesAsOf. Where a provider runs a time-
// limited promotion, the row keeps the regular price (fail-closed money: an estimate
// never reads cheaper than the bill once the promotion ends) and says so in `note`.
inline constexpr BuiltinPrice kBuiltinPrices[] = {
    {"openai", "gpt-6-astra", 10000000, 50000000, 0},
    {"openai", "gpt-6-sol", 2000000, 10000000, 0},
    {"openai", "gpt-6.1-sol", 2000000, 10000000, 0},
    {"openai", "gpt-6-luna", 100000, 500000, 0},
    // The gpt-5.6 alias routes to gpt-5.6-sol: one price, cache read $0.50, write $6.25.
    // (developers.openai.com/api/docs/pricing, 22 Dec 2026; the $4 / $20 promotion is over.)
    {"openai", "gpt-5.6", 5000000, 30000000, 0, 500000, 6250000},
    {"openai", "gpt-5.6-sol", 5000000, 30000000, 0, 500000, 6250000},
    {"openai", "gpt-5.6-terra", 2000000, 12000000, 0},
    {"openai", "gpt-5.6-luna", 200000, 1200000, 0},
    {"openai", "o4-mini-deep-research", 2000000, 8000000, 0},
    {"openai", "gpt-4o-mini", 150000, 600000, 0},
    {"openai", "text-embedding-3-small", 20000, 0, 0},
    // Lane DEF: the paid calls outside a turn (seam_meter.h) price their reported usage
    // here. gpt-image-1 input at its image-input rate (text input is half), output
    // tokens are the image; gpt-4o-mini-transcribe input at its audio rate.
    {"openai", "gpt-image-1", 10000000, 40000000, 0},
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    // Lane E2-ABL1, OpenAI's price page (27 Dec 2026): a picture's text in at 5 USD, the picture out at 30 USD.
    {"openai", "gpt-image-2.5-flare", 5000000, 30000000, 0},
    {"openai", "gpt-image-2.5-sunburst", 5000000, 30000000, 0},
    {"openai", "gpt-image-2.6-flare", 5000000, 30000000, 0},
    {"openai", "gpt-image-2.6-sunburst", 5000000, 30000000, 0},
#endif
    {"openai", "gpt-4o-mini-transcribe", 3000000, 5000000, 0},
    {"openai", "*", 2500000, 10000000, 0},
    // Anthropic list prices (platform.claude.com/docs/en/about-claude/pricing, re-read 22 Dec
    // 2026, lane E2-MDL1: every row as the page): input, output, cache read, 5-minute write,
    // 1-hour write. Reads are 0.025x on Fable 5.x, 0.05x on Opus and Sonnet 5.5 and 5.6,
    // 0.1x on the rest; writes 1.25x (5 minutes) and 2x (1 hour) everywhere.
    {"anthropic", "claude-fable-5-2", 8000000, 40000000, 0, 200000, 10000000, 16000000},
    {"anthropic", "claude-fable-5-1", 10000000, 50000000, 0, 250000, 12500000, 20000000},
    {"anthropic", "claude-opus-5-6", 4000000, 20000000, 0, 200000, 5000000, 8000000},
    {"anthropic", "claude-opus-5-5", 4000000, 20000000, 0, 200000, 5000000, 8000000},
    {"anthropic", "claude-opus-5", 5000000, 25000000, 0, 500000, 6250000, 10000000},
    {"anthropic", "claude-sonnet-5-6", 2000000, 10000000, 0, 100000, 2500000, 4000000},
    {"anthropic", "claude-sonnet-5-5", 2000000, 10000000, 0, 100000, 2500000, 4000000},
    {"anthropic", "claude-sonnet-5", 2000000, 10000000, 0, 200000, 2500000, 4000000},
    // A prompt over 100K tokens (input plus cache reads and writes) bills the whole
    // request at the ":long" row.
    {"anthropic", "claude-haiku-5-5", 100000, 500000, 0, 10000, 125000, 200000, 100000},
    {"anthropic", "claude-haiku-5-5:long", 500000, 2500000, 0, 50000, 625000, 1000000},
    {"anthropic", "claude-haiku-4-5", 1000000, 5000000, 0},
    {"anthropic", "*", 3000000, 15000000, 0},
    // Large 4 (docs.mistral.ai/models/mistral-large-4-0, 22 Dec 2026: $0.70 / $2.10, cached $0.07, no
    // promotion named) under each id its page lists: it answers as mistral-large-4, and mistral-large
    // prices mistral-large-latest. Small 4 (mistral-small-4-0-26-03, same day): $0.15 / $0.60. The
    // Medium page states no price any more (deprecated): the row is the last one read.
    {"mistral", "mistral-large-4-0", 700000, 2100000, 0},
    {"mistral", "mistral-large-4", 700000, 2100000, 0},
    {"mistral", "mistral-large", 700000, 2100000, 0},
    {"mistral", "mistral-medium", 1500000, 7500000, 0},
    {"mistral", "mistral-small", 150000, 600000, 0},
    {"mistral", "mistral-embed", 100000, 0, 0},        // lane DEF: memory embeddings
    {"mistral", "mistral-moderation", 100000, 0, 0},   // lane DEF: the message classifier
    {"mistral", "*", 2000000, 6000000, 0},
    // Cached input $0.26, $0.03 on Flash (docs.z.ai/guides/overview/pricing, 22 Dec 2026; the 15 Nov
    // z100_repeat leg measured $0.26). Z.ai's cached tokens leave the input count for every model
    // (usage_ledger.cpp, Included), so every Z.ai row carries a cache-read rate (fail-closed money:
    // never the 0.1x default, which reads 46 percent low on glm-5.3; test_orch_usage_ledger pins it).
    {"zai", "glm-5.3", 1400000, 4400000, 0, 260000},
    {"zai", "glm-5.2", 1400000, 4400000, 0, 260000},
    {"zai", "glm-5.3-flash", 150000, 500000, 0, 30000},
    {"zai", "*", 1400000, 4400000, 0, 260000},
    {"tavily", "*", 0, 0, 8000000},
};
inline constexpr size_t kBuiltinPriceCount = sizeof(kBuiltinPrices) / sizeof(kBuiltinPrices[0]);

// The stated cache share of each slot: what a price with no cache column of its own bills
// for a cached read, a 5-minute write and a 1-hour write, in per-mille of its input price
// (rounded up). Every row either names its cache columns or its slot is listed here
// (tools/model_id_lint.py checks it); any other slot (a custom endpoint) takes kDefaultCacheShare.
struct CacheShare {
  const char* slot;
  uint16_t    readPermille, write5mPermille, write1hPermille;
};
inline constexpr CacheShare kDefaultCacheShare = {"*", 100, 1250, 2000};
inline constexpr CacheShare kCacheShares[] = {
    {"openai", 100, 1250, 2000},      // the provider's cached-input rule as the ledger counts it
    {"anthropic", 100, 1250, 2000},   // pricing page: 0.1x read, 1.25x (5 minutes), 2x (1 hour)
    {"mistral", 100, 1250, 2000},
    // Z.ai: the highest cached share its price page has (Flash, 0.2x; glm-5.3 is 0.186x), so a
    // provider or router price, earlier usage and "~other" never read cached tokens at the 0.1x
    // that is 46 percent low there (Z.ai's cached tokens leave the input count).
    {"zai", 200, 1250, 2000},
    {"tavily", 100, 1250, 2000},      // calls only: no tokens
};
inline const CacheShare& cacheShareOf(const char* slot) {
  if (slot)
    for (const CacheShare& c : kCacheShares)
      if (std::strcmp(c.slot, slot) == 0) return c;
  return kDefaultCacheShare;
}

// ---- the custom endpoint (fail-closed money) ---------------------------------------
// A custom endpoint is any OpenAI-compatible host the owner names: a model on their own
// network (often free) or a paid service (OpenRouter, Together, ...) whose prices the
// device cannot know. The device classifies the configured base URL
// (customEndpointIsLocal, spend_guard.h) and sets this switch; until it has, and for any
// host that is not on its own network, the endpoint is PAID: every token it reports is
// estimated at the highest built-in price of any provider, never 0, so its spend reaches
// the monthly ceiling. An owner price for the model (Usage > Prices) wins over it.
inline std::atomic<bool>& customEndpointPaidSwitch() {
  static std::atomic<bool> paid{true};
  return paid;
}
inline void setCustomEndpointPaid(bool paid) { customEndpointPaidSwitch().store(paid); }
inline bool customEndpointPaid() { return customEndpointPaidSwitch().load(); }
inline bool isCustomSlot(const char* slot) { return slot && std::strcmp(slot, "custom") == 0; }

// The paid custom endpoint's estimate: per field, the highest price of every row.
inline const BuiltinPrice* builtinCustomPaidRow() {
  static const BuiltinPrice row = [] {
    BuiltinPrice r{"custom", "*", 0, 0, 0};
    for (const BuiltinPrice& p : kBuiltinPrices) {
      if (p.microIn > r.microIn) r.microIn = p.microIn;
      if (p.microOut > r.microOut) r.microOut = p.microOut;
    }
    return r;
  }();
  return &row;
}

// The provider-default ('*') row of a slot, or nullptr (unknown, a local custom
// endpoint). A paid custom endpoint reads builtinCustomPaidRow.
inline const BuiltinPrice* builtinSlotDefault(const char* slot) {
  if (!slot) return nullptr;
  for (const BuiltinPrice& p : kBuiltinPrices)
    if (std::strcmp(p.slot, slot) == 0 && std::strcmp(p.family, "*") == 0) return &p;
  if (isCustomSlot(slot) && customEndpointPaid()) return builtinCustomPaidRow();
  return nullptr;
}

// How much of `model` the row family prices: the family's length when the model IS the
// family or extends it by exactly one version suffix (the money-safe rule: "gpt-5.6-luna"
// never inherits gpt-5.6), else 0. A provider default ("*") prices no model by name. The
// price file's rows match by the same rule (price_file.h priceFileRow).
inline size_t familyMatchLen(const char* family, const char* model) {
  if (std::strcmp(family, "*") == 0) return 0;
  const size_t fl = std::strlen(family);
  if (std::strncmp(model, family, fl) != 0) return 0;
  if (model[fl] != 0 && !isVersionSuffix(model + fl)) return 0;
  return fl;
}

// The model row of a slot: the LONGEST family the model is, or extends by exactly
// one version suffix.
inline const BuiltinPrice* builtinSlotModel(const char* slot, const char* model) {
  if (!slot || !model || !*model) return nullptr;
  const BuiltinPrice* best = nullptr;
  size_t bestLen = 0;
  for (const BuiltinPrice& p : kBuiltinPrices) {
    if (std::strcmp(p.slot, slot) != 0) continue;
    const size_t fl = familyMatchLen(p.family, model);
    if (fl > bestLen) { best = &p; bestLen = fl; }
  }
  return best;
}

// The slot a (provider, model key) is priced from: a Cumulo key "<upstream>/<bare>"
// reads its upstream's rows. `bare` receives the model part to match.
inline const char* builtinSlotFor(const char* prov, const char* key, const char** bare,
                                  char* upBuf /* kModelKeyCap */) {
  *bare = key ? key : "";
  if (!prov || std::strcmp(prov, "cumulo") != 0) return prov;
  const char* sl = key ? std::strchr(key, '/') : nullptr;
  if (!sl || sl == key || (size_t)(sl - key) >= kModelKeyCap) return kRouterDefaultUpstream;
  std::memcpy(upBuf, key, (size_t)(sl - key));
  upBuf[sl - key] = 0;
  *bare = sl + 1;
  return upBuf;
}

// Built-in model estimate for (provider, model key), or nullptr.
inline const BuiltinPrice* builtinModelPrice(const char* prov, const char* key) {
  char up[kModelKeyCap];
  const char* bare;
  const char* slot = builtinSlotFor(prov, key, &bare, up);
  return builtinSlotModel(slot, bare);
}

// Built-in provider default for (provider, model key): the slot's '*' row. A Cumulo
// key reads its upstream's default, and Cumulo itself (an unknown upstream, or the
// provider-level fallback) reads openai's: the router's default upstream.
inline const BuiltinPrice* builtinDefaultPrice(const char* prov, const char* key) {
  char up[kModelKeyCap];
  const char* bare;
  const char* slot = builtinSlotFor(prov, key, &bare, up);
  const BuiltinPrice* p = builtinSlotDefault(slot);
  if (!p && prov && std::strcmp(prov, "cumulo") == 0) p = builtinSlotDefault(kRouterDefaultUpstream);
  return p;
}

// The highest built-in token price, per field, of any row `prov` can be priced from:
// its own slot, or every slot for Cumulo (whose keys read their upstream's rows) and
// for a paid custom endpoint. 0 when there is none (a local custom endpoint).
inline void builtinHighestPrice(const char* prov, uint32_t& microIn, uint32_t& microOut) {
  microIn = microOut = 0;
  if (!prov) return;
  if (isCustomSlot(prov) && !customEndpointPaid()) return;
  const bool anySlot = std::strcmp(prov, "cumulo") == 0 || isCustomSlot(prov);
  for (const BuiltinPrice& p : kBuiltinPrices) {
    if (!anySlot && std::strcmp(p.slot, prov) != 0) continue;
    if (p.microIn > microIn) microIn = p.microIn;
    if (p.microOut > microOut) microOut = p.microOut;
  }
}

// The price of a model with NO row of its own (owner ruling R4, fail-closed money):
// per field, the highest built-in price of the slot it is priced from - a Cumulo key
// "<upstream>/<bare>" reads its upstream's rows, any other Cumulo key (and a paid custom
// endpoint) every slot. 0 for a local custom endpoint.
// The slot an unpriced model is priced from: a Cumulo key's upstream, else `prov` itself.
// Copied into `out` (kModelKeyCap bytes); nullptr when there is none.
inline const char* builtinUnknownSlot(const char* prov, const char* key, char* out) {
  const char* bare;
  const char* slot = builtinSlotFor(prov, key, &bare, out);
  const bool upstreamKnown = slot && prov && std::strcmp(prov, "cumulo") == 0 &&
                             key && std::strchr(key, '/') && builtinSlotDefault(slot);
  return upstreamKnown ? slot : prov;
}
inline void builtinUnknownPrice(const char* prov, const char* key, uint32_t& microIn,
                                uint32_t& microOut) {
  char up[kModelKeyCap];
  builtinHighestPrice(builtinUnknownSlot(prov, key, up), microIn, microOut);
}

// The row a request-size tier files under: "<key>:long" when `key`'s built-in row has
// a tier and the request's prompt was over it (out: kModelKeyCap bytes). False (out
// untouched) when there is no tier, the prompt was within it, or the key cannot grow.
inline bool builtinLongTierKey(const char* prov, const char* key, uint32_t promptTokens,
                               char* out) {
  const BuiltinPrice* row = builtinModelPrice(prov, key);
  if (!row || !row->longOver || promptTokens <= row->longOver) return false;
  const size_t kl = std::strlen(key), sl = std::strlen(kLongTierSuffix);
  if (kl + sl >= kModelKeyCap) return false;
  std::memcpy(out, key, kl);
  std::memcpy(out + kl, kLongTierSuffix, sl + 1);
  return true;
}

}  // namespace orch
}  // namespace nimbus
