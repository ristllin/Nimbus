// Lane E2-CON1: a helper's set-up at Anthropic holds the connectors, the model and the instructions it was made from. When one of
// them has changed, the next helper runs with the change; when nothing has, no request is spent on it; and no set-up is left
// behind at the provider. The tests say what a helper runs with, not how it gets there. Included by main.cpp.
#pragma once

#include <algorithm>
#include <map>

namespace con1 {

// Anthropic's agents by its documented rules: an update replaces the fields it names and keeps the others (so a list is emptied
// only by an empty list), a session runs with what its agent holds when it is made, an archived agent starts no session.
struct Agents : agent::HttpTransport {
  struct One { JsonDocument config; bool archived = false; };
  Recorded r;
  std::map<std::string, One> all;
  std::vector<std::string> ran;   // each session's connector address ("" for none)
  int agentRequests = 0, updateStatus = 200;   // 0: the update gets no answer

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
      out.body = R"({"type":"error","error":{"type":"invalid_request_error","message":"tools: another fault"}})";
      return;
    }
    std::string id = path.size() > 11 ? path.substr(11) : "agent_" + std::to_string(all.size() + 1);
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
    JsonDocument config = all[id].config;
    for (JsonPair p : sent["agent"].as<JsonObject>()) config[p.key()] = p.value();   // a session's own overrides
    if (all[id].archived) out.status = 400;
    else ran.push_back(address(config));
    out.body = all[id].archived ? fixture("session_create_400_archived_agent.json") : r.session;
  }
  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string&) override {
    out.status = 200;
    const std::string path = req.path.substr(std::min(req.path.find("/v1/"), req.path.size()));   // over the router: behind its own
    if (path == "/v1/environments") out.body = r.env;
    else if (path.rfind("/v1/agents", 0) == 0) onAgents(path, req.body, out);
    else if (path == "/v1/sessions") onSession(req.body, out);
    else out.body = r.send;
    return out.status != 0;
  }
};

struct Host {
  FakeProviderDeps d;
  Agents provider;
  std::string server;   // the owner's connector, "" for none
  bool routed = false;
  std::string runsWith;   // what the next helper is to run with, when it is not `server`
  const char* model = "claude-sonnet-5";
  void helper(const char* what, int agents = 1) {
    auto pd = d.contract();
    if (routed) pd.routerBase = [] { return std::string("https://app.cumulo-nimbus.ai"); };
    pd.http = &provider;
    pd.attachAnthropic = [this](JsonDocument& doc) {
      if (server.empty()) return;
      JsonObject s = doc["mcp_servers"].add<JsonObject>();
      s["type"] = "url", s["url"] = server, s["name"] = "docs";
    };
    char jobId[72] = {};
    TEST_ASSERT_EQUAL_MESSAGE((int)FabricErr::Ok, (int)providers::antDispatch(pd, "claude-sonnet-5", directive(model), jobId), what);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(runsWith.empty() ? server.c_str() : runsWith.c_str(), provider.ran.back().c_str(), what);
    TEST_ASSERT_EQUAL_MESSAGE(agents, provider.live(), what);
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

// An update that is refused or gets no answer costs no helper: it runs with the set-up as it was, and the next one tries again.
inline void test_an_update_that_fails_is_tried_again_and_loses_no_helper() {
  for (int status : {400, 429, 500, 0}) {
    providers::antForgetIds();
    Host h;
    h.server = "https://a.example.test/mcp", h.helper("first");
    h.provider.updateStatus = status;
    h.server = "https://b.example.test/mcp", h.runsWith = "https://a.example.test/mcp";
    h.helper("refused"), h.helper("refused again");
    TEST_ASSERT_EQUAL(3, h.provider.agentRequests);
    TEST_ASSERT_TRUE(LogCapture::contains(status ? "anthropic: update agent HTTP" : "anthropic: update agent: no response"));
    h.provider.updateStatus = 200;
    h.runsWith.clear();
    h.helper("taken");
  }
}

// Two models are two agents: a change reaches each at its own next helper, and one never stands for the other.
inline void test_each_models_agent_is_kept_up_to_date() {
  Host h;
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
  TEST_ASSERT_EQUAL(asked, h.provider.agentRequests);
}

// Over the Cumulo router no connector rides an agent, so there is nothing to bring up to date and no request for it.
inline void test_over_the_router_an_agent_is_used_as_it_is() {
  Host h;
  h.helper("made");
  providers::antForgetIds();
  h.routed = true;
  const int asked = h.provider.agentRequests;
  h.helper("used");
  TEST_ASSERT_EQUAL(asked, h.provider.agentRequests);
}

inline void run() {
  RUN_TEST(test_an_update_that_fails_is_tried_again_and_loses_no_helper);
  RUN_TEST(test_each_models_agent_is_kept_up_to_date);
  RUN_TEST(test_over_the_router_an_agent_is_used_as_it_is);
  RUN_TEST(test_a_changed_connector_reaches_the_next_helper);
  RUN_TEST(test_an_unchanged_set_up_is_used_as_it_is_and_a_change_across_a_restart_is_seen);
}
}  // namespace con1
