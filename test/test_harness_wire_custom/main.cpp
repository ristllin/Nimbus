#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "../support/fake_platform.h"
#include "../support/fake_provider_deps.h"
#include "nimbus/harness/output_caps.h"
#include "nimbus/harness/prompt_layout.h"
#include "../../lib/harness/src/providers/wire.h"   // wire::lastRound - the load a round carried
#include "nimbus/harness/plain/helper_files.h"   // HelperStart: engine 2's start
#include "nimbus/harness/providers.h"
#include "nimbus/harness/rate_limit.h"
#include "nimbus/orch/compact.h"          // ORCH_COMPACT_PROMPT: the fold's prose path
#include "nimbus/orch/head_loop.h"
#include "nimbus/orch/provider_slots.h"   // CUM-544: the effort rule over every slot

// Stage H wire suite - the custom/proxy provider: base-URL parsing (http/https,
// port), the keyless-on-http rule (R_CUST_keyless), the per-convention
// sub-session wire (openai chat-completions vs anthropic messages), and the NEW
// head-custom single-shot structured turn (response_format json_schema with a
// schema-less 400 fallback) that makes a fully keyless LAN orchestrator
// possible (tests/hil/test_l12).

using harness_test::FakeProviderDeps;
using harness_test::LogCapture;
using harness_test::bodyHas;
using harness_test::headerOf;
namespace providers = agent::providers;
namespace orch = nimbus::orch;

void setUp() { LogCapture::install(); }
void tearDown() { agent::hlog::setSink(nullptr); }

static std::string chatBody(const char* content) {
  return std::string("{\"choices\":[{\"message\":{\"content\":\"") + content +
         "\"}}],\"usage\":{\"prompt_tokens\":42,\"completion_tokens\":7}}";
}

// ---- sub-session ------------------------------------------------------------

// R_CUST_keyless: an http:// base NEVER sends the key - even when one is set -
// and parses host:port from the base URL.
static void test_keyless_on_http() {
  FakeProviderDeps d;
  d.custBase = "http://192.168.1.5:11434/v1";
  d.custKey = "sk-secret-never-on-http";
  d.http.script.push_back({"192.168.1.5", "/v1/chat/completions", 200, chatBody("hi")});
  auto pd = d.contract();
  agent::Directive dir; dir.instruction = "say hi"; dir.category = "ops";
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::customDispatch(pd, dir, jobId));
  const agent::HttpRequest& r = d.http.seen[0];
  TEST_ASSERT_FALSE(r.tls);
  TEST_ASSERT_EQUAL(11434, (int)r.port);
  TEST_ASSERT_EQUAL_STRING("192.168.1.5", r.host.c_str());
  TEST_ASSERT_EQUAL_STRING("", headerOf(r, "Authorization").c_str());
  TEST_ASSERT_EQUAL_STRING("", headerOf(r, "x-api-key").c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("NOT sending key in cleartext"));
  TEST_ASSERT_EQUAL_STRING("custom:", std::string(jobId).substr(0, 7).c_str());
}

static void test_https_sends_bearer() {
  FakeProviderDeps d;
  d.custBase = "https://proxy.example.com";
  d.custKey = "sk-proxy";
  d.http.script.push_back({"proxy.example.com", "/v1/chat/completions", 200, chatBody("ok")});
  auto pd = d.contract();
  agent::Directive dir; dir.instruction = "x";
  char jobId[72];
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::customDispatch(pd, dir, jobId));
  const agent::HttpRequest& r = d.http.seen[0];
  TEST_ASSERT_TRUE(r.tls);
  TEST_ASSERT_EQUAL(443, (int)r.port);
  TEST_ASSERT_EQUAL_STRING("Bearer sk-proxy", headerOf(r, "Authorization").c_str());
}

static void test_anthropic_convention_wire() {
  FakeProviderDeps d;
  d.custBase = "https://claude-proxy.local";
  d.custKey = "sk-ant-proxy";
  d.custConv = "anthropic";
  d.http.script.push_back({"claude-proxy.local", "/v1/messages", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"the answer\"}]}"});
  auto pd = d.contract();
  agent::Directive dir; dir.instruction = "solve it";
  char jobId[72];
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::customDispatch(pd, dir, jobId));
  const agent::HttpRequest& r = d.http.seen[0];
  TEST_ASSERT_EQUAL_STRING("sk-ant-proxy", headerOf(r, "x-api-key").c_str());
  TEST_ASSERT_EQUAL_STRING("2023-06-01", headerOf(r, "anthropic-version").c_str());
  TEST_ASSERT_EQUAL_STRING("", headerOf(r, "Authorization").c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"max_tokens\":1024"));
  // poll serves the cached anthropic-parsed reply as Done, once.
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customPoll(pd, jobId, env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL_STRING("the answer", env.reply);
  TEST_ASSERT_EQUAL((int)agent::FabricErr::NotFound, (int)providers::customPoll(pd, jobId, env));
}

// Lane E2-SUB1, step 3b: the same on an own endpoint that speaks Claude's format, and one that speaks the chat format.
static void test_a_helpers_answer_has_room_and_a_cut_one_says_so() {
  for (const bool ant : {true, false}) {
    FakeProviderDeps d;
    d.custBase = "https://claude-proxy.local", d.custKey = "sk-ant-proxy", d.custConv = ant ? "anthropic" : "openai";
    d.http.script.push_back({"", "", 200,
        ant ? "{\"stop_reason\":\"max_tokens\",\"content\":[{\"type\":\"text\",\"text\":\"half\"}]}"
            : "{\"choices\":[{\"finish_reason\":\"length\",\"message\":{\"content\":\"half\"}}]}"});
    auto pd = d.contract();
    const agent::plain::HelperStart start;
    agent::Directive dir; dir.instruction = "solve it"; dir.files = &start; dir.model = "claude-haiku-5-5";
    char jobId[72];
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customDispatch(pd, dir, jobId));
    TEST_ASSERT_FALSE(bodyHas(d, 0, "\"max_tokens\":1024"));
    TEST_ASSERT_EQUAL(ant, bodyHas(d, 0, "\"max_tokens\":"));
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customPoll(pd, jobId, env));
    TEST_ASSERT_EQUAL_STRING((std::string("half\n[the agent stopped before it finished (") + (ant ? "max_tokens" : "length") +
                              "): this is its partial answer]").c_str(), env.reply);
  }
}

// CUM-557: a custom-endpoint helper on a reasoning model: an openai-convention
// chunk list (thinking, then text) and an anthropic-convention reply that opens with
// a thinking block both read as the answer, never as an unreadable result.
static void test_sub_chunk_list_content_reads() {
  {
    FakeProviderDeps d;
    d.custBase = "http://192.168.1.5:11434";
    d.http.script.push_back({"192.168.1.5", "/v1/chat/completions", 200,
        "{\"choices\":[{\"message\":{\"content\":["
        "{\"type\":\"thinking\",\"thinking\":[{\"type\":\"text\",\"text\":\"plan\"}]},"
        "{\"type\":\"text\",\"text\":\"chunk answer\"}]}}]}"});
    auto pd = d.contract();
    agent::Directive dir; dir.instruction = "solve it";
    char jobId[72];
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customDispatch(pd, dir, jobId));
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customPoll(pd, jobId, env));
    TEST_ASSERT_EQUAL_STRING("chunk answer", env.reply);
  }
  {
    FakeProviderDeps d;
    d.custBase = "https://claude-proxy.local";
    d.custConv = "anthropic";
    d.http.script.push_back({"claude-proxy.local", "/v1/messages", 200,
        "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"plan\"},"
        "{\"type\":\"text\",\"text\":\"the answer\"}]}"});
    auto pd = d.contract();
    agent::Directive dir; dir.instruction = "solve it";
    char jobId[72];
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customDispatch(pd, dir, jobId));
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customPoll(pd, jobId, env));
    TEST_ASSERT_EQUAL_STRING("the answer", env.reply);
  }
}

static void test_sub_error_mapping() {
  agent::Directive dir; dir.instruction = "x";
  char jobId[72];
  {  // no base configured
    FakeProviderDeps d;
    auto pd = d.contract();
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Auth,
                      (int)providers::customDispatch(pd, dir, jobId));
    TEST_ASSERT_EQUAL(0, (int)d.http.seen.size());
  }
  {  // remote 401 still maps to Auth (a required-but-missing key fails honestly)
    FakeProviderDeps d; d.custBase = "https://p.example";
    d.http.script.push_back({"", "", 401, "{}"});
    auto pd = d.contract();
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Auth,
                      (int)providers::customDispatch(pd, dir, jobId));
  }
  {  // 200 with empty content = ParseFail (never a raw-JSON leak)
    FakeProviderDeps d; d.custBase = "https://p.example";
    d.http.script.push_back({"", "", 200, "{\"choices\":[]}"});
    auto pd = d.contract();
    TEST_ASSERT_EQUAL((int)agent::FabricErr::ParseFail,
                      (int)providers::customDispatch(pd, dir, jobId));
  }
  {  // transport fail
    FakeProviderDeps d; d.custBase = "https://p.example";
    d.http.script.push_back({"", "", 0, ""});
    auto pd = d.contract();
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Network,
                      (int)providers::customDispatch(pd, dir, jobId));
  }
  // CUM-538 gate: the sub runs INSIDE the 30 s POST, so once the request went out
  // and no answer came back, or a failure took about the whole deadline, the run most
  // likely started (Timeout: the head must not spawn it again); a request that never
  // fully left, or a fast failure, never sent the work. The fake clock moves 10 ms
  // per read, so elapsed = takesMs + 10.
  struct Cut { uint32_t takesMs; const char* err; const char* conv; agent::FabricErr want; };
  const agent::FabricErr kT = agent::FabricErr::Timeout, kN = agent::FabricErr::Network;
  const Cut cuts[] = {
      {29000, "no response", "openai", kT},    {1000, "no response", "openai", kT},
      {26990, "connect failed", "openai", kT}, {26980, "connect failed", "openai", kN},
      {1000, "connect failed", "openai", kN},  {29000, "body truncated", "openai", kN},
      {29000, "no response", "anthropic", kT}, {1000, "connect failed", "anthropic", kN},
  };
  for (const Cut& c : cuts) {
    FakeProviderDeps d; d.custBase = "https://p.example"; d.custConv = c.conv;
    d.http.script.push_back(harness_test::transportCut(c.takesMs, c.err));
    auto pd = d.contract();
    TEST_ASSERT_EQUAL_MESSAGE((int)c.want, (int)providers::customDispatch(pd, dir, jobId), c.err);
    TEST_ASSERT_EQUAL_UINT32(30000u, d.http.seen.back().timeoutMs);
  }
  {  // CUM-465: a 429 is RateLimited and hands back the window its text names
    FakeProviderDeps d; d.custBase = "https://p.example";
    d.http.script.push_back({"", "", 429,
        "{\"error\":{\"message\":\"Rate limit reached on requests per day (RPD)\"}}"});
    auto pd = d.contract();
    agent::RateLimit window = agent::RateLimit::kCount;   // sentinel: never written
    agent::Directive rl = dir; rl.rateLimit = &window;
    TEST_ASSERT_EQUAL((int)agent::FabricErr::RateLimited,
                      (int)providers::customDispatch(pd, rl, jobId));
    TEST_ASSERT_EQUAL((int)agent::RateLimit::Daily, (int)window);
  }
  {  // ...and on the anthropic convention, from its error text
    FakeProviderDeps d; d.custBase = "https://p.example"; d.custConv = "anthropic";
    d.http.script.push_back({"", "/v1/messages", 429,
        "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"This "
        "request would exceed the rate limit of 50 requests per minute.\"}}"});
    auto pd = d.contract();
    agent::RateLimit window = agent::RateLimit::kCount;
    agent::Directive rl = dir; rl.rateLimit = &window;
    TEST_ASSERT_EQUAL((int)agent::FabricErr::RateLimited,
                      (int)providers::customDispatch(pd, rl, jobId));
    TEST_ASSERT_EQUAL((int)agent::RateLimit::PerMinute, (int)window);
  }
}

// ---- head-custom (NEW) ------------------------------------------------------

static void test_head_single_shot_shape_and_parse() {
  FakeProviderDeps d;
  d.custBase = "http://10.0.0.2:11434";
  d.http.script.push_back({"10.0.0.2", "/v1/chat/completions", 200,
      chatBody("{\\\"reply\\\":\\\"hello there\\\",\\\"memory\\\":\\\"\\\"}")});
  auto pd = d.contract();
  std::string conv, out, err;
  orch::TokenUsage u;
  bool ok = providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, nullptr, &u);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  // chat-completions dialect: system carries the instructions verbatim, the
  // user message the inputs; the model comes from customModel.
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"model\":\"mock-model\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"role\":\"system\",\"content\":\"SYS\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"role\":\"user\",\"content\":\"USER\""));
  // Structured output via response_format json_schema (strict) carrying the
  // canonical orch schema (descriptions intact - enforcement is server-side
  // when the backend supports it).
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"response_format\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"type\":\"json_schema\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"strict\":true"));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "Text to send the owner now"));
  // v1: NO tools on the head-custom wire.
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"tools\""));
  // Keyless http:// - no auth header.
  TEST_ASSERT_EQUAL_STRING("", headerOf(d.http.seen[0], "Authorization").c_str());
  // Stateless marker + parsed turn + usage.
  TEST_ASSERT_EQUAL_STRING("chat", conv.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"hello there\",\"memory\":\"\"}", out.c_str());
  TEST_ASSERT_EQUAL(42, (int)u.promptTokens);
  TEST_ASSERT_EQUAL(7, (int)u.completionTokens);
}

// CUM-557: the custom (and Z.ai / router compat) head parses the joined text as the
// orch_turn JSON. A reasoning model's chunk list (thinking, then the JSON as text)
// reads as exactly that JSON, never "no message content".
static void test_head_chunk_list_content_is_the_turn_json() {
  FakeProviderDeps d;
  d.custBase = "http://10.0.0.2:11434";
  d.http.script.push_back({"10.0.0.2", "/v1/chat/completions", 200,
      "{\"choices\":[{\"message\":{\"content\":["
      "{\"type\":\"thinking\",\"thinking\":[{\"type\":\"text\",\"text\":\"draft\"}]},"
      "{\"type\":\"text\",\"text\":\"{\\\"reply\\\":\\\"hello there\\\"}\"}]}}],"
      "\"usage\":{\"prompt_tokens\":42,\"completion_tokens\":7}}"});
  auto pd = d.contract();
  std::string conv, out, err;
  bool ok = providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, nullptr, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"hello there\"}", out.c_str());
}

// CUM-242: the Cumulo/Z.ai heads reuse orchTurnCustom over a fixed base + a
// customPathPrefix that REPLACES the default "/v1". Lock the exact wire path for
// both: Cumulo keeps a /v1 under its router sub-path, Z.ai has none. The scripted
// exchange fails the turn (transport error) if the path does not match, so ok=true
// IS the path assertion.
static void test_head_cumulo_path_prefix() {
  FakeProviderDeps d;
  d.custBase = "https://app.cumulo-nimbus.ai";
  d.custPathPrefix = "/router/openai/v1";
  d.custKey = "cumulo_sk_x";
  harness_test::Exchange e; e.expectHost = "app.cumulo-nimbus.ai";
  e.expectPathContains = "/router/openai/v1/chat/completions";
  e.status = 200; e.body = chatBody("{\\\"reply\\\":\\\"ok\\\",\\\"memory\\\":\\\"\\\"}");
  d.http.script.push_back(e);
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(
      providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr), err.c_str());
}

static void test_head_zai_path_prefix_drops_v1() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";   // no /v1 - the prefix replaces it
  d.custKey = "zai_x";
  harness_test::Exchange e; e.expectHost = "api.z.ai";
  e.expectPathContains = "/api/paas/v4/chat/completions";   // NOT /api/paas/v4/v1/...
  e.status = 200; e.body = chatBody("{\\\"reply\\\":\\\"ok\\\",\\\"memory\\\":\\\"\\\"}");
  d.http.script.push_back(e);
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(
      providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr), err.c_str());
}

// Tools are IGNORED on head-custom v1 - a HeadTools bundle must not change the
// wire (no tool advertisement, single request).
static void test_head_ignores_tools_v1() {
  FakeProviderDeps d;
  d.custBase = "http://10.0.0.2:11434";
  d.http.script.push_back({"", "", 200, chatBody("{\\\"reply\\\":\\\"ok\\\"}")});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  bool ok = providers::orchTurnCustom(pd, conv, "S", "U", out, err, &rig.ht, nullptr);
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"tools\""));
  TEST_ASSERT_EQUAL(0, (int)rig.dispatched.size());
}

// A schema-incapable backend 400s the response_format - retry ONCE schema-less
// with the JSON-only nudge appended to the system message.
static void test_head_schema_400_fallback() {
  FakeProviderDeps d;
  d.custBase = "http://10.0.0.2:11434";
  d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"response_format unsupported\"}}"});
  d.http.script.push_back({"", "", 200, chatBody("{\\\"reply\\\":\\\"ok\\\"}")});
  auto pd = d.contract();
  std::string conv, out, err;
  bool ok = providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, nullptr, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "response_format"));
  TEST_ASSERT_FALSE(bodyHas(d, 1, "response_format"));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "Respond with ONLY the JSON object"));
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"ok\"}", out.c_str());
}

static void test_head_guards_and_errors() {
  {  // no base
    FakeProviderDeps d;
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("no custom endpoint", err.c_str());
  }
  {  // anthropic convention refused BEFORE any wire traffic (fails over cleanly)
    FakeProviderDeps d;
    d.custBase = "https://claude-proxy.local";
    d.custConv = "anthropic";
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("head-custom supports openai/mistral chat-completions only",
                             err.c_str());
    TEST_ASSERT_EQUAL(0, (int)d.http.seen.size());
  }
  {  // a persistent 400 (both attempts) surfaces the provider message
    FakeProviderDeps d;
    d.custBase = "http://10.0.0.2:11434";
    d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"nope\"}}"});
    d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"still nope\"}}"});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("chat HTTP 400: still nope", err.c_str());
  }
  {  // 500
    FakeProviderDeps d;
    d.custBase = "http://10.0.0.2:11434";
    d.http.script.push_back({"", "", 500, "{}"});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("chat HTTP 500", err.c_str());
  }
  {  // transport fail
    FakeProviderDeps d;
    d.custBase = "http://10.0.0.2:11434";
    d.http.script.push_back({"", "", 0, ""});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("network", err.c_str());
  }
  {  // 200 with no content
    FakeProviderDeps d;
    d.custBase = "http://10.0.0.2:11434";
    d.http.script.push_back({"", "", 200, "{\"choices\":[]}"});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("no message content", err.c_str());
  }
}

// The Mistral-style error envelope ({"message": ...}) is surfaced too.
static void test_head_mistral_error_envelope() {
  FakeProviderDeps d;
  d.custBase = "https://mistral-proxy.local";
  d.custConv = "mistral";
  d.http.script.push_back({"", "", 422, "{\"message\":\"bad thing\"}"});
  d.http.script.push_back({"", "", 422, "{\"message\":\"bad thing\"}"});
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL_STRING("chat HTTP 422: bad thing", err.c_str());
}

// CUM-495: a head request may take the head budget (120 s, the OpenAI /
// Anthropic ceiling) - GLM-5.3 measured 37-50 s on the device prompt, so the old
// 30 s killed every slow-but-working Z.ai turn. Sub-agent dispatch keeps 30 s.
static void test_head_timeout_is_the_head_budget_not_30s() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";
  d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"no\"}}"});
  d.http.script.push_back({"", "", 200, chatBody("{\\\"reply\\\":\\\"ok\\\"}")});
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  for (const auto& r : d.http.seen) TEST_ASSERT_EQUAL_UINT32(120000u, r.timeoutMs);   // both attempts

  FakeProviderDeps s;
  s.custBase = "https://p.example";
  s.http.script.push_back({"", "", 200, chatBody("hi")});
  auto spd = s.contract();
  agent::Directive dir; dir.instruction = "x";
  char jobId[72];
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customDispatch(spd, dir, jobId));
  TEST_ASSERT_EQUAL_UINT32(30000u, s.http.seen[0].timeoutMs);
}

// CUM-495: the Z.ai heads ask for response_format json_object plus the JSON-only
// nudge (Z.ai answered json_schema requests with Markdown, 2 of 2 live turns;
// json_object returned valid orch_turns). The schema itself does not ride the
// request in this mode, and the 400 fallback still drops response_format.
static void test_head_json_object_mode() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";
  d.custJsonMode = "object";
  d.http.script.push_back({"", "", 200, chatBody("{\\\"reply\\\":\\\"ok\\\"}")});
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"response_format\":{\"type\":\"json_object\"}"));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "json_schema"));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "Text to send the owner now"));   // no schema riding
  TEST_ASSERT_TRUE(bodyHas(d, 0, "Respond with ONLY the JSON object for your orch_turn"));
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"ok\"}", out.c_str());

  FakeProviderDeps f;   // a 400 to json_object -> one retry with no response_format
  f.custBase = "https://api.z.ai";
  f.custJsonMode = "object";
  f.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"unsupported\"}}"});
  f.http.script.push_back({"", "", 200, chatBody("{\\\"reply\\\":\\\"ok\\\"}")});
  auto fpd = f.contract();
  TEST_ASSERT_TRUE(providers::orchTurnCustom(fpd, conv, "SYS", "USER", out, err, nullptr, nullptr));
  TEST_ASSERT_TRUE(bodyHas(f, 0, "json_object"));
  TEST_ASSERT_FALSE(bodyHas(f, 1, "response_format"));
  TEST_ASSERT_TRUE(bodyHas(f, 1, "Respond with ONLY the JSON object"));
}

// ---- CUM-544: the Z.ai wire policy ------------------------------------------
// Bench (nimbus-light, 2026-10-11): glm-5.3 always reasons, the device sent no
// reasoning_effort, Z.ai's gateway dropped the request at ~60 s, the device
// waited 2 x 120 s and failed over at 268 s. Live replay of the device body:
// no answer at 61.0 s without the field, 200 in 13.5 s with "low".

static std::string zaiOkBody() {
  return chatBody("{\\\"reply\\\":\\\"ok\\\"}");
}

// The direct Z.ai head: every attempt (the 400 retry too) carries the bounded
// effort and the 50 s budget, plus json_object on the first attempt.
static void test_cum544_zai_head_sends_low_effort_and_50s_budget() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";
  d.custKey = "zai_x";
  d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"unsupported\"}}"});
  d.http.script.push_back({"", "", 200, zaiOkBody()});
  auto pd = d.contract();
  providers::applyZaiHeadPolicy(pd);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  for (size_t i = 0; i < d.http.seen.size(); ++i) {
    TEST_ASSERT_TRUE(bodyHas(d, i, "\"reasoning_effort\":\"low\""));
    TEST_ASSERT_EQUAL_UINT32(providers::kZaiHeadTimeoutMs, d.http.seen[i].timeoutMs);
  }
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"response_format\":{\"type\":\"json_object\"}"));
  TEST_ASSERT_FALSE(bodyHas(d, 1, "response_format"));
  // "Well under 90 s": one attempt's budget sits under Z.ai's ~60 s gateway cut.
  TEST_ASSERT_TRUE(providers::kZaiHeadTimeoutMs < 60000u);
}

// The Cumulo router's zai upstream gets the SAME policy through the portable
// helper the device head calls - and only zai: another upstream on this path keeps
// json_object with no effort field and the default head budget.
static void test_cum544_router_zai_head_gets_the_same_policy() {
  FakeProviderDeps d;
  harness_test::Exchange e;
  e.expectHost = "app.cumulo-nimbus.ai";
  e.expectPathContains = "/router/zai/chat/completions";   // no /v1 on the zai upstream
  e.status = 200; e.body = zaiOkBody();
  d.http.script.push_back(e);
  auto pd = d.contract();
  pd.routerBase = [] { return std::string("https://app.cumulo-nimbus.ai"); };
  pd.routerKey  = [] { return std::string("cumulo_sk_test"); };
  providers::configureRouterCompatHead(pd, "zai", "glm-5.3");
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"reasoning_effort\":\"low\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"model\":\"glm-5.3\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"response_format\":{\"type\":\"json_object\"}"));
  TEST_ASSERT_EQUAL_STRING("Bearer cumulo_sk_test",
                           headerOf(d.http.seen[0], "Authorization").c_str());
  TEST_ASSERT_EQUAL_UINT32(providers::kZaiHeadTimeoutMs, d.http.seen[0].timeoutMs);

  FakeProviderDeps o;   // a non-zai upstream on the same path: no effort, the router's ceiling
  o.http.script.push_back({"", "/router/groq/chat/completions", 200, zaiOkBody()});
  auto opd = o.contract();
  opd.routerBase = pd.routerBase;
  opd.routerKey  = pd.routerKey;
  providers::configureRouterCompatHead(opd, "groq", "llama-x");
  TEST_ASSERT_TRUE(providers::orchTurnCustom(opd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_FALSE(bodyHas(o, 0, "reasoning_effort"));
  TEST_ASSERT_TRUE(bodyHas(o, 0, "json_object"));
  // Through the router a round gives up at 90 s (the egress gives up at 95 s), not the
  // direct head's 120 s.
  TEST_ASSERT_EQUAL_UINT32(providers::kRoutedRoundCeilingMs, o.http.seen[0].timeoutMs);
}

// prism (peer review): a model that refuses the effort field (a 400 naming it)
// gets the retry without it, instead of failing the same way twice. A 400 about
// anything else keeps the field.
static void test_cum544_a_400_naming_the_effort_drops_it_on_retry() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"reasoning_effort is not supported by this model\"}}"});
  d.http.script.push_back({"", "", 200, zaiOkBody()});
  auto pd = d.contract();
  providers::applyZaiHeadPolicy(pd);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "reasoning_effort"));
  TEST_ASSERT_FALSE(bodyHas(d, 1, "reasoning_effort"));
}

// A LAN/custom head never sends the field (no policy applied = byte-identical).
static void test_cum544_custom_head_sends_no_effort() {
  FakeProviderDeps d;
  d.custBase = "http://10.0.0.2:11434";
  d.http.script.push_back({"", "", 200, zaiOkBody()});
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "reasoning_effort"));
}

// The class: the effort rule names exactly one provider. Every other slot (and
// the custom endpoint) gets no field, so a new provider never inherits GLM's knob.
static void test_cum544_effort_rule_is_zai_only() {
  TEST_ASSERT_EQUAL_STRING("low", providers::reasoningEffortFor("zai"));
  for (const auto& slot : nimbus::orch::kProviderSlots) {
    if (std::string(slot.slug) == "zai") continue;
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", providers::reasoningEffortFor(slot.slug), slot.slug);
  }
  TEST_ASSERT_EQUAL_STRING("", providers::reasoningEffortFor("custom"));
}

// A canned slow provider: the request went out and nothing came back inside the
// budget ("no response"). The head reports a TIMEOUT - the token the engine reads
// to fail over without a same-host retry and to name the real reason - after ONE
// request (the 400 retry is for a refused format, never for silence). A
// connect failure stays "network" (the counter-test in the dimension the new
// branch reads).
static void test_cum544_no_answer_is_a_timeout_not_network() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";
  harness_test::Exchange slow;
  slow.status = 0;
  slow.err = "no response";
  d.http.script.push_back(slow);
  auto pd = d.contract();
  providers::applyZaiHeadPolicy(pd);
  uint32_t clock = 1000;   // the request sits silent for the whole 50 s budget
  pd.nowMs = [&clock] { const uint32_t t = clock; clock += providers::kZaiHeadTimeoutMs; return t; };
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL_STRING("timeout: the provider did not answer in time", err.c_str());

  // prism: the same "no response" coming back at once (the peer dropped the
  // connection) is NOT a timeout - it stays "network" and keeps the engine's
  // same-host retry. The counter-test in the dimension the new branch reads.
  FakeProviderDeps q;
  q.custBase = "https://api.z.ai";
  q.http.script.push_back(slow);
  auto qpd = q.contract();   // the fake clock advances 10 ms per read
  providers::applyZaiHeadPolicy(qpd);
  TEST_ASSERT_FALSE(providers::orchTurnCustom(qpd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL_STRING("network", err.c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("orchTurn(custom): timeout"));

  FakeProviderDeps c;
  c.custBase = "https://api.z.ai";
  harness_test::Exchange down;
  down.status = 0;
  down.err = "connect failed";
  c.http.script.push_back(down);
  auto cpd = c.contract();
  providers::applyZaiHeadPolicy(cpd);
  TEST_ASSERT_FALSE(providers::orchTurnCustom(cpd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL_STRING("network", err.c_str());

  // An empty 200 (all reasoning, no content) is NOT a timeout either.
  FakeProviderDeps e;
  e.custBase = "https://api.z.ai";
  e.http.script.push_back({"", "", 200, "{\"choices\":[{\"message\":{\"content\":\"\"}}]}"});
  auto epd = e.contract();
  providers::applyZaiHeadPolicy(epd);
  TEST_ASSERT_FALSE(providers::orchTurnCustom(epd, conv, "S", "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL_STRING("no message content", err.c_str());
}

// ---- CUM-477 gate: the Z.ai and Cumulo-zai heads get the one resend too -------
// docs/memory.md says every head sends a request the device could not finish
// sending once more after the heap recovers; orchTurnCustom (the direct Z.ai head
// and the Cumulo head's zai path) had no resend, so a short write failed the turn
// with no wait. It now runs through the per-provider loops' seam
// (resendUnsentOnce) whenever the tool loop is on: one resend of an unsent
// request, never a second send of one that went out.
static void test_cum477_custom_head_resends_an_unsent_request_once() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custPathPrefix = "/api/paas/v4";
  d.custJsonMode = "object";
  d.http.script.push_back(harness_test::transportCut(0, "request body truncated (10/200 bytes written)"));
  d.http.script.push_back({"", "/api/paas/v4/chat/completions", 200, zaiOkBody()});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL_STRING(d.http.seen[0].body.c_str(), d.http.seen[1].body.c_str());   // the same request
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"ok\"}", out.c_str());
  TEST_ASSERT_TRUE(harness_test::LogCapture::contains("orchTurn(custom): request not sent"));
}
// Review: the resend repeats only the request that never left: after a 400 to the
// response_format attempt, an unsent schema-less retry is sent again schema-less,
// never the answered first request.
static void test_cum477_custom_head_resend_resumes_at_the_unsent_attempt() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custJsonMode = "object";
  d.http.script.push_back({"", "", 400, "{\"error\":{\"message\":\"unsupported\"}}"});
  d.http.script.push_back(harness_test::transportCut(0, "request body truncated (10/200 bytes written)"));
  d.http.script.push_back({"", "", 200, zaiOkBody()});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "response_format"));
  TEST_ASSERT_FALSE(bodyHas(d, 2, "response_format"));
  TEST_ASSERT_EQUAL_STRING(d.http.seen[1].body.c_str(), d.http.seen[2].body.c_str());
}
static void test_cum477_custom_head_never_resends_what_went_out() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custJsonMode = "object";
  d.http.script.push_back(harness_test::transportCut(1000, "no response"));
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());   // the provider may have it: sent once
  TEST_ASSERT_EQUAL_STRING("network", err.c_str());
}
static void test_cum477_custom_head_heap_that_stays_low_is_memory() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custJsonMode = "object";
  d.heap = 9000;   // under the round floor, and no way to wait for it
  d.http.script.push_back(harness_test::transportCut(0, "request body truncated: write failed after 4096 of 9000 bytes"));
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL_STRING("low memory: the device could not send the request", err.c_str());
}
// L19-14: a first write that left 0 bytes is the device's fault whatever the totals
// say: Unsent, no resend while the largest block stays short, sent once.
static void test_l19_14_custom_head_first_write_failure_is_unsent() {
  FakeProviderDeps d;
  d.custBase = "https://api.z.ai";
  d.custJsonMode = "object";
  d.heap = 9000;
  d.http.script.push_back(harness_test::transportCut(0, "head write failed"));
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL_STRING("unsent: the device could not finish sending its request", err.c_str());
  TEST_ASSERT_EQUAL((int)nimbus::orch::StepErr::Unsent, (int)nimbus::orch::classifyStepError(err));
}

// ---- the Z.ai head's tool loop (VN reality check, 1 Nov) -----------------------------
// GLM answered "Done." to "What is my sister's cat called?" because this head never sent
// a tool. The wire below is the one probed live 1 Nov (evidence/probes/zai-loop-*).
namespace {
struct ZaiRig {
  FakeProviderDeps d;
  agent::HeadTools ht;
  std::vector<std::string> ran;
  agent::providers::ProviderDeps pd;
  ZaiRig() {
    d.custBase = "https://api.z.ai";
    d.custKey = "tok";
    d.custModel = "glm-5.3";
    pd = d.contract();
    pd.customPathPrefix = [] { return std::string("/api/paas/v4"); };
    pd.toolLoopOn = [] { return true; };
    providers::applyZaiHeadPolicy(pd);
    ht.specs.push_back(orch::ToolRegistry::Spec{
        "memory.search", "Search memory", "{\"type\":\"object\",\"properties\":{\"q\":{\"type\":\"string\"}}}"});
    ht.dispatch = [this](const orch::HeadToolCall& c) {
      ran.push_back(c.name);
      orch::HeadToolResult r;
      r.id = c.id;
      r.name = c.name;
      r.output = "Ana's cat is called Pixel";
      return r;
    };
    ht.cfg.maxRounds = 4;
    ht.cfg.deadlineMs = 600000;
    ht.cfg.maxToolResultBytes = 4096;
    ht.cfg.maxTotalToolBytes = 24576;
  }
  bool run(std::string& out, std::string& err) {
    std::string conv;
    return providers::orchTurnCustom(pd, conv, "SYS", "USER", out, err, &ht, nullptr);
  }
};
std::string toolCallBody(const char* name, const char* args) {
  return std::string("{\"choices\":[{\"finish_reason\":\"tool_calls\",\"message\":{\"content\":\"\",\"tool_calls\":["
                     "{\"id\":\"call_-712\",\"type\":\"function\",\"function\":{\"name\":\"") +
         name + "\",\"arguments\":\"" + args + "\"}}]}}],\"usage\":{\"prompt_tokens\":40,\"completion_tokens\":6}}";
}
const char* const kPath = "/api/paas/v4/chat/completions";
}  // namespace

static void test_zai_head_runs_the_tool_loop() {
  ZaiRig r;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("memory.search", "{\\\"q\\\":\\\"cat\\\"}")});
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("orch_turn", "{\\\"reply\\\":\\\"Pixel\\\"}")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_EQUAL(1, (int)r.ran.size());
  TEST_ASSERT_EQUAL_STRING("memory.search", r.ran[0].c_str());
  TEST_ASSERT_TRUE(out.find("Pixel") != std::string::npos);
  TEST_ASSERT_EQUAL(2, (int)r.d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"tool_choice\":\"required\""));   // "any" is a 400 on glm-5.3
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"memory.search\""));
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"orch_turn\""));
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"reasoning_effort\":\"low\""));
  // The cap that fits the round's load inside Z.ai's 50 s (lane W), never under GLM's 1,600.
  const providers::wire::RoundRecord& sent = providers::wire::lastRound();
  TEST_ASSERT_EQUAL_STRING("zai", sent.host.c_str());
  TEST_ASSERT_TRUE(sent.cap.maxTokens >= 1600 && sent.cap.maxTokens <= 2400);
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "response_format"));
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "Respond with ONLY"));
  TEST_ASSERT_TRUE(bodyHas(r.d, 1, "\"tool_call_id\":\"call_-712\""));   // the provider's own id replays as is
  TEST_ASSERT_TRUE(bodyHas(r.d, 1, "Pixel"));
}

// The forced final round offers ONLY orch_turn: glm-5.3-flash ignored a named tool_choice
// and called another tool (recorded 1 Nov), and a tool withdrawn in words is still callable.
static void test_zai_forced_final_offers_only_the_terminal() {
  ZaiRig r;
  r.ht.cfg.maxRounds = 0;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("orch_turn", "{\\\"reply\\\":\\\"ok\\\"}")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "\"name\":\"orch_turn\""));
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "\"name\":\"memory.search\""));
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "\"required\"}"));
}

// A round answered in text IS the answer, on a tool round too: no second request is paid
// for a forced round that has nothing left to say.
static void test_zai_text_on_a_tool_round_is_the_answer() {
  ZaiRig r;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("It is called Pixel.")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_EQUAL_STRING("It is called Pixel.", out.c_str());
  TEST_ASSERT_EQUAL(1, (int)r.d.http.seen.size());
}

// RB-Q4b pin: the Z.ai wire already takes text as the answer on every round, so HeadLoopConfig::proseIsReply
// changes nothing there: the same requests, byte for byte, and the same answer with the flag on and off.
static void test_rbq4b_prose_flag_leaves_the_zai_wire_unchanged() {
  std::vector<std::string> bodies[2];
  std::string outs[2];
  for (int on = 0; on < 2; ++on) {
    ZaiRig r;
    r.ht.cfg.proseIsReply = on != 0;
    r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("memory.search", "{\\\"q\\\":\\\"cat\\\"}")});
    r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("It is called Pixel.")});
    std::string err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(outs[on], err), err.c_str());
    for (const auto& q : r.d.http.seen) bodies[on].push_back(q.body);
  }
  TEST_ASSERT_EQUAL(2, (int)bodies[1].size());
  TEST_ASSERT_TRUE(bodies[0] == bodies[1]);
  TEST_ASSERT_EQUAL_STRING(outs[0].c_str(), outs[1].c_str());
}

// An orch_turn with no reply field reads as an empty reply, not an unreadable answer.
static void test_zai_final_with_no_reply_field_is_an_empty_reply() {
  ZaiRig r;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("orch_turn", "{\\\"ask\\\":\\\"\\\"}")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_TRUE_MESSAGE(out.find("\"reply\":\"\"") != std::string::npos, out.c_str());
}

// A forced final round answered in text IS the answer; as a whole orch_turn it runs as one.
static void test_zai_forced_final_text_is_the_answer() {
  {
    ZaiRig r;
    r.ht.cfg.maxRounds = 0;
    r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("It is called Pixel.")});
    std::string out, err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("It is called Pixel.", out.c_str());
  }
  {
    ZaiRig r;
    r.ht.cfg.maxRounds = 0;
    r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("{\\\"reply\\\":\\\"Pixel\\\"}")});
    std::string out, err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("{\"reply\":\"Pixel\"}", out.c_str());
  }
}

static void test_zai_cut_round_retries_with_room_then_fails_as_cut() {
  const std::string cut =
      "{\"choices\":[{\"finish_reason\":\"length\",\"message\":{\"content\":\"partial\"}}],"
      "\"usage\":{\"prompt_tokens\":40,\"completion_tokens\":2400}}";
  ZaiRig r;
  for (int i = 0; i < 4; ++i) r.d.http.script.push_back({"api.z.ai", kPath, 200, cut});
  std::string out, err;
  TEST_ASSERT_FALSE(r.run(out, err));
  TEST_ASSERT_TRUE_MESSAGE(err.find("cut at the output limit") != std::string::npos, err.c_str());
  // The attempt and its retry, then the host loop's one rerun with the cut note (the Z.ai
  // loop runs through runHostLoop since release review v5.1.2, as every host's loop does).
  TEST_ASSERT_EQUAL(4, (int)r.d.http.seen.size());
  // A small round on a healthy heap has room for a retry 400 tokens roomier (lane B's rule).
  auto maxTokensOf = [&](size_t i) {
    const std::string& b = r.d.http.seen[i].body;
    const size_t at = b.find("\"max_tokens\":");
    return at == std::string::npos ? 0ul : std::strtoul(b.c_str() + at + 13, nullptr, 10);
  };
  TEST_ASSERT_TRUE(maxTokensOf(0) > 0);
  TEST_ASSERT_TRUE(maxTokensOf(1) >= maxTokensOf(0) + providers::kRetryGainTokens);
  TEST_ASSERT_FALSE(bodyHas(r.d, 1, "LAST ATTEMPT RAN OUT OF ROOM"));
  TEST_ASSERT_TRUE(bodyHas(r.d, 2, "LAST ATTEMPT RAN OUT OF ROOM"));
}

// Z.ai at its 64k target on a fragmented DMA pool (bench A10, candidate d5afa30a: a body over
// v5.1.1's 85,000 B died mid-upload on an esp-aes DMA bounce allocation there): the round is
// held at v5.1.1's budget and refused before a byte leaves (the turn's give-up order then fits
// it); on a healthy pool the same 64k round goes whole.
static void test_zai_at_64k_fragmented_is_held_at_the_v5_1_1_floor() {
  for (bool fragmented : {true, false}) {
    ZaiRig r;
    r.pd.dmaLargestBlock = [fragmented] { return (uint32_t)(fragmented ? 4000 : 30000); };
    const nimbus::orch::RequestBudget b = providers::wireBudgetFor("zai", "glm-5.3", false);
    agent::layout::PromptParts parts;   // a head prompt whose history brings the round to 97% of the budget
    parts.split = true;
    parts.stat = "SYS " + std::string(20000, 's');
    parts.dyn = "[NOW] 09:00";
    while (agent::layout::join(parts).size() < b.wireBodyBytes * 97 / 100 - 4000) {
      parts.history.push_back({true, "I had oats, 60 g, and a flat white at 08:10. " + std::string(1500, 'q')});
      parts.history.push_back({false, "Logged. " + std::string(1500, 'a')});
    }
    r.d.http.script.push_back({"api.z.ai", kPath, 200, zaiOkBody()});
    std::string conv, out, err;
    const bool ok = providers::orchTurnCustom(r.pd, conv, agent::layout::join(parts), "USER", out, err, &r.ht, nullptr);
    if (!fragmented) {
      TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
      TEST_ASSERT_TRUE(r.d.http.seen[0].body.size() > 150000);
      continue;
    }
    TEST_ASSERT_FALSE(ok);   // no refit in this rig: refused, nothing sent
    TEST_ASSERT_EQUAL_INT(0, (int)r.d.http.seen.size());
    TEST_ASSERT_TRUE_MESSAGE(err.find("request body over the 85 KB budget") != std::string::npos, err.c_str());
  }
}

// Z.ai's content filter ends a round with no answer: a failed round, never an empty reply.
static void test_zai_filtered_round_fails_the_step() {
  ZaiRig r;
  r.d.http.script.push_back(
      {"api.z.ai", kPath, 200, "{\"choices\":[{\"finish_reason\":\"sensitive\",\"message\":{\"content\":\"\"}}]}"});
  std::string out, err;
  TEST_ASSERT_FALSE(r.run(out, err));
  TEST_ASSERT_TRUE_MESSAGE(err.find("sensitive") != std::string::npos, err.c_str());
  TEST_ASSERT_EQUAL(1, (int)r.d.http.seen.size());
}

// The counter-test: a LAN head keeps its single shot, whatever the engine passes.
static void test_lan_custom_head_stays_single_shot() {
  ZaiRig r;
  r.pd.customToolLoop = false;
  r.pd.customJsonMode = nullptr;
  r.pd.customReasoningEffort = nullptr;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("{\\\"reply\\\":\\\"hi\\\"}")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "\"tools\""));
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "response_format"));
  TEST_ASSERT_EQUAL(0, (int)r.ran.size());
}

// CUM-890's class on this head: the fold asks for prose, so no format and no JSON nudge.
static void test_zai_fold_is_plain_prose() {
  ZaiRig r;
  r.d.http.script.push_back({"api.z.ai", kPath, 200, chatBody("1. Decisions\\nNone.")});
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(r.pd, conv, orch::ORCH_COMPACT_PROMPT, "digest", out, err, nullptr,
                                                     nullptr), err.c_str());
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "response_format"));
  TEST_ASSERT_FALSE(bodyHas(r.d, 0, "Respond with ONLY"));
  TEST_ASSERT_TRUE(out.find("Decisions") != std::string::npos);
}

// The Z.ai picker offers older GLM models too, and a model that refuses reasoning_effort
// answers on the loop as it did on the single shot: one retry without the field, and later
// rounds do not pay the refusal again. Any other 400 fails as it did.
static void test_zai_loop_retries_without_a_refused_effort() {
  ZaiRig r;
  r.d.custModel = "glm-4.5-refuses-effort";
  r.d.http.script.push_back({"api.z.ai", kPath, 400, "{\"error\":{\"message\":\"reasoning_effort is not supported\"}}"});
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("memory.search", "{\\\"q\\\":\\\"cat\\\"}")});
  r.d.http.script.push_back({"api.z.ai", kPath, 200, toolCallBody("orch_turn", "{\\\"reply\\\":\\\"Pixel\\\"}")});
  std::string out, err;
  TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
  TEST_ASSERT_TRUE(out.find("Pixel") != std::string::npos);
  TEST_ASSERT_EQUAL(3, (int)r.d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(r.d, 0, "reasoning_effort"));
  TEST_ASSERT_FALSE(bodyHas(r.d, 1, "reasoning_effort"));
  TEST_ASSERT_FALSE(bodyHas(r.d, 2, "reasoning_effort"));
}

static void test_zai_loop_fails_on_any_other_400() {
  ZaiRig r;
  r.d.http.script.push_back({"api.z.ai", kPath, 400, "{\"error\":{\"message\":\"messages too long\"}}"});
  std::string out, err;
  TEST_ASSERT_FALSE(r.run(out, err));
  TEST_ASSERT_EQUAL(1, (int)r.d.http.seen.size());
}

// A long answer written in the round's text, with a short orch_turn beside it, reaches the
// owner: Large 4 wrote a whole guide there and put "written out in full above" in reply
// (parity eval, 2 Nov), and nothing above ever arrived. The other fields of the turn stay.
static void test_a_long_answer_in_the_round_text_reaches_the_owner() {
  std::string guide;
  for (int i = 0; i < 60; i++) guide += "Monday route idea and the weather plan for the day. ";
  const std::string body = "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"" + guide +
                           "\",\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"orch_turn\","
                           "\"arguments\":\"{\\\"reply\\\":\\\"The guide is written out in full above.\\\","
                           "\\\"ask\\\":\\\"Which day first?\\\"}\"}}]}}],\"usage\":{\"prompt_tokens\":9,\"completion_tokens\":9}}";
  {
    ZaiRig r;
    r.d.http.script.push_back({"api.z.ai", kPath, 200, body});
    std::string out, err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("Monday route idea") != std::string::npos, out.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("written out in full above") == std::string::npos, out.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("Which day first?") != std::string::npos, out.c_str());
  }
  // The counter-test: a short remark before the real answer is not the answer.
  {
    ZaiRig r;
    const std::string shortProse =
        "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"Let me answer that.\","
        "\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"orch_turn\","
        "\"arguments\":\"{\\\"reply\\\":\\\"Pixel\\\"}\"}}]}}]}";
    r.d.http.script.push_back({"api.z.ai", kPath, 200, shortProse});
    std::string out, err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("Pixel") != std::string::npos, out.c_str());
    TEST_ASSERT_TRUE(out.find("Let me answer") == std::string::npos);
  }
  // Nor does long prose displace a reply that already carries the answer.
  {
    ZaiRig r;
    std::string reply;
    for (int i = 0; i < 40; i++) reply += "Tuesday's route and what to pack for it. ";
    const std::string both = "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"" + guide +
                             "\",\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"orch_turn\","
                             "\"arguments\":\"{\\\"reply\\\":\\\"" + reply + "\\\"}\"}}]}}]}";
    r.d.http.script.push_back({"api.z.ai", kPath, 200, both});
    std::string out, err;
    TEST_ASSERT_TRUE_MESSAGE(r.run(out, err), err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("Tuesday's route") != std::string::npos, out.c_str());
  }
}

// The two synchronous subs here agree with Mistral's: a billed 200 with nothing in it, or a
// gateway that lost the upstream, may have run. A refusal is a refusal.
static void test_custom_sub_errors_say_whether_it_may_have_run() {
  const struct { int status; const char* body; agent::FabricErr want; } cases[] = {
      {200, "{\"choices\":[{\"message\":{\"content\":\"\"}}],\"usage\":{\"prompt_tokens\":9}}", agent::FabricErr::ParseFail},
      {502, "{\"error\":{\"message\":\"bad gateway\"}}", agent::FabricErr::Timeout},
      {504, "{\"error\":{\"message\":\"gateway timeout\"}}", agent::FabricErr::Timeout},
      {500, "{\"error\":{\"message\":\"boom\"}}", agent::FabricErr::RemoteFail},
      {503, "{\"error\":{\"message\":\"overloaded\"}}", agent::FabricErr::RemoteFail},
      {400, "{\"error\":{\"message\":\"bad\"}}", agent::FabricErr::RemoteFail},
  };
  for (const auto& k : cases) {
    FakeProviderDeps d;
    d.custBase = "https://api.z.ai";
    d.custKey = "tok";
    d.custModel = "glm-5.3";
    auto pd = d.contract();
    pd.customPathPrefix = [] { return std::string("/api/paas/v4"); };
    d.http.script.push_back({"api.z.ai", kPath, k.status, k.body});
    agent::Directive dir;
    dir.category = "research";
    dir.instruction = "find it";
    char job[72] = {};
    TEST_ASSERT_EQUAL_MESSAGE((int)k.want, (int)providers::customDispatch(pd, dir, job), std::to_string(k.status).c_str());
  }
}

// Lane W: the custom endpoint's one flat system string over flatPromptBudget() is refused
// with the size wording before the send (the give-up order then fits the history into it).
static void test_custom_flat_string_over_the_guard_is_refused_with_the_size_wording() {
  FakeProviderDeps d;
  d.custBase = "https://llm.example.lan";
  auto pd = d.contract();
  std::string conv, out, err;
  const std::string ins(providers::flatPromptBudget() + 1, 's');
  TEST_ASSERT_FALSE(providers::orchTurnCustom(pd, conv, ins, "U", out, err, nullptr, nullptr));
  TEST_ASSERT_EQUAL_INT(0, (int)d.http.seen.size());
  TEST_ASSERT_TRUE_MESSAGE(err.find("request body over the 55 KB budget") == 0, err.c_str());
  // At the guard it is sent.
  FakeProviderDeps ok;
  ok.custBase = "https://llm.example.lan";
  ok.http.script.push_back({"", "", 200, "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"{\\\"reply\\\":\\\"hi\\\"}\"}}]}"});
  auto okPd = ok.contract();
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(okPd, conv, ins.substr(1), "U", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL_INT(1, (int)ok.http.seen.size());
  // The fold's input is sized under the string ceiling already: a 57 KB one still goes.
  FakeProviderDeps fold;
  fold.custBase = "https://llm.example.lan";
  fold.http.script.push_back({"", "", 200, "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"[SUMMARY] s\"}}]}"});
  auto foldPd = fold.contract();
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnCustom(foldPd, conv, nimbus::orch::ORCH_COMPACT_PROMPT,
                                                     std::string(57000, 'd'), out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL_INT(1, (int)fold.http.seen.size());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_keyless_on_http);
  RUN_TEST(test_https_sends_bearer);
  RUN_TEST(test_anthropic_convention_wire);
  RUN_TEST(test_a_helpers_answer_has_room_and_a_cut_one_says_so);
  RUN_TEST(test_sub_chunk_list_content_reads);
  RUN_TEST(test_sub_error_mapping);
  RUN_TEST(test_head_single_shot_shape_and_parse);
  RUN_TEST(test_head_chunk_list_content_is_the_turn_json);
  RUN_TEST(test_head_cumulo_path_prefix);
  RUN_TEST(test_head_zai_path_prefix_drops_v1);
  RUN_TEST(test_head_ignores_tools_v1);
  RUN_TEST(test_head_schema_400_fallback);
  RUN_TEST(test_head_guards_and_errors);
  RUN_TEST(test_head_mistral_error_envelope);
  RUN_TEST(test_head_timeout_is_the_head_budget_not_30s);
  RUN_TEST(test_head_json_object_mode);
  RUN_TEST(test_cum544_zai_head_sends_low_effort_and_50s_budget);
  RUN_TEST(test_cum544_router_zai_head_gets_the_same_policy);
  RUN_TEST(test_cum544_custom_head_sends_no_effort);
  RUN_TEST(test_cum544_a_400_naming_the_effort_drops_it_on_retry);
  RUN_TEST(test_cum544_effort_rule_is_zai_only);
  RUN_TEST(test_cum544_no_answer_is_a_timeout_not_network);
  RUN_TEST(test_cum477_custom_head_resends_an_unsent_request_once);
  RUN_TEST(test_cum477_custom_head_resend_resumes_at_the_unsent_attempt);
  RUN_TEST(test_cum477_custom_head_never_resends_what_went_out);
  RUN_TEST(test_cum477_custom_head_heap_that_stays_low_is_memory);
  RUN_TEST(test_l19_14_custom_head_first_write_failure_is_unsent);
  RUN_TEST(test_zai_head_runs_the_tool_loop);
  RUN_TEST(test_zai_forced_final_offers_only_the_terminal);
  RUN_TEST(test_zai_text_on_a_tool_round_is_the_answer);
  RUN_TEST(test_rbq4b_prose_flag_leaves_the_zai_wire_unchanged);
  RUN_TEST(test_zai_final_with_no_reply_field_is_an_empty_reply);
  RUN_TEST(test_zai_forced_final_text_is_the_answer);
  RUN_TEST(test_zai_cut_round_retries_with_room_then_fails_as_cut);
  RUN_TEST(test_zai_at_64k_fragmented_is_held_at_the_v5_1_1_floor);
  RUN_TEST(test_zai_filtered_round_fails_the_step);
  RUN_TEST(test_lan_custom_head_stays_single_shot);
  RUN_TEST(test_zai_fold_is_plain_prose);
  RUN_TEST(test_zai_loop_retries_without_a_refused_effort);
  RUN_TEST(test_zai_loop_fails_on_any_other_400);
  RUN_TEST(test_a_long_answer_in_the_round_text_reaches_the_owner);
  RUN_TEST(test_custom_sub_errors_say_whether_it_may_have_run);
  RUN_TEST(test_custom_flat_string_over_the_guard_is_refused_with_the_size_wording);
  UNITY_END();
  return 0;
}
