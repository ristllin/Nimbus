#pragma once
// A provider's session that answers page after page (lane E2-EVP1), for the suites that look at an Anthropic agent through the
// real antPoll.
#include <unity.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "fake_provider_deps.h"
#include "nimbus/harness/providers.h"

namespace harness_test {

// The provider pages the list, oldest first. A session of `events`, `perPage` in an answer; what the device asked, and how
// much it was sent.
struct PagedSession : agent::HttpTransport {
  std::vector<std::string> events;
  size_t perPage = 4;
  int failAt = 0;   // the n-th request fails, 1-based
  int behind = 0;   // so many content requests get a list without the last `hidden` events
  size_t hidden = 0;
  std::vector<std::string> asked;
  size_t bytes = 0;
  static std::string message(const std::string& text) {
    return "{\"type\":\"agent.message\",\"content\":[{\"type\":\"text\",\"text\":\"" + text + "\"}]}";
  }
  static std::string tool(const char* name) { return std::string("{\"type\":\"agent.tool_use\",\"name\":\"") + name + "\"}"; }
  static std::string idle(const char* why) { return std::string("{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"") + why + "\"}}"; }
  static std::string joined(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& e : v) out += (out.empty() ? "" : ",") + e;
    return out;
  }
  std::string answer(const std::string& path) {
    if (path.find("/v1/files") == 0) return "{\"data\":[]}";
    if (path.find("/events") == std::string::npos) return "{\"usage\":{\"input_tokens\":7,\"output_tokens\":3}}";
    if (path.find("order=desc&limit=10") != std::string::npos) {   // only the types it asks for
      const bool said = path.find("types[]=agent.message") != std::string::npos;
      std::vector<std::string> newest;
      for (auto e = events.rbegin(); e != events.rend() && newest.size() < 10; ++e)
        if (e->find(said ? "\"agent.message\"" : "\"session.") != std::string::npos) newest.push_back(*e);
      return "{\"data\":[" + joined(newest) + "],\"next_page\":\"p+/10=\"}";
    }
    TEST_ASSERT_TRUE_MESSAGE(path.find("&limit=1000") != std::string::npos, "the page size is asked for, not left to the provider");
    const size_t mark = path.find("&page=p%2B%2F");   // the cursor "p+/<n>=": a value for a query, encoded
    const size_t from = mark == std::string::npos ? 0 : (size_t)std::atoi(path.c_str() + mark + 13);
    const size_t there = events.size() - (behind-- > 0 ? hidden : 0);
    const size_t end = std::min(there, from + perPage);
    return "{\"data\":[" + joined({events.begin() + (long)from, events.begin() + (long)end}) + "],\"next_page\":" +
           (end < there ? "\"p+/" + std::to_string(end) + "=\"" : "null") + "}";
  }
  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err) override {
    asked.push_back(req.path);
    if (failAt == (int)asked.size()) {
      err = "cut";
      return false;
    }
    out.status = 200;
    out.body = answer(req.path);
    bytes += out.body.size();
    return true;
  }
};
inline agent::ResultEnvelope lookAtPages(PagedSession& s, agent::FabricErr want = agent::FabricErr::Ok) {
  static FakeProviderDeps d;
  auto pd = d.contract();
  pd.http = &s;
  s.asked.clear();
  s.bytes = 0;
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)want, (int)agent::providers::antPoll(pd, "anthropic:sesn_long", env));
  return env;
}

}  // namespace harness_test
