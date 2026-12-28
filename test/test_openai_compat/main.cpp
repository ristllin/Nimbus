#include <unity.h>

#include <cstring>
#include <string>

#include "nimbus/orch/provider_park.h"
#include "../support/fake_provider_deps.h"
#include "nimbus/harness/plain/helper_files.h"   // HelperStart: engine 2's start
#include "nimbus/harness/providers.h"
#include "nimbus/harness/rate_limit.h"

using namespace harness_test;
using agent::providers::CompatEndpoint;
using agent::providers::CompatWire;
using agent::providers::openaiCompatDispatch;
using agent::providers::openaiCompatPoll;

void setUp() {}
void tearDown() {}

static agent::Directive makeDirective() {
  agent::Directive d;
  d.category = "ops";
  d.instruction = "write a haiku";
  return d;
}

// The request carries no tools, and the helper is told so on both wires (lane E2-CUM1).
static const char kNoWeb[] = "reply with the final result only. You have no web access; say so when the task needs it.";

// OpenAI/Mistral wire: POST <base>/chat/completions, reply at choices[0].message.content.
static void test_openai_wire_hits_chat_completions() {
  FakeProviderDeps rig;
  rig.http.script.push_back({"", "", 200, "{\"choices\":[{\"message\":{\"content\":\"hi-oai\"}}]}"});
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint ep;
  ep.host = "api.z.ai";
  ep.basePath = "/api/paas/v4";
  ep.key = "tok";
  ep.model = "glm-5";
  ep.backendTag = "zai";
  ep.wire = CompatWire::OpenAIChat;
  char jobId[72] = {};
  agent::FabricErr err = openaiCompatDispatch(pd, ep, makeDirective(), jobId);
  TEST_ASSERT_TRUE(err == agent::FabricErr::Ok);
  TEST_ASSERT_TRUE(rig.http.seen.back().path.find("/api/paas/v4/chat/completions") !=
                   std::string::npos);
  TEST_ASSERT_EQUAL_STRING("api.z.ai", rig.http.seen.back().host.c_str());
  TEST_ASSERT_TRUE(rig.http.lastBodyContains(kNoWeb));
  agent::ResultEnvelope envp;
  TEST_ASSERT_TRUE(openaiCompatPoll(pd, "zai", jobId, envp) == agent::FabricErr::Ok);
  TEST_ASSERT_EQUAL_STRING("hi-oai", envp.reply);
}

// The regression guard (CUM-30): a router's ANTHROPIC upstream speaks the Messages
// wire, NOT chat-completions. Sending /chat/completions there 403s on the real
// router (endpoint_not_allowed). This pins the correct path + body + reply parse.
static void test_anthropic_wire_hits_messages_not_chat() {
  FakeProviderDeps rig;
  rig.http.script.push_back({"", "", 200, "{\"content\":[{\"type\":\"text\",\"text\":\"hi-ant\"}]}"});
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint ep;
  ep.host = "app.cumulo-nimbus.ai";
  ep.basePath = "/router/anthropic/v1";
  ep.key = "routerkey";
  ep.model = "claude-haiku-4-5";
  ep.backendTag = "cumulo";
  ep.wire = CompatWire::AnthropicMessages;
  char jobId[72] = {};
  agent::FabricErr err = openaiCompatDispatch(pd, ep, makeDirective(), jobId);
  TEST_ASSERT_TRUE(err == agent::FabricErr::Ok);
  const std::string& path = rig.http.seen.back().path;
  TEST_ASSERT_TRUE(path.find("/router/anthropic/v1/messages") != std::string::npos);
  TEST_ASSERT_TRUE(path.find("/chat/completions") == std::string::npos);   // never this wire
  // Messages wire: system is top-level and max_tokens is required.
  TEST_ASSERT_TRUE(rig.http.lastBodyContains("\"system\""));
  TEST_ASSERT_TRUE(rig.http.lastBodyContains(kNoWeb));
  TEST_ASSERT_TRUE(rig.http.lastBodyContains("\"max_tokens\""));
  agent::ResultEnvelope envp;
  TEST_ASSERT_TRUE(openaiCompatPoll(pd, "cumulo", jobId, envp) == agent::FabricErr::Ok);
  TEST_ASSERT_EQUAL_STRING("hi-ant", envp.reply);   // parsed from content[0].text
}

// Lane E2-SUB1, step 3b. Red before: 1,024 tokens on Claude's wire, and an answer that stopped there passed for a whole report.
static void test_a_helpers_answer_has_room_and_a_cut_one_says_so() {
  struct Case { CompatWire wire; const char *model, *reason, *text; bool noted; };
  const Case cases[] = {
      {CompatWire::AnthropicMessages, "claude-haiku-5-5", "max_tokens", "Half a rep", true},
      {CompatWire::AnthropicMessages, "claude-opus-5-6", "refusal", "Half a rep", true},
      {CompatWire::AnthropicMessages, "claude-haiku-5-5", "end_turn", "Whole.", false},
      {CompatWire::AnthropicMessages, "claude-haiku-5-5", "max_tokens", "", true},
      {CompatWire::OpenAIChat, "gpt-5.6-luna", "length", "Half a rep", true},
      {CompatWire::OpenAIChat, "gpt-5.6-luna", "stop", "Whole.", false},
  };
  for (const Case& c : cases) {
    const bool ant = c.wire == CompatWire::AnthropicMessages;
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", 200,
        ant ? std::string("{\"stop_reason\":\"") + c.reason + "\",\"content\":[{\"type\":\"text\",\"text\":\"" + c.text + "\"}]}"
            : std::string("{\"choices\":[{\"finish_reason\":\"") + c.reason + "\",\"message\":{\"content\":\"" + c.text + "\"}}]}"});
    agent::providers::ProviderDeps pd = rig.contract();
    CompatEndpoint ep;
    ep.host = "app.cumulo-nimbus.ai", ep.basePath = "/router/x/v1", ep.key = "routerkey", ep.model = c.model;
    ep.backendTag = "cumulo", ep.wire = c.wire;
    agent::Directive d = makeDirective();
    const agent::plain::HelperStart start;
    d.files = &start;   // engine 2
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, d, jobId) == agent::FabricErr::Ok);
    ArduinoJson::JsonDocument sent;
    deserializeJson(sent, rig.http.seen.back().body);
    if (ant) TEST_ASSERT_TRUE_MESSAGE(sent["max_tokens"].as<int>() >= 4000, rig.http.seen.back().body.c_str());
    else TEST_ASSERT_TRUE(sent["max_tokens"].isNull());
    agent::ResultEnvelope env;
    TEST_ASSERT_TRUE(openaiCompatPoll(pd, "cumulo", jobId, env) == agent::FabricErr::Ok);
    const std::string stopped = std::string("the agent stopped before it finished (") + c.reason + ")";
    if (!c.text[0]) {   // nothing was written: a failure with its reason, never an empty report
      TEST_ASSERT_TRUE(env.state == agent::JobState::Error);
      TEST_ASSERT_EQUAL_STRING(stopped.c_str(), env.error);
      continue;
    }
    TEST_ASSERT_TRUE(env.state == agent::JobState::Done);
    TEST_ASSERT_EQUAL_STRING((c.text + (c.noted ? "\n[" + stopped + ": this is its partial answer]" : std::string())).c_str(), env.reply);
  }
}

// A cut answer over the 16 KB of a report keeps its note: the text gives way.
static void test_a_long_cut_answer_keeps_its_note() {
  FakeProviderDeps rig;
  rig.http.script.push_back({"", "", 200, "{\"choices\":[{\"finish_reason\":\"length\",\"message\":{\"content\":\"" +
                                              std::string(40000, 'w') + "\"}}]}"});
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint ep;
  ep.host = "api.z.ai", ep.basePath = "/api/paas/v4", ep.key = "k", ep.model = "glm-5.3", ep.backendTag = "zai";
  agent::Directive d = makeDirective();
  const agent::plain::HelperStart start;
  d.files = &start;
  char jobId[72] = {};
  TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, d, jobId) == agent::FabricErr::Ok);
  static agent::ResultEnvelope env;
  TEST_ASSERT_TRUE(openaiCompatPoll(pd, "zai", jobId, env) == agent::FabricErr::Ok);
  const std::string got = env.reply, note = "\n[the agent stopped before it finished (length): this is its partial answer]";
  TEST_ASSERT_TRUE(got.size() > 15000 && got.compare(got.size() - note.size(), note.size(), note) == 0);
}

// A sub-agent over the router reads the reason like every other seam: the clamp resends
// once capped, a refused model is not a rejected key, only a park reason parks. Its deps
// carry no router override: the path is what says it is the router.
static void test_a_router_sub_reads_the_reason() {
  auto routerEp = [] {
    CompatEndpoint ep;
    ep.host = "app.test"; ep.basePath = "/router/openai/v1"; ep.key = "x"; ep.model = "m1";
    ep.backendTag = "cumulo";
    return ep;
  };
  namespace orch = nimbus::orch;
  auto closed = [] {
    orch::ParkEntry e[orch::ProviderPark::kMaxProviders];
    const size_t n = orch::providerPark().snapshot(e, orch::ProviderPark::kMaxProviders, 1000);
    for (size_t i = 0; i < n; i++)
      if (std::string(e[i].provider) == "cumulo" && e[i].kind != orch::ParkKind::None) return true;
    return false;
  };
  orch::providerPark().clear();
  {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", 402,
        "{\"error\":\"insufficient_credits_for_call\",\"reason\":\"insufficient_credits_for_call\","
        "\"maxAffordableOutputTokens\":700,\"charged\":false}"});
    rig.http.script.push_back({"", "", 200, "{\"choices\":[{\"message\":{\"content\":\"hi\"}}]}"});
    agent::providers::ProviderDeps pd = rig.contract();
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, routerEp(), makeDirective(), jobId) == agent::FabricErr::Ok);
    TEST_ASSERT_EQUAL_UINT(2, rig.http.seen.size());
    TEST_ASSERT_TRUE(rig.http.seen[1].body.find("\"max_completion_tokens\":700") != std::string::npos ||
                     rig.http.seen[1].body.find("\"max_tokens\":700") != std::string::npos);
    TEST_ASSERT_FALSE(closed());
  }
  {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", 403, "{\"error\":\"model_not_priced\",\"reason\":\"model_not_priced\"}"});
    agent::providers::ProviderDeps pd = rig.contract();
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, routerEp(), makeDirective(), jobId) == agent::FabricErr::RemoteFail);
    TEST_ASSERT_FALSE(closed());
  }
  {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", 401, "{\"error\":\"invalid_router_key\",\"reason\":\"invalid_router_key\"}"});
    agent::providers::ProviderDeps pd = rig.contract();
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, routerEp(), makeDirective(), jobId) == agent::FabricErr::Auth);
    TEST_ASSERT_TRUE(closed());
  }
  orch::providerPark().clear();
}

// Auth + error mapping: a 401 maps to FabricErr::Auth; a bad model to BadRequest.
static void test_error_mapping() {
  {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", 401, "{\"error\":{\"message\":\"bad key\"}}"});
    agent::providers::ProviderDeps pd = rig.contract();
    CompatEndpoint ep;
    ep.host = "api.z.ai"; ep.basePath = "/api/paas/v4"; ep.key = "x"; ep.model = "glm-5";
    ep.backendTag = "zai";
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, makeDirective(), jobId) == agent::FabricErr::Auth);
  }
  {
    FakeProviderDeps rig;
    agent::providers::ProviderDeps pd = rig.contract();
    CompatEndpoint ep;
    ep.host = "api.z.ai"; ep.basePath = "/api/paas/v4"; ep.key = "x"; ep.model = "";  // no model
    ep.backendTag = "zai";
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, makeDirective(), jobId) ==
                     agent::FabricErr::BadRequest);
  }
}

// CUM-465: a 429 (Z.ai, the Cumulo router) is RateLimited, not a generic remote
// failure, and hands back the window its text names - so the spawn refusal says
// the provider is limiting requests instead of a bare "Couldn't start".
static void test_429_names_the_window() {
  struct Case { const char* body; agent::RateLimit want; };
  const Case cases[] = {
      {"{\"error\":{\"message\":\"Rate limit reached on requests per day (RPD)\"}}",
       agent::RateLimit::Daily},
      {"{\"error\":{\"code\":\"1302\",\"message\":\"High concurrency usage of this API\"}}",
       agent::RateLimit::Unknown},
  };
  for (const Case& k : cases) {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "/chat/completions", 429, k.body});
    agent::providers::ProviderDeps pd = rig.contract();
    CompatEndpoint ep;
    ep.host = "api.z.ai"; ep.basePath = "/api/paas/v4"; ep.key = "x"; ep.model = "glm-5";
    ep.backendTag = "zai";
    agent::RateLimit window = agent::RateLimit::kCount;   // sentinel: never written
    agent::Directive d = makeDirective();
    d.rateLimit = &window;
    char jobId[72] = {};
    TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, d, jobId) == agent::FabricErr::RateLimited);
    TEST_ASSERT_EQUAL_MESSAGE((int)k.want, (int)window, k.body);
  }
}

// CUM-544: a Z.ai sub-agent (direct, or the router's zai upstream) carries the
// same bounded reasoning effort as the Z.ai head - the effort the adapters set from
// reasoningEffortFor(). Other endpoints send no field.
static void test_cum544_zai_sub_carries_low_effort() {
  FakeProviderDeps rig;
  rig.http.script.push_back({"", "", 200, "{\"choices\":[{\"message\":{\"content\":\"ok\"}}]}"});
  rig.http.script.push_back({"", "", 200, "{\"choices\":[{\"message\":{\"content\":\"ok\"}}]}"});
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint ep;
  ep.host = "api.z.ai";
  ep.basePath = "/api/paas/v4";
  ep.model = "glm-5.3";
  ep.backendTag = "zai";
  ep.reasoningEffort = agent::providers::reasoningEffortFor("zai");
  char jobId[72] = {};
  TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ep, makeDirective(), jobId) == agent::FabricErr::Ok);
  TEST_ASSERT_TRUE(rig.http.seen[0].body.find("\"reasoning_effort\":\"low\"") != std::string::npos);

  CompatEndpoint oai;   // a router openai upstream: no field
  oai.host = "app.cumulo-nimbus.ai";
  oai.basePath = "/router/openai/v1";
  oai.model = "gpt-5.6";
  oai.backendTag = "cumulo";
  oai.reasoningEffort = agent::providers::reasoningEffortFor("openai");
  TEST_ASSERT_TRUE(openaiCompatDispatch(pd, oai, makeDirective(), jobId) == agent::FabricErr::Ok);
  TEST_ASSERT_TRUE(rig.http.seen[1].body.find("reasoning_effort") == std::string::npos);
}

// One compat dispatch whose transport fails after `takesMs` on the rig clock, at
// the endpoint `base` names; `deadline` is the read deadline it must have judged.
static agent::FabricErr dispatchFailingAfter(uint32_t takesMs, CompatWire wire,
                                             const char* backendTag, const char* base,
                                             uint32_t deadline, const char* err = "no response") {
  FakeProviderDeps rig;
  rig.http.script.push_back(harness_test::transportCut(takesMs, err));
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint ep;
  ep.host = "api.example"; ep.basePath = base; ep.key = "x"; ep.model = "m1";
  ep.backendTag = backendTag;
  ep.wire = wire;
  char jobId[72] = {};
  const agent::FabricErr e = openaiCompatDispatch(pd, ep, makeDirective(), jobId);
  TEST_ASSERT_EQUAL_UINT32(deadline, rig.http.seen.back().timeoutMs);   // the deadline judged
  return e;
}

// CUM-538 gate: a Z.ai or Cumulo sub runs INSIDE its one POST (50 s on Z.ai, under
// its gateway cut; 120 s on every other upstream). Once the request went out and no
// answer came back ("no response": the deadline, or the connection dropped
// mid-wait), or a failure took at least nine tenths of the deadline, the run most
// likely started: Timeout, which tells the head not to spawn the paid work again. A
// request that never fully left ("head write failed") or a fast failure ("connect
// failed") never delivered the work: Network ("did not start"). The fake clock moves
// 10 ms per read, so elapsed = takesMs + 10. Every backend, upstream and wire.
static void test_cum538_a_sub_that_outruns_its_post_is_a_timeout() {
  const agent::FabricErr kT = agent::FabricErr::Timeout, kN = agent::FabricErr::Network;
  struct Ep { const char* tag; const char* base; uint32_t deadline; };
  const Ep eps[] = {{"zai", "/api/paas/v4", 50000},
                    {"cumulo", "/router/zai", 50000},
                    {"cumulo", "/router/openai/v1", 120000},
                    {"cumulo", "/router/anthropic/v1", 120000}};
  for (const Ep& e : eps) {
    const uint32_t D = e.deadline, edge = D / 10 * 9 - 10;   // elapsed == 9/10 D
    for (CompatWire w : {CompatWire::OpenAIChat, CompatWire::AnthropicMessages}) {
      TEST_ASSERT_EQUAL_MESSAGE((int)kT, (int)dispatchFailingAfter(D - 1000, w, e.tag, e.base, D), e.base);
      TEST_ASSERT_EQUAL_MESSAGE((int)kT, (int)dispatchFailingAfter(1000, w, e.tag, e.base, D), e.base);  // sent, then dropped
      TEST_ASSERT_EQUAL_MESSAGE((int)kT, (int)dispatchFailingAfter(edge, w, e.tag, e.base, D, "connect failed"), e.base);
      TEST_ASSERT_EQUAL_MESSAGE((int)kN, (int)dispatchFailingAfter(edge - 10, w, e.tag, e.base, D, "connect failed"), e.base);
      TEST_ASSERT_EQUAL_MESSAGE((int)kN, (int)dispatchFailingAfter(1000, w, e.tag, e.base, D, "connect failed"), e.base);
      TEST_ASSERT_EQUAL_MESSAGE((int)kN, (int)dispatchFailingAfter(D - 1000, w, e.tag, e.base, D, "head write failed"), e.base);
    }
  }
}

// The deadline rule, by endpoint: only a Z.ai endpoint keeps the Z.ai budget; a
// router path that merely starts with "zai" is not one.
static void test_compat_sub_deadline_by_endpoint() {
  CompatEndpoint ep;
  ep.backendTag = "zai"; ep.basePath = "/api/paas/v4";
  TEST_ASSERT_EQUAL_UINT32(agent::providers::kZaiHeadTimeoutMs, agent::providers::compatSubDeadlineMs(ep));
  ep.backendTag = "cumulo";
  for (const char* b : {"/router/zai", "/router/zai/v1"}) {
    ep.basePath = b;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(agent::providers::kZaiHeadTimeoutMs, agent::providers::compatSubDeadlineMs(ep), b);
  }
  for (const char* b : {"/router/openai/v1", "/router/anthropic/v1", "/router/mistral/v1", "/router/zaix"}) {
    ep.basePath = b;
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(120000u, agent::providers::compatSubDeadlineMs(ep), b);
  }
}

// A reasoning model's chunk-list content: the router's mistral upstream answers
// mistral-large-4-0 with [{"type":"thinking",...},{"type":"text",...}] (bench, 13 Oct
// 2026), and a Messages reply can lead with a thinking block. Both read as the
// answer, never as an unreadable result (FabricErr::ParseFail) for a helper that ran.
static void test_chunk_list_content_reads_as_the_answer() {
  FakeProviderDeps rig;
  rig.http.script.push_back({"", "", 200,
      "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"tool_calls\":null,\"content\":["
      "{\"type\":\"thinking\",\"thinking\":[{\"type\":\"text\",\"text\":\"count words\"}]},"
      "{\"type\":\"text\",\"text\":\"The Duty raises standards.\"}]}}]}"});
  rig.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"plan\"},"
      "{\"type\":\"text\",\"text\":\"hi-ant\"}]}"});
  agent::providers::ProviderDeps pd = rig.contract();
  CompatEndpoint mis;
  mis.host = "app.cumulo-nimbus.ai";
  mis.basePath = "/router/mistral/v1";
  mis.key = "routerkey";
  mis.model = "mistral-large-4-0";
  mis.backendTag = "cumulo";
  char jobId[72] = {};
  TEST_ASSERT_TRUE(openaiCompatDispatch(pd, mis, makeDirective(), jobId) == agent::FabricErr::Ok);
  agent::ResultEnvelope env;
  TEST_ASSERT_TRUE(openaiCompatPoll(pd, "cumulo", jobId, env) == agent::FabricErr::Ok);
  TEST_ASSERT_EQUAL_STRING("The Duty raises standards.", env.reply);

  CompatEndpoint ant = mis;
  ant.basePath = "/router/anthropic/v1";
  ant.model = "claude-sonnet-5";
  ant.wire = CompatWire::AnthropicMessages;
  char jobId2[72] = {};
  TEST_ASSERT_TRUE(openaiCompatDispatch(pd, ant, makeDirective(), jobId2) == agent::FabricErr::Ok);
  agent::ResultEnvelope env2;
  TEST_ASSERT_TRUE(openaiCompatPoll(pd, "cumulo", jobId2, env2) == agent::FabricErr::Ok);
  TEST_ASSERT_EQUAL_STRING("hi-ant", env2.reply);
}

// A compat sub (the hosted Z.ai and router subs) agrees with Mistral's and custom's: a billed
// 200 with nothing in it, or a gateway that lost the upstream, may have run.
static void test_compat_sub_errors_say_whether_it_may_have_run() {
  const struct { int status; const char* body; agent::FabricErr want; } cases[] = {
      {200, "{\"choices\":[{\"message\":{\"content\":\"\"}}],\"usage\":{\"prompt_tokens\":9}}", agent::FabricErr::ParseFail},
      {502, "{\"error\":{\"message\":\"bad gateway\"}}", agent::FabricErr::Timeout},
      {504, "{\"error\":{\"message\":\"gateway timeout\"}}", agent::FabricErr::Timeout},
      {500, "{\"error\":{\"message\":\"boom\"}}", agent::FabricErr::RemoteFail},
      {503, "{\"error\":{\"message\":\"overloaded\"}}", agent::FabricErr::RemoteFail},
      {400, "{\"error\":{\"message\":\"bad\"}}", agent::FabricErr::RemoteFail},
  };
  for (const auto& k : cases) {
    FakeProviderDeps rig;
    rig.http.script.push_back({"", "", k.status, k.body});
    agent::providers::ProviderDeps pd = rig.contract();
    CompatEndpoint ep;
    ep.host = "api.z.ai";
    ep.basePath = "/api/paas/v4";
    ep.key = "tok";
    ep.model = "glm-5.3";
    ep.backendTag = "zai";
    ep.wire = CompatWire::OpenAIChat;
    char jobId[72] = {};
    TEST_ASSERT_EQUAL_MESSAGE((int)k.want, (int)openaiCompatDispatch(pd, ep, makeDirective(), jobId),
                              std::to_string(k.status).c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_openai_wire_hits_chat_completions);
  RUN_TEST(test_anthropic_wire_hits_messages_not_chat);
  RUN_TEST(test_a_helpers_answer_has_room_and_a_cut_one_says_so);
  RUN_TEST(test_a_long_cut_answer_keeps_its_note);
  RUN_TEST(test_chunk_list_content_reads_as_the_answer);
  RUN_TEST(test_a_router_sub_reads_the_reason);
  RUN_TEST(test_error_mapping);
  RUN_TEST(test_429_names_the_window);
  RUN_TEST(test_cum544_zai_sub_carries_low_effort);
  RUN_TEST(test_cum538_a_sub_that_outruns_its_post_is_a_timeout);
  RUN_TEST(test_compat_sub_deadline_by_endpoint);
  RUN_TEST(test_compat_sub_errors_say_whether_it_may_have_run);
  UNITY_END();
  return 0;
}
