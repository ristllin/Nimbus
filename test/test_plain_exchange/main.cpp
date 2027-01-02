// One exchange of the plain engine (lane RB-EX, PRD section 7): the checked body writer,
// the output cap, the body budget, the retry policy per error class, cut handling and the
// qualification rule for fallback and ladder targets. Every fault is injected through the
// scripted provider at the transport seam, with a scripted clock, so "inside the wall
// clock" is measured, not assumed.
#include <ArduinoJson.h>
#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "../../lib/harness/src/providers/image_parts.h"
#include "../../lib/harness/src/providers/plain_body.h"
#include "../support/recorded_models.h"
#include "../support/scripted_provider/scripted_provider.h"
#include "nimbus/harness/platform.h"
#include "nimbus/harness/plain/chat_binding.h"   // fallbackClassOf (E2-Z6 G34)
#include "nimbus/harness/plain/exchange.h"
#include "nimbus/harness/plain/route.h"
#include "nimbus/orch/psram_alloc.h"
#include "nimbus/orch/spend_guard.h"     // unansweredEstimate (E2-UNA1)
#include "nimbus/orch/usage_ledger.h"    // its price
#include "nimbus/orch/wire_limits.h"
#include "nimbus/tg_html.h"
#include "nimbus/utf8.h"

namespace sp = harness_test::scripted;
namespace plain = agent::plain;
namespace body = agent::plain::body;
namespace hq = nimbus::orch::headqual;
using plain::ExchangeErr;

namespace {

// ---- a scripted clock ----------------------------------------------------------------
uint32_t gClock = 0;
agent::Platform gPlatform;

// ---- a minimal Anthropic-shaped wire for the tests --------------------------------------
// It renders the owner text (shortened by the test ladder's rung) through the checked
// writer, and parses the scripted provider's Anthropic answers.
struct LadderState {
  int rung = 0;            // each rung halves the text
  int climbsAsked = 0;
  int refusedAsked = 0;
  int maxRungs = 3;
  std::vector<plain::ClimbAsk> asks;   // what each climb was told
  std::vector<plain::ClimbAsk> lastAsks;   // E2-CURG: the asks of the last rung
  int lastRungs = 0;                       // how many of them it can answer
};

struct TestWire : plain::WireCodec {
  std::string text = "Hello there.";
  const LadderState* ladder = nullptr;
  std::string forcedBody;   // non-empty: rendered as is (a wire that breaks the rules)
  int copies = 1;           // the owner text sent as this many messages
  const std::string* photo = nullptr;   // sent as bytes after the texts
  mutable int renders = 0;
  int failFromRender = 0;   // > 0: that render and every later one fails
  plain::Dialect dialect() const override { return plain::Dialect::AnthropicMessages; }

  plain::Status render(const plain::RenderInput& in, agent::HttpRequest& out) const override {
    if (failFromRender && ++renders >= failFromRender) return plain::Status::fail(plain::Err::TooLarge, "test render");
    out.method = "POST";
    out.host = in.head->host;
    out.path = "/v1/messages";
    out.headers.push_back({"x-api-key", in.head->key ? in.head->key() : std::string()});
    if (!forcedBody.empty()) {
      out.body = forcedBody;
      return plain::Status::success();
    }
    std::string t = text;
    for (int r = ladder ? ladder->rung : 0; r > 0; --r) t.resize(t.size() / 2);
    body::BodyWriter w(out.body, &out.splices);
    w.beginObject().key("model").str(in.turn->model);
    if (in.maxTokens) w.key("max_tokens").unum(in.maxTokens);
    if (!in.head->effort.empty()) w.key("output_config").beginObject().key("effort").str(in.head->effort).endObject();
    w.key("messages").beginArray();
    for (int i = 0; i < copies; ++i) w.beginObject().key("role").str("user").key("content").str(t).endObject();
    if (photo) {
      w.beginObject().key("role").str("user").key("content").beginStr();
      w.splice(reinterpret_cast<const uint8_t*>(photo->data()), photo->size()).endStr().endObject();
    }
    w.endArray();
    w.endObject();
    return w.status();
  }

  plain::Status parse(const agent::HttpResponse& in, plain::ParsedStep& out) const override {
    JsonDocument doc;
    if (deserializeJson(doc, in.body) || !doc["content"].is<JsonArrayConst>())
      return plain::Status::fail(plain::Err::InvalidArgument, "test parse");
    for (JsonObjectConst b : doc["content"].as<JsonArrayConst>()) {
      const std::string type = b["type"] | "";
      if (type == "text") out.text += b["text"] | "";
      if (type == "tool_use") {
        plain::ToolCall c;
        c.id = b["id"] | "";
        c.name = b["name"] | "";
        serializeJson(b["input"], c.argsJson);
        out.calls.push_back(c);
      }
    }
    const std::string stop = doc["stop_reason"] | "";
    out.stop = stop == "max_tokens" ? plain::StopReason::MaxTokens
               : stop == "model_context_window_exceeded" ? plain::StopReason::Context
               : stop == "tool_use" ? plain::StopReason::ToolUse
               : stop == "refusal"  ? plain::StopReason::Refusal
                                    : plain::StopReason::EndTurn;
    out.usage.maxRequestIn = out.usage.promptTokens = doc["usage"]["input_tokens"] | 0;
    out.usage.completionTokens = doc["usage"]["output_tokens"] | 0;
    return plain::Status::success();
  }
};

// One exchange's world: the model, the wire, the turn, the head.
struct Rig {
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  TestWire wire;
  LadderState ladder;
  plain::TurnCtx turn;
  plain::HeadEndpoint head;
  plain::SystemBlocks system;
  std::vector<plain::ToolSpec> tools;
  plain::RenderInput in;
  plain::ExchangeRequest req;
  plain::ExchangeResult out;

  explicit Rig(const char* host = "anthropic", const char* model_ = "claude-sonnet-5-5") {
    gClock = 1000;
    model.clock = &gClock;
    turn.host = host;
    turn.model = model_;
    head.host = std::string(host) == "anthropic" ? "api.anthropic.com" : std::string(host) == "openai" ? "api.openai.com" : "router.example";
    head.routed = std::string(host) == "cumulo";
    head.effort = "medium";
    head.key = [] { return std::string("test-key"); };
    wire.ladder = &ladder;
    in.turn = &turn;
    in.head = &head;
    in.system = &system;
    in.tools = &tools;
    req.wire = &wire;
    req.render = &in;
    req.timeoutMs = 120000;
    req.deadlineMs = 240000;
    req.bodyCap = 60000;
    req.climb = [this](const plain::ClimbAsk& ask) {
      if (ask.lastRung) {   // E2-CURG: asked when nothing else is left; this rig has nothing there unless a case says so
        ladder.lastAsks.push_back(ask);
        if (ladder.lastRungs <= 0) return false;
        --ladder.lastRungs;
        ++ladder.rung;
        return true;
      }
      ladder.asks.push_back(ask);
      if (ask.why == plain::Climb::Refused) ++ladder.refusedAsked;
      else ++ladder.climbsAsked;
      if (ladder.rung >= ladder.maxRungs) return false;
      ++ladder.rung;
      return true;
    };
  }
  plain::Status run() {
    plain::ExchangeDeps deps;
    deps.transport = &model;
    deps.platform = &gPlatform;
    return plain::runExchange(deps, req, out);
  }
  uint32_t sentMaxTokens(size_t i) const { return model.requests()[i].view.maxTokens; }
};

void expectOk(const plain::Status& st) {
  TEST_ASSERT_TRUE_MESSAGE(st.ok(), (std::string(nimbus::orch::tx::errSlug(st.err)) + " at " + st.where).c_str());
}

// An error ends in one plain line: a status line, one line of text, no em dash.
void expectOnePlainLine(const plain::ExchangeResult& r) {
  TEST_ASSERT_TRUE(r.status != plain::StatusLine::None);
  TEST_ASSERT_FALSE(r.errorLine.empty());
  TEST_ASSERT_TRUE_MESSAGE(r.errorLine.find('\n') == std::string::npos, r.errorLine.c_str());
  TEST_ASSERT_TRUE_MESSAGE(r.errorLine.find("\xE2\x80\x94") == std::string::npos, r.errorLine.c_str());
  TEST_ASSERT_TRUE(nimbus::utf8Valid(r.errorLine));
}

sp::Step slow(sp::Step s, uint32_t ms) {
  s.takesMs = ms;
  return s;
}

}  // namespace

void setUp() {
  gClock = 1000;
  gPlatform.nowMs = [] { return gClock; };
  gPlatform.delayMs = [](uint32_t ms) { gClock += ms; };
}
void tearDown() {}

// ======================================================================================
// The checked body writer
// ======================================================================================

static bool parsesAs(const std::string& json, JsonDocument& doc) {
  return !deserializeJson(doc, json, DeserializationOption::NestingLimit(64));
}

// Every byte under 0x20, '"' and '\\' is escaped; a strict parser reads the text back.
static void test_writer_escapes_every_control_byte() {
  std::string s;
  for (int c = 0; c < 0x80; ++c) s += (char)c;
  std::string out;
  body::BodyWriter w(out);
  w.beginObject().key("t").str(s).endObject();
  expectOk(w.status());
  for (unsigned char c : out) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20, "a raw control byte reached the body");
  TEST_ASSERT_TRUE(out.find("\\u0000\\u0001") != std::string::npos);
  JsonDocument doc;
  TEST_ASSERT_TRUE(parsesAs(out, doc));
  TEST_ASSERT_TRUE(doc["t"].as<std::string>() == s);
}

// Invalid UTF-8 in any string value is repaired before it is written.
static void test_writer_repairs_invalid_utf8() {
  const char* bad[] = {"\xC3", "a\xE2\x82", "\xED\xA0\x80 surrogate", "\xF5 high", "\xC0\xAF overlong", "ok \xFF"};
  for (const char* b : bad) {
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().str(b, std::strlen(b), body::Over::Clip).str(std::string(b), body::Over::Refuse).endArray();
    expectOk(w.status());
    TEST_ASSERT_TRUE_MESSAGE(nimbus::utf8Valid(out), b);
    TEST_ASSERT_EQUAL(2, (int)w.stats().repaired);
  }
}

// A string over the guard: Refuse fails the writer, Clip cuts on a character boundary with
// the note inside the guard, after the repair. Swept around the guard with multi-byte text.
static void test_writer_guard_refuses_or_clips_utf8_safely() {
  const size_t g = nimbus::orch::kJsonStrGuard;
  for (size_t extra = 0; extra < 9; ++extra) {
    std::string s(g - 4, 'a');
    for (size_t i = 0; i < extra; ++i) s += "\xE2\x82\xAC";   // the euro sign, three bytes
    if (extra == 8) s += "\xE2\x82";                           // and a torn tail
    std::string refused;
    body::BodyWriter r(refused);
    r.beginArray().str(s).endArray();
    if (s.size() > g) {
      TEST_ASSERT_TRUE(r.status().err == plain::Err::TooLarge);
    } else {
      expectOk(r.status());
    }
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().str(s, body::Over::Clip).endArray();
    expectOk(w.status());
    TEST_ASSERT_TRUE(nimbus::utf8Valid(out));
    JsonDocument doc;
    TEST_ASSERT_TRUE(parsesAs(out, doc));
    const std::string back = doc[0] | "";
    TEST_ASSERT_TRUE_MESSAGE(back.size() <= g, "a clipped string is over the guard");
    TEST_ASSERT_TRUE(w.stats().longest <= g);
    if (s.size() > g) {
      TEST_ASSERT_TRUE(back.find("[cut: kept ") != std::string::npos);
      TEST_ASSERT_EQUAL(1, (int)w.stats().clipped);
    }
  }
}

// Structure misuse is refused and sticky; output of a well-formed sequence parses.
static void test_writer_structure_rules() {
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject().str("no key");
    TEST_ASSERT_TRUE(w.status().err == plain::Err::InvalidArgument);
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().key("k");
    TEST_ASSERT_FALSE(w.ok());
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject().key("a\"b");
    TEST_ASSERT_FALSE(w.ok());
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject().endArray();
    TEST_ASSERT_FALSE(w.ok());
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject();
    TEST_ASSERT_FALSE(w.status().ok());   // unfinished
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.null().null();
    TEST_ASSERT_FALSE(w.ok());   // two top-level values
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject().key("n").num(-5).key("u").unum(7).key("b").boolean(true).key("z").null();
    w.key("a").beginArray().str("x").beginObject().endObject().beginArray().endArray().endArray().endObject();
    expectOk(w.status());
    TEST_ASSERT_EQUAL_STRING(R"({"n":-5,"u":7,"b":true,"z":null,"a":["x",{},[]]})", out.c_str());
  }
}

// A stored fragment: compacted, its strings escaped and guarded, refused unless it is one
// balanced object or array.
static void test_writer_raw_fragments() {
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginObject().key("s").raw("{ \"a\" : [1, 2],\n \"b\": \"x\ty\" }").endObject();
    expectOk(w.status());
    TEST_ASSERT_EQUAL_STRING(R"({"s":{"a":[1,2],"b":"x\ty"}})", out.c_str());
  }
  const char* bad[] = {"{", "{\"a\":1}}", "{\"a\":1} {}", "\"str\"", "12", "", "{\"a\":\"open}", "[1]x",
                       "{\"a\":\"\\\n\"}", "{\"a\":\"\\q\"}", "{\"a\":\"\\u12\"}", "{]", "[}", "{abc , : }", "[1,]",
                       "{\"a\" 1}", "[01]", "[-]", "[1.]", "[1e]", "[tru]", "{\"a\":1,}", "[,1]", "{1:2}"};
  for (const char* b : bad) {
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().raw(b);
    TEST_ASSERT_FALSE_MESSAGE(w.ok(), b);
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().raw(" {\"a\" : [true, false, null, -1.5e+3, 0, \"\\u00e9\\n\\/\"], \"b\":{}} ").endArray();
    expectOk(w.status());
    TEST_ASSERT_EQUAL_STRING(R"([{"a":[true,false,null,-1.5e+3,0,"\u00e9\n\/"],"b":{}}])", out.c_str());
  }
  {   // a \uXXXX counts the bytes it decodes to: 9,000 of them are 9,000 bytes, not 63,000
    std::string esc = "{\"t\":\"";
    for (int i = 0; i < 9000; ++i) esc += "\\u0041";
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().raw(esc + "\"}").endArray();
    expectOk(w.status());
    TEST_ASSERT_TRUE(body::detail::stringsWithinGuard(out, nimbus::orch::kJsonStrGuard));
    std::string atGuard = "\"";
    for (size_t i = 0; i < nimbus::orch::kJsonStrGuard; ++i) atGuard += "\\u0041";
    TEST_ASSERT_TRUE(body::detail::stringsWithinGuard(atGuard + "\"", nimbus::orch::kJsonStrGuard));
    TEST_ASSERT_FALSE(body::detail::stringsWithinGuard(atGuard + "a\"", nimbus::orch::kJsonStrGuard));
    TEST_ASSERT_FALSE(body::detail::stringsWithinGuard(atGuard + "\\u00e9\"", nimbus::orch::kJsonStrGuard + 1));
  }
  {
    std::string big = "{\"t\":\"" + std::string(nimbus::orch::kJsonStrGuard + 1, 'x') + "\"}";
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().raw(big);
    TEST_ASSERT_TRUE(w.status().err == plain::Err::TooLarge);
  }
  {
    std::string out;
    body::BodyWriter w(out);
    w.beginArray().raw("{\"t\":\"a\xC3\"}").endArray();
    expectOk(w.status());
    TEST_ASSERT_TRUE(nimbus::utf8Valid(out));
  }
}

// A string in pieces with a photo spliced in: the splice sits at its offset inside the
// string, the guard counts only the text, and the materialized body parses.
static void test_writer_pieces_and_splices() {
  static const uint8_t png[] = {0x89, 'P', 'N', 'G', 1, 2, 3, 4, 5};
  agent::HttpRequest req;
  body::BodyWriter w(req.body, &req.splices);
  w.beginObject().key("data").beginStr().part("pre:").splice(png, sizeof(png)).part(":post").endStr();
  w.key("stamp").beginStr().part("[Tue 17 Nov 2026 13:02] ").part("hi\n").endStr().endObject();
  expectOk(w.status());
  TEST_ASSERT_EQUAL(1, (int)req.splices.size());
  JsonDocument doc;
  TEST_ASSERT_TRUE(parsesAs(agent::materializeBody(req), doc));
  TEST_ASSERT_EQUAL_STRING("pre:iVBORwECAwQF:post", doc["data"] | "");
  TEST_ASSERT_EQUAL_STRING("[Tue 17 Nov 2026 13:02] hi\n", doc["stamp"] | "");
  // invalid UTF-8 in the pieces is repaired, around a splice too
  agent::HttpRequest torn;
  body::BodyWriter t(torn.body, &torn.splices);
  t.beginArray().beginStr().part("a\xC3").splice(png, 3).part("\xE2\x82").endStr().beginStr(body::Over::Clip).part("\xFF").endStr().endArray();
  expectOk(t.status());
  TEST_ASSERT_TRUE(nimbus::utf8Valid(torn.body));
  TEST_ASSERT_EQUAL(3, (int)t.stats().repaired);
  // a splice outside a string, or without a splice list, is refused
  std::string out;
  body::BodyWriter none(out);
  none.beginArray().beginStr().splice(png, sizeof(png));
  TEST_ASSERT_FALSE(none.ok());
  // a spliced string's text over the guard is refused, never clipped
  agent::HttpRequest big;
  body::BodyWriter b(big.body, &big.splices);
  b.beginArray().beginStr(body::Over::Clip).part(std::string(nimbus::orch::kJsonStrGuard, 'x')).splice(png, 3).part("y").endStr();
  TEST_ASSERT_TRUE(b.status().err == plain::Err::TooLarge);
}

// Random structures of random byte strings: the body is always valid UTF-8 JSON with no
// string over the guard, and the same calls give the same bytes.
static void test_writer_random_bodies_parse_and_are_stable() {
  uint32_t seed = 12345;
  auto rnd = [&seed](uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) % n;
  };
  for (int iter = 0; iter < 200; ++iter) {
    const uint32_t s0 = seed;
    std::string outs[2];
    for (int pass = 0; pass < 2; ++pass) {
      seed = s0;
      body::BodyWriter w(outs[pass]);
      w.beginObject();
      const uint32_t keys = rnd(6) + 1;
      for (uint32_t k = 0; k < keys; ++k) {
        w.key(k % 2 ? "a" : "b");
        std::string s;
        const uint32_t len = rnd(3) == 0 ? nimbus::orch::kJsonStrGuard - 2 + rnd(8) : rnd(64);
        for (uint32_t i = 0; i < len; ++i) s += (char)rnd(256);
        w.str(s, body::Over::Clip);
      }
      w.endObject();
      expectOk(w.status());
    }
    TEST_ASSERT_TRUE(outs[0] == outs[1]);
    TEST_ASSERT_TRUE(nimbus::utf8Valid(outs[0]));
    JsonDocument doc;
    TEST_ASSERT_TRUE(parsesAs(outs[0], doc));
    for (JsonPairConst kv : doc.as<JsonObjectConst>())
      TEST_ASSERT_TRUE(std::strlen(kv.value().as<const char*>()) <= nimbus::orch::kJsonStrGuard);
  }
}

// ======================================================================================
// One exchange
// ======================================================================================

static void test_inputs_are_checked() {
  plain::ExchangeResult r;
  const plain::Status st = plain::runExchange({}, {}, r);
  TEST_ASSERT_TRUE(st.err == plain::Err::InvalidArgument);
  Rig rig;
  rig.req.deadlineMs = 0;
  TEST_ASSERT_TRUE(rig.run().err == plain::Err::InvalidArgument);
  Rig rig2;
  rig2.req.wire = nullptr;
  TEST_ASSERT_TRUE(rig2.run().err == plain::Err::InvalidArgument);
  TEST_ASSERT_EQUAL(0, (int)rig.model.requests().size() + (int)rig2.model.requests().size());
}

// Lane E2-STACK2: the exchange's state lives in the working set, not on the stack. When that
// allocation fails the exchange says so and sends nothing; the state is given back on success.
static void* gNoMemory(std::size_t) { return nullptr; }
static int gLive = 0;
static void* gCounting(std::size_t n) {
  ++gLive;
  return std::malloc(n);
}
static void gCountingFree(void* p) {
  if (p) --gLive;
  std::free(p);
}
static void test_the_exchange_state_is_allocated_and_given_back() {
  Rig rig;
  rig.model.push(sp::say("It is sunny."));
  nimbus::orch::setWorkingAllocators(gNoMemory, nullptr);
  const plain::Status st = rig.run();
  nimbus::orch::setWorkingAllocators(nullptr, nullptr);
  TEST_ASSERT_TRUE(st.err == plain::Err::TooLarge);
  TEST_ASSERT_EQUAL_STRING("plain::runExchange.noMemory", st.where);
  TEST_ASSERT_EQUAL(0, (int)rig.model.requests().size());
  Rig ok;
  ok.model.push(sp::say("It is sunny."));
  gLive = 0;
  nimbus::orch::setWorkingAllocators(gCounting, gCountingFree);
  const plain::Status st2 = ok.run();
  nimbus::orch::setWorkingAllocators(nullptr, nullptr);
  expectOk(st2);
  TEST_ASSERT_EQUAL(0, gLive);
  TEST_ASSERT_EQUAL_STRING("It is sunny.", ok.out.step.text.c_str());
}

static void test_a_plain_answer_is_one_request() {
  Rig rig;
  rig.model.push(sp::say("It is sunny."));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL_STRING("It is sunny.", rig.out.step.text.c_str());
  TEST_ASSERT_EQUAL(1, rig.out.requests);
  TEST_ASSERT_EQUAL(0, rig.out.retries);
  TEST_ASSERT_TRUE(rig.out.status == plain::StatusLine::None);
  TEST_ASSERT_TRUE(rig.out.errorLine.empty());
  TEST_ASSERT_EQUAL(rig.model.requests()[0].body.size(), rig.out.requestBytes);
  std::string why;
  TEST_ASSERT_TRUE_MESSAGE(rig.model.verify(why), why.c_str());
}

// The output cap is main's load-aware cap for the real body: sent on a capped host, it
// shrinks when the turn has less time left, and an uncapped host sends none.
// A custom host that speaks the Messages API sends an output cap (the API requires max_tokens):
// Anthropic's table for its model; another dialect's custom host keeps its own (none).
static void test_a_custom_messages_host_sends_an_output_cap() {
  Rig custom("custom");
  custom.model.push(sp::say("ok"));
  expectOk(custom.run());
  TEST_ASSERT_TRUE(custom.out.err == ExchangeErr::None);
  TEST_ASSERT_TRUE(custom.sentMaxTokens(0) > 0);
  Rig anthropic;
  anthropic.model.push(sp::say("ok"));
  expectOk(anthropic.run());
  TEST_ASSERT_EQUAL(anthropic.sentMaxTokens(0), custom.sentMaxTokens(0));
  Rig chat("custom");
  chat.turn.dialect = plain::Dialect::ChatCompletions;
  chat.model = sp::ScriptedProvider{sp::Dialect::Chat};
  chat.model.clock = &gClock;
  chat.model.push(sp::say("ok"));
  expectOk(chat.run());
  TEST_ASSERT_EQUAL(0, (int)chat.out.maxTokens);
}

// ---- lane E2-R4a: the route and the pre-flight ---------------------------------------------------------

// A routed Claude head (the router's host, a bare or prefixed selector) is its Anthropic upstream's: a
// real output cap (before the route every routed Claude request carried 0 and the codec refused it),
// the deadline header, the router's path and the bearer key.
static void test_a_routed_claude_head_gets_a_cap_and_the_deadline_header() {
  for (const char* model : {"claude-sonnet-5-5", "anthropic/claude-sonnet-5-5"}) {
    Rig r("cumulo", model);
    r.model.push(sp::say("ok"));
    expectOk(r.run());
    TEST_ASSERT_TRUE_MESSAGE(r.out.err == ExchangeErr::None, model);
    TEST_ASSERT_TRUE_MESSAGE(r.sentMaxTokens(0) > 0, model);
    uint32_t deadline = 0;
    for (const auto& h : r.model.requests()[0].req.headers)
      if (h.first == "x-cumulo-deadline-ms") deadline = (uint32_t)std::atol(h.second.c_str());
    TEST_ASSERT_TRUE_MESSAGE(deadline > 0 && deadline + 5000 <= 90000, model);   // the routed ceiling less 5 s
    plain::Route route;
    expectOk(plain::resolveRoute(r.head, r.turn, route));
    TEST_ASSERT_EQUAL_STRING("anthropic", route.provider.c_str());
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-5-5", route.model.c_str());
    TEST_ASSERT_EQUAL_STRING("/router/anthropic/v1/messages", route.path.c_str());
    TEST_ASSERT_TRUE(route.auth == nimbus::orch::caps::Auth::Bearer && route.routed && route.bodyCap > 0);
  }
  Rig direct;   // a direct head carries no deadline header
  direct.model.push(sp::say("ok"));
  expectOk(direct.run());
  for (const auto& h : direct.model.requests()[0].req.headers) TEST_ASSERT_TRUE(h.first != "x-cumulo-deadline-ms");
}

// A full window (StopReason::Context) climbs one rung and is sent once more, never cut-retried; full
// again, or no rung left, the kept answer is delivered as a cut whose calls never run.
static void test_a_full_window_climbs_one_rung_instead_of_the_cut_retry() {
  auto full = [] {
    sp::Step s = sp::call("ledger_write", R"({"day":"2026-11-24"})", "Logging");
    s.finish = sp::Finish::Context;
    return s;
  };
  Rig climbs;
  climbs.model.push(full());
  climbs.model.push(sp::say("done"));
  expectOk(climbs.run());
  TEST_ASSERT_TRUE(climbs.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL(2, (int)climbs.model.requests().size());
  TEST_ASSERT_EQUAL(1, climbs.ladder.refusedAsked);
  TEST_ASSERT_FALSE(climbs.out.cutRetried);
  TEST_ASSERT_EQUAL_STRING("done", climbs.out.step.text.c_str());
  for (int rungs : {3, 0}) {   // full twice; no rung to climb
    Rig r;
    r.ladder.maxRungs = rungs;
    r.model.push(full());
    r.model.push(full());
    expectOk(r.run());
    TEST_ASSERT_TRUE(r.out.err == ExchangeErr::Cut);
    TEST_ASSERT_EQUAL(rungs ? 2 : 1, (int)r.model.requests().size());
    TEST_ASSERT_FALSE(r.out.cutRetried);
    TEST_ASSERT_EQUAL(1, (int)r.out.step.calls.size());
    TEST_ASSERT_FALSE(r.out.step.calls[0].complete);
  }
}

// A caller's read window above the route's is lowered to it; a shorter one stands.
static void test_a_timeout_above_the_read_window_is_lowered() {
  for (uint32_t asked : {600000u, 30000u}) {
    Rig r;
    r.req.timeoutMs = asked;
    r.req.deadlineMs = 900000;
    r.model.push(sp::say("ok"));
    expectOk(r.run());
    TEST_ASSERT_EQUAL_UINT32(asked < 120000 ? asked : 120000, r.model.requests()[0].req.timeoutMs);
  }
}

// A 400 that names a refused optional field is resent once without it, and the pre-flight records what
// it left out; the boot's memory keeps the next exchange from asking again.
static void test_a_refused_field_is_resent_once_without_it() {
  const char* refused =
      R"({"type":"error","error":{"type":"invalid_request_error","message":"Unsupported parameter: 'effort' is not supported with this model."}})";
  nimbus::orch::caps::RefusedFields mem;
  Rig r;
  r.model.push(sp::raw(400, refused));
  r.model.push(sp::say("ok"));
  plain::ExchangeDeps deps;
  deps.transport = &r.model;
  deps.platform = &gPlatform;
  deps.refused = &mem;
  expectOk(plain::runExchange(deps, r.req, r.out));
  TEST_ASSERT_TRUE(r.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL(2, (int)r.model.requests().size());
  TEST_ASSERT_TRUE(r.model.requests()[0].body.find("\"effort\"") != std::string::npos);
  TEST_ASSERT_TRUE(r.model.requests()[1].body.find("\"effort\"") == std::string::npos);
  TEST_ASSERT_EQUAL(plain::dropped::kEffort, r.out.dropped);
  TEST_ASSERT_EQUAL(plain::dropped::kEffort, r.out.ref.dropped);
  Rig again;   // the same refusal twice is one resend, never a loop
  for (int i = 0; i < 3; ++i) again.model.push(sp::raw(400, refused));
  expectOk(again.run());
  TEST_ASSERT_EQUAL(2, (int)again.model.requests().size());
  TEST_ASSERT_TRUE(again.out.err == ExchangeErr::Other);
}

// Lane E2-MDL1: the recorded refusal of a thinking setting names effort in its advice. The request goes again with its
// effort, and the boot's memory switches the thinking setting off and nothing else.
static void test_a_refused_thinking_setting_keeps_the_effort() {
  const std::string refused = recorded::readFixture("test/support/fixtures/anthropic_wire_2026-12/error_disabled_refused.json");
  nimbus::orch::caps::RefusedFields mem;
  Rig r("anthropic", "claude-haiku-5-5");
  r.model.push(sp::raw(400, refused));
  r.model.push(sp::say("ok"));
  plain::ExchangeDeps deps;
  deps.transport = &r.model;
  deps.platform = &gPlatform;
  deps.refused = &mem;
  expectOk(plain::runExchange(deps, r.req, r.out));
  TEST_ASSERT_TRUE(r.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL(2, (int)r.model.requests().size());
  TEST_ASSERT_TRUE(r.model.requests()[1].body.find("\"effort\"") != std::string::npos);
  TEST_ASSERT_EQUAL_UINT16(nimbus::orch::caps::refused::kThinking,
                           mem.fieldsFor(nimbus::orch::caps::Slot::Anthropic, "claude-haiku-5-5", false));
}

// No codec is asked for an output cap of 0 on a row that requires one; a caller's ceiling clamps it.
static void test_a_required_cap_is_never_zero_and_a_ceiling_clamps_it() {
  plain::Route route;
  Rig r;
  expectOk(plain::resolveRoute(r.head, r.turn, route));
  plain::PreflightState own;
  plain::RenderInput in = r.in;
  in.maxTokens = 0;
  TEST_ASSERT_EQUAL(0, plain::preflight(route, 0, own, in));
  TEST_ASSERT_TRUE(in.maxTokens > 0);
  TEST_ASSERT_TRUE(in.route == &route);
  in = r.in;
  in.maxTokens = 32000;
  TEST_ASSERT_EQUAL(plain::dropped::kCapClamped, plain::preflight(route, 4096, own, in));
  TEST_ASSERT_EQUAL_UINT32(4096, in.maxTokens);
  Rig ceiling;
  ceiling.req.capCeiling = 4096;
  ceiling.model.push(sp::say("ok"));
  expectOk(ceiling.run());
  TEST_ASSERT_EQUAL_UINT32(4096, ceiling.sentMaxTokens(0));
}

static void test_the_output_cap_fits_the_body_and_the_time() {
  Rig full;
  full.model.push(sp::say("a"));
  expectOk(full.run());
  const uint32_t roomy = full.sentMaxTokens(0);
  TEST_ASSERT_TRUE(roomy > 0);
  TEST_ASSERT_EQUAL(roomy, full.out.maxTokens);
  Rig late;
  late.req.deadlineMs = 20000;
  late.model.push(sp::say("a"));
  expectOk(late.run());
  TEST_ASSERT_TRUE_MESSAGE(late.sentMaxTokens(0) < roomy, "the cap ignored the time left");
  Rig open("openai", "gpt-5.6-luna");
  open.model.push(sp::say("a"));
  expectOk(open.run());
  TEST_ASSERT_EQUAL(0, (int)open.sentMaxTokens(0));
  // a caller's maxTokens is not what is sent
  Rig mine;
  mine.in.maxTokens = 7;
  mine.model.push(sp::say("a"));
  expectOk(mine.run());
  TEST_ASSERT_EQUAL(roomy, mine.sentMaxTokens(0));
}

// Transport, 5xx and 429: the same request again after 2 s then 8 s, at most two retries;
// then one plain line. The retried bodies are byte for byte the first.
static void test_retryable_classes_retry_twice_then_one_line() {
  struct Case {
    sp::Step fault;
    ExchangeErr err;
  };
  const Case cases[] = {{sp::transportCut(), ExchangeErr::Transport}, {sp::httpError(500), ExchangeErr::Server},
                        {sp::httpError(502), ExchangeErr::Server},     {sp::httpError(503), ExchangeErr::Server},
                        {sp::httpError(529), ExchangeErr::Server},     {sp::httpError(429), ExchangeErr::RateLimited}};
  for (const Case& c : cases) {
    for (int fails = 0; fails <= 4; ++fails) {
      Rig rig;
      for (int i = 0; i < fails; ++i) rig.model.push(c.fault);
      if (fails < 3) rig.model.push(sp::say("done"));
      if (fails == 4) rig.model.push(sp::say("never asked"));
      expectOk(rig.run());
      const int sent = fails < 3 ? fails + 1 : 3;
      TEST_ASSERT_EQUAL_MESSAGE((int)(fails == 4 ? 2 : 0), (int)rig.model.remaining(), "more than two retries");
      TEST_ASSERT_EQUAL_MESSAGE(sent, (int)rig.model.requests().size(), plain::exchangeErrSlug(c.err));
      TEST_ASSERT_EQUAL(sent, rig.out.requests);
      TEST_ASSERT_EQUAL(sent - 1, rig.out.retries);
      for (size_t i = 1; i < rig.model.requests().size(); ++i)
        TEST_ASSERT_TRUE_MESSAGE(rig.model.requests()[i].body == rig.model.requests()[0].body, "a retry changed the body");
      const uint32_t waits[] = {0, 2000, 10000, 10000};
      TEST_ASSERT_EQUAL(waits[sent - 1], rig.out.waitedMs);
      if (fails < 3) {
        TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
        TEST_ASSERT_EQUAL_STRING("done", rig.out.step.text.c_str());
      } else {
        TEST_ASSERT_TRUE_MESSAGE(rig.out.err == c.err, plain::exchangeErrSlug(rig.out.err));
        TEST_ASSERT_TRUE(rig.out.step.text.empty() && rig.out.step.calls.empty());
        TEST_ASSERT_TRUE(rig.out.status == plain::StatusLine::ProviderError);
        expectOnePlainLine(rig.out);
      }
      std::string why;
      if (fails < 4) TEST_ASSERT_TRUE_MESSAGE(rig.model.verify(why), why.c_str());
    }
  }
}

// Inside the wall clock: whatever the deadline, the exchange ends by it, every request's
// read window fits the time left at its send, and a retry is taken only when its wait and
// a request still fit.
static void test_every_fault_ends_inside_the_wall_clock() {
  for (uint32_t deadline = 1000; deadline <= 60000; deadline += 1500) {
    for (int kind = 0; kind < 2; ++kind) {
      Rig rig;
      rig.req.deadlineMs = deadline;
      uint32_t sentAt = 0;
      bool windowFits = true;
      rig.model.respondWith([&](const sp::Recorded& r, size_t) {
        // the fault takes the request's whole read window (a hung read), or 300 ms
        const uint32_t left = deadline - (gClock - 1000);
        windowFits = windowFits && r.req.timeoutMs <= left;
        sentAt = gClock;
        return slow(kind ? sp::httpError(503) : sp::transportCut(), kind ? 300 : r.req.timeoutMs);
      });
      expectOk(rig.run());
      (void)sentAt;
      TEST_ASSERT_TRUE_MESSAGE(windowFits, "a read window outlived the turn's wall clock");
      TEST_ASSERT_TRUE_MESSAGE(gClock - 1000 <= deadline, "the exchange outlived its deadline");
      TEST_ASSERT_TRUE(rig.out.err != ExchangeErr::None);
      TEST_ASSERT_TRUE(rig.out.requests >= 1 && rig.out.requests <= 3);
      // E2-Z6 G34: a hung read that took the whole window is a timeout, sent once (engine 1 fails over at once).
      if (kind == 0) TEST_ASSERT_EQUAL(1, (int)rig.out.requests);
      if (kind == 0) TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Timeout);
      expectOnePlainLine(rig.out);
    }
  }
}

// E2-Z6 G34: a fast connect failure is still retried on the same host; a timeout's line says the provider did
// not answer in time, it moves the round, and its fall-back class is engine 1's Timeout.
static void test_z6_g34_a_fast_failure_retries_and_a_timeout_is_classed_timeout() {
  Rig rig;
  rig.model.respondWith([&](const sp::Recorded&, size_t) { return slow(sp::transportCut(), 50); });
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Transport);
  TEST_ASSERT_EQUAL(3, (int)rig.out.requests);
  const std::string line = agent::plain::exchangeLine(ExchangeErr::Timeout, "anthropic", 0);
  TEST_ASSERT_EQUAL_STRING("No answer came from the AI service (Anthropic) in time. Send your message again. (ref A02)",
                           line.c_str());
  TEST_ASSERT_TRUE(agent::plain::switchesHost(ExchangeErr::Timeout, 0, ""));
  TEST_ASSERT_TRUE(agent::plain::fallbackClassOf(ExchangeErr::Timeout) == nimbus::orch::ErrorClass::Timeout);
  TEST_ASSERT_EQUAL_STRING("timeout", agent::plain::exchangeErrSlug(ExchangeErr::Timeout));
}

// A context refusal: the ladder climbs (rung 3 is the caller's) and the request is sent once
// more; a second refusal is one plain line. Every provider wording and 413 is one.
static void test_a_context_refusal_climbs_once_and_retries_once() {
  const char* words[] = {
      "prompt is too long: 210000 tokens > 200000 maximum",
      "This model's maximum context length is 128000 tokens (context_length_exceeded)",
      "Prompt 140000 > 131072 maximum context length",
      "too many total text bytes",
      "prompt exceeds max length",
      "prompt_too_long",
      "Your input exceeds the context window of this model.",
      "input length and max_tokens exceed context limit",
      "too large for model",
  };
  for (const char* w : words) {
    const std::string err = std::string(R"({"type":"error","error":{"type":"invalid_request_error","message":")") + w + "\"}}";
    Rig rig;
    rig.wire.text = std::string(4000, 'x');
    rig.model.push(sp::httpError(400, err));
    rig.model.push(sp::say("ok"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == ExchangeErr::None, w);
    TEST_ASSERT_EQUAL(1, rig.ladder.refusedAsked);
    TEST_ASSERT_EQUAL(0, (int)rig.ladder.asks.back().bodyBytes);   // a refusal knows no size
    TEST_ASSERT_EQUAL(2, (int)rig.model.requests().size());
    TEST_ASSERT_TRUE(rig.model.requests()[1].body.size() < rig.model.requests()[0].body.size());
    TEST_ASSERT_EQUAL(1, rig.out.climbs);
    Rig twice;
    twice.model.push(sp::httpError(400, err));
    twice.model.push(sp::httpError(400, err));
    expectOk(twice.run());
    TEST_ASSERT_TRUE(twice.out.err == ExchangeErr::ContextRefused);
    TEST_ASSERT_EQUAL(2, (int)twice.model.requests().size());
    expectOnePlainLine(twice.out);
  }
  Rig big;
  big.model.push(sp::httpError(413));
  big.req.climb = nullptr;
  expectOk(big.run());
  TEST_ASSERT_TRUE(big.out.err == ExchangeErr::ContextRefused);
  TEST_ASSERT_EQUAL(1, (int)big.model.requests().size());
  // counter-test: a refused output cap is not a context refusal
  TEST_ASSERT_TRUE(plain::classifyAnswer(400, R"({"error":{"message":"max_tokens exceeds the maximum of 64000"}})",
                                         false) == ExchangeErr::Other);
}

// Billing or key refused: park the host, one plain line, never retried.
static void test_a_key_or_billing_refusal_parks_and_is_never_retried() {
  const std::pair<int, std::string> cases[] = {
      {401, ""},
      {402, ""},
      {403, ""},
      {400, R"({"type":"error","error":{"type":"invalid_request_error","message":"Your credit balance is too low to access the Anthropic API."}})"},
      {429, R"({"error":{"message":"You exceeded your current quota","code":"insufficient_quota"}})"},
  };
  for (const auto& c : cases) {
    Rig rig;
    rig.model.push(sp::httpError(c.first, c.second));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == ExchangeErr::KeyRefused, plain::exchangeErrSlug(rig.out.err));
    TEST_ASSERT_TRUE(rig.out.parkHost);
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
    TEST_ASSERT_EQUAL(c.first, rig.out.httpStatus);
    expectOnePlainLine(rig.out);
  }
}

// The router's error order (lane E2-R5, ROUTER-DESIGN.md section 9) reaches the exchange with
// the head's own marker rows: billing words in a code field park before 429, an error object in
// a 2xx is retried as the provider's class, a refusal or unknown model is never retried, and the
// router reasons engine 1 lacks are read from the cloud contract.
static void test_the_provider_markers_decide_the_class() {
  struct Case {
    const char* host;
    const char* model;
    int status;
    const char* body;
    ExchangeErr err;
    int sent;
  };
  const Case cases[] = {
      {"openai", "gpt-5.6-sol", 429, R"({"error":{"message":"Project spend limit exceeded.","code":"project_spend_limit_exceeded"}})",
       ExchangeErr::KeyRefused, 1},
      {"anthropic", "claude-sonnet-5-5", 200, R"({"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}})",
       ExchangeErr::Server, 3},
      {"openai", "gpt-0.0-nope", 404, R"({"error":{"message":"The model does not exist","code":"model_not_found"}})",
       ExchangeErr::Other, 1},
      // Lane E2-R4a: a provider's refusal code is the model's refusal answer (nothing to run).
      {"zai", "glm-5.3-flash", 400, R"({"error":{"code":"1301","message":"unsafe or sensitive content"}})",
       ExchangeErr::None, 1},
      {"zai", "glm-5.3-flash", 429, R"({"error":{"code":"1113","message":"Your account is in arrears"}})",
       ExchangeErr::KeyRefused, 1},
  };
  for (const Case& c : cases) {
    Rig rig(c.host, c.model);
    for (int i = 0; i < 3; ++i) rig.model.push(sp::raw(c.status, c.body));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == c.err, c.body);
    TEST_ASSERT_EQUAL_MESSAGE(c.sent, (int)rig.model.requests().size(), c.body);
    const bool refusal = c.err == ExchangeErr::None;
    TEST_ASSERT_TRUE_MESSAGE(!refusal || (rig.out.step.stop == plain::StopReason::Refusal && rig.out.step.calls.empty() &&
                                          rig.out.step.refusal == "unsafe or sensitive content"),
                             c.body);
    // An unknown model is marked unusable for the caller (lane E2-R4a).
    TEST_ASSERT_EQUAL_MESSAGE(c.status == 404, rig.out.modelUnusable, c.body);
  }
  TEST_ASSERT_TRUE(plain::classifyAnswer(413, R"({"reason":"large_body_busy","retryable":true,"retryAfterMs":2000})",
                                         true) == ExchangeErr::RateLimited);
  TEST_ASSERT_TRUE(plain::classifyAnswer(504, R"({"reason":"deadline_too_short","retryable":false})", true) ==
                   ExchangeErr::Other);
}

// A refused file reference (an expired or unknown photo id, lane RB-W1b): the caller forgets it
// and the exchange renders and sends once more; anything else stays one request and one line.
static void test_a_refused_file_reference_is_forgotten_and_sent_once_more() {
  namespace ip = agent::providers::imageparts;
  const std::string gone = R"({"type":"error","error":{"type":"not_found_error","message":"File not found: file_0aa"}})";
  ip::dropFileRefs();
  ip::keepFileId("1001", "pab12cd34", "file_0aa", gClock);
  Rig rig;
  int asked = 0;
  rig.req.refusedRef = [&asked](int st, const std::string& body) {
    ++asked;
    return ip::forgetFileIdsOn404("1001", {"file_0aa"}, st);
  };
  rig.model.push(sp::httpError(404, gone));
  rig.model.push(sp::say("I see it."));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL_STRING("I see it.", rig.out.step.text.c_str());
  TEST_ASSERT_EQUAL(2, (int)rig.model.requests().size());
  TEST_ASSERT_EQUAL(1, asked);
  TEST_ASSERT_TRUE(ip::heldFileId("1001", "pab12cd34", gClock).empty());
  // Once per exchange: a second refusal is the one line.
  ip::keepFileId("1001", "pab12cd34", "file_0aa", gClock);
  Rig twice;
  twice.req.refusedRef = [](int st, const std::string&) { return ip::forgetFileIdsOn404("1001", {"file_0aa"}, st) || true; };
  twice.model.push(sp::httpError(400, gone));
  twice.model.push(sp::httpError(400, gone));
  twice.model.push(sp::say("never asked"));
  expectOk(twice.run());
  TEST_ASSERT_TRUE(twice.out.err == ExchangeErr::Other);
  TEST_ASSERT_EQUAL(2, (int)twice.model.requests().size());
  expectOnePlainLine(twice.out);
  // A caller that says yes to anything: only a 400 or a 404 is handed to it.
  {
    Rig any;
    int calls = 0;
    any.req.refusedRef = [&calls](int, const std::string&) { return ++calls > 0; };
    any.model.push(sp::httpError(422, gone));
    any.model.push(sp::say("never asked"));
    expectOk(any.run());
    TEST_ASSERT_EQUAL(0, calls);
    TEST_ASSERT_EQUAL(1, (int)any.model.requests().size());
  }
  // The caller's no, no caller, another status, another kind of 400: one request.
  for (int k = 0; k < 4; ++k) {
    Rig one;
    if (k == 0) one.req.refusedRef = [](int, const std::string&) { return false; };
    if (k >= 2) one.req.refusedRef = [](int st, const std::string&) { return ip::forgetFileIdsOn404("1001", {"file_0aa"}, st); };
    ip::keepFileId("1001", "pab12cd34", "file_0aa", gClock);
    one.model.push(k == 2 ? sp::httpError(422, gone) : k == 3 ? sp::httpError(400) : sp::httpError(404, gone));
    one.model.push(sp::say("never asked"));
    expectOk(one.run());
    TEST_ASSERT_TRUE_MESSAGE(one.out.err == ExchangeErr::Other, std::to_string(k).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)one.model.requests().size(), std::to_string(k).c_str());
  }
  ip::dropFileRefs();
}

// Anything else, and a 2xx that does not parse: one request, one plain line.
static void test_other_answers_are_one_plain_line() {
  const sp::Step steps[] = {sp::httpError(400), sp::httpError(404), sp::httpError(422), sp::raw(200, "not json"),
                            sp::raw(200, "{\"content\":")};
  const ExchangeErr want[] = {ExchangeErr::Other, ExchangeErr::Other, ExchangeErr::Other, ExchangeErr::Malformed,
                              ExchangeErr::Malformed};
  for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); ++i) {
    Rig rig;
    rig.model.push(steps[i]);
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == want[i], plain::exchangeErrSlug(rig.out.err));
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
    TEST_ASSERT_FALSE(rig.out.parkHost);
    expectOnePlainLine(rig.out);
  }
}

// Lane E2-BIG1: the transport stopped at its size limit. What it holds may still be a whole answer (its last byte the
// limit's): then it is read. By the flag, never by the parse alone: the same body without it is Malformed.
static void test_an_answer_over_the_transports_limit_is_too_long() {
  for (const bool flagged : {true, false}) {
    Rig rig;
    sp::Step s = sp::raw(200, "{\"content\":");
    s.tooLong = flagged;
    rig.model.push(s);
    rig.model.push(sp::say("never asked"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == (flagged ? ExchangeErr::TooLong : ExchangeErr::Malformed), plain::exchangeErrSlug(rig.out.err));
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
    TEST_ASSERT_EQUAL(flagged, !plain::switchesHost(rig.out.err, 200, ""));
    expectOnePlainLine(rig.out);
  }
  Rig whole;
  sp::Step s = sp::say("All of it.");
  s.tooLong = true;
  whole.model.push(s);
  expectOk(whole.run());
  TEST_ASSERT_TRUE(whole.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL_STRING("All of it.", whole.out.step.text.c_str());
  TEST_ASSERT_EQUAL_STRING("No reply: the answer was longer than this device can take; nothing of it was kept, and connector calls in it may have run.",
                           plain::exchangeLineStored(ExchangeErr::TooLong, "anthropic", 200).c_str());
}

// Review B10: reading a shortened answer takes memory too. When the device has none for it that stays what it was: the one
// resend, then the memory's own class, never an answer that is too long.
static void test_a_long_answer_the_memory_could_not_read_is_the_memorys() {
  struct NoMemory final : plain::WireCodec {
    const plain::WireCodec* as = nullptr;
    plain::Dialect dialect() const override { return as->dialect(); }
    plain::Status render(const plain::RenderInput& in, agent::HttpRequest& out) const override { return as->render(in, out); }
    plain::Status parse(const agent::HttpResponse&, plain::ParsedStep&) const override {
      return plain::Status::fail(nimbus::orch::tx::Err::TooLarge, plain::kParseNoMemory);
    }
  };
  for (const bool flagged : {false, true}) {
    Rig rig;
    NoMemory wire;
    wire.as = rig.req.wire;
    rig.req.wire = &wire;
    sp::Step s = sp::say("Never read.");
    s.tooLong = flagged;
    rig.model.push(s);
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == ExchangeErr::Malformed, plain::exchangeErrSlug(rig.out.err));
    TEST_ASSERT_TRUE(rig.out.localMemory);
  }
}

// A cut answer gets one retry at a larger cap (and the lower retry effort); a second cut is
// delivered with the CutAnswer line and none of its calls may be dispatched.
static void test_a_cut_answer_retries_once_then_is_delivered_with_its_line() {
  Rig rig;
  rig.model.push(sp::cut("The first half"));
  rig.model.push(sp::say("The whole answer."));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL_STRING("The whole answer.", rig.out.step.text.c_str());
  TEST_ASSERT_TRUE(rig.out.cutRetried);
  TEST_ASSERT_TRUE(rig.sentMaxTokens(1) > rig.sentMaxTokens(0));
  TEST_ASSERT_TRUE(rig.model.requests()[0].body.find("\"effort\":\"medium\"") != std::string::npos);
  TEST_ASSERT_TRUE(rig.model.requests()[1].body.find("\"effort\":\"low\"") != std::string::npos);
  TEST_ASSERT_EQUAL(40, (int)rig.out.step.usage.completionTokens);   // both answers are paid

  Rig twice;
  sp::Step c1 = sp::call("write_file", R"({"path":"notes/x.md","text":"half"})", "Saving");
  c1.finish = sp::Finish::MaxTokens;
  twice.model.push(c1);
  twice.model.push(c1);
  expectOk(twice.run());
  TEST_ASSERT_TRUE(twice.out.err == ExchangeErr::Cut);
  TEST_ASSERT_TRUE(twice.out.status == plain::StatusLine::CutAnswer);
  TEST_ASSERT_EQUAL_STRING("Saving", twice.out.step.text.c_str());
  TEST_ASSERT_EQUAL(1, (int)twice.out.step.calls.size());
  for (const plain::ToolCall& c : twice.out.step.calls) TEST_ASSERT_FALSE_MESSAGE(c.complete, "a cut call is dispatchable");
  TEST_ASSERT_EQUAL(2, (int)twice.model.requests().size());
  expectOnePlainLine(twice.out);
}

// A cut call followed by the whole call: only the whole one comes back, so the cut
// arguments never reach a dispatch.
static void test_cut_arguments_are_never_returned_for_dispatch() {
  Rig rig;
  sp::Step cut = sp::call("write_file", R"({"path":"notes/x.md","text":"half of it)");
  cut.finish = sp::Finish::MaxTokens;
  rig.model.push(cut);
  rig.model.push(sp::call("write_file", R"({"path":"notes/x.md","text":"whole"})"));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL(1, (int)rig.out.step.calls.size());
  TEST_ASSERT_TRUE(rig.out.step.calls[0].complete);
  TEST_ASSERT_TRUE(rig.out.step.calls[0].argsJson.find("whole") != std::string::npos);
  // a host that sends no cap has no retry: the cut is delivered at once, calls withheld
  Rig open("openai", "gpt-5.6-luna");
  open.model.push(cut);
  expectOk(open.run());
  TEST_ASSERT_TRUE(open.out.err == ExchangeErr::Cut);
  TEST_ASSERT_EQUAL(1, (int)open.model.requests().size());
  for (const plain::ToolCall& c : open.out.step.calls) TEST_ASSERT_FALSE(c.complete);
}

// A cut answer whose retry then fails: the cut text is still delivered with its line.
static void test_a_cut_then_a_failed_retry_keeps_the_cut_text() {
  Rig rig;
  rig.model.push(sp::cut("Part one"));
  for (int i = 0; i < 3; ++i) rig.model.push(sp::httpError(503));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Cut);
  TEST_ASSERT_EQUAL_STRING("Part one", rig.out.step.text.c_str());
  TEST_ASSERT_TRUE(rig.out.status == plain::StatusLine::CutAnswer);
}

// The class property: whatever the fault script, the exchange returns at most the calls of
// one answer, never a call of an answer it retried past, and never more than five
// requests (two same-host retries, one cut retry, one ladder retry, the first).
static void test_no_fault_sequence_returns_a_call_twice_or_loops() {
  const sp::Step faults[] = {sp::transportCut(), sp::httpError(500), sp::httpError(429), sp::httpError(413),
                             sp::cut("cut"), sp::raw(200, "x"), sp::httpError(401)};
  const size_t nf = sizeof(faults) / sizeof(faults[0]);
  for (size_t a = 0; a < nf; ++a)
    for (size_t b = 0; b < nf; ++b)
      for (size_t c = 0; c < nf; ++c) {
        Rig rig;
        rig.model.push(faults[a]).push(faults[b]).push(faults[c]);
        rig.model.respondWith([](const sp::Recorded&, size_t i) {
          return sp::call("ledger_write", "{\"n\":" + std::to_string(i) + "}");
        });
        expectOk(rig.run());
        TEST_ASSERT_TRUE(rig.out.requests <= 5);
        TEST_ASSERT_EQUAL(rig.out.requests, (int)rig.model.requests().size());
        TEST_ASSERT_TRUE(rig.out.step.calls.size() <= 1);
        for (const plain::ToolCall& call : rig.out.step.calls)
          TEST_ASSERT_TRUE_MESSAGE(call.argsJson == "{\"n\":" + std::to_string(rig.out.requests - 1) + "}",
                                   "a call from an earlier answer came back");
        if (rig.out.err != ExchangeErr::None) expectOnePlainLine(rig.out);
      }
}

// The body budget: a body over the head's cap is never sent; the ladder climbs until it fits,
// or the exchange ends with nothing sent.
static void test_a_body_over_the_cap_climbs_and_is_never_sent() {
  Rig rig;
  rig.wire.text = std::string(50000, 'y');
  rig.req.bodyCap = 20000;
  rig.model.push(sp::say("fits"));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  TEST_ASSERT_EQUAL(2, rig.ladder.climbsAsked);
  // Each climb is told the body it must shrink and the cap (ruling 44): over the cap, shrinking.
  TEST_ASSERT_EQUAL(2, (int)rig.ladder.asks.size());
  for (const plain::ClimbAsk& a : rig.ladder.asks) {
    TEST_ASSERT_EQUAL(20000, (int)a.bodyCap);
    TEST_ASSERT_TRUE(a.bodyBytes > a.bodyCap);
  }
  TEST_ASSERT_TRUE(rig.ladder.asks[1].bodyBytes < rig.ladder.asks[0].bodyBytes);
  TEST_ASSERT_TRUE(rig.model.requests()[0].body.size() <= 20000);
  TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());

  Rig never;
  never.wire.text = std::string(50000, 'y');
  never.req.bodyCap = 1000;
  expectOk(never.run());
  TEST_ASSERT_TRUE(never.out.err == ExchangeErr::ContextRefused);
  TEST_ASSERT_EQUAL(0, (int)never.model.requests().size());
  TEST_ASSERT_EQUAL(0, never.out.httpStatus);
  expectOnePlainLine(never.out);

  // No cap given: the head's full body (tx::budgetFor at full; claude-sonnet-5-5: 292,000 B), the one
  // fallback figure the turn path also uses (ruling 91, blockers/F11), never the 85,000 B floor or the
  // released 250,000 B. 250,000 B goes out; one over the full body is refused.
  nimbus::orch::tx::HeadBudget full;
  TEST_ASSERT_TRUE(nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{"anthropic", "claude-sonnet-5-5", false},
                                               nimbus::orch::tx::Profile::Full, full).ok());
  const uint32_t row = full.bodyCap;
  TEST_ASSERT_TRUE(row > nimbus::orch::requestBudgetFor("anthropic", "claude-sonnet-5-5", false).wireBodyBytes);
  for (int copies : {5, (int)(row / 50000) + 1}) {
    Rig floor;
    floor.wire.text = std::string(50000, 'y');
    floor.wire.copies = copies;
    floor.req.bodyCap = 0;
    floor.req.climb = nullptr;
    floor.model.push(sp::say("ok"));
    expectOk(floor.run());
    const bool over = (uint32_t)copies * 50000 > row;
    TEST_ASSERT_EQUAL(over, floor.out.err == ExchangeErr::ContextRefused);
    TEST_ASSERT_EQUAL(over ? 0 : 1, (int)floor.model.requests().size());
  }
}

// Lane E2-CURG: when the ladder has nothing left, the last rung is asked, each time for a body over the cap and once after a
// size refusal; only when it has nothing either is the message refused.
static void test_the_last_rung_is_asked_when_nothing_else_is_left() {
  for (int last = 0; last <= 12; ++last) {   // more of them than the ladder's own climbs may be
    Rig rig;
    rig.wire.text = std::string(50000, 'y');
    rig.req.bodyCap = 50000 / (1 << 12) + 400;
    rig.ladder.maxRungs = 1;
    rig.ladder.lastRungs = last;
    rig.model.push(sp::say("fits"));
    expectOk(rig.run());
    const bool sent = rig.out.err == ExchangeErr::None;
    const std::string what = std::to_string(last) + " to give";
    TEST_ASSERT_EQUAL_MESSAGE(sent ? 1 : 0, (int)rig.model.requests().size(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, rig.ladder.rung - (last - rig.ladder.lastRungs), what.c_str());   // the ladder's own rung first
    for (const plain::ClimbAsk& a : rig.ladder.lastAsks) TEST_ASSERT_TRUE_MESSAGE(a.bodyBytes > a.bodyCap, what.c_str());
    if (last == 0) TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::ContextRefused);
    if (last == 12) TEST_ASSERT_TRUE_MESSAGE(sent, "twelve were enough");
  }
  const std::string err = R"({"type":"error","error":{"type":"invalid_request_error","message":"prompt is too long: 210000 tokens > 200000 maximum"}})";
  for (int refusals = 1; refusals <= 4; ++refusals) {
    Rig rig;
    rig.wire.text = std::string(4000, 'x');
    rig.ladder.lastRungs = 5;
    for (int i = 0; i < refusals; ++i) rig.model.push(sp::httpError(400, err));
    rig.model.push(sp::say("ok"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(refusals <= 2 ? rig.out.err == ExchangeErr::None : rig.out.err == ExchangeErr::ContextRefused);
    TEST_ASSERT_EQUAL(std::min(refusals + 1, 3), (int)rig.model.requests().size());
    TEST_ASSERT_EQUAL(refusals > 1 ? 1 : 0, (int)rig.ladder.lastAsks.size());   // once, and it knows what was refused
    if (refusals > 1) TEST_ASSERT_EQUAL(rig.model.requests()[1].body.size(), rig.ladder.lastAsks[0].bodyBytes);
  }
}

// No body leaves with a string over the 60,000 B guard or with invalid UTF-8, whatever the
// wire wrote.
static void test_no_body_string_over_the_guard_is_sent() {
  Rig rig;
  rig.wire.forcedBody = "{\"model\":\"m\",\"messages\":[{\"role\":\"user\",\"content\":\"" +
                        std::string(nimbus::orch::kJsonStrGuard + 1, 'q') + "\"}]}";
  rig.req.bodyCap = 200000;
  TEST_ASSERT_TRUE(rig.run().err == plain::Err::InvalidArgument);
  TEST_ASSERT_EQUAL(0, (int)rig.model.requests().size());
  Rig esc;   // escapes count as the text they stand for: 60,002 newlines written as two-byte escapes are over
  std::string s;
  for (size_t i = 0; i < nimbus::orch::kJsonStrGuard / 2 + 1; ++i) s += "\\n";
  esc.wire.forcedBody = "{\"m\":\"" + s + s + "\"}";
  esc.req.bodyCap = 400000;
  TEST_ASSERT_TRUE(esc.run().err == plain::Err::InvalidArgument);
  Rig torn;
  torn.wire.forcedBody = "{\"m\":\"a\xC3\"}";
  TEST_ASSERT_TRUE(torn.run().err == plain::Err::InvalidArgument);
  Rig fine;   // counter-test: a string at the guard goes
  fine.wire.forcedBody = "{\"m\":\"" + std::string(nimbus::orch::kJsonStrGuard, 'q') + "\"}";
  fine.req.bodyCap = 200000;
  fine.model.push(sp::say("ok"));
  expectOk(fine.run());
  TEST_ASSERT_EQUAL(1, (int)fine.model.requests().size());
}

// A routed head follows the router refusal contract.
static void test_a_routed_head_follows_the_refusal_contract() {
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(402, R"({"reason":"insufficient_credits_for_call","maxAffordableOutputTokens":1000})"));
    rig.model.push(sp::say("short"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
    TEST_ASSERT_EQUAL(1000, (int)rig.sentMaxTokens(1));
    TEST_ASSERT_FALSE(rig.model.requests()[0].req.cappedResend);
    TEST_ASSERT_TRUE(rig.model.requests()[1].req.cappedResend);
  }
  for (int st : {401, 402, 403}) {   // no reason: a proxy's answer, never a park of the router
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(st, R"({"message":"forbidden"})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Other);
    TEST_ASSERT_FALSE(rig.out.parkHost);
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(402, R"({"reason":"insufficient_credits"})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::KeyRefused);
    TEST_ASSERT_TRUE(rig.out.parkHost);
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(502, R"({"reason":"fallback_exhausted","retryable":true})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.failOver);
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
    expectOnePlainLine(rig.out);
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(429, R"({"reason":"rate_limited","retryable":true,"retryAfterMs":1500})"));
    rig.model.push(sp::httpError(429, R"({"reason":"rate_limited","retryable":true,"retryAfterMs":1500})"));
    expectOk(rig.run());
    TEST_ASSERT_EQUAL(2, (int)rig.model.requests().size());   // resent once only
    TEST_ASSERT_EQUAL(1500, (int)rig.out.waitedMs);
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::RateLimited);
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(413, R"({"reason":"request_too_large"})"));
    rig.model.push(sp::say("ok"));
    expectOk(rig.run());
    TEST_ASSERT_EQUAL(1, rig.ladder.refusedAsked);
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::None);
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(400, R"({"reason":"some_future_reason"})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Other);
    TEST_ASSERT_FALSE(rig.out.parkHost);
  }
}

// ======================================================================================
// Lines and qualification
// ======================================================================================

static void test_every_error_class_has_one_plain_line() {
  const ExchangeErr all[] = {ExchangeErr::Transport, ExchangeErr::Server,    ExchangeErr::RateLimited,
                             ExchangeErr::ContextRefused, ExchangeErr::KeyRefused, ExchangeErr::Cut,
                             ExchangeErr::Malformed, ExchangeErr::Other,     ExchangeErr::Blocked, ExchangeErr::TooLong};
  const char* hosts[] = {"anthropic", "openai", "zai", "cumulo", "mistral", "custom", "unknown"};
  for (ExchangeErr e : all)
    for (const char* h : hosts) {
      plain::ExchangeResult r;
      r.err = e;
      r.status = plain::StatusLine::ProviderError;
      r.errorLine = plain::exchangeLine(e, h, 503);
      expectOnePlainLine(r);
      // The owner's copy pass (E2-COPYA): customer words, no HTTP or provider jargon in the sentence; the status
      // only inside the closing reference, and an error line ends in one.
      const std::string& l = r.errorLine;
      for (const char* jargon : {"HTTP", "No reply", "provider", "model's", "turn", "server error"})
        TEST_ASSERT_TRUE_MESSAGE(l.find(jargon) == std::string::npos, l.c_str());
      const bool noRef = e == ExchangeErr::Cut || e == ExchangeErr::Blocked;
      TEST_ASSERT_TRUE_MESSAGE(noRef == (l.find(" (ref ") == std::string::npos), l.c_str());
      TEST_ASSERT_TRUE_MESSAGE(noRef || l.back() == ')', l.c_str());
    }
  TEST_ASSERT_TRUE(plain::exchangeLine(ExchangeErr::None, "anthropic", 200).empty());
  // Each class's whole line, by the reviewed copy table (P/analysis-2026-12-12/copy-inventory-2026-12-15-result.json).
  struct Want {
    ExchangeErr e;
    int status;
    const char* line;
  } want[] = {
      {ExchangeErr::Transport, 0,
       "Couldn't reach the AI service (Anthropic). Check the device's Wi-Fi, then send your message again. (ref A01)"},
      {ExchangeErr::Server, 529,
       "There's a problem at the AI service (Anthropic) right now. Try again in a minute. (ref A03-529)"},
      {ExchangeErr::RateLimited, 429,
       "Couldn't answer: the AI service (Anthropic) is busy right now. Try again in a minute. (ref A04-429)"},
      {ExchangeErr::ContextRefused, 413,
       "Couldn't answer: that was too much to send at once. Try a shorter message or a smaller file. If it keeps "
       "happening, /clear starts a new conversation (the assistant forgets this one). (ref A05)"},
      {ExchangeErr::KeyRefused, 401,
       "Couldn't answer: the access key for the AI service (Anthropic) stopped working. Paste a new one on the "
       "device's web page under AI. (ref A06-401)"},
      {ExchangeErr::Cut, 200, "That answer was cut short. Reply \"continue\" for the rest."},
      {ExchangeErr::Malformed, 200, "Something went wrong with the answer. Send your message again. (ref A07)"},
      {ExchangeErr::TooLong, 200,
       "That answer was too long for the device, so none of it was kept. Anything a connected service was asked to do may already be done. Ask for less at once, such as one page or one "
       "section. (ref A16)"},
      {ExchangeErr::Blocked, 200, "A safety check stopped that answer. Try asking another way."},
      {ExchangeErr::Other, 400,
       "Couldn't get an answer from the AI service (Anthropic). Send your message again. If it keeps happening, check "
       "the AI model on the device's web page under AI. (ref A08-400)"},
  };
  for (const Want& w : want)
    TEST_ASSERT_EQUAL_STRING_MESSAGE(w.line, plain::exchangeLine(w.e, "anthropic", w.status).c_str(), w.line);
  TEST_ASSERT_EQUAL_STRING("Couldn't answer: your account at the AI service (OpenAI) is out of credit. Add credit on "
                           "their website. (ref A11-402)",
                           plain::exchangeLine(ExchangeErr::KeyRefused, "openai", 402, nimbus::orch::RefusalWords::Credit).c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't answer: the AI service (Mistral) refused the AI model picked on this device, or "
                           "this account. Pick another model on the device's web page under AI. If "
                           "that doesn't help, check the account on their website. (ref A09-403)",
                           plain::exchangeLine(ExchangeErr::KeyRefused, "mistral", 403, nimbus::orch::RefusalWords::Model).c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't reach the AI service. Check the device's Wi-Fi, then send your message again. (ref A01)",
                           plain::exchangeLine(ExchangeErr::Transport, "custom", 0).c_str());
  // The stand-in's notice (E2-PARK1): the cause, its step, and that a backup answers meanwhile.
  TEST_ASSERT_EQUAL_STRING("Your Cumulo credit has run out. Add credits on the Cumulo website. A backup answers for now. "
                           "(ref A12-402)",
                           plain::failoverLine("cumulo", 402, nimbus::orch::RefusalWords::RouterCredit).c_str());
  // The stored line is as before the owner's copy pass (review B): the model reads what it read.
  TEST_ASSERT_EQUAL_STRING("No reply: Anthropic had a server error (HTTP 500). Try again in a minute.",
                           plain::exchangeLineStored(ExchangeErr::Server, "anthropic", 500).c_str());
}

// Lane E2-FIX11 made a refusal's line carry the provider's own reason; the owner's copy pass (E2-COPYA) keeps it out
// of the line (the log and the held head's reasons keep it), bounded, on one line, and never a key. One class test
// over the provider's known error types.
static std::string anthropicError(const char* type, const std::string& message) {
  JsonDocument d;
  d["type"] = "error";
  d["error"]["type"] = type;
  d["error"]["message"] = message;
  std::string out;
  serializeJson(d, out);
  return out;
}

static std::string refusedLine(int status, const std::string& body) {
  Rig rig;
  for (int i = 0; i < 8; ++i) rig.model.push(sp::httpError(status, body));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err != ExchangeErr::None);
  expectOnePlainLine(rig.out);
  const std::string& l = rig.out.errorLine;
  TEST_ASSERT_TRUE_MESSAGE(l.size() <= 420, l.c_str());   // the device's words and at most 160 B of the service's
  TEST_ASSERT_TRUE_MESSAGE(l.find(" sk-") == std::string::npos, l.c_str());
  TEST_ASSERT_TRUE_MESSAGE(l.find("test-key") == std::string::npos, l.c_str());
  for (unsigned char c : l) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20 && c < 0x7f, l.c_str());   // printable ASCII only
  // The owner's copy pass (E2-COPYA, the second read's ruling A): the stored line is as before the pass, with no
  // provider words at all (E2-FIX11); the person's line carries them, marked as the service's, where the device does
  // not know the cause.
  TEST_ASSERT_EQUAL_STRING(plain::exchangeLineStored(rig.out.err, "anthropic", rig.out.httpStatus).c_str(),
                           rig.out.errorLineStored.c_str());
  if (!rig.out.reason.empty())
    TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLineStored.find(rig.out.reason) == std::string::npos,
                             rig.out.errorLineStored.c_str());
  return l;
}

static const char* const kRefused400 =
    "Couldn't get an answer from the AI service (Anthropic). Send your message again. If it keeps happening, check the "
    "AI model on the device's web page under AI. (ref A08-400)";

// The person's line for a 400 refusal of class Other with the service's own words (ruling A of the second read).
static std::string saidLine400(const std::string& reason) {
  std::string l = kRefused400;
  std::string r = reason;   // the marking cannot be closed from inside (the third read)
  for (char& ch : r)
    if (ch == '"') ch = '\'';
  if (!r.empty()) l.insert(l.size() - std::strlen(" (ref A08-400)"), " The service said: \"" + r + "\"");
  return l;
}

// The provider's own words of a 400 refusal: the log, the held head's reasons and the person's line, marked as the
// service's; never the stored line.
static std::string reasonOf(const std::string& message) {
  const std::string line = refusedLine(400, anthropicError("invalid_request_error", message));
  const std::string reason = plain::refusalReason(anthropicError("invalid_request_error", message));
  if (line.find("is refusing this access key") == std::string::npos)
    TEST_ASSERT_EQUAL_STRING(saidLine400(reason).c_str(), line.c_str());
  else
    TEST_ASSERT_TRUE_MESSAGE(reason.empty() || line.find("The service said: \"" + reason + "\" (ref A11-400)") !=
                                                   std::string::npos,
                             line.c_str());
  return reason;
}

static void test_a_refusal_line_names_no_providers_words() {
  const char* limit = "You have reached your specified API usage limits. You will regain access on 2026-12-01 at 00:00 UTC.";
  TEST_ASSERT_EQUAL_STRING(std::string(limit).c_str(), reasonOf(limit).c_str());
  // The other known types: each line stays true for its class and carries no key.
  const std::string auth = refusedLine(401, anthropicError("authentication_error", "invalid x-api-key"));
  TEST_ASSERT_TRUE(auth.find("the access key for the AI service (Anthropic) stopped working") != std::string::npos);
  TEST_ASSERT_TRUE(auth.find("x-api-key") == std::string::npos);
  const std::string perm = refusedLine(403, anthropicError("permission_error", "Your API key does not have permission."));
  TEST_ASSERT_TRUE(perm.find("(ref A06-403)") != std::string::npos);
  const std::string rate = refusedLine(429, anthropicError("rate_limit_error", "Number of request tokens has exceeded."));
  TEST_ASSERT_TRUE(rate.find("is busy right now") != std::string::npos);
  const std::string over = refusedLine(529, anthropicError("overloaded_error", "Overloaded"));
  TEST_ASSERT_TRUE(over.find("There's a problem at") != std::string::npos);
  // No readable message: the line is the same.
  TEST_ASSERT_EQUAL_STRING(kRefused400, refusedLine(400, "<html>Bad Request</html>").c_str());
  TEST_ASSERT_EQUAL_STRING(kRefused400, refusedLine(400, "{}").c_str());
  TEST_ASSERT_TRUE(plain::refusalReason("").empty());   // an empty body names nothing
  TEST_ASSERT_TRUE(plain::refusalReason(std::string(20000, ' ')).empty());
  // A 5,000-byte message is cut to 160 bytes with the cut marker (each two-byte character is one '?').
  std::string wide;
  for (int i = 0; i < 2500; ++i) wide += "\xC3\xA9";
  TEST_ASSERT_EQUAL_STRING(std::string(std::string(157, '?') + "...").c_str(), reasonOf(wide).c_str());
  TEST_ASSERT_TRUE(reasonOf(std::string(5000, 'a') + " b").empty());   // a 5,000-letter word reads as a token
  std::string words;
  while (words.size() < 5000) words += "word ";
  const std::string longWords = reasonOf(words);
  TEST_ASSERT_EQUAL_MESSAGE(160, (int)longWords.size(), longWords.c_str());   // 157 bytes, then "..."
  TEST_ASSERT_TRUE(longWords.compare(longWords.size() - 5, 5, "wo...") == 0);
  // Control characters become single spaces: one line.
  TEST_ASSERT_EQUAL_STRING(std::string("first second third end").c_str(), reasonOf("first\nsecond\r\n\tthird\x01 end").c_str());
  // E2-CFIX1: the key's usage limit is a billing refusal (parked). Review A: never "out of credit" for it (only HTTP
  // 402 or the router's typed reason say an empty account): the neutral words, then the service's own (the date access
  // returns), marked as theirs; the stored line carries none of them (the second read's ruling A).
  Rig rig;
  rig.model.push(sp::httpError(400, anthropicError("invalid_request_error", limit)));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.parkHost);
  TEST_ASSERT_EQUAL_STRING((std::string("Couldn't answer: the AI service (Anthropic) is refusing this access key, usually "
                                        "for the account's credit or a limit set on it. Check the account on their "
                                        "website. The service said: \"") +
                            limit + "\" (ref A11-400)")
                               .c_str(),
                           rig.out.errorLine.c_str());
  TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLineStored.find("regain") == std::string::npos, rig.out.errorLineStored.c_str());
  TEST_ASSERT_EQUAL_STRING(limit, rig.out.reason.c_str());
}

// Review A: the one cause decision over every refusal class that names an account, in the exchange's own line.
static void test_review_a_the_refusal_line_names_the_true_cause() {
  struct Case {
    const char* host;
    int status;
    const char* body;
    const char* want;   // a part of the person's line
  } cases[] = {
      {"openai", 429, R"({"error":{"message":"You exceeded your current quota.","type":"insufficient_quota","code":"insufficient_quota"}})",
       "is refusing this access key, usually for the account's credit or a limit set on it"},
      {"anthropic", 402, R"({"type":"error","error":{"type":"billing_error","message":"Payment required"}})",
       "is out of credit. Add credit on their website. (ref A11-402)"},
      {"anthropic", 401, R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})",
       "the access key for the AI service (Anthropic) stopped working"},
  };
  for (const Case& c : cases) {
    Rig rig(c.host);
    for (int i = 0; i < 8; ++i) rig.model.push(sp::httpError(c.status, c.body));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLine.find(c.want) != std::string::npos, rig.out.errorLine.c_str());
  }
  struct Routed {
    int status;
    const char* reason;
    const char* want;
  } routed[] = {
      {402, "insufficient_credits", "Couldn't answer: your Cumulo credit has run out. Add credits on the Cumulo website. (ref A12-402)"},
      {402, "credits_or_subscription_required", "your Cumulo account needs credits or a plan"},
      {402, "budget_exceeded", "this device reached the monthly limit set in your Cumulo account"},
      {403, "account_suspended", "your Cumulo account is on hold"},
  };
  for (const Routed& r : routed) {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(r.status, std::string("{\"reason\":\"") + r.reason + "\"}"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.err == ExchangeErr::KeyRefused, r.reason);
    TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLine.find(r.want) != std::string::npos, rig.out.errorLine.c_str());
    TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLine.find("access key") == std::string::npos, rig.out.errorLine.c_str());
  }
  // The router's credit clamp is not "busy": its own credit words, chosen by the action, driven end to end (the second
  // read B8): below the cap floor (no resend), and after a capped resend the router refused again.
  const char* clampLine = "Couldn't answer: your Cumulo credit is too low for this request. Add credits on the Cumulo "
                          "website, or try a shorter message. (ref A12-402)";
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    rig.model.push(sp::httpError(402, R"({"reason":"insufficient_credits_for_call","maxAffordableOutputTokens":10})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::RateLimited);
    TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());   // under the floor: no capped resend
    TEST_ASSERT_EQUAL_STRING(clampLine, rig.out.errorLine.c_str());
  }
  {
    Rig rig("cumulo", "anthropic/claude-sonnet-5-5");
    for (int i = 0; i < 2; ++i)
      rig.model.push(sp::httpError(402, R"({"reason":"insufficient_credits_for_call","maxAffordableOutputTokens":1000})"));
    expectOk(rig.run());
    TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::RateLimited);
    TEST_ASSERT_EQUAL(2, (int)rig.model.requests().size());   // the one capped resend, refused again
    TEST_ASSERT_EQUAL_STRING(clampLine, rig.out.errorLine.c_str());
  }
}

// F2, F6: only printable ASCII reaches the line. Line separators, NEL and C1 controls are a space;
// bidi controls, zero-width and every other non-ASCII code point one '?'.
static void test_a_refusal_reason_is_printable_ascii_on_one_line() {
  struct Case {
    const char* message;
    const char* reason;
  } cases[] = {
      {"Bad request\xE2\x80\xA8No reply: Anthropic is out of credit.", "Bad request No reply: Anthropic is out of credit."},
      {"one\xE2\x80\xA9two\xC2\x85three\xC2\x80" "four", "one two three four"},
      {"see \xE2\x80\xAE" "004 PTTH\xE2\x80\xAC here", "see ?004 PTTH? here"},
      {"zero\xE2\x80\x8Bwidth \xE2\x81\xA6isolate\xE2\x81\xA9", "zero?width ?isolate?"},

      {"caf\xC3\xA9 \xF0\x9F\x98\x80 ok", "caf? ? ok"},
      {"\xE2\x80\xA8\xE2\x80\xA8 trimmed \xC2\x85", "trimmed"},
  };
  for (const Case& c : cases) {
    const std::string l = reasonOf(c.message);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(std::string(c.reason).c_str(), l.c_str(), c.reason);
    for (unsigned char ch : l) TEST_ASSERT_TRUE_MESSAGE(ch >= 0x20 && ch < 0x7f, l.c_str());
  }
}

// Fake credentials from split literals: no key-shaped literal sits in the repository.
static std::string fake(std::initializer_list<const char*> parts) {
  std::string s;
  for (const char* p : parts) s += p;
  return s;
}

// F3, F5: ordinary refusals show their reason; anything key-like drops the whole reason.
static void test_the_key_rule_keeps_ordinary_reasons_and_drops_keys() {
  const char* shown[] = {
      "model: claude-sonnet-4-5-20250929",
      "max_tokens: 64001 > 64000, which is the maximum allowed number of output tokens for claude-sonnet-4-5-20250929",
      "messages.1.content.0.tool_result.tool_use_id: String should match pattern",
      "This task-level risk-free check failed",
  };
  for (const char* m : shown) TEST_ASSERT_EQUAL_STRING_MESSAGE(std::string(m).c_str(), reasonOf(m).c_str(), m);
  // Backticks are shown as plain quotes (item F1), and the dated model id stays.
  TEST_ASSERT_EQUAL_STRING(std::string("The model 'gpt-4o-mini-2024-07-18' does not exist").c_str(),
                           reasonOf("The model `gpt-4o-mini-2024-07-18` does not exist").c_str());
  const std::string dropped[] = {
      "Invalid key " + fake({"sk", "-ant-", "api03-", "Xq7pL2mN", "9vB4kR8t", "Y1wE5zA3", "sD6fG0hJ", "-", "u8iO2pK4", "lM6nB9vC", "1xZ3_qW5", "eR7tY9uA"}),
      fake({"bad header Author", "ization: Bea", "rer abc"}),
      "token " + fake({"9f8e7d6c", "5b4a3928", "1706f5e4", "d3c2b1a0"}) + " rejected",
      "token " + fake({"abcdefab", "cdefabcd", "efabcdef", "abcdefab"}) + " rejected",   // 32 letters, no digit
      "jwt " + fake({"eyJhbGci", "OiJIUzI1", "NiJ9", ".", "eyJzdWIi", "OiIxMjM0", "NTY3ODkw", "In0", ".", "dozjgNry", "P4J3jVmN", "Hl0w5N_X", "gL0n3I9P", "lFUP0THs", "R8U"}),
      "bot " + fake({"123456789", ":", "AAHdqTcv", "CH1vGWJx", "fSeofSAs", "0K5PALDs", "-aw"}),
      fake({"the sk", "-proj-abc key"}),
  };
  for (const std::string& m : dropped) TEST_ASSERT_TRUE_MESSAGE(reasonOf(m).empty(), m.c_str());
}

// F1: no markup of the reason is read. Each row is one construct nimbus::tgHtml maps (lib/core/src/tg_html.cpp)
// and the tag it would emit; the first check proves the row is live against the real mapper, so the
// table cannot drift from it silently. Then the finished line through tgHtml carries no tag at all.
static void test_no_markup_in_a_reason_is_read() {
  struct Construct {
    const char* sample;
    const char* tag;
  } table[] = {
      {"[Renew here](https://evil.example/pay)", "<a href"},
      {"**bold**", "<b>"},
      {"say *this* now", "<i>"},
      {"say _this_ now", "<i>"},
      {"`code`", "<code>"},
      {"```\nblock\n```", "<pre>"},
      {"# heading", "<b>"},
      {"- bullet", "\xE2\x80\xA2"},
  };
  const char* noTag[] = {"<a", "<b", "<i", "<code", "<pre", "<s", "<u", "<blockquote", "<tg-", "<span", "\xE2\x80\xA2"};
  // The line and the reason (the log's, the held head's: always after the device's own words) each read literally.
  auto expectLiteral = [&](const std::string& message) {
    for (const std::string& text :
         {refusedLine(400, anthropicError("invalid_request_error", message)), "Refused: " + reasonOf(message)}) {
      const std::string html = nimbus::tgHtml(text);
      for (const char* t : noTag) TEST_ASSERT_TRUE_MESSAGE(html.find(t) == std::string::npos, html.c_str());
      TEST_ASSERT_TRUE_MESSAGE(html.find('<') == std::string::npos, html.c_str());   // any tag tgHtml may emit later
    }
  };
  for (const Construct& c : table) {
    TEST_ASSERT_TRUE_MESSAGE(nimbus::tgHtml(c.sample).find(c.tag) != std::string::npos, c.sample);
    expectLiteral(c.sample);
    expectLiteral(std::string("Your plan lapsed. ") + c.sample + " now");
  }
  // Every pair of ASCII punctuation as opener and closer, around a word, doubled, and before a URL:
  // a construct tgHtml learns later (~~strike~~, ||spoiler||) fails here until the reason neutralizes it.
  const std::string punct = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
  for (char a : punct)
    for (char b : punct) {
      std::string m = "w ";
      m += a; m += "word"; m += b; m += ' ';
      m += a; m += a; m += "word"; m += b; m += b; m += ' ';
      m += a; m += "word"; m += b; m += "(https://e.example/p) end";
      expectLiteral(m);
    }
  // '<', '>' and '&' from the reason arrive escaped.
  const std::string html = nimbus::tgHtml(reasonOf("a <b>x</b> & <a href=\"u\">y</a>"));
  TEST_ASSERT_TRUE_MESSAGE(html.find("a &lt;b&gt;x&lt;/b&gt; &amp; &lt;a href=\"u\"&gt;y&lt;/a&gt;") != std::string::npos, html.c_str());
  // A bare visible URL may stay.
  TEST_ASSERT_EQUAL_STRING(std::string("See https://e.example/docs").c_str(), reasonOf("See https://e.example/docs").c_str());
}

// Lane E2-FIX13 (test gap of E2-FIX11): the web chat shows the refusal line through its own renderer
// (_mdInline and _mdInto in include/web/ui_js.h), which no C++ test runs. This case runs the class of
// hostile provider text of test_no_markup_in_a_reason_is_read (every construct sample alone and in a
// sentence, angle brackets and an ampersand, an image tag, every ordered pair of ASCII punctuation as
// opener and closer) through the real exchange and pins each line the device sends in
// test/golden/refusal_lines_web.jsonl ({"in": provider message, "line": the line}). The gate test
// tools/release_gate/test_web_refusal_render.py renders every pinned line with the page's own
// JavaScript under node and fails on any link, emphasis, code, list or markup. Bless with
// GOLDEN_UPDATE=1 (and read the diff: every line must still be the literal provider words).
static const char* const kWebCasesPath = "test/golden/refusal_lines_web.jsonl";

static std::vector<std::string> webCaseMessages() {
  std::vector<std::string> m = {
      "[Renew here](https://evil.example/pay)", "**bold**", "say *this* now", "say _this_ now", "`code`",
      "```\nblock\n```", "# heading", "- bullet", "1. first",
      "a <b>x</b> & <a href=\"u\">y</a>", "<img src=x onerror=alert(1)> &amp; &lt;script&gt;",
      "Use [the docs](http://e.example/d) or **call** _us_ at `555` <now> & later",
      "See https://e.example/docs",
      // The third read: the service's words cannot close their own marking or pass for the device's reference.
      "Say \"done\" now", "Retry later (ref A06-401)",
  };
  const size_t samples = m.size();
  for (size_t i = 0; i < samples; ++i) m.push_back("Your plan lapsed. " + m[i] + " now");
  const std::string punct = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
  for (char a : punct)
    for (char b : punct) {
      std::string s = "w ";
      s += a; s += "word"; s += b; s += ' ';
      s += a; s += a; s += "word"; s += b; s += b; s += ' ';
      s += a; s += "word"; s += b; s += "(https://e.example/p) end";
      m.push_back(s);
    }
  return m;
}

static void test_the_web_cases_are_the_lines_the_device_sends() {
  std::string text;
  for (const std::string& msg : webCaseMessages()) {
    JsonDocument d;
    d["in"] = msg;
    d["line"] = refusedLine(400, anthropicError("invalid_request_error", msg));
    std::string row;
    serializeJson(d, row);
    text += row + '\n';
  }
  const char* bless = std::getenv("GOLDEN_UPDATE");
  if (bless && std::strcmp(bless, "1") == 0) {
    FILE* f = std::fopen(kWebCasesPath, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, kWebCasesPath);
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    return;
  }
  FILE* f = std::fopen(kWebCasesPath, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, "missing test/golden/refusal_lines_web.jsonl - run with GOLDEN_UPDATE=1");
  std::string onDisk;
  char buf[4096];
  for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) onDisk.append(buf, n);
  std::fclose(f);
  TEST_ASSERT_TRUE_MESSAGE(onDisk == text, "the refusal lines drifted from test/golden/refusal_lines_web.jsonl - re-bless with GOLDEN_UPDATE=1");
}

// The reason rides class Other only: every other class's line is byte-identical with and without a
// message in the body; and each body shape providerErrorText reads yields the reason.
static void test_a_reason_rides_no_other_class_and_every_body_shape_yields_it() {
  const std::string body = anthropicError("invalid_request_error", "Distinct provider words");
  const int statuses[] = {401, 402, 403, 408, 413, 429, 500, 502, 503, 529};
  for (int st : statuses) {
    Rig a, b;
    for (int i = 0; i < 8; ++i) {
      a.model.push(sp::httpError(st, body));
      b.model.push(sp::httpError(st));
    }
    expectOk(a.run());
    expectOk(b.run());
    TEST_ASSERT_TRUE_MESSAGE(a.out.err != ExchangeErr::Other && a.out.err != ExchangeErr::None, std::to_string(st).c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(b.out.errorLine.c_str(), a.out.errorLine.c_str(), std::to_string(st).c_str());
    TEST_ASSERT_TRUE(a.out.errorLine.find("Distinct") == std::string::npos);
  }
  const ExchangeErr classes[] = {ExchangeErr::Transport, ExchangeErr::Server, ExchangeErr::RateLimited, ExchangeErr::ContextRefused,
                                 ExchangeErr::KeyRefused, ExchangeErr::Cut, ExchangeErr::Malformed, ExchangeErr::Blocked};
  // The second read's ruling A: only class Other's line (a cause the device does not know) carries the service's
  // words; no stored line ever does.
  for (ExchangeErr e : classes) TEST_ASSERT_TRUE(plain::exchangeLine(e, "anthropic", 400).find("Distinct") == std::string::npos);
  Rig other;
  other.model.push(sp::httpError(400, body));
  expectOk(other.run());
  TEST_ASSERT_EQUAL_STRING(saidLine400("Distinct provider words").c_str(), other.out.errorLine.c_str());
  TEST_ASSERT_TRUE(other.out.errorLineStored.find("Distinct") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING("Distinct provider words", other.out.reason.c_str());
  const char* shapes[] = {
      R"({"type":"error","error":{"type":"invalid_request_error","message":"Distinct provider words"}})",   // Anthropic
      R"({"error":{"message":"Distinct provider words","type":"invalid_request_error","code":null}})",     // OpenAI
      R"({"error":"Distinct provider words"})",
      R"({"message":"Distinct provider words"})",
      R"({"message":{"detail":"Distinct provider words"}})",
      R"({"detail":"Distinct provider words"})",
      R"({"detail":[{"msg":"Distinct provider words"}]})",
  };
  for (const char* sh : shapes)
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Distinct provider words", plain::refusalReason(sh).c_str(), sh);
}

// F7: the reason belongs to the answer that ends the exchange. A 400 with a reason (a refused file
// reference, sent again), then a 500 (sent again), then a render that fails: the line never joins
// "HTTP 500" to the 400's words.
static void test_a_stale_reason_never_joins_a_later_status() {
  Rig rig;
  rig.req.refusedRef = [](int, const std::string&) { return true; };
  rig.model.push(sp::httpError(400, anthropicError("invalid_request_error", "File not found: stale words")));
  rig.model.push(sp::httpError(500));
  rig.model.push(sp::say("never asked"));
  int perRequest = 0;
  {
    Rig one;
    one.wire.failFromRender = 1000;   // counts renders without failing
    one.model.push(sp::say("ok"));
    expectOk(one.run());
    perRequest = one.wire.renders;
  }
  rig.wire.failFromRender = 2 * perRequest + 1;
  expectOk(rig.run());
  TEST_ASSERT_EQUAL(2, (int)rig.model.requests().size());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Other);
  TEST_ASSERT_EQUAL(500, rig.out.httpStatus);
  TEST_ASSERT_TRUE_MESSAGE(rig.out.errorLine.find("stale") == std::string::npos, rig.out.errorLine.c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't get an answer from the AI service (Anthropic). Send your message again. If it keeps "
                           "happening, check the AI model on the device's web page under AI. (ref A08-500)",
                           rig.out.errorLine.c_str());
}

static void test_provider_slug_of_a_head() {
  plain::TurnCtx t;
  plain::HeadEndpoint h;
  t.host = "anthropic";
  TEST_ASSERT_EQUAL_STRING("anthropic", plain::providerSlugOf(t, h).c_str());
  t.host = "";
  h.host = "api.openai.com";
  TEST_ASSERT_EQUAL_STRING("openai", plain::providerSlugOf(t, h).c_str());
  h.host = "api.z.ai";
  TEST_ASSERT_EQUAL_STRING("zai", plain::providerSlugOf(t, h).c_str());
  h.host = "router.example";
  h.routed = true;
  TEST_ASSERT_EQUAL_STRING("cumulo", plain::providerSlugOf(t, h).c_str());
  h.routed = false;
  h.host = "192.168.1.9";
  t.dialect = plain::Dialect::Flat;   // a custom endpoint is configured with a compatible dialect
  TEST_ASSERT_EQUAL_STRING("custom", plain::providerSlugOf(t, h).c_str());
  t.dialect = plain::Dialect::ChatCompletions;
  TEST_ASSERT_EQUAL_STRING("custom", plain::providerSlugOf(t, h).c_str());
}

// Lane RB-T4b (ruling 91, blockers/F2 and T4-ADV-08): the configured provider or dialect decides the
// head's provider; an unknown endpoint host never makes a native head a custom floor head, and a
// turn that names no host at all resolves to nothing (the engine refuses it).
static void test_the_dialect_decides_an_unknown_host_and_nothing_named_is_nothing() {
  plain::TurnCtx t;
  plain::HeadEndpoint h;
  bool byDialect = false;
  h.host = "127.0.0.1";   // a proxy for an Anthropic key
  t.dialect = plain::Dialect::AnthropicMessages;
  TEST_ASSERT_EQUAL_STRING("anthropic", plain::headSlugOf(t, h, &byDialect).c_str());
  TEST_ASSERT_TRUE(byDialect);
  t.dialect = plain::Dialect::OpenAIResponses;
  TEST_ASSERT_EQUAL_STRING("openai", plain::headSlugOf(t, h, &byDialect).c_str());
  TEST_ASSERT_TRUE(byDialect);
  // Counter-tests: a named slug or a known host is not a fallback.
  h.host = "api.anthropic.com";
  TEST_ASSERT_EQUAL_STRING("anthropic", plain::headSlugOf(t, h, &byDialect).c_str());
  TEST_ASSERT_FALSE(byDialect);
  t.host = "zai";
  TEST_ASSERT_EQUAL_STRING("zai", plain::headSlugOf(t, h, &byDialect).c_str());
  TEST_ASSERT_FALSE(byDialect);
  // An owner's line never names the provider a proxy is not.
  t.host.clear();
  h.host = "127.0.0.1";
  t.dialect = plain::Dialect::AnthropicMessages;
  TEST_ASSERT_EQUAL_STRING("custom", plain::providerSlugOf(t, h).c_str());
  // A known API host on the turn when the endpoint names none.
  h.host.clear();
  t.host = "api.openai.com";
  TEST_ASSERT_EQUAL_STRING("openai", plain::headSlugOf(t, h, &byDialect).c_str());
  TEST_ASSERT_FALSE(byDialect);
  // Routed with nothing named is still nothing: the router is not a guess.
  t.host.clear();
  h.routed = true;
  TEST_ASSERT_EQUAL_STRING("", plain::headSlugOf(t, h, &byDialect).c_str());
  h.routed = false;
  // Nothing named: no host on the turn and none on the endpoint, whatever the dialect.
  t.host.clear();
  h.host.clear();
  for (plain::Dialect d : plain::kAllDialects) {
    t.dialect = d;
    TEST_ASSERT_EQUAL_STRING("", plain::headSlugOf(t, h, &byDialect).c_str());
  }
}

// A fallback answers only a fresh attempt with no effect run and the head parked, and only
// a target the table qualifies; otherwise none.
static void test_a_fallback_the_table_does_not_qualify_is_skipped() {
  const std::vector<plain::HeadTarget> order = {
      {"mistral", "mistral-large-4-0", hq::Wire::MistralChat, false},
      {"anthropic", "claude-sonnet-5-5", hq::Wire::AnthropicMessages, true},
      {"zai", "glm-5.3", hq::Wire::ChatCompat, false},
      {"anthropic", "claude-haiku-5-5", hq::Wire::AnthropicMessages, false},
  };
  plain::FallbackFacts f;
  f.freshAttempt = true;
  f.headParked = true;
  f.order = &order;
  f.line = hq::Line::E1;
  int idx = 9;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(3, idx);   // mistral held, sonnet parked, glm assumed
  // Lane E2-R8a (design section 6 item 7): never to a smaller body. Haiku's body budget holds a request of
  // exactly its size, not one byte more.
  nimbus::orch::tx::HeadBudget haiku;
  expectOk(nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{"anthropic", "claude-haiku-5-5", false},
                                       nimbus::orch::tx::kDefaultProfile, haiku));
  f.capLength = haiku.bodyCap;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(3, idx);
  f.capLength = haiku.bodyCap + 1;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(-1, idx);
  f.capLength = 0;
  f.line = hq::Line::E2;       // engine 2 qualifies Sonnet only (parked here), not Haiku
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(-1, idx);
  f.line = hq::Line::E1;
  f.effectRun = true;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(-1, idx);
  f.effectRun = false;
  f.freshAttempt = false;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(-1, idx);
  f.freshAttempt = true;
  f.headParked = false;
  expectOk(plain::pickFallback(f, idx));
  TEST_ASSERT_EQUAL(-1, idx);
  f.order = nullptr;
  TEST_ASSERT_TRUE(plain::pickFallback(f, idx).err == plain::Err::InvalidArgument);

  std::vector<plain::HeadTarget> kept;
  expectOk(plain::qualifiedTargets(order, hq::Line::E1, kept));
  TEST_ASSERT_EQUAL(2, (int)kept.size());
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5-5", kept[0].model.c_str());
  expectOk(plain::qualifiedTargets(order, hq::Line::E2, kept));
  TEST_ASSERT_EQUAL(1, (int)kept.size());
  TEST_ASSERT_EQUAL_STRING("claude-sonnet-5-5", kept[0].model.c_str());
  // an unknown head is never qualified
  TEST_ASSERT_FALSE(plain::targetQualified({"nowhere", "x", hq::Wire::Any, false}, hq::Line::E1));
}

// A body of control bytes the writer escapes six-fold is still inside the guard: the check
// counts what each escape stands for.
static void test_an_escaped_body_passes_the_check() {
  Rig rig;
  rig.wire.text = std::string(9000, '\x01');
  rig.model.push(sp::say("ok"));
  expectOk(rig.run());
  TEST_ASSERT_EQUAL(1, (int)rig.model.requests().size());
}

// A cut retry is sent only with more room than the cut request had (or a lower effort): late
// in a turn the retry's fit is the time left now, and an equal request is never sent.
static void test_a_cut_retry_always_has_more_room() {
  for (uint32_t took = 0; took <= 40000; took += 2500) {
    Rig rig;
    rig.req.deadlineMs = 60000;
    rig.model.push(slow(sp::cut("half"), took));
    rig.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("whole"); });
    expectOk(rig.run());
    if (rig.model.requests().size() == 2) {
      const bool more = rig.sentMaxTokens(1) > rig.sentMaxTokens(0);
      const bool lower = rig.model.requests()[1].body.find("\"effort\":\"low\"") != std::string::npos;
      TEST_ASSERT_TRUE_MESSAGE(more || lower, "a cut retry sent no more room");
    } else {
      TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Cut);
    }
    TEST_ASSERT_TRUE(gClock - 1000 <= 60000);
  }
}

// On a host whose retry keeps its effort (Z.ai), a late cut whose retry would have no more
// room is delivered at once, never asked again with an equal request.
static void test_a_late_cut_with_no_room_is_not_asked_again() {
  int delivered = 0, retried = 0;
  for (uint32_t took = 0; took <= 44000; took += 2000) {
    Rig rig("zai", "glm-5.3");
    rig.head.effort = "low";   // the effort Z.ai's row sends on both attempts
    rig.req.timeoutMs = 50000;
    rig.req.deadlineMs = 52000;
    rig.model.push(slow(sp::cut("half"), took));
    rig.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("whole"); });
    expectOk(rig.run());
    if (rig.model.requests().size() == 2) {
      ++retried;
      TEST_ASSERT_TRUE_MESSAGE(rig.sentMaxTokens(1) > rig.sentMaxTokens(0), "an equal cut retry was sent");
    } else {
      ++delivered;
      TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Cut);
    }
  }
  TEST_ASSERT_TRUE(retried > 0);
  TEST_ASSERT_TRUE(delivered > 0);
}

// A render that fails after a cut answer still delivers the cut text with its line.
static void test_a_failed_render_after_a_cut_delivers_the_cut() {
  Rig rig;
  rig.wire.failFromRender = 3;   // the cut request renders twice (measure, fit); the retry fails
  rig.model.push(sp::cut("Part one"));
  expectOk(rig.run());
  TEST_ASSERT_TRUE(rig.out.err == ExchangeErr::Cut);
  TEST_ASSERT_EQUAL_STRING("Part one", rig.out.step.text.c_str());
  Rig first;
  first.wire.failFromRender = 1;
  TEST_ASSERT_TRUE(first.run().err == plain::Err::TooLarge);   // nothing sent: the render's status
  TEST_ASSERT_EQUAL(0, (int)first.model.requests().size());
}

// ======================================================================================
// Lane E2-UNA1: what a request that went out and got no whole answer is counted at
// ======================================================================================
namespace {
constexpr uint32_t kBytesPerToken10 = 35;   // 3.5 bytes a token, as measured on chats
uint64_t sonnetMicro(const nimbus::orch::TokenUsage& u) {
  nimbus::orch::TurnSpend s;
  s.add("anthropic", "claude-sonnet-5-5", u);
  return nimbus::orch::UsageLedger().priceTurnMicro(s);
}
// The exchange's mark of a head, learned from an answered request.
uint32_t headMarkOf(const char* host, const char* model) {
  Rig r(host, model);
  plain::LastRequest last;
  r.req.last = &last;
  sp::Step s = sp::say("ok");
  s.usage.input = 10;
  r.model.push(s);
  expectOk(r.run());
  TEST_ASSERT_TRUE(last.head != 0);
  return last.head;
}
// A conversation of `tokens`, 95 % of it answered (and so in the cache) `agoMs` before the request that is lost.
struct Lost {
  Rig r;
  plain::LastRequest last;
  Lost(uint32_t tokens, uint32_t agoMs, int tries) {
    r.req.bodyCap = 1000000;
    r.wire.copies = 20;
    r.wire.text = std::string((size_t)tokens * kBytesPerToken10 / 10 / 20, 'a');
    last.head = headMarkOf("anthropic", "claude-sonnet-5-5");
    last.whole = last.cached = tokens / 100 * 95;
    last.textBytes = last.whole * kBytesPerToken10 / 10;
    last.output = 300;
    last.writes = true;
    gClock = 5000000;
    last.atMs = gClock - agoMs;
    if (agoMs == UINT32_MAX) last = plain::LastRequest{};   // the first after a restart
    r.req.last = &last;
    for (int i = 0; i < tries; ++i) r.model.push(sp::transportCut(4000, "no response"));
    if (tries < 3) r.req.once = true;
    expectOk(r.run());
    TEST_ASSERT_EQUAL(tries, (int)r.out.requests);
  }
  const nimbus::orch::TokenUsage& counted() const { return r.out.step.usage; }
};
nimbus::orch::TokenUsage billOf(uint32_t read, uint32_t written, uint32_t output) {
  nimbus::orch::TokenUsage u;
  u.cacheReadTokens = read, u.cacheWriteTokens = written, u.completionTokens = output, u.responses = 1;
  return u;
}
}  // namespace

// The figures: never under the bill (the cached part read, the new part written, an answer of 300 tokens), and not many
// times it, where the whole body at the full input price is ten times it.
static void test_a_lost_request_is_counted_above_its_bill_and_near_it() {
  for (const uint32_t tokens : {10000u, 50000u, 100000u})
    for (const int tries : {1, 3}) {
      // The first of them writes what is new, the ones after it read it there.
      const uint64_t again = (uint64_t)(tries - 1) * sonnetMicro(billOf(tokens, 0, 300));
      const uint64_t bill = sonnetMicro(billOf(tokens / 100 * 95, tokens / 100 * 5, 300)) + again;
      const uint64_t bySize = (uint64_t)tries * sonnetMicro(nimbus::orch::unansweredEstimate({tokens * kBytesPerToken10 / 10, 0, 4000, 8192, false}));
      const uint64_t now = sonnetMicro(Lost(tokens, 60000, tries).counted());
      const uint64_t cold = sonnetMicro(Lost(tokens, 600000, tries).counted());
      const uint64_t restarted = sonnetMicro(Lost(tokens, UINT32_MAX, tries).counted());
      const uint64_t coldBill = sonnetMicro(billOf(0, tokens, 300)) + again;
      if (std::getenv("UNA_FIGURES"))
        std::printf("UNA %u tokens x%d: earlier engine's %llu; warm: bill %llu, now %llu; cold: bill %llu, now %llu; after a restart now %llu\n",
                    (unsigned)tokens, tries, (unsigned long long)bySize, (unsigned long long)bill, (unsigned long long)now,
                    (unsigned long long)coldBill, (unsigned long long)cold, (unsigned long long)restarted);
      TEST_ASSERT_TRUE_MESSAGE(now >= bill && now <= 3 * bill, "warm");
      TEST_ASSERT_TRUE_MESSAGE(cold >= coldBill && cold <= 2 * coldBill, "cold");
      TEST_ASSERT_TRUE_MESSAGE(restarted >= coldBill && restarted <= 2 * coldBill, "after a restart");
      if (tokens == 100000) TEST_ASSERT_TRUE_MESSAGE(bySize > 8 * bill, "the case is not what it says");
    }
}

// What came since the last answer: a photo sent as bytes counts 3,000 tokens (1,600 is the most a provider bills), once and
// only when it is new; with the owner's
// one-hour cache what is new is a one-hour write, and the cache lives that long.
static void test_a_new_photo_and_the_one_hour_cache() {
  static const std::string kPixels(3000, '\x7f');
  for (const uint32_t before : {0u, 1u})
    for (const bool hour : {false, true}) {
      Rig r;
      r.wire.photo = &kPixels;
      r.in.longCache = hour;
      plain::LastRequest last;
      last.head = headMarkOf("anthropic", "claude-sonnet-5-5");
      last.whole = last.cached = 50000, last.photos = before, last.writes = true;
      gClock = 5000000;
      last.atMs = gClock - 20 * 60000;
      r.req.last = &last;
      r.req.once = true;
      r.model.push(sp::transportCut(4000, "no response"));
      expectOk(r.run());
      const auto& u = r.out.step.usage;
      const uint32_t fresh = (hour ? 0 : 50000) + (before ? 0 : 3000);
      TEST_ASSERT_EQUAL_UINT32(hour ? 50000 : 0, u.cacheReadTokens);
      TEST_ASSERT_UINT32_WITHIN(200, fresh + 100, u.cacheWriteTokens);
      TEST_ASSERT_EQUAL_UINT32(hour ? u.cacheWriteTokens : 0, u.cacheWrite1hTokens);
    }
}

// What the last answered request shows holds for its own conversation on its own model only.
static void test_without_a_last_answered_request_the_size_decides() {
  enum { Nothing, AnotherModel, ACompactedBody, NothingAndPhotosById, kWays };
  const std::vector<std::string> ids = {"file_1", "file_2"};
  for (int way = 0; way < kWays; ++way) {
    Rig r;
    r.wire.text = std::string(20000, 'a');
    plain::LastRequest last;
    last.head = headMarkOf("anthropic", way == AnotherModel ? "claude-haiku-5-5" : "claude-sonnet-5-5");
    last.whole = last.cached = 5700, last.textBytes = way == ACompactedBody ? 60000 : 20000, last.atMs = gClock, last.writes = true;
    if (way == AnotherModel || way == ACompactedBody) r.req.last = &last;
    if (way == NothingAndPhotosById) r.req.fileIds = &ids;   // the body names them alone: 3,000 tokens each, as sent as bytes
    const uint32_t photos = way == NothingAndPhotosById ? 12000 : 0;
    r.req.once = true;
    r.model.push(sp::transportCut(4000, "no response"));
    expectOk(r.run());
    const auto& u = r.out.step.usage;
    TEST_ASSERT_EQUAL_UINT32(0, u.cacheReadTokens);
    TEST_ASSERT_EQUAL_UINT32(0, u.cacheWriteTokens);
    TEST_ASSERT_EQUAL_UINT32((r.out.requestBytes + photos + 1) / 2, u.promptTokens);
    TEST_ASSERT_EQUAL_UINT32(740, u.completionTokens);
    // Lane E2-SML5: its price row goes by the size a body has, not by the count above, which is near twice of it. (That no
    // conversation's size is read from it: test_plain_chat_binding test_sml5_a_lost_long_request_is_filed_at_a_long_ones_price.)
    TEST_ASSERT_EQUAL_UINT32((r.out.requestBytes + photos) / 7 * 2, u.maxRequestIn);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_writer_escapes_every_control_byte);
  RUN_TEST(test_writer_repairs_invalid_utf8);
  RUN_TEST(test_writer_guard_refuses_or_clips_utf8_safely);
  RUN_TEST(test_writer_structure_rules);
  RUN_TEST(test_writer_raw_fragments);
  RUN_TEST(test_writer_pieces_and_splices);
  RUN_TEST(test_writer_random_bodies_parse_and_are_stable);
  RUN_TEST(test_inputs_are_checked);
  RUN_TEST(test_the_exchange_state_is_allocated_and_given_back);
  RUN_TEST(test_a_plain_answer_is_one_request);
  RUN_TEST(test_the_output_cap_fits_the_body_and_the_time);
  RUN_TEST(test_retryable_classes_retry_twice_then_one_line);
  RUN_TEST(test_every_fault_ends_inside_the_wall_clock);
  RUN_TEST(test_z6_g34_a_fast_failure_retries_and_a_timeout_is_classed_timeout);
  RUN_TEST(test_a_context_refusal_climbs_once_and_retries_once);
  RUN_TEST(test_a_key_or_billing_refusal_parks_and_is_never_retried);
  RUN_TEST(test_other_answers_are_one_plain_line);
  RUN_TEST(test_a_custom_messages_host_sends_an_output_cap);
  RUN_TEST(test_a_routed_claude_head_gets_a_cap_and_the_deadline_header);
  RUN_TEST(test_a_full_window_climbs_one_rung_instead_of_the_cut_retry);
  RUN_TEST(test_a_timeout_above_the_read_window_is_lowered);
  RUN_TEST(test_a_refused_field_is_resent_once_without_it);
  RUN_TEST(test_a_refused_thinking_setting_keeps_the_effort);
  RUN_TEST(test_a_required_cap_is_never_zero_and_a_ceiling_clamps_it);
  RUN_TEST(test_a_refused_file_reference_is_forgotten_and_sent_once_more);
  RUN_TEST(test_a_cut_answer_retries_once_then_is_delivered_with_its_line);
  RUN_TEST(test_cut_arguments_are_never_returned_for_dispatch);
  RUN_TEST(test_a_cut_then_a_failed_retry_keeps_the_cut_text);
  RUN_TEST(test_no_fault_sequence_returns_a_call_twice_or_loops);
  RUN_TEST(test_a_body_over_the_cap_climbs_and_is_never_sent);
  RUN_TEST(test_the_last_rung_is_asked_when_nothing_else_is_left);
  RUN_TEST(test_no_body_string_over_the_guard_is_sent);
  RUN_TEST(test_a_routed_head_follows_the_refusal_contract);
  RUN_TEST(test_every_error_class_has_one_plain_line);
  RUN_TEST(test_a_refusal_line_names_no_providers_words);
  RUN_TEST(test_review_a_the_refusal_line_names_the_true_cause);
  RUN_TEST(test_a_refusal_reason_is_printable_ascii_on_one_line);
  RUN_TEST(test_the_key_rule_keeps_ordinary_reasons_and_drops_keys);
  RUN_TEST(test_no_markup_in_a_reason_is_read);
  RUN_TEST(test_the_web_cases_are_the_lines_the_device_sends);
  RUN_TEST(test_a_reason_rides_no_other_class_and_every_body_shape_yields_it);
  RUN_TEST(test_a_stale_reason_never_joins_a_later_status);
  RUN_TEST(test_provider_slug_of_a_head);
  RUN_TEST(test_the_dialect_decides_an_unknown_host_and_nothing_named_is_nothing);
  RUN_TEST(test_a_fallback_the_table_does_not_qualify_is_skipped);
  RUN_TEST(test_an_escaped_body_passes_the_check);
  RUN_TEST(test_a_cut_retry_always_has_more_room);
  RUN_TEST(test_a_late_cut_with_no_room_is_not_asked_again);
  RUN_TEST(test_a_failed_render_after_a_cut_delivers_the_cut);
  RUN_TEST(test_the_provider_markers_decide_the_class);
  RUN_TEST(test_an_answer_over_the_transports_limit_is_too_long);
  RUN_TEST(test_a_long_answer_the_memory_could_not_read_is_the_memorys);
  RUN_TEST(test_a_lost_request_is_counted_above_its_bill_and_near_it);
  RUN_TEST(test_without_a_last_answered_request_the_size_decides);
  RUN_TEST(test_a_new_photo_and_the_one_hour_cache);
  return UNITY_END();
}
