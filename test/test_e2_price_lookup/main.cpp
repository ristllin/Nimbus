// test_e2_price_lookup - lane E2-PRC1 (v6.1.0 items P1 and X1): ONE price lookup (orch::priceFor) that every
// reader calls, true rows, a model with no row counted high everywhere, the owner's cache prices, the guard's
// cold estimate, and the new device's defaults under the price rule.
//   1. every model id the image names, and ids with no row: the turn line (plain::headRatesFor), the ledger
//      (UsageLedger::effectiveRate), the price shown (rowPriceFrom, modelPrice) and the ranking input
//      (rankPriceOf, defaultListPrice) agree, with no owner price and with owner prices on the device source;
//   2. the Anthropic rows are the pricing page's (wave0-anthropic-limits-verified.md, 20 Dec 2026);
//   3. every row has cache columns or its slot a stated share;
//   4. the owner override carries the cache prices, round-trips, and an old stored form loads unchanged;
//   5. an owner price on claude-haiku-5-5 reaches its long tier in both readers;
//   6. a cold estimate prices the cache write at the lifetime the request marks;
//   7. the default rule: no default above the Sonnet class (one named exemption), no sub dearer than its
//      head, and what a fresh device runs per provider and role.
// Red at e73490a40: the file does not build (no priceFor, no cache fields on ModelRate, no mrate2 parser);
// the base-API half of item 1 is test_e2_cache_pricing's test_every_id_one_price_on_the_turn_line_and_the_ledger.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/harness/plain/guards.h"
#include "nimbus/orch/settings_table.h"   // E2-SET1: a price is a You-confirm setting
#include "nimbus/orch/action_rules.h"
#include "nimbus/orch/model_catalog.h"
#include "nimbus/orch/model_choices.h"
#include "nimbus/orch/model_defaults.h"
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/models_tool.h"
#include "nimbus/orch/price_lookup.h"
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/usage_ledger.h"

namespace orch = nimbus::orch;
namespace plain = agent::plain;

void setUp() {}
void tearDown() { orch::setPriceSource(nullptr); }

namespace {

struct Probe {
  std::string prov, model;
};

void addCsv(std::vector<Probe>& ids, const char* slot, const std::string& csv) {
  size_t at = 0;
  while (at < csv.size()) {
    size_t c = csv.find(',', at);
    if (c == std::string::npos) c = csv.size();
    if (c > at) ids.push_back({slot, csv.substr(at, c - at)});
    at = c + 1;
  }
}

// Every id the image names (each price row, each built-in choice list, each default) and ids with no row.
std::vector<Probe> everyId() {
  std::vector<Probe> ids;
  for (const orch::BuiltinPrice& p : orch::kBuiltinPrices)
    if (std::strcmp(p.family, "*") != 0 && std::strcmp(p.slot, "tavily") != 0) ids.push_back({p.slot, p.family});
  for (const orch::ProviderSlot& s : orch::kProviderSlots) addCsv(ids, s.slug, orch::staticModelChoices(s.slug));
  for (const orch::RoleDefault& r : orch::kRoleDefaults) ids.push_back({r.slot, r.fallback});
  for (const char* p : {"anthropic", "openai", "mistral", "zai", "cumulo"})
    for (const char* m : {"x-new-model-9", "claude-fable-9-9", "anthropic/claude-fable-9-9", "openai/gpt-9"})
      ids.push_back({p, m});
  return ids;
}

std::string what(const Probe& p, const char* reader) { return p.prov + " " + p.model + ": " + reader; }

void sameRate(const orch::EffRate& want, const plain::HeadRates& h, const std::string& msg) {
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.in, h.in, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.out, h.out, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheR, h.cacheRead, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheW, h.cacheWrite, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheW1h, h.cacheWrite1h, msg.c_str());
}

void sameLong(const orch::EffRate& want, const plain::HeadRates& h, const std::string& msg) {
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.in, h.longIn, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.out, h.longOut, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheR, h.longCacheRead, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheW, h.longCacheWrite, msg.c_str());
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(want.cacheW1h, h.longCacheWrite1h, msg.c_str());
}

// Item 1 for one ledger: every reader equals the ledger's own price.
void everyReaderAgrees(const orch::UsageLedger& L) {
  for (const Probe& p : everyId()) {
    const orch::PriceRow row = L.priceRow(p.prov, p.model.c_str());
    const orch::EffRate& e = row.rate;
    TEST_ASSERT_TRUE_MESSAGE(e.in && e.out, what(p, "priced").c_str());
    TEST_ASSERT_TRUE_MESSAGE(e.cacheR && e.cacheW && e.cacheW1h, what(p, "cache resolved").c_str());
    plain::HeadRates h;
    TEST_ASSERT_TRUE_MESSAGE(plain::headRatesFor(p.prov, p.model, h), what(p, "turn line").c_str());
    sameRate(e, h, what(p, "turn line"));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(row.longOver, h.longOver, what(p, "long tier").c_str());
    if (row.longOver) sameLong(row.longRate, h, what(p, "long tier"));
    orch::ModelRow shown;
    orch::rowPriceFrom(e, shown);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(e.in, shown.priceIn, what(p, "display").c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(e.out, shown.priceOut, what(p, "display").c_str());
    TEST_ASSERT_TRUE_MESSAGE(shown.priceSource != "none", what(p, "display badge").c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(orch::rankPriceOf(row), L.rankPrice(p.prov, p.model.c_str()), what(p, "rank").c_str());
  }
}

}  // namespace

// 1. With no owner price (a fresh device) every reader reads the built-in layer the ledger charges, and the
// list shown, the default ranking and the request tier read the same rows.
static void test_every_reader_reads_one_price_on_a_fresh_device() {
  orch::UsageLedger L;
  everyReaderAgrees(L);
  for (const Probe& p : everyId()) {
    const orch::PriceRow row = L.priceRow(p.prov, p.model.c_str());
    orch::ModelInfo m;
    m.id = p.model;
    const orch::ModelPrice mp = orch::modelPrice(p.prov, m);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(row.rate.in, mp.in, what(p, "model list").c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("builtin", mp.src, what(p, "model list badge").c_str());
    const bool own = orch::priceFamily(p.prov.c_str(), p.model.c_str()) != nullptr;
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(own ? orch::rankPriceOf(row) : UINT64_MAX,
                                     orch::defaultListPrice(p.prov.c_str(), p.model.c_str()), what(p, "default rank").c_str());
  }
}

// 1. With the owner's prices (a model price with cache fields, a provider price) the turn line reads them
// through the device's registered source exactly as the ledger charges them.
static void test_every_reader_reads_the_owners_prices() {
  static orch::UsageLedger L;
  L = orch::UsageLedger{};
  orch::ModelRate own;
  own.microIn = 3000000;
  own.microOut = 12000000;
  own.microCacheR = 150000;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-sonnet-5-5", own));
  L.setRates("openai", 400, 1600, 0);
  orch::setPriceSource([](const std::string& p, const std::string& m) { return L.priceRow(p, m.c_str()); });
  everyReaderAgrees(L);
  plain::HeadRates h;
  TEST_ASSERT_TRUE(plain::headRatesFor("anthropic", "claude-sonnet-5-5", h));
  TEST_ASSERT_EQUAL_UINT64(3000000, h.in);
  TEST_ASSERT_EQUAL_UINT64(150000, h.cacheRead);
  TEST_ASSERT_EQUAL_UINT64(3750000, h.cacheWrite);    // unset: 1.25x of the owner's input
  TEST_ASSERT_EQUAL_UINT64(6000000, h.cacheWrite1h);  // unset: 2x
  TEST_ASSERT_TRUE(plain::headRatesFor("openai", "gpt-6-luna", h));
  TEST_ASSERT_EQUAL_UINT64(4000000, h.in);   // the owner's provider price
}

// 1-2. A model with no row is counted at its slot's highest price in both readers, shown as an estimate,
// never the cheaper provider default; its cache prices at the slot's highest share.
static void test_a_model_with_no_row_is_counted_high_everywhere() {
  orch::UsageLedger L;
  const orch::EffRate e = L.effectiveRate("anthropic", "claude-fable-9-9");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::UnknownHighest, (int)e.srcIn);
  TEST_ASSERT_EQUAL_UINT64(10000000, e.in);
  TEST_ASSERT_EQUAL_UINT64(50000000, e.out);
  TEST_ASSERT_EQUAL_UINT64(1000000, e.cacheR);     // 0.1x, the slot's highest read share
  TEST_ASSERT_EQUAL_UINT64(12500000, e.cacheW);
  TEST_ASSERT_EQUAL_UINT64(20000000, e.cacheW1h);
  TEST_ASSERT_EQUAL_STRING("est", orch::rateSrcName(e.src()));
  TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, L.rankPrice("anthropic", "claude-fable-9-9"));   // never the cheapest
  // Z.ai: its rows bill 0.186x for a read, so a model with no row never reads at 0.1x.
  const orch::EffRate z = L.effectiveRate("zai", "glm-9");
  TEST_ASSERT_TRUE(z.cacheR * 1000 >= z.in * 186);
}

// 2. The rows (pricing page, 22 Dec 2026): input, output, read, 5-minute write, 1-hour write.
static void test_the_anthropic_rows_are_the_pricing_page() {
  struct Row { const char* m; uint64_t in, out, r, w5, w1h; } rows[] = {
      {"claude-fable-5-2", 8000000, 40000000, 200000, 10000000, 16000000},
      {"claude-fable-5-1", 10000000, 50000000, 250000, 12500000, 20000000},
      {"claude-opus-5-6", 4000000, 20000000, 200000, 5000000, 8000000},
      {"claude-opus-5-5", 4000000, 20000000, 200000, 5000000, 8000000},
      {"claude-opus-5", 5000000, 25000000, 500000, 6250000, 10000000},
      {"claude-sonnet-5-6", 2000000, 10000000, 100000, 2500000, 4000000},
      {"claude-sonnet-5-5", 2000000, 10000000, 100000, 2500000, 4000000},
      {"claude-sonnet-5", 2000000, 10000000, 200000, 2500000, 4000000},
      {"claude-haiku-5-5", 100000, 500000, 10000, 125000, 200000},
      {"claude-haiku-5-5:long", 500000, 2500000, 50000, 625000, 1000000},
  };
  for (const Row& w : rows) {
    const orch::EffRate e = orch::priceFor("anthropic", w.m, orch::PriceTiers{}).rate;
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(w.in, e.in, w.m);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(w.out, e.out, w.m);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(w.r, e.cacheR, w.m);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(w.w5, e.cacheW, w.m);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(w.w1h, e.cacheW1h, w.m);
  }
  const orch::PriceRow h = orch::priceFor("anthropic", "claude-haiku-5-5", orch::PriceTiers{});
  TEST_ASSERT_EQUAL_UINT32(100000, h.longOver);
  TEST_ASSERT_EQUAL_UINT64(1000000, h.longRate.cacheW1h);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)orch::priceFor("anthropic", "claude-fable-5-2", {}).rate.srcIn);
}

// 3. Every row names its cache columns or its slot states a share (a new slot with neither fails).
static void test_every_row_has_cache_columns_or_a_stated_share() {
  for (const orch::BuiltinPrice& p : orch::kBuiltinPrices) {
    if (p.microCacheR && p.microCacheW && p.microCacheW1h) continue;
    bool stated = false;
    for (const orch::CacheShare& c : orch::kCacheShares) stated |= std::strcmp(c.slot, p.slot) == 0;
    TEST_ASSERT_TRUE_MESSAGE(stated, p.family);
  }
}

// 4. The owner's override: the wire field with the cache prices, the stored form, an old file.
static void test_the_owner_override_carries_the_cache_prices() {
  orch::ModelRateField f;
  TEST_ASSERT_TRUE(orch::parseModelRateField("cumulo:3000000:15000000:300000:3750000:6000000:anthropic/x:y", f, true));
  TEST_ASSERT_EQUAL_STRING("anthropic/x:y", f.model.c_str());
  TEST_ASSERT_EQUAL_UINT32(300000, f.microCacheR);
  TEST_ASSERT_EQUAL_UINT32(3750000, f.microCacheW5m);
  TEST_ASSERT_EQUAL_UINT32(6000000, f.microCacheW1h);
  TEST_ASSERT_FALSE(orch::parseModelRateField("openai:1:2:model", f, true));      // the earlier form is "mrate"
  TEST_ASSERT_FALSE(orch::parseModelRateField("openai:1:2:3:4:x:m", f, true));    // a number that is not one
  TEST_ASSERT_TRUE(orch::parseModelRateField("openai:1:2:m:with:colons", f));
  TEST_ASSERT_EQUAL_STRING("m:with:colons", f.model.c_str());
  TEST_ASSERT_EQUAL_UINT32(0, f.microCacheR);

  orch::ModelLedger M;
  orch::ModelRate r;
  r.microIn = 1;
  r.microOut = 2;
  r.microCacheR = 3;
  r.microCacheW5m = 4;
  r.microCacheW1h = 5;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)M.setOwnerRate("anthropic", "claude-haiku-5-5", r));
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)M.setOwnerRate("openai", "gpt-6-luna", 7, 8));
  const std::string text = M.serializeOwnerRates();
  TEST_ASSERT_EQUAL_STRING("!v|1;anthropic|claude-haiku-5-5|1|2|3|4|5;openai|gpt-6-luna|7|8", text.c_str());
  orch::ModelLedger N;
  N.deserializeOwnerRates(text);
  const orch::ModelRate* back = N.ownerRate("anthropic", "claude-haiku-5-5");
  TEST_ASSERT_NOT_NULL(back);
  TEST_ASSERT_EQUAL_UINT32(5, back->microCacheW1h);
  TEST_ASSERT_EQUAL_STRING(text.c_str(), N.serializeOwnerRates().c_str());
  // A file written before the cache fields (v6.0.1's form) loads unchanged and writes back byte for byte.
  const char* old = "!v|1;anthropic|claude-sonnet-5-5|2500000|12000000;openai|gpt-5.6|0|31000000";
  orch::ModelLedger O;
  O.deserializeOwnerRates(old);
  TEST_ASSERT_EQUAL(2, (int)O.ownerRates().size());
  TEST_ASSERT_EQUAL_UINT32(0, O.ownerRate("anthropic", "claude-sonnet-5-5")->microCacheR);
  TEST_ASSERT_EQUAL_STRING(old, O.serializeOwnerRates().c_str());
  // All zero clears the row.
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)N.setOwnerRate("anthropic", "claude-haiku-5-5", orch::ModelRate{}));
  TEST_ASSERT_NULL(N.ownerRate("anthropic", "claude-haiku-5-5"));
}

// 5. An owner price on claude-haiku-5-5 reaches its long tier, scaled as the list's long row is to its
// row (fail-closed: never the cheaper base price for a long request), in the ledger's ":long" key and on the
// turn line; an owner price on the ":long" key itself wins.
static void test_an_owner_price_on_haiku_reaches_its_long_tier() {
  static orch::UsageLedger L;
  L = orch::UsageLedger{};
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-haiku-5-5", 200000, 1000000));
  const orch::EffRate lr = L.effectiveRate("anthropic", "claude-haiku-5-5:long");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::Owner, (int)lr.srcIn);
  TEST_ASSERT_EQUAL_UINT64(1000000, lr.in);    // 0.20 x (0.50 / 0.10)
  TEST_ASSERT_EQUAL_UINT64(5000000, lr.out);
  TEST_ASSERT_EQUAL_UINT64(100000, lr.cacheR);
  orch::setPriceSource([](const std::string& p, const std::string& m) { return L.priceRow(p, m.c_str()); });
  plain::HeadRates h;
  TEST_ASSERT_TRUE(plain::headRatesFor("anthropic", "claude-haiku-5-5", h));
  TEST_ASSERT_EQUAL_UINT64(lr.in, h.longIn);
  TEST_ASSERT_EQUAL_UINT64(lr.out, h.longOut);
  TEST_ASSERT_EQUAL_UINT64(lr.cacheR, h.longCacheRead);
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-haiku-5-5:long", 700000, 3000000));
  const orch::EffRate own = L.effectiveRate("anthropic", "claude-haiku-5-5:long");
  TEST_ASSERT_EQUAL_UINT64(700000, own.in);
  // Review finding 1: the turn line reads the owner's :long price too, every field (red: 0.50 / 1.00).
  TEST_ASSERT_TRUE(plain::headRatesFor("anthropic", "claude-haiku-5-5", h));
  sameLong(own, h, "the owner's :long price on the turn line");
  // ... also with no owner price on the model itself.
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-haiku-5-5", 0, 0));
  TEST_ASSERT_TRUE(plain::headRatesFor("anthropic", "claude-haiku-5-5", h));
  sameLong(L.effectiveRate("anthropic", "claude-haiku-5-5:long"), h, "the owner's :long price alone");
  TEST_ASSERT_EQUAL_UINT64(700000, h.longIn);
}

// 6. A cold request on the Anthropic wire writes its whole prompt to the cache: the estimate prices it at
// the lifetime the request marks (1.25x at 5 minutes, 2x at 1 hour), never at the plain input price (25 %
// and 100 % low before). Every other wire bills no write premium: its cold estimate stays v6.0.1's (the
// prompt at the input price), since an over-estimate loosens the turn cap and the breaker (review F2).
static void test_a_cold_estimate_prices_the_cache_write() {
  plain::HeadRates r;
  TEST_ASSERT_TRUE(plain::headRatesFor("anthropic", "claude-sonnet-5-5", r));
  orch::tx::HeadBudget b;
  b.tokens.due = 100000;
  const uint64_t out = (uint64_t)plain::kGuardOutputTokens * 10000000 / 1000000;
  const plain::HeadCost five = plain::guardCostFor(b, r, plain::ColdWrite::FiveMinutes);
  const plain::HeadCost hour = plain::guardCostFor(b, r, plain::ColdWrite::OneHour);
  TEST_ASSERT_EQUAL_UINT64(100000ull * 2500000 / 1000000 + out, five.coldRequestMicroUsd);   // 0.25 + output
  TEST_ASSERT_EQUAL_UINT64(100000ull * 4000000 / 1000000 + out, hour.coldRequestMicroUsd);   // 0.40 + output
  TEST_ASSERT_EQUAL_UINT64(five.warmRequestMicroUsd, hour.warmRequestMicroUsd);   // a warm read is the same
  // Only the Anthropic wire marks cache points.
  using plain::Dialect;
  TEST_ASSERT_EQUAL((int)plain::ColdWrite::OneHour, (int)plain::coldWriteFor(Dialect::AnthropicMessages, true));
  TEST_ASSERT_EQUAL((int)plain::ColdWrite::FiveMinutes, (int)plain::coldWriteFor(Dialect::AnthropicMessages, false));
  for (Dialect d : {Dialect::OpenAIResponses, Dialect::ChatCompletions, Dialect::Flat})
    TEST_ASSERT_EQUAL((int)plain::ColdWrite::None, (int)plain::coldWriteFor(d, true));
  // A gpt-5.6 head: v6.0.1's figure, the due mark at the input price plus the output.
  TEST_ASSERT_TRUE(plain::headRatesFor("openai", "gpt-5.6", r));
  const plain::HeadCost oa = plain::guardCostFor(b, r, plain::coldWriteFor(Dialect::OpenAIResponses, true));
  TEST_ASSERT_EQUAL_UINT64(100000ull * 5000000 / 1000000 + (uint64_t)plain::kGuardOutputTokens * 30000000 / 1000000,
                           oa.coldRequestMicroUsd);
}

// Review F1: a huge owner provider price never wraps the long tier (or any share) into a cheap one.
static void test_a_huge_price_never_wraps_cheap() {
  for (uint32_t cents : {3689348815u, 4294967295u}) {
    orch::UsageLedger L;
    L.setRates("anthropic", cents, cents, 0);
    const orch::PriceRow p = L.priceRow("anthropic", "claude-haiku-5-5");
    const uint64_t in = (uint64_t)cents * 10000;
    TEST_ASSERT_EQUAL_UINT64(in, p.rate.in);
    for (uint64_t v : {p.rate.cacheR, p.rate.cacheW, p.rate.cacheW1h, p.longRate.in, p.longRate.out,
                       p.longRate.cacheR, p.longRate.cacheW, p.longRate.cacheW1h})
      TEST_ASSERT_TRUE(v > 0);
    TEST_ASSERT_TRUE(p.longRate.in >= p.rate.in);
    TEST_ASSERT_TRUE(p.longRate.cacheW1h >= p.rate.cacheW1h);
    TEST_ASSERT_TRUE(p.rate.cacheW1h >= in);   // 2x, never wrapped under the input price
    TEST_ASSERT_TRUE(L.effectiveRate("anthropic", "claude-haiku-5-5:long").in >= in);
  }
}

// Re-check 3: the guard's and the turn line's product of tokens and a rate saturates. The owner's provider
// price "anthropic:4294967295:4294967295:0" (cents per 1M, so 4.29e13 micro-USD per 1M) on a 429,497-token
// uncached request: (tokens % 1e6) * rate wrapped u64 to a figure about 370x low, under the spend cap.
static void test_a_huge_provider_price_never_wraps_the_request_cheap() {
  static orch::UsageLedger L;
  L = orch::UsageLedger{};
  L.setRates("anthropic", 4294967295u, 4294967295u, 0);
  orch::setPriceSource([](const std::string& p, const std::string& m) { return L.priceRow(p, m.c_str()); });
  plain::HeadRates r;
  const bool priced = plain::headRatesFor("anthropic", "claude-sonnet-5-5", r);
  orch::setPriceSource(nullptr);
  TEST_ASSERT_TRUE(priced);
  TEST_ASSERT_EQUAL_UINT64(4294967295ull * 10000, r.in);
  const plain::HeadCost c = plain::guardCostFor(orch::tx::HeadBudget{}, r);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, plain::requestMicroUsd(c, plain::RequestTokens{429497, 0, 0, 0}));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, plain::requestMicroUsd(c, plain::RequestTokens{0, 429497, 0, 0}));
}

// Property: for any tokens and any rate up to UINT32_MAX x 10000 micro-USD per 1M, on every term (input, output,
// cache read, 5-minute and 1-hour write, and the long tier), the request's figure is the exact floor clamped to
// the field's maximum: never below it (a wrap), never above it.
// One term of a request at `rate` (0 input, 1 output, 2 cache read, 3 5-minute write, 4 1-hour write, 5 the long
// tier's input past longOver), every other rate 1 and its tokens 0. False: the case does not apply.
static bool prc1Term(int term, uint32_t tokens, uint64_t rate, plain::HeadCost& c, plain::RequestTokens& t) {
  c = plain::HeadCost{};
  t = plain::RequestTokens{};
  c.inMicroPerM = c.outMicroPerM = c.cacheReadMicroPerM = c.cacheWriteMicroPerM = c.cacheWrite1hMicroPerM = 1;
  switch (term) {
    case 0: c.inMicroPerM = rate; t.prompt = tokens; return true;
    case 1: c.outMicroPerM = rate; t.output = tokens; return true;
    case 2: c.cacheReadMicroPerM = rate; t.cacheRead = tokens; return true;
    case 3: c.cacheWriteMicroPerM = rate; t.cacheWrite = tokens; return true;
    case 4: c.cacheWrite1hMicroPerM = rate; t.cacheWrite = t.cacheWrite1h = tokens; return true;
    default:
      c.longOver = 1;
      c.longInMicroPerM = rate;
      c.longOutMicroPerM = c.longCacheReadMicroPerM = c.longCacheWriteMicroPerM = c.longCacheWrite1hMicroPerM = 1;
      t.prompt = tokens;
      return tokens > 1;
  }
}
struct Prc1Rng {
  uint64_t seed = 0x9E3779B97F4A7C15ull;
  uint64_t next() {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  }
};
// Case i: the four corners first, then random pairs; every other case aims at a wrap that lands low (tokens
// just past k x 2^64 / rate, the shape of the re-check's input).
static void prc1Case(int i, Prc1Rng& g, uint32_t& tokens, uint64_t& rate) {
  const uint64_t maxRate = 4294967295ull * 10000, wrapsFrom = 18446744073710ull;
  if (i < 4) {
    tokens = i & 1 ? UINT32_MAX : 999999u;
    rate = i & 2 ? maxRate : 1;
    return;
  }
  tokens = (uint32_t)g.next();
  rate = g.next() % (maxRate + 1);
  if (i % 2) return;
  rate = wrapsFrom + g.next() % (maxRate - wrapsFrom);
  const unsigned __int128 k = 1 + g.next() % 2;
  const uint64_t past = (uint64_t)((k << 64) / rate) + 1 + g.next() % 50;
  tokens = (uint32_t)(past % 1000000u + (g.next() % 4) * 1000000u);
}
static void test_every_token_rate_product_is_exact_or_saturated() {
  Prc1Rng g;
  for (int i = 0; i < 20000; ++i) {
    uint32_t tokens = 0;
    uint64_t rate = 0;
    prc1Case(i, g, tokens, rate);
    const unsigned __int128 exact = (unsigned __int128)tokens * rate / 1000000u;
    const uint32_t want = exact > UINT32_MAX ? UINT32_MAX : (uint32_t)exact;
    for (int term = 0; term < 6; ++term) {
      plain::HeadCost c;
      plain::RequestTokens t;
      if (!prc1Term(term, tokens, rate, c, t) || plain::requestMicroUsd(c, t) == want) continue;
      char m[160];
      snprintf(m, sizeof m, "term %d tokens %u rate %llu", term, tokens, (unsigned long long)rate);
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(want, plain::requestMicroUsd(c, t), m);
    }
  }
  // A hand-built cost with no cache rates takes the default share of a huge input rate: never wrapped low.
  plain::HeadCost c;
  c.inMicroPerM = UINT64_MAX;
  c.outMicroPerM = 1;
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, plain::requestMicroUsd(c, plain::RequestTokens{0, 0, 1000000, 0}));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, plain::requestMicroUsd(c, plain::RequestTokens{0, 0, 0, 1000000, 1000000}));
}

// Re-check 5 (rollback): v6.0.1's reader of /data/usage_mrates.txt, copied verbatim from
// e73490a40:lib/core/src/orch_model_ledger.cpp (splitBars, deserializeRates with maxParts 4, parseSat; the
// key-safety checks left out: the keys below pass them). What v6.0.1 reads from a file this build wrote.
namespace v601 {
struct Rate {
  std::string prov, model;
  uint32_t microIn = 0, microOut = 0;
};
int splitBars(const std::string& group, std::string* parts, int maxParts) {
  int np = 0;
  size_t p = 0;
  while (np < maxParts) {
    const size_t bar = group.find('|', p);
    if (bar == std::string::npos) { parts[np++] = group.substr(p); break; }
    parts[np++] = group.substr(p, bar - p);
    p = bar + 1;
  }
  return np;
}
uint64_t parseSat(const std::string& s, uint64_t max) {
  uint64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') break;
    const uint64_t d = (uint64_t)(c - '0');
    if (v > (max - d) / 10) return max;
    v = v * 10 + d;
  }
  return v;
}
std::vector<Rate> read(const std::string& s) {
  std::vector<Rate> v;
  size_t i = 0;
  while (i < s.size()) {
    size_t semi = s.find(';', i);
    if (semi == std::string::npos) semi = s.size();
    const std::string group = s.substr(i, semi - i);
    i = semi + 1;
    if (group.empty() || group[0] == '!') continue;
    std::string p[4];
    const int np = splitBars(group, p, 4);
    if (np < 2) continue;
    Rate r;
    r.prov = p[0];
    r.model = p[1];
    if (np > 2) r.microIn = (uint32_t)parseSat(p[2], UINT32_MAX);
    if (np > 3) r.microOut = (uint32_t)parseSat(p[3], UINT32_MAX);
    if (r.microIn == 0 && r.microOut == 0) continue;   // 0:0 is "unset": no row
    v.push_back(r);
  }
  return v;
}
}  // namespace v601

static void test_a_rollback_to_v601_reads_the_owners_prices_right() {
  orch::UsageLedger L;
  orch::ModelRate full;
  full.microIn = 3000000;
  full.microOut = 15000000;
  full.microCacheR = 300000;
  full.microCacheW5m = 3750000;
  full.microCacheW1h = 6000000;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-sonnet-5-5", full));
  orch::ModelRate cacheOnly;
  cacheOnly.microCacheR = 20000;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-haiku-5-5", cacheOnly));
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("openai", "gpt-5.6", 5000000, 30000000));
  const std::string blob = L.models().serializeOwnerRates();
  TEST_ASSERT_TRUE(blob.find("anthropic|claude-sonnet-5-5|3000000|15000000|300000|3750000|6000000") != std::string::npos);
  TEST_ASSERT_TRUE(blob.find("anthropic|claude-haiku-5-5|0|0|20000|0|0") != std::string::npos);
  const size_t oa = blob.find("openai|gpt-5.6|5000000|30000000");   // no cache price: the earlier form, byte for byte
  TEST_ASSERT_TRUE(oa != std::string::npos);
  TEST_ASSERT_TRUE(oa + 31 == blob.size() || blob[oa + 31] == ';');
  const std::vector<v601::Rate> old = v601::read(blob);
  // v6.0.1 stops at its fourth field: the owner's input and output stay his, the cache fields are skipped.
  TEST_ASSERT_EQUAL(2, (int)old.size());
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5-5", old[0].model.c_str());
  TEST_ASSERT_EQUAL_UINT32(3000000, old[0].microIn);
  TEST_ASSERT_EQUAL_UINT32(15000000, old[0].microOut);
  // A cache-only price reads 0:0 there, v6.0.1's "unset": no row, so that build prices the model from its own
  // table as it always did (it has no cache prices to set). Never a 0 or a misread price.
  TEST_ASSERT_EQUAL_STRING("gpt-5.6", old[1].model.c_str());
  TEST_ASSERT_EQUAL_UINT32(5000000, old[1].microIn);
  TEST_ASSERT_EQUAL_UINT32(30000000, old[1].microOut);
}

// Review F5: an owner cache price is charged whenever it is set, also with input and output left to the row.
static void test_a_cache_only_owner_price_is_charged() {
  orch::UsageLedger L;
  orch::ModelRate own;
  own.microCacheR = 300000;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-opus-5-5", own));
  const orch::EffRate e = L.effectiveRate("anthropic", "claude-opus-5-5");
  TEST_ASSERT_EQUAL_UINT64(4000000, e.in);        // the row's
  TEST_ASSERT_EQUAL_UINT64(300000, e.cacheR);     // the owner's
  TEST_ASSERT_EQUAL_UINT64(5000000, e.cacheW);    // the row's
  // The earlier field ("mrate": in and out) keeps the stored cache price; 0:0 clears the row.
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-opus-5-5", 5000000, 25000000));
  TEST_ASSERT_EQUAL_UINT32(300000, L.models().ownerRate("anthropic", "claude-opus-5-5")->microCacheR);
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)L.models().setOwnerRate("anthropic", "claude-opus-5-5", 0, 0));
  TEST_ASSERT_NULL(L.models().ownerRate("anthropic", "claude-opus-5-5"));
}

// Review finding 3: the ledger's fold rates (earlier usage, "~other") and its fast path take their cache
// prices from the same shares: a Z.ai read is never the 0.1x that is 46 percent low there.
static void test_the_fold_rates_use_the_lookups_shares() {
  orch::UsageLedger L;
  const orch::EffRate o = L.otherRate("zai");
  TEST_ASSERT_TRUE(o.cacheR * 1000 >= o.in * 186);
  TEST_ASSERT_TRUE(o.cacheW && o.cacheW1h);
  const orch::EffRate r = L.residualRate("anthropic");
  TEST_ASSERT_EQUAL_UINT64(r.in / 10, r.cacheR);
  TEST_ASSERT_EQUAL_UINT64(r.in * 2, r.cacheW1h);
  TEST_ASSERT_TRUE(L.residualRate("zai").cacheR * 1000 >= L.residualRate("zai").in * 186);
  // The fast path (the owner's provider price, no model rows): 1M Z.ai cached reads at 1.40 USD per 1M in.
  orch::ProviderBudget e;
  e.name = "zai";
  e.centsPerMIn = 140;
  e.cacheRead = 1000000;
  TEST_ASSERT_EQUAL_UINT64(28, e.estCents());   // 0.2 x 1.40 = 0.28 USD: Z.ai's highest cached share
  e.name = "anthropic";
  e.cacheWrite = 1000000;
  e.cacheWrite1h = 400000;
  // 1M reads at 0.1x (14) + 0.6M 5-minute writes at 1.25x (105) + 0.4M 1-hour writes at 2x (112)
  TEST_ASSERT_EQUAL_UINT64(14 + 105 + 112, e.estCents());
}

// 7. X1: the default rule over every provider and role. No default (named fallback or catalog pick) is priced
// above the Sonnet class; the cumulo head is the one exemption, named here so a second one fails; no other
// role's default is dearer than its head.
static void test_no_default_is_above_the_sonnet_class() {
  const uint64_t ceiling = orch::defaultPriceCeiling();
  TEST_ASSERT_EQUAL_UINT64(12000000, ceiling);   // claude-sonnet-5 / -5-5: 2 + 10 USD per 1M
  int exempt = 0;
  for (const orch::RoleDefault& r : orch::kRoleDefaults) {
    const uint64_t price = orch::defaultListPrice(r.slot, r.fallback);
    TEST_ASSERT_TRUE_MESSAGE(price != UINT64_MAX, r.fallback);
    if (r.routerDefault) {
      ++exempt;
      TEST_ASSERT_EQUAL_STRING("cumulo", r.slot);
      TEST_ASSERT_EQUAL((int)orch::DefaultRole::Head, (int)r.role);
      continue;
    }
    TEST_ASSERT_TRUE_MESSAGE(price <= ceiling, r.fallback);
    const orch::RoleDefault* head = orch::roleDefaultRow(r.slot, orch::DefaultRole::Head);
    TEST_ASSERT_TRUE_MESSAGE(price <= orch::defaultListPrice(r.slot, head->fallback), r.fallback);
  }
  TEST_ASSERT_EQUAL(1, exempt);
  // The bound picks: a class member over the ceiling is never picked (a synthetic class holding opus), and a
  // sub's bound is its provider's head pick.
  const orch::RoleDefault wide{"anthropic", orch::DefaultRole::Head, "standard", "claude-opus|claude-sonnet", "claude-sonnet-5"};
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5", orch::pickInClass(wide, "claude-opus-5-5", orch::defaultPriceBound(wide, "claude-opus-5-5")).c_str());
  TEST_ASSERT_EQUAL_STRING("claude-opus-5-5", orch::pickInClass(wide, "claude-opus-5-5", UINT64_MAX).c_str());
  const orch::RoleDefault dearSub{"zai", orch::DefaultRole::Sub, "cheapest", "glm-5.3|glm-5.3-flash", "glm-5.3-flash"};
  TEST_ASSERT_EQUAL_UINT64(orch::defaultListPrice("zai", "glm-5.3"), orch::defaultPriceBound(dearSub, "glm-5.3,glm-5.3-flash"));
  TEST_ASSERT_EQUAL_STRING("glm-5.3-flash", orch::pickInClass(dearSub, "glm-5.3", orch::defaultListPrice("zai", "glm-5.3-flash")).c_str());
  // A harvested catalog whose cheapest class member is dearer than the bound is not picked: the fallback is.
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5-5", orch::roleDefaultModel("anthropic", orch::DefaultRole::Head,
                                                                       "claude-opus-5,claude-fable-5-2", true).c_str());
}

// 7. What a fresh device (default NVS: nothing harvested, nothing stored) runs, per provider and role. Pinned
// so a change of rows or rule shows here; the owner's table in PROGRESS.md is this list.
static void test_what_a_fresh_device_runs() {
  struct Want { const char* slot; const char* head; const char* sub; } want[] = {
      {"anthropic", "claude-sonnet-5-5", "claude-haiku-5-5"},
      {"openai", "gpt-5.6-luna", "gpt-6-luna"},
      {"mistral", "mistral-large-4-0", "mistral-small-latest"},
      {"zai", "glm-5.3", "glm-5.3-flash"},
      {"cumulo", "gpt-5.6", "gpt-5.6-luna"},
  };
  for (const Want& w : want) {
    const char* list = orch::staticModelChoices(w.slot);
    TEST_ASSERT_EQUAL_STRING(w.head, orch::roleDefaultModel(w.slot, orch::DefaultRole::Head, list, false).c_str());
    TEST_ASSERT_EQUAL_STRING(w.sub, orch::roleDefaultModel(w.slot, orch::DefaultRole::Sub, list, false).c_str());
    std::printf("fresh device %s: head %s (%llu), sub %s (%llu)\n", w.slot, w.head,
                (unsigned long long)orch::defaultListPrice(w.slot, w.head), w.sub,
                (unsigned long long)orch::defaultListPrice(w.slot, w.sub));
  }
}

// 4. The assistant never applies a price (lane E2-SET1 migrates E2-PRC1's "no price knob"): engine 1's knob table
// carries no price field, and on engine 2 every price change, up or down, from any value in force or none, by any
// caller, is never written: the owner's own chat gets the device's proposal (his typed /budget confirm applies it),
// anyone else is refused.
namespace {
std::vector<std::string> g_priceSets;
bool priceGet(orch::settings::Id, const std::string& k, orch::settings::Value& v) {
  v.s = k == "rates" ? "openai:5:6:7" : "openai:5:6:gpt-x";
  return true;
}
bool priceSet(orch::settings::Id, const std::string& k, const orch::settings::Value&, std::string&) {
  g_priceSets.push_back(k);
  return true;
}
}  // namespace

static void test_prices_are_not_an_assistant_knob() {
  size_t n = 0;
  const orch::ConfigKnob* k = orch::configKnobTable(n);
  TEST_ASSERT_TRUE(n > 0);
  for (size_t i = 0; i < n; ++i)
    for (const char* price : {"mrate", "mrate2", "rates"}) TEST_ASSERT_TRUE_MESSAGE(std::strcmp(k[i].knob, price) != 0, price);
  namespace st = orch::settings;
  const std::pair<const char*, const char*> changes[] = {
      {"rates", "openai:1:2:3"},  {"rates", "openai:50:60:70"},  {"mrate", "openai:1:2:gpt-x"},
      {"mrate", "openai:9:9:gpt-x"}, {"mrate2", "openai:1:2:3:4:5:gpt-x"}, {"mrate2", "openai:0:0:0:0:0:gpt-x"}};
  for (const auto& c : changes)
    for (bool held : {true, false})
      for (int who = 0; who < 5; ++who) {   // owner now, routine, voice, group, member
        st::Writer w;
        w.get = held ? priceGet : nullptr;
        w.set = priceSet;
        st::Caller caller;
        caller.owner = who != 4;
        caller.unattended = who == 1;
        caller.voice = who == 2;
        caller.group = who == 3;
        caller.chat = who == 3 ? "-100" : "1001";
        ArduinoJson::JsonDocument d;
        d[c.first] = c.second;
        g_priceSets.clear();
        st::Run r;
        st::run(d.as<ArduinoJson::JsonObjectConst>(), caller, w, r);
        const std::string msg = std::string(c.first) + "=" + c.second + " who " + std::to_string(who);
        TEST_ASSERT_EQUAL_MESSAGE(who != 0, r.whole, msg.c_str());   // E2-SET1: a refused key refuses the action whole
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)g_priceSets.size(), msg.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(int(who == 0 ? st::Verdict::Propose : st::Verdict::Refuse), int(r.steps[0].verdict),
                                  msg.c_str());
      }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_reader_reads_one_price_on_a_fresh_device);
  RUN_TEST(test_every_reader_reads_the_owners_prices);
  RUN_TEST(test_a_model_with_no_row_is_counted_high_everywhere);
  RUN_TEST(test_the_anthropic_rows_are_the_pricing_page);
  RUN_TEST(test_every_row_has_cache_columns_or_a_stated_share);
  RUN_TEST(test_the_owner_override_carries_the_cache_prices);
  RUN_TEST(test_prices_are_not_an_assistant_knob);
  RUN_TEST(test_an_owner_price_on_haiku_reaches_its_long_tier);
  RUN_TEST(test_a_cold_estimate_prices_the_cache_write);
  RUN_TEST(test_a_huge_price_never_wraps_cheap);
  RUN_TEST(test_a_huge_provider_price_never_wraps_the_request_cheap);
  RUN_TEST(test_every_token_rate_product_is_exact_or_saturated);
  RUN_TEST(test_a_rollback_to_v601_reads_the_owners_prices_right);
  RUN_TEST(test_a_cache_only_owner_price_is_charged);
  RUN_TEST(test_the_fold_rates_use_the_lookups_shares);
  RUN_TEST(test_no_default_is_above_the_sonnet_class);
  RUN_TEST(test_what_a_fresh_device_runs);
  return UNITY_END();
}
