// test_price_file - lane E2-PRC2 (v6.1.0 item P2): the signed price file as one more layer of the ONE price
// lookup (orch::priceFor), every way the file can be wrong, the manifest's entry, the fetch cadence, the
// stored form checked again at load, and the owner's status line.
//   1. the committed tools/release/prices.txt, read by the device's own parser, equals kBuiltinPrices row for
//      row (the file and the firmware can never disagree);
//   2. precedence, one test per adjacent pair: owner > router > owner provider price > file row > built-in row >
//      unknown highest > the slot's "*" row; a file NOT newer than kBuiltinPricesAsOf never replaces a row;
//   3. the fresh device (no file) and a file equal to the table price every id exactly as the table does;
//   4. failure classes: bad signature, wrong key, truncated, tampered, oversized, older/equal date, unknown
//      model, zero/negative/fractional/overflowing price (refused whole), outside 1/10x..10x (held back and
//      listed), malformed manifest entry (dropped, the firmware manifest still parses);
//   5. restart: what was stored loads back to the same table; a stored file that fails is refused;
//   6. the fetch cadence: never twice for one date within a day, never an older or equal file, a fresh device
//      fetches the first one, uptime wrap.
// The ECDSA math is the device's (the firmware manifest's call); here the verify verdict is injected and the
// message it is handed is checked byte for byte.
#include <unity.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/orch/model_catalog.h"
#include "nimbus/orch/model_ledger.h"
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/price_file.h"
#include "nimbus/orch/price_lookup.h"
#include "nimbus/orch/turn_spend.h"
#include "nimbus/ota/ota_logic.h"
#include "nimbus/util/sha256.h"

namespace orch = nimbus::orch;
namespace ota = nimbus::ota;

namespace {

orch::PriceFile g_file;   // the table a test puts in force
std::string g_lastMsg;

void setUpFile() { orch::setActivePriceFile(nullptr); }

std::string shaHex(const std::string& s);

// The stand-in for ECDSA (the device runs mbedtls over the same message): a key's "signature" of a message is a
// tag of the key and the message, so it binds every byte of the message exactly as a real signature does, and a
// test signs with key A or B. The verifier records the message it was handed.
std::string tag(const char* key, const std::string& msg) { return shaHex(std::string(key) + "|" + msg).substr(0, 24); }
orch::SigVerdict verifyWith(const char* key, const char* msg, size_t n, const char* sig) {
  g_lastMsg.assign(msg, n);
  return tag(key, g_lastMsg) == sig ? orch::SigVerdict::Good : orch::SigVerdict::Bad;
}
orch::SigVerdict verifyKeyA(const char* msg, size_t n, const char* sig) { return verifyWith("A", msg, n, sig); }
orch::SigVerdict verifyKeyB(const char* msg, size_t n, const char* sig) { return verifyWith("B", msg, n, sig); }
// The device's check that could not run (no memory for the key or the verify).
orch::SigVerdict verifyUnavailable(const char*, size_t, const char*) { return orch::SigVerdict::Unavailable; }

std::string shaHex(const std::string& s) {
  uint8_t d[32];
  nimbus::crypto::Sha256 h;
  h.update(reinterpret_cast<const uint8_t*>(s.data()), s.size());
  h.final(d);
  char out[65];
  for (int i = 0; i < 32; ++i) std::snprintf(out + 2 * i, 3, "%02x", d[i]);
  return out;
}

std::string doc(const char* date, const std::string& rows) {
  return std::string("nimbus-prices 1\ndate ") + date + "\n" + rows;
}

// What the release signs for `body` dated `date` with `key`: the message over that date and the body's sha256.
std::string signFor(const char* key, const char* date, const std::string& body) {
  char msg[128];
  const size_t n = orch::pricesSigMessage(msg, sizeof msg, date, shaHex(body).c_str());
  return tag(key, std::string(msg, n));
}

// The stored form of `body` as the device composes it: key A's signature over `date` (or `sig`), then the body.
std::string stored(const char* date, const std::string& body, const char* sig = nullptr) {
  const std::string s = sig ? sig : signFor("A", date, body);
  char head[256];
  const size_t n = orch::storedPricesHeader(head, sizeof head, s.c_str());
  TEST_ASSERT_TRUE(n > 0);
  return std::string(head, n) + body;
}

void hostSha256(const uint8_t* d, size_t n, uint8_t out[32]) {   // the host's stand-in for the device's mbedtls
  nimbus::crypto::Sha256 h;
  h.update(d, n);
  h.final(out);
}

const char* acceptInto(orch::PriceFile& f, const std::string& blob, orch::SigVerifyFn v = &verifyKeyA) {
  orch::PriceCrypto c;
  c.sha256 = &hostSha256;
  c.verify = v;
  return orch::acceptStoredPrices(blob.data(), blob.size(), c, f);
}

// Put a document in force (parsed by the product parser).
void useFile(const std::string& d) {
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  orch::setActivePriceFile(&g_file);
}

std::string readFile(const char* path) {
  std::string out;
  FILE* f = std::fopen(path, "rb");
  if (!f) return out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

const char* kNewer = "2099-01-01";   // after any table date
const char* kOlder = "2000-01-01";   // before any table date

orch::PriceRow price(const char* prov, const char* model, const orch::PriceTiers& t = orch::PriceTiers{}) {
  return orch::priceFor(prov, model, t);
}

}  // namespace

void setUp() { setUpFile(); }
void tearDown() { orch::setActivePriceFile(nullptr); }

// ---- 1. the committed file is the table ------------------------------------------------------------------

void test_the_committed_file_is_the_built_in_table_row_for_row() {
  const std::string d = readFile("tools/release/prices.txt");
  TEST_ASSERT_TRUE_MESSAGE(!d.empty(), "tools/release/prices.txt is missing");
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL_STRING(orch::kBuiltinPricesAsOf, g_file.date);
  TEST_ASSERT_EQUAL(0, g_file.held);
  size_t models = 0;
  for (const orch::BuiltinPrice& b : orch::kBuiltinPrices) {
    if (std::strcmp(b.family, "*") == 0) continue;
    TEST_ASSERT_LESS_THAN(g_file.count, models);
    const orch::BuiltinPrice& r = g_file.rows[models++].row;
    TEST_ASSERT_EQUAL_STRING(b.slot, r.slot);
    TEST_ASSERT_EQUAL_STRING(b.family, r.family);
    const uint32_t want[7] = {b.microIn, b.microOut, b.microPerKCalls, b.microCacheR, b.microCacheW,
                              b.microCacheW1h, b.longOver};
    const uint32_t got[7] = {r.microIn, r.microOut, r.microPerKCalls, r.microCacheR, r.microCacheW,
                             r.microCacheW1h, r.longOver};
    TEST_ASSERT_EQUAL_UINT32_ARRAY_MESSAGE(want, got, 7, b.family);
  }
  TEST_ASSERT_EQUAL(models, g_file.count);
}

// ---- 2. precedence, one test per adjacent pair ---------------------------------------------------------------

void test_owner_beats_router() {
  useFile(doc(kNewer, "row p=anthropic m=claude-sonnet-5 in=1000000 out=5000000 cr=100000 cw=1250000 cw1h=2000000\n"));
  orch::ModelLedger M;
  orch::ModelRate rt{};
  std::snprintf(rt.prov, sizeof rt.prov, "cumulo");
  std::snprintf(rt.model, sizeof rt.model, "anthropic/claude-sonnet-5");
  rt.microIn = 3000000;
  rt.microOut = 9000000;
  M.replaceRouterRates({rt});
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)M.setOwnerRate("cumulo", "anthropic/claude-sonnet-5", 4000000, 8000000));
  orch::PriceTiers t;
  t.models = &M;
  const orch::PriceRow p = price("cumulo", "anthropic/claude-sonnet-5", t);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::Owner, (int)p.rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(4000000, p.rate.in);
}

void test_router_beats_owner_provider_price() {
  useFile(doc(kNewer, "row p=anthropic m=claude-sonnet-5 in=1000000 out=5000000 cr=100000 cw=1250000 cw1h=2000000\n"));
  orch::ModelLedger M;
  orch::ModelRate rt{};
  std::snprintf(rt.prov, sizeof rt.prov, "cumulo");
  std::snprintf(rt.model, sizeof rt.model, "anthropic/claude-sonnet-5");
  rt.microIn = 3000000;
  rt.microOut = 9000000;
  M.replaceRouterRates({rt});
  orch::PriceTiers t;
  t.models = &M;
  t.provIn = 6000000;
  t.provOut = 7000000;
  const orch::PriceRow p = price("cumulo", "anthropic/claude-sonnet-5", t);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::Router, (int)p.rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(3000000, p.rate.in);
}

void test_owner_provider_price_beats_the_file_row() {
  useFile(doc(kNewer, "row p=anthropic m=claude-sonnet-5 in=1000000 out=5000000 cr=100000 cw=1250000 cw1h=2000000\n"));
  orch::PriceTiers t;
  t.provIn = 6000000;
  t.provOut = 7000000;
  const orch::PriceRow p = price("anthropic", "claude-sonnet-5", t);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::Provider, (int)p.rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(6000000, p.rate.in);
}

void test_a_newer_file_row_beats_the_built_in_row() {
  useFile(doc(kNewer, "row p=anthropic m=claude-sonnet-5 in=1000000 out=5000000 cr=50000 cw=1250000 cw1h=2000000\n"));
  const orch::PriceRow p = price("anthropic", "claude-sonnet-5");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)p.rate.srcIn);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)p.rate.srcOut);
  TEST_ASSERT_EQUAL_UINT64(1000000, p.rate.in);
  TEST_ASSERT_EQUAL_UINT64(5000000, p.rate.out);
  TEST_ASSERT_EQUAL_UINT64(50000, p.rate.cacheR);     // the file's own column
  TEST_ASSERT_EQUAL_UINT64(1250000, p.rate.cacheW);   // the slot's stated share of the file's input
  TEST_ASSERT_TRUE(p.rate.approx());                   // shown '~' like the table's rows
  // A dated id of the family takes the same row (the table's family rule).
  TEST_ASSERT_EQUAL_UINT64(1000000, price("anthropic", "claude-sonnet-5-20991231").rate.in);
  // A Cumulo key reads its upstream's file row as it reads the table's.
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)price("cumulo", "anthropic/claude-sonnet-5").rate.srcIn);
}

void test_a_file_not_newer_than_the_table_never_replaces_a_built_in_row() {
  for (const char* date : {kOlder, orch::kBuiltinPricesAsOf}) {
    useFile(doc(date, "row p=anthropic m=claude-sonnet-5 in=1000000 out=5000000 cr=100000 cw=1250000 cw1h=2000000\n"));
    const orch::PriceRow p = price("anthropic", "claude-sonnet-5");
    TEST_ASSERT_EQUAL_MESSAGE((int)orch::RateSrc::BuiltinModel, (int)p.rate.srcIn, date);
    TEST_ASSERT_EQUAL_UINT64(orch::builtinModelPrice("anthropic", "claude-sonnet-5")->microIn, p.rate.in);
  }
}

void test_the_built_in_row_beats_a_file_without_that_model() {
  useFile(doc(kNewer, "row p=anthropic m=claude-opus-5 in=5000000 out=25000000 cr=500000 cw=6250000 cw1h=10000000\n"));
  const orch::PriceRow p = price("anthropic", "claude-sonnet-5");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)p.rate.srcIn);
}

void test_a_file_row_beats_the_unknown_model_price_whatever_its_date() {
  for (const char* date : {kOlder, kNewer}) {
    useFile(doc(date, "row p=anthropic m=claude-fable-9 in=7000000 out=35000000\n"));
    const orch::PriceRow p = price("anthropic", "claude-fable-9");
    TEST_ASSERT_EQUAL_MESSAGE((int)orch::RateSrc::PriceFile, (int)p.rate.srcIn, date);
    TEST_ASSERT_EQUAL_UINT64(7000000, p.rate.in);
    TEST_ASSERT_EQUAL_UINT64(35000000, p.rate.out);
  }
  // A longer family than any built-in row is a model the table lacks: the file prices it at any date.
  useFile(doc(kOlder, "row p=openai m=gpt-6-luna-pro in=300000 out=900000\n"));
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)price("openai", "gpt-6-luna-pro").rate.srcIn);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)price("openai", "gpt-6-luna").rate.srcIn);
}

void test_the_unknown_model_price_beats_the_slot_default() {
  useFile(doc(kNewer, "row p=anthropic m=claude-fable-9 in=7000000 out=35000000\n"));
  TEST_ASSERT_EQUAL((int)orch::RateSrc::UnknownHighest, (int)price("anthropic", "claude-unknown-1").rate.srcIn);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinProv, (int)price("anthropic", "").rate.srcIn);
}

void test_the_owner_price_beats_a_file_row() {
  useFile(doc(kNewer, "row p=anthropic m=claude-fable-9 in=7000000 out=35000000\n"));
  orch::ModelLedger M;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)M.setOwnerRate("anthropic", "claude-fable-9", 1000000, 2000000));
  orch::PriceTiers t;
  t.models = &M;
  const orch::PriceRow p = price("anthropic", "claude-fable-9", t);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::Owner, (int)p.rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(1000000, p.rate.in);
  // The owner's cache price beats the file's cache column too.
  orch::ModelRate cr{};
  cr.microCacheR = 11;
  TEST_ASSERT_EQUAL((int)orch::RateEdit::Ok, (int)M.setOwnerRate("anthropic", "claude-fable-9", cr));
  TEST_ASSERT_EQUAL_UINT64(11, price("anthropic", "claude-fable-9", t).rate.cacheR);
}

void test_a_file_row_with_a_long_tier_prices_its_long_key() {
  useFile(doc(kNewer, "row p=anthropic m=claude-haiku-9 in=100000 out=500000 long=100000\n"
                      "row p=anthropic m=claude-haiku-9:long in=500000 out=2500000\n"));
  const orch::PriceRow p = price("anthropic", "claude-haiku-9");
  TEST_ASSERT_EQUAL_UINT32(100000, p.longOver);
  TEST_ASSERT_EQUAL_UINT64(500000, p.longRate.in);
  TEST_ASSERT_EQUAL_UINT64(500000, price("anthropic", "claude-haiku-9:long").rate.in);
}

// ---- 3. the fresh device and a file equal to the table ----------------------------------------------------

void test_no_file_and_a_file_equal_to_the_table_price_every_id_as_the_table_does() {
  const std::string d = readFile("tools/release/prices.txt");
  std::vector<orch::PriceRow> base;
  std::vector<std::pair<std::string, std::string>> ids;
  for (const orch::BuiltinPrice& b : orch::kBuiltinPrices) {
    ids.push_back({b.slot, std::strcmp(b.family, "*") == 0 ? "" : b.family});
    ids.push_back({b.slot, std::string(b.family) + "-unknown-x"});
  }
  ids.push_back({"cumulo", "anthropic/claude-sonnet-5"});
  for (const auto& id : ids) base.push_back(price(id.first.c_str(), id.second.c_str()));
  useFile(d);   // the committed file: same rows, same date as the table
  for (size_t i = 0; i < ids.size(); ++i) {
    const orch::PriceRow p = price(ids[i].first.c_str(), ids[i].second.c_str());
    TEST_ASSERT_TRUE_MESSAGE(p.rate.srcIn != orch::RateSrc::PriceFile, ids[i].second.c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(base[i].rate.in, p.rate.in, ids[i].second.c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(base[i].rate.out, p.rate.out, ids[i].second.c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(base[i].rate.cacheR, p.rate.cacheR, ids[i].second.c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(base[i].rate.cacheW1h, p.rate.cacheW1h, ids[i].second.c_str());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(base[i].longRate.in, p.longRate.in, ids[i].second.c_str());
  }
}

// ---- 4. failure classes ---------------------------------------------------------------------------------

const std::string kOneRow = "row p=anthropic m=claude-fable-9 in=7000000 out=35000000\n";

void test_a_good_file_is_accepted_and_the_verifier_gets_the_signed_message() {
  const std::string body = doc("2027-01-15", kOneRow);
  orch::PriceFile f;
  TEST_ASSERT_NULL(acceptInto(f, stored("2027-01-15", body)));
  TEST_ASSERT_EQUAL_STRING("2027-01-15", f.date);
  TEST_ASSERT_EQUAL(1, f.count);
  char msg[160];
  const size_t n = orch::pricesSigMessage(msg, sizeof msg, "2027-01-15", shaHex(body).c_str());
  TEST_ASSERT_EQUAL_STRING(msg, g_lastMsg.c_str());
  TEST_ASSERT_EQUAL(n, g_lastMsg.size());
}

void test_the_signed_message_is_the_release_tools() {
  // tools/test_make_manifest.py pins make_manifest.py --print-prices-message to the same bytes.
  char msg[160];
  const char* sha = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff";
  orch::pricesSigMessage(msg, sizeof msg, "2026-12-20", sha);
  TEST_ASSERT_EQUAL_STRING("nimbus-prices-v1\n2026-12-20\n"
                           "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n", msg);
  TEST_ASSERT_EQUAL(0, orch::pricesSigMessage(msg, sizeof msg, "2026-12", sha));
  TEST_ASSERT_EQUAL(0, orch::pricesSigMessage(msg, sizeof msg, "2026-12-20", "ABCD"));
  TEST_ASSERT_EQUAL(0, orch::storedPricesHeader(msg, sizeof msg, ""));        // no signature
  TEST_ASSERT_EQUAL(0, orch::storedPricesHeader(msg, sizeof msg, "ab\ncd"));  // two lines
  TEST_ASSERT_EQUAL(0, orch::storedPricesHeader(msg, 6, "Z29vZHNpZyE="));      // no room
  TEST_ASSERT_EQUAL(13, orch::storedPricesHeader(msg, sizeof msg, "Z29vZHNpZyE="));
}

void test_a_bad_signature_or_a_wrong_key_is_refused() {
  const std::string body = doc("2027-01-15", kOneRow);
  orch::PriceFile f;
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", body), &verifyKeyB));        // wrong key
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", body, "YmFkc2lnISE=")));     // bad sig
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", body, "bm9wZQ==")));         // too short

  TEST_ASSERT_EQUAL(0, f.count);
}

void test_a_truncated_or_tampered_or_oversized_file_is_refused() {
  const std::string body = doc("2027-01-15", kOneRow);
  const std::string blob = stored("2027-01-15", body);
  orch::PriceFile f;
  for (size_t cut = 1; cut < blob.size(); cut += 7) {   // every truncation point class
    const char* err = acceptInto(f, blob.substr(0, cut));
    TEST_ASSERT_NOT_NULL_MESSAGE(err, std::to_string(cut).c_str());
    TEST_ASSERT_EQUAL(0, f.count);
  }
  std::string tampered = blob;   // one digit of a price: still a valid document, no longer the signed one
  tampered[tampered.size() - 5] = tampered[tampered.size() - 5] == '1' ? '2' : '1';
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, tampered));
  const std::string big = doc("2027-01-15", kOneRow + "note " + std::string(orch::kPriceFileMaxBytes, 'x') + "\n");
  TEST_ASSERT_EQUAL_STRING("size", acceptInto(f, stored("2027-01-15", big)));
  TEST_ASSERT_EQUAL_STRING("size", orch::parsePriceDoc(big.data(), big.size(), f));
}

void test_a_signed_date_that_is_not_the_files_date_is_refused() {
  const std::string body = doc("2027-01-15", kOneRow);
  orch::PriceFile f;
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-02-01", body)));   // signed over another date
  TEST_ASSERT_EQUAL(0, f.count);
  // The date changed inside a signed document: the message is rebuilt from the document's own date.
  std::string redated = stored("2027-01-15", body);
  const size_t at = redated.find("2027-01-15");
  redated.replace(at, 10, "2027-01-16");
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, redated));
}

void test_a_signature_swapped_between_two_documents_is_refused() {
  const std::string one = doc("2027-01-15", kOneRow);
  const std::string two = doc("2027-01-15", "row p=openai m=gpt-9 in=1 out=2\n");
  orch::PriceFile f;
  TEST_ASSERT_NULL(acceptInto(f, stored("2027-01-15", one)));
  TEST_ASSERT_NULL(acceptInto(f, stored("2027-01-15", two)));
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", one, signFor("A", "2027-01-15", two).c_str())));
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", two, signFor("A", "2027-01-15", one).c_str())));
}

void test_malformed_documents_are_refused_whole() {
  struct Case {
    std::string d;
    const char* why;
  } cases[] = {
      {"{\"schema\":1}", "schema"},
      {"nimbus-prices 2\ndate 2027-01-15\n" + kOneRow, "schema"},
      {"date 2027-01-15\n" + kOneRow, "schema"},
      {"nimbus-prices 1\ndate 2027-1-15\n" + kOneRow, "date"},
      {"nimbus-prices 1\ndate 2027-01-150\n" + kOneRow, "date"},
      {"nimbus-prices 1\n" + kOneRow, "date"},
      {doc("2027-01-15", "date 2027-01-16\n" + kOneRow), "date"},
      {"nimbus-prices 1\ndate 2027-01-15\n", "rows"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=0 out=5\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x out=5\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=-1 out=5\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=1.5 out=5\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=4294967296 out=5\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=5 out=5x\n"), "price"},
      {doc("2027-01-15", "row p=anthropic m=claude-x in=5 cr=-2\n"), "price"},
      {doc("2027-01-15", kOneRow + "row p=openai m=gpt-x in=0\n"), "price"},
  };
  for (const Case& c : cases) {
    orch::PriceFile f;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.why, orch::parsePriceDoc(c.d.data(), c.d.size(), f), c.d.c_str());
    TEST_ASSERT_EQUAL(0, f.count);
    TEST_ASSERT_EQUAL_STRING("", f.date);
  }
}

void test_unknown_fields_are_ignored() {
  const std::string d = "nimbus-prices 1\nnote x\ndate 2027-01-15\n"
                        "row p=anthropic m=claude-fable-9 in=7000000 out=35000000 region=eu\n\n";
  orch::PriceFile f;
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), f));
  TEST_ASSERT_EQUAL(1, f.count);
}

void test_rows_the_device_cannot_use_are_held_back_and_listed() {
  std::string rows =
      "row p=anthropic m=claude-sonnet-5 in=100000 out=10000000\n"      // in 1/20 of the table
      "row p=anthropic m=claude-opus-5 in=5000000 out=260000000\n"      // out over 10x
      "row p=anthropic m=* in=3000000 out=15000000\n"                   // a provider default
      "row p=Bad_Slot m=claude-x in=3000000 out=15000000\n"             // an unusable provider
      "row p=anthropic m=bad\"id in=3000000 out=15000000\n"             // an unusable model id
      "row p=anthropic m=claude-sonnet-5-5 in=2000000 out=10000000 cr=100000 cw=2500000 cw1h=4000000\n"   // in bound: kept
      "row p=anthropic m=claude-opus-5-5 in=400000 out=2000000 cr=20000 cw=500000 cw1h=800000\n";   // 1/10: kept
  const std::string d = doc(kNewer, rows);
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL(2, g_file.count);
  TEST_ASSERT_EQUAL(5, g_file.held);
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5", g_file.heldIds[0]);
  TEST_ASSERT_EQUAL_STRING("claude-opus-5", g_file.heldIds[1]);
  TEST_ASSERT_EQUAL_STRING("*", g_file.heldIds[2]);
  orch::setActivePriceFile(&g_file);
  // A held-back row keeps the built-in price.
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)price("anthropic", "claude-sonnet-5").rate.srcIn);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)price("anthropic", "claude-opus-5-5").rate.srcIn);
  char line[640];
  TEST_ASSERT_TRUE(orch::priceStatusLine(line, sizeof line, &g_file, nullptr) > 0);
  TEST_ASSERT_NOT_NULL_MESSAGE(std::strstr(line, " 5 rows from the file were held back: claude-sonnet-5, "
                                                 "claude-opus-5, *, claude-x, ?."), line);
}

void test_rows_past_the_cap_are_held_back_never_dropped_silently() {
  std::string rows;
  for (size_t i = 0; i < orch::kPriceFileMaxRows + 3; ++i)
    rows += "row p=openai m=gpt-new-" + std::to_string(i) + " in=1000 out=2000\n";
  const std::string d = doc(kNewer, rows);
  TEST_ASSERT_LESS_OR_EQUAL(orch::kPriceFileMaxBytes, d.size());
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL(orch::kPriceFileMaxRows, g_file.count);
  TEST_ASSERT_EQUAL(3, g_file.held);
}

// ---- the manifest's entry -------------------------------------------------------------------------------

std::string manifest(const std::string& prices, bool withVariant = true) {
  std::string m = R"({"schema":2,"version":"v6.1.0",)";
  if (!prices.empty()) m += "\"prices\":" + prices + ",";
  m += R"("variants":{)";
  if (withVariant)
    m += R"("nimbus-tft":{"url":"https://x/f.bin","size":1000000,)"
         R"("sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":"Z29vZHNpZyE="})";
  return m + "}}";
}
const char* kRefOk = R"({"date":"2027-01-15","size":2480,)"
                     R"("sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",)"
                     R"("sig":"Z29vZHNpZyE="})";

void test_the_manifest_carries_the_price_entry() {
  ota::ManifestInfo m;
  const std::string j = manifest(kRefOk);
  TEST_ASSERT_TRUE(ota::parseManifest(j.data(), j.size(), "nimbus-tft", m));
  TEST_ASSERT_TRUE(m.prices.present);
  TEST_ASSERT_EQUAL_STRING("2027-01-15", m.prices.date);
  TEST_ASSERT_EQUAL_UINT32(2480, m.prices.size);
  TEST_ASSERT_EQUAL_STRING("Z29vZHNpZyE=", m.prices.sig);
  // A device type with no image still reads it (prices are for every typed device).
  ota::ManifestInfo n;
  const std::string k = manifest(kRefOk, false);
  const char* err = nullptr;
  TEST_ASSERT_FALSE(ota::parseManifest(k.data(), k.size(), "nimbus-tft", n, &err));
  TEST_ASSERT_EQUAL_STRING("variant", err);
  TEST_ASSERT_TRUE(n.prices.present);
  // No entry: nothing announced.
  ota::ManifestInfo o;
  const std::string l = manifest("");
  TEST_ASSERT_TRUE(ota::parseManifest(l.data(), l.size(), "nimbus-tft", o));
  TEST_ASSERT_FALSE(o.prices.present);
  TEST_ASSERT_NULL(o.prices.err);
}

void test_a_malformed_price_entry_never_fails_the_firmware_manifest() {
  const char* bad[] = {
      R"("x")",
      R"({"date":"2027-1-15","size":10,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":"Z29vZHNpZyE="})",
      R"({"date":"2027-01-15","size":0,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":"Z29vZHNpZyE="})",
      R"({"date":"2027-01-15","size":16385,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":"Z29vZHNpZyE="})",
      R"({"date":"2027-01-15","size":10,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":"%%"})",
      R"({"date":"2027-01-15","size":10,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff","sig":""})",
      R"({"date":"2027-01-15","size":10,"sha256":"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"})",
  };
  for (const char* b : bad) {
    ota::ManifestInfo m;
    const std::string j = manifest(b);
    TEST_ASSERT_TRUE_MESSAGE(ota::parseManifest(j.data(), j.size(), "nimbus-tft", m), b);
    TEST_ASSERT_FALSE_MESSAGE(m.prices.present, b);
    TEST_ASSERT_NOT_NULL_MESSAGE(m.prices.err, b);
    TEST_ASSERT_EQUAL_STRING("v6.1.0", m.version);
  }
}

void test_the_file_sits_beside_the_manifest() {
  char url[256];
  TEST_ASSERT_TRUE(ota::siblingUrl("https://github.com/o/r/releases/latest/download/manifest.json",
                                   orch::kPriceFileName, url, sizeof url));
  TEST_ASSERT_EQUAL_STRING("https://github.com/o/r/releases/latest/download/prices.txt", url);
  TEST_ASSERT_FALSE(ota::siblingUrl("http://x/manifest.json", orch::kPriceFileName, url, sizeof url));
  TEST_ASSERT_TRUE(ota::candidateUrl("https://h/a/manifest.json", url, sizeof url));
  TEST_ASSERT_EQUAL_STRING("https://h/a/manifest-candidate.json", url);
}

// ---- 5. restart -----------------------------------------------------------------------------------------

void test_what_was_stored_loads_back_to_the_same_table() {
  const std::string body = doc("2027-01-15", kOneRow + "row p=openai m=gpt-9 in=1 out=2 cw1h=3\n");
  const std::string blob = stored("2027-01-15", body);
  orch::PriceFile a, b;
  TEST_ASSERT_NULL(acceptInto(a, blob));   // the fetch
  TEST_ASSERT_NULL(acceptInto(b, blob));   // the next boot reads the stored bytes back
  TEST_ASSERT_EQUAL_STRING(a.date, b.date);
  TEST_ASSERT_EQUAL(a.count, b.count);
  for (uint16_t i = 0; i < a.count; ++i) {
    TEST_ASSERT_EQUAL_STRING(a.rows[i].row.family, b.rows[i].row.family);
    TEST_ASSERT_EQUAL_UINT32(a.rows[i].row.microCacheW1h, b.rows[i].row.microCacheW1h);
    TEST_ASSERT_EQUAL_PTR(b.rows[i].family, b.rows[i].row.family);   // the rows point into their own table
  }
  // A stored file whose bytes changed on flash fails the same check at load.
  std::string flipped = blob;
  flipped[flipped.size() / 2] ^= 0x01;
  TEST_ASSERT_NOT_NULL(acceptInto(b, flipped));
  TEST_ASSERT_EQUAL(0, b.count);
  TEST_ASSERT_EQUAL_STRING("stored", acceptInto(b, std::string()));
  // No signature line, or a cut one: a content failure (deleted at load), never "could not check".
  const char* bare = acceptInto(b, body);
  TEST_ASSERT_TRUE(bare && bare != orch::kPriceCheckUnavailable);
  std::string cut = blob;
  cut.erase(4, 6);   // six characters out of the signature line
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(b, cut));
  TEST_ASSERT_EQUAL_PTR(orch::kPriceCheckUnavailable, acceptInto(b, blob, &verifyUnavailable));
}

// ---- 6. the fetch cadence -------------------------------------------------------------------------------

void test_the_fetch_is_due_only_for_a_newer_file_once_a_day() {
  orch::PriceTry none;
  TEST_ASSERT_TRUE(orch::priceFetchDue("2027-01-15", "", none, 0));             // fresh device
  TEST_ASSERT_TRUE(orch::priceFetchDue("2027-01-15", "2026-12-20", none, 0));   // newer
  TEST_ASSERT_FALSE(orch::priceFetchDue("2027-01-15", "2027-01-15", none, 0));  // the same file
  TEST_ASSERT_FALSE(orch::priceFetchDue("2026-11-01", "2027-01-15", none, 0));  // an older file never
  TEST_ASSERT_FALSE(orch::priceFetchDue("", "", none, 0));                      // nothing announced
  TEST_ASSERT_FALSE(orch::priceFetchDue("2027-1-15", "", none, 0));             // a malformed date
  orch::PriceTry tried;
  std::snprintf(tried.date, sizeof tried.date, "2027-01-15");
  tried.atMs = 1000;
  // No hammering: every check within the day after a try of that date is refused.
  for (uint32_t dt = 0; dt < orch::kPriceRetryMs; dt += orch::kPriceRetryMs / 97)
    TEST_ASSERT_FALSE(orch::priceFetchDue("2027-01-15", "", tried, 1000 + dt));
  TEST_ASSERT_TRUE(orch::priceFetchDue("2027-01-15", "", tried, 1000 + orch::kPriceRetryMs));
  TEST_ASSERT_TRUE(orch::priceFetchDue("2027-02-01", "", tried, 1001));   // a new date is tried at once
  tried.atMs = 0xFFFFF000u;                                                // uptime wraps
  TEST_ASSERT_FALSE(orch::priceFetchDue("2027-01-15", "", tried, 0x00001000u));
}

// ---- the owner's line -----------------------------------------------------------------------------------

void test_the_status_line_says_where_prices_come_from() {
  char line[640];
  TEST_ASSERT_TRUE(orch::priceStatusLine(line, sizeof line, nullptr, nullptr) > 0);
  TEST_ASSERT_EQUAL_STRING("Prices: built-in table of 2026-12-22.", line);
  useFile(doc("2027-01-15", kOneRow));
  orch::priceStatusLine(line, sizeof line, &g_file, "sig");
  TEST_ASSERT_EQUAL_STRING("Prices: built-in table of 2026-12-22, updated 2027-01-15 from the price file. "
                           "The last price file was not used: its signature did not verify.", line);
  TEST_ASSERT_EQUAL(0, orch::priceStatusLine(line, 16, &g_file, nullptr));
}

// ---- the review of da57a4607 ------------------------------------------------------------------------------

// Finding 1: a dated id of a built-in family is a model the table prices; an older file never beats it, a newer
// file does only inside the bound, and a row outside it is held back and listed.
void test_a_dated_id_of_a_built_in_family_follows_the_date_rule_and_the_bound() {
  const char* id = "claude-sonnet-5-20261001";
  const uint32_t table = orch::builtinModelPrice("anthropic", id)->microIn;   // claude-sonnet-5's row
  useFile(doc(kOlder, "row p=anthropic m=claude-sonnet-5-20261001 in=1500000 out=8000000 cr=150000 cw=1875000 cw1h=3000000\n"));
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)price("anthropic", id).rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(table, price("anthropic", id).rate.in);
  useFile(doc(kNewer, "row p=anthropic m=claude-sonnet-5-20261001 in=1500000 out=8000000 cr=150000 cw=1875000 cw1h=3000000\n"));
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)price("anthropic", id).rate.srcIn);
  TEST_ASSERT_EQUAL_UINT64(1500000, price("anthropic", id).rate.in);
  const std::string d = doc(kNewer, "row p=anthropic m=claude-sonnet-5-20261001 in=1 out=1\n"
                                    "row p=anthropic m=claude-opus-5-5-20261201 in=1 out=1\n");
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL(0, g_file.count);
  TEST_ASSERT_EQUAL(2, g_file.held);
  TEST_ASSERT_EQUAL_STRING("claude-opus-5-5-20261201", g_file.heldIds[1]);
  orch::setActivePriceFile(&g_file);
  TEST_ASSERT_EQUAL_UINT64(table, price("anthropic", id).rate.in);
}

// Finding 2: a check that could not run is told from a signature that does not verify.
void test_a_check_that_could_not_run_is_not_a_bad_signature() {
  const std::string body = doc("2027-01-15", kOneRow);
  orch::PriceFile f;
  const char* err = acceptInto(f, stored("2027-01-15", body), &verifyUnavailable);
  TEST_ASSERT_EQUAL_PTR(orch::kPriceCheckUnavailable, err);   // the caller keeps the file
  TEST_ASSERT_EQUAL_STRING("sig", acceptInto(f, stored("2027-01-15", body), &verifyKeyB));
  TEST_ASSERT_EQUAL_PTR(orch::kPriceCheckUnavailable, acceptInto(f, stored("2027-01-15", body), nullptr));
}

void test_the_mbedtls_results_map_to_their_verdicts() {
  struct Case {
    int rc;
    orch::SigVerdict v;
  } cases[] = {
      {0, orch::SigVerdict::Good},
      {-0x4E00, orch::SigVerdict::Bad},           // ECP verify failed
      {-0x4C00, orch::SigVerdict::Bad},           // ECP signature length mismatch
      {-0x3900, orch::SigVerdict::Bad},           // PK signature length mismatch
      {-0x4F80 - 0x0062, orch::SigVerdict::Bad},  // bad input + ASN.1 unexpected tag (malformed DER)
      {-0x4F80 - 0x0066, orch::SigVerdict::Bad},  // bad input + ASN.1 length mismatch
      {-0x4F80 - 0x006A, orch::SigVerdict::Unavailable},   // bad input + ASN.1 allocation failed
      {-0x4F80 - 0x0010, orch::SigVerdict::Unavailable},   // bad input + MPI allocation failed
      {-0x4D80, orch::SigVerdict::Unavailable},   // ECP allocation failed
      {-0x3F80, orch::SigVerdict::Unavailable},   // PK allocation failed
      {-0x0010, orch::SigVerdict::Unavailable},   // MPI allocation failed
      {-0x4F80, orch::SigVerdict::Unavailable},   // bad input alone (not a signature verdict)
      {-0x3D00, orch::SigVerdict::Unavailable},   // a key that would not parse
  };
  for (const Case& c : cases) TEST_ASSERT_EQUAL_MESSAGE((int)c.v, (int)orch::sigVerdictOf(c.rc), std::to_string(c.rc).c_str());
}

// Finding 3: a request over the tier the FILE sets files under "<model>:long", through TurnSpend::add.
void test_the_ledger_files_a_long_request_by_the_files_tier() {
  nimbus::orch::TokenUsage use;
  use.responses = 1;
  use.promptTokens = 70000;
  use.maxRequestIn = 70000;
  orch::TurnSpend t;
  t.add("anthropic", "claude-haiku-5-5", use);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", t.slot[0].model);   // the table's tier is 100,000
  useFile(doc(kNewer, "row p=anthropic m=claude-haiku-5-5 in=100000 out=500000 cr=10000 cw=125000 cw1h=200000 long=50000\n"
                      "row p=anthropic m=claude-haiku-5-5:long in=500000 out=2500000 cr=50000 cw=625000 cw1h=1000000\n"
                      "row p=anthropic m=claude-haiku-9 in=100000 out=500000 long=60000\n"
                      "row p=anthropic m=claude-haiku-9:long in=500000 out=2500000\n"));
  orch::TurnSpend u;
  u.add("anthropic", "claude-haiku-5-5", use);   // a lowered tier
  u.add("anthropic", "claude-haiku-9", use);     // a tier only the file has
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5:long", u.slot[0].model);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9:long", u.slot[1].model);
  use.maxRequestIn = 40000;
  orch::TurnSpend v;
  v.add("anthropic", "claude-haiku-9", use);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9", v.slot[0].model);
}

// Finding 4: a row with no output price where the table bills one is held back; a second row for one model too.
void test_a_row_without_an_output_price_or_a_second_row_is_held_back() {
  const std::string d = doc(kNewer, "row p=anthropic m=claude-sonnet-5 in=2000000\n"           // table bills output
                                    "row p=anthropic m=claude-new-9 in=2000000 out=0\n"        // slot default does
                                    "row p=openai m=text-embedding-3-small in=20000\n"          // the table bills none
                                    "row p=anthropic m=claude-opus-5 in=5000000 out=25000000 cr=500000 cw=6250000 cw1h=10000000\n"
                                    "row p=anthropic m=claude-opus-5 in=4000000 out=20000000 cr=400000 cw=5000000 "
                                    "cw1h=8000000\n");   // a second row, in bound
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL(2, g_file.count);
  TEST_ASSERT_EQUAL(3, g_file.held);
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5", g_file.heldIds[0]);
  TEST_ASSERT_EQUAL_STRING("claude-new-9", g_file.heldIds[1]);
  TEST_ASSERT_EQUAL_STRING("claude-opus-5", g_file.heldIds[2]);
  orch::setActivePriceFile(&g_file);
  TEST_ASSERT_EQUAL_UINT64(5000000, price("anthropic", "claude-opus-5").rate.in);   // the first row stands
  TEST_ASSERT_EQUAL((int)orch::RateSrc::PriceFile, (int)price("openai", "text-embedding-3-small").rate.srcIn);
}

// Review (f): the model list's own price (modelPrice, GET /api/models) reads a file row.
void test_the_model_list_shows_a_file_row() {
  orch::ModelInfo m;
  m.id = "claude-fable-9";
  useFile(doc(kNewer, kOneRow));
  const orch::ModelPrice p = orch::modelPrice("anthropic", m);
  TEST_ASSERT_EQUAL_UINT32(7000000, p.in);
  TEST_ASSERT_EQUAL_UINT32(35000000, p.out);
  TEST_ASSERT_EQUAL_STRING("builtin", p.src);   // a list price, shown '~'
}

// ---- the review of be51a8c54 ------------------------------------------------------------------------------

namespace {
std::string billedKey(uint32_t promptTokens, const char* model) {
  nimbus::orch::TokenUsage use;
  use.responses = 1;
  use.promptTokens = promptTokens;
  use.maxRequestIn = promptTokens;
  orch::TurnSpend t;
  t.add("anthropic", model, use);
  return t.slot[0].model;
}
const char* kHaiku55 = "row p=anthropic m=claude-haiku-5-5 in=100000 out=500000 cr=10000 cw=125000 cw1h=200000";
const char* kHaiku55Long = "row p=anthropic m=claude-haiku-5-5:long in=500000 out=2500000 cr=50000 cw=625000 cw1h=1000000\n";
}  // namespace

// Finding 1: a size tier counts only with its ":long" row; the ledger and the request budget read one fact, and an
// unpriced tier key bills at the provider's highest price, never 0.
void test_a_tier_without_its_long_row_is_no_tier() {
  useFile(doc(kNewer, "row p=anthropic m=claude-haiku-9 in=100000 out=500000 long=60000\n"));
  TEST_ASSERT_EQUAL(1, g_file.count);
  TEST_ASSERT_EQUAL(1, g_file.held);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9", g_file.heldIds[0]);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9", billedKey(70000, "claude-haiku-9").c_str());
  TEST_ASSERT_EQUAL_UINT32(0, price("anthropic", "claude-haiku-9").longOver);   // the request budget's tier
  const orch::PriceRow lr = price("anthropic", "claude-haiku-9:long");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::UnknownHighest, (int)lr.rate.srcIn);
  TEST_ASSERT_TRUE(lr.rate.in > 0 && lr.rate.out > 0);
}

void test_a_long_row_held_back_by_the_cap_leaves_its_model_single_tier() {
  std::string rows;
  for (size_t i = 0; i + 1 < orch::kPriceFileMaxRows; ++i)
    rows += "row p=openai m=gpt-new-" + std::to_string(i) + " in=1000 out=2000\n";
  rows += "row p=anthropic m=claude-haiku-9 in=100000 out=500000 long=60000\n"
          "row p=anthropic m=claude-haiku-9:long in=500000 out=2500000\n";   // the 97th row: held by the cap
  useFile(doc(kNewer, rows));
  TEST_ASSERT_EQUAL(orch::kPriceFileMaxRows, g_file.count);
  TEST_ASSERT_EQUAL(2, g_file.held);   // the ":long" row by the cap, then its base's tier
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9", billedKey(70000, "claude-haiku-9").c_str());
  TEST_ASSERT_EQUAL_UINT32(0, price("anthropic", "claude-haiku-9").longOver);
}

void test_a_built_in_tier_stays_when_the_file_drops_it() {
  // long= left out of a newer row for a model the table gives a tier: the row is held back whole.
  useFile(doc(kNewer, std::string(kHaiku55) + "\n" + kHaiku55Long));
  TEST_ASSERT_EQUAL(1, g_file.count);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", g_file.heldIds[0]);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5:long", billedKey(120000, "claude-haiku-5-5").c_str());
  TEST_ASSERT_EQUAL_UINT32(100000, price("anthropic", "claude-haiku-5-5").longOver);
  // long= kept but its ":long" row missing: held back whole too, the built-in tier stays.
  useFile(doc(kNewer, std::string(kHaiku55) + " long=50000\n"));
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", g_file.heldIds[0]);
  TEST_ASSERT_EQUAL((int)orch::RateSrc::BuiltinModel, (int)price("anthropic", "claude-haiku-5-5").rate.srcIn);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5:long", billedKey(120000, "claude-haiku-5-5").c_str());
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", billedKey(70000, "claude-haiku-5-5").c_str());
  TEST_ASSERT_EQUAL_UINT32(100000, price("anthropic", "claude-haiku-5-5").longOver);
}

// The lookup's own rule, whatever a table holds (the parser never keeps such a row: test_a_tier_without_its_long_row_
// is_no_tier): a tier with no ":long" row is no tier for the ledger and the budget alike, and "<model>:long" is an
// unpriced key at the provider's highest price, never 0.
void test_the_lookup_never_bills_a_tier_without_its_row() {
  g_file.clear();
  orch::PriceFileRow& r = g_file.rows[g_file.count++];
  std::snprintf(r.slot, sizeof r.slot, "anthropic");
  std::snprintf(r.family, sizeof r.family, "claude-haiku-9");
  r.row = orch::BuiltinPrice{r.slot, r.family, 100000, 500000, 0, 0, 0, 0, 60000};
  std::snprintf(g_file.date, sizeof g_file.date, "%s", kNewer);
  orch::setActivePriceFile(&g_file);
  char key[orch::kModelKeyCap];
  TEST_ASSERT_FALSE(orch::longTierKey("anthropic", "claude-haiku-9", 70000, key));
  TEST_ASSERT_EQUAL_STRING("claude-haiku-9", billedKey(70000, "claude-haiku-9").c_str());
  TEST_ASSERT_EQUAL_UINT32(0, price("anthropic", "claude-haiku-9").longOver);
  const orch::PriceRow lr = price("anthropic", "claude-haiku-9:long");
  TEST_ASSERT_EQUAL((int)orch::RateSrc::UnknownHighest, (int)lr.rate.srcIn);
  TEST_ASSERT_TRUE(lr.rate.in > 0 && lr.rate.out > 0);
  // Every built-in id: the ledger's tier and the request budget's are one fact.
  orch::setActivePriceFile(nullptr);
  for (const orch::BuiltinPrice& b : orch::kBuiltinPrices) {
    if (std::strcmp(b.family, "*") == 0) continue;
    const uint32_t over = price(b.slot, b.family).longOver;
    for (uint32_t prompt : {1000u, 99999u, 100001u, 400000u})
      TEST_ASSERT_EQUAL_MESSAGE(over && prompt > over, orch::longTierKey(b.slot, b.family, prompt, key), b.family);
  }
}

// Finding 2: every column of a row is bounded against the built-in row that prices it.
void test_every_column_is_bounded_against_the_built_in_row() {
  const std::string opus = "row p=anthropic m=claude-opus-5 in=5000000 out=25000000";
  const char* cols[] = {" cr=500000 cw=6250000 cw1h=10000000",              // all in bound: kept
                        " cr=1 cw=6250000 cw1h=10000000",                   // cache read cut
                        " cr=500000 cw=1 cw1h=10000000",                    // 5-minute write cut
                        " cr=500000 cw=6250000 cw1h=1",                     // 1-hour write cut
                        " cr=500000 cw=6250000 cw1h=200000000",             // 1-hour write 20x
                        " cw=6250000 cw1h=10000000",                        // a cache price of the table dropped
                        " cr=500000 cw=6250000 cw1h=10000000 long=1000"};   // a tier the table has not
  for (size_t i = 0; i < sizeof cols / sizeof cols[0]; ++i) {
    const std::string d = doc(kNewer, opus + cols[i] + "\n");
    TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
    TEST_ASSERT_EQUAL_MESSAGE(i == 0 ? 1 : 0, g_file.count, cols[i]);
    TEST_ASSERT_EQUAL_MESSAGE(i == 0 ? 0 : 1, g_file.held, cols[i]);
  }
  // The size tier: 1/100 of the table's is held back; half of it is in bound.
  const std::string lo = doc(kNewer, std::string(kHaiku55) + " long=1000\n" + kHaiku55Long);
  TEST_ASSERT_NULL(orch::parsePriceDoc(lo.data(), lo.size(), g_file));
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", g_file.heldIds[0]);
  const std::string ok = doc(kNewer, std::string(kHaiku55) + " long=50000\n" + kHaiku55Long);
  TEST_ASSERT_NULL(orch::parsePriceDoc(ok.data(), ok.size(), g_file));
  TEST_ASSERT_EQUAL(2, g_file.count);
  TEST_ASSERT_EQUAL(0, g_file.held);
}

// Finding 3: only a content failure after a complete read deletes the stored file.
void test_only_a_content_failure_after_a_complete_read_deletes_the_stored_file() {
  using orch::PriceLoad;
  const size_t n = 3000;
  TEST_ASSERT_EQUAL((int)PriceLoad::Keep, (int)orch::priceLoadVerdict(false, 0, 0, nullptr));          // open failed
  TEST_ASSERT_EQUAL((int)PriceLoad::Keep, (int)orch::priceLoadVerdict(true, n, (size_t)-1, nullptr));  // read failed
  TEST_ASSERT_EQUAL((int)PriceLoad::Keep, (int)orch::priceLoadVerdict(true, n, n - 1, nullptr));       // short read
  TEST_ASSERT_EQUAL((int)PriceLoad::Keep, (int)orch::priceLoadVerdict(true, n, n, orch::kPriceCheckUnavailable));
  TEST_ASSERT_EQUAL((int)PriceLoad::InForce, (int)orch::priceLoadVerdict(true, n, n, nullptr));
  for (const char* bad : {"sig", "stored", "price", "schema", "size"})
    TEST_ASSERT_EQUAL_MESSAGE((int)PriceLoad::Delete, (int)orch::priceLoadVerdict(true, n, n, bad), bad);
  TEST_ASSERT_EQUAL((int)PriceLoad::Delete, (int)orch::priceLoadVerdict(true, orch::kPriceStoredCap + 1, 0, nullptr));
}

// ---- the review of 149a2e7a0 ------------------------------------------------------------------------------

// Finding 1: no downgrade. A fetched document's own signed date must be the announced one and newer than the held file.
void test_a_fetched_file_must_be_the_announced_one_and_newer_than_the_held() {
  TEST_ASSERT_EQUAL_PTR(orch::kPriceNotNewer, orch::fetchedDateProblem("2027-01-01", "2027-06-01", "2027-01-01"));
  TEST_ASSERT_EQUAL_PTR(orch::kPriceNotNewer, orch::fetchedDateProblem("2027-06-01", "2027-06-01", "2027-06-01"));
  TEST_ASSERT_EQUAL_PTR(orch::kPriceNotAnnounced, orch::fetchedDateProblem("2027-01-01", "2026-12-20", "2099-01-01"));
  TEST_ASSERT_EQUAL_PTR(orch::kPriceNotAnnounced, orch::fetchedDateProblem("2027-01-01", "", nullptr));
  TEST_ASSERT_NULL(orch::fetchedDateProblem("2027-07-01", "2027-06-01", "2027-07-01"));   // newer and announced
  TEST_ASSERT_NULL(orch::fetchedDateProblem("2027-07-01", "", "2027-07-01"));             // the first install
}

// Finding 3: a stored file that cannot be read heals after three checks; the counter is per state.
void test_an_unreadable_stored_file_heals_after_three_checks() {
  TEST_ASSERT_TRUE(orch::pricesMayFetch(true, 0));
  for (uint8_t fails = 0; fails < orch::kPriceLoadFailsToHeal; ++fails) TEST_ASSERT_FALSE(orch::pricesMayFetch(false, fails));
  TEST_ASSERT_TRUE(orch::pricesMayFetch(false, orch::kPriceLoadFailsToHeal));
  TEST_ASSERT_TRUE(orch::pricesMayFetch(false, 255));
  // While it heals no file is held, so the date rule asks only for the announced date.
  TEST_ASSERT_NULL(orch::fetchedDateProblem("2027-01-01", "", "2027-01-01"));
}

// Finding 4: the owner reads words, never a refusal code.
void test_every_refusal_reads_as_words() {
  for (const char* code : {"sig", "fetch", "prices-entry", orch::kPriceCheckUnavailable, "flash-write",
                           orch::kPriceUnreadable, orch::kPriceNotNewer, orch::kPriceNotAnnounced, "price", "size",
                           "schema", "date", "rows", "stored", "anything"}) {
    const char* w = orch::priceRefusalWords(code);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_NULL_MESSAGE(std::strchr(w, '-'), code);   // no machine key in the words
    TEST_ASSERT_TRUE_MESSAGE(std::strcmp(w, code) != 0, code);
  }
  TEST_ASSERT_EQUAL_STRING("it was not a newer price file", orch::priceRefusalWords(orch::kPriceNotNewer));
  TEST_ASSERT_EQUAL_STRING("the device could not read or check it now", orch::priceRefusalWords(orch::kPriceUnreadable));
  TEST_ASSERT_EQUAL_STRING("it could not be downloaded or saved", orch::priceRefusalWords("flash-write"));
  // An old or future per-call price (kc=) is an unknown key: the row stands, the token is ignored.
  const std::string kc = doc(kNewer, "row p=anthropic m=claude-fable-9 in=7000000 out=35000000 kc=5 kc=1.5\n");
  TEST_ASSERT_NULL(orch::parsePriceDoc(kc.data(), kc.size(), g_file));
  TEST_ASSERT_EQUAL(1, g_file.count);
  TEST_ASSERT_EQUAL_UINT32(0, g_file.rows[0].row.microPerKCalls);
}

// Finding 6: a "custom" row has no built-in row to bound it: held back.
void test_a_custom_slot_row_is_held_back() {
  const std::string d = doc(kNewer, "row p=custom m=my-model in=1 out=1\n");
  TEST_ASSERT_NULL(orch::parsePriceDoc(d.data(), d.size(), g_file));
  TEST_ASSERT_EQUAL(0, g_file.count);
  TEST_ASSERT_EQUAL_STRING("my-model", g_file.heldIds[0]);
}

// Lanes E2-SML3, E2-SML4: the stored file is read at the poll task's start, before Wi-Fi (so before its first turn and the first
// page), on engine 2 alone; a check that runs already is left to read it (one reader at a time).
void test_the_stored_file_is_read_before_the_first_turn() {
  const std::string poll = readFile("src/agent/telegram.cpp");
  const size_t task = poll.find("void pollTask(void*) {");
  const size_t loop = poll.find("while (g_running) {", task);
  TEST_ASSERT_TRUE(task != std::string::npos && loop != std::string::npos);
  const std::string start = poll.substr(task, loop - task);
  const size_t guard = start.find("NIMBUS_ENGINE == 2"), read = start.find("otaupd::readStoredPrices();"), end = start.find("#endif"),
               wifi = start.find("!wifiReady()");
  TEST_ASSERT_TRUE_MESSAGE(read < wifi, "read before a page can ask");
  TEST_ASSERT_TRUE(guard < read && read < end && end < wifi && wifi != std::string::npos);
  const std::string ota = readFile("src/sys/ota_update.cpp");
  const size_t fn = ota.find("void readStoredPrices() {");
  TEST_ASSERT_TRUE(fn != std::string::npos);
  const std::string body = ota.substr(fn, ota.find("\n}\n", fn) - fn);
  const size_t claim = body.find("g_taskRunning.compare_exchange_strong(idle, true)"), load = body.find("if (loadStoredPrices()) nimbus::orch::setPricesKnown();"),
               done = body.find("g_taskRunning = false;");
  TEST_ASSERT_TRUE(claim < load && load < done && done != std::string::npos);
  TEST_ASSERT_TRUE(body.find("activePriceFile()") < claim && body.find("!agent::flashMounted()") < claim);
  // Lane E2-SML4: a check that finds the state known says so too, and the spend file's floor waits for it: at the load, and in
  // what settles it later (before a paid call, and each minute).
  TEST_ASSERT_TRUE(ota.find("loadStoredPrices();\n  if (known) nimbus::orch::setPricesKnown();") != std::string::npos);
  const std::string spend = readFile("src/agent/spend_ceiling_store.cpp");
  for (const char* line : {"g_st.debt.floor = monthNow() == 0 || !nimbus::orch::pricesKnown();", "g_st.debt.seed || g_st.debt.floor) return false;",
                           "!g_st.debt.owed(prices)) return false;", "g_st.debt.settle(g_st.c, month, mtd, prices);"})
    TEST_ASSERT_TRUE_MESSAGE(spend.find(line) != std::string::npos, line);
}

// Lane E2-SML4: unknown until the start has looked; then known, with a file in force or without one.
void test_the_state_of_the_prices_is_known_once_somebody_looked() {
  orch::setActivePriceFile(nullptr);
  TEST_ASSERT_FALSE(orch::pricesKnown());
  orch::setActivePriceFile(&g_file);
  TEST_ASSERT_TRUE(orch::pricesKnown());
  orch::setActivePriceFile(nullptr);
  TEST_ASSERT_FALSE(orch::pricesKnown());
  orch::setPricesKnown();   // no file stored
  TEST_ASSERT_TRUE(orch::pricesKnown());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_committed_file_is_the_built_in_table_row_for_row);
  RUN_TEST(test_owner_beats_router);
  RUN_TEST(test_router_beats_owner_provider_price);
  RUN_TEST(test_owner_provider_price_beats_the_file_row);
  RUN_TEST(test_a_newer_file_row_beats_the_built_in_row);
  RUN_TEST(test_a_file_not_newer_than_the_table_never_replaces_a_built_in_row);
  RUN_TEST(test_the_built_in_row_beats_a_file_without_that_model);
  RUN_TEST(test_a_file_row_beats_the_unknown_model_price_whatever_its_date);
  RUN_TEST(test_the_unknown_model_price_beats_the_slot_default);
  RUN_TEST(test_the_owner_price_beats_a_file_row);
  RUN_TEST(test_a_file_row_with_a_long_tier_prices_its_long_key);
  RUN_TEST(test_no_file_and_a_file_equal_to_the_table_price_every_id_as_the_table_does);
  RUN_TEST(test_a_good_file_is_accepted_and_the_verifier_gets_the_signed_message);
  RUN_TEST(test_the_signed_message_is_the_release_tools);
  RUN_TEST(test_a_bad_signature_or_a_wrong_key_is_refused);
  RUN_TEST(test_a_truncated_or_tampered_or_oversized_file_is_refused);
  RUN_TEST(test_a_signed_date_that_is_not_the_files_date_is_refused);
  RUN_TEST(test_a_signature_swapped_between_two_documents_is_refused);
  RUN_TEST(test_malformed_documents_are_refused_whole);
  RUN_TEST(test_unknown_fields_are_ignored);
  RUN_TEST(test_rows_the_device_cannot_use_are_held_back_and_listed);
  RUN_TEST(test_rows_past_the_cap_are_held_back_never_dropped_silently);
  RUN_TEST(test_the_manifest_carries_the_price_entry);
  RUN_TEST(test_a_malformed_price_entry_never_fails_the_firmware_manifest);
  RUN_TEST(test_the_file_sits_beside_the_manifest);
  RUN_TEST(test_what_was_stored_loads_back_to_the_same_table);
  RUN_TEST(test_the_fetch_is_due_only_for_a_newer_file_once_a_day);
  RUN_TEST(test_the_status_line_says_where_prices_come_from);
  RUN_TEST(test_a_dated_id_of_a_built_in_family_follows_the_date_rule_and_the_bound);
  RUN_TEST(test_a_check_that_could_not_run_is_not_a_bad_signature);
  RUN_TEST(test_the_mbedtls_results_map_to_their_verdicts);
  RUN_TEST(test_the_ledger_files_a_long_request_by_the_files_tier);
  RUN_TEST(test_a_row_without_an_output_price_or_a_second_row_is_held_back);
  RUN_TEST(test_the_model_list_shows_a_file_row);
  RUN_TEST(test_a_tier_without_its_long_row_is_no_tier);
  RUN_TEST(test_a_long_row_held_back_by_the_cap_leaves_its_model_single_tier);
  RUN_TEST(test_a_built_in_tier_stays_when_the_file_drops_it);
  RUN_TEST(test_the_lookup_never_bills_a_tier_without_its_row);
  RUN_TEST(test_every_column_is_bounded_against_the_built_in_row);
  RUN_TEST(test_only_a_content_failure_after_a_complete_read_deletes_the_stored_file);
  RUN_TEST(test_a_fetched_file_must_be_the_announced_one_and_newer_than_the_held);
  RUN_TEST(test_an_unreadable_stored_file_heals_after_three_checks);
  RUN_TEST(test_every_refusal_reads_as_words);
  RUN_TEST(test_the_stored_file_is_read_before_the_first_turn);
  RUN_TEST(test_the_state_of_the_prices_is_known_once_somebody_looked);
  RUN_TEST(test_a_custom_slot_row_is_held_back);
  return UNITY_END();
}
