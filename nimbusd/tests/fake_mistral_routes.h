#pragma once
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "nimbus/harness/http.h"

// FakeMistralRoutes (lane E2-C1) - answers Mistral by PATH, not by order: a connector discovery
// sweep (the list, then each connector's three credentials scopes) interleaves with the verify's
// model-list read on the engine thread, so an ordered script would pin an incidental order.
// Every fixture is made up. Thread-safe: the engine thread sends, the test thread reads.
struct FakeMistralRoutes : agent::HttpTransport {
  std::string listing = R"({"items":[],"pagination":{"next_cursor":null,"page_size":4}})";
  int listStatus = 200;   // 0: a transport failure
  // "<connector>/<scope>" -> a credentials answer; anything else answers with no account.
  std::map<std::string, std::string> creds;
  std::string models = R"({"data":[]})";

  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err) override {
    std::lock_guard<std::mutex> lk(mu_);
    seen_.push_back(req);
    const std::string& p = req.path;
    out.status = 200;
    if (p.find("/v1/models") == 0) {
      out.body = models;
    } else if (p == "/v1/whoami") {   // lane E2-C2: the sweep's first request (made-up names)
      if (listStatus == 0) {
        err = "scripted transport error";
        out.status = 0;
        return false;
      }
      out.body = R"({"organization":{"id":"o1","name":"Made-up Org"},"workspace":{"id":"w1","name":"Made-up Space"}})";
    } else if (p.find("/v1/connectors?") == 0) {
      if (listStatus == 0) {
        err = "scripted transport error";
        out.status = 0;
        return false;
      }
      out.status = listStatus;
      out.body = listing;
    } else if (p.find("/credentials") != std::string::npos) {
      const size_t a = std::string("/v1/connectors/").size();
      const std::string rest = p.substr(a, p.size() - a - std::string("/credentials").size());
      auto it = creds.find(rest);
      out.body = it != creds.end() ? it->second
                                   : std::string(R"({"credentials":[],"connector_preset_credentials_for_auth":[]})");
    } else {
      out.status = 404;
      out.body = R"({"detail":"Not Found"})";
    }
    return true;
  }
  std::vector<agent::HttpRequest> seen() {
    std::lock_guard<std::mutex> lk(mu_);
    return seen_;
  }
  size_t count(const char* pathPart) {
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (const auto& r : seen_) n += r.path.find(pathPart) != std::string::npos ? 1 : 0;
    return n;
  }

 private:
  std::mutex mu_;
  std::vector<agent::HttpRequest> seen_;
};

// One made-up account, shaped like Mistral's credentials answer.
inline std::string oneCredential(const char* name, const char* title) {
  return std::string(R"({"credentials":[{"name":")") + name + R"(","title":")" + title +
         R"(","authentication_type":"oauth2","scope":"user","status":{"status_type":"valid"},"is_default":true}],)"
         R"("connector_preset_credentials_for_auth":[]})";
}
