#include <sys/stat.h>
// test_mistral_workspace - offline (T1/T2) proof that a hosted instance gates
// Mistral Studio connectors exactly like the device: usable once the key's
// workspace LISTS the connector as active in GET /v1/connectors (is_authenticated is
// a hint only - it reads false for connectors that demonstrably work), fail-closed
// before the first answer, and one auth-stamped view behind the model catalog,
// GET /api/connectors and the /api/tools Capabilities rows so they cannot disagree.
//
// Class rules covered:
//   (a) the discovery sweep's requests (host/path/bearer: the list by its cursor, then each
//       connector's three credentials scopes; lane E2-C1) and the listed => usable flip;
//   (b) no signal (non-200, transport error, junk) keeps the last answer;
//   (c) no request at all without a Mistral key;
//   (d) a Mistral key change drops the answer (device resetMistralConnectorsProbe);
//   (e) the head the catalog names is the RESOLVED head (first keyed / pinned);
//   (f) the web surface: /api/connectors auth, /api/connectors/catalog, /api/tools
//       rows, /api/orch routing fields, and the background probes queued by
//       /api/verify, a connectors write and a Mistral key write;
//   (g) agreement: for every connector, the badge, the catalog note and the
//       Capabilities availability tell the same story.
// Offline: an injected FakeMistralRoutes (answers by path) or FakeHttpTransport; no network, no
// real keys.
#include <chrono>
#include <cstdio>
#include <string>
#include <atomic>
#include <thread>

#include "../../test/support/fake_http.h"
#include "fake_mistral_routes.h"
#include "engine_thread.h"
#include "reply_buffer.h"
#include "rig.h"
#include "test_util.h"
#include "web_api.h"

using namespace nimbusd;
using harness_test::Exchange;
using harness_test::FakeHttpTransport;

static bool has(const std::string& hay, const std::string& needle) {
  return hay.find(needle) != std::string::npos;
}

static void clearEnv() {
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY",
                        "TAVILY_API_KEY", "CUMULO_API_KEY", "Z_AI_TOKEN"})
    unsetenv(k);
}

static NimbusdRig::Options opts(const std::string& tag, const std::string& prio) {
  NimbusdRig::Options o;
  o.dataDir = ndtest::scratchDir(tag) + "/data";
  ndtest::rmTree(ndtest::scratchDir(tag));
  o.embeddings = false;
  o.embedDims = 64;
  o.priority = prio;
  return o;
}

// The live shape (2026-09-27): every item active, google_calendar and notion
// is_authenticated:false, document_library true. Trimmed to the fields we read.
static const char* kListing =
    "{\"items\":["
    "{\"id\":\"u-notion\",\"name\":\"notion\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"u-slack\",\"name\":\"slack\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"u-gcal\",\"name\":\"google_calendar\",\"is_authenticated\":false,\"active\":true},"
    "{\"id\":\"u-lib\",\"name\":\"document_library\",\"is_authenticated\":true,\"active\":true}"
    "],\"pagination\":{\"next_cursor\":null,\"page_size\":4}}";


// A Lumi-shaped registry: gcal (web-UI default cid), notion, slack on Mistral, a
// Studio connector the workspace does not offer, and a Mistral built-in.
static const char* kBlob =
    "[{\"name\":\"gcal\",\"type\":\"gcal\",\"prov\":\"mistral\",\"kind\":\"connector\","
    "\"cid\":\"connector_googlecalendar\",\"en\":1},"
    "{\"name\":\"notion\",\"type\":\"notion\",\"prov\":\"mistral\",\"kind\":\"connector\",\"cid\":\"notion\",\"en\":1},"
    "{\"name\":\"slack\",\"type\":\"slack\",\"prov\":\"mistral\",\"kind\":\"connector\",\"cid\":\"slack\",\"en\":1},"
    "{\"name\":\"ghost\",\"type\":\"ghost\",\"prov\":\"mistral\",\"kind\":\"connector\",\"cid\":\"not_offered\",\"en\":1},"
    "{\"name\":\"web_search\",\"type\":\"web_search\",\"prov\":\"mistral\",\"kind\":\"builtin\",\"en\":1}]";

static const nimbus::orch::ConnectorInfo* find(const std::vector<nimbus::orch::ConnectorInfo>& cs,
                                               const char* name) {
  for (const auto& c : cs)
    if (c.name == name) return &c;
  return nullptr;
}

static int authOf(const NimbusdRig& rig, const char* name) {
  auto cs = rig.connectorsView();
  const auto* c = find(cs, name);
  return c ? c->auth : -9;
}

// (a) + (b): the probe flips listed connectors usable; no-signal keeps the answer.
static void testProbeFlipsAndKeeps(ndtest::Ctx& c) {
  std::printf("  -- (a)(b) discovery: listed => usable; no signal keeps the last answer --\n");
  clearEnv();
  FakeMistralRoutes tx;
  tx.listing = kListing;
  tx.creds["notion/user"] = oneCredential("notion_cred1", "Made-up workspace");

  Config cfg;
  NimbusdRig rig(cfg, opts("mws-a", "mistral,openai,anthropic"), &tx);
  rig.applyProviderKey("mistral", "mk_TEST_KEY_1");
  c.eq(rig.connectors().replaceBlob(kBlob), "", "the Lumi-shaped registry saves");

  // Fail-closed before any answer, and the catalog says why.
  c.eqi(authOf(rig, "gcal"), 2, "unprobed: gcal is NOT usable (fail-closed)");
  c.ok(has(rig.connectorsCatalog(), "gcal (unconfirmed: the Mistral workspace has not been checked"),
       "unprobed: the catalog says the workspace was not checked (not 'enable it in Mistral')");
  c.ok(!rig.workspaceProbed(), "no workspace answer yet");

  c.ok(rig.refreshMistralWorkspace(), "a 200 listing lands an answer");
  const auto seen = tx.seen();
  // Engine 1 (this rig): no GET /v1/whoami; lane E2-C2 asks it first on engine 2 only (test_engine2_connectors).
  c.eqi((long)seen.size(), 1 + 4 * 3, "one list page, then three credentials scopes for each of 4 connectors");
  c.ok(tx.count("/v1/whoami") == 0, "an engine-1 sweep never asks whose key it is");
  if (!seen.empty()) {
    const auto& r = seen[0];
    c.eq(r.method, "GET", "the sweep's requests are GETs");
    c.ok(has(r.path, "/v1/connectors?page_size=4"), "the list is read in small pages");
    bool bearer = false;
    for (const auto& h : r.headers)
      if (h.first == "Authorization" && h.second == "Bearer mk_TEST_KEY_1") bearer = true;
    c.ok(bearer, "the sweep carries the configured Mistral key as the bearer");
    c.ok(has(seen[1].path, "/v1/connectors/notion/user/credentials"), "then the first connector's user accounts");
  }
  c.eqi(tx.count("/tools"), 0, "no tools request in the sweep");
  c.eqi(authOf(rig, "gcal"), 1, "listed (no account yet) => gcal USABLE");
  c.eqi(authOf(rig, "notion"), 1, "listed notion => usable");
  c.eqi(authOf(rig, "slack"), 1, "listed slack => usable");
  c.eqi(authOf(rig, "ghost"), 2, "a Studio connector the workspace does not list => refused");
  c.eqi(authOf(rig, "web_search"), -1, "a built-in stays provider-side (-1)");
  const std::string cat = rig.connectorsCatalog();
  c.ok(has(cat, "gcal (for the owner's gcal data only: call it for that even though Mistral says it is not "
                "signed in;"),
       "the catalog carries the not-signed-in hint for gcal (no account), scoped to its own data (CUM-822)");
  c.ok(!has(cat, "always try it first"), "the hint claims no priority over web search (CUM-822)");
  c.ok(!has(cat, "gcal (not usable"), "the hint never gates: gcal is not called unusable");
  c.ok(has(cat, "ghost (not attached: the owner's Mistral workspace does not offer it"),
       "the unlisted connector points the owner at Mistral and is not sent");
  const std::string disc = rig.discoveredJson();
  c.ok(has(disc, "\"cred\":\"notion_cred1\"") && has(disc, "\"state\":\"not checked\""),
       "the registry names the account, not checked yet");
  c.ok(!has(disc, "mk_TEST_KEY"), "no key in the registry's view");

  tx.listStatus = 401;
  c.ok(!rig.refreshMistralWorkspace(), "a 401 is no signal");
  c.eqi(rig.workspaceProbe().status, 401, "the outcome records the 401");
  tx.listStatus = 0;
  c.ok(!rig.refreshMistralWorkspace(), "a transport failure is no signal");
  c.eqi(rig.workspaceProbe().status, 0, "the outcome records the transport failure");
  tx.listStatus = 200;
  tx.listing = "<html>bad gateway</html>";
  c.ok(!rig.refreshMistralWorkspace(), "an unparseable 200 is no signal");
  c.eqi(authOf(rig, "gcal"), 1, "after three no-signal sweeps gcal is STILL usable (last answer kept)");
  c.ok(has(rig.discoveredJson(), "notion_cred1"), "and the registry keeps its accounts");
  clearEnv();
}

// (c) + (d): no request without a key; a key change drops the answer until a fresh sweep.
static void testProbeGatesAndKeyReset(ndtest::Ctx& c) {
  std::printf("  -- (c)(d) discovery gating + Mistral key change resets --\n");
  clearEnv();
  FakeMistralRoutes tx;
  tx.listing = kListing;
  Config cfg;
  NimbusdRig rig(cfg, opts("mws-c", "mistral"), &tx);
  c.eq(rig.connectors().replaceBlob(kBlob), "", "registry saved");
  c.ok(!rig.refreshMistralWorkspace(), "no Mistral key: no sweep");
  c.eqi((long)tx.seen().size(), 0, "no request was made");
  rig.applyProviderKey("mistral", "mk_TEST_KEY_2");
  c.ok(rig.refreshMistralWorkspace(), "with a key the sweep runs");
  c.eqi(authOf(rig, "gcal"), 1, "gcal usable");
  rig.applyProviderKey("mistral", "mk_TEST_KEY_3");
  c.eqi(authOf(rig, "gcal"), 2, "a new Mistral key drops the answer (fail-closed until re-probe)");
  c.ok(!rig.workspaceProbed(), "the workspace reads unchecked again");
  c.eq(rig.discoveredJson(), "null", "and the old key's registry is gone");
  clearEnv();
}

// (e) the catalog names the head the turn actually runs on.
static void testResolvedHead(ndtest::Ctx& c) {
  std::printf("  -- (e) the catalog's 'YOU are here' is the resolved head --\n");
  clearEnv();
  FakeHttpTransport tx;
  Config cfg;
  NimbusdRig rig(cfg, opts("mws-e", "openai,anthropic,mistral,cumulo"), &tx);
  rig.applyProviderKey("mistral", "mk_TEST_KEY_4");
  c.eq(rig.hostBadge(), "mistral",
       "priority led by unkeyed openai/anthropic resolves to the first KEYED provider");
  c.eq(rig.connectors().replaceBlob(kBlob), "", "registry saved");
  c.ok(has(rig.connectorsCatalog(), "You are currently running on mistral"),
       "the catalog says the turn runs on mistral (not the unkeyed first token)");
  rig.applyProviderKey("openai", "sk_TEST_KEY_5");
  c.eq(rig.hostBadge(), "mistral", "a key of another provider does not change who answers (ruling 746)");

  NimbusdRig::Options pinned = opts("mws-e2", "openai,mistral");
  pinned.orchHost = "mistral";
  pinned.subPriority = "openai,mistral,anthropic";
  NimbusdRig rig2(cfg, pinned, &tx);
  c.eq(rig2.hostBadge(), "mistral", "an explicit orchHost pin wins");
  c.eq(rig2.subPriority(), "openai,mistral,anthropic", "the sub ladder is its own setting");
  NimbusdRig rig3(cfg, opts("mws-e3", "openai,mistral"), &tx);
  c.eq(rig3.subPriority(), "openai,mistral", "an unset sub ladder follows the head priority");
  clearEnv();
}

// (h) CUM-821/822 on a Virtual Nimbus: the head's own web.search (a Tavily key) is a web
// route when the head can call tools, and a provider the shared park holds off is PAUSED
// with no spawn line (review of 4e9cf28f: the VN catalog never read either).
static void testWebRouteAndPauses(ndtest::Ctx& c) {
  std::printf("  -- (h) web.search is a web route; a held-off provider is PAUSED --\n");
  clearEnv();
  setenv("TAVILY_API_KEY", "tv_TEST_KEY_1", 1);
  FakeHttpTransport tx;
  Config cfg;
  NimbusdRig rig(cfg, opts("mws-h", "mistral,openai"), &tx);
  rig.applyProviderKey("mistral", "mk_TEST_KEY_6");
  rig.applyProviderKey("openai", "sk_TEST_KEY_7");
  c.eq(rig.connectors().replaceBlob(
           "[{\"name\":\"notion\",\"type\":\"notion\",\"prov\":\"mistral\",\"kind\":\"connector\","
           "\"cid\":\"notion\",\"en\":1}]"),
       "", "a Notion card, no Mistral web_search card");
  const std::string cat = rig.connectorsCatalog();
  c.ok(has(cat, "call web.search on your own turn"), "the head's web.search is named as a web route");
  c.ok(!has(cat, "none is available"), "the line never says no web search exists");
  c.ok(!has(rig.connectorsCatalog(false), "call web.search"), "a head that cannot call tools is not offered it");
  nimbus::orch::providerPark().clear();
  nimbus::orch::providerPark().pause("openai", nimbus::orch::kPauseProviderLimit);
  const std::string held = rig.connectorsCatalog();
  c.ok(has(held, "- openai: PAUSED. OpenAI is paused by the owner's monthly limit"), "a paused provider is PAUSED");
  c.ok(!has(held, "spawn on openai"), "and is no spawn target");
  nimbus::orch::providerPark().resume("openai", nimbus::orch::kPauseProviderLimit);
  c.ok(!has(rig.connectorsCatalog(), "PAUSED"), "it returns when the pause lifts");
  nimbus::orch::providerPark().clear();
  clearEnv();
}

// (i) Check of c962b5d0: the head's web.search route follows whether THIS head runs the tool
// loop, the device's rule (orch::headRunsToolLoop) on the rig's engine closure: a Z.ai head
// and a Cumulo-only head on the default openai upstream both run the loop (the route stays:
// the one-key onboarding path). The unit table in test_harness_turn holds the negative case.
static void testWebRouteFollowsTheHead(ndtest::Ctx& c) {
  std::printf("  -- (i) web.search is offered only to a head that runs the tool loop --\n");
  const char* blob =
      "[{\"name\":\"notion\",\"type\":\"notion\",\"prov\":\"mistral\",\"kind\":\"connector\","
      "\"cid\":\"notion\",\"en\":1}]";
  struct Case { const char* env; const char* prio; const char* head; bool route; };
  const Case cases[] = {{"Z_AI_TOKEN", "zai", "zai", true}, {"CUMULO_API_KEY", "cumulo", "cumulo", true}};
  for (const Case& k : cases) {
    clearEnv();
    setenv("TAVILY_API_KEY", "tv_TEST_KEY_2", 1);
    setenv(k.env, "tk_TEST_KEY_8", 1);
    FakeHttpTransport tx;
    Config cfg;
    NimbusdRig rig(cfg, opts(std::string("mws-i-") + k.head, k.prio), &tx);
    c.eq(rig.connectors().replaceBlob(blob), "", "a Notion card");
    c.eq(rig.hostBadge(), k.head, "the head resolves");
    const std::string cat = rig.connectorsCatalog(rig.headRunsTools(rig.hostBadge()));
    c.ok(has(cat, "call web.search on your own turn") == k.route,
         k.route ? "the head is offered its web.search" : "the head is not offered web.search");
    // GET /api/connectors/catalog renders by the engine's rule too (check of abe4c6a8).
    EngineThread eng(&rig);
    eng.start();
    ReplyBuffer replies;
    WebApi api(&rig, &eng, &replies);
    ApiResp out;
    api.handle("GET", "/api/connectors/catalog", "", out);
    c.ok(has(out.body, "call web.search on your own turn") == k.route,
         k.route ? "the catalog endpoint offers the head web.search"
                 : "the catalog endpoint offers the head no web.search");
  }
  clearEnv();
}

static std::string get(WebApi& api, const std::string& path) {
  ApiResp out;
  api.handle("GET", path, "", out);
  return out.body;
}
static ApiResp post(WebApi& api, const std::string& path, const std::string& body) {
  ApiResp out;
  api.handle("POST", path, body, out);
  return out;
}

// Wait (bounded, 30 s) for a background sweep that sends more than `after` requests to end.
static bool waitForSweep(const NimbusdRig& rig, uint32_t after) {
  for (int i = 0; i < 1500; i++) {   // the engine pumps a pass at most once a second when idle
    if (rig.workspaceProbe().runs > after && !rig.discoveryChecking()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

// The (connector name) -> Capabilities availability map out of /api/tools.
static std::string availabilityOf(const std::string& toolsBody, const std::string& name) {
  JsonDocument d;
  if (deserializeJson(d, toolsBody)) return "";
  for (JsonObjectConst o : d["tools"].as<JsonArrayConst>())
    if (std::string(o["group"] | "") == "connector" && name == (const char*)(o["name"] | ""))
      return (const char*)(o["availability"] | "");
  return "";
}
static int badgeAuthOf(const std::string& connBody, const std::string& name) {
  JsonDocument d;
  if (deserializeJson(d, connBody)) return -9;
  for (JsonObjectConst o : d["configured"].as<JsonArrayConst>())
    if (name == (const char*)(o["name"] | "")) return o["auth"].is<int>() ? o["auth"].as<int>() : -8;
  return -9;
}

static std::string formEncode(const std::string& key, const std::string& v) {
  std::string out = key + "=";
  for (char ch : v) {
    if (isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == '.') { out += ch; continue; }
    char b[4];
    std::snprintf(b, sizeof b, "%%%02X", (unsigned char)ch);
    out += b;
  }
  return out;
}

// GET /api/tools, retried past the honest 503 it answers while the engine is busy.
static std::string toolsWhenIdle(WebApi& api) {
  for (int i = 0; i < 100; i++) {
    ApiResp r;
    api.handle("GET", "/api/tools", "", r);
    if (r.status == 200) return r.body;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return "";
}

// (g) agreement, per connector: badge auth <=> Capabilities availability <=> catalog.
static void checkSurfacesAgree(ndtest::Ctx& c, WebApi& api, const std::string& conns) {
  const std::string tools = toolsWhenIdle(api);
  const std::string cat = get(api, "/api/connectors/catalog");
  c.ok(has(cat, "[PROVIDERS & CONNECTORS]"), "GET /api/connectors/catalog returns the model block");
  for (const char* n : {"gcal", "notion", "slack", "ghost"}) {
    const int a = badgeAuthOf(conns, n);
    const std::string av = availabilityOf(tools, n);
    // The row names every not-usable state: no credential, not attached (the
    // workspace does not offer it) or unconfirmed (not checked yet).
    const bool catalogUsable = !has(cat, std::string(n) + " (not usable") &&
                               !has(cat, std::string(n) + " (not attached") &&
                               !has(cat, std::string(n) + " (unconfirmed");
    const bool usable = a == 1;
    // Studio connectors ride sub-agents on a hosted instance, so usable reads
    // "subsessions-only" even with mistral as the head.
    c.ok(usable == (av == "subsessions-only") && usable == catalogUsable,
         std::string(n) + ": badge auth, Capabilities availability and catalog agree (" +
             std::to_string(a) + "/" + av + ")");
  }
}

// (h) lane E2-CURB: a tool server that refused its token: the card and the assistant's list say so, until he saves another.
static void testRefusedToken(ndtest::Ctx& c) {
  std::printf("  -- (h) a service refused the token --\n");
  clearEnv();
  FakeMistralRoutes tx;
  Config cfg;
  NimbusdRig::Options o = opts("mws-h", "openai,anthropic,mistral,cumulo");
  NimbusdRig rig(cfg, o, &tx);
  EngineThread eng(&rig);
  eng.start();
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  const char* url = "https://tools.example.com/mcp";
  const auto save = [&](const char* tok) {
    return post(api, "/api/connectors", formEncode("patch", std::string(R"({"name":"repo","prov":"any","kind":"mcp","en":1,"dev":1,"appr":1,"url":")") +
                                                                url + R"(","tok":")" + tok + "\"}")).status;
  };
  const auto told = [&] { return agent::plain::connectorLine(rig.connectorFacts(), true, true); };
  c.eqi(save("stale-token"), 200, "his own server, with a token");
  c.eqi(badgeAuthOf(get(api, "/api/connectors"), "repo"), 1, "before it was asked the card says that a token is there");
  c.ok(!has(told(), "repo"), "and the assistant's line says nothing of it: " + told());
  rig.tokenRefusals().answered("repo", url, "stale-token", 401, true);
  c.eqi(badgeAuthOf(get(api, "/api/connectors"), "repo"), 0, "the service answered 401: the card says refused");
  c.eqi(authOf(rig, "repo"), 0, "and so does the view the assistant's requests are made of");
  c.ok(has(told(), "refused their sign-in or token: repo."), "the assistant reads it in its list: " + told());
  c.eqi(save("new-token"), 200, "he saves another token");
  c.eqi(badgeAuthOf(get(api, "/api/connectors"), "repo"), 1, "which was not refused");
  c.ok(!has(told(), "repo"), "and the line is gone");
  eng.stop();
}

// (f) + (g): the web surface, driven through the real WebApi + engine thread.
static void testWebSurface(ndtest::Ctx& c) {
  std::printf("  -- (f)(g) web surface: badges, catalog, capabilities, background probes --\n");
  clearEnv();
  // Since CUM-545 a verify and a key write also read the key's model list (the badge + the
  // picker catalog); the routes answer by path, so the interleaving with the sweep is free.
  FakeMistralRoutes tx;   // sweep #1 (connectors write): an empty workspace
  Config cfg;
  NimbusdRig::Options o = opts("mws-f", "openai,anthropic,mistral,cumulo");
  o.discoveryGapMs = 1;   // whole sweeps within the test's waits
  o.discoveryRetryMs = 1;
  o.subPriority = "openai,mistral,anthropic";
  NimbusdRig rig(cfg, o, &tx);
  rig.applyProviderKey("mistral", "mk_TEST_KEY_6");
  EngineThread eng(&rig);
  eng.start();
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);

  const std::string orch = get(api, "/api/orch");
  c.ok(has(orch, "\"provPrio\":\"openai,anthropic,mistral,cumulo\"") &&
           has(orch, "\"subPrio\":\"openai,mistral,anthropic\"") && has(orch, "\"orchHost\":\"\""),
       "/api/orch reports the head ladder, the sub ladder and the (unpinned) orchHost");

  // A connectors write with the workspace unchecked queues a probe; the empty
  // workspace is a REAL answer, so every Studio connector reads refused.
  {   // CUM-514 gate: the hosted save refuses a token with a space inside, with the device's sentence
    const ApiResp bad = post(api, "/api/connectors",
                             formEncode("patch", R"({"name":"github","prov":"openai","kind":"mcp","en":1,)"
                                                 R"("url":"https://api.githubcopilot.com/mcp/","tok":"ghp_abc def"})"));
    c.eqi(bad.status, 400, "POST /api/connectors refuses a token with a space inside");
    c.ok(has(bad.body, "The token for github has a space or a hidden character in it. Paste just the token and save again."),
         "the refusal carries the device's sentence for the page to show");
  }
  c.eqi(post(api, "/api/connectors", formEncode("blob", kBlob)).status, 200, "POST /api/connectors saves the registry");
  c.ok(waitForSweep(rig, 0), "the write queued a discovery sweep (it was unchecked)");
  c.eqi(badgeAuthOf(get(api, "/api/connectors"), "gcal"), 2,
        "an empty workspace: the gcal badge reads refused (auth 2)");

  // POST /api/verify provider=mistral re-probes; the live-shaped listing flips gcal.
  tx.listing = kListing;   // sweep #2 (/api/verify)
  uint32_t runs = rig.workspaceProbe().runs;
  c.eqi(post(api, "/api/verify", "provider=mistral").status, 200, "POST /api/verify accepted");
  c.ok(waitForSweep(rig, runs) && rig.workspaceProbe().noted, "verify ran a discovery sweep");
  c.eqi(post(api, "/api/verify", "provider=openai").status, 200, "a verify for an unkeyed provider is acknowledged");
  const std::string conns = get(api, "/api/connectors");
  c.eqi(badgeAuthOf(conns, "gcal"), 1, "after verify the gcal badge reads usable (auth 1)");
  c.ok(has(conns, "\"host\":\"mistral\""), "the badge host is the resolved head (mistral)");
  c.ok(!has(conns, "mk_TEST_KEY"), "no key material in the connectors view");
  c.ok(!has(conns, "\"discovered\""), "an engine-1 instance serves no discovered list (round 3)");

  checkSurfacesAgree(c, api, conns);

  // A Mistral key write resets the answer and queues a fresh probe.
  runs = rig.workspaceProbe().runs;
  c.eqi(post(api, "/api/orch", "mistKey=mk_TEST_KEY_7_WEB").status, 200, "POST /api/orch mistKey saves");
  c.ok(waitForSweep(rig, runs), "the key write queued a fresh discovery sweep");
  c.eqi(authOf(rig, "gcal"), 1, "the sweep under the new key restores gcal");
  bool newBearer = false;
  const auto seen = tx.seen();
  for (const auto& r : seen)
    if (has(r.path, "/v1/connectors"))
      for (const auto& h : r.headers)
        if (h.first == "Authorization" && h.second == "Bearer mk_TEST_KEY_7_WEB") newBearer = true;
  c.ok(newBearer, "the sweep used the NEW key");
  for (int i = 0; i < 150 && tx.count("/v1/models") < 2; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  c.eqi((long)tx.count("/v1/connectors?"), 3, "three list reads (write, verify, key change)");
  c.eqi((long)tx.count("/v1/models"), 2, "two model-list reads (verify, key change); no stray requests");
  eng.stop();
  clearEnv();
}

// (h) probe coalescing + a hostile prov never reaches the page as markup + a slow
// background probe never turns a queued settings save into a false failure.
static void testCoalesceTagAndQueuedSave(ndtest::Ctx& c) {
  std::printf("  -- (h) coalesced probes, safe capability tags, queued saves --\n");
  clearEnv();
  FakeHttpTransport tx;
  Config cfg;
  NimbusdRig rig(cfg, opts("mws-h", "mistral"), &tx);
  c.ok(rig.claimProbe(), "the first probe request claims the slot");
  c.ok(!rig.claimProbe(), "a second request while one is queued is coalesced");
  rig.refreshMistralWorkspace();   // no key: no request, but the claim is released
  c.ok(rig.claimProbe(), "once the probe runs, a new request can queue one again");
  c.eqi((long)tx.seen.size(), 0, "no request without a key");

  c.eq(rig.connectors().replaceBlob(
           "[{\"name\":\"x\",\"prov\":\"<img src=x onerror=alert(1)>\",\"kind\":\"builtin\",\"en\":1}]"),
       "", "a blob with a markup-shaped prov saves (the device accepts it too)");
  EngineThread eng(&rig);
  eng.start();
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  std::string tools;
  for (int i = 0; i < 100 && tools.empty(); i++) {
    ApiResp r;
    api.handle("GET", "/api/tools", "", r);
    if (r.status == 200) tools = r.body;
    else std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  c.ok(!has(tools, "<img") && has(tools, "\"tag\":\"custom builtin\""),
       "the capability tag never carries markup (it reads custom)");

  eng.postWork([] { std::this_thread::sleep_for(std::chrono::milliseconds(6500)); });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  ApiResp busyRead;
  api.handle("GET", "/api/tools", "", busyRead);
  c.eqi(busyRead.status, 503, "a read during background work answers busy at once");
  ApiResp save;
  api.handle("POST", "/api/orch", "orchM_mistral=mistral-small-latest", save);
  c.eqi(save.status, 200, "a save queued behind a long probe is not a 503");
  c.ok(has(save.body, "\"queued\":true"), "it says it is queued (and it does apply)");
  // A read queued now runs AFTER the save (the engine thread is FIFO).
  auto after = eng.dispatchRead([&rig] { return rig.modelFor("mistral"); });
  const bool ran = after.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
  c.ok(ran && after.get() == "mistral-small-latest", "the queued model save applied");
  eng.stop();
  clearEnv();
}


// (i) lane E2-C1 review: the daemon spaces its passes like the device (about 1.5 s apart, a
// minute after a failure), so a short outage or a 429 never spends the three tries at once.
static void testSweepIsSpaced(ndtest::Ctx& c) {
  std::printf("  -- (i) the hosted sweep is spaced, and a failure waits before its retry --\n");
  clearEnv();
  FakeMistralRoutes tx;
  tx.listing = kListing;
  Config cfg;
  NimbusdRig::Options oi = opts("mws-i", "mistral");   // default spacing
  oi.engine = 2;   // the Connectors pane's Refresh is engine 2's
  NimbusdRig rig(cfg, oi, &tx);
  rig.applyProviderKey("mistral", "mk_TEST_KEY_9");
  c.eq(rig.connectors().replaceBlob(kBlob), "", "Studio cards (engine 1 sweeps only with one)");
  EngineThread eng(&rig);
  eng.start();
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  ApiResp r;
  api.handle("POST", "/api/connectors/check", "", r);
  c.eqi(r.status, 200, "Refresh accepted");
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  c.ok(tx.count("/v1/connectors") <= 2, "one request, not the whole sweep, within 0.6 s");
  c.ok(rig.discoveryChecking(), "and the sweep is still running");
  eng.stop();
  FakeMistralRoutes down;
  down.listStatus = 0;
  NimbusdRig::Options oi2 = opts("mws-i2", "mistral");
  oi2.engine = 2;
  NimbusdRig rig2(cfg, oi2, &down);
  rig2.applyProviderKey("mistral", "mk_TEST_KEY_9");
  rig2.connectors().replaceBlob(kBlob);
  EngineThread eng2(&rig2);
  eng2.start();
  WebApi api2(&rig2, &eng2, &replies);
  api2.handle("POST", "/api/connectors/check", "", r);
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  c.eqi((long)down.count("/v1/"), 1, "a failed request is not retried at once");
  c.ok(!has(rig2.discoveredJson(), "\"stopped\":\"no answer\""), "so one blip does not stop the sweep");
  eng2.stop();
  clearEnv();
}


// (j) round 3: a default (engine-1) hosted instance with a Mistral key and no Studio card sends
// nothing at start or in the one-shot CLI, and its page gets no engine-2 fields.
// Lane E2-C2 round 2 (ruling 158 A6): a restart in the middle of a refresh keeps the last finished registry serving
// the head's line and the tools until the resumed sweep ends.
static void testCutRefreshKeepsTheLine(ndtest::Ctx& c) {
  std::printf("  -- (k) a refresh a restart cut short: the last finished registry still serves the line --\n");
  clearEnv();
  NimbusdRig::Options o = opts("mws-k", "mistral");
  o.engine = 2;
  FakeMistralRoutes tx;
  Config cfg;
  {
    nimbus::orch::ConnectorRegistry r;
    r.keyTag = nimbus::orch::mistralKeyTag(std::string("mk_TEST_KEY_11"));
    r.refreshed = 1700000000;
    r.phase = nimbus::orch::SweepPhase::Credentials;   // the refresh was reading accounts when the restart came
    r.at = 1;
    nimbus::orch::DiscoveredConnector cal;
    cal.name = "google_calendar";
    nimbus::orch::DiscoveredAccount a;
    a.cred = "cal_cred";
    a.title = "Made-up calendar";
    cal.accounts.push_back(a);
    nimbus::orch::DiscoveredConnector two;
    two.name = "notion";
    r.connectors = {cal, two};
    ::mkdir(o.dataDir.substr(0, o.dataDir.rfind('/')).c_str(), 0755);
    ::mkdir(o.dataDir.c_str(), 0755);
    FILE* f = std::fopen((o.dataDir + "/conn_reg.json").c_str(), "wb");
    c.ok(f != nullptr, "the registry file is written");
    if (!f) return;
    const std::string dump = nimbus::orch::registryJson(r, true);
    std::fwrite(dump.data(), 1, dump.size(), f);
    std::fclose(f);
  }
  setenv("MISTRAL_API_KEY", "mk_TEST_KEY_11", 1);   // the key the file was written under (no key change)
  Config cfg2;
  NimbusdRig rig(cfg2, o, &tx);
  const agent::plain::ConnectorFacts f = rig.connectorFacts();
  c.ok(f.state == agent::plain::FoundState::Finished && f.hasAccount(), "the line names the accounts found before");
  clearEnv();
}

static void testEngine1KeepsTheOldRule(ndtest::Ctx& c) {
  std::printf("  -- (j) engine 1: no sweep without a Studio card, no engine-2 fields --\n");
  clearEnv();
  FakeMistralRoutes tx;
  tx.listing = kListing;
  Config cfg;
  NimbusdRig rig(cfg, opts("mws-j", "mistral"), &tx);   // engine 1, the default
  rig.applyProviderKey("mistral", "mk_TEST_KEY_10");
  c.ok(!rig.refreshMistralWorkspace(), "the one-shot path sends no sweep");
  EngineThread eng(&rig);
  eng.start();
  if (rig.claimProbe()) postDiscovery(&rig, &eng, /*start=*/true);   // as queueStartupChecks does
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  c.eqi((long)tx.count("/v1/connectors"), 0, "the startup post sends zero requests");
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  const std::string conns = get(api, "/api/connectors");
  c.ok(!has(conns, "\"discovered\"") && !has(conns, "\"byHand\""), "GET /api/connectors carries no engine-2 field");
  eng.stop();
  // Engine 2: the same rig shape sweeps (no Studio card needed) and serves the list.
  NimbusdRig::Options o2 = opts("mws-j2", "mistral");
  o2.engine = 2;
  o2.discoveryGapMs = 1;
  FakeMistralRoutes tx2;
  tx2.listing = kListing;
  NimbusdRig rig2(cfg, o2, &tx2);
  rig2.applyProviderKey("mistral", "mk_TEST_KEY_10");
  rig2.connectors().replaceBlob(kBlob);
  EngineThread eng2(&rig2);
  eng2.start();
  WebApi api2(&rig2, &eng2, &replies);
  ApiResp chk;
  api2.handle("POST", "/api/connectors/check", "", chk);
  c.eqi(chk.status, 200, "engine 2: the pane's Refresh is accepted");
  c.ok(waitForSweep(rig2, 0), "and runs a sweep");
  const std::string conns2 = get(api2, "/api/connectors");
  c.ok(has(conns2, "\"discovered\":{\"mistral\":{") && has(conns2, "\"name\":\"google_calendar\"") &&
           has(conns2, "\"byHand\":true"),
       "engine 2: GET /api/connectors serves the discovered list beside the hand-entered cards");
  // Lane E2-C2 section D: an engine-2 sweep asks whose key it is first; the names reach the Models answer only.
  {
    const auto seen2 = tx2.seen();
    c.ok(!seen2.empty() && seen2[0].path == "/v1/whoami", "engine 2: the sweep's first request is GET /v1/whoami");
    std::string org, ws;
    c.ok(rig2.mistralKeyNames(org, ws) && org == "Made-up Org" && ws == "Made-up Space",
         "engine 2: the key's organization and workspace are kept with the registry");
    c.ok(has(conns2, "\"headNow\":"), "engine 2: the pane is told the head a turn runs on now");
    ApiResp sh;
    api2.handle("POST", "/api/connectors/share", "on=1", sh);
    c.eqi(sh.status, 200, "engine 2: the owner's switch is accepted");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    c.ok(has(get(api2, "/api/connectors"), "\"share\":true"), "...applied on the engine thread and served back");
    // Lane E2-FBK1: the engine thread is busy (a turn runs): the page reads the switch as the person put it, at once.
    std::atomic<bool> go{false};
    eng2.postWork([&go] {
      while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });
    api2.handle("POST", "/api/connectors/share", "on=0", sh);
    c.ok(has(get(api2, "/api/connectors"), "\"share\":false"), "a switch that waits to be stored is served as it was put");
    c.ok(!rig2.connectorShare("mistral"), "...and holds at once");
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    c.ok(has(get(api2, "/api/connectors"), "\"share\":false"), "...and stays when it is stored");
  }
  eng2.stop();
  clearEnv();
}

// Lane E2-Z79 (closing round F): /api/orch says keyOk for Mistral once the sweep got a 200 for the stored key, and
// not after the key is changed or removed (the registry goes with the key).
static void testKeyAcceptedOnOrch(ndtest::Ctx& c) {
  std::printf("  -- (l) keyOk on /api/orch: set by a sweep's 200, gone with a changed or removed key --\n");
  clearEnv();
  NimbusdRig::Options o = opts("mws-l", "mistral");
  o.engine = 2;
  FakeMistralRoutes tx;
  tx.listing = kListing;
  Config cfg;
  NimbusdRig rig(cfg, o, &tx);
  EngineThread eng(&rig);
  ReplyBuffer replies;
  WebApi api(&rig, &eng, &replies);
  c.ok(!has(get(api, "/api/orch"), "\"keyOk\""), "no key: no keyOk");
  rig.applyProviderKey("mistral", "mk_TEST_KEY_21");
  c.ok(!has(get(api, "/api/orch"), "\"keyOk\""), "a key no answer has accepted yet: no keyOk");
  (void)rig.refreshMistralWorkspace();
  c.ok(has(get(api, "/api/orch"), "\"keyOk\":true"), "the sweep's 200: keyOk");
  rig.applyProviderKey("mistral", "mk_TEST_KEY_22");
  c.ok(!has(get(api, "/api/orch"), "\"keyOk\""), "a changed key: keyOk gone");
  (void)rig.refreshMistralWorkspace();
  c.ok(has(get(api, "/api/orch"), "\"keyOk\":true"), "the new key's sweep: keyOk again");
  rig.applyProviderKey("mistral", "");
  c.ok(!has(get(api, "/api/orch"), "\"keyOk\""), "the key removed: keyOk gone");
  clearEnv();
}

int main() {
  ndtest::Ctx c;
  c.suite = "mistral workspace gating (device parity)";
  std::printf("=== %s ===\n", c.suite);
  testProbeFlipsAndKeeps(c);
  testProbeGatesAndKeyReset(c);
  testResolvedHead(c);
  testWebRouteAndPauses(c);
  testWebRouteFollowsTheHead(c);
  testWebSurface(c);
  testRefusedToken(c);
  testCoalesceTagAndQueuedSave(c);
  testSweepIsSpaced(c);
  testEngine1KeepsTheOldRule(c);
  testCutRefreshKeepsTheLine(c);
  testKeyAcceptedOnOrch(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
