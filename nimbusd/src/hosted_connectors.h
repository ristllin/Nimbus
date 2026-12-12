#pragma once
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>

#include "nimbus/harness/http.h"
#include "nimbus/harness/plain/connectors.h"

// hosted_connectors - lane E2-C2 on a Virtual Nimbus: connector_tools and connector_call through the daemon's own
// HTTP client (the same agent::HttpTransport its discovery sweep uses), with the shared rules of
// nimbus/harness/plain/connectors.h. The request runs whole at open() with timeoutMs set to what is left of the
// call's 20 s deadline; the answer is then handed to the reader in 1 KB pieces (the daemon holds it, the device
// never does: the device streams it off its socket).
namespace nimbusd {

struct HostedConnectorParts {
  agent::HttpTransport* http = nullptr;
  std::function<std::string()> key;   // the Mistral key ("" none)
  std::function<bool(nimbus::orch::ConnectorRegistry&)> snapshot;
  std::function<void(const std::function<void(nimbus::orch::ConnectorRegistry&)>&)> update;
  std::function<void()> requestSweep;
  std::function<bool(const std::string& provider)> overBudget;
  std::string host = "api.mistral.ai";
};

inline uint32_t hostedSteadyMs() {
  return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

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
  d.io.pace = [] {};   // the engine thread is not watched by a task watchdog
  d.io.open = [p, ans](const std::string& method, const std::string& path, const std::string& body, uint32_t deadline) {
    ans->raw.clear();
    ans->at = 0;
    const std::string key = p.key ? p.key() : std::string();
    const int32_t left = (int32_t)(deadline - hostedSteadyMs());
    if (!p.http || key.empty() || left <= 0) return false;
    agent::HttpRequest req;
    req.method = method;
    req.host = p.host;
    req.path = path;
    req.body = body;
    req.timeoutMs = (uint32_t)left;
    req.headers.push_back({"Authorization", "Bearer " + key});
    req.headers.push_back({"Accept", "application/json"});
    if (!body.empty()) req.headers.push_back({"Content-Type", "application/json"});
    agent::HttpResponse resp;
    std::string err;
    if (!p.http->exec(req, resp, err) || resp.status == 0) return false;
    ans->raw = "HTTP/1.1 " + std::to_string(resp.status) + " X\r\n";
    for (const auto& h : resp.headers) ans->raw += h.first + ": " + h.second + "\r\n";
    ans->raw += "\r\n" + resp.body;
    return true;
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
