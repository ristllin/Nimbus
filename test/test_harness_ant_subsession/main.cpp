#include <ArduinoJson.h>
#include <unity.h>

#include <cstring>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

#include "../support/fake_platform.h"
#include "../support/fake_provider_deps.h"
#include "../support/paged_session.h"
#include "nimbus/harness/providers.h"
#include "nimbus/harness/rate_limit.h"

// Anthropic Managed Agents sub-session chain - CUM-481 + CUM-474.
//
// CUM-481: on a unit whose NVS was full, every spawn re-created an environment
// and an agent, then sent the session with "environment_id":"" and got HTTP 400
// ("environment_id: value is required"), logged as a bare status. The dispatch
// re-read the env id through the cache closure it had just written, and the
// write had been dropped. These cases pin the CLASS: no session request ever
// goes out without both ids, whatever the storage does, and nothing is
// re-created once this boot knows an id.
//
// CUM-474: every call of the spawn chain classifies its failure (429 -> rate
// limited with its window, 4xx -> bad request, 5xx -> provider fault) and logs
// the provider's reason, bounded, with no secret.
//
// The responses are RECORDED from a live run on 2026-10-10 (nimbus-lab sub
// --record, claude-sonnet-5, a research task with one web search), byte-frozen
// under test/support/fixtures/anthropic_managed_agents_2026-10/. Re-record with
// tools/harness-lab `nimbus-lab sub --record=<dir>` when the API moves.

using harness_test::FakeProviderDeps;
using harness_test::LogCapture;
using harness_test::PagedSession;
using harness_test::lookAtPages;
using harness_test::headerOf;
using harness_test::reqBody;
namespace providers = agent::providers;
using agent::FabricErr;

void setUp() {
  LogCapture::install();
  providers::antForgetIds();   // each case starts from a fresh boot
}
void tearDown() { agent::hlog::setSink(nullptr); }

// ---- recorded fixtures -------------------------------------------------------

static std::string fixture(const char* name) {
  std::ifstream f(std::string("test/support/fixtures/anthropic_managed_agents_2026-10/") + name,
                  std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  TEST_ASSERT_FALSE_MESSAGE(ss.str().empty(), name);
  return ss.str();
}

static std::string jsonId(const std::string& body) {
  JsonDocument d;
  deserializeJson(d, body);
  return std::string(d["id"] | "");
}

struct Recorded {
  std::string env = fixture("environment_create_200.json");
  std::string agent = fixture("agent_create_200.json");
  std::string session = fixture("session_create_200.json");
  std::string send = fixture("session_events_send_200.json");
  std::string envId = jsonId(env), agentId = jsonId(agent), sessionId = jsonId(session);
};

static void scriptCreates(FakeProviderDeps& d, const Recorded& r, bool env, bool agent) {
  if (env) d.http.script.push_back({"api.anthropic.com", "/v1/environments", 200, r.env});
  if (agent) d.http.script.push_back({"api.anthropic.com", "/v1/agents", 200, r.agent});
}
// Lane E2-CON1: the first helper after a restart brings the stored agent's set-up up to date, before its session.
static void scriptUpdate(FakeProviderDeps& d, const std::string& id) {
  d.http.script.push_back({"api.anthropic.com", "/v1/agents/" + id, 200, "{\"id\":\"" + id + "\",\"version\":1}"});
}
static void scriptSessionAndTurn(FakeProviderDeps& d, const Recorded& r) {
  d.http.script.push_back({"api.anthropic.com", "/v1/sessions", 200, r.session});
  d.http.script.push_back({"api.anthropic.com", "/events", 200, r.send});
}

static agent::Directive directive(const char* model = "claude-sonnet-5") {
  agent::Directive dir;
  dir.category = "research";
  dir.instruction = "find the sources";
  dir.model = model;
  return dir;
}

static FabricErr dispatch(FakeProviderDeps& d, const agent::Directive& dir, char jobId[72]) {
  auto pd = d.contract();
  return providers::antDispatch(pd, "claude-sonnet-5", dir, jobId);
}

static int countPath(const FakeProviderDeps& d, const char* path) {
  int n = 0;
  for (const auto& r : d.http.seen) n += r.path == path ? 1 : 0;
  return n;
}

static int countLog(const char* needle) {
  int n = 0;
  for (const auto& l : LogCapture::lines()) n += l.find(needle) != std::string::npos ? 1 : 0;
  return n;
}

// ---- the request contract (golden bodies + headers) --------------------------

static const char* kGoldenEnvBody =
    "{\"name\":\"nimbus-env\",\"config\":{\"type\":\"cloud\","
    "\"networking\":{\"type\":\"unrestricted\"}}}";
static const char* kGoldenAgentBody =
    "{\"name\":\"Nimbus Agent (claude-sonnet-5)\",\"model\":\"claude-sonnet-5\","
    "\"system\":\"You are an autonomous assistant agent running on a managed sandbox. "
    "Use your tools (bash, web search/fetch, files) to complete the task fully, then "
    "give the final result concisely.\",\"tools\":[{\"type\":\"agent_toolset_20260401\"}]}";

static void assertManagedAgentsHeaders(const agent::HttpRequest& r) {
  TEST_ASSERT_EQUAL_STRING("POST", r.method.c_str());
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com", r.host.c_str());
  TEST_ASSERT_EQUAL_STRING("sk-fake-ant", headerOf(r, "x-api-key").c_str());
  TEST_ASSERT_EQUAL_STRING("2023-06-01", headerOf(r, "anthropic-version").c_str());
  TEST_ASSERT_EQUAL_STRING("managed-agents-2026-04-01", headerOf(r, "anthropic-beta").c_str());
  TEST_ASSERT_EQUAL_STRING("application/json", headerOf(r, "Content-Type").c_str());
}

// The four requests of a cold spawn, byte for byte, against the
// managed-agents-2026-04-01 contract (verified live 2026-10-10). The env and
// agent bodies are the exact 84 / 303 bytes the bench unit's heaptrace showed.
static void test_cold_dispatch_golden_requests() {
  Recorded r;
  FakeProviderDeps d;
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  auto pd = d.contract();
  pd.attachAnthropic = nullptr;   // no owner connectors, as on the bench unit
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-5", directive(), jobId));
  TEST_ASSERT_EQUAL(4, (int)d.http.seen.size());
  for (const auto& req : d.http.seen) assertManagedAgentsHeaders(req);
  TEST_ASSERT_EQUAL_STRING("/v1/environments", d.http.seen[0].path.c_str());
  TEST_ASSERT_EQUAL_STRING(kGoldenEnvBody, reqBody(d, 0).c_str());
  TEST_ASSERT_EQUAL(84, (int)reqBody(d, 0).size());
  TEST_ASSERT_EQUAL_STRING("/v1/agents", d.http.seen[1].path.c_str());
  TEST_ASSERT_EQUAL_STRING(kGoldenAgentBody, reqBody(d, 1).c_str());
  TEST_ASSERT_EQUAL(303, (int)reqBody(d, 1).size());
  TEST_ASSERT_EQUAL_STRING("/v1/sessions", d.http.seen[2].path.c_str());
  const std::string session =
      "{\"agent\":\"" + r.agentId + "\",\"environment_id\":\"" + r.envId + "\"}";
  TEST_ASSERT_EQUAL_STRING(session.c_str(), reqBody(d, 2).c_str());
  TEST_ASSERT_EQUAL_STRING(("/v1/sessions/" + r.sessionId + "/events").c_str(),
                           d.http.seen[3].path.c_str());
  TEST_ASSERT_EQUAL_STRING(
      "{\"events\":[{\"type\":\"user.message\",\"content\":"
      "[{\"type\":\"text\",\"text\":\"find the sources\"}]}]}",
      reqBody(d, 3).c_str());
  TEST_ASSERT_EQUAL_STRING(("anthropic:" + r.sessionId).c_str(), jobId);
}

#include "agent_setup_tests.h"   // lane E2-CON1

// Owner MCP connectors are fitted to the managed-agents shape (live-verified
// 2026-10-10, CUM-519): every attached server gets an mcp_toolset that names it
// with always_allow (the device cannot confirm tool calls), and a server that
// carries a token - which the API refuses inline - is left off and logged
// instead of failing every spawn at agent creation.
static void test_mcp_connectors_fitted_to_managed_agents_shape() {
  Recorded r;
  FakeProviderDeps d;
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  auto pd = d.contract();
  pd.attachAnthropic = [](JsonDocument& doc) {
    JsonArray servers = doc["mcp_servers"].to<JsonArray>();
    JsonObject open = servers.add<JsonObject>();
    open["type"] = "url"; open["url"] = "https://mcp.example.com/a"; open["name"] = "open-mcp";
    JsonObject authed = servers.add<JsonObject>();
    authed["type"] = "url"; authed["url"] = "https://mcp.example.com/b"; authed["name"] = "authed-mcp";
    authed["authorization_token"] = "tok-fake";
  };
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-5", con1::inApp(), jobId));
  JsonDocument agent;
  deserializeJson(agent, reqBody(d, 1));
  TEST_ASSERT_EQUAL(1, (int)agent["mcp_servers"].size());
  TEST_ASSERT_EQUAL_STRING("open-mcp", agent["mcp_servers"][0]["name"] | "");
  TEST_ASSERT_TRUE(agent["mcp_servers"][0]["authorization_token"].isNull());
  TEST_ASSERT_EQUAL(2, (int)agent["tools"].size());
  TEST_ASSERT_EQUAL_STRING("agent_toolset_20260401", agent["tools"][0]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("mcp_toolset", agent["tools"][1]["type"] | "");
  TEST_ASSERT_EQUAL_STRING("open-mcp", agent["tools"][1]["mcp_server_name"] | "");
  TEST_ASSERT_EQUAL_STRING("always_allow",
                           agent["tools"][1]["default_config"]["permission_policy"]["type"] | "");
  TEST_ASSERT_TRUE(reqBody(d, 1).find("tok-fake") == std::string::npos);
  TEST_ASSERT_TRUE(LogCapture::contains(
      "anthropic: connector authed-mcp needs a vault credential - left off the sub-agent"));
  TEST_ASSERT_FALSE(LogCapture::contains("tok-fake"));
}

// Only token-carrying servers: nothing usable is left, so the agent body is the
// plain no-connector body byte for byte (no empty mcp_servers array).
static void test_only_token_connectors_leave_the_plain_agent_body() {
  Recorded r;
  FakeProviderDeps d;
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  auto pd = d.contract();
  pd.attachAnthropic = [](JsonDocument& doc) {
    JsonObject s = doc["mcp_servers"].add<JsonObject>();
    s["type"] = "url"; s["url"] = "https://mcp.example.com/b"; s["name"] = "authed-mcp";
    s["authorization_token"] = "tok-fake";
  };
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok,
                    (int)providers::antDispatch(pd, "claude-sonnet-5", con1::inApp(), jobId));
  TEST_ASSERT_EQUAL_STRING(kGoldenAgentBody, reqBody(d, 1).c_str());
}

// The recorded polls: an empty typed event list is Running, then the agent's
// chunked message + session.status_idle(end_turn) is Done with the chunks joined.
static void test_recorded_polls_running_then_done() {
  Recorded r;
  FakeProviderDeps d;
  d.http.look(fixture("session_events_list_running_200.json"));
  d.http.look(fixture("session_events_list_done_200.json"));
  // OA-107: a done session's output files are listed once (none here).
  d.http.script.push_back({"api.anthropic.com", "/v1/files?scope_id=", 200,
                           fixture("files_list_session_empty_200.json")});
  d.http.script.push_back(harness_test::antSessionUsage());   // the finished session's usage read
  auto pd = d.contract();
  const std::string job = "anthropic:" + r.sessionId;
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
  env = agent::ResultEnvelope{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  const std::string reply = env.reply;
  TEST_ASSERT_EQUAL(0, (int)reply.find("The latest stable release of the curl project"));
  TEST_ASSERT_TRUE(reply.find("Source: https://curl.se/docs/releases.html") != std::string::npos);
}

// ---- CUM-481: the cache class ------------------------------------------------

// One cache state the dispatch can start from.
struct CacheCase {
  const char* name;
  bool nvsFull;      // writes dropped (CUM-479)
  bool envInNvs;     // an env id already persisted
  bool agentInNvs;   // an agent for the model already persisted
};

static void checkSessionBodies(const FakeProviderDeps& d, const Recorded& r, const char* name) {
  for (const auto& req : d.http.seen) {
    if (req.path != "/v1/sessions") continue;
    JsonDocument b;
    deserializeJson(b, req.body);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.agentId.c_str(), b["agent"] | "", name);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.envId.c_str(), b["environment_id"] | "", name);
  }
}

// EVERY cache state x storage health, two spawns each: the session never goes
// out with an empty or wrong id, and neither id is created more than once (the
// second spawn is session + turn only - no provider-side re-create thrash). A
// new cache path that re-reads a dropped write fails here.
static void test_session_never_sent_without_ids_any_cache_state() {
  const CacheCase cases[] = {
      {"cold, healthy NVS", false, false, false},
      {"cold, full NVS", true, false, false},
      {"env cached, healthy NVS", false, true, false},
      {"env cached, full NVS", true, true, false},
      {"both cached, healthy NVS", false, true, true},
      {"both cached, full NVS", true, true, true},
  };
  for (const CacheCase& c : cases) {
    Recorded r;
    FakeProviderDeps d;
    providers::antForgetIds();
    d.nvsFull = c.nvsFull;
    if (c.envInNvs) d.antEnv = r.envId;
    if (c.agentInNvs) d.antAgents = "claude-sonnet-5=" + r.agentId + ";";
    scriptCreates(d, r, !c.envInNvs, !c.agentInNvs);
    if (c.agentInNvs) scriptUpdate(d, r.agentId);
    scriptSessionAndTurn(d, r);
    scriptSessionAndTurn(d, r);
    char jobId[72] = {};
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId), c.name);
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId), c.name);
    checkSessionBodies(d, r, c.name);
    TEST_ASSERT_EQUAL_MESSAGE(c.envInNvs ? 0 : 1, countPath(d, "/v1/environments"), c.name);
    TEST_ASSERT_EQUAL_MESSAGE(c.agentInNvs ? 0 : 1, countPath(d, "/v1/agents"), c.name);
    TEST_ASSERT_EQUAL_MESSAGE(2, countPath(d, "/v1/sessions"), c.name);
  }
}

// The bench unit's exact state: full NVS, cold caches. The dropped writes are
// detected and logged ONCE (when the ids are created), then RAM serves them.
static void test_full_nvs_logged_once_then_served_from_ram() {
  Recorded r;
  FakeProviderDeps d;
  d.nvsFull = true;
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  scriptSessionAndTurn(d, r);
  scriptSessionAndTurn(d, r);
  char jobId[72] = {};
  for (int i = 0; i < 3; i++) TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_EQUAL(1, countLog("anthropic: env id not saved"));
  TEST_ASSERT_EQUAL(1, countLog("anthropic: agent map not saved"));
  TEST_ASSERT_EQUAL(1, d.antEnvSets);     // tried once, never retried per spawn
  TEST_ASSERT_EQUAL(1, d.antAgentSets);
  TEST_ASSERT_EQUAL(8, (int)d.http.seen.size());   // 2 creates + 3 x (session + turn)
  TEST_ASSERT_EQUAL(0, countLog("create session HTTP"));
}

// A healthy NVS logs nothing about storage and persists both ids.
static void test_healthy_nvs_persists_without_warning() {
  Recorded r;
  FakeProviderDeps d;
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_EQUAL_STRING(r.envId.c_str(), d.antEnv.c_str());
  TEST_ASSERT_EQUAL_STRING(("claude-sonnet-5=" + r.agentId + ";").c_str(), d.antAgents.c_str());
  TEST_ASSERT_EQUAL(0, countLog("not saved"));
}

// A stale session 404 forgets both ids even when the NVS clear is dropped too: this very spawn re-creates them (lane
// E2-SML5) instead of looping on the stale persisted ids.
static void test_stale_404_forgets_ids_even_when_clear_is_dropped() {
  Recorded r;
  FakeProviderDeps d;
  d.nvsFull = true;
  d.antEnv = "env_stale";
  d.antAgents = "claude-sonnet-5=ag_stale;";
  scriptUpdate(d, "ag_stale");
  d.http.script.push_back({"", "/v1/sessions", 404,
      "{\"type\":\"error\",\"error\":{\"type\":\"not_found_error\",\"message\":\"agent not found\"}}"});
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_TRUE(LogCapture::contains("create session HTTP 404: not_found_error: agent not found"));
  TEST_ASSERT_EQUAL(1, countPath(d, "/v1/environments"));   // re-created, not the stale id
  const std::string retry =
      "{\"agent\":\"" + r.agentId + "\",\"environment_id\":\"" + r.envId + "\"}";
  TEST_ASSERT_EQUAL_STRING(retry.c_str(), reqBody(d, 4).c_str());
}

// EVERY recorded answer that means "a cached id is dead" (deleted, unknown, or
// archived env or agent - live bodies 2026-10-10) forgets both ids, and the same
// spawn re-creates them (lane E2-SML5); a 400 about anything else (the CUM-481 empty
// field) keeps them. What a 400 is about is read from the two resources themselves.
static void test_every_dead_id_answer_forgets_the_cache() {
  struct DeadCase { const char* fixture; int code; bool dead; int reads; };
  const DeadCase cases[] = {
      {"session_create_404_environment_not_found.json", 404, true, 0},
      {"session_create_404_agent_not_found.json", 404, true, 0},
      {"session_create_400_archived_environment.json", 400, true, 2},
      {"session_create_400_archived_agent.json", 400, true, 1},
      {"session_create_400_empty_environment_id.json", 400, false, 2},
  };
  for (const DeadCase& c : cases) {
    Recorded r;
    FakeProviderDeps d;
    providers::antForgetIds();
    d.antEnv = "env_cached";
    d.antAgents = "claude-sonnet-5=ag_cached;";
    scriptUpdate(d, "ag_cached");
    d.http.script.push_back({"", "/v1/sessions", c.code, fixture(c.fixture)});
    for (int i = 1; i <= c.reads; ++i)
      d.http.script.push_back({"", i == 1 ? "/v1/agents/ag_cached" : "/v1/environments/env_cached", 200,
                               c.dead && i == c.reads ? "{\"archived_at\":\"2026-12-24T05:00:00Z\"}" : "{\"archived_at\":null}"});
    if (c.dead) scriptCreates(d, r, true, true);
    char jobId[72] = {};
    if (c.dead) scriptSessionAndTurn(d, r);
    TEST_ASSERT_EQUAL_MESSAGE((int)(c.dead ? FabricErr::Ok : FabricErr::BadRequest), (int)dispatch(d, directive(), jobId), c.fixture);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.dead ? r.envId.c_str() : "env_cached", d.antEnv.c_str(), c.fixture);
    if (!c.dead) scriptSessionAndTurn(d, r);
    if (!c.dead) TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId), c.fixture);
    TEST_ASSERT_EQUAL_MESSAGE(c.dead ? 1 : 0, countPath(d, "/v1/environments"), c.fixture);
  }
}

// The agent map is matched at an entry start: a model whose name ENDS with the
// requested one must not hand back its agent.
static void test_agent_map_lookup_is_anchored() {
  Recorded r;
  FakeProviderDeps d;
  d.antEnv = r.envId;
  d.antAgents = "my-claude-sonnet-5=ag_wrong;";
  scriptCreates(d, r, false, true);
  scriptSessionAndTurn(d, r);
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  checkSessionBodies(d, r, "anchored lookup");
  TEST_ASSERT_EQUAL_STRING(("my-claude-sonnet-5=ag_wrong;claude-sonnet-5=" + r.agentId + ";").c_str(),
                           d.antAgents.c_str());
}

// The RAM-only ids belong to the key they were created under: after a key change
// they are dropped and storage is re-read, so ids that never reached NVS cannot
// ride into another account's spawn. (Persisted ids are not keyed; a stale one
// is cleared by the provider's 404 - see the stale-404 case above.)
static void test_key_change_drops_ram_only_ids() {
  Recorded r;
  FakeProviderDeps d;
  d.nvsFull = true;   // the ids live only in RAM
  d.http.script.push_back({"", "/v1/environments", 200, "{\"id\":\"env_first\"}"});
  d.http.script.push_back({"", "/v1/agents", 200, "{\"id\":\"ag_first\"}"});
  scriptSessionAndTurn(d, r);
  scriptCreates(d, r, true, true);
  scriptSessionAndTurn(d, r);
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  d.keys["anthropic"] = "sk-fake-other-account";
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_EQUAL(2, countPath(d, "/v1/environments"));
  TEST_ASSERT_TRUE(reqBody(d, 6).find(r.envId) != std::string::npos);
}

// ---- CUM-474 + logging: every chain call classifies and names its reason -----

struct StatusCase {
  int code;
  FabricErr want;
};
static const StatusCase kStatuses[] = {
    {400, FabricErr::BadRequest}, {401, FabricErr::Auth},       {403, FabricErr::Auth},
    {404, FabricErr::NotFound},   {409, FabricErr::BadRequest}, {422, FabricErr::BadRequest},
    {429, FabricErr::RateLimited}, {500, FabricErr::RemoteFail}, {529, FabricErr::RemoteFail},
    {0, FabricErr::Network},
};
static const char* kSteps[] = {"create env", "create agent", "create session", "send turn"};

// Script a cold chain whose step `failAt` answers `code` with an error envelope.
static void scriptFailingChain(FakeProviderDeps& d, int failAt, int code) {
  const char* paths[] = {"/v1/environments", "/v1/agents", "/v1/sessions", "/events"};
  const char* ok[] = {"{\"id\":\"env_1\"}", "{\"id\":\"ag_1\"}", "{\"id\":\"sesn_1\"}", "{\"data\":[]}"};
  for (int i = 0; i < failAt; i++) d.http.script.push_back({"", paths[i], 200, ok[i]});
  d.http.script.push_back({"", paths[failAt], code,
      "{\"type\":\"error\",\"error\":{\"type\":\"some_error\",\"message\":\"why it failed\"}}"});
}

// Step x status: the FabricErr follows one rule at every step, and the log
// line names the step, the status and the provider's type + message.
static void test_every_chain_call_classifies_and_logs_reason() {
  for (int step = 0; step < 4; step++) {
    for (const StatusCase& sc : kStatuses) {
      FakeProviderDeps d;
      providers::antForgetIds();
      LogCapture::install();
      scriptFailingChain(d, step, sc.code);
      char jobId[72] = {};
      char msg[64];
      snprintf(msg, sizeof(msg), "%s HTTP %d", kSteps[step], sc.code);
      TEST_ASSERT_EQUAL_MESSAGE((int)sc.want, (int)dispatch(d, directive(), jobId), msg);
      char line[128];
      if (sc.code)
        snprintf(line, sizeof(line), "anthropic: %s HTTP %d: some_error: why it failed",
                 kSteps[step], sc.code);
      else
        snprintf(line, sizeof(line), "anthropic: %s: no response", kSteps[step]);
      TEST_ASSERT_TRUE_MESSAGE(LogCapture::contains(line), line);
      TEST_ASSERT_FALSE_MESSAGE(LogCapture::contains("sk-fake-ant"), "a log line carried the key");
    }
  }
}

// A 429 on ANY call of the chain reaches the owner as a rate limit naming the
// window its text states (CUM-474 - it used to collapse into a generic failure).
static void test_429_on_any_step_carries_its_window() {
  for (int step = 0; step < 4; step++) {
    FakeProviderDeps d;
    providers::antForgetIds();
    const char* paths[] = {"/v1/environments", "/v1/agents", "/v1/sessions", "/events"};
    const char* ok[] = {"{\"id\":\"env_1\"}", "{\"id\":\"ag_1\"}", "{\"id\":\"sesn_1\"}", ""};
    for (int i = 0; i < step; i++) d.http.script.push_back({"", paths[i], 200, ok[i]});
    d.http.script.push_back({"", paths[step], 429,
        "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":"
        "\"Number of requests has exceeded your per-minute rate limit\"}}"});
    agent::RateLimit window = agent::RateLimit::Unknown;
    agent::Directive dir = directive();
    dir.rateLimit = &window;
    char jobId[72] = {};
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::RateLimited, (int)dispatch(d, dir, jobId), kSteps[step]);
    TEST_ASSERT_EQUAL_MESSAGE((int)agent::RateLimit::PerMinute, (int)window, kSteps[step]);
  }
}

// The recorded bench failure, as the device now logs it.
static void test_recorded_400_is_logged_with_its_reason() {
  Recorded r;
  FakeProviderDeps d;
  scriptCreates(d, r, true, true);
  d.http.script.push_back({"", "/v1/sessions", 400,
                           fixture("session_create_400_empty_environment_id.json")});
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::BadRequest, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_TRUE(LogCapture::contains(
      "anthropic: create session HTTP 400: invalid_request_error: environment_id: value is required"));
}

// The excerpt is bounded (150 chars, under the DoD's 160) and printable ASCII
// whatever the body, and it fits the log buffer whole on the LONGEST line
// ("anthropic: create session HTTP 400: " + 150 = 186 < 191), so the reason is
// never cut by hlog's 192-byte buffer. Without the cap the buffer would let 155
// through here, so this length assertion is the cap's own.
static void test_error_excerpt_bounded_and_printable() {
  FakeProviderDeps d;
  d.antEnv = "env_1";
  d.antAgents = "claude-sonnet-5=ag_1;";
  scriptUpdate(d, "ag_1");
  std::string msg = "line one\\nline two \xC3\xA9 ";   // a JSON-escaped newline + a UTF-8 e-acute
  while (msg.size() < 600) msg += "more detail ";
  d.http.script.push_back({"", "/v1/sessions", 400,
      "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"" +
      msg + "\"}}"});
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::BadRequest, (int)dispatch(d, directive(), jobId));
  const char* tag = "anthropic: create session HTTP 400: ";
  std::string line;
  for (const auto& l : LogCapture::lines())
    if (l.rfind(tag, 0) == 0) line = l;
  TEST_ASSERT_FALSE(line.empty());
  const std::string excerpt = line.substr(strlen(tag));
  TEST_ASSERT_EQUAL(150, (int)excerpt.size());
  TEST_ASSERT_EQUAL(0, (int)excerpt.find("invalid_request_error: line one?line two ?? more"));
  for (char c : excerpt) TEST_ASSERT_TRUE(c >= 0x20 && c <= 0x7e);
}

// A 2xx create that carries no id is a provider fault, named as such.
static void test_2xx_without_id_is_named() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "/v1/environments", 200, "{}"});
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::RemoteFail, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_TRUE(LogCapture::contains("anthropic: create env HTTP 200: reply carried no id"));
}

// A session id that cannot fit the job id whole is refused before any turn is
// sent: a truncated job id would poll and cancel a different session.
static void test_oversized_session_id_refused_before_turn() {
  FakeProviderDeps d;
  d.antEnv = "env_1";
  d.antAgents = "claude-sonnet-5=ag_1;";
  scriptUpdate(d, "ag_1");
  const std::string longId = "sesn_" + std::string(57, 'x');   // 62 chars > 61
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"" + longId + "\"}"});
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::RemoteFail, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_EQUAL(2, (int)d.http.seen.size());   // the update and the session: no user.message went out
  TEST_ASSERT_TRUE(LogCapture::contains("anthropic: create session: id too long (62 chars)"));
  // 61 chars still fits: "anthropic:" + 61 + NUL = 72.
  providers::antForgetIds();
  scriptUpdate(d, "ag_1");
  const std::string maxId = "sesn_" + std::string(56, 'y');
  d.http.script.push_back({"", "/v1/sessions", 200, "{\"id\":\"" + maxId + "\"}"});
  d.http.script.push_back({"", "/events", 200, "{\"data\":[]}"});
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, directive(), jobId));
  TEST_ASSERT_EQUAL_STRING(("anthropic:" + maxId).c_str(), jobId);
}

// ---- poll terminal states ----------------------------------------------------

// Every idle stop_reason follows the documented rule: end_turn is Done,
// requires_action (or a missing reason) keeps the job Running, and anything else
// - known or not yet known - ends it as an error instead of Running forever.
static agent::ResultEnvelope pollIdle(const char* stopReason) {
  FakeProviderDeps d;
  std::string ev = "{\"data\":[{\"type\":\"session.status_idle\"";
  if (stopReason) ev += std::string(",\"stop_reason\":{\"type\":\"") + stopReason + "\"}";
  ev += "}]}";
  d.http.look(ev);
  if (stopReason && !strcmp(stopReason, "end_turn"))   // a done session lists its output files
    d.http.script.push_back({"", "/v1/files?scope_id=sesn_1", 200, "{\"data\":[]}"});
  const bool running = !stopReason || !strcmp(stopReason, "requires_action");
  if (!running) d.http.script.push_back(harness_test::antSessionUsage());   // a finished session's usage read
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_1", env));
  TEST_ASSERT_EQUAL_MESSAGE(d.http.script.size(), d.http.seen.size(), "every scripted call ran");
  return env;
}

static void test_poll_idle_stop_reasons() {
  struct IdleCase { const char* reason; agent::JobState want; const char* error; };
  const IdleCase cases[] = {
      {"end_turn", agent::JobState::Done, ""},
      {"requires_action", agent::JobState::Running, ""},
      {nullptr, agent::JobState::Running, ""},
      {"retries_exhausted", agent::JobState::Error, "the agent stopped after repeated errors"},
      {"budget_reached", agent::JobState::Error, "the agent stopped early (budget_reached)"},
      {"some_future_reason", agent::JobState::Error, "the agent stopped early (some_future_reason)"},
  };
  for (const IdleCase& c : cases) {
    agent::ResultEnvelope env = pollIdle(c.reason);
    const char* label = c.reason ? c.reason : "(no stop_reason)";
    TEST_ASSERT_EQUAL_MESSAGE((int)c.want, (int)env.state, label);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.error, env.error, label);
  }
}

// ---- lane E2-EVP1: a look asks for the end alone, and an ended run is read whole --------------
static const char kAskEnds[] = "/v1/sessions/sesn_long/events?order=desc&limit=10&types[]=session.status_idle&types[]=session.error&types[]=session.status_terminated";

// While it runs a look asks one small question, however much the run has done. Red before: the whole list, 113 KB after three
// minutes of a real busy run, every 1.5 to 15 s.
static void test_a_look_at_a_running_agent_reads_no_events() {
  PagedSession s;
  s.perPage = 1000;
  for (int i = 0; i < 900; ++i) s.events.push_back(i % 50 ? s.tool("bash") : s.message("Working on it."));
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookAtPages(s).state);
  TEST_ASSERT_EQUAL(1, (int)s.asked.size());
  TEST_ASSERT_EQUAL_STRING(kAskEnds, s.asked[0].c_str());
  TEST_ASSERT_TRUE(s.bytes < 100);
  s.events.push_back(s.idle("requires_action"));   // it waits for something: still running
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookAtPages(s).state);
  TEST_ASSERT_EQUAL(1, (int)s.asked.size());
}

// Review H3: a session.error says itself what comes next (retry_status, in the provider's reference). "retrying": the session
// works on, without the connector or the picture that failed, and its report is worth as much as any. Red before: the agent was
// given up at the next look, its report never read and the rest of its cost never counted.
static void test_an_error_the_session_recovers_from_is_no_end() {
  const auto error = [](const char* next, const char* text) {
    return std::string("{\"type\":\"session.error\",\"error\":{\"type\":\"mcp_connection_failed_error\",\"message\":\"") + text + "\"" +
           (next ? std::string(",\"retry_status\":{\"type\":\"") + next + "\"}" : "") + "}}";
  };
  // The recorded one (22 Dec 2026, evidence/session-error.txt): a tool server that cannot be reached, before the first model
  // request; then the answer, and end_turn. In v6.2.0 every run with such a server lost its answer.
  const std::string bad = error("retrying", "Failed to connect to MCP server 'none'"), text = "Failed to connect to MCP server 'none'";
  const std::string without = "\n[note: a tool server could not be used during this run (no connection, or its login was refused)]";
  const std::string picture = "{\"type\":\"session.error\",\"error\":{\"type\":\"media_processing_failed_error\",\"message\":\"unreadable\",\"retry_status\":{\"type\":\"retrying\"}}}";
  const std::string other = "\n[note: its provider had an error during this run]", empty = "{\"type\":\"agent.message\",\"content\":[]}";
  const std::string report = PagedSession::message("The report."), search = PagedSession::tool("web_search");
  const std::string end = PagedSession::idle("end_turn"), gone = "{\"type\":\"session.status_terminated\"}";
  struct Case { const char* what; std::vector<std::string> events; agent::JobState want; std::string words; };
  using St = agent::JobState;
  const Case cases[] = {
      {"it works on", {bad, search}, St::Running, ""},
      {"many of them", {bad, bad, bad, bad, bad, bad, bad, bad, bad, bad, bad, search}, St::Running, ""},
      {"as recorded", {bad, report, end}, St::Done, "The report." + without},
      {"and ends well", {bad, search, report, end}, St::Done, "The report." + without},
      {"an error after the report", {report, bad, end}, St::Done, "The report." + without},
      {"another kind is not said", {picture, report, end}, St::Done, "The report."},
      {"it worked and said nothing", {bad, search, end}, St::Done, without},
      {"it worked and said nothing, and the error was another", {search, picture, end}, St::Done, other},
      {"its one message is empty", {search, picture, empty, end}, St::Done, other},
      {"its one message has no words, and no tool ran", {picture, PagedSession::message(""), end}, St::Error, "unreadable"},
      {"it ended with nothing said", {bad, end}, St::Error, text},
      {"it used up its tries", {bad, search, PagedSession::idle("retries_exhausted")}, St::Error, text},
      {"the provider ended it", {search, bad, gone}, St::Error, text},
      {"the last of two", {error("retrying", "first"), bad, gone}, St::Error, text},
      {"another reason keeps its own words", {bad, report, PagedSession::idle("budget_reached")}, St::Error, "the agent stopped early (budget_reached)"},
      {"the turn is dead", {bad, error("exhausted", "overloaded")}, St::Error, "overloaded"},
      {"the session is", {search, error("terminal", "no money left")}, St::Error, "no money left"},
      {"one that says nothing of it, as before", {report, error(nullptr, "out of space"), search}, St::Error, "out of space"},
  };
  for (const Case& c : cases) {
    PagedSession s;
    s.perPage = 1000;
    s.events = c.events;
    const agent::ResultEnvelope env = lookAtPages(s);
    TEST_ASSERT_EQUAL_MESSAGE((int)c.want, (int)env.state, c.what);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.words.c_str(), c.want == St::Error ? env.error : env.reply, c.what);
  }
  LogCapture::install();   // each kind of error is one line of the log
  PagedSession s;
  s.perPage = 1000;
  s.events = {bad, picture, bad, picture, report, end};
  (void)lookAtPages(s);
  TEST_ASSERT_EQUAL(1, LogCapture::count("anthropic: mcp_connection_failed_error: Failed to connect"));
  TEST_ASSERT_EQUAL(1, LogCapture::count("anthropic: media_processing_failed_error: unreadable"));
}

// Three pages: the end and the report are on the last. Red before: the first page alone was read, the run never ended, and every
// other agent's report waited for it.
static void test_a_run_of_three_pages_is_seen_to_end_and_read_whole() {
  PagedSession s;
  const std::string first(700, 'a'), report(2000, 'r');   // both are work, not a short note before it
  s.events = {s.message(first), s.tool("web_search"), s.tool("web_fetch"), s.tool("web_search"),
              s.tool("web_search"), s.message("Now I write it up."), s.tool("web_fetch"), s.tool("web_search"),
              s.message(report), s.idle("end_turn")};
  agent::ResultEnvelope env = lookAtPages(s);
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(6, (int)s.asked.size());   // its end, three pages in their order, its files, its cost
  TEST_ASSERT_EQUAL_STRING(kAskEnds, s.asked[0].c_str());
  TEST_ASSERT_TRUE(s.asked[1].find("order=") == std::string::npos && s.asked[1].find("page=") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING((s.asked[1] + "&page=p%2B%2F4%3D").c_str(), s.asked[2].c_str());
  TEST_ASSERT_EQUAL_STRING((s.asked[1] + "&page=p%2B%2F8%3D").c_str(), s.asked[3].c_str());
  TEST_ASSERT_EQUAL_STRING((first + "\n\n" + report).c_str(), env.reply);
  TEST_ASSERT_EQUAL(6, env.toolRuns);
  TEST_ASSERT_EQUAL(6, env.webRuns);
  s.events.back() = "{\"type\":\"session.status_terminated\"}";
  TEST_ASSERT_EQUAL((int)agent::JobState::Error, (int)lookAtPages(s).state);
  // A page that is cut: nothing is taken for the whole, and the next look reads it all.
  s.events.back() = s.idle("end_turn");
  for (const int at : {1, 2, 3, 4}) {
    s.failAt = at;
    lookAtPages(s, FabricErr::Network);
    s.failAt = 0;
    TEST_ASSERT_EQUAL_STRING((first + "\n\n" + report).c_str(), lookAtPages(s).reply);
  }
  // One page: its end, its events, its files, its cost.
  s.perPage = 1000;
  TEST_ASSERT_EQUAL_STRING((first + "\n\n" + report).c_str(), lookAtPages(s).reply);
  TEST_ASSERT_EQUAL(4, (int)s.asked.size());
}

static const char kMiddleMissing[] = "\n[note: this run was too long to read whole - some of its earlier messages are missing here]";
static bool saidMissing(const agent::ResultEnvelope& env) { return std::string(env.reply).find(kMiddleMissing) != std::string::npos; }

// Ten pages at most. A longer run keeps its beginning and its newest messages, the report among them, and says what is missing
// (review H5: it kept the first ten pages, and the report is the last thing an agent writes).
static void test_a_run_of_too_many_pages_keeps_its_report() {
  for (const int pages : {10, 11, 40}) {
    PagedSession s;
    s.perPage = 1;
    const std::string first(700, 'a'), report(2000, 'r'), closing(700, 'c');
    s.events.push_back(s.message(first));
    while ((int)s.events.size() < pages - 3) s.events.push_back(s.tool("web_search"));
    s.events.push_back(s.message(report));
    s.events.push_back(s.message(closing));
    s.events.push_back(s.idle("end_turn"));
    const agent::ResultEnvelope env = lookAtPages(s);
    int read = 0;
    for (const std::string& p : s.asked) read += p.find("/events") != std::string::npos && p.find("order=") == std::string::npos;
    TEST_ASSERT_EQUAL(10, read);
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
    TEST_ASSERT_EQUAL_STRING((first + "\n\n" + report + "\n\n" + closing + (pages > 10 ? kMiddleMissing : "")).c_str(), env.reply);
  }
}

// Review H1: a document has 65,535 slots on the device, and on this host since that review. At about 8,700 events the merged one
// wrote over itself: an endless look, or a working note for the report. Tools are counted and only messages are kept now.
static agent::ResultEnvelope longRun(int events, int messagesPerHundred) {
  PagedSession s;
  s.perPage = 1000;
  for (int i = 0; i < events - 2; ++i)
    s.events.push_back(i * messagesPerHundred / 100 != (i + 1) * messagesPerHundred / 100
                           ? s.message("Now I run the tests again, number " + std::to_string(i) + ".") : s.tool("bash"));
  s.events.push_back(s.message("The report. " + std::string(3000, 'r')));
  s.events.push_back(s.idle("end_turn"));
  return lookAtPages(s);
}
static void test_a_run_that_fills_ten_pages_is_read_whole() {
  const std::string report = "The report. " + std::string(3000, 'r');
  for (const int events : {2000, 8600, 8745, 9000, 10000})
    for (const int messages : {30, 50}) {
      const agent::ResultEnvelope env = longRun(events, messages);
      const std::string what = std::to_string(events) + " events, " + std::to_string(messages) + " in 100 messages";
      TEST_ASSERT_EQUAL_MESSAGE((int)agent::JobState::Running, (int)env.state, what.c_str());   // its files are waited for: it used bash
      TEST_ASSERT_TRUE_MESSAGE(std::string(env.reply) == report, what.c_str());
      TEST_ASSERT_TRUE(env.toolRuns > events / 2 - 2 && env.toolRuns < events);
    }
  // Messages alone: more than a document holds, on its last page or before. The newest are kept, and it is said.
  for (const int events : {6900, 9000}) {
    const agent::ResultEnvelope full = longRun(events, 100);
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)full.state);
    TEST_ASSERT_TRUE(std::string(full.reply) == report + kMiddleMissing);
  }
}

// The last reader's G2: the ten newest messages are taken whatever the document holds by then, and a message is "there already"
// only when all of it is.
static void test_the_newest_messages_always_come() {
  const std::string report = "The report. " + std::string(3000, 'r');
  for (const int read : {6530, 6545, 6550, 6554}) {   // messages in the ten pages that are read: just under and over what fits
    PagedSession s;
    s.perPage = 1000;
    for (int i = 0; i < read; ++i) s.events.push_back(s.message("Now I run the tests again, number " + std::to_string(i) + "."));
    while (s.events.size() < 10000) s.events.push_back(s.tool("web_search"));
    for (int i = 0; i < 40; ++i) s.events.push_back(s.message("Late note " + std::to_string(i) + "."));
    s.events.push_back(s.message(report));
    s.events.push_back(s.idle("end_turn"));
    const agent::ResultEnvelope env = lookAtPages(s);
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
    TEST_ASSERT_TRUE_MESSAGE(std::string(env.reply) == report + kMiddleMissing, std::to_string(read).c_str());
  }
  PagedSession s;
  s.perPage = 1;
  const auto two = [](const std::string& second) {
    return "{\"type\":\"agent.message\",\"content\":[{\"type\":\"text\",\"text\":\"Here is the report:\"},{\"type\":\"text\",\"text\":\"" + second + "\"}]}";
  };
  s.events = {two(std::string(300, 'd'))};
  while (s.events.size() < 12) s.events.push_back(s.tool("web_search"));
  s.events.push_back(two(report));
  s.events.push_back(s.idle("end_turn"));
  TEST_ASSERT_TRUE(std::string(lookAtPages(s).reply).find(report) != std::string::npos);
}

// The last reader's G1: a reply and its file hold 256 KB. When the messages are more, the earliest notes give way, never the
// report; the order stays.
static void test_the_report_is_kept_when_the_notes_are_more_than_the_file() {
  PagedSession s;
  s.perPage = 1000;
  for (int i = 0; i < 400; ++i) {
    s.events.push_back(s.message(std::to_string(1000 + i) + " " + std::string(695, 'n')));
    s.events.push_back(s.tool("web_search"));
  }
  const std::string report = "The report. " + std::string(2988, 'r');
  s.events.push_back(s.message(report));
  s.events.push_back(s.idle("end_turn"));
  const agent::ResultEnvelope env = lookAtPages(s);
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  size_t dropped = 1;
  const std::string whole = providers::takeReplyOverflow(&dropped);
  TEST_ASSERT_EQUAL(0, (int)dropped);
  TEST_ASSERT_TRUE(whole.size() > 250000 && whole.compare(whole.size() - report.size(), report.size(), report) == 0);
  TEST_ASSERT_TRUE(whole.find("1000 n") == std::string::npos && whole.find("1399 n") != std::string::npos);
  TEST_ASSERT_TRUE(whole.find("1398 n") < whole.find("1399 n"));
  TEST_ASSERT_TRUE(whole.compare(env.reportAt, report.size(), report) == 0);   // where the report begins
  const int left = std::atoi(whole.c_str() + whole.find("\n\n") + 2) - 1000;   // the first line says how much is missing
  TEST_ASSERT_TRUE(left > 0);
  const std::string line = "[" + std::to_string(left * 700) + " bytes of its earliest messages were not kept]";
  TEST_ASSERT_EQUAL(0, (int)whole.find(line + "\n\n"));
  const std::string reply = env.reply;   // and the last one of the reply's notes, which a report turn reads
  TEST_ASSERT_TRUE(reply.size() > line.size() && reply.compare(reply.size() - line.size() - 1, line.size() + 1, "\n" + line) == 0);
}

// To the byte: 256 KB are kept whole, and one more makes one message give way; 690 more make two, for the line that says so has
// no room beside the rest after one.
static void test_a_reply_of_just_256_kb_is_kept_whole() {
  for (const int over : {0, 1, 690}) {
    PagedSession s;
    s.perPage = 1000;
    for (int i = 0; i < 370; ++i) s.events.push_back(s.message(std::to_string(1000 + i) + " " + std::string(695, 'n')));
    s.events.push_back(s.message(std::string((size_t)(256 * 1024 - 370 * 702 + over), 'r')));
    s.events.push_back(s.idle("end_turn"));
    (void)lookAtPages(s);
    size_t dropped = 1;
    const std::string whole = providers::takeReplyOverflow(&dropped);
    TEST_ASSERT_EQUAL(0, (int)dropped);
    TEST_ASSERT_EQUAL(0, (int)whole.find(over > 1 ? "[1400 bytes of its earliest messages were not kept]\n\n1002 n"
                                       : over ? "[700 bytes of its earliest messages were not kept]\n\n1001 n" : "1000 n"));
    if (!over) TEST_ASSERT_EQUAL(256 * 1024, (int)whole.size());
  }
}

// Review H2: what is read of a run lives where the binding says, the device's PSRAM, and nothing of it stays behind.
struct CountingAllocator : ArduinoJson::Allocator {
  size_t blocks = 0, live = 0;
  void* allocate(size_t n) override { ++blocks, ++live; return std::malloc(n); }
  void deallocate(void* p) override { live -= p != nullptr; std::free(p); }
  void* reallocate(void* p, size_t n) override { live += !p; return std::realloc(p, n); }
};
static void test_a_run_is_read_into_the_bindings_memory() {
  PagedSession s;
  s.perPage = 400;
  for (int i = 0; i < 700; ++i) s.events.push_back(s.message("A short message, number " + std::to_string(i) + "."));
  s.events.push_back(s.idle("end_turn"));
  CountingAllocator memory;
  FakeProviderDeps d;
  auto pd = d.contract();
  pd.http = &s;
  pd.alloc = &memory;
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_long", env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_TRUE(memory.blocks >= 2 * 700);   // each text in its page and in the run
  TEST_ASSERT_EQUAL(0, (int)memory.live);
}

// Review H7: the list is asked after the answer that named the end. One that does not have the end yet is behind: it is asked
// again at the next looks, twice at most, and never taken for the whole before.
static void test_a_list_that_is_behind_its_end_is_asked_again() {
  PagedSession s;
  const std::string report(2000, 'r');
  s.events = {s.message("I look first."), s.tool("web_search"), s.message(report), s.idle("end_turn")};
  s.hidden = 2;
  for (const int looks : {0, 1, 2}) {
    s.behind = looks;
    for (int i = 0; i < looks; ++i) TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookAtPages(s).state);
    const agent::ResultEnvelope env = lookAtPages(s);
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
    TEST_ASSERT_EQUAL_STRING(report.c_str(), env.reply);
  }
  s.behind = 100;   // it never comes: an odd answer keeps no agent open
  for (int i = 0; i < 2; ++i) TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookAtPages(s).state);
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)lookAtPages(s).state);
}

// Review J5 of lane E2-TLS1: a session its provider ended for good may show neither an idle nor an error event. Red before:
// asked for ever, and every other agent's report waited for it.
static void test_a_terminated_session_is_an_end() {
  struct Case { const char* before; agent::JobState want; const char* error; };
  const Case cases[] = {
      {"", agent::JobState::Error, "the agent was ended by its provider"},
      {"{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}},", agent::JobState::Done, ""},
      {"{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"requires_action\"}},", agent::JobState::Error, "the agent was ended by its provider"},
      {"{\"type\":\"session.error\",\"error\":{\"message\":\"out of space\"}},", agent::JobState::Error, "out of space"},
  };
  for (const Case& c : cases) {
    FakeProviderDeps d;
    d.http.look(std::string("{\"data\":[") + c.before + "{\"type\":\"session.status_terminated\"}]}");
    if (c.want == agent::JobState::Done) d.http.script.push_back({"", "/v1/files?scope_id=sesn_t", 200, "{\"data\":[]}"});
    d.http.script.push_back(harness_test::antSessionUsage());
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_t", env));
    TEST_ASSERT_EQUAL_MESSAGE((int)c.want, (int)env.state, c.before);
    TEST_ASSERT_EQUAL_STRING(c.error, env.error);
  }
}

// A refused poll logs its reason (and keeps the poll's own error mapping).
static void test_refused_poll_logs_reason() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "/events", 500,
      "{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"message\":\"Internal server error\"}}"});
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::RemoteFail, (int)providers::antPoll(pd, "anthropic:sesn_1", env));
  TEST_ASSERT_TRUE(LogCapture::contains("anthropic: poll HTTP 500: api_error: Internal server error"));
}


// ---- L19-37: a deliverable left in the managed agent's sandbox -------------------
// The run's last agent.message names a file under /mnt/session/outputs and carries a
// 2 KB summary (the 19 Oct car-seat job: the device synthesised from the summary
// while the report stayed in the sandbox). With no file captured into artifacts[]
// the reply says so, so the summary is never presented as the report.
static std::string sandboxDoneEvents(const char* path) {
  std::string summary = "Summary of the crash-test research. ";
  while (summary.size() < 2048) summary += "Key finding: seat rated well in side-impact tests. ";
  JsonDocument d;
  JsonArray data = d["data"].to<JsonArray>();
  JsonObject m = data.add<JsonObject>();
  m["type"] = "agent.message";
  JsonObject c = m["content"].add<JsonObject>();
  c["type"] = "text";
  c["text"] = path ? "The full report is saved to " + std::string(path) + ".\n\n" + summary : summary;
  JsonObject idle = data.add<JsonObject>();
  idle["type"] = "session.status_idle";
  idle["stop_reason"]["type"] = "end_turn";
  std::string out;
  serializeJson(d, out);
  return out;
}

// The session names a sandbox file that its output listing never shows: the job
// waits the bounded extra polls for the listing to catch up (OA-107), then finishes
// with the note, logged once.
static void checkSandboxNote(const std::string& events, const char* path, const char* summaryStart) {
  LogCapture::lines().clear();
  Recorded r;
  FakeProviderDeps d;
  for (int i = 0; i < 3; i++) {
    d.http.look(events);
    d.http.script.push_back({"api.anthropic.com", "/v1/files?scope_id=" + r.sessionId, 200, "{\"data\":[]}"});
  }
  d.http.script.push_back(harness_test::antSessionUsage());   // the third poll finishes: its usage read
  auto pd = d.contract();
  const std::string job = "anthropic:" + r.sessionId;
  agent::ResultEnvelope env{};
  for (int i = 0; i < 2; i++) {
    env = agent::ResultEnvelope{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
    TEST_ASSERT_TRUE(std::string(env.reply).find("not retrieved") == std::string::npos);
    d.now += 20000;   // the old cadence, a pass of the loop with its long poll
  }
  env = agent::ResultEnvelope{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(0, env.artifactCount);
  int logged = 0;
  for (const auto& l : LogCapture::lines()) logged += l.find("left its report in the sandbox") != std::string::npos;
  TEST_ASSERT_EQUAL(1, logged);
  const std::string reply = env.reply;
  const std::string note = std::string("[report left in the sandbox, not retrieved: ") + path +
                           " - this reply is the agent's summary, not the report]";
  TEST_ASSERT_TRUE_MESSAGE(reply.size() > note.size() && reply.compare(reply.size() - note.size(), note.size(), note) == 0,
                           reply.substr(reply.size() > 300 ? reply.size() - 300 : 0).c_str());
  TEST_ASSERT_TRUE_MESSAGE(reply.find(summaryStart) != std::string::npos, reply.c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("left its report in the sandbox"));
}

static void test_l19_37_sandbox_report_is_declared_not_retrieved() {
  // RECORDED 22 Oct (nimbus-lab sub --record, claude-haiku-5-5): the agent wrote
  // its report to /mnt/session/outputs/bicycle_report.md with bash and replied
  // with a short summary naming the path. On today's code that summary passed as
  // the complete result.
  checkSandboxNote(fixture("session_events_list_sandbox_done_200.json"), "/mnt/session/outputs/bicycle_report.md",
                   "The report is saved at");
  // The 19 Oct shape: a 2 KB summary under the path.
  checkSandboxNote(sandboxDoneEvents("/mnt/session/outputs/car_seat_crash_tests.md"),
                   "/mnt/session/outputs/car_seat_crash_tests.md", "Summary of the crash-test research.");
}

// The path rides a log line and the owner's reply: it stops at a control byte or a
// non-ASCII byte (an escape sequence or an invisible character never gets through).
static void test_l19_37_sandbox_path_is_printable_ascii_only() {
  checkSandboxNote(sandboxDoneEvents("/mnt/session/outputs/report.md\x1b[31mred\u202edoc"),
                   "/mnt/session/outputs/report.md", "Summary of the crash-test research.");
}

// Counter-tests: a run that names no sandbox file, and a run still working, carry no note.
static void test_l19_37_no_sandbox_path_no_note() {
  Recorded r;
  FakeProviderDeps d;
  d.http.look(sandboxDoneEvents(nullptr));
  d.http.script.push_back({"api.anthropic.com", "/v1/files?scope_id=" + r.sessionId, 200, "{\"data\":[]}"});
  d.http.script.push_back(harness_test::antSessionUsage());
  d.http.look(fixture("session_events_list_done_200.json"));
  d.http.script.push_back({"api.anthropic.com", "/v1/files?scope_id=" + r.sessionId, 200, "{\"data\":[]}"});
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  const std::string job = "anthropic:" + r.sessionId;
  for (int i = 0; i < 2; i++) {
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
    TEST_ASSERT_TRUE(std::string(env.reply).find("not retrieved") == std::string::npos);
  }
}

// ---- OA-107 / L19-37: the files a managed-agent sub saved --------------------
// Recorded live 2026-10-22 (claude-haiku-5-5, scratch recorder mirroring this wire):
// the sub wrote /mnt/session/outputs/nimbus_test.pdf and named it in its final
// message; GET /v1/files?scope_id=<session> was EMPTY on the first call right
// after idle and listed the 1,550 B PDF two seconds later.

static std::string outputsSid() {
  JsonDocument d;
  deserializeJson(d, fixture("files_list_session_outputs_200.json"));
  return std::string(d["data"][0]["scope"]["id"] | "");
}

// The capture core: a done session whose outputs are listed yields one file
// artifact (the Files API id + the sandbox name), once a second look lists as many.
static void test_outputs_pdf_captured_as_artifact() {
  FakeProviderDeps d;
  const std::string sid = outputsSid();
  for (int look = 0; look < 2; look++) {
    d.http.look(fixture("session_events_list_outputs_done_200.json"));
    d.http.script.push_back({"api.anthropic.com", "/v1/files?scope_id=" + sid, 200,
                             fixture("files_list_session_outputs_200.json")});
  }
  d.http.script.push_back(harness_test::antSessionUsage());   // then the finished session's usage read
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  const std::string job = "anthropic:" + sid;
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);   // there may be a second one
  env = agent::ResultEnvelope{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(1, env.artifactCount);
  TEST_ASSERT_EQUAL_STRING("file", env.artifacts[0].type);
  TEST_ASSERT_EQUAL_STRING("file_01Y1TjuuLmEic6XFzsZgTtMs", env.artifacts[0].url);
  TEST_ASSERT_EQUAL_STRING("nimbus_test.pdf", env.artifacts[0].label);
  TEST_ASSERT_TRUE(std::string(env.reply).find("/mnt/session/outputs/nimbus_test.pdf") !=
                   std::string::npos);
  // The file came back, so no "left in the sandbox" note (that note is for a file
  // that did not).
  TEST_ASSERT_TRUE(std::string(env.reply).find("not retrieved") == std::string::npos);
  // The listing asks for this session only, with both betas, on the device key.
  const agent::HttpRequest& lr = d.http.seen[2];   // after the question for its end and its events
  TEST_ASSERT_EQUAL_STRING("GET", lr.method.c_str());
  TEST_ASSERT_EQUAL_STRING(("/v1/files?scope_id=" + sid).c_str(), lr.path.c_str());
  TEST_ASSERT_EQUAL_STRING("files-api-2025-04-14,managed-agents-2026-04-01",
                           headerOf(lr, "anthropic-beta").c_str());
  TEST_ASSERT_EQUAL_STRING("sk-fake-ant", headerOf(lr, "x-api-key").c_str());
}

// The listing lags the idle event: a session that NAMES an outputs path but lists
// nothing yet stays Running, and the next poll captures the file.
static void test_outputs_listing_lag_keeps_the_job_running() {
  FakeProviderDeps d;
  const std::string sid = outputsSid();
  const std::string done = fixture("session_events_list_outputs_done_200.json");
  d.http.look(done);
  d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
  for (int look = 0; look < 2; look++) {
    d.http.look(done);
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_outputs_200.json")});
  }
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  const std::string job = "anthropic:" + sid + "-lag";
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  for (int look = 0; look < 2; look++) {   // listed, then listed again
    TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
    env = agent::ResultEnvelope{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  }
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(1, env.artifactCount);
}

// A listing that fails (a 5xx, a dropped connection) is not "nothing to capture":
// the job stays Running and the next poll lists the file.
static void test_outputs_listing_failure_retries() {
  FakeProviderDeps d;
  const std::string sid = outputsSid();
  const std::string done = fixture("session_events_list_outputs_done_200.json");
  d.http.look(done);
  d.http.script.push_back({"", "/v1/files?scope_id=", 500, "{\"type\":\"error\",\"error\":{\"type\":\"api_error\",\"message\":\"Internal\"}}"});
  for (int look = 0; look < 2; look++) {
    d.http.look(done);
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_outputs_200.json")});
  }
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  const std::string job = "anthropic:" + sid + "-retry";
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  for (int look = 0; look < 2; look++) {   // listed, then listed again
    TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
    env = agent::ResultEnvelope{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, job.c_str(), env));
  }
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(1, env.artifactCount);
}

// Lane E2-TLS1: an agent that is asked every two seconds waits as long for its file as one asked every 15 s and more: the
// two extra polls would be over before a slow listing is there.
static void test_quick_polls_wait_as_long_for_a_file() {
  FakeProviderDeps d;
  auto pd = d.contract();
  const uint32_t began = d.now;
  for (int i = 0; i < 24; ++i) {
    const bool last = d.now - began >= 40000;
    d.http.look(fixture("session_events_list_outputs_done_200.json"));
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
    if (last) d.http.script.push_back(harness_test::antSessionUsage());
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_quick", env));
    TEST_ASSERT_EQUAL((int)(last ? agent::JobState::Done : agent::JobState::Running), (int)env.state);
    if (last) return;
    d.now += 2300;
  }
  TEST_FAIL_MESSAGE("it never ended");
}

// ---- review L4 of lane E2-TLS1: a file the run's last message does not name ---------------------
// A finished run's events: "tool:<name>" is a tool it used, anything else a message it wrote.
static std::string endedAfter(std::initializer_list<const char*> what) {
  JsonDocument d;
  JsonArray data = d["data"].to<JsonArray>();
  for (const std::string w : what) {
    JsonObject ev = data.add<JsonObject>();
    const bool tool = w.rfind("tool:", 0) == 0;
    ev["type"] = tool ? "agent.tool_use" : "agent.message";
    if (tool) {
      ev["name"] = w.substr(5);
      continue;
    }
    JsonObject c = ev["content"].add<JsonObject>();
    c["type"] = "text";
    c["text"] = w;
  }
  JsonObject idle = data.add<JsonObject>();
  idle["type"] = "session.status_idle";
  idle["stop_reason"]["type"] = "end_turn";
  std::string out;
  serializeJson(d, out);
  return out;
}
// The files a session has listed `ms` after its end: a JSON body, or "" for a list that cannot be read now.
using Listing = std::function<std::string(uint32_t ms)>;
static std::string filesNamed(std::initializer_list<const char*> names) {
  std::string out;
  for (const std::string n : names)
    out += (out.empty() ? "" : ",") + ("{\"type\":\"file\",\"id\":\"file_" + n + "\",\"filename\":\"" + n + "\",\"downloadable\":true}");
  return "{\"data\":[" + out + "]}";
}
static Listing reportFrom(uint32_t atMs) {
  return [atMs](uint32_t ms) { return ms >= atMs ? filesNamed({"report.pdf"}) : filesNamed({}); };
}
// One session that ended at 0 and is asked every `gapMs`: how long the device went on asking, and what it then had.
struct Waited {
  uint32_t ms = 0;
  int files = 0;
  std::string reply;
};
static agent::ResultEnvelope lookOnce(FakeProviderDeps& d, const agent::providers::ProviderDeps& pd, const std::string& sid,
                                      const std::string& events, const std::string& files) {
  d.http.script.clear();
  d.http.idx = 0;
  d.http.look(events);
  d.http.script.push_back({"", "/v1/files?scope_id=", files.empty() ? 429 : 200, files.empty() ? "{}" : files});
  d.http.script.push_back(harness_test::antSessionUsage());
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, ("anthropic:" + sid).c_str(), env));
  return env;
}
static Waited waitedFor(const char* sid, const std::string& events, uint32_t gapMs, const Listing& listing,
                        std::function<void(agent::providers::ProviderDeps&)> change = nullptr) {
  FakeProviderDeps d;
  auto pd = d.contract();
  if (change) change(pd);
  const uint32_t began = d.now;
  for (int i = 0; i < 60; ++i, d.now += gapMs) {
    const agent::ResultEnvelope env = lookOnce(d, pd, sid, events, listing(d.now - began));
    if (env.state == agent::JobState::Done) return {d.now - began, env.artifactCount, env.reply};
    TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)env.state);
  }
  TEST_FAIL_MESSAGE("it never ended");
  return {};
}

// The listing lags the end by about two seconds, and the device now looks within two. Red before: done at once, without the file
// and without a word about it.
static void test_a_file_the_run_does_not_name_is_waited_for() {
  const Waited w = waitedFor("sesn_unnamed", endedAfter({"tool:bash", "Done. I made report.pdf, three pages."}), 1800, reportFrom(2000));
  TEST_ASSERT_EQUAL(1, w.files);
  TEST_ASSERT_TRUE(w.ms >= 2000 && w.ms <= 6000);   // listed, and listed again
  // Named in an earlier message, the last one says only "Done.": as a named one. Red before: "not retrieved", a second too early.
  const std::string earlier = endedAfter({"tool:bash", "Saved to /mnt/session/outputs/report.pdf.", "Done."});
  const Waited e = waitedFor("sesn_earlier", earlier, 1800, reportFrom(9000));
  TEST_ASSERT_EQUAL(1, e.files);
  TEST_ASSERT_TRUE(e.reply.find("not retrieved") == std::string::npos);
}

// Nothing comes: five seconds for a run that used a tool of its own, nothing at all for one that only searched or wrote.
static void test_a_run_without_a_file_is_not_waited_for_long() {
  const Listing never = reportFrom(UINT32_MAX);
  for (const char* tool : {"tool:bash", "tool:write", "tool:make_chart"}) {
    const Waited w = waitedFor("sesn_nofile", endedAfter({"tool:web_search", tool, "The answer is 42."}), 1800, never);
    TEST_ASSERT_TRUE_MESSAGE(w.ms >= 5000 && w.ms <= 7300, tool);
    // Lane E2-SUB1: a run that could write a file and brought none says so (red before: a file saved in another folder was lost
    // without a word).
    const bool writes = std::string(tool) != "tool:make_chart";
    TEST_ASSERT_EQUAL_STRING(writes ? "The answer is 42.\n[no file came back from this run]" : "The answer is 42.", w.reply.c_str());
  }
  TEST_ASSERT_TRUE(waitedFor("sesn_web", endedAfter({"tool:web_search", "tool:web_fetch", "Found it."}), 1800, never).ms < 100);
  TEST_ASSERT_TRUE(waitedFor("sesn_words", endedAfter({"Four."}), 1800, never).ms < 100);
  // The hosted daemon asks every 15 s: one more look.
  TEST_ASSERT_EQUAL_UINT32(15000, waitedFor("sesn_slow", endedAfter({"tool:bash", "Done."}), 15000, never).ms / 1000 * 1000);
  // A host without a clock never waits for ever.
  const auto noClock = [](agent::providers::ProviderDeps& pd) { pd.nowMs = nullptr; };
  TEST_ASSERT_TRUE(waitedFor("sesn_noclock", endedAfter({"tool:bash", "Done."}), 1800, never, noClock).ms <= 2 * 1800);
  TEST_ASSERT_TRUE(waitedFor("sesn_noclock2", endedAfter({"See /mnt/session/outputs/a.pdf"}), 1800, never, noClock).ms <= 3 * 1800);
}

// Review J2: files are listed one by one. The first one ended the wait, and a second that came a moment later was lost without a
// word: it ends when two looks in a row list the same number. Whatever lies between the two, at each pace of the device.
static void test_a_second_file_that_is_listed_later_is_not_lost() {
  const std::string events = endedAfter({"tool:bash", "I made report.pdf and data.csv."});
  for (const uint32_t gap : {1800u, 5300u, 15300u})
    for (const uint32_t first : {0u, 500u, 2000u})
      for (const uint32_t later : {100u, 500u, 1000u, 1700u}) {
        const Waited w = waitedFor("sesn_two", events, gap, [&](uint32_t ms) {
          return ms >= first + later ? filesNamed({"report.pdf", "data.csv"}) : ms >= first ? filesNamed({"report.pdf"}) : filesNamed({});
        });
        TEST_ASSERT_EQUAL(2, w.files);
        TEST_ASSERT_TRUE(w.reply.find("not retrieved") == std::string::npos);
      }
  // A list that never settles ends too, 40 s after the end was first seen.
  int n = 0;
  const Waited restless = waitedFor("sesn_restless", events, 1800, [&](uint32_t) { return ++n % 2 ? filesNamed({"a"}) : filesNamed({"a", "b"}); });
  TEST_ASSERT_TRUE(restless.ms >= 40000 && restless.ms <= 43000);
  // One that was named and never came is said to be missing, beside the one that did.
  const Waited one = waitedFor("sesn_missing",
                               endedAfter({"tool:bash", "Saved /mnt/session/outputs/report.pdf and `/mnt/session/outputs/data.csv`."}),
                               1800, reportFrom(0));
  TEST_ASSERT_EQUAL(1, one.files);
  TEST_ASSERT_TRUE_MESSAGE(one.reply.find("\n[file left in the sandbox, not retrieved: /mnt/session/outputs/data.csv]") != std::string::npos, one.reply.c_str());
  TEST_ASSERT_TRUE(one.reply.find("retrieved: /mnt/session/outputs/report.pdf") == std::string::npos);
  // Names a path cannot be read to the end of, the folder alone, a file named twice: nothing is missing.
  const Waited all = waitedFor("sesn_all",
                               endedAfter({"tool:bash", "In /mnt/session/outputs/: /mnt/session/outputs/My report.pdf, /mnt/session/outputs/r\u00e9sum\u00e9.pdf",
                                           "Done: /mnt/session/outputs/charts/a.png."}),
                               1800, [](uint32_t) { return filesNamed({"My report.pdf", "r\u00e9sum\u00e9.pdf", "a.png"}); });
  TEST_ASSERT_EQUAL(3, all.files);
  TEST_ASSERT_TRUE_MESSAGE(all.reply.find("not retrieved") == std::string::npos, all.reply.c_str());
}

// Review J4: the provider does not give the list for a while. As long as before the quick look: 40 s, and then it is said.
static void test_a_list_that_cannot_be_read_is_waited_for_and_said() {
  const std::string events = endedAfter({"tool:bash", "Done. I made report.pdf."});
  for (const uint32_t back : {15000u, 25000u, 35000u}) {
    const Waited w = waitedFor("sesn_unread", events, 1800, [&](uint32_t ms) { return ms < back ? std::string() : filesNamed({"report.pdf"}); });
    TEST_ASSERT_EQUAL(1, w.files);
    TEST_ASSERT_TRUE(w.reply.find("could not be listed") == std::string::npos);
  }
  const Listing silent = [](uint32_t) { return std::string(); };
  const Waited w = waitedFor("sesn_unread", events, 1800, silent);
  TEST_ASSERT_TRUE(w.ms >= 40000 && w.ms <= 43000);
  TEST_ASSERT_EQUAL_STRING("Done. I made report.pdf.\n[its files could not be listed]", w.reply.c_str());
  // A run that says where its file is keeps the note it had.
  const Waited named = waitedFor("sesn_unread2", endedAfter({"tool:bash", "See /mnt/session/outputs/report.pdf"}), 1800, silent);
  TEST_ASSERT_TRUE(named.reply.find("[report left in the sandbox, not retrieved: /mnt/session/outputs/report.pdf") != std::string::npos);
  TEST_ASSERT_TRUE(named.reply.find("could not be listed") == std::string::npos);
}

// Review J1: the wait's memory has four places. A run that was stopped while it waited left its place taken for the whole boot;
// after four, two agents that ended together took one place from each other for ever. The oldest goes, and a confirmed stop
// gives its place back.
static void test_stopped_runs_leave_the_wait_to_others() {
  const std::string events = endedAfter({"tool:bash", "The answer is 42."}), none = filesNamed({});
  int runs = 0;
  for (int left = 0; left <= 6; ++left)
    for (const uint32_t apart : {0u, 1000u, 3000u, 15000u})
      for (const uint32_t gap : {1000u, 15000u}) {
        FakeProviderDeps d;
        d.now = 0xFFFFFFFFu - 60000;
        auto pd = d.contract();
        for (int i = 0; i < left; ++i, d.now += 500)
          TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookOnce(d, pd, "sesn_left" + std::to_string(++runs), events, none).state);
        if (runs % 2) d.now = 5000;   // the 32-bit clock wrapped meanwhile
        const uint32_t began = d.now;
        uint32_t end[2] = {0, 0};
        for (int i = 0; i < 80 && !(end[0] && end[1]); ++i, d.now += gap)
          for (int k = 0; k < 2; ++k) {
            const uint32_t at = d.now - began;
            if (end[k] || at < k * apart) continue;
            if (lookOnce(d, pd, k ? "sesn_b" : "sesn_a", events, none).state == agent::JobState::Done) end[k] = at + 1;
          }
        TEST_ASSERT_TRUE_MESSAGE(end[0] && end[1], (std::to_string(left) + " left, " + std::to_string(apart) + " ms apart").c_str());
        TEST_ASSERT_TRUE(end[1] <= apart + 2 * 15000 + 1000);
      }
  // The stop, confirmed: a later session of the same name begins its wait anew.
  FakeProviderDeps d;
  auto pd = d.contract();
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookOnce(d, pd, "sesn_stop", events, none).state);
  d.http.script.clear();
  d.http.idx = 0;
  d.http.script.push_back({"", "/events", 404, "{}"});   // gone: nothing is left to stop
  TEST_ASSERT_EQUAL((int)FabricErr::NotFound, (int)providers::antCancel(pd, "anthropic:sesn_stop"));
  d.now += 6000;
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)lookOnce(d, pd, "sesn_stop", events, none).state);
}

// The wait is over and the last request, what the run cost, is cut: the next look asks for that alone and does not begin a new
// wait, which would hide a provider that does not answer from the clock that gives it up.
static void test_a_cut_usage_read_starts_no_new_wait() {
  for (const char* text : {"Done.", "See /mnt/session/outputs/a.pdf"}) {
    FakeProviderDeps d;
    auto pd = d.contract();
    const std::string events = endedAfter({"tool:bash", text});
    int cut = 0;
    for (int i = 0; i < 40; ++i, d.now += 2300) {
      d.http.script.clear();
      d.http.idx = 0;
      d.http.look(events);
      d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
      d.http.script.push_back({"", "/v1/sessions/", 0, ""});
      agent::ResultEnvelope env{};
      const FabricErr err = providers::antPoll(pd, "anthropic:sesn_cutusage", env);
      if (cut) TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Network, (int)err, text);
      cut += err == FabricErr::Network;
    }
    TEST_ASSERT_TRUE(cut > 10);
    d.http.script.clear();
    d.http.idx = 0;
    d.http.look(events);
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
    d.http.script.push_back(harness_test::antSessionUsage());
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_cutusage", env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  }
}

// The wait is bounded: a named file that never lists finishes the job after
// kAntOutputPolls extra polls (no artifact; the head's result has no file note).
static void test_outputs_wait_is_bounded() {
  FakeProviderDeps d;
  const std::string done = fixture("session_events_list_outputs_done_200.json");
  for (int i = 0; i < 3; i++) {
    d.http.look(done);
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
  }
  d.http.script.push_back(harness_test::antSessionUsage());   // the third poll finishes
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  agent::JobState states[3];
  for (int i = 0; i < 3; i++) {
    env = agent::ResultEnvelope{};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_bounded", env));
    states[i] = env.state;
    d.now += 20000;   // the old cadence, a pass of the loop with its long poll
  }
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)states[0]);
  TEST_ASSERT_EQUAL((int)agent::JobState::Running, (int)states[1]);
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)states[2]);
  TEST_ASSERT_EQUAL(0, env.artifactCount);
}

// Counter-test: a summary-only session (the recorded research run, which names no
// output file) is Done on its first poll and is never presented as a file.
static void test_summary_only_session_is_not_a_file() {
  FakeProviderDeps d;
  d.http.look(fixture("session_events_list_done_200.json"));
  d.http.script.push_back({"", "/v1/files?scope_id=", 200, fixture("files_list_session_empty_200.json")});
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_summary", env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(0, env.artifactCount);
  TEST_ASSERT_EQUAL(4, (int)d.http.seen.size());   // its end, events, the file listing, the usage read
}

// More files than the capture cap: the first kMaxArtifacts are captured and the
// reply says how many were not, instead of dropping them silently.
static void test_outputs_past_the_cap_are_named() {
  FakeProviderDeps d;
  std::string list = "{\"data\":[";
  for (int i = 0; i < 5; i++)
    list += std::string(i ? "," : "") + "{\"type\":\"file\",\"id\":\"file_" + std::to_string(i) +
            "\",\"filename\":\"f" + std::to_string(i) + ".png\",\"downloadable\":true}";
  list += "]}";
  for (int look = 0; look < 2; look++) {
    d.http.look(fixture("session_events_list_outputs_done_200.json"));
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, list});
  }
  d.http.script.push_back(harness_test::antSessionUsage());
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_cap", env));
  env = agent::ResultEnvelope{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_cap", env));
  TEST_ASSERT_EQUAL(nimbus::orch::kMaxArtifacts, env.artifactCount);
  TEST_ASSERT_TRUE(std::string(env.reply).find("2 more file(s)") != std::string::npos);
}

// A router-run session's files belong to the router account: no listing request.
static void test_routed_session_lists_no_files() {
  FakeProviderDeps d;
  d.http.look(fixture("session_events_list_outputs_done_200.json"));
  d.http.script.push_back(harness_test::antSessionUsage());   // its usage is still read (the ceiling counts router spend)
  auto pd = d.contract();
  pd.routerBase = [] { return std::string("https://cumulo.example"); };
  pd.routerKey = [] { return std::string("cumulo_sk_fake"); };
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sesn_routed", env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(3, (int)d.http.seen.size());   // its end, the events and the usage read: no listing
}

// A file task tells the sub where to save; any other task is sent unchanged.
static void test_file_task_names_the_outputs_folder() {
  for (int fileTask = 0; fileTask < 2; fileTask++) {
    providers::antForgetIds();
    Recorded r;
    FakeProviderDeps d;
    scriptCreates(d, r, true, true);
    scriptSessionAndTurn(d, r);
    agent::Directive dir = directive();
    dir.skill = fileTask ? "code_interpreter" : "research";
    char jobId[72] = {0};
    TEST_ASSERT_EQUAL((int)FabricErr::Ok, (int)dispatch(d, dir, jobId));
    JsonDocument b;
    deserializeJson(b, d.http.seen.back().body);
    const std::string text = b["events"][0]["content"][0]["text"] | "";
    TEST_ASSERT_EQUAL_MESSAGE(fileTask != 0, text.find("/mnt/session/outputs/") != std::string::npos,
                              fileTask ? "file task" : "plain task");
    TEST_ASSERT_EQUAL(0, (int)text.find("find the sources"));
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_cold_dispatch_golden_requests);
  RUN_TEST(test_mcp_connectors_fitted_to_managed_agents_shape);
  RUN_TEST(test_only_token_connectors_leave_the_plain_agent_body);
  con1::run();
  RUN_TEST(test_recorded_polls_running_then_done);
  RUN_TEST(test_session_never_sent_without_ids_any_cache_state);
  RUN_TEST(test_full_nvs_logged_once_then_served_from_ram);
  RUN_TEST(test_healthy_nvs_persists_without_warning);
  RUN_TEST(test_stale_404_forgets_ids_even_when_clear_is_dropped);
  RUN_TEST(test_every_dead_id_answer_forgets_the_cache);
  RUN_TEST(test_agent_map_lookup_is_anchored);
  RUN_TEST(test_key_change_drops_ram_only_ids);
  RUN_TEST(test_every_chain_call_classifies_and_logs_reason);
  RUN_TEST(test_429_on_any_step_carries_its_window);
  RUN_TEST(test_recorded_400_is_logged_with_its_reason);
  RUN_TEST(test_error_excerpt_bounded_and_printable);
  RUN_TEST(test_2xx_without_id_is_named);
  RUN_TEST(test_oversized_session_id_refused_before_turn);
  RUN_TEST(test_poll_idle_stop_reasons);
  RUN_TEST(test_a_look_at_a_running_agent_reads_no_events);
  RUN_TEST(test_an_error_the_session_recovers_from_is_no_end);
  RUN_TEST(test_a_run_of_three_pages_is_seen_to_end_and_read_whole);
  RUN_TEST(test_a_run_of_too_many_pages_keeps_its_report);
  RUN_TEST(test_a_run_that_fills_ten_pages_is_read_whole);
  RUN_TEST(test_the_newest_messages_always_come);
  RUN_TEST(test_the_report_is_kept_when_the_notes_are_more_than_the_file);
  RUN_TEST(test_a_reply_of_just_256_kb_is_kept_whole);
  RUN_TEST(test_a_run_is_read_into_the_bindings_memory);
  RUN_TEST(test_a_list_that_is_behind_its_end_is_asked_again);
  RUN_TEST(test_a_terminated_session_is_an_end);
  RUN_TEST(test_refused_poll_logs_reason);
  RUN_TEST(test_l19_37_sandbox_report_is_declared_not_retrieved);
  RUN_TEST(test_l19_37_sandbox_path_is_printable_ascii_only);
  RUN_TEST(test_l19_37_no_sandbox_path_no_note);
  RUN_TEST(test_outputs_pdf_captured_as_artifact);
  RUN_TEST(test_outputs_listing_lag_keeps_the_job_running);
  RUN_TEST(test_outputs_wait_is_bounded);
  RUN_TEST(test_quick_polls_wait_as_long_for_a_file);
  RUN_TEST(test_a_file_the_run_does_not_name_is_waited_for);
  RUN_TEST(test_a_run_without_a_file_is_not_waited_for_long);
  RUN_TEST(test_a_cut_usage_read_starts_no_new_wait);
  RUN_TEST(test_a_second_file_that_is_listed_later_is_not_lost);
  RUN_TEST(test_a_list_that_cannot_be_read_is_waited_for_and_said);
  RUN_TEST(test_stopped_runs_leave_the_wait_to_others);
  RUN_TEST(test_outputs_listing_failure_retries);
  RUN_TEST(test_summary_only_session_is_not_a_file);
  RUN_TEST(test_outputs_past_the_cap_are_named);
  RUN_TEST(test_routed_session_lists_no_files);
  RUN_TEST(test_file_task_names_the_outputs_folder);
  UNITY_END();
  return 0;
}
