// Lane E2-CON1: a helper's set-up at Anthropic holds the connectors, the model and the instructions it was made from. When one of
// them has changed, the next helper runs with the change; when nothing has, no request is spent on it; and no set-up is left
// behind at the provider. The tests say what a helper runs with, not how it gets there. Included by main.cpp.
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <string>

#include "nimbus/harness/plain/helper_files.h"   // HelperStart (lane E2-ASK2)

namespace con1 {

// Anthropic's agents by its documented rules: an update replaces the fields it names and keeps the others (so a list is emptied
// only by an empty list), a session runs with what its agent holds when it is made. An archived agent or environment is read-only
// and starts no session; `archived_at` says so when it is read.
constexpr char kRefused[] = R"({"type":"error","error":{"type":"invalid_request_error","message":"tools: another fault"}})";
struct Agents : agent::HttpTransport {
  struct One { JsonDocument config; bool archived = false; };
  Recorded r;
  std::string stem = "agent_";   // an agent's id is this and its number
  std::map<std::string, One> all;
  std::vector<std::string> ran;   // each session's connector address ("" for none)
  std::string lastSession;        // the last session request
  uint32_t updateWaitMs = 0;      // how long the last update may wait
  bool refusesOverrides = false;
  std::string words;   // what a refused session is told instead of the recorded words; every session is, with `refusesAll`
  bool refusesAll = false, envArchived = false;
  int agentRequests = 0, updateStatus = 200;   // 0: the update gets no answer
  int envs = 0, reads = 0;
  int readStatus = 200;    // how a read of an agent or environment is answered (0: not at all) ...
  bool readTells = true;   // ... and whether it says if it is archived

  static std::string address(const JsonDocument& config) { return std::string(config["mcp_servers"][0]["url"] | ""); }
  int live() const {
    int n = 0;
    for (const auto& a : all) n += !a.second.archived;
    return n;
  }
  void onAgents(const std::string& path, const std::string& body, agent::HttpResponse& out) {
    ++agentRequests;
    if (path.size() > 11 && updateStatus != 200) {
      out.status = updateStatus;
      out.body = kRefused;
      return;
    }
    std::string id = path.size() > 11 ? path.substr(11) : stem + std::to_string(all.size() + 1);
    if (path.size() > 11 && all[id].archived) {
      out.status = 400;
      out.body = kRefused;
      return;
    }
    const size_t slash = id.find('/');
    if (slash != std::string::npos) {
      all[id.substr(0, slash)].archived = true;
    } else {
      JsonDocument sent;
      deserializeJson(sent, body);
      for (JsonPair p : sent.as<JsonObject>()) all[id].config[p.key()] = p.value();
    }
    out.body = "{\"id\":\"" + id + "\",\"type\":\"agent\",\"version\":1}";
  }
  void onSession(const std::string& body, agent::HttpResponse& out) {
    JsonDocument sent;
    deserializeJson(sent, body);
    const std::string id = sent["agent"].is<const char*>() ? sent["agent"] | "" : sent["agent"]["id"] | "";
    lastSession = body;
    JsonDocument config = all[id].config;
    const bool own = sent["agent"].is<JsonObject>();
    for (JsonPair p : sent["agent"].as<JsonObject>()) config[p.key()] = p.value();   // a session's own lists, whole
    if (all[id].archived || envArchived || refusesAll || (own && (refusesOverrides || !fits(config)))) {
      out.status = 400;
      out.body = all[id].archived ? fixture("session_create_400_archived_agent.json")
                 : envArchived    ? fixture("session_create_400_archived_environment.json") : std::string(kRefused);
      if (!words.empty()) out.body = R"({"type":"error","error":{"type":"invalid_request_error","message":")" + words + R"("}})";
      return;
    }
    ran.push_back(address(config));
    out.body = r.session;
  }
  std::map<std::string, std::string> networks;   // each environment's, as it was asked for
  void onEnvironment(const std::string& body, agent::HttpResponse& out) {
    JsonDocument sent;
    deserializeJson(sent, body);
    envArchived = false;
    const std::string id = "env_" + std::to_string(++envs);
    networks[id] = sent["config"]["networking"].as<std::string>();
    out.body = "{\"id\":\"" + id + "\"}";
  }
  // Every server has its toolset, and every toolset its server.
  static bool fits(const JsonDocument& config) {
    size_t sets = 0;
    for (JsonObjectConst t : config["tools"].as<JsonArrayConst>()) sets += t["type"] == "mcp_toolset";
    return sets == config["mcp_servers"].size() && config["tools"][0]["type"] == "agent_toolset_20260401";
  }
  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string&) override {
    out.status = 200;
    const std::string path = req.path.substr(std::min(req.path.find("/v1/"), req.path.size()));   // over the router: behind its own
    if (req.method == "GET" && path.rfind("/v1/sessions", 0) != 0) {
      ++reads;
      const bool gone = path.rfind("/v1/agents/", 0) == 0 ? all[path.substr(11)].archived : envArchived;
      out.status = readStatus;
      out.body = std::string("{\"id\":\"x\"") + (!readTells ? "" : gone ? ",\"archived_at\":\"2026-12-24T05:00:00Z\"" : ",\"archived_at\":null") + "}";
      if (readStatus != 200) out.body = kRefused;
    } else if (path == "/v1/environments") onEnvironment(req.body, out);
    else if (path.rfind("/v1/agents", 0) == 0) updateWaitMs = path.size() > 11 ? req.timeoutMs : 0, onAgents(path, req.body, out);
    else if (path == "/v1/sessions") onSession(req.body, out);
    else out.body = r.send;
    return out.status != 0;
  }
};

// Lane E2-ASK2 (Y4): a start that names a connector, so its helper works in an app of the owner's.
inline agent::Directive inApp(agent::Directive d = directive()) {
  static agent::plain::HelperStart start;
  start.named.is = agent::plain::HelperNamed::Is::Connector;
  d.files = &start;
  return d;
}

struct Host {
  FakeProviderDeps d;
  bool named = true;   // its start names the connector
  Agents provider;
  std::string server;   // the owner's connector, "" for none
  bool routed = false;
  const char* model = "claude-sonnet-5";
  void helper(const char* what, int agents = 1) { helper(what, server.c_str(), agents); }
  void helper(const char* what, const char* runsWith, int agents = 1) {
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Ok, start(), what);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(runsWith, provider.ran.back().c_str(), what);
    TEST_ASSERT_EQUAL_MESSAGE(agents, provider.live(), what);
  }
  int start() {
    auto pd = d.contract();
    if (routed) pd.routerBase = [] { return std::string("https://app.cumulo-nimbus.ai"); };
    pd.http = &provider;
    pd.attachAnthropic = [this](JsonDocument& doc) {
      if (server.empty()) return;
      JsonObject s = doc["mcp_servers"].add<JsonObject>();
      s["type"] = "url", s["url"] = server, s["name"] = "docs";
    };
    char jobId[72] = {};
    const FabricErr err = providers::antDispatch(pd, "claude-sonnet-5", named ? inApp(directive(model)) : directive(model), jobId);
    TEST_ASSERT_EQUAL(err == FabricErr::Ok, jobId[0] != 0);
    return (int)err;
  }
};

inline void test_a_changed_connector_reaches_the_next_helper() {
  Host h;
  h.helper("none yet");
  h.server = "https://a.example.test/mcp", h.helper("added");
  h.server = "https://b.example.test/mcp", h.helper("changed");
  h.server = "", h.helper("removed");
}

// Nothing has changed: the second helper costs no request for the set-up. A change made while the device was off is seen too.
inline void test_an_unchanged_set_up_is_used_as_it_is_and_a_change_across_a_restart_is_seen() {
  Host h;
  h.server = "https://a.example.test/mcp", h.helper("first");
  const int made = h.provider.agentRequests;
  h.helper("second"), h.helper("third");
  TEST_ASSERT_EQUAL_MESSAGE(made, h.provider.agentRequests, "nothing has changed");
  providers::antForgetIds();   // a restart: the ids come back from the store
  h.server = "https://b.example.test/mcp", h.helper("changed while it was off");
}

// Review D10: an update that did not land costs no helper, and none ever runs with a connector that was removed or changed since.
// The session has lists of its own then: those of now when the fault is passing (no answer, 429, 5xx); the built-in tools alone
// when the provider refused, as it may be the lists it refuses. The next helper tries the update again. It holds the turn task
// for 15 s at the most (D15).
inline void test_an_update_that_fails_never_leaves_a_removed_connector() {
  for (int status : {400, 403, 429, 500, 529, 0}) {
    const std::string at = std::to_string(status);
    const bool passing = status != 400 && status != 403;
    providers::antForgetIds();
    Host h;
    h.server = "https://a.example.test/mcp", h.helper("first");
    h.provider.updateStatus = status;
    h.server = "https://b.example.test/mcp";
    h.helper(at.c_str(), passing ? h.server.c_str() : "");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(15000, h.provider.updateWaitMs, at.c_str());
    TEST_ASSERT_TRUE(h.provider.lastSession.find("\"type\":\"agent_with_overrides\"") != std::string::npos);
    h.server = "";
    h.helper((at + ", removed").c_str());
    TEST_ASSERT_TRUE_MESSAGE(h.provider.lastSession.find("example.test") == std::string::npos, h.provider.lastSession.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(3, h.provider.agentRequests, "tried at each helper");
    TEST_ASSERT_TRUE(LogCapture::contains(status ? "anthropic: update agent HTTP" : "anthropic: update agent: no response"));
    h.provider.updateStatus = 200;
    h.helper("taken");
    TEST_ASSERT_TRUE(h.provider.lastSession.find("agent_with_overrides") == std::string::npos);
  }
}
// The provider refuses that form too: the helper is not started, and the reason is read as any refused start's.
inline void test_a_session_whose_own_lists_are_refused_does_not_start() {
  Host h;
  h.server = "https://a.example.test/mcp", h.helper("first");
  h.provider.updateStatus = 500, h.provider.refusesOverrides = true;
  h.server = "";
  auto pd = h.d.contract();
  pd.http = &h.provider;
  pd.attachAnthropic = nullptr;
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)FabricErr::BadRequest, (int)providers::antDispatch(pd, "claude-sonnet-5", inApp(), jobId));
  TEST_ASSERT_EQUAL(1, (int)h.provider.ran.size());
  TEST_ASSERT_EQUAL_STRING("", jobId);
  TEST_ASSERT_TRUE(LogCapture::contains("anthropic: create session HTTP 400: invalid_request_error: tools: another fault"));
}

// Lane E2-SML5 (list item 82): somebody archived the agent, the environment or both. The same start makes them anew and runs, with
// the connectors of now, whether the set-up had changed too and whatever words the refusal has; the next one makes none.
inline void test_sml5_an_archived_set_up_is_made_anew_in_the_same_start() {
  for (int what = 1; what <= 3; ++what)
    for (const bool changed : {false, true})
      for (const char* words : {"", "This cannot be used."}) {
        const std::string at = std::to_string(what) + (changed ? " changed " : " ") + words;
        providers::antForgetIds();
        Host h;
        h.server = "https://a.example.test/mcp", h.helper("first");
        h.provider.words = words;
        if (what & 1) h.provider.all["agent_1"].archived = true;
        if (what & 2) h.provider.envArchived = true;
        if (changed) h.server = "https://b.example.test/mcp";
        h.helper(at.c_str(), what & 1 ? 1 : 2);   // an agent has no delete: beside a dead environment the living one stays there
        TEST_ASSERT_EQUAL_MESSAGE(2, h.provider.envs, at.c_str());
        const int asked = h.provider.agentRequests, reads = h.provider.reads;
        TEST_ASSERT_TRUE_MESSAGE(reads >= 1 && reads <= 2, at.c_str());
        h.helper("the next", what & 1 ? 1 : 2);
        TEST_ASSERT_EQUAL_MESSAGE(asked, h.provider.agentRequests, at.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(reads, h.provider.reads, at.c_str());
      }
}
// A start refused for another reason keeps the set-up, also when its words speak of something archived: nothing is made anew, and
// the refusal is the answer.
inline void test_sml5_another_refusal_makes_no_new_set_up() {
  Host h;
  h.server = "https://a.example.test/mcp", h.helper("first");
  const int asked = h.provider.agentRequests;
  h.provider.refusesAll = true;
  for (const char* words : {"Your credit balance is too low.", "file file_1 is archived"}) {
    h.provider.words = words;
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::BadRequest, h.start(), words);
  }
  TEST_ASSERT_EQUAL(asked, h.provider.agentRequests);
  TEST_ASSERT_EQUAL(1, h.provider.envs);
  TEST_ASSERT_EQUAL_STRING(",env_1", h.d.antEnv.c_str());
  h.provider.refusesAll = false;
  h.helper("again");
  TEST_ASSERT_EQUAL(asked, h.provider.agentRequests);
}

// Nobody can say whether the set-up is archived (the read is refused, the router does not know it, no network, an answer without
// the field): it is dropped as before the lane, so this start fails and the next one works. With another reason behind the
// refusal that would make a set-up at every start: once in a boot it is, and the last one stays.
inline void test_sml5_a_set_up_that_cannot_be_read_is_dropped_once() {
  struct { int status; bool tells; } const reads[] = {{403, true}, {404, true}, {429, true}, {500, true}, {0, true}, {200, false}};
  for (const auto& read : reads)
    for (const bool routed : {false, true})
      for (int what = 1; what <= 3; ++what) {
        const std::string at = std::to_string(read.status) + (routed ? " routed " : " direct ") + std::to_string(what);
        providers::antForgetIds();
        Host h;
        h.named = false;   // over the router no connector rides a helper
        h.helper("first");
        h.routed = routed;
        h.provider.readStatus = read.status, h.provider.readTells = read.tells;
        if (what & 1) h.provider.all["agent_1"].archived = true;
        if (what & 2) h.provider.envArchived = true;
        TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::BadRequest, h.start(), at.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(1, h.provider.envs, at.c_str());
        h.helper(at.c_str(), what & 1 ? 1 : 2);
        h.helper("the next", what & 1 ? 1 : 2);
        TEST_ASSERT_EQUAL_MESSAGE(2, h.provider.envs, at.c_str());
      }

  providers::antForgetIds();
  Host h;
  h.helper("first");
  h.provider.readStatus = 403, h.provider.refusesAll = true;   // no credit, say
  for (int i = 0; i < 6; ++i) TEST_ASSERT_EQUAL((int)FabricErr::BadRequest, h.start());
  TEST_ASSERT_EQUAL_MESSAGE(2, h.provider.envs, "one new set-up in a boot");
  TEST_ASSERT_EQUAL(2, h.provider.live());
  TEST_ASSERT_EQUAL_STRING(",env_2", h.d.antEnv.c_str());
  h.provider.refusesAll = false;
  h.helper("again", 2);
  TEST_ASSERT_EQUAL_MESSAGE(2, h.provider.envs, "the last one stays");
}

// The device remembers what an agent holds in one of eight places, by the hash of its id (agentUpToDate, anthropic.cpp). Which ids
// share a place differs from one C++ library to the next, so ids of either kind are looked for here.
inline bool onePlace(const std::string& a, const std::string& b) {
  const std::hash<std::string> hash;
  return hash(a) % 8 == hash(b) % 8;
}
inline std::string stemWhoseTwoAgents(bool share) {
  for (int i = 0; i < 1000; ++i) {
    const std::string stem = "agent_" + std::to_string(i) + "_";
    if (onePlace(stem + "1", stem + "2") == share) return stem;
  }
  TEST_FAIL_MESSAGE("no such ids");
  return "";
}

// Two models are two agents: a change reaches each at its own next helper, and one never stands for the other. With nothing
// changed no request is spent, but for two agents on one place: each is updated again, once a helper, and never less.
inline void agentsOfTwoModels(bool share) {
  providers::antForgetIds();
  Host h;
  h.provider.stem = stemWhoseTwoAgents(share);
  const auto both = [&h](const char* what) {
    for (const char* m : {"claude-sonnet-5", "claude-haiku-5-5"}) {
      h.model = m;
      h.helper(what, 2);
    }
  };
  h.model = "claude-haiku-5-5", h.helper("made", 1);
  both("both made");
  h.server = "https://a.example.test/mcp", both("changed");
  const int asked = h.provider.agentRequests;
  both("nothing changed");
  TEST_ASSERT_EQUAL_MESSAGE(share ? asked + 2 : asked, h.provider.agentRequests, h.provider.stem.c_str());
}
inline void test_each_models_agent_is_kept_up_to_date() { agentsOfTwoModels(false); }
inline void test_two_agents_on_one_place_are_updated_more_often_never_less() { agentsOfTwoModels(true); }

// Over the Cumulo router no connector rides an agent, so there is nothing to bring up to date and no request for it.
inline void test_over_the_router_an_agent_is_used_as_it_is() {
  Host h;
  h.named = false;
  h.helper("made");
  providers::antForgetIds();
  h.routed = true;
  const int asked = h.provider.agentRequests;
  h.helper("used");
  TEST_ASSERT_EQUAL(asked, h.provider.agentRequests);
}

// Lane E2-ASK2 (Y4): a helper that works in an app has a closed network, one without an app the open one: never both, in
// whatever order they start, and neither takes the other's set-up. Nothing more is made for the second of a kind.
inline void test_ask2_an_app_and_an_open_network_are_never_together() {
  const char* app = "https://a.example.test/mcp";
  for (const bool appFirst : {false, true}) {
    providers::antForgetIds();
    Host h;
    h.server = app;
    for (int i = 0; i < 4; ++i) {
      h.named = (i % 2 == 0) == appFirst;
      h.helper("each kind", h.named ? app : "", i ? 2 : 1);
      const std::string env = appFirst == h.named ? "env_1" : "env_2";
      TEST_ASSERT_TRUE_MESSAGE(h.provider.lastSession.find("\"" + env + "\"") != std::string::npos, h.provider.lastSession.c_str());
      const std::string& made = h.provider.networks[env];
      TEST_ASSERT_EQUAL_STRING(h.named ? R"({"type":"limited","allow_mcp_servers":true})" : R"({"type":"unrestricted"})", made.c_str());
    }
    TEST_ASSERT_EQUAL(2, h.provider.envs);
    TEST_ASSERT_EQUAL_STRING(appFirst ? "env_2,env_1" : "env_1,env_2", h.d.antEnv.c_str());
  }
  // An agent of an earlier version held his apps in the open network: the next start without an app takes them off it.
  providers::antForgetIds();
  Host h;
  h.server = app;
  h.d.antEnv = "env_old", h.d.antAgents = "claude-sonnet-5=agent_1;";
  h.provider.all["agent_1"].config["mcp_servers"][0]["url"] = app;
  h.named = false;
  h.helper("after the update", "");
}

inline void run() {
  RUN_TEST(test_ask2_an_app_and_an_open_network_are_never_together);
  RUN_TEST(test_an_update_that_fails_never_leaves_a_removed_connector);
  RUN_TEST(test_a_session_whose_own_lists_are_refused_does_not_start);
  RUN_TEST(test_sml5_an_archived_set_up_is_made_anew_in_the_same_start);
  RUN_TEST(test_sml5_another_refusal_makes_no_new_set_up);
  RUN_TEST(test_sml5_a_set_up_that_cannot_be_read_is_dropped_once);
  RUN_TEST(test_each_models_agent_is_kept_up_to_date);
  RUN_TEST(test_two_agents_on_one_place_are_updated_more_often_never_less);
  RUN_TEST(test_over_the_router_an_agent_is_used_as_it_is);
  RUN_TEST(test_a_changed_connector_reaches_the_next_helper);
  RUN_TEST(test_an_unchanged_set_up_is_used_as_it_is_and_a_change_across_a_restart_is_seen);
}
}  // namespace con1
