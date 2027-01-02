#include <unity.h>

#include "nimbus/orch/connector_grant.h"   // CUM-828: a non-owner sub-agent's own agent

#include <cstdio>
#include <cstring>
#include <string>

#include "nimbus/harness/plain/helper_files.h"   // HelperStart (lane E2-ASK2)
#include "../support/fake_platform.h"
#include "../support/fake_provider_deps.h"
#include "../support/image_turn_fixture.h"
#include "../../lib/harness/src/providers/image_parts.h"   // refusedImages - the image refusal rule
#include "../../lib/harness/src/providers/wire.h"          // wire::lastRound - the load a round carried
#include "nimbus/harness/output_caps.h"
#include "nimbus/harness/prompt_layout.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/compact.h"
#include "nimbus/orch/orch_schema.h"
#include "nimbus/orch/transcript.h"
#include "nimbus/orch/turn_images.h"

// Stage H wire suite - the Anthropic provider: the Messages-API forced-tool
// single shot (ADVISORY schema - no strict:true, descriptions STRIPPED to fit
// the grammar budget), the nullable-enum anyOf pin (R_ANT_nullable_anyOf), the
// stateless messages[] tool loop with the echo-assistant-ONLY-with-tool_use
// rule (R_ANT_echo_tool_use), the beta/version headers, and the Managed-Agents
// sub-session chain (env/agent NVS caches, stale-404 clear, unsafe model names).

using harness_test::FakeProviderDeps;
using harness_test::LogCapture;
using harness_test::bodyHas;
using harness_test::headerOf;
using harness_test::reqBody;
namespace providers = agent::providers;
namespace orch = nimbus::orch;

void setUp() {
  providers::imageparts::forgetFileRefs();   // lane IMG: no kept photo file leaks between tests
  LogCapture::install();
  providers::antForgetIds();   // the managed-agent ids live in RAM for a boot
}
void tearDown() { agent::hlog::setSink(nullptr); }

// Canned single-shot success: the tool_use input IS the turn.
static std::string singleShotBody() {
  return "{\"content\":[{\"type\":\"tool_use\",\"name\":\"orch_turn\","
         "\"input\":{\"reply\":\"hello there\",\"memory\":\"\"}}],"
         "\"stop_reason\":\"tool_use\","
         "\"usage\":{\"input_tokens\":100,\"output_tokens\":20}}";
}
// Loop round: prose + a registry tool_use.
static std::string toolUseBody() {
  return "{\"content\":[{\"type\":\"text\",\"text\":\"let me check\"},"
         "{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"memory_search\","
         "\"input\":{\"q\":\"tea\"}}],"
         "\"stop_reason\":\"tool_use\","
         "\"usage\":{\"input_tokens\":50,\"output_tokens\":10}}";
}
static std::string finalToolBody() {
  return "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_f\",\"name\":\"orch_turn\","
         "\"input\":{\"reply\":\"done\"}}],"
         "\"stop_reason\":\"tool_use\","
         "\"usage\":{\"input_tokens\":60,\"output_tokens\":15}}";
}

// ---- single-shot ------------------------------------------------------------

static void test_single_shot_request_shape() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, singleShotBody()});
  auto pd = d.contract();
  std::string conv, out, err;
  bool ok = providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, nullptr, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  const agent::HttpRequest& r = d.http.seen[0];
  // Auth trio: x-api-key (NOT Bearer) + pinned version + the managed-agents beta.
  TEST_ASSERT_EQUAL_STRING("sk-fake-ant", headerOf(r, "x-api-key").c_str());
  TEST_ASSERT_EQUAL_STRING("2023-06-01", headerOf(r, "anthropic-version").c_str());
  TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01", headerOf(r, "anthropic-beta").c_str());
  TEST_ASSERT_EQUAL_STRING("", headerOf(r, "Authorization").c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"model\":\"model-anthropic\""));
  // The output-cap table decides max_tokens for the load the request carried (lane W:
  // fitted to the round's read window at an unknown id's slowest rate); no effort for an
  // id the table does not know (the field 400s on families without it).
  const providers::wire::RoundRecord& sent = providers::wire::lastRound();
  const providers::OutputCap cap = providers::outputCapFor("anthropic", "model-anthropic",
                                                           providers::RoundKind::SingleShot, sent.roundMs, sent.load);
  TEST_ASSERT_EQUAL_UINT32(r.body.size(), (uint32_t)sent.load.bodyBytes);
  TEST_ASSERT_TRUE(bodyHas(d, 0, ("\"max_tokens\":" + std::to_string(cap.maxTokens)).c_str()));
  TEST_ASSERT_TRUE(cap.maxTokens > 3000);   // the old cap that cut thinking models' turns
  TEST_ASSERT_FALSE(bodyHas(d, 0, "output_config"));
  // v4.1.1 prompt caching: system rides as a content-block ARRAY so the block
  // can carry cache_control, and the tools prefix gets a breakpoint too. These
  // assertions pin the caching - if the shape reverts to a bare string, the
  // provider silently stops caching and every turn bills full price again.
  TEST_ASSERT_TRUE(bodyHas(d, 0,
      "\"system\":[{\"type\":\"text\",\"text\":\"SYS\",\"cache_control\":{\"type\":\"ephemeral\"}}]"));
  // The TOOL breakpoint: the tool object's trailing cache_control sits right
  // before the tools-array close + tool_choice. (Not an OR with a bare
  // "cache_control" - that would be satisfied by the system block alone.)
  TEST_ASSERT_TRUE(bodyHas(d, 0,
      "\"cache_control\":{\"type\":\"ephemeral\"}}],\"tool_choice\""));
  // R3: the user message's content rides as a text BLOCK (the same bytes
  // whether or not it is the one carrying the moving cache point).
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"USER\""));
  // NEVER forced: Sonnet 5.5, Opus 5.5 and Fable 5.1 answer a forced tool_choice
  // with HTTP 400 (verified live 18 Oct). auto + the orch_turn tool.
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"tool_choice\":{\"type\":\"auto\"}"));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"type\":\"tool\""));
  // ADVISORY schema: NO strict flag on Anthropic (grammar budget, verified live).
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"strict\":true"));
  // Descriptions are STRIPPED from the schema to fit the grammar budget (the
  // model still reads them via ORCH_FIELD_DOCS in the system prompt)...
  TEST_ASSERT_FALSE(bodyHas(d, 0, "Text to send the owner now"));
  // ...but the schema structure itself rides, incl. the nullable-enum anyOf form.
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"input_schema\""));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "anyOf"));
  // R3 (row 23): the advisory schema requires only reply, and the description
  // tells the head to OMIT unused fields (same rule as the loop wire).
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"required\":[\"reply\"]"));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "Only reply is required"));
}

// R_ANT_nullable_anyOf: nullable ENUMS must be anyOf[{enum},{null}] - the one
// form BOTH strict dialects accept - pinned on the canonical schema constant
// (the single source every provider embeds).
static void test_nullable_enum_anyof_in_schema_source() {
  const char* schema = orch::ORCH_SCHEMA_BODY;
  TEST_ASSERT_NOT_NULL(strstr(schema,
      "\"posture\":{\"anyOf\":[{\"type\":\"string\",\"enum\":[\"dark\",\"calm\",\"full\"]},"
      "{\"type\":\"null\"}]}"));
  TEST_ASSERT_NOT_NULL(strstr(schema,
      "\"sfxTheme\":{\"anyOf\":[{\"type\":\"string\",\"enum\":[\"pulse\"]},"
      "{\"type\":\"null\"}]}"));
}

static void test_single_shot_parse_usage_and_marker() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200, singleShotBody()});
  auto pd = d.contract();
  std::string conv, out, err;
  orch::TokenUsage u;
  bool ok = providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, &u);
  TEST_ASSERT_TRUE(ok);
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"hello there\",\"memory\":\"\"}", out.c_str());
  TEST_ASSERT_EQUAL_STRING("messages", conv.c_str());   // stateless marker
  TEST_ASSERT_EQUAL(100, (int)u.promptTokens);
  TEST_ASSERT_EQUAL(20, (int)u.completionTokens);
}

static void test_error_mapping() {
  {  // 401 with message
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 401, "{\"error\":{\"message\":\"bad key\"}}"});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("messages HTTP 401: bad key", err.c_str());
  }
  {  // transport fail
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 0, ""});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("network", err.c_str());
  }
  {  // a cut reply is retried ONCE with more room, then fails naming the limit
    FakeProviderDeps d;
    for (int i = 0; i < 2; i++)
      d.http.script.push_back({"", "", 200,
          "{\"content\":[{\"type\":\"text\"}],\"stop_reason\":\"max_tokens\"}"});
    auto pd = d.contract();
    pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("cut at the output limit (12000 tokens)", err.c_str());
    TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
    TEST_ASSERT_TRUE(bodyHas(d, 0, "\"max_tokens\":8192,\"output_config\":{\"effort\":\"medium\"}"));
    // Never the identical body: more room and one effort step down.
    TEST_ASSERT_TRUE(bodyHas(d, 1, "\"max_tokens\":12000,\"output_config\":{\"effort\":\"low\"}"));
  }
  {  // an empty reply still names its stop_reason, not a blind "no tool_use"
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 200,
        "{\"content\":[],\"stop_reason\":\"refusal\"}"});
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("no orch_turn tool_use (stop_reason=refusal)", err.c_str());
  }
  {  // no key
    FakeProviderDeps d;
    d.keys.erase("anthropic");
    auto pd = d.contract();
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr));
    TEST_ASSERT_EQUAL_STRING("no Anthropic key", err.c_str());
    TEST_ASSERT_EQUAL(0, (int)d.http.seen.size());
  }
}

// ---- tool loop --------------------------------------------------------------

// Stage 2 phase 2: the round-2 request body is RENDERED from the canonical
// transcript (not an accumulator). Pin the full message SEQUENCE + shape so a
// renderer regression (dropped prose, reordered blocks, orphaned pairing)
// can't hide behind the coarser substring checks below.
static void test_loop_round2_body_rendered_from_transcript() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  bool ok = providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  // Parse round 2's body and assert the exact message sequence:
  //   [0] user seed (one text block, the same bytes on every round)
  //   [1] assistant: [text prose, tool_use tu_1] - prose PRESERVED in the render
  //   [2] user: [tool_result for tu_1]
  JsonDocument body;
  // The body embeds the orch_turn schema in tools[] - deeper than ArduinoJson's
  // default nesting limit (the documented NestingLimit(16) gotcha).
  TEST_ASSERT_EQUAL(DeserializationError::Ok,
                    deserializeJson(body, d.http.seen[1].body,
                                    DeserializationOption::NestingLimit(16)).code());
  JsonArrayConst msgs = body["messages"].as<JsonArrayConst>();
  TEST_ASSERT_EQUAL(3, (int)msgs.size());
  TEST_ASSERT_EQUAL_STRING("user", msgs[0]["role"] | "");
  TEST_ASSERT_EQUAL_STRING("text", msgs[0]["content"][0]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("USER", msgs[0]["content"][0]["text"] | "");
  TEST_ASSERT_EQUAL_STRING("assistant", msgs[1]["role"] | "");
  JsonArrayConst ac = msgs[1]["content"].as<JsonArrayConst>();
  TEST_ASSERT_EQUAL(2, (int)ac.size());
  TEST_ASSERT_EQUAL_STRING("text", ac[0]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("let me check", ac[0]["text"] | "");
  TEST_ASSERT_EQUAL_STRING("tool_use", ac[1]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("tu_1", ac[1]["id"] | "");
  TEST_ASSERT_EQUAL_STRING("memory_search", ac[1]["name"] | "");
  TEST_ASSERT_EQUAL_STRING("tea", ac[1]["input"]["q"] | "");
  TEST_ASSERT_EQUAL_STRING("user", msgs[2]["role"] | "");
  JsonArrayConst uc = msgs[2]["content"].as<JsonArrayConst>();
  TEST_ASSERT_EQUAL(1, (int)uc.size());
  TEST_ASSERT_EQUAL_STRING("tool_result", uc[0]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("tu_1", uc[0]["tool_use_id"] | "");
  TEST_ASSERT_EQUAL_STRING("tool-ok", uc[0]["content"] | "");
}

// R_ANT_echo_tool_use: when (and ONLY when) the round carried tool_use blocks,
// the assistant message is echoed verbatim into the replayed messages[] so the
// next round's tool_result blocks pair with the tool_use ids.
static void test_loop_echoes_assistant_with_tool_use() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  orch::TokenUsage u;
  bool ok = providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, &u);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  // Round 0: tool rounds use tool_choice auto (may call a tool OR finish).
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"tool_choice\":{\"type\":\"auto\"}"));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"name\":\"memory_search\""));
  // Round 1: the assistant tool_use turn is echoed + answered with tool_result.
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"role\":\"assistant\""));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"id\":\"tu_1\""));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"type\":\"tool_result\""));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"tool_use_id\":\"tu_1\""));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"content\":\"tool-ok\""));
  // The dispatched call reached the rig.
  TEST_ASSERT_EQUAL(1, (int)rig.dispatched.size());
  TEST_ASSERT_EQUAL_STRING("memory_search", rig.dispatched[0].name.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"q\":\"tea\"}", rig.dispatched[0].argsJson.c_str());
  // Outcome: usage summed; stateless marker convId.
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"done\"}", out.c_str());
  TEST_ASSERT_EQUAL(110, (int)u.promptTokens);
  TEST_ASSERT_EQUAL(25, (int)u.completionTokens);
  TEST_ASSERT_EQUAL_STRING("messages", conv.c_str());
}

// R3 (preserved thinking): a tool round whose response carried thinking
// blocks replays them UNCHANGED before its tool_use on every later round -
// Anthropic enforces the pairing and validates the signature on accounts
// created on or after 31 Aug 2026, so the bytes are stored verbatim at read
// time and re-serialized as they arrived.
static void test_loop_replays_thinking_blocks_unchanged() {
  FakeProviderDeps d;
  d.http.script.push_back(
      {"api.anthropic.com", "/v1/messages", 200,
       "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"first, plan the search\","
       "\"signature\":\"sig-abc123\"},{\"type\":\"tool_use\",\"id\":\"tu_1\","
       "\"name\":\"memory_search\",\"input\":{\"q\":\"tea\"}}],\"stop_reason\":\"tool_use\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200,
                           "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_f\",\"name\":\"orch_turn\","
                           "\"input\":{\"reply\":\"done\"}}],\"stop_reason\":\"tool_use\"}"});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE(providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  // The second request replays the thinking block verbatim, BEFORE the
  // tool_use it preceded (Anthropic's required order).
  const size_t think = d.http.seen[1].body.find("\"type\":\"thinking\"");
  const size_t sig = d.http.seen[1].body.find("\"signature\":\"sig-abc123\"");
  const size_t use = d.http.seen[1].body.find("\"type\":\"tool_use\",\"id\":\"tu_1\"");
  TEST_ASSERT_TRUE(think != std::string::npos);
  TEST_ASSERT_TRUE(sig != std::string::npos);
  TEST_ASSERT_TRUE(use != std::string::npos);
  TEST_ASSERT_TRUE(think < use);
  TEST_ASSERT_TRUE(d.http.seen[1].body.find("first, plan the search") != std::string::npos);
}

// R3 (row 23): the orch_turn schema is ADVISORY on this wire, so its top-level
// required list is lean - reply only - and the tool description says to OMIT
// unused fields. A model told every field is required re-emits them all as
// empty values (out=3000 for 1,240 B of content, sdlog m00000622); the device
// parser treats every field but reply as optional, so nothing is lost.
static void test_orch_turn_tool_requires_only_reply() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200,
                           "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_f\",\"name\":\"orch_turn\","
                           "\"input\":{\"reply\":\"done\"}}],\"stop_reason\":\"tool_use\"}"});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE(providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  const std::string& body = d.http.seen[0].body;
  TEST_ASSERT_TRUE(body.find("Only reply is required") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("OMIT every field you are not using") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("\"required\":[\"reply\"]") != std::string::npos);
  // The counter: the full strict list (the OpenAI/Mistral wire shape) is gone.
  TEST_ASSERT_FALSE(body.find("\"required\":[\"reply\",\"memory\"") != std::string::npos);
  // Sub-object required lists (device[], mem_write[]) are untouched.
  TEST_ASSERT_TRUE(body.find("\"required\":[\"content\",\"importance\"") != std::string::npos);
}

// Replay with one transcript-level fold and hysteresis (H6): a round's
// messages[] continues the previous round's byte for byte (the moving cache point
// aside) until the replay passes its budget; then the oldest whole rounds fold
// into one line each in the seeded message, down to half the budget, so the
// request is rewritten about once per half-budget of new results - and the
// newest result always reaches the model whole (no "[not shown]" late in a long
// loop). Every tool_use still on the wire stays answered.
static std::string messagesWithoutCachePoints(const std::string& body) {
  JsonDocument doc;
  deserializeJson(doc, body, DeserializationOption::NestingLimit(16));
  JsonArray msgs = doc["messages"].as<JsonArray>();
  for (JsonObject m : msgs)
    if (m["content"].is<JsonArray>())
      for (JsonObject b : m["content"].as<JsonArray>()) b.remove("cache_control");
  std::string out;
  serializeJson(msgs, out);
  return out;
}
static void test_loop_replay_with_room_is_append_only() {
  FakeProviderDeps d;
  for (int i = 1; i <= 5; i++) {
    std::string body = "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_" + std::to_string(i) +
                       "\",\"name\":\"memory_search\",\"input\":{\"q\":\"r" + std::to_string(i) +
                       "\"}}],\"stop_reason\":\"tool_use\"}";
    d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, body});
  }
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  // Each result: 7 KB of filler (well under the 60,000-byte provider string guard)
  // plus a per-round TAIL marker, so the third result passes the 16 KB replay budget.
  int calls = 0;
  rig.ht.dispatch = [&rig, &calls](const nimbus::orch::HeadToolCall& c) {
    nimbus::orch::HeadToolResult r;
    r.id = c.id;
    r.name = c.name;
    r.output = std::string(7000, 'z') + "TAILMARK" + std::to_string(calls++);
    rig.dispatched.push_back(c);
    return r;
  };
  rig.ht.cfg.maxToolResultBytes = 0;   // isolate the replay budget from the clamp
  rig.ht.cfg.maxTotalToolBytes = 0;
  rig.ht.cfg.maxRounds = 8;
  // The 16 KB replay is the replay of v5.1.1's 85,000 B budget (each request now derives its
  // own from its budget, never under 16 KB): pinned to that budget, as the console's BUDGET does.
  providers::setTestBudgetOverride(85000);
  std::string conv, out, err;
  bool ok = providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(6, (int)d.http.seen.size());
  int rewrites = 0;
  for (size_t k = 1; k < d.http.seen.size(); k++) {
    std::string prev = messagesWithoutCachePoints(d.http.seen[k - 1].body);
    std::string next = messagesWithoutCachePoints(d.http.seen[k].body);
    prev.pop_back();   // drop the closing ']' - the next request continues the array
    if (next.compare(0, prev.size(), prev) != 0) rewrites++;
  }
  // Lane RB-BGb part 2 (ruling 93 item 3): 5 results of ~7 KB (about 35 KB) fit the 85,000 B
  // body, so the replay is append-only to the end: no round rewrites an earlier one (on
  // v5.1.2 the fixed 16 KB replay folded at rounds 3 and 5).
  TEST_ASSERT_EQUAL(0, rewrites);
  const std::string& b = d.http.seen.back().body;
  TEST_ASSERT_TRUE(b.find("TAILMARK4") != std::string::npos);   // the newest result, whole
  TEST_ASSERT_TRUE(b.find("[not shown") == std::string::npos);
  TEST_ASSERT_TRUE(b.find("[cut:") == std::string::npos);
  TEST_ASSERT_TRUE(b.find("EARLIER TOOL ROUNDS OF THIS TURN") == std::string::npos);   // nothing folded
  providers::setTestBudgetOverride(0);
  for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE(b.find("TAILMARK" + std::to_string(i)) != std::string::npos);
  TEST_ASSERT_TRUE(bodyHas(d, 5, "USER"));
  for (int i = 1; i <= 5; i++) {
    const std::string id = "tu_" + std::to_string(i);
    const bool hasUse = b.find("\"id\":\"" + id + "\"") != std::string::npos;
    const bool hasRes = b.find("\"tool_use_id\":\"" + id + "\"") != std::string::npos;
    TEST_ASSERT_TRUE_MESSAGE(hasUse == hasRes, ("orphan tool_use/result for " + id).c_str());
  }
}

// The other half of R_ANT_echo_tool_use: a text-ONLY (stalled) round is NOT
// echoed on tool rounds. On the forced final round after the stall it IS: the
// prose rides back as an assistant message followed by a user nudge (the request
// still ends on a user turn - no prefill), so the final answer keeps it. And the
// final round is never forced: tool_choice auto (Sonnet 5.5, Opus 5.5 and Fable
// 5.1 answer a forced tool_choice with HTTP 400).
static void test_loop_stall_echoed_on_the_unforced_final_round() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"just prose\"}],"
      "\"stop_reason\":\"end_turn\"}"});
  d.http.script.push_back({"", "", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-sonnet-5-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  bool ok = providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  // The nudge is the last message: one text block carrying the moving cache
  // point (prompt_layout.h); the echoed answer before it carries none.
  TEST_ASSERT_TRUE(bodyHas(d, 1,
      "{\"role\":\"assistant\",\"content\":[{\"type\":\"text\",\"text\":\"just prose\"}]},"
      "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"Now call orch_turn with your "
      "final complete turn, keeping the answer you gave above.\",\"cache_control\":{\"type\":\"ephemeral\"}}]}]"));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"tool_choice\":{\"type\":\"auto\"}"));
  TEST_ASSERT_FALSE(bodyHas(d, 1, "\"type\":\"tool\""));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "FINAL turn"));   // the final-round notice rides the system text
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"done\"}", out.c_str());
}

// The final round answered in prose: delivered, never "tool budget reached
// without a final answer". With HeadLoopConfig::proseIsReply off (the default, and every
// unattended turn), a prose round on a TOOL round is still a stall (the counter-test for
// RB-Q4's acceptance below).
static void test_loop_prose_final_accepted_only_on_the_final_round() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"Here is my answer.\"}],\"stop_reason\":\"end_turn\"}"});
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"Here is my answer.\"}],\"stop_reason\":\"end_turn\"}"});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());   // round 0 was a stall, round 1 the final
  TEST_ASSERT_EQUAL_STRING("Here is my answer.", out.c_str());
  TEST_ASSERT_EQUAL(0, (int)rig.dispatched.size());
  TEST_ASSERT_TRUE(LogCapture::contains("final round answered in prose"));
}

// RB-Q4: with HeadLoopConfig::proseIsReply (the engine sets it on a person's turn only), a
// round that ends normally (end_turn) with text and no tool call IS the reply, on every round:
// requests == tool rounds + 1, never a second request only to wrap the answer in orch_turn.
// The class, over 0 to 3 tool rounds before the answer: no request carries the nudge or the
// FINAL notice, nothing is dispatched after the answer, and the answer is delivered as written.
static std::string toolRoundBody(int i) {
  const std::string id = "tu_r" + std::to_string(i);
  return "{\"content\":[{\"type\":\"tool_use\",\"id\":\"" + id + "\",\"name\":\"memory_search\","
         "\"input\":{\"q\":\"tea\"}}],\"stop_reason\":\"tool_use\","
         "\"usage\":{\"input_tokens\":50,\"output_tokens\":10}}";
}
static void test_loop_prose_is_the_reply_requests_equal_tool_rounds_plus_one() {
  for (int k = 0; k <= 3; ++k) {
    FakeProviderDeps d;
    for (int i = 0; i < k; ++i) d.http.script.push_back({"", "", 200, toolRoundBody(i)});
    d.http.script.push_back({"", "", 200,
        "{\"content\":[{\"type\":\"text\",\"text\":\"Here is my answer.\"}],\"stop_reason\":\"end_turn\"}"});
    // A second answer in the script: a wrap request would take it, and the test sees it.
    d.http.script.push_back({"", "", 200, finalToolBody()});
    auto pd = d.contract();
    pd.orchModel = [](const char*) { return std::string("claude-sonnet-5-5"); };
    FakeProviderDeps::ToolRig rig;
    d.fillTools(rig);
    rig.ht.cfg.proseIsReply = true;
    std::string conv, out, err;
    const std::string label = "tool rounds " + std::to_string(k);
    TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr),
                             (label + ": " + err).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(k + 1, (int)d.http.seen.size(), label.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(k, (int)rig.dispatched.size(), label.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Here is my answer.", out.c_str(), label.c_str());
    for (size_t i = 0; i < d.http.seen.size(); ++i) {
      TEST_ASSERT_FALSE_MESSAGE(bodyHas(d, i, "Now call orch_turn"), label.c_str());
      TEST_ASSERT_FALSE_MESSAGE(bodyHas(d, i, "FINAL turn"), label.c_str());
    }
  }
}

// Counter-tests of the loosened acceptance, with the flag ON: a round that says nothing (no
// text, or only white space) or stops for another reason (pause_turn) is still a stall (one
// forced final round), and stop_sequence ends a turn like end_turn.
static void test_loop_prose_is_the_reply_keeps_the_empty_stall() {
  const char* const stalls[] = {
      "{\"content\":[{\"type\":\"text\",\"text\":\"\"}],\"stop_reason\":\"end_turn\"}",
      "{\"content\":[{\"type\":\"text\",\"text\":\" \\n\\t \"}],\"stop_reason\":\"end_turn\"}",
      "{\"content\":[{\"type\":\"text\",\"text\":\"Working on it\"}],\"stop_reason\":\"pause_turn\"}",
  };
  for (const char* stall : stalls) {
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 200, stall});
    d.http.script.push_back({"", "", 200, finalToolBody()});
    auto pd = d.contract();
    FakeProviderDeps::ToolRig rig;
    d.fillTools(rig);
    rig.ht.cfg.proseIsReply = true;
    std::string conv, out, err;
    TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr),
                             err.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)d.http.seen.size(), stall);   // stalled; the final round answered
    TEST_ASSERT_TRUE_MESSAGE(bodyHas(d, 1, "FINAL turn"), stall);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("{\"reply\":\"done\"}", out.c_str(), stall);
  }

  FakeProviderDeps d2;
  d2.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"Stopped here.\"}],\"stop_reason\":\"stop_sequence\"}"});
  auto pd2 = d2.contract();
  FakeProviderDeps::ToolRig rig2;
  d2.fillTools(rig2);
  rig2.ht.cfg.proseIsReply = true;
  std::string conv2, out2, err2;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd2, conv2, "S", "U", out2, err2, &rig2.ht, nullptr),
                           err2.c_str());
  TEST_ASSERT_EQUAL(1, (int)d2.http.seen.size());
  TEST_ASSERT_EQUAL_STRING("Stopped here.", out2.c_str());
}

// The prose reply still gets the loop's one correction round (validateProseFinal): the rejected
// prose goes back wrapped as an orch_turn call with its result, and the next answer is the reply.
static void test_loop_prose_is_the_reply_keeps_its_one_correction() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"first draft\"}],\"stop_reason\":\"end_turn\"}"});
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"second answer\"}],\"stop_reason\":\"end_turn\"}"});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  rig.ht.cfg.proseIsReply = true;
  int asked = 0;
  rig.ht.cfg.validateProseFinal = [&asked](const std::string& prose) {
    ++asked;
    return prose == "first draft" ? std::string("[CHECK] not yet") : std::string();
  };
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL(1, asked);   // one correction a turn: the second answer is not checked again
  TEST_ASSERT_TRUE(bodyHas(d, 1, "[CHECK] not yet"));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"tool_use_id\":\"orchcheck\""));
  TEST_ASSERT_EQUAL_STRING("second answer", out.c_str());
}

// A cut round is retried ONCE in the step with a body that differs (more room,
// effort one step down), then runs once more with the note, whose first attempt is new again,
// then fails as Cut with the real cause: never echoed, never "recovered", never resent identically.
static void test_loop_max_tokens_cut_retries_then_fails_loud() {
  FakeProviderDeps d;
  for (int i = 0; i < 4; i++)
    d.http.script.push_back({"", "", 200,
        "{\"content\":[{\"type\":\"text\",\"text\":\"trunc\"}],\"stop_reason\":\"max_tokens\"}"});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr));
  TEST_ASSERT_EQUAL_STRING("cut at the output limit (12000 tokens)", err.c_str());
  TEST_ASSERT_EQUAL(4, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(reqBody(d, 0) != reqBody(d, 1));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"max_tokens\":8192,\"output_config\":{\"effort\":\"medium\"}"));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"max_tokens\":12000,\"output_config\":{\"effort\":\"low\"}"));
  TEST_ASSERT_FALSE(bodyHas(d, 1, "RAN OUT OF ROOM"));
  TEST_ASSERT_TRUE(bodyHas(d, 2, "RAN OUT OF ROOM"));
  TEST_ASSERT_TRUE(bodyHas(d, 3, "RAN OUT OF ROOM"));
  TEST_ASSERT_TRUE(reqBody(d, 2) != reqBody(d, 3));
}

// CUM-526 (the CUM-506 class): a tool_use block batched with the final orch_turn
// runs, whichever side of orch_turn it sits on - it used to be dropped when it
// came AFTER, so the reply said "saved" with nothing written. The step carries
// the sibling as a tool call, the controller runs it exactly once before
// accepting a final answer, and the premature turn is replaced by the next
// round's (the replay carries the call and its result, never the premature
// orch_turn block).
static std::string finalWithSiblingBody(bool orchFirst) {
  const std::string fin =
      "{\"type\":\"tool_use\",\"id\":\"tu_fin\",\"name\":\"orch_turn\","
      "\"input\":{\"reply\":\"I've saved that permanently.\"}}";
  const std::string mw =
      "{\"type\":\"tool_use\",\"id\":\"tu_mw\",\"name\":\"memory_write\","
      "\"input\":{\"content\":\"Omar's research boat is called the Nereid II.\",\"permanent\":true}}";
  return "{\"content\":[" + (orchFirst ? fin + "," + mw : mw + "," + fin) +
         "],\"stop_reason\":\"tool_use\",\"usage\":{\"input_tokens\":70,\"output_tokens\":30}}";
}

static void test_loop_sibling_after_orch_turn_is_dispatched_once() {
  for (bool orchFirst : {true, false}) {
    FakeProviderDeps d;
    d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalWithSiblingBody(orchFirst)});
    d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
    auto pd = d.contract();
    FakeProviderDeps::ToolRig rig;
    d.fillTools(rig);
    rig.result = "stored memory m00000001";
    std::string conv, out, err;
    bool ok = providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr);
    TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)rig.dispatched.size(), orchFirst ? "orch_turn first" : "orch_turn last");
    TEST_ASSERT_EQUAL_STRING("memory_write", rig.dispatched[0].name.c_str());
    TEST_ASSERT_EQUAL_STRING("tu_mw", rig.dispatched[0].id.c_str());
    TEST_ASSERT_TRUE(rig.dispatched[0].argsJson.find("Nereid II") != std::string::npos);
    // R3: every sibling is a pure write and it succeeded, so the answer the
    // model wrote beside it stands - no re-ask round, no premature-final
    // replacement (a failed save or a read still re-asks, test_orch_head_loop).
    TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
    TEST_ASSERT_EQUAL_STRING("{\"reply\":\"I've saved that permanently.\"}", out.c_str());
  }
}

// One antLoopStep round over a scripted /v1/messages response.
static nimbus::orch::HeadStep stepOver(const std::string& body, const char* user, int answers = 1) {
  FakeProviderDeps d;
  for (int i = 0; i < answers; i++) d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, body});
  auto pd = d.contract();
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  nimbus::orch::Transcript tr;
  tr.addUser(user);
  const std::string instr = "SYS";
  return providers::antLoopStep(pd, instr, rig.ht, nullptr, tr)(true, {}, 60000, "");
}

// The step itself: orch_turn first, a memory_write after it - one finished step
// that carries the final turn AND the sibling call (0 calls before CUM-526).
static void test_loop_step_carries_sibling_after_orch_turn() {
  const nimbus::orch::HeadStep st = stepOver(finalWithSiblingBody(true), "remember my boat is the Nereid II");
  TEST_ASSERT_TRUE_MESSAGE(st.ok, st.error.c_str());
  TEST_ASSERT_TRUE(st.finished);
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"I've saved that permanently.\"}", st.finalTurn.c_str());
  TEST_ASSERT_EQUAL(1, (int)st.toolCalls.size());
  TEST_ASSERT_EQUAL_STRING("memory_write", st.toolCalls[0].name.c_str());
}

// Two orch_turn blocks in one response: the FIRST is the turn (the OpenAI and
// Mistral steps keep the first too); a later one never overwrites it.
static void test_loop_step_first_orch_turn_wins() {
  const nimbus::orch::HeadStep st = stepOver(
      "{\"content\":[{\"type\":\"tool_use\",\"id\":\"a\",\"name\":\"orch_turn\",\"input\":{\"reply\":\"first\"}},"
      "{\"type\":\"tool_use\",\"id\":\"b\",\"name\":\"orch_turn\",\"input\":{\"reply\":\"second\"}}],"
      "\"stop_reason\":\"tool_use\"}",
      "hi");
  TEST_ASSERT_TRUE(st.finished);
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"first\"}", st.finalTurn.c_str());
  TEST_ASSERT_EQUAL(0, (int)st.toolCalls.size());
}

// prism (roast + logic): a response cut by max_tokens can end INSIDE its last
// tool_use block; that call must be retried, never run (a half-written
// memory_write). Now ANY cut response - a call cut mid-input, or a complete call
// beside a cut - is retried with headroom and, if still cut, fails: nothing from a
// cut response is dispatched.
static void test_loop_call_cut_by_max_tokens_never_runs() {
  const std::string fin = "{\"type\":\"tool_use\",\"id\":\"tu_fin\",\"name\":\"orch_turn\",\"input\":{\"reply\":\"saved\"}}";
  const std::string cut = "{\"type\":\"tool_use\",\"id\":\"tu_mw\",\"name\":\"memory_write\",\"input\":{\"content\":\"Omar's boat is the Ner\"}}";
  for (const std::string& blocks : {fin + "," + cut, cut}) {   // after a final, or a plain tool round
    FakeProviderDeps d;
    for (int i = 0; i < 2; i++)
      d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200,
                               "{\"content\":[" + blocks + "],\"stop_reason\":\"max_tokens\"}"});
    auto pd = d.contract();
    pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
    FakeProviderDeps::ToolRig rig;
    d.fillTools(rig);
    std::string conv, out, err;
    TEST_ASSERT_FALSE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr));
    TEST_ASSERT_EQUAL_STRING("cut at the output limit (12000 tokens)", err.c_str());
    TEST_ASSERT_EQUAL(0, (int)rig.dispatched.size());
    // CUM-621: the per-host loop hands the cut orch_turn back for the salvage.
    if (blocks != cut) TEST_ASSERT_EQUAL_STRING("{\"reply\":\"saved\"}", out.c_str());
  }
  // A complete call before a trailing orch_turn, in a response that says
  // max_tokens: retried once with more room (every family has a retry since
  // L19-44), still cut, the step is cut - not finished, no calls, the orch_turn
  // kept for the reply salvage.
  const nimbus::orch::HeadStep st = stepOver(
      "{\"content\":[" +
          std::string("{\"type\":\"tool_use\",\"id\":\"tu_mw\",\"name\":\"memory_write\",\"input\":{\"content\":\"x\"}},") +
          fin + "],\"stop_reason\":\"max_tokens\"}",
      "hi", 2);
  TEST_ASSERT_FALSE(st.ok);
  TEST_ASSERT_FALSE(st.finished);
  TEST_ASSERT_EQUAL((int)nimbus::orch::StepErr::Cut, (int)st.kind);
  TEST_ASSERT_EQUAL_STRING("max_tokens", st.cut.c_str());
  TEST_ASSERT_EQUAL(0, (int)st.toolCalls.size());
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"saved\"}", st.finalTurn.c_str());
}

// INVERTED (was "an orch_turn whose response says stop_reason=max_tokens is still
// the turn"): a cut orch_turn is NOT the turn. Anthropic documents a tool_use cut
// by max_tokens as incomplete - its input may be a fragment or {} (16 Oct: "turn
// parse fail (reply) json={}"). It is retried with headroom; the complete answer
// of the retry is the turn.
static void test_loop_cut_orch_turn_is_retried_not_accepted() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200,
      "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_f\",\"name\":\"orch_turn\","
      "\"input\":{}}],\"stop_reason\":\"max_tokens\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-opus-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL_STRING("{\"reply\":\"done\"}", out.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(reqBody(d, 0) != reqBody(d, 1));
  TEST_ASSERT_EQUAL(0, (int)rig.dispatched.size());
}

// ---- sub-session (Managed Agents) -------------------------------------------

// Lane E2-ASK2 (Y4): a start that names a connector: its helper works in an app of the owner's, in a closed network.
static const agent::plain::HelperStart& inApp() {
  static agent::plain::HelperStart start;
  start.named.is = agent::plain::HelperNamed::Is::Connector;
  return start;
}

static void test_sub_dispatch_full_chain_and_caches() {
  FakeProviderDeps d;   // cold caches: env + agent created, then session + turn
  d.http.script.push_back({"api.anthropic.com", "/v1/environments", 200, "{\"id\":\"env_1\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/agents", 200, "{\"id\":\"ag_1\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/sessions", 200, "{\"id\":\"sess_1\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/sessions/sess_1/events", 200, "{\"data\":[]}"});
  auto pd = d.contract();
  agent::Directive dir;
  dir.instruction = "do the task";
  dir.files = &inApp();
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_EQUAL_STRING("anthropic:sess_1", jobId);
  // NVS caches written once each.
  TEST_ASSERT_EQUAL_STRING(",env_1", d.antEnv.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"networking\":{\"type\":\"limited\",\"allow_mcp_servers\":true}"));
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-6~a=ag_1;", d.antAgents.c_str());
  // The agent creation pins the built-in toolset; the session binds agent + env.
  TEST_ASSERT_TRUE(bodyHas(d, 1, "agent_toolset_20260401"));
  // Owner connectors ride the agent as mcp_servers[] (attachAnthropic hook).
  TEST_ASSERT_TRUE(bodyHas(d, 1, "mcp_servers"));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "fake-mcp"));
  TEST_ASSERT_EQUAL(1, d.anthropicAttaches);
  TEST_ASSERT_TRUE(bodyHas(d, 2, "\"agent\":\"ag_1\""));
  TEST_ASSERT_TRUE(bodyHas(d, 2, "\"environment_id\":\"env_1\""));
  // The turn is one user.message event.
  TEST_ASSERT_TRUE(bodyHas(d, 3, "\"type\":\"user.message\""));
  TEST_ASSERT_TRUE(bodyHas(d, 3, "do the task"));
  // Warm dispatch: caches hit, only session + turn on the wire.
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"sess_2\"}"});
  d.http.script.push_back({"", "/v1/sessions/sess_2/events", 200, "{\"data\":[]}"});
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_EQUAL(6, (int)d.http.seen.size());
}

static void test_sub_dispatch_stale_404_clears_caches() {
  FakeProviderDeps d;
  d.antEnv = "env_stale";
  d.antAgents = "claude-sonnet-4-6=ag_stale;";
  d.http.script.push_back({"", "/v1/agents/ag_stale", 404, "{}"});   // E2-CON1: the update after a restart finds it gone too
  d.http.script.push_back({"", "/v1/sessions", 404, "{}"});
  // Lane E2-SML5: the same dispatch makes both anew, once. A session refused so again ends it: no third set-up.
  d.http.script.push_back({"", "/v1/environments", 200, "{\"id\":\"env_new\"}"});
  d.http.script.push_back({"", "/v1/agents", 200, "{\"id\":\"ag_new\"}"});
  d.http.script.push_back({"", "/v1/sessions", 404, "{}"});
  auto pd = d.contract();
  agent::Directive dir; dir.instruction = "x";
  char jobId[72];
  TEST_ASSERT_EQUAL((int)agent::FabricErr::NotFound,   // CUM-474: 404 classified
                    (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_EQUAL(5, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(d, 4, "\"agent\":\"ag_new\""));
  // Both caches cleared so the next dispatch recreates them.
  TEST_ASSERT_EQUAL_STRING("", d.antEnv.c_str());
  TEST_ASSERT_EQUAL_STRING("", d.antAgents.c_str());
}

static void test_sub_unsafe_model_name_falls_back() {
  FakeProviderDeps d;
  d.antEnv = "env_1";
  d.http.script.push_back({"", "/v1/agents", 200, "{\"id\":\"ag_1\"}"});
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"sess_1\"}"});
  d.http.script.push_back({"", "/v1/sessions/sess_1/events", 200, "{\"data\":[]}"});
  auto pd = d.contract();
  agent::Directive dir;
  dir.instruction = "x";
  dir.model = "evil=model;inject";   // map delimiters -> rejected
  char jobId[72];
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_TRUE(LogCapture::contains("unsafe model name"));
  // The agent was created for the DEFAULT model, and the map keys it.
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"model\":\"claude-sonnet-4-6\""));
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-6=ag_1;", d.antAgents.c_str());
}

// CUM-828: the owner's connectors ride the managed AGENT, and agents are cached per
// model, so a sub-agent started for anyone else (built-ins only) must never reuse the
// owner's agent: it gets its own, keyed apart, and the owner's stays the owner's.
static void test_sub_a_non_owner_sub_agent_never_reuses_the_owners_agent() {
  FakeProviderDeps d;
  d.antEnv = "env_1,env_2";
  d.antAgents = "claude-sonnet-4-6~a=ag_owner;";
  d.http.script.push_back({"", "/v1/agents", 200, "{\"id\":\"ag_b\"}"});
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"sess_1\"}"});
  d.http.script.push_back({"", "/v1/sessions/sess_1/events", 200, "{\"data\":[]}"});
  auto pd = d.contract();
  agent::Directive dir;
  dir.instruction = "x";
  char jobId[72];
  {
    const nimbus::orch::ConnectorGrantScope member(nimbus::orch::ConnectorGrant::BuiltinsOnly);
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  }
  TEST_ASSERT_TRUE(d.http.seen[0].path.find("/v1/agents") != std::string::npos);   // a new agent, not the owner's
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"agent\":\"ag_b\""));
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-6~a=ag_owner;claude-sonnet-4-6~b=ag_b;", d.antAgents.c_str());
  // The owner's next sub-agent still runs on the owner's agent. Lane E2-CON1: brought up to date first, with his connector.
  pd.attachAnthropic = [](JsonDocument& doc) {   // as the device's: his connectors on his own grant alone
    if (nimbus::orch::currentConnectorGrant() != nimbus::orch::ConnectorGrant::Owner) return;
    JsonObject s = doc["mcp_servers"].add<JsonObject>();
    s["type"] = "url", s["url"] = "https://owners.example.test/mcp", s["name"] = "docs";
  };
  dir.files = &inApp();
  d.http.script.push_back({"", "/v1/agents/ag_owner", 200, "{\"id\":\"ag_owner\"}"});
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"sess_2\"}"});
  d.http.script.push_back({"", "/v1/sessions/sess_2/events", 200, "{\"data\":[]}"});
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_TRUE(bodyHas(d, 3, "owners.example.test"));
  TEST_ASSERT_TRUE(bodyHas(d, 4, "\"agent\":\"ag_owner\""));
  // After a restart a member's agent is brought up to date as well: with no connector of the owner's.
  providers::antForgetIds();
  dir.files = nullptr;
  d.http.script.push_back({"", "/v1/agents/ag_b", 200, "{\"id\":\"ag_b\"}"});
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"sess_3\"}"});
  d.http.script.push_back({"", "/v1/sessions/sess_3/events", 200, "{\"data\":[]}"});
  const nimbus::orch::ConnectorGrantScope member(nimbus::orch::ConnectorGrant::BuiltinsOnly);
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antDispatch(pd, "claude-sonnet-4-6", dir, jobId));
  TEST_ASSERT_FALSE(bodyHas(d, 6, "owners.example.test"));
  TEST_ASSERT_TRUE(bodyHas(d, 6, "\"mcp_servers\":[]"));
  TEST_ASSERT_TRUE(bodyHas(d, 7, "\"agent\":\"ag_b\""));
}

// A finished session's output listing (GET /v1/files?scope_id=<session>): empty,
// so the job ends with its reply and no file (the poll lists outputs once idle).
static const harness_test::Exchange kAntNoOutputs{"api.anthropic.com", "/v1/files?scope_id=sess_1",
                                                  200, "{\"data\":[]}"};

// ---- CUM-514: a sub-agent's saved report starts at the report ----------------
// Bench (nimbus-light, T08): the Sweden workstream's saved file began "I'll start
// with Boverket's own pages on the current rules and any transition from BBR.The
// new fire rules are BFS 2024:7. I'll read Boverket's guidance..." - every
// agent.message (narration before each tool call, then the report) glued together
// with no separator. Canned session transcript in the shape the events poll
// returns (one buffered agent.message per model request).
static std::string antMsg(const std::string& text) {
  return "{\"type\":\"agent.message\",\"content\":[{\"type\":\"text\",\"text\":\"" + text + "\"}]}";
}
// The report body at a realistic size (the bench file was ~11 KB; a few KB here):
// JSON-escaped, as the events poll returns it.
static const std::string kSwedenReport = [] {
  std::string r = "# Swedish fire rules for a 3-storey timber-frame home\\n\\n";
  for (int i = 0; i < 12; ++i)
    r += "BFS 2024:7 replaces BBR section 5 from 2026. A three-storey dwelling is building "
         "class Br1: load-bearing timber needs R60 and separating walls EI60. ";
  return r;
}();

static void test_cum514_artifact_drops_the_narration() {
  FakeProviderDeps d;
  d.http.look("{\"data\":[" +
      antMsg("I'll start with Boverket's own pages on the current rules and any transition "
             "from BBR.") + "," +
      antMsg("The new fire rules are BFS 2024:7. I'll read Boverket's guidance and the "
             "regulation text.") + "," +
      antMsg("Those pages are mostly navigation. curl works. I'll write a helper.") + "," +
      antMsg(kSwedenReport) + "," +
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
  d.http.script.push_back(kAntNoOutputs);
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  std::string want = kSwedenReport;
  size_t at;
  while ((at = want.find("\\n")) != std::string::npos) want.replace(at, 2, "\n");
  TEST_ASSERT_EQUAL_STRING(want.c_str(), env.reply);
  TEST_ASSERT_TRUE(std::string(env.reply).find("I'll start") == std::string::npos);
}

// The class around the rule: a closing note AFTER the report is kept (joined by a
// blank line); a one-message run (the recorded live fixture shape: one message,
// several text blocks) is byte-identical to before; a run of short messages only
// keeps the longest and what follows.
static void test_cum514_artifact_keeps_what_follows_the_report() {
  FakeProviderDeps d;
  d.http.look("{\"data\":[" + antMsg("Checking the sources first.") + "," + antMsg(kSwedenReport) + "," +
      antMsg("Saved as sweden-rules.md.") + "," +
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
  d.http.script.push_back(kAntNoOutputs);
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
  const std::string r(env.reply);
  TEST_ASSERT_TRUE(r.rfind("# Swedish fire rules", 0) == 0);
  const std::string tail = "\n\nSaved as sweden-rules.md.";
  TEST_ASSERT_TRUE(r.size() > tail.size() && r.compare(r.size() - tail.size(), tail.size(), tail) == 0);

  FakeProviderDeps one;   // one message, several blocks: concatenated exactly as before
  one.http.look("{\"data\":[{\"type\":\"agent.message\",\"content\":["
      "{\"type\":\"text\",\"text\":\"curl 8.22.0\"},{\"type\":\"text\",\"text\":\", dated Sep 2\"}]},"
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
  one.http.script.push_back(kAntNoOutputs);
  one.http.script.push_back(harness_test::antSessionUsage());
  auto opd = one.contract();
  agent::ResultEnvelope oenv{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(opd, "anthropic:sess_1", oenv));
  TEST_ASSERT_EQUAL_STRING("curl 8.22.0, dated Sep 2", oenv.reply);
}

// prism: the narration rule never drops real work. A report written over two
// model requests (a long section, a tool call, a longer section) keeps both
// sections in order; only the short note before them goes.
static void test_cum514_artifact_keeps_a_long_earlier_section() {
  const std::string sectionA(1500, 'a');
  const std::string sectionB(3000, 'b');
  FakeProviderDeps d;
  d.http.look("{\"data\":[" + antMsg("Let me check the sources.") + "," + antMsg(sectionA) + "," +
      antMsg("Fetching one more page.") + "," + antMsg(sectionB) + "," +
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
  d.http.script.push_back(kAntNoOutputs);
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
  TEST_ASSERT_EQUAL_STRING((sectionA + "\n\n" + sectionB).c_str(), env.reply);
}

// re-review: a short report keeps the narration floor - its 100-char working
// notes are still dropped.
static void test_cum514_short_report_still_drops_notes() {
  const std::string report(400, 'r');
  FakeProviderDeps d;
  d.http.look("{\"data\":[" + antMsg("I'll start by searching the official register for the current rules, "
                               "then read the guidance pages and the regulation text, and check "
                               "which version applies to a three-storey house.") + "," +
      antMsg(report) + "," +
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
  d.http.script.push_back(kAntNoOutputs);
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
  TEST_ASSERT_EQUAL_STRING(report.c_str(), env.reply);
}

static void test_sub_poll_states() {
  {  // running: messages so far, no idle event
    FakeProviderDeps d;
    d.http.look("{\"data\":[{\"type\":\"agent.message\",\"content\":["
        "{\"type\":\"text\",\"text\":\"working...\"}]}]}");
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                      (int)providers::antPoll(pd, "anthropic:sess_1", env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
  }
  {  // done: idle end_turn; message chunks concatenate
    FakeProviderDeps d;
    d.http.look("{\"data\":[{\"type\":\"agent.message\",\"content\":["
        "{\"type\":\"text\",\"text\":\"part1 \"},{\"type\":\"text\",\"text\":\"part2\"}]},"
        "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
    d.http.script.push_back(kAntNoOutputs);
    d.http.script.push_back(harness_test::antSessionUsage());
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                      (int)providers::antPoll(pd, "anthropic:sess_1", env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
    TEST_ASSERT_EQUAL_STRING("part1 part2", env.reply);
  }
  {  // error event
    FakeProviderDeps d;
    d.http.look("{\"data\":[{\"type\":\"session.error\",\"error\":{\"message\":\"sandbox died\"}}]}");
    d.http.script.push_back(harness_test::antSessionUsage());
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                      (int)providers::antPoll(pd, "anthropic:sess_1", env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Error, (int)env.state);
    TEST_ASSERT_EQUAL_STRING("sandbox died", env.error);
  }
  {  // 404 = session expired
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 404, "{}"});
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::NotFound,
                      (int)providers::antPoll(pd, "anthropic:sess_1", env));
  }
}

static void test_sub_cancel_sends_interrupt() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "/v1/sessions/sess_1/events", 200, "{\"data\":[]}"});
  // Lane QW4 round 3: confirmed once the session reads back idle (its final usage).
  d.http.script.push_back({"", "/v1/sessions/sess_1", 200,
                           "{\"id\":\"sess_1\",\"status\":\"idle\",\"usage\":{\"active_seconds\":3.1}}"});
  auto pd = d.contract();
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::antCancel(pd, "anthropic:sess_1"));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"type\":\"user.interrupt\""));
}

// ---- the compaction fold: its own output budget, no tool, prose summary --------
static void test_fold_request_has_its_own_budget_and_no_tool() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"1. Owner intent: plan the trip.\"}],"
      "\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":900,\"output_tokens\":40}}"});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-opus-5"); };
  std::string conv, out, err;
  orch::TokenUsage u;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, orch::ORCH_COMPACT_PROMPT,
                                                        "[CONVERSATION SINCE]\nhi", out, err, nullptr, &u),
                           err.c_str());
  // The summary comes back as prose; the engine reads it as the reply.
  TEST_ASSERT_EQUAL_STRING("1. Owner intent: plan the trip.", out.c_str());
  // Its own budget: the fit of the fold body in the 120 s round at Opus's slowest rate (lane
  // W: the cap that fits the load it carries), at low effort (a summary needs little thinking).
  const providers::wire::RoundRecord& sent = providers::wire::lastRound();
  TEST_ASSERT_TRUE(sent.kind == providers::RoundKind::Fold);
  const providers::OutputCap cap =
      providers::outputCapFor("anthropic", "claude-opus-5", providers::RoundKind::Fold, sent.roundMs, sent.load);
  TEST_ASSERT_TRUE(cap.maxTokens >= 3000);
  TEST_ASSERT_TRUE(bodyHas(d, 0, ("\"max_tokens\":" + std::to_string(cap.maxTokens) +
                                  ",\"output_config\":{\"effort\":\"low\"}").c_str()));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"tools\""));        // no 10 KB schema on the fold
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"tool_choice\""));
}

// The 16 Oct fold on Opus: two of three calls returned no summary and the third
// was cut at 3000. Now a cut fold gets one retry with more room.
static void test_fold_cut_is_retried_with_more_room() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"thinking\"}],\"stop_reason\":\"max_tokens\"}"});
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"summary\"}],\"stop_reason\":\"end_turn\"}"});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, orch::ORCH_COMPACT_PROMPT, "x", out,
                                                        err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL_STRING("summary", out.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(reqBody(d, 0) != reqBody(d, 1));
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"max_tokens\":12000"));
}

// A head single shot may answer in prose: it is delivered (the engine reads it as
// the reply only), never thrown away for a "no tool_use" error.
static void test_single_shot_prose_answer_is_accepted() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"content\":[{\"type\":\"text\",\"text\":\"It is 7 pm.\"}],\"stop_reason\":\"end_turn\"}"});
  auto pd = d.contract();
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "S", "U", out, err, nullptr, nullptr),
                           err.c_str());
  TEST_ASSERT_EQUAL_STRING("It is 7 pm.", out.c_str());
}


// ---- R1: photos to the head as images --------------------------------------------
// The photos ride the seeded user message (the newest user message) as image parts,
// each after a one-line label and before the turn text; never a cache point; the bytes
// spliced at send time (no marker left, no base64 JSON string built); tool_choice auto.

static const char* str(JsonVariantConst v) { return v | ""; }

static void antPhotoTurn(FakeProviderDeps& d, harness_test::PhotoTurn& fx, const char* model, bool& ok,
                         std::string& err) {
  auto pd = d.contract();
  const std::string m = model;
  pd.orchModel = [m](const char*) { return m; };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  const nimbus::orch::ActiveTurnImages active(fx.set.get());
  std::string conv, out;
  ok = providers::orchTurnAnthropic(pd, conv, "SYS", fx.text, out, err, &rig.ht, nullptr);
}

static void test_r1_images_ride_the_newest_user_message() {
  harness_test::PhotoTurn fx;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  for (size_t r = 0; r < 2; ++r) {
    JsonDocument req;
    TEST_ASSERT_FALSE(deserializeJson(req, reqBody(d, r), DeserializationOption::NestingLimit(64)));
    JsonArrayConst c0 = req["messages"][0]["content"];
    TEST_ASSERT_EQUAL(5, (int)c0.size());   // label, image, label, image, the turn text
    TEST_ASSERT_EQUAL_STRING("text", str(c0[0]["type"]));
    TEST_ASSERT_EQUAL_STRING("[image 1/2 ref=0123456789abcdef]", str(c0[0]["text"]));
    TEST_ASSERT_EQUAL_STRING("image", str(c0[1]["type"]));
    TEST_ASSERT_EQUAL_STRING("base64", str(c0[1]["source"]["type"]));
    TEST_ASSERT_EQUAL_STRING("image/jpeg", str(c0[1]["source"]["media_type"]));
    TEST_ASSERT_EQUAL_STRING(harness_test::b64Of(fx.a).c_str(), str(c0[1]["source"]["data"]));
    TEST_ASSERT_EQUAL_STRING("[image 2/2 ref=fedcba9876543210]", str(c0[2]["text"]));
    TEST_ASSERT_EQUAL_STRING("image/png", str(c0[3]["source"]["media_type"]));
    TEST_ASSERT_EQUAL_STRING(harness_test::b64Of(fx.b).c_str(), str(c0[3]["source"]["data"]));
    TEST_ASSERT_NOT_NULL(strstr(str(c0[4]["text"]), "They wrote: what do the labels say?"));
    TEST_ASSERT_NOT_NULL(strstr(str(c0[4]["text"]), "(attached: the photo itself is in this message)"));
    int images = 0;
    bool cached = false;
    harness_test::walkParts(req["messages"], "image", images, cached);
    TEST_ASSERT_EQUAL_MESSAGE(2, images, "the photos ride the seeded message only, once");
    TEST_ASSERT_FALSE_MESSAGE(cached, "an image part never carries cache_control");
    TEST_ASSERT_EQUAL_STRING("auto", str(req["tool_choice"]["type"]));   // never forced
    TEST_ASSERT_EQUAL(2, (int)d.http.spliced[r].size());   // the bytes were spliced at send time
    TEST_ASSERT_TRUE(d.http.spliced[r][0].base64);
    TEST_ASSERT_FALSE(bodyHas(d, r, "nimg:"));
    TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01", headerOf(d.http.seen[r], "anthropic-beta").c_str());
  }
  // Round 1: the seeded message is the last one, so the moving cache point is its
  // turn text, after the photos. Round 2: the tool result message carries no photo.
  JsonDocument r1, r2;
  deserializeJson(r1, reqBody(d, 0), DeserializationOption::NestingLimit(64));
  deserializeJson(r2, reqBody(d, 1), DeserializationOption::NestingLimit(64));
  TEST_ASSERT_FALSE(r1["messages"][0]["content"][4]["cache_control"].isNull());
  TEST_ASSERT_EQUAL(3, (int)r2["messages"].size());
  int later = 0;
  bool cached = false;
  harness_test::walkParts(r2["messages"][2], "image", later, cached);
  TEST_ASSERT_EQUAL(0, later);
  TEST_ASSERT_EQUAL(0, fx.transcribed);   // the head saw them: no caption call
}

// Upload once: each photo goes to the Files API once (multipart, raw bytes spliced),
// every round references it by file_id with the Files beta, and the uploads are queued
// for deletion when the loop ends (deleted later by the idle step, never before the reply).
static void test_r1_anthropic_uploads_once_and_references_file_ids() {
  harness_test::PhotoTurn fx;
  fx.set->uploadOnce = true;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_a1\",\"type\":\"file\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_b2\",\"type\":\"file\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(4, (int)d.http.seen.size());
  for (size_t u = 0; u < 2; ++u) {
    const agent::HttpRequest& up = d.http.seen[u];
    TEST_ASSERT_EQUAL_STRING("POST", up.method.c_str());
    TEST_ASSERT_EQUAL_STRING("files-api-2025-04-14", headerOf(up, "anthropic-beta").c_str());
    TEST_ASSERT_EQUAL(0, (int)headerOf(up, "Content-Type").find("multipart/form-data; boundary="));
    TEST_ASSERT_EQUAL(1, (int)d.http.spliced[u].size());
    TEST_ASSERT_FALSE(d.http.spliced[u][0].base64);   // raw bytes, no base64 overhead
    const std::vector<uint8_t>& raw = u == 0 ? fx.a : fx.b;
    TEST_ASSERT_TRUE(up.body.find(std::string(raw.begin(), raw.end())) != std::string::npos);
  }
  TEST_ASSERT_NOT_NULL(strstr(d.http.seen[0].body.c_str(), "filename=\"0123456789abcdef.jpg\""));
  TEST_ASSERT_NOT_NULL(strstr(d.http.seen[1].body.c_str(), "filename=\"fedcba9876543210.png\""));
  for (size_t r = 2; r < 4; ++r) {
    JsonDocument req;
    deserializeJson(req, reqBody(d, r), DeserializationOption::NestingLimit(64));
    JsonArrayConst c0 = req["messages"][0]["content"];
    TEST_ASSERT_EQUAL_STRING("file", str(c0[1]["source"]["type"]));
    TEST_ASSERT_EQUAL_STRING("file_a1", str(c0[1]["source"]["file_id"]));
    TEST_ASSERT_EQUAL_STRING("file_b2", str(c0[3]["source"]["file_id"]));
    TEST_ASSERT_TRUE(c0[1]["source"]["data"].isNull());
    TEST_ASSERT_TRUE(d.http.spliced[r].empty());   // nothing re-sent
    TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01,files-api-2025-04-14",
                             headerOf(d.http.seen[r], "anthropic-beta").c_str());
  }
  // Lane IMG: the uploads are kept for re-attach (nothing deleted yet); dropping them
  // (re-attach switched off) queues their deletion.
  TEST_ASSERT_EQUAL(2, (int)providers::imageparts::fileRefCount());
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());
  providers::imageparts::dropFileRefs();
  TEST_ASSERT_EQUAL(2, (int)providers::pendingUploadDeletes());
  d.http.script.push_back({"api.anthropic.com", "/v1/files/file_a1", 200, "{\"id\":\"file_a1\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files/file_b2", 404, "{}"});
  auto pd = d.contract();
  TEST_ASSERT_EQUAL(1, providers::deletePendingUploads(pd, 1));   // one per idle step
  TEST_ASSERT_EQUAL(1, providers::deletePendingUploads(pd, 1));
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());
  TEST_ASSERT_EQUAL_STRING("DELETE", d.http.seen[4].method.c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/files/file_a1", d.http.seen[4].path.c_str());
  TEST_ASSERT_EQUAL_STRING("files-api-2025-04-14", headerOf(d.http.seen[4], "anthropic-beta").c_str());
}

// A transient delete failure keeps the id for a later idle step; a refusal for good
// (the key changed) drops it.
static void test_r1_upload_delete_retries_only_transient_failures() {
  harness_test::PhotoTurn fx;
  fx.set->uploadOnce = true;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_x\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_y\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  providers::imageparts::dropFileRefs();
  auto pd = d.contract();
  d.http.script.push_back({"api.anthropic.com", "/v1/files/file_x", 503, "{}"});
  TEST_ASSERT_EQUAL(0, providers::deletePendingUploads(pd, 1));   // a 503: not settled...
  TEST_ASSERT_EQUAL(2, (int)providers::pendingUploadDeletes());   // ...the id is kept for a later step
  d.http.script.push_back({"api.anthropic.com", "/v1/files/file_y", 401, "{}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files/file_x", 200, "{}"});
  TEST_ASSERT_EQUAL(2, providers::deletePendingUploads(pd, 5));
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());
}

// The multipart boundary is never inside the photo's bytes: a sender's bytes that
// carry the would-be boundary get another one, so they cannot add parts to the upload.
static void test_r1_upload_boundary_is_not_in_the_bytes() {
  harness_test::PhotoTurn fx;
  fx.set->uploadOnce = true;
  const std::string evil = "\r\n--nimbus-photo-t3st-0123456789abcdef\r\nContent-Disposition: form-data; name=\"purpose\"\r\n";
  fx.a.assign(evil.begin(), evil.end());
  fx.set->items[0].bytes = fx.a.data();
  fx.set->items[0].len = fx.a.size();
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_e\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_f\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  const std::string ct = headerOf(d.http.seen[0], "Content-Type");
  const std::string boundary = ct.substr(ct.find("boundary=") + 9);
  TEST_ASSERT_EQUAL_STRING("nimbus-photo-t3st-0123456789abcdefx", boundary.c_str());
  TEST_ASSERT_TRUE(evil.find("--" + boundary) == std::string::npos);
  providers::imageparts::dropFileRefs();
  auto pd = d.contract();
  d.http.script.push_back({"api.anthropic.com", "/v1/files/", 200, "{}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files/", 200, "{}"});
  providers::deletePendingUploads(pd, 5);
}

// A failed upload sends that photo inline instead (never a failed turn), and a
// network failure stops the other uploads at once.
static void test_r1_failed_upload_falls_back_inline() {
  harness_test::PhotoTurn fx;
  fx.set->uploadOnce = true;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 500, "{\"error\":{\"message\":\"overloaded\"}}"});
  d.http.script.push_back(harness_test::transportCut(0));
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(d, 2, harness_test::b64Of(fx.a).c_str()));
  TEST_ASSERT_TRUE(bodyHas(d, 2, harness_test::b64Of(fx.b).c_str()));
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());
}

// A model without image input reads the transcriptions in place of the labels, made
// once per photo for the whole turn; no image part, no splice.
static void test_r1_model_without_image_input_reads_transcriptions() {
  harness_test::PhotoTurn fx;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "model-anthropic", ok, err);   // not a claude- id: no image input
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  for (size_t r = 0; r < 2; ++r) {
    TEST_ASSERT_TRUE(bodyHas(d, r, "(machine transcription by anthropic: photo 1 shows a label)"));
    TEST_ASSERT_FALSE(bodyHas(d, r, "(attached: the photo itself is in this message)"));
    TEST_ASSERT_FALSE(bodyHas(d, r, "\"type\":\"image\""));
    TEST_ASSERT_TRUE(d.http.spliced[r].empty());
  }
  TEST_ASSERT_EQUAL(2, fx.transcribed);
}

// The provider refuses the photos themselves (400 naming the image): the same round
// is re-sent once with the transcriptions, and the rest of the turn stays blind.
static void test_r1_refused_images_are_resent_as_transcriptions() {
  harness_test::PhotoTurn fx;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 400,
                           "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":"
                           "\"messages.0.content.1.image.source.base64.data: The image was specified using the "
                           "image/jpeg media type, but does not appear to be a valid jpeg image\"}}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "\"type\":\"image\""));
  for (size_t r = 1; r < 3; ++r) {
    TEST_ASSERT_FALSE(bodyHas(d, r, "\"type\":\"image\""));
    TEST_ASSERT_TRUE(bodyHas(d, r, "(machine transcription by anthropic: photo 2 shows a label)"));
  }
  TEST_ASSERT_TRUE(fx.set->rejected);
  TEST_ASSERT_FALSE(fx.set->shown);   // image.look reads them again: the head no longer has them
  TEST_ASSERT_FALSE(fx.set->sent);    // no request that showed them was answered
  // A 400 about something else is not an image refusal: no blind re-send.
  TEST_ASSERT_FALSE(providers::imageparts::refusedImages(400, "max_tokens: must be at most 64000"));
  TEST_ASSERT_FALSE(providers::imageparts::refusedImages(500, "image service down"));
  // Matched by cause (the class: every refusal wording a provider really uses reads as a
  // photo refusal; nothing else blinds a seeing head for the rest of the turn).
  for (const char* cause : {"image exceeds 5 MB maximum", "messages.0.content.1.image.source.base64: invalid",
                            "Invalid image_url", "invalid_image_format", "image_parse_error",
                            "This model does not support images", "Image input is not supported",
                            "too many image parts", "vision input is not available", "bad data URL"})
    TEST_ASSERT_TRUE_MESSAGE(providers::imageparts::refusedImages(400, cause), cause);
  for (const char* other : {"Model mistral-large-4-0 does not support builtin connectors",
                            "connectors: web_search, image, images are not available for this model",
                            "tools.2.type: expected one of web_search, code_interpreter, image_generation",
                            "unknown field imagery", "document_library is not enabled", "reimaged"})
    TEST_ASSERT_FALSE_MESSAGE(providers::imageparts::refusedImages(422, other), other);
  TEST_ASSERT_TRUE(providers::imageparts::refusedImages(413, "request_too_large"));
  TEST_ASSERT_TRUE(providers::imageparts::refusedImages(422, "Invalid Image URL"));
}

// The latest render decides what the head has (image.look answers "already in front of
// you" only then): a seeing head marks the photos shown, a failover to a blind host
// clears it, and so does a refusal of the parts.
static void test_shown_follows_the_host_in_use() {
  harness_test::PhotoTurn fx;
  nimbus::orch::Transcript tr;
  tr.setImages(fx.set.get());
  TEST_ASSERT_NOT_NULL(providers::imageparts::shown(tr, "anthropic", "claude-haiku-5-5"));
  TEST_ASSERT_TRUE(fx.set->shown);
  TEST_ASSERT_NULL(providers::imageparts::shown(tr, "zai", "glm-5.3"));
  TEST_ASSERT_FALSE(fx.set->shown);
  TEST_ASSERT_NOT_NULL(providers::imageparts::shown(tr, "mistral", "mistral-small-latest"));
  TEST_ASSERT_TRUE(providers::imageparts::rejectAndRetry(fx.set.get(), "test", 400));
  TEST_ASSERT_FALSE(fx.set->shown);
  TEST_ASSERT_NULL(providers::imageparts::shown(tr, "anthropic", "claude-haiku-5-5"));
}

// The single shot (tool loop off) shows no photo: the transcriptions ride its text.
static void test_r1_single_shot_reads_transcriptions() {
  harness_test::PhotoTurn fx;
  FakeProviderDeps d;
  d.toolLoop = false;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, singleShotBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "(machine transcription by anthropic: photo 1 shows a label)"));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "\"type\":\"image\""));
}

// ---- lane IMG: image.look returns the pixels ------------------------------------

static std::string antLookBody() {
  return "{\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_look\",\"name\":\"image_look\","
         "\"input\":{\"ref\":\"00112233445566ff\",\"question\":\"what number is on it?\"}}],"
         "\"stop_reason\":\"tool_use\",\"usage\":{\"input_tokens\":50,\"output_tokens\":10}}";
}

// A turn that brought no photo (the owner asks about an earlier one): image.look's
// photo goes back to the head as an image block inside its tool result, after one text
// block naming it; the bytes spliced at send time, no caption call.
static void antLookTurn(FakeProviderDeps& d, harness_test::LookRig& look, const char* model, bool& ok,
                        std::string& err) {
  auto pd = d.contract();
  const std::string m = model;
  pd.orchModel = [m](const char*) { return m; };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  rig.ht.dispatch = [&look](const nimbus::orch::HeadToolCall& c) { return look.dispatch(c); };
  const nimbus::orch::ActiveTurnImages active(nullptr);   // no photo with this turn
  std::string conv, out;
  ok = providers::orchTurnAnthropic(pd, conv, "SYS", "look at that photo again", out, err, &rig.ht, nullptr);
}

static void test_img_look_returns_the_pixels_in_the_tool_result() {
  harness_test::LookRig look;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, antLookBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antLookTurn(d, look, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL(1, look.looks);
  JsonDocument req;
  TEST_ASSERT_FALSE(deserializeJson(req, reqBody(d, 1), DeserializationOption::NestingLimit(64)));
  JsonObjectConst res = req["messages"][2]["content"][0];
  TEST_ASSERT_EQUAL_STRING("tool_result", str(res["type"]));
  TEST_ASSERT_EQUAL_STRING("tu_look", str(res["tool_use_id"]));
  JsonArrayConst c = res["content"];
  TEST_ASSERT_EQUAL(2, (int)c.size());
  TEST_ASSERT_EQUAL_STRING("text", str(c[0]["type"]));
  TEST_ASSERT_EQUAL_STRING(
      "[image ref=00112233445566ff] The photo is attached to this result as an image: answer from what you see in it.",
      str(c[0]["text"]));
  TEST_ASSERT_EQUAL_STRING("image", str(c[1]["type"]));
  TEST_ASSERT_EQUAL_STRING("base64", str(c[1]["source"]["type"]));
  TEST_ASSERT_EQUAL_STRING("image/jpeg", str(c[1]["source"]["media_type"]));
  TEST_ASSERT_EQUAL_STRING(harness_test::b64Of(look.photo).c_str(), str(c[1]["source"]["data"]));
  TEST_ASSERT_EQUAL(1, (int)d.http.spliced[1].size());   // the bytes, spliced at send time
  TEST_ASSERT_TRUE(d.http.spliced[1][0].base64);
  TEST_ASSERT_FALSE(bodyHas(d, 1, "nlook:"));
  TEST_ASSERT_TRUE(d.http.spliced[0].empty());   // round 1 had nothing to show
  int images = 0;
  bool cached = false;
  harness_test::walkParts(req["messages"], "image", images, cached);
  TEST_ASSERT_EQUAL(1, images);
  TEST_ASSERT_EQUAL_MESSAGE(0, look.answered, "a host that sees images makes no caption call");
}

// A host that cannot see images reads one caption's answer in the tool result instead
// (made once for the turn, however many rounds follow); no image part, nothing spliced.
static void test_img_look_blind_host_reads_the_answer_once() {
  harness_test::LookRig look;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, antLookBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, toolUseBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antLookTurn(d, look, "model-anthropic", ok, err);   // not a claude- id: no image input
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());
  for (size_t r = 1; r < 3; ++r) {
    JsonDocument req;
    deserializeJson(req, reqBody(d, r), DeserializationOption::NestingLimit(64));
    TEST_ASSERT_EQUAL_STRING("[image ref=00112233445566ff] (transcribed by mistral) what number is on it? 73",
                             str(req["messages"][2]["content"][0]["content"]));
    TEST_ASSERT_FALSE(bodyHas(d, r, "\"type\":\"image\""));
    TEST_ASSERT_TRUE(d.http.spliced[r].empty());
  }
  TEST_ASSERT_EQUAL(1, look.answered);
}

// ---- lane IMG: native decided per serving host, never at intake --------------------

// One turn's photo set, first served by a host that cannot see images (Mistral's
// codestral: the transcriptions, made once each), then by one that can (a failover to
// Claude): the second request still carries the pixels, because the set kept the bytes
// whatever host came first, and nothing is transcribed again.
static void test_img_failover_from_a_blind_host_still_sends_the_pixels() {
  harness_test::PhotoTurn fx;
  FakeProviderDeps d;
  d.http.script.push_back({"api.mistral.ai", "/v1/chat/completions", 200,
                           "{\"choices\":[{\"message\":{\"content\":\"\",\"tool_calls\":[{\"id\":\"abc123def\","
                           "\"function\":{\"name\":\"orch_turn\",\"arguments\":\"{\\\"reply\\\":\\\"done\\\"}\"}}]}}],"
                           "\"usage\":{\"prompt_tokens\":60,\"completion_tokens\":15}}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char* host) {
    return std::string(strcmp(host, "mistral") == 0 ? "codestral-latest" : "claude-haiku-5-5");
  };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  const nimbus::orch::ActiveTurnImages active(fx.set.get());
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnMistral(pd, conv, "SYS", fx.text, out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, "(machine transcription by anthropic: photo 1 shows a label)"));
  TEST_ASSERT_FALSE(bodyHas(d, 0, "image_url"));
  TEST_ASSERT_EQUAL(2, fx.transcribed);
  TEST_ASSERT_FALSE(fx.set->sent);
  conv.clear();
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, "SYS", fx.text, out, err, &rig.ht, nullptr),
                           err.c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 1, "\"type\":\"image\""));
  TEST_ASSERT_EQUAL(2, (int)d.http.spliced[1].size());
  TEST_ASSERT_EQUAL(2, fx.transcribed);   // no second reading
  TEST_ASSERT_TRUE(fx.set->sent);         // the head saw them: the rows settle as seen
}

// The class rule under every dialect: one request attaches each looked photo once,
// however many results name it (two looks in one round on Mistral or OpenAI, or in two
// rounds anywhere); a result that is not a look, an error, or another tool's text that
// quotes the record is never a look.
static void test_img_look_render_attaches_each_photo_once_in_every_dialect() {
  using LR = providers::imageparts::LookRender;
  using D = providers::imageparts::Dialect;
  for (D d : {D::Anthropic, D::OpenAIResponses, D::MistralChat}) {
    nimbus::orch::TurnImages set;
    set.nonce = "n";
    nimbus::orch::LookedImage l;
    l.img.ref = "00112233445566ff";
    l.img.tag = "[image ref=00112233445566ff]";
    l.img.mime = "image/jpeg";
    set.looked.push_back(l);
    nimbus::orch::Transcript tr;
    tr.setImages(&set);
    nimbus::orch::TranscriptItem r;
    r.kind = nimbus::orch::TranscriptItem::Kind::ToolResult;
    r.name = "image_look";
    r.text = nimbus::orch::lookResultText("00112233445566ff");
    LR looks(tr, true, d);
    std::string text;
    size_t j = 9;
    TEST_ASSERT_TRUE(looks.render(r, text, j) == LR::Show::Attach);
    TEST_ASSERT_EQUAL(0, (int)j);
    TEST_ASSERT_TRUE(looks.render(r, text, j) == LR::Show::Text);
    TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "shown above"));
    JsonDocument doc;
    JsonArray msgs = doc.to<JsonArray>();
    looks.putMessage(msgs);
    TEST_ASSERT_EQUAL(d == D::Anthropic ? 0 : 1, (int)msgs.size());
    if (d != D::Anthropic) TEST_ASSERT_EQUAL(2, (int)msgs[0]["content"].size());   // one label, one image
    nimbus::orch::TranscriptItem other = r;
    other.name = "web_search";
    TEST_ASSERT_TRUE(looks.render(other, text, j) == LR::Show::NotALook);
    nimbus::orch::TranscriptItem failed = r;
    failed.isError = true;
    TEST_ASSERT_TRUE(looks.render(failed, text, j) == LR::Show::NotALook);
    LR blind(tr, false, d);
    TEST_ASSERT_TRUE(blind.render(r, text, j) == LR::Show::Text);
    TEST_ASSERT_EQUAL_STRING("[image ref=00112233445566ff] (not read: no provider could read it)", text.c_str());
  }
}

// A photo uploaded for an Anthropic round keeps its file id for the turn; when the turn
// fails over to a host without file references (Mistral, OpenAI) that request writes it
// inline, and its marker is spliced, never sent as text. Seeded photos and looked
// photos alike.
static void test_img_file_ids_never_leave_a_marker_on_another_host() {
  harness_test::PhotoTurn fx;
  fx.set->items[0].fileId = "file_seed";
  fx.set->items[0].fileHost = "anthropic";
  nimbus::orch::LookedImage l;
  static const uint8_t px[] = {0xFF, 0xD8, 0xFF, 0xDB, 1, 2};
  l.img.ref = "00112233445566ff";
  l.img.tag = "[image ref=00112233445566ff]";
  l.img.mime = "image/jpeg";
  l.img.bytes = px;
  l.img.len = sizeof px;
  l.img.fileId = "file_look";
  l.img.fileHost = "anthropic";
  fx.set->looked.push_back(l);
  JsonDocument doc;
  JsonArray msgs = doc.to<JsonArray>();
  JsonObject seed = msgs.add<JsonObject>();
  seed["role"] = "user";
  seed["content"] = "the turn";
  providers::imageparts::putParts(seed, *fx.set, providers::imageparts::Dialect::MistralChat);
  nimbus::orch::Transcript tr;
  tr.setImages(fx.set.get());
  nimbus::orch::TranscriptItem r;
  r.kind = nimbus::orch::TranscriptItem::Kind::ToolResult;
  r.name = "image_look";
  r.text = nimbus::orch::lookResultText("00112233445566ff");
  providers::imageparts::LookRender looks(tr, true, providers::imageparts::Dialect::MistralChat);
  std::string text;
  size_t j = 0;
  TEST_ASSERT_TRUE(looks.render(r, text, j) == providers::imageparts::LookRender::Show::Attach);
  looks.putMessage(msgs);
  std::string body;
  serializeJson(doc, body);
  agent::BodySplices sp;
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(providers::imageparts::spliceAll(body, fx.set.get(), true, sp, err), err.c_str());
  TEST_ASSERT_EQUAL(3, (int)sp.size());   // both seeded photos (one with a file id) and the looked one
  TEST_ASSERT_TRUE(body.find("nimg:") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("nlook:") == std::string::npos);
  TEST_ASSERT_TRUE(body.find("file_") == std::string::npos);   // no Anthropic id on another host
}

// ---- lane IMG: recent photos re-attached as file references ---------------------

namespace layout = agent::layout;

// A turn's prompt with `pairs` history exchanges (user, assistant), split like
// compose.cpp writes it.
static std::string promptWithHistory(const std::vector<std::string>& users) {
  layout::PromptParts p;
  p.split = true;
  p.stat = "SYS";
  for (size_t i = 0; i < users.size(); ++i) {
    p.history.push_back(layout::Msg{true, users[i]});
    p.history.push_back(layout::Msg{false, "reply " + std::to_string(i + 1)});
  }
  p.dyn = "DYN";
  return layout::join(p);
}

static const char* kPhotoRow =
    "[image 1/2 ref=0123456789abcdef] (seen; note: a label, batch 4417)\n"
    "[image 2/2 ref=fedcba9876543210] (seen in its turn; image.look shows it again)\nwhat do they say?";

// A turn with no photo of its own over `instructions`; returns the request body.
static std::string antHistoryTurn(FakeProviderDeps& d, const std::string& instructions) {
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  const nimbus::orch::ActiveTurnImages active(nullptr);
  std::string conv, out, err;
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, instructions, "next", out, err, &rig.ht, nullptr),
                           err.c_str());
  return d.http.seen.back().body;
}

static std::string withoutCachePoints(JsonVariantConst v) {
  JsonDocument c;
  c.set(v);
  for (JsonObject b : c["content"].as<JsonArray>()) b.remove("cache_control");
  std::string out;
  serializeJson(c, out);
  return out;
}

// The photo turn uploads its two photos once; the next turns re-attach them to their
// own history message as file references, before the message text (which keeps the
// cache point), with the Files beta; turn N+2 sends turn N+1's history messages with the
// same bytes (only the cache point moved on), so the cached prefix holds.
static void test_img_reattach_rides_the_history_message_with_a_stable_prefix() {
  harness_test::PhotoTurn fx;
  fx.set->uploadOnce = true;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_a1\",\"type\":\"file\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_b2\",\"type\":\"file\"}"});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antPhotoTurn(d, fx, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(2, (int)providers::imageparts::fileRefCount());
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());

  const std::string b1 = antHistoryTurn(d, promptWithHistory({kPhotoRow}));
  TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01,files-api-2025-04-14",
                           headerOf(d.http.seen.back(), "anthropic-beta").c_str());
  TEST_ASSERT_TRUE(d.http.spliced.back().empty());   // no bytes re-sent
  JsonDocument r1;
  TEST_ASSERT_FALSE(deserializeJson(r1, b1, DeserializationOption::NestingLimit(64)));
  JsonArrayConst c = r1["messages"][0]["content"];
  TEST_ASSERT_EQUAL(5, (int)c.size());
  TEST_ASSERT_EQUAL_STRING("[image 1/2 ref=0123456789abcdef]", str(c[0]["text"]));
  TEST_ASSERT_EQUAL_STRING("file", str(c[1]["source"]["type"]));
  TEST_ASSERT_EQUAL_STRING("file_a1", str(c[1]["source"]["file_id"]));
  TEST_ASSERT_EQUAL_STRING("[image 2/2 ref=fedcba9876543210]", str(c[2]["text"]));
  TEST_ASSERT_EQUAL_STRING("file_b2", str(c[3]["source"]["file_id"]));
  TEST_ASSERT_EQUAL_STRING(kPhotoRow, str(c[4]["text"]));
  int images = 0;
  bool cached = false;
  harness_test::walkParts(r1["messages"], "image", images, cached);
  TEST_ASSERT_EQUAL(2, images);
  TEST_ASSERT_FALSE(cached);   // the cache points stay on text blocks

  const std::string b2 = antHistoryTurn(d, promptWithHistory({kPhotoRow, "and the price?"}));
  JsonDocument r2;
  TEST_ASSERT_FALSE(deserializeJson(r2, b2, DeserializationOption::NestingLimit(64)));
  for (size_t i = 0; i < 2; ++i)
    TEST_ASSERT_EQUAL_STRING(withoutCachePoints(r1["messages"][i]).c_str(),
                             withoutCachePoints(r2["messages"][i]).c_str());
  std::string m0a, m0b;
  serializeJson(r1["messages"][0], m0a);
  serializeJson(r2["messages"][0], m0b);
  TEST_ASSERT_EQUAL_STRING(m0a.c_str(), m0b.c_str());   // byte for byte
  TEST_ASSERT_EQUAL(2, (int)providers::imageparts::fileRefCount());
}

// Property over a run of turns (photos arriving at random turns, each kept at its
// turn's end, then riding its history message): every turn's history messages are
// the previous turn's, byte for byte (the moving cache point aside), plus the new
// exchange, except across a fold (the history starts over from the summary).
static void test_img_history_prefix_is_append_only_except_across_a_fold() {
  uint32_t seed = 20261027;
  auto rnd = [&seed](uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % n;
  };
  providers::imageparts::setLoopChat("");   // one chat throughout (no per-chat cache key)
  std::vector<std::string> users;
  JsonDocument prevDoc;
  size_t prevCount = 0;
  int folds = 0, photos = 0;
  for (int turn = 0; turn < 24; ++turn) {
    bool folded = false;
    if (turn > 4 && rnd(7) == 0) {   // a fold: the history starts again from its summary
      users.erase(users.begin(), users.end() - 2);
      users.insert(users.begin(), "[summary] earlier days");
      folded = true;
      ++folds;
    }
    // Render this turn's history with the photos kept so far.
    layout::PromptParts p = layout::split(promptWithHistory(users));
    JsonDocument doc;
    JsonArray msgs = doc.to<JsonArray>();
    layout::putAnthropicHistory(msgs, p);
    providers::imageparts::reattachHistory(msgs, msgs.size());
    if (!folded && prevCount) {
      for (size_t i = 0; i < prevCount; ++i) {
        char what[48];
        snprintf(what, sizeof what, "turn %d message %u", turn, (unsigned)i);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(withoutCachePoints(prevDoc[i]).c_str(), withoutCachePoints(msgs[i]).c_str(),
                                         what);
      }
    }
    prevDoc.set(doc);
    prevCount = msgs.size();
    // This turn's message: sometimes a photo, uploaded and kept at its loop's end; its
    // row (settled at the turn's end, never rewritten) joins the history next turn.
    std::string user = "message " + std::to_string(turn);
    {
      auto set = std::unique_ptr<nimbus::orch::TurnImages>(new nimbus::orch::TurnImages());
      set->uploadOnce = true;
      if (rnd(3) == 0) {
        char ref[17];
        snprintf(ref, sizeof ref, "%016x", 0xabc000u + (unsigned)turn);
        nimbus::orch::TurnImage it;
        it.ref = ref;
        it.fileId = std::string("file_") + ref;
        it.fileHost = "anthropic";
        set->items.push_back(it);
        user = std::string("[image 1/1 ref=") + ref + "] (seen; note: plate " + std::to_string(turn) + ")\n" + user;
        ++photos;
      }
      const nimbus::orch::ActiveTurnImages active(set.get());
      nimbus::orch::Transcript tr;
      const providers::imageparts::LoopImages loop(tr);
    }
    users.push_back(user);
  }
  TEST_ASSERT_TRUE(folds >= 1);
  TEST_ASSERT_TRUE(photos >= 3);
  providers::imageparts::dropFileRefs();
}

// Keep one upload for the loop's chat at the loop's clock (what a photo turn on a direct
// key leaves behind).
static void keepOne(const char* ref, const char* id, uint32_t nowMs) {
  providers::imageparts::setLoopChat("", nowMs);
  auto set = std::unique_ptr<nimbus::orch::TurnImages>(new nimbus::orch::TurnImages());
  set->uploadOnce = true;
  nimbus::orch::TurnImage it;
  it.ref = ref;
  it.fileId = id;
  it.fileHost = "anthropic";
  set->items.push_back(it);
  const nimbus::orch::ActiveTurnImages active(set.get());
  nimbus::orch::Transcript tr;
  const providers::imageparts::LoopImages loop(tr);
}

// The bench of 31 Oct: 14 of 62 photo turns died with HTTP 400 "not valid JSON". Once
// the upload queue was full, the turn's photo went inline while older photos rode their
// history message as kept files, and the bytes landed outside their JSON string. Both
// at once is the case; each alone was tested.
static void test_img_inline_photo_with_kept_files_is_valid_json() {
  keepOne("0123456789abcdef", "file_kept_a", 1000);
  keepOne("fedcba9876543210", "file_kept_b", 1000);
  harness_test::PhotoTurn fx;   // inline: uploadOnce is off, as with a full delete queue
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  const nimbus::orch::ActiveTurnImages active(fx.set.get());
  std::string conv, out, err;
  const std::string prompt = promptWithHistory({kPhotoRow});
  TEST_ASSERT_TRUE_MESSAGE(providers::orchTurnAnthropic(pd, conv, prompt, fx.text, out, err, &rig.ht, nullptr), err.c_str());
  TEST_ASSERT_EQUAL(1, (int)d.http.seen.size());
  const std::string& body = d.http.seen[0].body;
  JsonDocument doc;
  const DeserializationError e = deserializeJson(doc, body, DeserializationOption::NestingLimit(32));
  TEST_ASSERT_TRUE_MESSAGE(e == DeserializationError::Ok, body.substr(0, 400).c_str());
  TEST_ASSERT_TRUE(bodyHas(d, 0, ("\"data\":\"" + harness_test::b64Of(fx.a) + "\"").c_str()));
  TEST_ASSERT_TRUE(bodyHas(d, 0, ("\"data\":\"" + harness_test::b64Of(fx.b) + "\"").c_str()));
  TEST_ASSERT_TRUE(bodyHas(d, 0, "file_kept_a"));
  providers::imageparts::dropFileRefs();
}

// Nothing kept is left at the provider for long: every upload asks the provider to
// delete it by itself after kUploadExpiryS (so one a restart orphaned goes too); a kept
// file unused for an hour is deleted (exactly an hour is still kept); a refusal of a
// kept file deletes them all and the round is re-sent without them (once).
static void test_img_kept_files_are_never_left_behind() {
  {
    harness_test::PhotoTurn fx;
    fx.set->uploadOnce = true;
    FakeProviderDeps u;
    u.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_e1\"}"});
    u.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_e2\"}"});
    u.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
    bool ok = false;
    std::string err;
    antPhotoTurn(u, fx, "claude-haiku-5-5", ok, err);
    TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
    for (size_t i = 0; i < 2; ++i) {
      const std::string& body = u.http.seen[i].body;
      const size_t at = body.find("name=\"expires_in_seconds\"\r\n\r\n7200\r\n");
      TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, "the upload carries the provider-side expiry");
      TEST_ASSERT_TRUE(at < body.find("name=\"file\""));   // a form field before the file part
    }
    providers::imageparts::dropFileRefs();
  }
  {   // Lane E2-FIX610: engine 2's uploads ask for 30 days, engine 1's (above) for its 2 hours still
    harness_test::PhotoTurn fx;
    FakeProviderDeps u;
    u.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_e3\"}"});
    u.http.script.push_back({"api.anthropic.com", "/v1/files", 200, "{\"id\":\"file_e4\"}"});
    TEST_ASSERT_EQUAL(2, providers::uploadTurnPhotos(u.contract(), *fx.set));
    for (size_t i = 0; i < 2; ++i)
      TEST_ASSERT_TRUE(u.http.seen[i].body.find("name=\"expires_in_seconds\"\r\n\r\n2592000\r\n") != std::string::npos);
  }
  keepOne("0123456789abcdef", "file_kept", 1000);
  FakeProviderDeps d;
  auto pd = d.contract();
  const size_t queued0 = providers::pendingUploadDeletes();
  TEST_ASSERT_FALSE(providers::keptUploadsDue(1000 + providers::imageparts::kKeptUploadIdleMs));
  TEST_ASSERT_TRUE(providers::keptUploadsDue(1001 + providers::imageparts::kKeptUploadIdleMs));
  TEST_ASSERT_EQUAL(1, providers::tendKeptUploads(1001 + providers::imageparts::kKeptUploadIdleMs));
  TEST_ASSERT_EQUAL(0, (int)providers::imageparts::fileRefCount());
  TEST_ASSERT_EQUAL((int)queued0 + 1, (int)providers::pendingUploadDeletes());
  TEST_ASSERT_FALSE(providers::keptUploadsDue(2 * providers::imageparts::kKeptUploadIdleMs));

  // A refused kept file: deleted, the round re-sent without it.
  keepOne("0123456789abcdef", "file_gone", 5000);
  FakeProviderDeps r;
  r.http.script.push_back({"api.anthropic.com", "/v1/messages", 400,
                           "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":"
                           "\"messages.0.content.1.image.source.file_id: File not found: file_gone\"}}"});
  antHistoryTurn(r, promptWithHistory({kPhotoRow}));
  TEST_ASSERT_EQUAL(2, (int)r.http.seen.size());
  TEST_ASSERT_TRUE(bodyHas(r, 0, "file_gone"));
  TEST_ASSERT_FALSE(bodyHas(r, 1, "file_gone"));
  TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01", headerOf(r.http.seen[1], "anthropic-beta").c_str());
  TEST_ASSERT_EQUAL(0, (int)providers::imageparts::fileRefCount());
  TEST_ASSERT_EQUAL((int)queued0 + 2, (int)providers::pendingUploadDeletes());
  // Drain the queue (each id settles: deleted or already gone).
  const int left = (int)providers::pendingUploadDeletes();
  for (int i = 0; i < left; ++i) d.http.script.push_back({"api.anthropic.com", "/v1/files/", 404, "{}"});
  TEST_ASSERT_EQUAL(left, providers::deletePendingUploads(pd, left));
  TEST_ASSERT_EQUAL(0, (int)providers::pendingUploadDeletes());
}

// The same photo looked at twice in one turn is attached once: the second result says
// it is above, so its splice marker is never written twice (a marker left in the body
// would reach the provider as text and the request would be refused).
static void test_img_look_twice_attaches_the_photo_once() {
  harness_test::LookRig look;
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, antLookBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, antLookBody()});
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  bool ok = false;
  std::string err;
  antLookTurn(d, look, "claude-haiku-5-5", ok, err);
  TEST_ASSERT_TRUE_MESSAGE(ok, err.c_str());
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());
  TEST_ASSERT_EQUAL(2, look.looks);
  JsonDocument req;
  TEST_ASSERT_FALSE(deserializeJson(req, reqBody(d, 2), DeserializationOption::NestingLimit(64)));
  int images = 0;
  bool cached = false;
  harness_test::walkParts(req["messages"], "image", images, cached);
  TEST_ASSERT_EQUAL(1, images);
  TEST_ASSERT_EQUAL(1, (int)d.http.spliced[2].size());
  TEST_ASSERT_FALSE(bodyHas(d, 2, "nlook:"));
  TEST_ASSERT_EQUAL_STRING(
      "[image ref=00112233445566ff] The photo is shown above in this conversation: answer from what you see in it.",
      str(req["messages"][4]["content"][0]["content"]));
}

// The belt under the render rule: should the same look marker ever reach a body
// twice (a fold replay, a hand-built request), spliceAll cuts EVERY occurrence -
// a marker left in the body would reach the provider as text and be refused.
static void test_img_splice_all_cuts_every_occurrence_of_a_look_marker() {
  harness_test::LookRig look;
  nimbus::orch::TurnImages set;
  set.nonce = "l00k";
  nimbus::orch::LookedImage l;
  l.img.ref = look.ref;
  l.img.mime = "image/jpeg";
  l.img.bytes = look.photo.data();
  l.img.len = look.photo.size();
  l.img.tag = "[image ref=" + look.ref + "]";
  set.looked.push_back(l);
  const std::string marker = set.lookMarker(0);
  std::string body = "first result " + marker + " middle " + marker + " tail";
  agent::BodySplices sp;
  std::string err;
  TEST_ASSERT_TRUE(providers::imageparts::spliceAll(body, &set, false, sp, err));
  TEST_ASSERT_EQUAL(2, (int)sp.size());
  TEST_ASSERT_TRUE(body.find(marker) == std::string::npos);
  TEST_ASSERT_EQUAL_STRING("first result  middle  tail", body.c_str());
}

// A kept file belongs to the chat it was uploaded in: a label naming its ref in
// another chat's history attaches nothing (a member never sees the owner's photo by
// typing its label), and the owner's own chat still gets it.
static void test_img_kept_files_stay_in_their_chat() {
  providers::imageparts::setLoopChat("nb-owner");
  {
    auto set = std::unique_ptr<nimbus::orch::TurnImages>(new nimbus::orch::TurnImages());
    set->uploadOnce = true;
    nimbus::orch::TurnImage it;
    it.ref = "0123456789abcdef";
    it.fileId = "file_owner";
    it.fileHost = "anthropic";
    set->items.push_back(it);
    const nimbus::orch::ActiveTurnImages active(set.get());
    nimbus::orch::Transcript tr;
    const providers::imageparts::LoopImages loop(tr);
  }
  layout::PromptParts p = layout::split(promptWithHistory({kPhotoRow}));
  for (const char* chat : {"nb-member", "nb-owner"}) {
    providers::imageparts::setLoopChat(chat);
    JsonDocument doc;
    JsonArray msgs = doc.to<JsonArray>();
    layout::putAnthropicHistory(msgs, p);
    const int added = providers::imageparts::reattachHistory(msgs, msgs.size());
    TEST_ASSERT_EQUAL_MESSAGE(strcmp(chat, "nb-owner") == 0 ? 1 : 0, added, chat);
  }
  TEST_ASSERT_EQUAL_STRING("file_owner", providers::imageparts::fileRefFor("0123456789abcdef").c_str());
  providers::imageparts::setLoopChat("nb-member");
  TEST_ASSERT_EQUAL_STRING("", providers::imageparts::fileRefFor("0123456789abcdef").c_str());
  providers::imageparts::setLoopChat("");
  providers::imageparts::dropFileRefs();
}

// No photo in flight: the request is byte-for-byte the pre-R1 shape (the seeded
// message is one text block, nothing spliced).
static void test_r1_no_photos_no_change() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.anthropic.com", "/v1/messages", 200, finalToolBody()});
  auto pd = d.contract();
  pd.orchModel = [](const char*) { return std::string("claude-haiku-5-5"); };
  FakeProviderDeps::ToolRig rig;
  d.fillTools(rig);
  std::string conv, out, err;
  TEST_ASSERT_TRUE(providers::orchTurnAnthropic(pd, conv, "SYS", "USER", out, err, &rig.ht, nullptr));
  JsonDocument req;
  deserializeJson(req, reqBody(d, 0), DeserializationOption::NestingLimit(64));
  TEST_ASSERT_EQUAL(1, (int)req["messages"][0]["content"].size());
  TEST_ASSERT_EQUAL_STRING("USER", str(req["messages"][0]["content"][0]["text"]));
  TEST_ASSERT_TRUE(d.http.spliced[0].empty());
}

// Lane W: each round's cap comes from what it carries (RoundLoad: its body, and whether the
// DMA pool was short at round start so its slices will be paced). The same large round gets
// a smaller cap on a fragmented heap than on a healthy one, and the body carries exactly the
// cap outputCapFor gives that load.
static void test_caps_follow_the_round_load() {
  uint32_t caps[2] = {0, 0};
  for (int fragmented = 0; fragmented < 2; ++fragmented) {
    FakeProviderDeps d;
    d.http.script.push_back({"", "", 200, finalToolBody()});
    auto pd = d.contract();
    pd.orchModel = [](const char*) { return std::string("claude-sonnet-5-5"); };
    if (fragmented) pd.dmaLargestBlock = [] { return (uint32_t)4000; };
    else pd.dmaLargestBlock = [] { return (uint32_t)30000; };
    FakeProviderDeps::ToolRig rig;
    d.fillTools(rig);
    agent::layout::PromptParts parts;
    parts.split = true;
    parts.stat = "SYS";
    parts.dyn = "[NOW] 09:00";
    for (int i = 0; i < 18; ++i) {   // inside 85,000 B: a fragmented pool sends at v5.1.1's budget (A10)
      parts.history.push_back({true, "q " + std::to_string(i) + " " + std::string(2000, 'q')});
      parts.history.push_back({false, "a " + std::to_string(i) + " " + std::string(2000, 'a')});
    }
    const std::string ins = agent::layout::join(parts);
    nimbus::orch::Transcript tr;
    tr.addUser("hi");
    const nimbus::orch::HeadStep st = providers::antLoopStep(pd, ins, rig.ht, nullptr, tr)(true, {}, UINT32_MAX, "");
    TEST_ASSERT_TRUE_MESSAGE(st.ok, st.error.c_str());
    const providers::wire::RoundRecord& sent = providers::wire::lastRound();
    TEST_ASSERT_EQUAL((bool)fragmented, sent.load.fragmented);
    const providers::OutputCap cap = providers::outputCapFor("anthropic", "claude-sonnet-5-5", providers::RoundKind::ToolRound,
                                                             sent.roundMs, sent.load);
    TEST_ASSERT_TRUE(bodyHas(d, 0, ("\"max_tokens\":" + std::to_string(cap.maxTokens)).c_str()));
    caps[fragmented] = cap.maxTokens;
  }
  char msg[96];
  std::snprintf(msg, sizeof msg, "healthy %u, fragmented %u", (unsigned)caps[0], (unsigned)caps[1]);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE_MESSAGE(caps[1] < caps[0], msg);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fold_request_has_its_own_budget_and_no_tool);
  RUN_TEST(test_fold_cut_is_retried_with_more_room);
  RUN_TEST(test_single_shot_prose_answer_is_accepted);
  RUN_TEST(test_single_shot_request_shape);
  RUN_TEST(test_nullable_enum_anyof_in_schema_source);
  RUN_TEST(test_single_shot_parse_usage_and_marker);
  RUN_TEST(test_error_mapping);
  RUN_TEST(test_loop_round2_body_rendered_from_transcript);
  RUN_TEST(test_loop_echoes_assistant_with_tool_use);
  RUN_TEST(test_loop_replays_thinking_blocks_unchanged);
  RUN_TEST(test_orch_turn_tool_requires_only_reply);
  RUN_TEST(test_loop_replay_with_room_is_append_only);
  RUN_TEST(test_loop_stall_echoed_on_the_unforced_final_round);
  RUN_TEST(test_loop_prose_final_accepted_only_on_the_final_round);
  RUN_TEST(test_loop_prose_is_the_reply_requests_equal_tool_rounds_plus_one);
  RUN_TEST(test_loop_prose_is_the_reply_keeps_the_empty_stall);
  RUN_TEST(test_loop_prose_is_the_reply_keeps_its_one_correction);
  RUN_TEST(test_loop_max_tokens_cut_retries_then_fails_loud);
  RUN_TEST(test_loop_sibling_after_orch_turn_is_dispatched_once);
  RUN_TEST(test_loop_step_carries_sibling_after_orch_turn);
  RUN_TEST(test_loop_step_first_orch_turn_wins);
  RUN_TEST(test_loop_call_cut_by_max_tokens_never_runs);
  RUN_TEST(test_loop_cut_orch_turn_is_retried_not_accepted);
  RUN_TEST(test_sub_dispatch_full_chain_and_caches);
  RUN_TEST(test_sub_dispatch_stale_404_clears_caches);
  RUN_TEST(test_sub_unsafe_model_name_falls_back);
  RUN_TEST(test_sub_a_non_owner_sub_agent_never_reuses_the_owners_agent);
  RUN_TEST(test_sub_poll_states);
  RUN_TEST(test_cum514_artifact_drops_the_narration);
  RUN_TEST(test_cum514_artifact_keeps_what_follows_the_report);
  RUN_TEST(test_cum514_artifact_keeps_a_long_earlier_section);
  RUN_TEST(test_cum514_short_report_still_drops_notes);
  RUN_TEST(test_sub_cancel_sends_interrupt);
  RUN_TEST(test_r1_images_ride_the_newest_user_message);
  RUN_TEST(test_r1_anthropic_uploads_once_and_references_file_ids);
  RUN_TEST(test_r1_upload_delete_retries_only_transient_failures);
  RUN_TEST(test_r1_failed_upload_falls_back_inline);
  RUN_TEST(test_r1_upload_boundary_is_not_in_the_bytes);
  RUN_TEST(test_r1_model_without_image_input_reads_transcriptions);
  RUN_TEST(test_r1_refused_images_are_resent_as_transcriptions);
  RUN_TEST(test_shown_follows_the_host_in_use);
  RUN_TEST(test_r1_single_shot_reads_transcriptions);
  RUN_TEST(test_r1_no_photos_no_change);
  RUN_TEST(test_img_look_returns_the_pixels_in_the_tool_result);
  RUN_TEST(test_img_look_blind_host_reads_the_answer_once);
  RUN_TEST(test_img_failover_from_a_blind_host_still_sends_the_pixels);
  RUN_TEST(test_img_reattach_rides_the_history_message_with_a_stable_prefix);
  RUN_TEST(test_img_history_prefix_is_append_only_except_across_a_fold);
  RUN_TEST(test_img_inline_photo_with_kept_files_is_valid_json);
  RUN_TEST(test_img_kept_files_are_never_left_behind);
  RUN_TEST(test_img_look_twice_attaches_the_photo_once);
  RUN_TEST(test_img_splice_all_cuts_every_occurrence_of_a_look_marker);
  RUN_TEST(test_img_look_render_attaches_each_photo_once_in_every_dialect);
  RUN_TEST(test_img_file_ids_never_leave_a_marker_on_another_host);
  RUN_TEST(test_img_kept_files_stay_in_their_chat);
  RUN_TEST(test_caps_follow_the_round_load);
  UNITY_END();
  return 0;
}
