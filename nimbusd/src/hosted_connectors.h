#pragma once
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <ArduinoJson.h>

#include "nimbus/harness/http.h"
#include "nimbus/harness/plain/connectors.h"
#include "posix_platform.h"   // vclock::steadyMs

// hosted_connectors - lane E2-C2 on a Virtual Nimbus: connector_tools and connector_call through the daemon's own
// HTTP client (the same agent::HttpTransport its discovery sweep uses), with the shared rules of
// nimbus/harness/plain/connectors.h. The request runs whole at open() with timeoutMs set to what is left of the
// call's 20 s deadline; the answer is then handed to the reader in 1 KB pieces (the daemon holds it, the device
// never does: the device streams it off its socket).
namespace nimbusd {

// Lane E2-HST1 (item 112): one Check of a found account the page asked for, until the engine thread takes it up (an answer may
// run there meanwhile).
struct CheckWish {
  std::string connector, cred;
  bool operator==(const CheckWish& o) const { return connector == o.connector && cred == o.cred; }
};
// The wished account in the list as the page reads it (the registry's served JSON): of a connector in use, as the check itself
// asks (DiscoveryExtras::askCheck). Null: not there.
inline ArduinoJson::JsonObject wishedAccount(ArduinoJson::JsonDocument& served, const CheckWish& w) {
  for (ArduinoJson::JsonObject c : served["connectors"].as<ArduinoJson::JsonArray>()) {
    if (w.connector != (c["name"] | "") || !(c["active"] | false)) continue;
    for (ArduinoJson::JsonObject a : c["accounts"].as<ArduinoJson::JsonArray>())
      if (w.cred == (a["cred"] | "")) return a;
  }
  return ArduinoJson::JsonObject();
}
// The served list with each wished account being checked already.
inline std::string checksAsWished(const std::string& served, const std::vector<CheckWish>& wishes) {
  ArduinoJson::JsonDocument d;
  if (wishes.empty() || deserializeJson(d, served)) return served;
  for (const CheckWish& w : wishes)
    if (ArduinoJson::JsonObject a = wishedAccount(d, w)) a["checking"] = true;
  std::string out;
  serializeJson(d, out);
  return out;
}

struct HostedConnectorParts {
  agent::HttpTransport* http = nullptr;
  std::function<std::string()> key;   // the Mistral key ("" none)
  std::function<bool(nimbus::orch::ConnectorRegistry&)> snapshot;
  std::function<void(const std::function<void(nimbus::orch::ConnectorRegistry&)>&)> update;
  std::function<void()> requestSweep;
  std::function<bool(const std::string& provider)> overBudget;
  std::string host = "api.mistral.ai";
};

// The most bytes of one answer the daemon reads (the device streams any size; the owner's calendar answered 593 KB).
constexpr size_t kHostedConnectorAnswerMax = 8u * 1024u * 1024u;

inline uint32_t hostedSteadyMs() { return uint32_t(vclock::steadyMs()); }   // the daemon's one clock

inline agent::plain::ConnectorToolDeps hostedConnectorDeps(const HostedConnectorParts& p) {
  struct Answer {
    std::string raw;
    size_t at = 0;
  };
  auto ans = std::make_shared<Answer>();
  agent::plain::ConnectorToolDeps d;
  d.snapshot = p.snapshot;
  d.update = p.update;
  d.requestSweep = p.requestSweep;
  d.overBudget = p.overBudget;
  d.log = [](const std::string& line) { std::fprintf(stderr, "[nimbusd] connectors: %s\n", line.c_str()); };
  d.io.nowMs = hostedSteadyMs;
  d.io.idle = [] {};
  d.io.pace = nullptr;   // the engine thread is not watched by a task watchdog
  d.io.open = [p, ans](const std::string& method, const std::string& path, const std::string& body,
                       uint32_t deadline) -> agent::plain::ConnectorOpen {
    ans->raw.clear();
    ans->at = 0;
    const std::string key = p.key ? p.key() : std::string();
    const int32_t left = (int32_t)(deadline - hostedSteadyMs());
    if (!p.http || key.empty() || left <= 0) return agent::plain::ConnectorOpen::Busy;
    agent::HttpRequest req;
    req.method = method;
    req.host = p.host;
    req.path = path;
    req.body = body;
    req.timeoutMs = (uint32_t)left;
    req.maxResponseBytes = kHostedConnectorAnswerMax;   // ruling 158 A6: an answer's bytes are bounded here too
    agent::HeaderList errHeaders;                       // ... and an error's limit headers reach the reader
    req.errHeaders = &errHeaders;
    req.errHeaderPrefix = "";
    req.headers.push_back({"Authorization", "Bearer " + key});
    req.headers.push_back({"Accept", "application/json"});
    if (!body.empty()) req.headers.push_back({"Content-Type", "application/json"});
    agent::HttpResponse resp;
    std::string err;
    if (!p.http->exec(req, resp, err) || resp.status == 0) return agent::plain::ConnectorOpen::NoConnect;
    for (const auto& h : resp.headers) errHeaders.push_back(h);   // a transport that fills them (the tests' fake)
    ans->raw.reserve(64 + resp.body.size());
    ans->raw = "HTTP/1.1 " + std::to_string(resp.status) + " X\r\n";
    for (const auto& h : errHeaders) ans->raw += h.first + ": " + h.second + "\r\n";
    ans->raw += "\r\n";
    ans->raw.append(resp.body);
    return agent::plain::ConnectorOpen::Sent;
  };
  d.io.read = [ans](char* dst, size_t want) -> int {
    if (ans->at >= ans->raw.size()) return -1;
    const size_t n = std::min(want, ans->raw.size() - ans->at);
    std::memcpy(dst, ans->raw.data() + ans->at, n);
    ans->at += n;
    return (int)n;
  };
  d.io.close = [ans] {
    ans->raw.clear();
    ans->at = 0;
  };
  return d;
}

}  // namespace nimbusd
