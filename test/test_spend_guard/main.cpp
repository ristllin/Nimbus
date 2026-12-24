#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../test_tx_budget/budget_table.h"   // RB-T4's head classes at full, their rates and cost a turn
#include "nimbus/harness/fabric.h"   // kDeviceBackends - every provider a helper can bill
#include "nimbus/harness/plain/guards.h"   // guardCostFor: a head's warm and cold request at full
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/spend_guard.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/usage_ledger.h"

// Lane QW4: no paid call escapes the monthly spend ceiling. The portable rules
// (spend_guard.h, the custom endpoint's estimate in model_price_defaults.h) and the
// device seams that must call them (read from the source, the test_spend_seams way):
//   - a custom endpoint on a paid host prices every token above zero, so its spend
//     reaches the ceiling (the class: every backend a turn or helper can bill);
//   - a message the pause leaves unanswered gets the short reply, and the notice pump
//     and that reply are wired where the device handles a message;
//   - counts made without a clock are enforced at once and reconciled when it is set;
//   - a count read back is floored at the ledger's estimate;
//   - the verify probe is gated and counted.

using namespace nimbus::orch;

void setUp() { setCustomEndpointPaid(true); }
void tearDown() { setCustomEndpointPaid(true); }

namespace {

std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// The body of the function whose definition starts at `signature` ("" when absent). A
// signature may end with its "{" to skip a forward declaration of the same name.
std::string bodyOf(const std::string& src, const std::string& signature) {
  const size_t at = src.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t open = src.find('{', at + signature.size() - (signature.back() == '{' ? 1 : 0));
  int depth = 0;
  for (size_t i = open; i < src.size(); ++i) {
    if (src[i] == '{') ++depth;
    if (src[i] == '}' && --depth == 0) return src.substr(open, i - open + 1);
  }
  return std::string();
}

bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

TokenDelta tokens(uint64_t in, uint64_t out) {
  TokenDelta d;
  d.in = in;
  d.out = out;
  return d;
}

}  // namespace

// ---- (1) the custom endpoint ---------------------------------------------------------

static void test_custom_endpoint_local_is_only_the_devices_own_network() {
  const char* local[] = {"http://192.168.1.20:11434/v1", "http://10.0.0.5:1234", "http://172.16.4.2",
                         "http://127.0.0.1:8080", "localhost:11434", "http://localhost",
                         "http://mac-mini.local:11434/v1", "192.168.50.10:1234",
                         "http://169.254.10.10", "http://0x7f000001", "https://LOCALHOST:8443/v1"};
  for (const char* b : local) TEST_ASSERT_TRUE_MESSAGE(customEndpointIsLocal(b), b);
  // Paid (or unknown): a public host in any spelling, an empty or unparsable base, and
  // every base the classifier and the adapter's parser could read differently (userinfo,
  // a query or fragment marker, an IPv6 literal, a second ':' or a non-numeric port): the
  // adapter dials "evil.com" for "http://evil.com:80@192.168.1.5".
  const char* paid[] = {"https://openrouter.ai/api/v1", "openrouter.ai", "api.together.xyz:443",
                        "https://api.openai.com", "http://8.8.8.8:8080", "https://example.com/v1",
                        "", "https://", "http://:8080", "ftp://192.168.1.2", "https://user@/x",
                        "http://evil.com:80@192.168.1.5", "http://192.168.1.5#.evil.com",
                        "https://localhost?.evil.com", "https://[evil.com/v1", "http://[::1]:8080",
                        "http://[fd00::12]:8000", "2001:db8::10.0.0.1", "http://192.168.1.5:80x",
                        "http://192.168.1.5 .evil.com", "foo://192.168.1.5"};
  for (const char* b : paid) TEST_ASSERT_FALSE_MESSAGE(customEndpointIsLocal(b), b);
}

// Free only when local AND keyless: a key on a LAN endpoint is most likely a metered
// proxy in front of a paid provider.
static void test_a_keyed_endpoint_is_paid_even_on_the_lan() {
  TEST_ASSERT_TRUE(customEndpointIsFree("http://192.168.1.20:11434/v1", false));
  TEST_ASSERT_FALSE(customEndpointIsFree("http://192.168.1.20:11434/v1", true));
  TEST_ASSERT_FALSE(customEndpointIsFree("https://openrouter.ai/api/v1", false));
  TEST_ASSERT_FALSE(customEndpointIsFree("https://openrouter.ai/api/v1", true));
}

static void test_paid_custom_endpoint_prices_at_the_highest_row_never_zero() {
  uint32_t hiIn = 0, hiOut = 0;
  for (const BuiltinPrice& p : kBuiltinPrices) {
    if (p.microIn > hiIn) hiIn = p.microIn;
    if (p.microOut > hiOut) hiOut = p.microOut;
  }
  UsageLedger L;
  const TokenDelta m = tokens(1000000, 1000000);
  // A model with a name, and spend whose model was not recorded, both fail closed.
  TEST_ASSERT_EQUAL_UINT64((uint64_t)hiIn + hiOut, L.priceDeltaMicro("custom", "llama-405b", m));
  TEST_ASSERT_EQUAL_UINT64((uint64_t)hiIn + hiOut, L.priceDeltaMicro("custom", "", m));
  const EffRate r = L.effectiveRate("custom", "openrouter/some-model");
  TEST_ASSERT_TRUE(r.approx());   // the Usage page shows it as an estimate
  TEST_ASSERT_EQUAL_STRING("est", rateSrcName(r.srcIn));
  // The owner's price wins over the estimate.
  L.models().setOwnerRate("custom", "llama-405b", 900000, 900000);   // $0.90 / $0.90
  TEST_ASSERT_EQUAL_UINT64(1800000ULL, L.priceDeltaMicro("custom", "llama-405b", m));
  // Spend with no model recorded reads the highest price the owner set for the endpoint.
  setCustomEndpointPaid(false);
  TEST_ASSERT_EQUAL_UINT64(1800000ULL, L.priceDeltaMicro("custom", "", m));
  // A local model costs nothing until priced.
  UsageLedger lan;
  TEST_ASSERT_EQUAL_UINT64(0, lan.priceDeltaMicro("custom", "qwen3:8b", m));
  TEST_ASSERT_EQUAL_UINT64(0, lan.priceDeltaMicro("custom", "", m));
}

// The class: every backend a turn or a helper can bill (the device's sub-agent backends,
// which are also every head host) prices an unpriced model above zero, so none of them
// can spend without reaching the ceiling.
static void test_every_billing_backend_prices_an_unknown_model_above_zero() {
  UsageLedger L;
  const TokenDelta m = tokens(100000, 10000);
  for (int i = 0; i < agent::kDeviceBackendCount; ++i) {
    const char* b = agent::kDeviceBackends[i];
    TEST_ASSERT_TRUE_MESSAGE(L.priceDeltaMicro(b, "a-model-nobody-priced", m) > 0, b);
    TEST_ASSERT_TRUE_MESSAGE(L.priceDeltaMicro(b, "", m) > 0, b);
  }
  for (size_t i = 0; i < kProviderSlotCount; ++i) {
    const char* slot = kProviderSlots[i].slug;
    TEST_ASSERT_TRUE_MESSAGE(L.priceDeltaMicro(slot, "zz-unknown", m) > 0, slot);
  }
}

// The DoD's seam: a paid custom endpoint's reported usage, priced by the ledger and
// committed to the ceiling, reaches the 20 USD default and freezes paid calls.
static void test_custom_host_spend_reaches_the_ceiling() {
  UsageLedger L;
  SpendCeiling c = SpendCeiling::firstBoot(202610, false, 0, false);
  TEST_ASSERT_TRUE(c.active());
  int turns = 0;
  while (!c.frozen && turns < 1000) {
    // One turn of 16K input and 500 output tokens: about $0.19 at the estimate.
    c.add(L.priceDeltaMicro("custom", "openrouter-model", tokens(16000, 500)), 202610);
    ++turns;
  }
  TEST_ASSERT_TRUE(c.frozen);
  TEST_ASSERT_TRUE(c.frozenWith(0));
  TEST_ASSERT_TRUE(turns > 50 && turns < 200);
  // Before the fix the same turns priced at 0 and never froze: a local model still does.
  setCustomEndpointPaid(false);
  SpendCeiling free = SpendCeiling::firstBoot(202610, false, 0, false);
  for (int i = 0; i < 1000; ++i) free.add(L.priceDeltaMicro("custom", "qwen3:8b", tokens(16000, 500)), 202610);
  TEST_ASSERT_FALSE(free.frozen);
}

// The owner-facing page states the estimate's numbers: they are the code's.
static void test_the_doc_states_the_custom_estimate_the_code_uses() {
  const BuiltinPrice* row = builtinSlotDefault("custom");
  TEST_ASSERT_NOT_NULL(row);
  std::string doc;   // the page with its line breaks read as spaces
  for (char ch : slurp("docs/spend-ceiling.md")) {
    const bool space = ch == '\n' || ch == ' ';
    if (!(space && !doc.empty() && doc.back() == ' ')) doc += space ? ' ' : ch;
  }
  char want[160];
  snprintf(want, sizeof(want), "(%u USD per million input tokens and %u USD per million output",
           (unsigned)(row->microIn / 1000000u), (unsigned)(row->microOut / 1000000u));
  TEST_ASSERT_TRUE_MESSAGE(has(doc, want), want);
  setCustomEndpointPaid(false);
  TEST_ASSERT_NULL(builtinSlotDefault("custom"));
}

// The device keeps the switch in step with the configured base URL before every paid
// request (frozen() runs first) and classifies it with the one rule.
static void test_the_device_refreshes_the_custom_switch_before_paid_calls() {
  const std::string src = slurp("src/agent/spend_ceiling_store.cpp");
  const std::string refresh = bodyOf(src, "void refreshCustomPricing() {");
  TEST_ASSERT_TRUE(has(refresh, "customEndpointIsFree("));
  TEST_ASSERT_TRUE(has(refresh, "store::customKey()"));
  TEST_ASSERT_TRUE(has(refresh, "setCustomEndpointPaid("));
  TEST_ASSERT_TRUE(has(bodyOf(src, "bool frozen()"), "refreshCustomPricing();"));
  // ...and before the first load, whose recount or seed prices the ledger's history.
  const std::string load = bodyOf(src, "bool loadedLocked()");
  TEST_ASSERT_TRUE(load.find("refreshCustomPricing();") < load.find("readStateLocked()"));
}

// ---- (3) the freeze notice and the unanswered message --------------------------------

static void test_frozen_reply_text_is_short_plain_and_names_the_way_out() {
  CeilingFacts f;
  f.limitMicro = 20000000;
  f.spentMicro = 20400000;
  f.monthKey = 202610;
  const std::string t = frozenReplyText(f);
  TEST_ASSERT_TRUE(has(t, "Not answered: your $20.00 limit for everything is reached for this month."));
  TEST_ASSERT_TRUE(has(t, "$20.00"));
  TEST_ASSERT_TRUE(has(t, "Assistant > Usage"));
  TEST_ASSERT_TRUE(has(t, "1 November"));
  TEST_ASSERT_TRUE(t.size() < 320);
  for (unsigned char ch : t) TEST_ASSERT_TRUE_MESSAGE(ch >= 0x20 && ch < 0x7f, "printable ASCII only");
  // Round 3 (merge review major 5): with no clock the month cannot roll on its own, so
  // the reply never promises "next month": it says the clock must be set first.
  f.monthKey = 0;
  TEST_ASSERT_FALSE(has(frozenReplyText(f), "next month"));
  TEST_ASSERT_TRUE(has(frozenReplyText(f), "once the device has set its clock and the month changes"));
}

// Round 3 (merge review 7): the paused reply is throttled. The owner's chat gets the full
// reply at most once per 30 minutes (and again when a new freeze starts); any other chat
// (a member, a guest, a group) one neutral line per freeze, with no amount and no steps.
static void test_the_paused_reply_is_throttled_and_others_get_one_neutral_line() {
  FrozenReplyThrottle th;
  const uint32_t ep = 202610;
  TEST_ASSERT_TRUE(th.allow("owner", true, ep, 1000));
  TEST_ASSERT_FALSE(th.allow("owner", true, ep, 1000 + 60000));
  TEST_ASSERT_FALSE(th.allow("owner", true, ep, 1000 + kFrozenReplyEveryMs - 1));
  TEST_ASSERT_TRUE(th.allow("owner", true, ep, 1000 + kFrozenReplyEveryMs));
  TEST_ASSERT_TRUE(th.allow("group", false, ep, 5000));
  TEST_ASSERT_FALSE(th.allow("group", false, ep, 5000 + 10u * kFrozenReplyEveryMs));   // once per freeze
  TEST_ASSERT_TRUE(th.allow("group", false, ep + 1, 9000));                           // a new freeze
  TEST_ASSERT_TRUE(th.allow("owner", true, ep + 1, 1000 + kFrozenReplyEveryMs + 1));  // a new freeze
  for (int i = 0; i < 40; ++i) th.allow("chat" + std::to_string(i), false, ep, 20000);   // more chats than slots
  const std::string other = frozenReplyTextOther();
  TEST_ASSERT_FALSE(has(other, "$"));
  TEST_ASSERT_FALSE(has(other, "Usage"));
  TEST_ASSERT_TRUE(has(other, "paused for now"));
  for (unsigned char ch : other) TEST_ASSERT_TRUE(ch >= 0x20 && ch < 0x7f);
  // The store asks the throttle, and main says which chat is the owner's.
  const std::string store = bodyOf(slurp("src/agent/spend_ceiling_store.cpp"),
                                   "std::string frozenReplyFor(const std::string& chatId, bool answered, bool owner)");
  TEST_ASSERT_TRUE(has(store, ".allow(chatId, owner,"));
  TEST_ASSERT_TRUE(has(store, "frozenReplyTextOther()"));
  TEST_ASSERT_TRUE(has(bodyOf(slurp("src/main.cpp"), "static void answerIfPaused("), "agent::telegram::ownerChat()"));
}

// Round 3 (merge review major 5): a network that blocks NTP leaves the clock unset for
// good. The newest server date the device has seen (an HTTPS Date header) plus the uptime
// since stands in, so the month still rolls.
static void test_a_server_date_stands_in_for_an_unset_clock() {
  int64_t e = 0;
  TEST_ASSERT_TRUE(parseHttpDate("Tue, 27 Oct 2026 03:10:00 GMT", e));
  TEST_ASSERT_EQUAL_INT64(1793070600LL, e);
  TEST_ASSERT_TRUE(parseHttpDate("Sun, 01 Nov 2026 00:00:00 GMT", e));
  TEST_ASSERT_EQUAL_INT64(1793491200LL, e);
  TEST_ASSERT_FALSE(parseHttpDate("not a date", e));
  TEST_ASSERT_FALSE(parseHttpDate("Tue, 27 Foo 2026 03:10:00 GMT", e));
  TEST_ASSERT_FALSE(parseHttpDate("Tue, 27 Oct 1999 03:10:00 GMT", e));   // before any valid clock
  ServerClock c;
  TEST_ASSERT_EQUAL_INT64(0, c.epoch(0, 5000));                 // no clock, no server date
  TEST_ASSERT_EQUAL_INT64(1793491200LL, c.epoch(1793491200LL, 5000));   // a set clock wins
  c.note(1793070600LL, 10000);
  TEST_ASSERT_EQUAL_INT64(1793070600LL + 50, c.epoch(0, 60000));        // the server date + the uptime since
  c.note(1793070000LL, 70000);                                  // an older date never moves it back
  TEST_ASSERT_EQUAL_INT64(1793070600LL + 60, c.epoch(0, 70000));
  TEST_ASSERT_EQUAL_UINT32(202610u, ceilingMonthKey((time_t)c.epoch(0, 70000)));
  // Five days later (no NTP all the while) it is November: the month rolls.
  TEST_ASSERT_EQUAL_UINT32(202611u, ceilingMonthKey((time_t)c.epoch(0, 70000u + 5u * 86400000u)));
  // The device feeds it and the store reads it.
  const std::string st = slurp("src/agent/spend_ceiling_store.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(st, "uint32_t monthNow()"), "serverClock().epoch("));
  TEST_ASSERT_TRUE(has(slurp("src/agent/transport_tls.cpp"), "noteHttpDateHeader("));
  TEST_ASSERT_TRUE(has(slurp("src/agent/telegram.cpp"), "noteHttpDateHeader("));
  // Round 3 review: the usage ledger reads the same time base, so the month-to-date the
  // store settles with is never 0 while the store's month is already set.
  const std::string ledger = slurp("src/agent/store.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(ledger, "static time_t ledgerNow()"), "serverClock().epoch("));
  for (const char* fn : {"uint32_t currentPeriodKey(uint8_t resetDay) {", "uint32_t currentDayKey() {",
                         "uint64_t monthToDateMicro() {"}) {
    TEST_ASSERT_TRUE_MESSAGE(has(bodyOf(ledger, fn), "ledgerNow()"), fn);
    TEST_ASSERT_FALSE_MESSAGE(has(bodyOf(ledger, fn), "time(nullptr)"), fn);
  }
}

// Round 3 review: only a date from a provider or Telegram over TLS is trusted, never one
// that jumps years ahead, and the clock re-anchors on every sample (no drift, no wrap).
static void test_the_server_clock_trusts_only_sane_provider_dates() {
  TEST_ASSERT_TRUE(trustedDateHost("api.openai.com"));
  TEST_ASSERT_TRUE(trustedDateHost("api.telegram.org"));
  TEST_ASSERT_TRUE(trustedDateHost("app.cumulo-nimbus.ai"));
  TEST_ASSERT_FALSE(trustedDateHost("my-pi.local"));
  TEST_ASSERT_FALSE(trustedDateHost("evil-openai.com.example"));
  TEST_ASSERT_FALSE(trustedDateHost(""));
  ServerClock c;
  c.note(4102444800LL, 1000);   // 2100: not a date this device can be in
  TEST_ASSERT_EQUAL_INT64(0, c.epoch(0, 2000));
  c.note(1793070600LL, 1000);
  c.note(1793070600LL + 40LL * 86400, 2000);   // a 40-day jump one second later: refused
  TEST_ASSERT_EQUAL_INT64(1793070601LL, c.epoch(0, 2000));
  c.note(1793070600LL + 5, 3000);              // a sample ahead of the extrapolation re-anchors
  TEST_ASSERT_EQUAL_INT64(1793070605LL, c.epoch(0, 3000));
  c.note(1793070600LL, 4000000);               // a sample behind it re-anchors at the extrapolation
  TEST_ASSERT_EQUAL_INT64(1793070605LL + 3997, c.epoch(0, 4000000));
  TEST_ASSERT_TRUE(has(bodyOf(slurp("src/agent/transport_tls.cpp"), "bool readHeaders(int code)"),
                       "trustedDateHost("));
}

static void test_frozen_reply_is_due_only_for_an_unanswered_telegram_message_during_a_pause() {
  for (int tg = 0; tg < 2; ++tg)
    for (int fr = 0; fr < 2; ++fr)
      for (int an = 0; an < 2; ++an)
        TEST_ASSERT_EQUAL(tg && fr && !an, frozenReplyDue(tg, fr, an));
}

// Where the device handles a message: the sink counts Telegram sends to the chat being
// handled (no other chat's), every message is checked after it was handled, and the pump
// goes to the owner chat of every notice.
static void test_main_wires_the_unanswered_reply_and_the_owner_notice() {
  const std::string src = slurp("src/main.cpp");
  const std::string sink = bodyOf(src, "static bool orchSendSink(const String& chatId, const String& text)");
  const size_t count = sink.find("if (chatHash(chatId) == g_turnChatHash.load()) g_turnChatSends.fetch_add(1);");
  TEST_ASSERT_TRUE(count != std::string::npos && count < sink.rfind("agent::telegram::send(chatId, text)"));
  const std::string onMsg = bodyOf(src, "static void orchOnMessage(");
  const size_t handled = onMsg.find("agent::orchestrator::handleMessage(");
  TEST_ASSERT_TRUE(handled != std::string::npos);
  TEST_ASSERT_TRUE(onMsg.find("g_turnChatHash.store(chatHash(chatId));") < handled);
  TEST_ASSERT_TRUE(onMsg.find("g_turnChatSends.load() != sentBefore") > handled);
  TEST_ASSERT_TRUE(onMsg.find("g_turnChatHash.store(0);") > handled);
  TEST_ASSERT_TRUE(onMsg.find("answerIfPaused(chatId,") > handled);
  TEST_ASSERT_TRUE(has(bodyOf(src, "static void answerIfPaused("), "agent::spend::frozenReplyFor("));
  const std::string pump = bodyOf(src, "static void spendNoticePump()");
  // E2-NTC1: the one route's resolver (engine 2: the owner rule; engine 1 keeps telegram::ownerChat).
  TEST_ASSERT_TRUE(has(pump, "agent::notice::ownerOr(agent::telegram::ownerChat)"));
  TEST_ASSERT_FALSE(has(pump, "firstAllowedChat()"));
  // The store's answer: Telegram chats only, the overall freeze, the one decision.
  const std::string store = bodyOf(slurp("src/agent/spend_ceiling_store.cpp"),
                                   "std::string frozenReplyFor(const std::string& chatId, bool answered, bool owner)");
  TEST_ASSERT_TRUE(has(store, "DeliveryChannel::Telegram"));
  TEST_ASSERT_TRUE(has(store, "frozenReplyDue("));
  TEST_ASSERT_TRUE(has(store, "frozenWith(g_st.pending)"));
}

// ---- (4) no clock: a provisional month, enforced at once -----------------------------

static void test_counts_without_a_clock_are_enforced_at_once() {
  SpendCeiling c = SpendCeiling::firstBoot(0, false, 0, false);   // a new device, no clock
  TEST_ASSERT_EQUAL_UINT32(0, c.monthKey);
  TEST_ASSERT_TRUE(c.active());
  c.add(19000000, 0);
  TEST_ASSERT_FALSE(c.frozen);
  TEST_ASSERT_TRUE(c.frozenWith(1000000));   // the turn in flight crosses it
  c.add(1000000, 0);
  TEST_ASSERT_TRUE(c.frozen);   // no clock, still frozen at the ceiling
  // The clock is set: the provisional count is this month's, the freeze holds.
  TEST_ASSERT_TRUE(reconcileProvisional(c, 202610, false, 0));
  TEST_ASSERT_EQUAL_UINT32(202610, c.monthKey);
  TEST_ASSERT_EQUAL_UINT64(20000000ULL, c.spentMicro);
  TEST_ASSERT_TRUE(c.frozen);
}

// A restart with no clock after the month changed: the count is still filed under the
// earlier month, so the clock's first read starts the new month - keeping the spend
// made while the clock was unset, never dropping it with the old month's count.
static void test_spend_made_without_a_clock_survives_a_month_that_changed_meanwhile() {
  SpendCeiling c = SpendCeiling::firstBoot(202609, false, 0, false);
  c.add(15000000, 202609);                 // September's count, read back from the file
  c.add(2000000, 0);                       // October, before the clock: added on top
  TEST_ASSERT_EQUAL_UINT64(17000000ULL, c.spentMicro);
  TEST_ASSERT_TRUE(reconcileProvisional(c, 202610, false, 0, 2000000));
  TEST_ASSERT_EQUAL_UINT32(202610, c.monthKey);
  TEST_ASSERT_EQUAL_UINT64(2000000ULL, c.spentMicro);   // October keeps its own spend
  // The same month: the provisional spend is already in the count, never added twice.
  SpendCeiling d = SpendCeiling::firstBoot(202610, false, 0, false);
  d.add(1000000, 0);
  TEST_ASSERT_FALSE(reconcileProvisional(d, 202610, false, 0, 1000000));
  TEST_ASSERT_EQUAL_UINT64(1000000ULL, d.spentMicro);
}

static void test_reconcile_adds_the_owed_seed_once_even_after_an_early_roll() {
  // A device that spent before (ledger: $12 this month) started without a clock.
  SpendCeiling c = SpendCeiling::firstBoot(0, false, 0, false);
  c.add(3000000, 0);                          // $3 provisional
  TEST_ASSERT_FALSE(reconcileProvisional(c, 0, true, 12000000));   // still no clock
  TEST_ASSERT_TRUE(reconcileProvisional(c, 202610, true, 12000000));
  TEST_ASSERT_EQUAL_UINT64(15000000ULL, c.spentMicro);   // fail-closed: both counted
  // A commit took the count into the month before the seed landed: the seed still adds.
  SpendCeiling d = SpendCeiling::firstBoot(0, false, 0, false);
  d.add(18000000, 0);
  d.add(1000000, 202610);   // rolled by the commit (month 0 -> 202610, kept)
  TEST_ASSERT_EQUAL_UINT32(202610, d.monthKey);
  TEST_ASSERT_TRUE(reconcileProvisional(d, 202610, true, 5000000));
  TEST_ASSERT_EQUAL_UINT64(24000000ULL, d.spentMicro);
  TEST_ASSERT_TRUE(d.frozen);
}

// The clock debt across restarts, the sequences the device store runs (each restart
// is a serialize / deserialize of the marker, the ceiling file kept as the count).
static void test_clock_debt_survives_restarts_and_settles_once() {
  // A new device, no clock: spend counts at once; a restart before the clock keeps the
  // provisional part; the clock (same month) adds nothing twice.
  SpendCeiling c = SpendCeiling::firstBoot(0, false, 0, false);
  ClockDebt debt;
  debt.floor = true;
  c.add(3000000, 0);
  debt.noteCommit(3000000, false);
  ClockDebt again;
  TEST_ASSERT_TRUE(again.deserialize(debt.serialize()));   // restart
  TEST_ASSERT_EQUAL_UINT64(3000000ULL, again.provisional);
  c.add(2000000, 0);
  again.noteCommit(2000000, false);
  const ClockDebt::Settled s = again.settle(c, 202610, 0);
  TEST_ASSERT_TRUE(s.changed);
  TEST_ASSERT_FALSE(s.seeded);
  TEST_ASSERT_EQUAL_UINT64(5000000ULL, c.spentMicro);
  TEST_ASSERT_FALSE(again.owed());
  TEST_ASSERT_EQUAL_STRING("", again.serialize().c_str());   // the marker goes
  TEST_ASSERT_FALSE(again.settle(c, 202610, 0).changed);       // settled once
  // A count filed under September, two restarts with no clock in October: October keeps
  // all of its own spend (the review's lost-12-dollars case).
  SpendCeiling sep = SpendCeiling::firstBoot(202609, false, 0, false);
  sep.add(5000000, 202609);
  ClockDebt d1;
  sep.add(12000000, 0);
  d1.noteCommit(12000000, false);
  ClockDebt d2;
  d2.deserialize(d1.serialize());   // second clockless restart
  sep.add(1000000, 0);
  d2.noteCommit(1000000, false);
  d2.settle(sep, 202610, 0);
  TEST_ASSERT_EQUAL_UINT32(202610, sep.monthKey);
  TEST_ASSERT_EQUAL_UINT64(13000000ULL, sep.spentMicro);
  // An upgraded device with no clock: the seed and the first-boot notice, once.
  SpendCeiling up = SpendCeiling::firstBoot(0, false, 0, false);
  ClockDebt seed;
  seed.seed = 2;
  up.add(1000000, 0);
  seed.noteCommit(1000000, false);
  ClockDebt seed2;
  seed2.deserialize(seed.serialize());
  TEST_ASSERT_TRUE(seed2.needsLedger());
  const ClockDebt::Settled done = seed2.settle(up, 202610, 9000000);
  TEST_ASSERT_TRUE(done.seeded && done.migration);
  TEST_ASSERT_EQUAL_UINT64(10000000ULL, up.spentMicro);
  // A plain clockless load is floored at the ledger once the clock is set.
  SpendCeiling fl = SpendCeiling::firstBoot(202610, false, 0, false);
  fl.add(4000000, 202610);
  ClockDebt f;
  f.floor = true;
  TEST_ASSERT_EQUAL_STRING("", f.serialize().c_str());   // RAM only: each load decides
  f.settle(fl, 202610, 7000000);
  TEST_ASSERT_EQUAL_UINT64(7000000ULL, fl.spentMicro);
  // Nothing happens without a clock.
  ClockDebt none;
  none.seed = 1;
  SpendCeiling z = SpendCeiling::firstBoot(0, false, 0, false);
  TEST_ASSERT_FALSE(none.settle(z, 0, 1000).changed);
  TEST_ASSERT_TRUE(none.owed());
}

// Lane E2-SML4 (list item 67): the ledger's estimate of the month is priced by the built-in rows until the stored price file was
// read (36.00 USD in place of the 5.20 USD that file makes of it), and a floor never comes down. So it waits, however often it is
// asked, while what the start owed besides is settled at once; then it holds once, as before.
static void test_a_floor_waits_until_the_prices_are_known() {
  for (const uint64_t ledger : {uint64_t(5200000), uint64_t(5900000)}) {
    SpendCeiling c = SpendCeiling::firstBoot(202612, false, 0, false);
    c.add(5200000, 202612);
    ClockDebt d;
    d.floor = true;
    for (int i = 0; i < 3; ++i) {
      TEST_ASSERT_FALSE(d.owed(false));
      TEST_ASSERT_FALSE(d.settle(c, 202612, 36000000, false).changed);
      TEST_ASSERT_EQUAL_UINT64(5200000ULL, c.spentMicro);
    }
    TEST_ASSERT_TRUE(d.owed(true));
    TEST_ASSERT_EQUAL(ledger > 5200000, d.settle(c, 202612, ledger, true).changed);
    TEST_ASSERT_EQUAL_UINT64(ledger, c.spentMicro);
    TEST_ASSERT_FALSE(d.owed(true));
  }
  SpendCeiling november = SpendCeiling::firstBoot(202611, false, 0, false);
  november.add(9000000, 202611);
  ClockDebt d;
  d.floor = true;
  d.provisional = 700000;   // spent before the clock was set
  TEST_ASSERT_TRUE(d.owed(false));
  TEST_ASSERT_TRUE(d.settle(november, 202612, 36000000, false).changed);
  TEST_ASSERT_EQUAL_UINT64(700000ULL, november.spentMicro);
  TEST_ASSERT_TRUE(d.floor && !d.provisional && !d.owed(false));
}

static void test_clock_debt_marker_reads_old_and_bad_markers_fail_closed() {
  ClockDebt d;
  TEST_ASSERT_TRUE(d.deserialize("2"));   // the earlier marker
  TEST_ASSERT_EQUAL(2, d.seed);
  TEST_ASSERT_TRUE(d.deserialize("1|250000"));
  TEST_ASSERT_EQUAL(1, d.seed);
  TEST_ASSERT_EQUAL_UINT64(250000ULL, d.provisional);
  for (const char* bad : {"", "x", "3|1", "1|abc", "|5", "1|99999999999999999999"}) {
    TEST_ASSERT_FALSE_MESSAGE(d.deserialize(bad), bad);
    TEST_ASSERT_EQUAL_MESSAGE(1, d.seed, bad);   // unreadable: the seed is owed
  }
}

// The device store loads with no clock (it used to wait, counting nothing and freezing
// nothing until the first time sync), keeps the debt in its marker, and settles it at
// the first chance.
static void test_the_store_loads_and_enforces_without_a_clock() {
  const std::string src = slurp("src/agent/spend_ceiling_store.cpp");
  const std::string load = bodyOf(src, "bool loadedLocked()");
  TEST_ASSERT_FALSE_MESSAGE(has(load, "monthNow() == 0) return false"), "no clock must not mean no ceiling");
  TEST_ASSERT_TRUE(load.find("loadDebtLocked();") < load.find("readStateLocked()"));
  TEST_ASSERT_TRUE(has(load, "reconcileLocked()"));
  TEST_ASSERT_TRUE(has(bodyOf(src, "void firstLoadLocked()"), "oweSeedLocked("));
  TEST_ASSERT_TRUE(has(bodyOf(src, "bool reconcileLocked(bool floor = true)"), "g_st.debt.settle("));
  // Whatever a start without a clock owes lands at the first chance: a freeze check,
  // the tick, or a commit (before it can roll the count into the month without it).
  for (const char* fn : {"void tick()", "bool frozen()", "void commit(const Part* parts, size_t n, bool turn)"})
    TEST_ASSERT_TRUE_MESSAGE(has(bodyOf(src, fn), "reconcileLocked("), fn);
  const std::string commit = bodyOf(src, "void commit(const Part* parts, size_t n, bool turn)");
  // Its floor waits for the freeze check behind it (lane E2-SML4: the ledger holds the bill already).
  TEST_ASSERT_TRUE(commit.find("reconcileLocked(/*floor=*/false)") < commit.find("g_st.c.add(total"));
  TEST_ASSERT_TRUE(has(commit, "g_st.debt.noteCommit(total"));
  // The marker is written before the ceiling file and removed only after a save.
  const std::string persist = bodyOf(src, "bool persistLocked()");
  TEST_ASSERT_TRUE(persist.find("saveDebtLocked(/*afterSave=*/false)") < persist.find("overwriteFileWhole(kPath,"));
  TEST_ASSERT_TRUE(persist.find("saveDebtLocked(/*afterSave=*/true)") > persist.find("overwriteFileWhole(kPath,"));
}

// ---- (5) the count read back, the park, the probe ------------------------------------

static void test_a_count_read_back_is_floored_at_the_ledger() {
  SpendCeiling c = SpendCeiling::firstBoot(202610, false, 0, false);
  c.add(5000000, 202610);
  TEST_ASSERT_TRUE(floorFromLedger(c, 202610, 21000000));   // a lost write: the ledger has more
  TEST_ASSERT_EQUAL_UINT64(21000000ULL, c.spentMicro);
  TEST_ASSERT_TRUE(c.frozen);
  TEST_ASSERT_FALSE(floorFromLedger(c, 202610, 1000000));   // never lowered
  TEST_ASSERT_EQUAL_UINT64(21000000ULL, c.spentMicro);
  TEST_ASSERT_FALSE(floorFromLedger(c, 202611, 99000000));  // another month: untouched
  TEST_ASSERT_FALSE(floorFromLedger(c, 0, 99000000));       // no clock: untouched
  const std::string src = slurp("src/agent/spend_ceiling_store.cpp");
  TEST_ASSERT_TRUE(has(bodyOf(src, "bool loadedLocked()"), "floorLocked()"));
  // A file that will not open is asked again, never read as torn at the first failure.
  const std::string read = bodyOf(src, "FileRead readFile(std::string& out)");
  TEST_ASSERT_TRUE(has(read, "FileRead::Missing"));
  TEST_ASSERT_TRUE(has(read, "attempt < 5"));
  TEST_ASSERT_TRUE(has(bodyOf(src, "bool readStateLocked()"), "FileRead::Unreadable"));
}

static void test_reports_land_in_state_order_and_park_checks_ask_the_ceiling_first() {
  const std::string src = slurp("src/agent/spend_ceiling_store.cpp");
  const std::string report = bodyOf(src, "void report(nimbus::orch::SpendStop stop, const ProviderFreezes& providers)");
  TEST_ASSERT_TRUE(has(report, "providers.seq - g_reportedSeq"));
  TEST_ASSERT_TRUE(has(bodyOf(src, "bool frozen()"), "p.seq = ++g_st.reportSeq;"));
  const std::string gate = slurp("src/agent/provider_gate.cpp");
  const std::string check = bodyOf(gate, "orch::ParkVerdict check(const char* provider, orch::PaidSeam seam, const String& key)");
  const size_t frozen = check.find("nimbus::orch::spendFrozen()");
  TEST_ASSERT_TRUE(frozen != std::string::npos && frozen < check.find("providerPark().available("));
  // The park file: missing is "none yet", an open failure is "ask again" (never overwritten).
  const std::string load = bodyOf(gate, "int loadPark(std::string& blob)");
  TEST_ASSERT_TRUE(load.find("LittleFS.exists(kParkPath)") < load.find("LittleFS.open(kParkPath"));
  TEST_ASSERT_TRUE(has(load, "return -1;\n  }"));
}

static void test_verify_probe_policy_and_its_metering() {
  TEST_ASSERT_TRUE(verifyProbeAllowed(true, true, false));     // the owner's Verify
  TEST_ASSERT_TRUE(verifyProbeAllowed(false, false, true));    // nothing holds it back
  TEST_ASSERT_FALSE(verifyProbeAllowed(false, true, true));    // paused
  TEST_ASSERT_FALSE(verifyProbeAllowed(false, false, false));  // parked
  TEST_ASSERT_EQUAL_STRING("{\"usage\":1}", httpBodyOf("Content-Type: x\r\nA: b\r\n\r\n{\"usage\":1}").c_str());
  TEST_ASSERT_EQUAL_STRING("", httpBodyOf("Content-Type: x\r\n").c_str());
  const std::string src = slurp("src/agent/provider_verify.cpp");
  const std::string probe = bodyOf(src, "static nimbus::orch::ProbeVerdict probeModel(const String& provider, const String& model)");
  TEST_ASSERT_TRUE(has(probe, "meterProbe("));
  TEST_ASSERT_TRUE(has(probe, "noteProbeAnswer("));
  TEST_ASSERT_TRUE(has(bodyOf(src, "static void meterProbe("), "meterSeamAnswerBody("));
  const std::string sel = bodyOf(src, "static void probeSelectedModels(const String& provider)");
  TEST_ASSERT_TRUE(sel.find("paidProbeAllowed(provider)") < sel.find("probeModel("));
  const std::string run = bodyOf(src, "static void runOne() {");   // the definition, not the forward declaration
  TEST_ASSERT_TRUE(has(run, "store::recordProviderCall(\"tavily\")"));
  TEST_ASSERT_TRUE(has(run, "verifyProbeAllowed(g_ownerAsked"));
}

// ---- breakers (lane RB-X3; PRD section 7, ruling 84 item 10) ------------------------------------
// Every head class of RB-T4's table at full: its blended cost per turn and the spend-rate cap.
struct BreakerHead {
  const char* name;
  uint64_t blended;   // micro-USD a turn at full (RB-T4's derived row; Sonnet's is measured)
  uint64_t cap;
};
static std::vector<BreakerHead> breakerHeads() {
  std::vector<BreakerHead> out;
  for (const budgettable::Head& h : budgettable::heads()) {
    const uint64_t blended = (uint64_t)(budgettable::costOf(h).turnUsd() * 1e6);
    out.push_back(BreakerHead{h.name, blended, spendRateCapMicro(20000000, blended)});
  }
  return out;
}

static void test_the_spend_rate_cap_scales_with_the_head_at_full() {
  for (const BreakerHead& h : breakerHeads()) {
    const uint64_t want = std::max<uint64_t>({kSpendRateFloorMicro, 2000000, 15 * h.blended});
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(want, h.cap, h.name);
    TEST_ASSERT_TRUE_MESSAGE(h.blended > 0, h.name);
    char row[200];
    std::snprintf(row, sizeof row, "| %s | %.4f | %.2f |", h.name, h.blended / 1e6, h.cap / 1e6);
    TEST_MESSAGE(row);
  }
  // The floor and the ceiling term on their own.
  TEST_ASSERT_EQUAL_UINT64(kSpendRateFloorMicro, spendRateCapMicro(0, 0));
  TEST_ASSERT_EQUAL_UINT64(5000000, spendRateCapMicro(50000000, 1000));   // 10% of 50 USD
  // The blended formula from one warm and one cold request at the due mark, against the measured
  // Sonnet row: never under 90% of it, never more than 25% over it.
  const budgettable::Head& sonnet = budgettable::heads()[0];
  const budgettable::Rates r = budgettable::ratesOf(sonnet);
  const agent::plain::HeadCost c = agent::plain::guardCostFor(
      budgettable::budgetOf(sonnet), agent::plain::HeadRates{(uint64_t)r.in, (uint64_t)r.out, (uint64_t)r.read, (uint64_t)r.write});
  const uint64_t blended = blendedTurnMicro(c.warmRequestMicroUsd, c.coldRequestMicroUsd);
  const uint64_t measured = breakerHeads()[0].blended;
  char msg[120];
  std::snprintf(msg, sizeof msg, "blended %llu micro-USD against the measured %llu", (unsigned long long)blended,
                (unsigned long long)measured);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE_MESSAGE(blended >= measured * 9 / 10, msg);
  TEST_ASSERT_TRUE_MESSAGE(blended <= measured * 5 / 4, msg);
}

// Ruling 84 item 10: an owner's own messages never pause his chat. 200 messages in ten minutes,
// each spending 1 USD: every one runs, nothing is counted, and a routine after them still runs.
static void test_an_owners_own_messages_never_trip_a_breaker() {
  for (const BreakerHead& h : breakerHeads()) {
    ChatBreaker b;
    b.setSpendCap(h.cap, 0);
    uint32_t now = 1000;
    for (int i = 0; i < 200; ++i, now += 3000) {
      const BreakerVerdict v = b.admit(true, now);
      TEST_ASSERT_TRUE_MESSAGE(v.run && !v.lineDue, h.name);
      b.spent(true, 1000000, now);
    }
    TEST_ASSERT_TRUE_MESSAGE(b.why(now) == BreakerTrip::None, h.name);
    TEST_ASSERT_EQUAL_MESSAGE(0, b.windowTurns(now), h.name);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0, b.windowSpendMicro(now), h.name);
    TEST_ASSERT_TRUE_MESSAGE(b.admit(false, now).run, h.name);
  }
}

// 15 ordinary unattended turns in an hour at the head's blended cost do not pause; 20 in ten
// minutes do not either; the 21st pauses with one line, later ones are refused silently once it went out, the
// owner is still admitted, and the pause ends by itself once half of them left the window (lane E2-FIX610).
static void test_15_ordinary_turns_in_an_hour_do_not_pause_and_more_than_20_in_10_minutes_do() {
  for (const BreakerHead& h : breakerHeads()) {
    ChatBreaker b;
    b.setSpendCap(h.cap, 0);
    uint32_t now = 5000;
    for (int i = 0; i < 15; ++i, now += 4 * 60 * 1000) {
      TEST_ASSERT_TRUE_MESSAGE(b.admit(false, now).run, h.name);
      b.spent(false, h.blended, now);
    }
    TEST_ASSERT_TRUE_MESSAGE(b.why(now) == BreakerTrip::None, h.name);
    // Person messages in between are never counted: 20 unattended turns and 10 owner messages in ten
    // minutes, and the 21st unattended turn pauses (the 20 alone count).
    ChatBreaker mix;
    uint32_t t = 7000;
    for (int i = 0; i < kTurnRateMaxTurns; ++i, t += 10000) {
      TEST_ASSERT_TRUE(mix.admit(false, t).run);
      if (i % 2) TEST_ASSERT_TRUE(mix.admit(true, t + 5000).run);
    }
    TEST_ASSERT_EQUAL(kTurnRateMaxTurns, mix.windowTurns(t));
    TEST_ASSERT_FALSE(mix.admit(false, t).run);
    ChatBreaker r;
    r.setSpendCap(h.cap, 0);
    now = 5000;
    for (int i = 0; i < kTurnRateMaxTurns; ++i, now += 20000) TEST_ASSERT_TRUE_MESSAGE(r.admit(false, now).run, h.name);
    const BreakerVerdict v = r.admit(false, now);
    TEST_ASSERT_FALSE_MESSAGE(v.run, h.name);
    TEST_ASSERT_TRUE_MESSAGE(v.lineDue, h.name);
    TEST_ASSERT_TRUE_MESSAGE(v.why == BreakerTrip::TurnRate, h.name);
    const BreakerVerdict unsent = r.admit(false, now + 500);
    TEST_ASSERT_TRUE_MESSAGE(!unsent.run && unsent.lineDue, "the line is owed until it went out");
    r.told();
    const BreakerVerdict again = r.admit(false, now + 1000);
    TEST_ASSERT_TRUE_MESSAGE(!again.run && !again.lineDue, "one line a pause");
    TEST_ASSERT_TRUE_MESSAGE(r.admit(true, now + 2000).run, "the owner is admitted while paused");
    // Started at 5 s, 25 s ... 385 s: the tenth of them leaves the ten minutes at 785 s.
    TEST_ASSERT_FALSE_MESSAGE(r.admit(false, 784999).run, "over half the limit: still paused");
    for (int i = 0; i < kTurnRateMaxTurns - kTurnRateReleaseTurns; ++i)
      TEST_ASSERT_TRUE_MESSAGE(r.admit(false, 785000 + i).run, "the pause ended by itself");
    TEST_ASSERT_TRUE_MESSAGE(r.admit(false, 785100).lineDue, "a new pause has its own line");
  }
  // Counter: turns spread so that no ten minutes hold more than 20 never pause (the window rolls).
  ChatBreaker s;
  uint32_t now = 0;
  for (int i = 0; i < 100; ++i, now += 31000) TEST_ASSERT_TRUE(s.admit(false, now).run);
  // The uptime clock wraps: the window is measured by differences.
  ChatBreaker w;
  now = UINT32_MAX - 5 * 60 * 1000;
  for (int i = 0; i < kTurnRateMaxTurns; ++i, now += 20000) TEST_ASSERT_TRUE(w.admit(false, now).run);
  TEST_ASSERT_FALSE(w.admit(false, now).run);
}

// Unattended spend above the cap in the rolling hour pauses with one line; spend at the cap does
// not; the pause ends by itself once that spend has left the hour (lane E2-FIX610; it held for ever).
static void test_unattended_spend_above_the_cap_pauses_with_one_line() {
  for (const BreakerHead& h : breakerHeads()) {
    ChatBreaker b;
    b.setSpendCap(h.cap, 0);
    const uint32_t now = 1000;
    TEST_ASSERT_TRUE(b.admit(false, now).run);
    b.spent(false, h.cap, now);
    TEST_ASSERT_TRUE_MESSAGE(b.admit(false, now + 1000).run, "spend at the cap is not above it");
    b.spent(false, 1, now + 1000);
    const BreakerVerdict v = b.admit(false, now + 2000);
    TEST_ASSERT_FALSE_MESSAGE(v.run, h.name);
    TEST_ASSERT_TRUE_MESSAGE(v.lineDue && v.why == BreakerTrip::SpendRate, h.name);
    TEST_ASSERT_EQUAL_MESSAGE(60, b.minutesLeft(now + 2000), h.name);
    TEST_ASSERT_FALSE_MESSAGE(b.admit(false, now + kSpendRateWindowMs - 1).run, h.name);
    TEST_ASSERT_TRUE_MESSAGE(b.admit(false, now + kSpendRateWindowMs).run, h.name);
    TEST_ASSERT_EQUAL_MESSAGE(0, b.minutesLeft(now + kSpendRateWindowMs), h.name);
  }
  // The rolling hour: spend older than an hour leaves it.
  ChatBreaker r;
  r.setSpendCap(2000000, 0);
  r.spent(false, 1500000, 0);
  r.spent(false, 400000, 30 * 60 * 1000);
  TEST_ASSERT_EQUAL_UINT64(1900000, r.windowSpendMicro(59 * 60 * 1000));
  TEST_ASSERT_EQUAL_UINT64(400000, r.windowSpendMicro(61 * 60 * 1000 + 59000));
  r.spent(false, 1500000, 62 * 60 * 1000);
  TEST_ASSERT_TRUE(r.admit(false, 62 * 60 * 1000 + 1).run);   // 1.90 USD, under 2.00
}

// Lane E2-FIX610: a pause over any run of spend, turns, a person's messages, idle time and changed caps, also where
// the uptime clock wraps, against a plain list of what happened: a turn never starts with the last hour (less the one
// minute a bucket rounds) over the cap or 20 turns in ten minutes; none is refused with both windows at half their
// limit or less; the minutes said are the minutes it takes; one line a pause.
static uint32_t rnd(uint32_t& s, uint32_t n) {
  s = s * 1664525u + 1013904223u;
  return (s >> 8) % n;
}
struct Seen {
  struct Ev {
    uint64_t at, micro;
  };
  std::vector<Ev> spend, turns;
  static uint64_t in(const std::vector<Ev>& v, uint64_t now, uint64_t ms) {
    uint64_t sum = 0;
    for (const Ev& e : v)
      if (now - e.at < ms) sum += e.micro;
    return sum;
  }
};
struct PauseRun {   // one seeded run of the property
  uint32_t s;
  uint64_t at, cap;
  ChatBreaker b;
  Seen seen;
  BreakerTrip told = BreakerTrip::None;   // the kind of the running pause whose line went out
  uint32_t pauses = 0, refused = 0, ran = 0;
  explicit PauseRun(uint32_t seed) : s(seed) {
    at = seed % 3 == 0 ? (uint64_t)UINT32_MAX - rnd(s, 7200000) : rnd(s, 7200000);   // every third wraps
    cap = 1000000 + rnd(s, 4000000);
    b.setSpendCap(cap, (uint32_t)at);
  }
  uint32_t now() const { return (uint32_t)at; }
  void between() {   // what happens before the next turn is asked for
    at += rnd(s, 4) ? rnd(s, 60000) : rnd(s, 900000);
    const uint32_t op = rnd(s, 20);
    if (op == 0) {   // the owner's ceiling or price moved
      cap = 1000000 + rnd(s, 4000000);
      b.setSpendCap(cap, now());
    } else if (op < 3) {   // a compaction between turns
      const uint64_t c = rnd(s, (uint32_t)(cap / 4));
      b.spent(false, c, now());
      seen.spend.push_back({at, c});
    } else if (op < 6) {   // a person's own message and what it costs
      TEST_ASSERT_TRUE(b.admit(true, now()).run);
      b.spent(true, cap, now());
    }
  }
  void runs(const char* msg) {
    TEST_ASSERT_TRUE_MESSAGE(Seen::in(seen.spend, at, kSpendRateWindowMs - 60000) <= cap, msg);
    TEST_ASSERT_TRUE_MESSAGE(Seen::in(seen.turns, at, kTurnRateWindowMs) < kTurnRateMaxTurns, msg);
    seen.turns.push_back({at, 1});
    const uint64_t c = rnd(s, (uint32_t)(cap / (1 + rnd(s, 30))));
    b.spent(false, c, now());
    seen.spend.push_back({at, c});
    ++ran;
  }
  void held(const BreakerVerdict& v, bool fresh, const char* msg) {
    ++refused;
    pauses += fresh ? 1 : 0;
    TEST_ASSERT_TRUE_MESSAGE(Seen::in(seen.spend, at, kSpendRateWindowMs) > cap / 2 ||
                                 Seen::in(seen.turns, at, kTurnRateWindowMs) > kTurnRateReleaseTurns, msg);
    TEST_ASSERT_EQUAL_MESSAGE(told != v.why, v.lineDue, msg);   // one line a pause, and every pause has it
    if (v.lineDue && rnd(s, 4)) b.told(), told = v.why;         // one send in four fails: the line stays owed
    const uint32_t left = b.minutesLeft(now());
    TEST_ASSERT_TRUE_MESSAGE(left >= 1 && left <= 60, msg);
    TEST_ASSERT_TRUE_MESSAGE(b.why(now() + (left - 1) * 60000u) != BreakerTrip::None, msg);
    TEST_ASSERT_TRUE_MESSAGE(b.why(now() + left * 60000u) == BreakerTrip::None, msg);
  }
  void step(uint32_t seed, int i) {
    between();
    const bool fresh = b.why(now()) == BreakerTrip::None;   // no pause ran up to this moment, by the clock alone
    if (fresh) told = BreakerTrip::None;
    const BreakerVerdict v = b.admit(false, now());
    char msg[80];
    std::snprintf(msg, sizeof msg, "seed %u step %d: run=%d", (unsigned)seed, i, (int)v.run);
    TEST_ASSERT_FALSE_MESSAGE(v.run && v.lineDue, msg);
    if (v.run) runs(msg);
    else held(v, fresh, msg);
  }
};
static void test_a_pause_holds_only_over_half_a_window_and_no_turn_runs_over_the_cap() {
  uint32_t pauses = 0, refused = 0, ran = 0;
  for (uint32_t seed = 1; seed <= 60; ++seed) {
    PauseRun r(seed);
    for (int i = 0; i < 600; ++i) r.step(seed, i);
    pauses += r.pauses, refused += r.refused, ran += r.ran;
  }
  TEST_ASSERT_TRUE_MESSAGE(pauses > 200 && refused > 1000 && ran > 10000, "the runs reached every state");
}

// A chat that keeps asking for a turn every 20 s, each spending a share of the cap, for 12 hours: no flapping. Between
// two pauses at least half the limit is used anew, so a pause (and its line) comes at most twice in an hour for spend.
static void test_a_runaway_is_paused_in_blocks_never_turn_by_turn() {
  for (const uint32_t share : {25u, 60u, 200u, 100000u}) {   // the last spends nothing to speak of: the turn rate alone
    ChatBreaker b;
    const uint64_t cap = 2000000;
    b.setSpendCap(cap, 0);
    int pauses = 0;
    uint64_t usedSince = 0;
    uint32_t turnsSince = 0;
    BreakerTrip was = BreakerTrip::None;
    const uint32_t hours = 12;
    for (uint32_t now = 1000; now < hours * 3600000u; now += 20000) {
      const BreakerVerdict v = b.admit(false, now);
      if (v.run) {
        b.spent(false, cap / share, now);
        usedSince += cap / share;
        ++turnsSince;
      } else if (v.lineDue) {
        b.told();
        if (pauses && was == v.why)
          TEST_ASSERT_TRUE_MESSAGE(v.why == BreakerTrip::SpendRate ? usedSince >= cap / 2 : turnsSince >= kTurnRateReleaseTurns,
                                   "a pause came before half the limit was used again");
        ++pauses;
        usedSince = turnsSince = 0;
        was = v.why;
      }
    }
    char msg[80];
    std::snprintf(msg, sizeof msg, "cap/%u a turn: %d pauses in %u h", (unsigned)share, pauses, (unsigned)hours);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(pauses >= (int)hours - 1 && pauses <= (int)hours * 6, msg);
  }
}

// The cap moves while a pause holds (the head's price is read again at every turn's start): the pause ends at half of
// the cap in force, and one that ended by the clock is not brought back by a lower cap afterwards.
static void test_a_changed_cap_moves_the_release_point_of_a_running_pause() {
  const auto over = [] {
    ChatBreaker b;
    b.setSpendCap(2000000, 0);
    b.spent(false, 1200000, 0);             // leaves the hour at 60 min
    b.spent(false, 900000, 30 * 60000);     // and this one at 90
    return b;
  };
  const uint32_t t = 31 * 60000;
  ChatBreaker same = over(), up = over(), down = over(), lapsed = over();
  TEST_ASSERT_FALSE(same.admit(false, t).run);
  TEST_ASSERT_EQUAL(29, same.minutesLeft(t));
  up.setSpendCap(2000000, t);
  TEST_ASSERT_FALSE(up.admit(false, t).run);
  up.setSpendCap(4300000, t);                    // 2.10 spent, half of 4.30 is 2.15: over at once
  TEST_ASSERT_TRUE(up.admit(false, t).run);
  TEST_ASSERT_FALSE(down.admit(false, t).run);
  down.setSpendCap(1000000, t);                  // half is 0.50 now: 0.90 holds it until 90 minutes
  TEST_ASSERT_EQUAL(59, down.minutesLeft(t));
  TEST_ASSERT_FALSE(down.admit(false, 61 * 60000).run);
  TEST_ASSERT_TRUE(down.admit(false, 90 * 60000).run);
  TEST_ASSERT_FALSE(lapsed.admit(false, t).run);
  lapsed.told();
  lapsed.setSpendCap(1000000, 61 * 60000);       // it had ended at 60 minutes; 0.90 is under the new cap
  TEST_ASSERT_TRUE_MESSAGE(lapsed.admit(false, 61 * 60000).run, "a lower cap brought an ended pause back, with no line");
}

// The uptime clock wraps after 49.7 days: spend and turns of one lap ago are not in this hour (they would pause the
// chat with a line naming money nobody spent), and what was spent just before the wrap still counts after it.
static void test_the_uptime_wrap_neither_revives_old_spend_nor_loses_new_spend() {
  ChatBreaker b;
  b.setSpendCap(1000000, 0);
  for (int i = 0; i < kTurnRateMaxTurns; ++i) TEST_ASSERT_TRUE(b.admit(false, 5000 + i).run);
  b.spent(false, 1500000, 6000);
  TEST_ASSERT_TRUE(b.admit(true, 2 * 3600000u).run);   // a person's message two hours later, then 49.7 days
  TEST_ASSERT_TRUE_MESSAGE(b.admit(false, 7000).run, "a lap later the old hour came back");
  ChatBreaker w;
  w.setSpendCap(1000000, 0);
  uint32_t now = UINT32_MAX - 170000;
  for (int i = 0; i < 6; ++i, now += 60000) w.spent(false, 200000, now);   // 1.20 USD across the wrap
  TEST_ASSERT_EQUAL_UINT64(1200000, w.windowSpendMicro(now));
  TEST_ASSERT_FALSE_MESSAGE(w.admit(false, now).run, "spend before the wrap was lost");
}

// The pause's line: plain ASCII, what waits, why, for how long, what comes meanwhile; no command (there is none), no
// first person, and not "routines" (an ordinary routine never asks this breaker).
static void test_the_pause_line_says_only_what_is_true() {
  TEST_ASSERT_EQUAL_STRING(
      "The assistant's follow-ups in this chat are paused for about 25 minutes: what it did here on its own cost more than "
      "$2.50 within an hour. Until they start again, reminders arrive as plain text and helpers' results without a summary.",
      breakerPausedText(BreakerTrip::SpendRate, 2500000, 25).c_str());
  TEST_ASSERT_EQUAL_STRING(
      "The assistant's follow-ups in this chat are paused for about a minute: it started 20 times here on its own within 10 "
      "minutes. Until they start again, reminders arrive as plain text and helpers' results without a summary.",
      breakerPausedText(BreakerTrip::TurnRate, 0, 1).c_str());
  TEST_ASSERT_EQUAL_STRING(   // a chat that is not the owner's: no amount
      "The assistant's follow-ups in this chat are paused for about 25 minutes: it did too much here on its own within an "
      "hour. Until they start again, reminders arrive as plain text and helpers' results without a summary.",
      breakerPausedText(BreakerTrip::SpendRate, 0, 25).c_str());
  for (BreakerTrip t : {BreakerTrip::TurnRate, BreakerTrip::SpendRate}) {
    const std::string l = breakerPausedText(t, 2500000, 60);
    for (unsigned char ch : l) TEST_ASSERT_TRUE_MESSAGE(ch >= 0x20 && ch < 0x7f, l.c_str());
    TEST_ASSERT_FALSE(has(l, "I ") || has(l, " my ") || has(l, "/") || has(l, "outine"));
  }
  TEST_ASSERT_EQUAL_STRING("turn-rate", breakerTripSlug(BreakerTrip::TurnRate));
  TEST_ASSERT_EQUAL_STRING("spend-rate", breakerTripSlug(BreakerTrip::SpendRate));
  TEST_ASSERT_EQUAL_STRING("none", breakerTripSlug(BreakerTrip::None));
}

// No breaker changes a profile or the window: the breaker code names neither.
static void test_no_breaker_changes_a_profile_or_the_window() {
  const std::string src = slurp("lib/core/src/orch_spend_guard.cpp");
  const size_t at = src.find("// ---- breakers");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string code = src.substr(at);
  for (const char* w : {"rofile", "budgetFor", "chooseProfile", "marks", "HeadBudget"}) TEST_ASSERT_FALSE_MESSAGE(has(code, w), w);
}

// Lane E2-Z38 (ruling 137 item 3): a turn's spend cap is the smaller of today's figure (0.50 USD or 64 warm
// requests and a cold one) and 5% of the monthly ceiling in force, never under 0.50 USD; no ceiling: today's.
// One row per head the product offers, at the profile in force, attended (both hosts share this computation).
static void test_a_turns_spend_cap_follows_the_monthly_ceiling() {
  struct Offer {
    const char* provider;
    const char* model;
  };
  const Offer offers[] = {{"anthropic", "claude-sonnet-5-5"}, {"anthropic", "claude-haiku-5-5"}, {"openai", "gpt-6-luna"},
                          {"zai", "glm-5.3"}, {"mistral", "mistral-large-4"}};
  int rows = 0;
  for (const Offer& o : offers) {
    nimbus::orch::tx::HeadBudget b;
    agent::plain::HeadRates r;
    if (!nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{o.provider, o.model, false},
                                     nimbus::orch::tx::kDefaultProfile, b).ok() ||
        !agent::plain::headRatesFor(o.provider, o.model, r))
      continue;
    ++rows;
    agent::plain::HeadCost c = agent::plain::guardCostFor(b, r);
    agent::plain::GuardLimits l;
    uint32_t cap[4];
    const uint64_t ceilings[4] = {0, 5000000, 20000000, 200000000};
    for (int i = 0; i < 4; ++i) {
      c.monthCeilingMicroUsd = ceilings[i];
      TEST_ASSERT_TRUE(agent::plain::guardLimitsFor(0, c, true, l).ok());
      cap[i] = l.maxSpendMicroUsd;
    }
    const uint64_t today =
        std::max<uint64_t>(agent::plain::kMinSpendCapMicroUsd, (uint64_t)l.hardRounds * c.warmRequestMicroUsd + c.coldRequestMicroUsd);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)today, cap[0], o.model);                                   // none set
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(500000u, cap[1], o.model);                                           // 5% of 5 USD under the floor
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)std::min<uint64_t>(today, 1000000), cap[2], o.model);     // the default 20 USD
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)std::min<uint64_t>(today, 10000000), cap[3], o.model);    // 200 USD
    char row[200];
    std::snprintf(row, sizeof row, "| %s | %.2f | %.2f | %.2f | %.2f |", o.model, cap[0] / 1e6, cap[1] / 1e6, cap[2] / 1e6,
                  cap[3] / 1e6);
    TEST_MESSAGE(row);
  }
  TEST_ASSERT_TRUE(rows >= 4);
  // An unattended turn keeps its own rounds; the ceiling bounds it the same way.
  agent::plain::HeadCost big;
  big.warmRequestMicroUsd = 100000;
  big.coldRequestMicroUsd = 300000;
  big.monthCeilingMicroUsd = 20000000;
  agent::plain::GuardLimits u;
  TEST_ASSERT_TRUE(agent::plain::guardLimitsFor(0, big, false, u).ok());
  TEST_ASSERT_EQUAL_UINT32(1000000u, u.maxSpendMicroUsd);
}

// Lane E2-Z41 (review wave 6, finding 8): with provider limits set and no overall ceiling chosen, the overall
// ceiling is off, so a turn's spend cap is today's figure, not 5% of the inactive 20 USD default.
static void test_a_turns_cap_reads_the_ceiling_in_force() {
  nimbus::orch::SpendCeiling c;
  TEST_ASSERT_EQUAL_UINT64(20000000, c.inForceMicro());   // the default ceiling applies with no provider limits
  TEST_ASSERT_TRUE(c.setProviderCaps(true) || true);
  TEST_ASSERT_FALSE(c.active());
  TEST_ASSERT_EQUAL_UINT64(0, c.inForceMicro());
  agent::plain::HeadCost h;
  h.warmRequestMicroUsd = 30000;
  h.coldRequestMicroUsd = 120000;
  h.monthCeilingMicroUsd = c.inForceMicro();
  const uint32_t today = agent::plain::turnSpendCapMicro(h, 64);
  TEST_ASSERT_EQUAL_UINT32(64u * 30000u + 120000u, today);   // 2.04 USD: today's figure stands
  h.monthCeilingMicroUsd = c.limitMicro;                     // the inactive default it read before
  TEST_ASSERT_EQUAL_UINT32(1000000u, agent::plain::turnSpendCapMicro(h, 64));
  // The device and the hosted daemon read the ceiling in force (source pins).
  TEST_ASSERT_TRUE(has(slurp("src/agent/orchestrator_plain.cpp"), "cfg.monthlyCeilingMicro = spend::ceilingInForceMicro();"));
  TEST_ASSERT_TRUE(has(slurp("src/agent/orchestrator_plain.cpp"), "c.monthlyCeilingMicro == spend::ceilingInForceMicro()"));
  TEST_ASSERT_TRUE(has(slurp("nimbusd/src/spend_ceiling_vn.h"), "return c_.inForceMicro();"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_custom_endpoint_local_is_only_the_devices_own_network);
  RUN_TEST(test_a_keyed_endpoint_is_paid_even_on_the_lan);
  RUN_TEST(test_paid_custom_endpoint_prices_at_the_highest_row_never_zero);
  RUN_TEST(test_every_billing_backend_prices_an_unknown_model_above_zero);
  RUN_TEST(test_custom_host_spend_reaches_the_ceiling);
  RUN_TEST(test_the_doc_states_the_custom_estimate_the_code_uses);
  RUN_TEST(test_the_device_refreshes_the_custom_switch_before_paid_calls);
  RUN_TEST(test_frozen_reply_text_is_short_plain_and_names_the_way_out);
  RUN_TEST(test_frozen_reply_is_due_only_for_an_unanswered_telegram_message_during_a_pause);
  RUN_TEST(test_the_paused_reply_is_throttled_and_others_get_one_neutral_line);
  RUN_TEST(test_a_server_date_stands_in_for_an_unset_clock);
  RUN_TEST(test_the_server_clock_trusts_only_sane_provider_dates);
  RUN_TEST(test_main_wires_the_unanswered_reply_and_the_owner_notice);
  RUN_TEST(test_counts_without_a_clock_are_enforced_at_once);
  RUN_TEST(test_spend_made_without_a_clock_survives_a_month_that_changed_meanwhile);
  RUN_TEST(test_reconcile_adds_the_owed_seed_once_even_after_an_early_roll);
  RUN_TEST(test_clock_debt_survives_restarts_and_settles_once);
  RUN_TEST(test_a_floor_waits_until_the_prices_are_known);
  RUN_TEST(test_clock_debt_marker_reads_old_and_bad_markers_fail_closed);
  RUN_TEST(test_the_store_loads_and_enforces_without_a_clock);
  RUN_TEST(test_a_count_read_back_is_floored_at_the_ledger);
  RUN_TEST(test_reports_land_in_state_order_and_park_checks_ask_the_ceiling_first);
  RUN_TEST(test_verify_probe_policy_and_its_metering);
  RUN_TEST(test_the_spend_rate_cap_scales_with_the_head_at_full);
  RUN_TEST(test_a_turns_spend_cap_follows_the_monthly_ceiling);
  RUN_TEST(test_a_turns_cap_reads_the_ceiling_in_force);
  RUN_TEST(test_an_owners_own_messages_never_trip_a_breaker);
  RUN_TEST(test_15_ordinary_turns_in_an_hour_do_not_pause_and_more_than_20_in_10_minutes_do);
  RUN_TEST(test_unattended_spend_above_the_cap_pauses_with_one_line);
  RUN_TEST(test_a_pause_holds_only_over_half_a_window_and_no_turn_runs_over_the_cap);
  RUN_TEST(test_a_runaway_is_paused_in_blocks_never_turn_by_turn);
  RUN_TEST(test_a_changed_cap_moves_the_release_point_of_a_running_pause);
  RUN_TEST(test_the_uptime_wrap_neither_revives_old_spend_nor_loses_new_spend);
  RUN_TEST(test_the_pause_line_says_only_what_is_true);
  RUN_TEST(test_no_breaker_changes_a_profile_or_the_window);
  return UNITY_END();
}
