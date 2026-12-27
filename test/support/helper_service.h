#pragma once
// helper_service (lane E2-SUB1): every provider's service in one scripted transport, for the tests of what a helper is given and
// what comes back of it: the job engine's (test_plain_helper_files) and the hosted daemon's (nimbusd/tests/test_engine2_sub1.cpp).
// It answers what starts a run, and what runs inside its one POST. Every request is kept as it goes out.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "nimbus/harness/http.h"

namespace helper_table {

struct Service : agent::HttpTransport {
  struct Sent {
    std::string method, host, path, body;
    agent::HeaderList headers;
    size_t maxResponseBytes = 0;
    uint32_t timeoutMs = 0;
  };
  std::vector<Sent> all;
  std::map<std::string, int> refuse;   // host -> status of its answers
  std::string mistralSays;             // the text of its next answer with status 400, once
  // A test's own answers, asked first: true when it answered (a status of 0 is a request without an answer).
  std::function<bool(const Sent&, agent::HttpResponse&)> first;

  bool exec(const agent::HttpRequest& q, agent::HttpResponse& out, std::string& err) override {
    all.push_back({q.method, q.host, q.path, agent::materializeBody(q), q.headers, q.maxResponseBytes, q.timeoutMs});
    out = agent::HttpResponse();
    out.status = 200;
    if (first && first(all.back(), out)) return out.status || (err = "no response", false);
    if (refuse.count(q.host)) return out.status = refuse[q.host], out.body = "{\"error\":{\"message\":\"no\"}}", true;
    if (q.host == "api.mistral.ai" && !mistralSays.empty()) {
      out.status = 400, out.body = "{\"message\":\"" + mistralSays + "\"}";
      return mistralSays.clear(), true;
    }
    if (q.path.find("/events") != std::string::npos) out.body = "{\"data\":[]}";
    else if (q.path == "/v1/environments") out.body = "{\"id\":\"env_1\"}";
    else if (q.path.find("/v1/agents") == 0) out.body = "{\"id\":\"agent_1\",\"version\":1}";
    else if (q.path == "/v1/sessions") out.body = "{\"id\":\"sess_1\"}";
    else if (q.path == "/v1/responses") out.body = "{\"id\":\"resp_1\"}";
    else if (q.path == "/v1/conversations") out.body = R"({"conversation_id":"c","outputs":[{"type":"message.output","content":"done"}],"usage":{}})";
    else if (q.path.find("/messages") != std::string::npos) out.body = R"({"content":[{"type":"text","text":"done"}],"stop_reason":"end_turn"})";
    else out.body = R"({"choices":[{"message":{"content":"done"},"finish_reason":"stop"}]})";
    return true;
  }
  // The request that starts a run: the last with a body that names a task.
  std::string start() const {
    for (size_t i = all.size(); i-- > 0;)
      if (all[i].body.find("BEGIN-TASK") != std::string::npos) return all[i].body;
    return std::string();
  }
};

}  // namespace helper_table
