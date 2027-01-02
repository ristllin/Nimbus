#pragma once
// service_stand_in - a made-up service on 127.0.0.1 for the tests of lane E2-SIGN1: its tool server (tools.service.com/mcp)
// and its sign-in service (login.service.com/tenant), as the MCP authorization specification describes the two. Every request
// of PublicHttps comes here while nimbusd::testProviderBase() names it, with the host in front of the path. It checks what a
// client has to send, hands out tokens that are good once or for a while, and counts.
#include <atomic>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <ArduinoJson.h>

#include "daemon_http.h"
#include "loopback_server.h"
#include "nimbus/util/b64url.h"
#include "nimbus/util/sha256.h"
#include "posix_platform.h"

namespace ndtest {

class ServiceStandIn {
 public:
  // What the service does differently, per test.
  bool sendsIss = true;
  bool registers = true;
  bool plainOnly = false;
  bool longLived = false;            // no refresh token, and the access token says no end
  bool down = false;                 // the sign-in service answers 503
  bool forgetsSessions = false;      // the next tool call finds its session gone
  std::string resource = "https://tools.service.com/mcp";
  std::string issuerInMeta = "https://login.service.com/tenant";
  std::string tokenUrl = "https://login.service.com/token";
  std::string allowUrl = "https://login.service.com/allow";
  std::string registerAuth = "none";   // what the registration settles on
  std::string extraTool;             // one more tool, after a while
  uint32_t lifeSec = 3600;
  std::atomic<int> quietMs{0};       // a tool runs, and its answer takes this long
  std::string says = "PAGE-MARKER the garden plan";   // a tool's answer

  ServiceStandIn() {
    fd_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    if (bind(fd_, (sockaddr*)&a, sizeof a) != 0 || listen(fd_, 16) != 0 || getsockname(fd_, (sockaddr*)&a, &len) != 0) return;
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port));
    th_ = std::thread([this] { serve(); });
  }
  ~ServiceStandIn() {
    stop_ = true;
    th_.join();
    close(fd_);
    nimbusd::testProviderBase().clear();
  }

  // The person presses Allow on the service's page: what comes back with the browser.
  std::map<std::string, std::string> allow(const std::string& go) {
    std::lock_guard<std::mutex> lk(mu_);
    std::map<std::string, std::string> q = form(go.substr(go.find('?') + 1));
    Code c;
    c.client = q["client_id"];
    c.challenge = q["code_challenge"];
    c.resource = q["resource"];
    c.redirect = q["redirect_uri"];
    const std::string code = "SECRET-code-" + std::to_string(++n_);
    codes_[code] = c;
    asked_ = q;
    std::map<std::string, std::string> back{{"state", q["state"]}, {"code", code}};
    if (sendsIss) back["iss"] = "https://login.service.com/tenant";
    return back;
  }
  std::map<std::string, std::string> asked() { return locked(asked_); }   // the last authorize address, read
  std::vector<std::string> seen() { return locked(seen_); }               // "<method> <host and path>" of each request
  int count(const std::string& what) {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    for (const std::string& s : seen_) n += s.find(what) != std::string::npos ? 1 : 0;
    return n;
  }
  std::vector<std::string> calls() { return locked(calls_); }             // the tools that ran, and with what
  std::vector<std::string> wrongs() { return locked(wrongs_); }           // what a client must not do
  void answersCalls(const std::string& status) {                          // a tool call gets this status and nothing runs; "": as usual
    std::lock_guard<std::mutex> lk(mu_);
    callStatus_ = status;
  }
  // Beside it stand open ones, no sign-in, at cal<name>.service.com/mcp, each with the tool `Book-table`. Reading a list there takes this
  // many seconds of the clock (the tests', which moves), and comes to nothing while they are down.
  std::atomic<int> openListS{0};
  std::atomic<bool> openDown{false};
  void openTools(const std::string& tools) {                              // ... or with these instead
    std::lock_guard<std::mutex> lk(mu_);
    openTools_ = tools;
  }
  void addTool(const std::string& tool) {                                 // from now on its list has this one too
    std::lock_guard<std::mutex> lk(mu_);
    extraTool = "," + tool;
  }
  void forgetTokens() {                                                   // the access tokens given so far end now
    std::lock_guard<std::mutex> lk(mu_);
    access_.clear();
  }
  void endSignin() {                                                      // the person took the access back at the service
    std::lock_guard<std::mutex> lk(mu_);
    access_.clear();
    refresh_.clear();
  }

 private:
  struct Code {
    std::string client, challenge, resource, redirect;
  };
  template <class T>
  T locked(const T& v) {
    std::lock_guard<std::mutex> lk(mu_);
    return v;
  }
  static std::string plain(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
      if (s[i] == '%' && i + 2 < s.size()) out += char(std::strtoul(s.substr(i + 1, 2).c_str(), nullptr, 16)), i += 2;
      else out += s[i] == '+' ? ' ' : s[i];
    }
    return out;
  }
  static std::map<std::string, std::string> form(const std::string& s) {
    std::map<std::string, std::string> out;
    for (size_t at = 0; at < s.size();) {
      const size_t end = s.find('&', at) == std::string::npos ? s.size() : s.find('&', at);
      const std::string pair = s.substr(at, end - at);
      const size_t eq = pair.find('=');
      if (eq != std::string::npos) out[pair.substr(0, eq)] = plain(pair.substr(eq + 1));
      at = end + 1;
    }
    return out;
  }
  static std::string json(const std::string& status, const std::string& body, std::vector<std::string> more = {}) {
    more.push_back("Content-Type: application/json");
    return response("HTTP/1.1 " + status, more, body);
  }
  static std::string header(const std::string& req, const std::string& name) {
    const size_t at = req.find("\r\n" + name + ": ");
    if (at == std::string::npos || at > req.find("\r\n\r\n")) return std::string();
    const size_t from = at + name.size() + 4;
    return req.substr(from, req.find("\r\n", from) - from);
  }

  void serve() {
    while (!stop_) {
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, 50) <= 0) continue;
      const int c = accept(fd_, nullptr, nullptr);
      if (c < 0) continue;
      timeval tv{5, 0};
      setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      std::string req;
      char buf[4096];
      while (req.size() < requestSize(req)) {
        const ssize_t got = recv(c, buf, sizeof buf, 0);
        if (got <= 0) break;
        req.append(buf, size_t(got));
      }
      const size_t ran = calls().size();
      const std::string out = answer(req);
      for (int i = 0; i < quietMs / 10 && calls().size() > ran && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
      (void)send(c, out.data(), out.size(), 0);
      close(c);
    }
  }

  std::string answer(const std::string& req) {
    std::lock_guard<std::mutex> lk(mu_);
    const size_t a = req.find(' '), b = req.find(' ', a + 1);
    const std::string method = req.substr(0, a), path = req.substr(a + 2, b - a - 2);
    const std::string body = req.substr(req.find("\r\n\r\n") + 4);
    seen_.push_back(method + " " + path);
    if (path == "tools.service.com/mcp") return tools(req, body);
    if (path.find("cal") == 0 && path.find(".service.com/mcp") != std::string::npos) return open(path.substr(0, path.find('.')), body);
    if (path == "tools.service.com/.well-known/oauth-protected-resource/mcp")
      return json("200 OK", "{\"resource\":\"" + resource +
                                R"(","authorization_servers":["https://login.service.com/tenant"],"scopes_supported":["read","write"]})");
    if (path.find("login.service.com/") == 0 && down) return json("503 Service Unavailable", "{}");
    if (path == "login.service.com/.well-known/oauth-authorization-server/tenant") return service();
    if (path == "login.service.com/register") return enroll(body);
    if (path == "login.service.com/token") return token(req, body);
    return json("404 Not Found", "{}");
  }
  std::string service() const {
    return json("200 OK", "{\"issuer\":\"" + issuerInMeta + R"(","authorization_endpoint":")" + allowUrl + R"(","token_endpoint":")" +
                              tokenUrl + "\"," + (registers ? R"("registration_endpoint":"https://login.service.com/register",)" : "") +
                              "\"code_challenge_methods_supported\":[\"" + (plainOnly ? "plain" : "S256") +
                              R"("],"scopes_supported":["read","write","offline_access"],"token_endpoint_auth_methods_supported":[")" +
                              registerAuth + R"("],"authorization_response_iss_parameter_supported":)" + (sendsIss ? "true" : "false") + "}");
  }
  std::string enroll(const std::string& body) {
    JsonDocument d;
    (void)deserializeJson(d, body);
    if (std::string(d["redirect_uris"][0] | "") != "https://app.cumulo-nimbus.ai/connect/return" || d["redirect_uris"].size() != 1)
      wrongs_.push_back("registered another return address: " + body);
    const std::string id = "client-" + std::to_string(++n_);
    clients_.insert(id);
    const std::string secret = registerAuth == "none" ? "" : R"(,"client_secret":"SECRET-client","token_endpoint_auth_method":")" + registerAuth + "\"";
    return json("201 Created", "{\"client_id\":\"" + id + "\"" + secret + "}");
  }
  bool fits(const Code& c, std::map<std::string, std::string>& q, bool basic) const {
    const std::string proof = nimbus::b64::urlEncode(nimbus::crypto::Sha256::digest(q["code_verifier"]));
    return proof == c.challenge && q["redirect_uri"] == c.redirect && (basic || q["client_id"] == c.client) && clients_.count(c.client);
  }
  std::string token(const std::string& req, const std::string& body) {
    std::map<std::string, std::string> q = form(body);
    const bool basic = registerAuth == "client_secret_basic";
    if (registerAuth == "client_secret_post" && q["client_secret"] != "SECRET-client") return json("401 Unauthorized", R"({"error":"invalid_client"})");
    if (basic && (header(req, "Authorization").find("Basic ") != 0 || !q["client_secret"].empty() || !q["client_id"].empty()))
      return json("401 Unauthorized", R"({"error":"invalid_client"})");
    if (q["resource"] != resource) wrongs_.push_back("a token for another resource: " + q["resource"]);
    if (q["grant_type"] == "refresh_token") {
      if (!refresh_.erase(q["refresh_token"])) {
        if (!q["refresh_token"].empty()) ++reused_;
        return json("400 Bad Request", R"({"error":"invalid_grant"})");
      }
      return given();
    }
    const auto it = codes_.find(q["code"]);
    if (it == codes_.end()) return json("400 Bad Request", R"({"error":"invalid_grant"})");
    const Code c = it->second;
    codes_.erase(it);
    if (!fits(c, q, basic)) {
      wrongs_.push_back("the code's proof does not fit");
      return json("400 Bad Request", R"({"error":"invalid_grant"})");
    }
    return given();
  }
  std::string given() {
    const std::string n = std::to_string(++n_), at = "SECRET-access-" + n, rt = "SECRET-refresh-" + n;
    access_[at] = longLived ? 0 : nimbusd::vclock::epoch() + lifeSec;
    if (longLived) return json("200 OK", "{\"access_token\":\"" + at + R"(","token_type":"bearer"})");
    refresh_.insert(rt);
    return json("200 OK", "{\"access_token\":\"" + at + "\",\"refresh_token\":\"" + rt + "\",\"expires_in\":" + std::to_string(lifeSec) +
                              R"(,"token_type":"bearer","workspace_name":"Our Team <b>"})");
  }
  std::string open(const std::string& host, const std::string& body) {
    JsonDocument d;
    (void)deserializeJson(d, body);
    const std::string what = d["method"] | "";
    if (what == "initialize")
      return json("200 OK", R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"s","version":"1"}}})");
    if (what == "notifications/initialized") return json("202 Accepted", "");
    if (what == "tools/list") {
      if (openListS) (void)nimbusd::vclock::advance(uint64_t(openListS));
      if (openDown) return json("503 Service Unavailable", "{}");
      return json("200 OK", R"({"jsonrpc":"2.0","id":2,"result":{"tools":[)" + openTools_ + "]}}");
    }
    calls_.push_back(host + " " + std::string(d["params"]["name"] | ""));
    return json("200 OK", R"({"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"booked"}]}})");
  }
  std::string tools(const std::string& req, const std::string& body) {
    const std::string who = header(req, "Authorization");
    const auto it = who.find("Bearer ") == 0 ? access_.find(who.substr(7)) : access_.end();
    if (it == access_.end() || (it->second && it->second <= nimbusd::vclock::epoch()))
      return json("401 Unauthorized", "{}",
                  {"WWW-Authenticate: Bearer realm=\"x\", resource_metadata=\"https://tools.service.com/.well-known/oauth-protected-resource/mcp\", scope=\"read write\""});
    JsonDocument d;
    (void)deserializeJson(d, body);
    const std::string what = d["method"] | "";
    if (what == "initialize") {
      session_ = "session-" + std::to_string(++n_);
      return json("200 OK", R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"s","version":"1"}}})",
                  {"Mcp-Session-Id: " + session_});
    }
    if (what == "tools/call" && forgetsSessions) {
      forgetsSessions = false;
      session_.clear();
    }
    if (header(req, "Mcp-Session-Id") != session_) return json("404 Not Found", "{}");
    if (what == "notifications/initialized") return json("202 Accepted", "");
    if (what == "tools/list")
      return json("200 OK", R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"find","description":"Finds pages.","inputSchema":{"type":"object","properties":{"q":{"type":"string"}}},"annotations":{"readOnlyHint":true}},)"
                            R"({"name":"add","description":"Adds a page.","inputSchema":{"type":"object","properties":{}},"annotations":{"readOnlyHint":false}})" +
                                extraTool + "]}}");
    if (!callStatus_.empty()) return json(callStatus_, "{}");
    calls_.push_back(d["params"]["name"] | "");
    std::string args;
    serializeJson(d["params"]["arguments"], args);
    calls_.back() += args == "{}" ? std::string() : " " + args;
    JsonDocument a;
    a["jsonrpc"] = "2.0";
    a["id"] = 3;
    a["result"]["content"][0]["type"] = "text";
    a["result"]["content"][0]["text"] = says;
    std::string text;
    serializeJson(a, text);
    return json("200 OK", text);
  }

  std::mutex mu_;
  std::map<std::string, Code> codes_;
  std::map<std::string, uint64_t> access_;
  std::set<std::string> refresh_, clients_;
  std::map<std::string, std::string> asked_;
  std::vector<std::string> seen_, calls_, wrongs_;
  std::string session_, callStatus_;
  std::string openTools_ = R"({"name":"Book-table","description":"Books.","inputSchema":{"type":"object","properties":{"at":{"type":"string"}},"required":["at"]},"annotations":{"readOnlyHint":false}})";
  int n_ = 0, reused_ = 0;
  int fd_ = -1;
  std::atomic<bool> stop_{false};
  std::thread th_;
};

}  // namespace ndtest
