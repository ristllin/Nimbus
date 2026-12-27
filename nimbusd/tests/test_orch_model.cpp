// test_orch_model - CUM-425: in-app per-head model picks on a hosted instance,
// device parity with store::setOrchModel ("" -> provider default).
//
// The class rules under test (not one instance):
//   (a) applyOrchModel changes what modelFor resolves, bumps the change counter,
//       and rejects an unknown slug or a malformed selector at the seam.
//   (b) the pick is DURABLE: a fresh rig on the same data dir (a "pod restart")
//       still resolves it (models.txt), and clearing restores the default.
//   (c) the web POST /api/orch accepts the SAME field the device form posts
//       (orchM_<slug> / clr_orchM_<slug>) and GET /api/orch reports the resolved
//       model per head, so the shared web page reads one truth on both surfaces.
//   (d) the pick changes the WIRE: with only a Cumulo key, setting the cumulo
//       head's model to "zai/glm-4.5-flash" routes the next turn to the zai
//       upstream (/router/zai/v1) with the bare model id in the request body -
//       the same resolveRouterRoute rule the device head follows.
//   (e) while nobody picked a model, engine 2 runs on the one table of default models (lib/core
//       model_defaults.h), head and sub-agents, as a device does; engine 1 keeps its own line (E2-HST1, ruling 691).
//   (f) a pick stays, and moves nothing but its own role;
//   (g) a provider's own list changes nothing while it still offers the default, and the pick follows when it does not;
//   (h) the page shows the names the requests carry.
//
// Offline: injected FakeHttpTransport; no network, no real keys.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "../../test/support/fake_http.h"
#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_host.h"
#include "engine_thread.h"
#include "nimbus/orch/model_defaults.h"
#include "reply_buffer.h"
#include "rig.h"
#include "test_util.h"
#include "web_api.h"

using namespace nimbusd;
using harness_test::Exchange;
using harness_test::FakeHttpTransport;

static std::string chatBody(const std::string& content) {
  return std::string("{\"choices\":[{\"message\":{\"content\":\"") + content +
         "\"}}],\"usage\":{\"prompt_tokens\":42,\"completion_tokens\":7}}";
}

static void clearProviderEnv() {
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY",
                        "TAVILY_API_KEY", "CUMULO_API_KEY"})
    unsetenv(k);
}

static NimbusdRig::Options baseOpt(const std::string& tag) {
  NimbusdRig::Options opt;
  opt.dataDir = ndtest::scratchDir(tag) + "/data";
  ndtest::rmTree(ndtest::scratchDir(tag));
  opt.embeddings = false;
  opt.embedDims = 64;
  return opt;
}

// (a) The rig seam: apply, reject, and observe.
static void testApplySeam(ndtest::Ctx& c) {
  std::printf("  -- (a) applyOrchModel: applies, validates, bumps counter --\n");
  clearProviderEnv();
  Config cfg;
  NimbusdRig rig(cfg, baseOpt("orchm-a"));
  c.eq(rig.modelFor("cumulo"), "gpt-5.6", "cumulo head starts on the router default");
  const uint32_t gen0 = rig.keyGen();

  c.ok(rig.applyOrchModel("cumulo", "zai/glm-4.5-flash"), "a router selector applies");
  c.eq(rig.modelFor("cumulo"), "zai/glm-4.5-flash", "modelFor resolves the pick");
  c.ok(rig.keyGen() == gen0 + 1, "the change counter bumped (web poll observes it)");

  c.ok(!rig.applyOrchModel("nope", "gpt-5.6"), "an unknown provider slug is rejected");
  c.ok(!rig.applyOrchModel("cumulo", "bad model with spaces"),
       "a selector with spaces is rejected");
  c.ok(!rig.applyOrchModel("cumulo", std::string(65, 'a')),
       "an oversize selector is rejected");
  c.eq(rig.modelFor("cumulo"), "zai/glm-4.5-flash",
       "a rejected write never clobbers the stored pick");
}

// (b) Durability + clear-to-default across a restart.
static void testDurableAndClear(ndtest::Ctx& c) {
  std::printf("  -- (b) durable across a restart; empty clears to default --\n");
  clearProviderEnv();
  NimbusdRig::Options opt = baseOpt("orchm-b");
  {
    Config cfg;
    NimbusdRig rig(cfg, opt);
    c.ok(rig.applyOrchModel("cumulo", "zai/glm-4.5-flash"), "set the pick");
  }
  {
    Config cfg;                       // a brand-new rig == a pod restart
    NimbusdRig rig(cfg, opt);
    c.eq(rig.modelFor("cumulo"), "zai/glm-4.5-flash",
         "the pick survived the restart (models.txt)");
    c.ok(rig.applyOrchModel("cumulo", ""), "an empty model clears the pick");
    c.eq(rig.modelFor("cumulo"), "gpt-5.6", "cleared -> back on the router default");
  }
  {
    Config cfg;
    NimbusdRig rig(cfg, opt);
    c.eq(rig.modelFor("cumulo"), "gpt-5.6", "the clear is durable too");
  }
}

// (c) The web seam: the device form's field names, and an honest GET.
static void testWebSeam(ndtest::Ctx& c) {
  std::printf("  -- (c) POST /api/orch orchM_<slug> + GET reports orchModel --\n");
  clearProviderEnv();
  Config cfg;
  NimbusdRig rig(cfg, baseOpt("orchm-c"));
  EngineThread eng(&rig);
  eng.start();
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);

  ApiResp out;
  c.ok(api.handle("POST", "/api/orch", "orchM_cumulo=zai/glm-4.5-flash", out),
       "POST /api/orch with a model field is handled");
  c.ok(out.body.find("\"applied\":1") != std::string::npos,
       "the response reports one write applied");
  c.eq(rig.modelFor("cumulo"), "zai/glm-4.5-flash", "the pick applied through the web");

  ApiResp got;
  api.handle("GET", "/api/orch", "", got);
  c.ok(got.body.find("\"orchModel\":\"zai/glm-4.5-flash\"") != std::string::npos,
       "GET /api/orch reports the resolved cumulo model");

  ApiResp cleared;
  api.handle("POST", "/api/orch", "clr_orchM_cumulo=1", cleared);
  c.eq(rig.modelFor("cumulo"), "gpt-5.6", "clr_orchM_<slug> restores the default");
  eng.stop();
}

// (d) The class rule that matters on the wire: the pick re-routes the turn.
static void testPickChangesTheWire(ndtest::Ctx& c) {
  std::printf("  -- (d) cumulo pick zai/<m> routes the turn to /router/zai --\n");
  clearProviderEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_ORCHM", 1);

  FakeHttpTransport tx;
  Exchange e;
  e.status = 200;
  e.body = chatBody("{\\\"reply\\\":\\\"hi from zai\\\",\\\"memory\\\":\\\"\\\"}");
  tx.script.push_back(e);

  Config cfg;
  NimbusdRig rig(cfg, baseOpt("orchm-d"), &tx);
  c.ok(rig.applyOrchModel("cumulo", "zai/glm-4.5-flash"), "set the router selector");

  rig.say("owner", "hello");
  c.ok(!tx.seen.empty(), "the turn dispatched a request");
  if (!tx.seen.empty()) {
    const agent::HttpRequest& r = tx.seen[0];
    c.ok(r.path.find("/router/zai/chat/completions") != std::string::npos,
         "the dispatch path rides the zai upstream (no /v1 - Z.ai base carries its prefix)");
    c.ok(r.body.find("\"model\":\"glm-4.5-flash\"") != std::string::npos,
         "the request body carries the BARE model id (router prices it)");
    // The upstream prefix must never ride the model FIELD (the router would price
    // "zai/glm-4.5-flash" as unknown -> 403). It DOES appear elsewhere in the body,
    // in the [THIS TURN RUNS ON] input line that honestly names the cumulo head's
    // selector - so the check is scoped to the model field, not the whole body.
    c.ok(r.body.find("\"model\":\"zai/") == std::string::npos,
         "the upstream prefix never leaks into the model field");
  }
  clearProviderEnv();
}

// (e) to (h): the default models of engine 2.
using nimbus::orch::DefaultRole;
struct Slot {
  const char *slug, *env, *head, *sub, *oldHead;   // the table's two rows; the earlier engine's head
};
static const Slot kSlots[] = {
    {"anthropic", "ANTHROPIC_API_KEY", "claude-sonnet-5-5", "claude-haiku-5-5", "claude-haiku-5-5"},
    {"openai", "OPENAI_API_KEY", "gpt-5.6-luna", "gpt-6-luna", "gpt-5.6"},
    {"mistral", "MISTRAL_API_KEY", "mistral-large-4-0", "mistral-small-latest", "mistral-large-latest"},
    {"zai", "Z_AI_TOKEN", "glm-5.3", "glm-5.3-flash", "glm-5.3"},
    {"cumulo", "CUMULO_API_KEY", "gpt-5.6", "gpt-5.6-luna", "gpt-5.6"},
};
static NimbusdRig::Options engineOpt(const std::string& tag, int engine) {
  clearProviderEnv();
  unsetenv("Z_AI_TOKEN");
  NimbusdRig::Options o = baseOpt(tag);
  o.engine = engine;
  return o;
}
static std::string rowOf(NimbusdRig& rig, const std::string& slug, const char* field) {
  EngineThread eng(&rig);
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  ApiResp r;
  api.handle("GET", "/api/orch", "", r);
  JsonDocument d;
  (void)deserializeJson(d, r.body);
  return d["providers"][slug][field] | "";
}

static void testDefaultsOfTheTable(ndtest::Ctx& c) {
  std::printf("  -- (e) nobody picked: engine 2 runs on the table --\n");
  Config cfg;
  NimbusdRig two(cfg, engineOpt("orchm-e2", 2));
  for (const Slot& k : kSlots) {
    c.eq(two.modelFor(k.slug), k.head, std::string(k.slug) + ", the assistant");
    c.eq(two.subModelFor(k.slug), k.sub, std::string(k.slug) + ", sub-agents and summaries");
    c.eq(k.head, nimbus::orch::roleDefaultRow(k.slug, DefaultRole::Head)->fallback, "the table's row");
    c.eq(k.sub, nimbus::orch::roleDefaultRow(k.slug, DefaultRole::Sub)->fallback, "the table's row");
    c.ok(rowOf(two, k.slug, "orchModel") == k.head && rowOf(two, k.slug, "subModel") == k.sub, "and the page shows both");
  }
  c.eq(two.modelFor("custom") + two.subModelFor("custom"), "", "no row, no name");
  NimbusdRig one(cfg, engineOpt("orchm-e1", 1));
  for (const Slot& k : kSlots)
    c.ok(one.modelFor(k.slug) == k.oldHead && one.subModelFor(k.slug) == k.oldHead, std::string("the earlier engine is as it was: ") + k.slug);
}

static void testPicksStay(ndtest::Ctx& c) {
  std::printf("  -- (f) a person's pick stays --\n");
  const NimbusdRig::Options o = engineOpt("orchm-f", 2);
  {
    Config cfg;
    NimbusdRig rig(cfg, o);
    c.ok(rig.applyOrchModel("anthropic", "claude-opus-5") && rig.applySubModel("openai", "gpt-5.6"), "one head, one sub-agent");
  }
  Config cfg;
  NimbusdRig rig(cfg, o);   // the next start
  c.eq(rig.modelFor("anthropic"), "claude-opus-5", "the head's pick");
  c.eq(rig.subModelFor("anthropic"), "claude-haiku-5-5", "moves no sub-agent");
  c.eq(rig.subModelFor("openai"), "gpt-5.6", "the sub-agents' pick");
  c.eq(rig.modelFor("openai"), "gpt-5.6-luna", "moves no head");
  c.ok(rig.applyOrchModel("cumulo", "zai/glm-5.3") && rig.modelFor("cumulo") == "zai/glm-5.3", "a pick on the Cumulo key");
  c.ok(rig.applyOrchModel("anthropic", "") && rig.modelFor("anthropic") == "claude-sonnet-5-5", "cleared: the table again");
}

// A provider's model list as the instance reads it at a start.
static bool readsList(NimbusdRig& rig, FakeHttpTransport& tx, const Slot& k, const std::string& body) {
  Exchange e;
  e.status = 200;
  e.body = body;
  tx.script.push_back(e);
  return rig.verifyProvider(k.slug);
}
static std::string recorded(const std::string& slug) {
  std::ifstream f("../test/support/fixtures/models_2026-10/" + slug + ".json");
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void testDefaultsOverALiveList(ndtest::Ctx& c) {
  std::printf("  -- (g) the provider's own list --\n");
  for (const Slot& k : kSlots) {
    if (std::string(k.slug) == "cumulo") continue;
    const NimbusdRig::Options o = engineOpt(std::string("orchm-g-") + k.slug, 2);
    setenv(k.env, "test_ORCHM_LIST", 1);
    FakeHttpTransport tx;
    Config cfg;
    NimbusdRig rig(cfg, o, &tx);
    c.ok(readsList(rig, tx, k, recorded(k.slug)), std::string("the recorded list of ") + k.slug);
    c.eq(rig.modelFor(k.slug), k.head, "the head is as before it");
    c.eq(rig.subModelFor(k.slug), k.sub, "and so is a sub-agent");
  }
  const std::string router = R"({"object":"list","data":[{"id":"openai/gpt-5.6","object":"model","owned_by":"openai","size_class":"large"},)"
                             R"({"id":"openai/gpt-6-luna","object":"model","owned_by":"openai","size_class":"small"},)"
                             R"({"id":"openai/gpt-5.6-luna","object":"model","owned_by":"openai","size_class":"small"}]})";
  const std::string routerNoHead = R"({"object":"list","data":[{"id":"openai/gpt-5.6-luna","object":"model","owned_by":"openai","size_class":"small"}]})";
  const std::string routerDated = R"({"object":"list","data":[{"id":"openai/gpt-5.6-2026-12-01","object":"model","owned_by":"openai","size_class":"large"},)"
                                  R"({"id":"openai/gpt-5.6-luna","object":"model","owned_by":"openai","size_class":"small"}]})";
  const std::string without = R"({"data":[{"id":"claude-sonnet-5","type":"model"},{"id":"claude-opus-5","type":"model"}]})";
  const struct { const Slot& k; std::string list; const char *head, *sub; } more[] = {
      {kSlots[4], router, "gpt-5.6", "gpt-5.6-luna"},
      {kSlots[4], routerNoHead, "gpt-5.6", "gpt-5.6-luna"},
      {kSlots[4], routerDated, "gpt-5.6", "gpt-5.6-luna"},   // the router reads its own default, a dated name or not
      {kSlots[0], without, "claude-sonnet-5", "claude-haiku-5-5"}};
  for (const auto& m : more) {
    const NimbusdRig::Options o = engineOpt(std::string("orchm-g2-") + m.k.slug, 2);
    setenv(m.k.env, "cumulo_sk_test_ORCHM", 1);
    FakeHttpTransport tx;
    Config cfg;
    NimbusdRig rig(cfg, o, &tx);
    c.ok(readsList(rig, tx, m.k, m.list), std::string("a list of ") + m.k.slug);
    c.eq(rig.modelFor(m.k.slug), m.head, "the head: the router's own default, or the class's next model when the default is not offered");
    c.eq(rig.subModelFor(m.k.slug), m.sub, "the sub-agents");
  }
}

static void testThePageSaysWhatIsAsked(ndtest::Ctx& c) {
  std::printf("  -- (h) the requests carry the names the page shows --\n");
  namespace sp = harness_test::scripted;
  for (const char* pick : {"", "claude-opus-5"}) {
    const NimbusdRig::Options o = engineOpt("orchm-h", 2);
    setenv("ANTHROPIC_API_KEY", "sk-fake-orchm", 1);
    Config cfg;
    NimbusdRig rig(cfg, o);
    c.ok(!*pick || rig.applyOrchModel("anthropic", pick), "the pick is stored");
    sp::ScriptedProvider model{sp::Dialect::Anthropic};
    Engine2Options e;
    e.dataDir = o.dataDir;
    e.files = &rig.files();
    e.head = [&rig] { return rig.hostBadge(); };   // as main.cpp binds them
    e.model = [&rig] { return rig.modelFor(rig.hostBadge()); };
    e.summarizerModel = [&rig] { return rig.subModelFor(rig.hostBadge()); };
    e.key = [&rig] { return rig.engineKey(rig.hostBadge()); };
    e.utcOffsetMin = [](uint32_t) { return 0; };
    e.dayStartMin = [] { return uint16_t(240); };
    e.deliver = [](const std::string&, const std::string&) {};
    e.transport = &model;
    Engine2Host host(e);
    c.eq(host.start(), "", "engine 2 starts");
    model.push(sp::say("Yes."));
    (void)host.say("owner", "hello", "web");
    JsonDocument d;
    (void)deserializeJson(d, model.last().body);
    c.eq(d["model"] | "", rowOf(rig, "anthropic", "orchModel"), "the head's request");
    c.eq(host.binding()->config().summarizerModel, rowOf(rig, "anthropic", "subModel"), "summaries and routines");
  }
}

int main() {
  ndtest::Ctx c;
  std::printf("=== in-app model picks (T1, offline, CUM-425) ===\n");
  testApplySeam(c);
  testDurableAndClear(c);
  testWebSeam(c);
  testPickChangesTheWire(c);
  testDefaultsOfTheTable(c);
  testPicksStay(c);
  testDefaultsOverALiveList(c);
  testThePageSaysWhatIsAsked(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
