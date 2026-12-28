// The two search forms of lane E2-ABL1 on the wire, and the walk over the route table (design v6.5.0 B4).
//
// The recorded answers below have the shape the providers document in public, shortened, with made-up words and urls:
//   OpenAI     https://developers.openai.com/api/docs/guides/tools-web-search  (web_search_call, url_citation)
//   Anthropic  https://platform.claude.com/docs/en/agents-and-tools/tool-use/web-search-tool
//              (server_tool_use, web_search_tool_result, web_search_result_location, usage.server_tool_use)
// No answer here was recorded from a paid call.
#include <unity.h>

#include <string>
#include <vector>

#include "../support/fake_platform.h"
#include "../support/fake_provider_deps.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/provider_park.h"
#include "nimbus/orch/spend_ceiling.h"

using harness_test::bodyHas;
using harness_test::Exchange;
using harness_test::FakeProviderDeps;
using harness_test::headerOf;
using harness_test::LogCapture;
namespace orch = nimbus::orch;
namespace providers = agent::providers;
using orch::Ability;
using orch::Who;

namespace {

const char* const kOpenAiAnswer = R"({"id":"resp_1","status":"completed","model":"gpt-6-luna-2026-09-01",
"output":[
 {"type":"reasoning","id":"rs_1","summary":[]},
 {"type":"web_search_call","id":"ws_1","status":"completed","action":{"type":"search","query":"harbour bridge opening"}},
 {"type":"web_search_call","id":"ws_2","status":"completed","action":{"type":"open_page","url":"https://news.example/a"}},
 {"type":"message","id":"msg_1","status":"completed","role":"assistant","content":[{"type":"output_text",
  "text":"The bridge opened on 3 May 2026.","annotations":[
   {"type":"url_citation","start_index":0,"end_index":31,"url":"https://news.example/a","title":"Bridge opens"},
   {"type":"url_citation","start_index":0,"end_index":31,"url":"https://news.example/a","title":"Bridge opens"},
   {"type":"url_citation","start_index":0,"end_index":31,"url":"https://city.example/b","title":"City notes"}]}]}],
"tool_usage":{"web_search":{"num_requests":1}},
"usage":{"input_tokens":5400,"output_tokens":120,"total_tokens":5520}})";

const char* const kAnthropicAnswer = R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-haiku-5-5",
"content":[
 {"type":"text","text":"I'll look that up."},
 {"type":"server_tool_use","id":"srvtoolu_1","name":"web_search","input":{"query":"harbour bridge opening"}},
 {"type":"web_search_tool_result","tool_use_id":"srvtoolu_1","content":[
  {"type":"web_search_result","url":"https://news.example/a","title":"Bridge opens","encrypted_content":"RW5jcnlwdGVk","page_age":"May 4, 2026"}]},
 {"type":"text","text":"The bridge opened on "},
 {"type":"text","text":"3 May 2026.","citations":[{"type":"web_search_result_location","url":"https://news.example/a",
  "title":"Bridge opens","encrypted_index":"RW5j","cited_text":"opened on 3 May"}]}],
"stop_reason":"end_turn",
"usage":{"input_tokens":6039,"output_tokens":131,"server_tool_use":{"web_search_requests":2}}})";

const char* const kList = R"({"v":1,"charged":true,"abilities":[
 {"id":"web_search","open":true,"via":[
  {"upstream":"openai","path":"/v1/responses","tool":"web_search","model":"gpt-6-luna","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":2},
  {"upstream":"anthropic","path":"/v1/messages","tool":"web_search_20250305","model":"claude-haiku-5-5","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":3}]}]})";

struct Metered { std::string what, provider, model; uint64_t micro; uint32_t in; };
std::vector<Metered> g_meter;
std::string g_calls;   // whose calls a limit on calls counts, each with a blank before it
void onSpend(orch::SpendSeam, const char* provider, const orch::TurnSpend& spend, uint64_t micro) {
  if (micro) g_meter.push_back({"micro", provider, "", micro, 0});
  for (size_t i = 0; i < spend.n; ++i) g_meter.push_back({"usage", provider, spend.slot[i].model, 0, spend.slot[i].in});
}

// A person's keys, the owner's setting and Cumulo's list, over the scripted transport.
struct Rig {
  FakeProviderDeps d;
  orch::AbilityView view;
  providers::ProviderDeps pd;

  explicit Rig(std::initializer_list<Who> keyed, uint32_t setting = 0) {
    d.keys.clear();
    for (Who w : keyed) {
      d.keys[orch::whoSlug(w)] = std::string("tok-") + orch::whoSlug(w);
      view.keyed |= orch::whoBit(w);
      if (w == Who::Cumulo) TEST_ASSERT_TRUE(orch::parseRouterAbilities(kList, view.router));
    }
    view.open = view.keyed;
    view.setting = setting;
    view.setting = orch::withTold(setting, Ability::Search, orch::abilityRoute(Ability::Search, view).who, true);   // told with its price
    pd = d.contract();
    pd.abilityView = [this] { return view; };
    pd.cumuloHead = [](providers::ProviderDeps& c) {
      c.routerBase = [] { return std::string("https://cumulo.example"); };
      c.routerKey = [] { return std::string("tok-cumulo"); };
    };
    pd.zaiHead = [](providers::ProviderDeps& z) {
      z.customBase = [] { return std::string("https://api.z.ai"); };
      z.customPathPrefix = [] { return std::string("/api/paas/v4"); };
      z.customKey = [] { return std::string("tok-zai"); };
      z.customConv = [] { return std::string("openai"); };
    };
  }
  void answer(const char* path, int status, const std::string& body) { d.http.script.push_back({"", path, status, body}); }
  agent::websearch::Result search() { return providers::hostedWebSearch(pd, "when did the harbour bridge open", 5); }
  size_t sent() const { return d.http.seen.size(); }
  const agent::HttpRequest& req(size_t i) const { return d.http.seen.at(i); }
};

uint64_t meteredSearches(const char* provider) {
  uint64_t sum = 0;
  for (const Metered& m : g_meter)
    if (m.what == "micro" && m.provider == provider) sum += m.micro;
  return sum;
}
uint32_t meteredTokens(const char* provider, const char* model) {
  for (const Metered& m : g_meter)
    if (m.what == "usage" && m.provider == provider && m.model == model) return m.in;
  return 0;
}

}  // namespace

void setUp() {
  LogCapture::install();
  providers::clearHostParks();
  g_meter.clear();
  g_calls.clear();
  orch::installSeamMeter(onSpend);
  orch::installCallMeter(+[](const char* p) { g_calls += std::string(" ") + p; });
}
void tearDown() {
  agent::hlog::setSink(nullptr);
  orch::installSeamMeter(nullptr);
  orch::installCallMeter(nullptr);
}

// ---- an own key ----

static void test_an_own_openai_key_alone_searches_over_responses() {
  Rig r({Who::OpenAI});
  r.answer("/v1/responses", 200, kOpenAiAnswer);
  TEST_ASSERT_TRUE(providers::hostedWebSearchAvailable(r.pd));
  const auto res = r.search();
  TEST_ASSERT_TRUE_MESSAGE(res.ok, res.err.c_str());
  TEST_ASSERT_TRUE(res.hosted);
  TEST_ASSERT_EQUAL(1, (int)r.sent());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.req(0).host.c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/responses", r.req(0).path.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer tok-openai", headerOf(r.req(0), "Authorization").c_str());
  TEST_ASSERT_EQUAL_UINT32(60000, r.req(0).timeoutMs);
  for (const char* part : {"\"model\":\"gpt-6-luna\"", "\"input\":\"when did the harbour bridge open\"",
                           "\"tools\":[{\"type\":\"web_search\",\"search_context_size\":\"medium\"}]", "\"max_tool_calls\":2",
                           "\"max_output_tokens\":1500", "\"reasoning\":{\"effort\":\"low\"}", "\"store\":false",
                           "\"instructions\":\"You are a web research tool."})
    TEST_ASSERT_TRUE_MESSAGE(bodyHas(r.d, 0, part), part);
  // Not a word of the chat, and no stream: the small request leaves the head's prompt cache alone.
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "\"stream\""));
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "previous_response_id"));
}

static void test_the_digest_is_the_answer_and_its_sources_each_once() {
  Rig r({Who::OpenAI});
  r.answer("/v1/responses", 200, kOpenAiAnswer);
  TEST_ASSERT_EQUAL_STRING("Answer: The bridge opened on 3 May 2026.\nSources:\n- Bridge opens | https://news.example/a\n"
                           "- City notes | https://city.example/b", r.search().digest.c_str());
}

static void test_an_own_anthropic_key_alone_searches_over_messages() {
  Rig r({Who::Anthropic});
  r.answer("/v1/messages", 200, kAnthropicAnswer);
  const auto res = r.search();
  TEST_ASSERT_TRUE_MESSAGE(res.ok, res.err.c_str());
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com", r.req(0).host.c_str());
  TEST_ASSERT_EQUAL_STRING("tok-anthropic", headerOf(r.req(0), "x-api-key").c_str());
  TEST_ASSERT_EQUAL_UINT32(60000, r.req(0).timeoutMs);
  for (const char* part : {"\"model\":\"claude-haiku-5-5\"", "\"max_tokens\":1024", "\"system\":\"You are a web research tool.",
                           "\"messages\":[{\"role\":\"user\",\"content\":\"when did the harbour bridge open\"}]",
                           "\"tools\":[{\"type\":\"web_search_20250305\",\"name\":\"web_search\",\"max_uses\":2}]"})
    TEST_ASSERT_TRUE_MESSAGE(bodyHas(r.d, 0, part), part);
  // What it said before it searched is not the answer.
  TEST_ASSERT_EQUAL_STRING("Answer: The bridge opened on 3 May 2026.\nSources:\n- Bridge opens | https://news.example/a",
                           res.digest.c_str());
  TEST_ASSERT_EQUAL(2, res.searches);
}

static void test_openai_goes_before_anthropic() {
  Rig r({Who::OpenAI, Who::Anthropic, Who::Cumulo});
  r.answer("/v1/responses", 200, kOpenAiAnswer);
  TEST_ASSERT_TRUE(r.search().ok);
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.req(0).host.c_str());
}

// OpenAI's words before its last search are no answer, as Anthropic's are not.
static void test_what_openai_says_before_it_searched_is_not_the_answer() {
  const std::string said = R"({"type":"message","content":[{"type":"output_text","text":"I'll look that up now."}]},)";
  const std::string searched = R"({"type":"web_search_call","status":"completed","action":{"type":"search"}})";
  Rig r({Who::OpenAI});
  r.answer("", 200, "{\"output\":[" + said + searched + R"(,{"type":"message","content":[{"type":"output_text","text":"On 3 May."}]}]})");
  TEST_ASSERT_EQUAL_STRING("Answer: On 3 May.", r.search().digest.c_str());
  Rig cut({Who::OpenAI});   // it ended there: no answer at all
  cut.answer("", 200, "{\"incomplete_details\":{\"reason\":\"max_output_tokens\"},\"output\":[" + said + searched + "]}");
  const auto res = cut.search();
  TEST_ASSERT_FALSE(res.ok);
  TEST_ASSERT_EQUAL_STRING("the search gave no answer this time", res.err.c_str());
}

// Half a sentence is marked as one, before its sources.
static void test_an_answer_cut_at_its_limit_says_so() {
  Rig o({Who::OpenAI});
  o.answer("", 200, R"({"status":"incomplete","incomplete_details":{"reason":"max_output_tokens"},"output":[{"type":"message","content":[
    {"type":"output_text","text":"It opened on","annotations":[{"type":"url_citation","url":"https://a.example","title":"A"}]}]}]})");
  TEST_ASSERT_EQUAL_STRING("Answer: It opened on (cut short)\nSources:\n- A | https://a.example", o.search().digest.c_str());
  Rig a({Who::Anthropic});
  a.answer("", 200, R"({"stop_reason":"max_tokens","content":[{"type":"text","text":"It opened on"}]})");
  TEST_ASSERT_EQUAL_STRING("Answer: It opened on (cut short)", a.search().digest.c_str());
}

// OpenAI's sentence about a refused key repeats its first and last characters: the status alone is told.
static void test_a_refused_keys_own_words_stay_out() {
  for (int status : {401, 403}) {
    providers::clearHostParks();
    Rig r({Who::OpenAI});
    r.answer("", status, R"({"error":{"message":"Incorrect API key provided: demo-key-part","code":"invalid_api_key"}})");
    const std::string err = r.search().err;
    TEST_ASSERT_TRUE_MESSAGE(err.find("demo-key-part") == std::string::npos, err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(err.find(std::to_string(status)) != std::string::npos, err.c_str());
  }
  Rig other({Who::OpenAI});
  other.answer("", 400, R"({"error":{"message":"the query is too long"}})");
  TEST_ASSERT_TRUE(other.search().err.find("the query is too long") != std::string::npos);
}

// ---- Cumulo ----

static void test_a_cumulo_key_alone_searches_over_the_router_with_its_cap() {
  Rig r({Who::Cumulo});
  r.answer("/router/openai/v1/responses", 200, kOpenAiAnswer);
  const auto res = r.search();
  TEST_ASSERT_TRUE_MESSAGE(res.ok, res.err.c_str());
  TEST_ASSERT_EQUAL_STRING("cumulo.example", r.req(0).host.c_str());
  TEST_ASSERT_EQUAL_STRING("/router/openai/v1/responses", r.req(0).path.c_str());
  TEST_ASSERT_EQUAL_STRING("Bearer tok-cumulo", headerOf(r.req(0), "Authorization").c_str());
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"max_tool_calls\":2"));
}

static void test_a_path_that_is_not_there_goes_to_the_second_row() {
  Rig r({Who::Cumulo});
  r.answer("/router/openai/v1/responses", 404, R"({"error":"not_found"})");
  r.answer("/router/anthropic/v1/messages", 200, kAnthropicAnswer);
  const auto res = r.search();
  TEST_ASSERT_TRUE_MESSAGE(res.ok, res.err.c_str());
  TEST_ASSERT_FALSE(res.routeGone);
  TEST_ASSERT_TRUE(bodyHas(r.d, 1, "\"max_uses\":3"));   // each row has its own cap
  TEST_ASSERT_EQUAL_STRING("", headerOf(r.req(1), "x-api-key").c_str());
}

static void test_a_refused_model_goes_on_and_a_limit_or_a_fault_does_not() {
  for (const char* code : {"model_not_priced", "native_tool_not_metered"}) {
    Rig r({Who::Cumulo});
    r.answer("", 403, std::string(R"({"error":")") + code + R"(","reason":")" + code + R"("})");
    r.answer("/router/anthropic/v1/messages", 200, kAnthropicAnswer);
    TEST_ASSERT_TRUE_MESSAGE(r.search().ok, code);
    // One refused row is no reason to stop asking Cumulo for everything else.
    TEST_ASSERT_FALSE_MESSAGE(orch::providerPark().isParked("cumulo"), code);
  }
  for (int status : {429, 500, 402, 403}) {
    providers::clearHostParks();
    Rig r({Who::Cumulo});
    r.answer("", status, R"({"error":{"message":"no"}})");
    const auto res = r.search();
    TEST_ASSERT_FALSE(res.ok);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.sent(), "one paid try");
    TEST_ASSERT_FALSE(res.routeGone);
  }
}

static void test_cumulos_last_row_refused_says_the_route_is_gone() {
  Rig r({Who::Cumulo});
  for (int i = 0; i < 2; ++i) r.answer("", 404, R"({"error":"not_found"})");
  const auto res = r.search();
  TEST_ASSERT_FALSE(res.ok);
  TEST_ASSERT_EQUAL(2, (int)r.sent());
  TEST_ASSERT_TRUE(res.routeGone);
  // An own key's model that ended is no fault of Cumulo's list.
  Rig own({Who::OpenAI});
  own.answer("", 404, R"({"error":{"code":"model_not_found","message":"no such model"}})");
  TEST_ASSERT_FALSE(own.search().routeGone);
}

static void test_no_list_or_no_way_to_cumulo_sends_nothing() {
  Rig r({Who::Cumulo});
  r.view.router = orch::RouterAbilities();
  TEST_ASSERT_FALSE(providers::hostedWebSearchAvailable(r.pd));
  TEST_ASSERT_EQUAL_STRING("Cumulo doesn't offer web search for this key yet", r.search().err.c_str());
  Rig unset({Who::Cumulo});
  unset.pd.cumuloHead = nullptr;
  TEST_ASSERT_FALSE(unset.search().ok);
  TEST_ASSERT_EQUAL(0, (int)(r.sent() + unset.sent()));
}

// ---- who had a search before keeps it ----

static void test_mistral_and_openai_keys_search_with_mistral_as_before() {
  Rig r({Who::Mistral, Who::OpenAI, Who::Cumulo});
  r.answer("/v1/conversations", 500, R"({"message":"boom"})");
  TEST_ASSERT_FALSE(r.search().ok);
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.sent(), "a Mistral that fails is not paid for by another key");
  TEST_ASSERT_EQUAL_STRING("api.mistral.ai", r.req(0).host.c_str());
}

static void test_a_tavily_key_over_its_budget_moves_to_no_new_bill() {
  Rig r({Who::Tavily, Who::Cumulo, Who::OpenAI});
  r.view.open = uint8_t(r.view.open & ~orch::whoBit(Who::Tavily));
  TEST_ASSERT_FALSE(providers::hostedWebSearchAvailable(r.pd));
  TEST_ASSERT_FALSE(r.search().ok);
  TEST_ASSERT_EQUAL(0, (int)r.sent());
}

static void test_the_walk_from_mistral_to_zai_stands() {
  Rig named({Who::Mistral, Who::Zai});   // the notice named Mistral alone: Z.ai pays for nothing yet
  named.answer("/v1/conversations", 500, R"({"message":"boom"})");
  TEST_ASSERT_FALSE(named.search().ok);
  TEST_ASSERT_EQUAL(1, (int)named.sent());

  Rig r({Who::Mistral, Who::Zai});   // nobody was ever told anything: as before v6.5.0
  r.view.setting = 0;
  r.answer("/v1/conversations", 500, R"({"message":"boom"})");
  r.answer("/api/paas/v4/chat/completions", 200,
           R"({"choices":[{"message":{"content":"3 May"}}],"web_search":[{"title":"T","link":"https://x.example"}],"usage":{"prompt_tokens":9}})");
  TEST_ASSERT_TRUE(r.search().ok);
  TEST_ASSERT_EQUAL(2, (int)r.sent());
}

// ---- the owner's own choice ----

static void test_a_chosen_provider_searches_alone() {
  Rig r({Who::Mistral, Who::Zai, Who::OpenAI}, orch::withBy(0, Ability::Search, Who::OpenAI));
  r.answer("/v1/responses", 500, R"({"error":{"message":"boom"}})");
  TEST_ASSERT_FALSE(r.search().ok);
  TEST_ASSERT_EQUAL(1, (int)r.sent());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.req(0).host.c_str());

  Rig m({Who::Mistral, Who::Zai}, orch::withBy(0, Ability::Search, Who::Mistral));
  m.answer("/v1/conversations", 500, R"({"message":"boom"})");
  TEST_ASSERT_FALSE(m.search().ok);
  TEST_ASSERT_EQUAL(1, (int)m.sent());

  Rig z({Who::Mistral, Who::Zai}, orch::withBy(0, Ability::Search, Who::Zai));
  z.answer("/api/paas/v4/chat/completions", 500, R"({"error":{"message":"boom"}})");
  TEST_ASSERT_FALSE(z.search().ok);
  TEST_ASSERT_EQUAL(1, (int)z.sent());
  TEST_ASSERT_EQUAL_STRING("api.z.ai", z.req(0).host.c_str());
}

static void test_a_parked_key_is_not_asked() {
  Rig r({Who::OpenAI, Who::Cumulo});
  r.view.open = orch::whoBit(Who::Cumulo);   // the OpenAI key is parked: paused, and Cumulo does not pay for it
  TEST_ASSERT_FALSE(providers::hostedWebSearchAvailable(r.pd));
  TEST_ASSERT_EQUAL_STRING("paused for now: the service behind it is at a limit or does not answer", r.search().err.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.sent());
  Rig over({Who::OpenAI, Who::Cumulo});   // the owner's monthly limit on its tokens or calls
  over.view.over = orch::whoBit(Who::OpenAI);
  TEST_ASSERT_EQUAL_STRING("paused for now: the service behind it is at a limit or does not answer", over.search().err.c_str());
  TEST_ASSERT_EQUAL(0, (int)over.sent());
}

static void test_a_search_that_was_not_told_or_is_switched_off_sends_nothing() {
  Rig untold({Who::OpenAI});
  untold.view.setting = 0;
  Rig off({Who::Mistral, Who::OpenAI}, orch::withOn(0, Ability::Search, false));
  for (Rig* r : {&untold, &off}) {
    TEST_ASSERT_FALSE(providers::hostedWebSearchAvailable(r->pd));
    TEST_ASSERT_FALSE(r->search().ok);
    TEST_ASSERT_EQUAL(0, (int)r->sent());
  }
  // Who had a search before is never asked to wait for a notice.
  Rig before({Who::Mistral});
  before.view.setting = 0;
  TEST_ASSERT_TRUE(providers::hostedWebSearchAvailable(before.pd));
}

// ---- what counts ----

// A limit on calls counts each search that was billed or may have been, once, for who pays (review 2, money 2).
static void test_each_billed_search_is_one_call_of_its_payer() {
  const auto calls = [](Rig& r) {
    g_calls.clear();
    (void)r.search();
    TEST_ASSERT_TRUE(r.sent() > 0);
    return g_calls;
  };
  const struct { int status; const char* body; const char* want; } answers[] = {
      {200, kOpenAiAnswer, " openai"},
      {200, R"({"output":[]})", " openai"},   // billed, with nothing in it
      {500, R"({"error":{"message":"boom"}})", ""}};   // a refusal costs nothing
  for (const auto& a : answers) {
    Rig own({Who::OpenAI});
    own.answer("", a.status, a.body);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(a.want, calls(own).c_str(), a.body);
  }

  Rig cumulo({Who::Cumulo});
  cumulo.answer("", 200, kOpenAiAnswer);
  TEST_ASSERT_EQUAL_STRING(" cumulo", calls(cumulo).c_str());

  Rig old({Who::Mistral, Who::Zai});
  old.view.setting = 0;
  old.answer("/v1/conversations", 500, R"({"message":"boom"})");
  old.answer("/api/paas/v4/chat/completions", 200,
             R"({"choices":[{"message":{"content":"3 May"}}],"web_search":[{"title":"T","link":"https://x.example"}],"usage":{"prompt_tokens":9}})");
  TEST_ASSERT_EQUAL_STRING(" zai", calls(old).c_str());
}

static void test_the_meter_counts_each_search_at_its_own_price() {
  Rig own({Who::OpenAI});
  own.answer("", 200, kOpenAiAnswer);
  TEST_ASSERT_EQUAL(1, own.search().searches);   // a page that was opened is no search
  TEST_ASSERT_EQUAL_UINT64(10000, meteredSearches("openai"));
  TEST_ASSERT_EQUAL_UINT32(5400, meteredTokens("openai", "gpt-6-luna"));
  Rig ant({Who::Anthropic});
  ant.answer("", 200, kAnthropicAnswer);
  ant.search();
  TEST_ASSERT_EQUAL_UINT64(20000, meteredSearches("anthropic"));
  Rig c({Who::Cumulo});
  c.answer("", 200, kOpenAiAnswer);
  c.search();
  // Over Cumulo the wallet pays 2 credits: with its tokens (600) the call counts 20,000.
  TEST_ASSERT_EQUAL_UINT64(20000 - 600, meteredSearches("cumulo"));
  TEST_ASSERT_EQUAL_UINT32(5400, meteredTokens("cumulo", "openai/gpt-6-luna"));
}

static void test_without_a_number_the_searches_in_the_answer_count() {
  Rig o({Who::OpenAI});
  o.answer("", 200, R"({"output":[{"type":"web_search_call","status":"completed","action":{"type":"search"}},
    {"type":"web_search_call","status":"failed","action":{"type":"search"}},
    {"type":"message","content":[{"type":"output_text","text":"Yes."}]}],"usage":{"input_tokens":10,"output_tokens":2}})");
  TEST_ASSERT_EQUAL(1, o.search().searches);
  Rig a({Who::Anthropic});
  a.answer("", 200, R"({"content":[{"type":"server_tool_use","name":"web_search"},
    {"type":"web_search_tool_result","content":{"type":"web_search_tool_result_error","error_code":"unavailable"}},
    {"type":"server_tool_use","name":"web_search"},{"type":"web_search_tool_result","content":[]},
    {"type":"text","text":"Yes."}],"usage":{"input_tokens":10,"output_tokens":2,"server_tool_use":null}})");
  TEST_ASSERT_EQUAL(1, a.search().searches);
  Rig none({Who::Anthropic});   // the tool was offered and not used
  none.answer("", 200, R"({"content":[{"type":"text","text":"Yes."}],"usage":{"input_tokens":10,"output_tokens":2}})");
  const auto res = none.search();
  TEST_ASSERT_TRUE(res.ok);
  TEST_ASSERT_EQUAL(0, res.searches);
}

static void test_an_answer_without_words_is_one_plain_line_and_no_second_try() {
  Rig r({Who::Cumulo});
  r.answer("", 200, R"({"output":[{"type":"web_search_call","status":"completed","action":{"type":"search"}}],"usage":{"input_tokens":10}})");
  const auto res = r.search();
  TEST_ASSERT_FALSE(res.ok);
  TEST_ASSERT_TRUE(res.billed);
  TEST_ASSERT_TRUE(res.noAnswer);
  TEST_ASSERT_EQUAL(1, (int)r.sent());
  TEST_ASSERT_UINT64_WITHIN(5, 20000, meteredSearches("cumulo"));   // but for its few tokens
}

static void test_a_search_sent_with_no_answer_counts_its_cap() {
  Rig r({Who::OpenAI});
  r.d.http.script.push_back(harness_test::transportCut(60000));
  const auto res = r.search();
  TEST_ASSERT_FALSE(res.ok);
  TEST_ASSERT_TRUE(res.noAnswer);
  TEST_ASSERT_TRUE(res.billed);
  TEST_ASSERT_EQUAL(1, (int)r.sent());
  TEST_ASSERT_EQUAL_UINT64(20000, meteredSearches("openai"));
  // An answer came and could not be used: the searches in it were paid for all the same.
  Exchange broken, half;
  broken.body = R"({"output":[}])";
  half.body = R"({"output":[{"type":"web_se)";
  const struct { const char* what; Exchange answer; } rows[] = {
      {"broken JSON", broken}, {"half of one", half},
      {"its headers cut", harness_test::transportCut(0, "response headers cut short")},
      {"more than the device holds", harness_test::transportCut(0, "response parse failed: NoMemory")}};
  for (const auto& row : rows) {
    g_meter.clear();
    Rig u({Who::OpenAI});
    u.d.http.script.push_back(row.answer);
    const auto got = u.search();
    TEST_ASSERT_FALSE_MESSAGE(got.ok, row.what);
    TEST_ASSERT_TRUE_MESSAGE(got.billed, row.what);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(20000, meteredSearches("openai"), row.what);
  }
  g_meter.clear();
  Rig refused({Who::OpenAI});   // refused: nothing ran
  refused.answer("", 429, R"({"error":{"message":"m","code":"rate_limit_exceeded"}})");
  TEST_ASSERT_FALSE(refused.search().billed);
  TEST_ASSERT_EQUAL_UINT64(0, meteredSearches("openai"));
  // Nothing left the device: nothing counts.
  g_meter.clear();
  Rig n({Who::OpenAI});
  n.d.http.script.push_back(harness_test::transportCut(0, "connect timeout"));
  TEST_ASSERT_FALSE(n.search().billed);
  TEST_ASSERT_EQUAL_UINT64(0, meteredSearches("openai"));
}

// money-1 (ruling 719): Cumulo ended the search at its time, or had too little of it left to ask anybody. Nobody refused
// anything and nothing was charged: every chat reads one plain line, and no other row is asked, as before.
static void test_a_search_that_cumulo_ended_at_its_time_is_a_silence() {
  for (const char* reason : {"provider_timeout", "deadline_too_short"}) {
    g_meter.clear();
    g_calls.clear();
    Rig r({Who::Cumulo});
    const std::string body = std::string(R"({"error":")") + reason + R"(","reason":")" + reason + R"("})";
    for (int i = 0; i < 3; ++i) r.answer("", 504, body);
    const auto res = r.search();
    TEST_ASSERT_FALSE_MESSAGE(res.ok, reason);
    TEST_ASSERT_TRUE_MESSAGE(res.noAnswer, reason);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("the search gave no answer this time", res.err.c_str(), reason);
    TEST_ASSERT_FALSE_MESSAGE(res.billed || res.routeGone, reason);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.sent(), reason);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)g_meter.size(), reason);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", g_calls.c_str(), reason);

    // The tool's own answer has no mark of the owner's account, so a member's chat reads the same words as the owner's.
    agent::websearch::WebSearchToolDeps deps;
    deps.search = [&r](const std::string& q, int n) { return providers::hostedWebSearch(r.pd, q, n); };
    const orch::ToolHandler tool = agent::websearch::webSearchHandler(deps);
    JsonDocument args;
    args["query"] = "trains";
    for (const orch::Role role : {orch::Role::Admin, orch::Role::User}) {
      const orch::ToolResult said = tool(args.as<ArduinoJson::JsonObjectConst>(), orch::principalForRole("1001", role));
      TEST_ASSERT_FALSE_MESSAGE(said.success, reason);
      TEST_ASSERT_EQUAL_STRING_MESSAGE("web search failed: the search gave no answer this time", said.error.c_str(), reason);
      TEST_ASSERT_EQUAL_STRING_MESSAGE("", said.code.c_str(), reason);
    }
  }
  Rig refused({Who::Cumulo});   // a refusal by the account stays one, and stays the owner's to read
  refused.answer("", 402, R"({"error":"insufficient_credits","reason":"insufficient_credits"})");
  const auto res = refused.search();
  TEST_ASSERT_FALSE(res.noAnswer);
  TEST_ASSERT_TRUE(res.err.find("insufficient_credits") != std::string::npos);
}

// ---- the earlier engine and any rig without a table ----

static void test_without_a_view_nothing_of_it_exists() {
  Rig r({Who::OpenAI, Who::Anthropic, Who::Cumulo});
  r.pd.abilityView = nullptr;
  TEST_ASSERT_FALSE(providers::hostedWebSearchAvailable(r.pd));
  TEST_ASSERT_FALSE(r.search().ok);
  TEST_ASSERT_EQUAL(0, (int)r.sent());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_own_openai_key_alone_searches_over_responses);
  RUN_TEST(test_the_digest_is_the_answer_and_its_sources_each_once);
  RUN_TEST(test_an_own_anthropic_key_alone_searches_over_messages);
  RUN_TEST(test_openai_goes_before_anthropic);
  RUN_TEST(test_what_openai_says_before_it_searched_is_not_the_answer);
  RUN_TEST(test_an_answer_cut_at_its_limit_says_so);
  RUN_TEST(test_a_refused_keys_own_words_stay_out);
  RUN_TEST(test_a_cumulo_key_alone_searches_over_the_router_with_its_cap);
  RUN_TEST(test_a_path_that_is_not_there_goes_to_the_second_row);
  RUN_TEST(test_a_refused_model_goes_on_and_a_limit_or_a_fault_does_not);
  RUN_TEST(test_cumulos_last_row_refused_says_the_route_is_gone);
  RUN_TEST(test_no_list_or_no_way_to_cumulo_sends_nothing);
  RUN_TEST(test_mistral_and_openai_keys_search_with_mistral_as_before);
  RUN_TEST(test_a_tavily_key_over_its_budget_moves_to_no_new_bill);
  RUN_TEST(test_the_walk_from_mistral_to_zai_stands);
  RUN_TEST(test_a_chosen_provider_searches_alone);
  RUN_TEST(test_a_parked_key_is_not_asked);
  RUN_TEST(test_a_search_that_was_not_told_or_is_switched_off_sends_nothing);
  RUN_TEST(test_each_billed_search_is_one_call_of_its_payer);
  RUN_TEST(test_the_meter_counts_each_search_at_its_own_price);
  RUN_TEST(test_without_a_number_the_searches_in_the_answer_count);
  RUN_TEST(test_an_answer_without_words_is_one_plain_line_and_no_second_try);
  RUN_TEST(test_a_search_sent_with_no_answer_counts_its_cap);
  RUN_TEST(test_a_search_that_cumulo_ended_at_its_time_is_a_silence);
  RUN_TEST(test_without_a_view_nothing_of_it_exists);
  return UNITY_END();
}
