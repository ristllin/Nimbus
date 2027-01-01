#pragma once
#include <ArduinoJson.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "hosted_fold.h"   // hostedTextIO
#include "nimbus/harness/plain/rails.h"   // dispatchAfterOutside
#include "nimbus/orch/app_log.h"
#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/mcp_client.h"
#include "nimbus/orch/mcp_resilience.h"
#include "nimbus/orch/tool_registry.h"
#include "posix_platform.h"   // vclock
#include "public_https.h"

// tool_servers - a Virtual Nimbus calls the owner's tool servers itself (lane E2-SIGN1): the device's client
// (src/agent/connectors.cpp, tools_plain_connectors.cpp) over PublicHttps. The same portable parts, so the same names
// (mcp.<server>.<tool>), the same approval, the same limits, one server's list a message, the same rest after repeated
// failures and the same sentences. What differs:
//   * a call may take 20 s instead of 4: no other work waits for a connection here;
//   * a token the service no longer takes is renewed once, and a session it has dropped is opened anew once (both answers say
//     that nothing ran, so the call goes out again).
// Engine thread, but for HostedAppLog, whose text the page reads.
namespace nimbusd {

// What the instance keeps of the tools of connected services (nimbus/orch/app_log.h), as the device's app_log_store.
class HostedAppLog {
 public:
  void setPath(const std::string& p) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = p;
    log_.text = hostedTextIO(path_).load();
    log_.wholeLines();
  }
  void listRead(const std::string& server, const std::vector<nimbus::orch::mcp::ToolDef>& tools) {
    const std::string sum = nimbus::orch::mcp::toolListSum(tools);
    std::lock_guard<std::mutex> lk(mu_);
    if (log_.listRead(server.c_str(), tools, sum))
      std::fprintf(stderr, "[nimbusd] mcp: %s has other tools than when it was approved\n", server.c_str());
    write();
  }
  void approvals(const std::vector<nimbus::orch::ConnectorInfo>& now) {
    std::lock_guard<std::mutex> lk(mu_);
    log_.approvals(now);
    write();
  }
  bool known(const std::string& server) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.known(server.c_str());
  }
  void ran(const std::string& server, const std::string& tool) {
    std::lock_guard<std::mutex> lk(mu_);
    log_.ran(uint32_t(vclock::epoch() / 86400), server.c_str(), tool.c_str());
    write();
  }
  std::string says() const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.says;
  }

 private:
  void write() {
    if (log_.owed && !path_.empty()) log_.owed = !hostedTextIO(path_).save(log_.text);
  }
  mutable std::mutex mu_;
  nimbus::orch::AppLog log_;
  std::string path_;
};

class ToolServers {
 public:
  static constexpr int kMaxServers = 6;
  static constexpr int kMaxToolsPerServer = 48;
  static constexpr int kMaxPages = 6;
  static constexpr uint32_t kDiscoverMs = 8000;
  static constexpr uint32_t kCallMs = 20000;

  struct Deps {
    std::function<std::vector<nimbus::orch::ConnectorInfo>()> connectors;
    // The token for a server, "" for none; `renew`: the service refused the last one.
    std::function<std::string(const nimbus::orch::ConnectorInfo&, bool renew)> bearer;
    std::function<bool()> attended;   // a person's own message runs
    HostedAppLog* log = nullptr;
  };
  explicit ToolServers(Deps d) : d_(std::move(d)) {}

  // Before a person's message: the tools of a server that is gone, changed or no longer approved leave, and at most one
  // server whose list is not read yet is asked for it.
  void sync(nimbus::orch::ToolRegistry& reg) {
    namespace mc = nimbus::orch::mcp;
    const std::vector<nimbus::orch::ConnectorInfo> want = wanted();
    for (auto it = servers_.begin(); it != servers_.end();) {
      const nimbus::orch::ConnectorInfo* c = find(want, it->first);
      if (c && c->url == it->second.url) {
        ++it;
        continue;
      }
      (void)reg.removeByPrefix("mcp." + it->first + ".");
      it = servers_.erase(it);
    }
    const uint32_t now = vclock::steadyMs();
    std::vector<mc::ListAsk> asks(want.size());
    for (size_t i = 0; i < want.size(); ++i) {
      const std::string slug = mc::slugifyServer(want[i].name);
      if (!servers_.count(slug) && servers_.size() >= size_t(kMaxServers)) {
        std::fprintf(stderr, "[nimbusd] mcp: more than %d tool servers, %s is left out\n", kMaxServers, slug.c_str());
        continue;
      }
      Server& s = servers_[slug];
      s.url = want[i].url;
      s.read = s.read && (!d_.log || d_.log->known(slug));   // approved anew since: read anew
      asks[i] = {!s.read && s.rest.cooldownRemaining(now) == 0, s.askedMs};
    }
    const int at = mc::nextListToAsk(asks, now);
    if (at < 0) return;
    const nimbus::orch::ConnectorInfo& c = want[size_t(at)];
    const std::string slug = mc::slugifyServer(c.name);
    Server& s = servers_[slug];
    (void)s.rest.allow(now);
    s.askedMs = now | 1;
    std::vector<mc::ToolDef> tools;
    mc::ErrorKind why = mc::ErrorKind::None;
    if (!readList(c, s, tools, why)) {
      s.rest.onFailure(vclock::steadyMs());
      std::fprintf(stderr, "[nimbusd] mcp: the tools of %s could not be read (%d)\n", slug.c_str(), int(why));
      return;
    }
    if (d_.log) d_.log->listRead(slug, tools);
    for (mc::ToolDef& t : tools)
      if (t.description.empty()) t.description = slug + " tool";
    (void)reg.removeByPrefix("mcp." + slug + ".");
    mc::registerServerTools(reg, slug, tools,
                            [this](const std::string& server, const std::string& tool, ArduinoJson::JsonObjectConst a,
                                   const nimbus::orch::Principal& who) { return call(server, tool, a, who); });
    s.read = true;
    s.rest.onSuccess();
    std::fprintf(stderr, "[nimbusd] mcp: %s ready (%d tools)\n", slug.c_str(), int(tools.size()));
  }

  // The owner's servers he has not said yes to yet.
  std::vector<std::string> waiting() const {
    std::vector<std::string> out;
    for (const nimbus::orch::ConnectorInfo& c : d_.connectors())
      if (c.kind == "mcp" && c.enabled && c.deviceDialed && !c.approved && !c.url.empty()) out.push_back(c.name);
    return out;
  }

  nimbus::orch::ToolResult call(const std::string& slug, const std::string& tool, ArduinoJson::JsonObjectConst args,
                                const nimbus::orch::Principal& who) {
    namespace mc = nimbus::orch::mcp;
    using nimbus::orch::ToolResult;
    if (!who.perms().writeOwn) return ToolResult::fail("This tool needs an approved account with write access.");
    if (!d_.attended || !d_.attended()) return ToolResult::fail("External tools are turned off during automated turns.");
    const std::vector<nimbus::orch::ConnectorInfo> want = wanted();   // looked at now: a no he said since counts
    const nimbus::orch::ConnectorInfo* c = find(want, slug);
    if (!c) return ToolResult::fail(mc::nextStepError(mc::ErrorKind::Connect, slug, "server not configured or not approved"));
    Server& s = servers_[slug];
    const uint32_t now = vclock::steadyMs();
    if (!s.rest.allow(now))
      return ToolResult::fail("MCP server " + c->name + " is cooling down after repeated failures, for about " +
                              std::to_string(s.rest.cooldownRemaining(now) / 1000) + " more seconds.");
    std::string argsJson;
    serializeJson(args, argsJson);
    PublicResponse r;
    exchange(*c, s, mc::buildToolsCall(tool, argsJson), kCallMs, r);
    if (r.status == 404 && !s.session.empty() && open(*c, s, nullptr, r))   // it forgot the session: a new one, once
      exchange(*c, s, mc::buildToolsCall(tool, argsJson), kCallMs, r);
    // What the turn had read before this call was written (lane E2-ASK1), as on the device.
    if (r.sent && d_.log && agent::plain::dispatchAfterOutside()) d_.log->ran(slug, tool);
    if (mc::isTransportError(r.kind)) {
      s.rest.onFailure(vclock::steadyMs());
      return ToolResult::fail(mc::nextStepError(r.kind, c->name));
    }
    const mc::CallToolResult out = mc::parseCallTool(r.status, r.contentType, r.body, c->name);
    if (out.ok) s.rest.onSuccess();
    else s.rest.onFailure(vclock::steadyMs());
    if (!out.ok) return ToolResult::fail(out.errorMsg);
    if (out.isError) return ToolResult::fail(out.text.empty() ? "the tool reported an error" : out.text);
    return ToolResult::ok(out.text);
  }

 private:
  struct Server {
    std::string url, session;
    bool read = false;
    uint32_t askedMs = 0;
    nimbus::orch::mcp::CircuitBreaker rest;
  };

  // Fail-closed: only an approved server of his that this instance calls itself, switched on, with an address.
  std::vector<nimbus::orch::ConnectorInfo> wanted() const {
    std::vector<nimbus::orch::ConnectorInfo> out;
    for (nimbus::orch::ConnectorInfo& c : d_.connectors())
      if (c.kind == "mcp" && c.enabled && c.deviceDialed && c.approved && !c.url.empty()) out.push_back(std::move(c));
    return out;
  }
  static const nimbus::orch::ConnectorInfo* find(const std::vector<nimbus::orch::ConnectorInfo>& all, const std::string& slug) {
    for (const nimbus::orch::ConnectorInfo& c : all)
      if (nimbus::orch::mcp::slugifyServer(c.name) == slug) return &c;
    return nullptr;
  }

  // One request; a refused token is renewed once.
  void exchange(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body, uint32_t timeoutMs,
                PublicResponse& r) {
    for (bool renew : {false, true}) {
      const std::string token = d_.bearer ? d_.bearer(c, renew) : std::string();
      if (renew && token.empty()) return;
      PublicRequest q;
      q.method = "POST";
      q.url = c.url;
      q.timeoutMs = timeoutMs;
      q.headers = {{"Content-Type", "application/json"},
                   {"Accept", "application/json, text/event-stream"},
                   {"MCP-Protocol-Version", nimbus::orch::mcp::kProtocolVersion}};
      if (!token.empty()) q.headers.push_back({"Authorization", "Bearer " + token});
      if (!s.session.empty()) q.headers.push_back({"Mcp-Session-Id", s.session});
      q.body = body;
      http_.exec(q, r);
      if (!r.session.empty()) s.session = r.session;
      if (r.status != 401) return;
    }
  }

  // For reading the list only: a second try after a passing failure.
  void twice(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body, PublicResponse& r) {
    namespace mc = nimbus::orch::mcp;
    for (int attempt = 0; attempt < 2; ++attempt) {
      exchange(c, s, body, kDiscoverMs, r);
      const bool good = r.status >= 200 && r.status < 300 && r.kind == mc::ErrorKind::None;
      if (good || r.notPublic || !(r.status == 0 || r.status >= 500 || mc::isRetryable(r.kind, r.status)) || attempt == 1) return;
      static std::minstd_rand rng{std::random_device{}()};
      std::this_thread::sleep_for(std::chrono::milliseconds(mc::retryDelayMs(mc::RetryConfig{}, attempt, uint32_t(rng()))));
    }
  }

  // initialize and its notification. `out`: what the server offers (null: not asked for).
  bool open(const nimbus::orch::ConnectorInfo& c, Server& s, nimbus::orch::mcp::InitializeResult* out, PublicResponse& r) {
    namespace mc = nimbus::orch::mcp;
    s.session.clear();
    twice(c, s, mc::buildInitialize("nimbus", ""), r);
    if (mc::isTransportError(r.kind)) return false;
    const mc::InitializeResult ir = mc::parseInitialize(r.status, r.contentType, r.body, c.name);
    if (out) *out = ir;
    if (!ir.ok) return false;
    PublicResponse n;
    exchange(c, s, mc::buildInitializedNotification(), kDiscoverMs, n);
    return true;
  }

  bool readList(const nimbus::orch::ConnectorInfo& c, Server& s, std::vector<nimbus::orch::mcp::ToolDef>& tools,
                nimbus::orch::mcp::ErrorKind& why) {
    namespace mc = nimbus::orch::mcp;
    PublicResponse r;
    mc::InitializeResult ir;
    if (!open(c, s, &ir, r)) {
      why = mc::isTransportError(r.kind) ? r.kind : ir.error;
      return false;
    }
    std::string cursor;
    for (int page = 0; ir.hasTools && page < kMaxPages; ++page) {
      twice(c, s, mc::buildToolsList(cursor), r);
      const mc::ToolsListResult lr = mc::isTransportError(r.kind) ? mc::ToolsListResult()
                                                                  : mc::parseToolsList(r.status, r.contentType, r.body, c.name);
      if (!lr.ok) {
        why = mc::isTransportError(r.kind) ? r.kind : lr.error;
        return false;
      }
      const size_t dropped = mc::appendToolsWithinBudget(tools, lr.tools, size_t(kMaxToolsPerServer));
      if (dropped)
        std::fprintf(stderr, "[nimbusd] mcp: %s offers more than %d tools, %d left out\n", c.name.c_str(), kMaxToolsPerServer,
                     int(dropped));
      if (lr.nextCursor.empty() || tools.size() >= size_t(kMaxToolsPerServer)) break;
      cursor = lr.nextCursor;
    }
    return true;
  }

  Deps d_;
  PublicHttps http_;
  std::map<std::string, Server> servers_;   // by the name its tools carry
};

}  // namespace nimbusd
