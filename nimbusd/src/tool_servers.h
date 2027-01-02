#pragma once
#include <ArduinoJson.h>

#include <algorithm>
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
#include "nimbus/orch/token_refusals.h"
#include "nimbus/orch/tool_registry.h"
#include "posix_platform.h"   // vclock
#include "public_https.h"
#include "signin_store.h"   // ServerToken

// tool_servers - a Virtual Nimbus calls the owner's tool servers itself (lane E2-SIGN1): the device's client
// (src/agent/connectors.cpp, tools_plain_connectors.cpp) over PublicHttps. The same portable parts, so the same names
// (mcp.<server>.<tool>), the same approval, the same limits, one server's list a message, the same rest after repeated
// failures and the same sentences. What differs:
//   * a call may take 20 s instead of 4: no other work waits for a connection here;
//   * a token the service no longer takes is renewed once, and a session it has dropped is opened anew once (both answers say
//     that nothing ran, so the call goes out again). Nothing goes out without the token of a sign-in there is;
//   * a list has 10 s in all, as a person's message waits for it, and every request ends when the daemon stops;
//   * the token a request went out with is cut out of what comes back: a server that repeats it gives it to no model.
// Engine thread, but for HostedAppLog, whose text the page reads.
namespace nimbusd {

// What the instance keeps of the tools of connected services (nimbus/orch/app_log.h), as the device's app_log_store.
class HostedAppLog {
 public:
  void setPath(const std::string& p) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = p;
    log_.load(hostedTextIO(path_).load(), hostedTextIO(toolsPath()).load());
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
  void accept(const std::string& server) {
    std::lock_guard<std::mutex> lk(mu_);
    log_.accept(server.c_str());
    write();
  }
  // What lane E2-ASK2's rule asks (hosted_apps.h).
  std::string sum(const std::string& server) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.sum(server.c_str());
  }
  std::vector<std::string> news(const std::string& server) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.news(server.c_str());
  }
  bool changed(const std::string& server) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.changed(server.c_str());
  }
  bool anyChanged() const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.anyChanged();
  }
  std::string otherList(const std::string& server) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.otherList(server.c_str());
  }
  char mark(const std::string& server, const std::string& tool) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.mark(server.c_str(), tool.c_str());
  }
  bool reads(const std::string& server, const std::string& tool) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.reads(server.c_str(), tool.c_str());
  }
  bool lets(const std::string& server, const std::string& tool, const std::vector<std::string>& ticked) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.lets(server.c_str(), tool.c_str(), ticked);
  }
  bool reading(const std::string& server, std::vector<std::string>& out) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.reading(server.c_str(), out);
  }
  std::vector<std::string> named(const std::string& server, bool given) const {
    std::lock_guard<std::mutex> lk(mu_);
    return log_.named(server.c_str(), given);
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
    if (path_.empty()) return;
    if (log_.owed) log_.owed = !hostedTextIO(path_).save(log_.text);
    if (!log_.owed && log_.toolsOwed) log_.toolsOwed = !hostedTextIO(toolsPath()).save(log_.tools());
  }
  std::string toolsPath() const { return path_.substr(0, path_.find_last_of('/') + 1) + nimbus::orch::AppLog::kToolsFile; }
  mutable std::mutex mu_;
  nimbus::orch::AppLog log_;
  std::string path_;
};

class ToolServers {
 public:
  static constexpr int kMaxToolsPerServer = 48;
  static constexpr int kMaxPages = 6;
  static constexpr uint32_t kDiscoverMs = 8000;
  static constexpr uint32_t kCallMs = 20000;
  static constexpr uint32_t kReadMs = 10000;   // for reading a list, all its requests together: a person's message waits for it

  struct Deps {
    std::function<std::vector<nimbus::orch::ConnectorInfo>()> connectors;
    // The token for a server, "" for none; `renew`: the service refused the last one.
    std::function<ServerToken(const nimbus::orch::ConnectorInfo&, bool renew)> bearer;
    std::function<bool()> attended;   // a person's own message runs
    // Lane E2-CURC. An AI provider runs this server's tools, and its list could not be read since he gave it: no request carries
    // it (`unread` true, once a start). False: it was read, or the entry is gone or has another address.
    std::function<void(const std::string& name, bool unread)> unread;
    // ...and it has tools that change something, which stand here now: a routine does not get them.
    std::function<void(const nimbus::orch::ConnectorInfo& c)> changes;
    HostedAppLog* log = nullptr;
    nimbus::orch::TokenRefusals* refusals = nullptr;   // what each answer says of the token (lane E2-CURB)
    uint32_t callMs = kCallMs, readMs = kReadMs;   // a test's are shorter
  };
  explicit ToolServers(Deps d) : d_(std::move(d)) {}

  // Before a turn (lane E2-CURC): every server whose list is not read yet is asked for it once, and no other one after half of
  // the time one may take; the rest with the next turn. One left out of the first turn after an update would be one that worked
  // before it. `alone`: nobody wrote (a routine): only those whose tools an AI provider runs, the others run for a person alone.
  void syncAll(nimbus::orch::ToolRegistry& reg, bool alone) {
    const uint32_t from = vclock::steadyMs();
    pass_ = ++passes_;
    while (vclock::steadyMs() - from <= d_.readMs / 2 && !gDaemonStop && sync(reg, alone)) {}
    pass_ = 0;
  }
  // The tools of a server that is gone, changed or no longer approved leave, and at most one server whose list is not read yet
  // is asked for it. False: there was none to ask.
  bool sync(nimbus::orch::ToolRegistry& reg, bool alone = false) {
    namespace mc = nimbus::orch::mcp;
    const std::vector<nimbus::orch::ConnectorInfo> want = wanted();
    dropGone(reg, want);
    const int at = nextToAsk(want, alone, vclock::steadyMs());
    nameUnread(reg, want);
    if (at < 0) return false;
    readIn(reg, want[size_t(at)]);
    return true;
  }
  // A call names a tool that is not here: the list of its server is read in the call, when it is not read yet (one server, and
  // not again within 30 s but for a button he `pressed`; none when nobody wrote). "": that list is read now, or no server of his
  // has such a tool. Else why none of its tools can be called now (as on the device: connectors::mcp::reach).
  std::string reach(nimbus::orch::ToolRegistry& reg, const std::string& tool, bool pressed = false) {
    namespace mc = nimbus::orch::mcp;
    const std::vector<nimbus::orch::ConnectorInfo> want = wanted();
    dropGone(reg, want);
    const bool attended = pressed || (d_.attended && d_.attended());
    const uint32_t now = vclock::steadyMs();
    std::vector<mc::ListAsk> asks(want.size());
    for (size_t i = 0; i < want.size(); ++i) {
      asks[i] = askOf(want, want[i], now);
      asks[i].waits = attended && mc::namesToolOf(mc::slugifyServer(want[i].name), tool) && mc::listAskedInCall(asks[i], now, pressed);
    }
    const int at = mc::nextListToAsk(asks, now);
    if (at >= 0) readIn(reg, want[size_t(at)]);
    for (const nimbus::orch::ConnectorInfo& c : want) {
      const auto s = servers_.find(mc::slugifyServer(c.name));
      if (s == servers_.end() || s->second.read || !mc::namesToolOf(s->first, tool)) continue;
      return attended ? mc::listUnreadError(s->second.why, c.name, s->second.rest.cooldownRemaining(vclock::steadyMs())) : kNotAutomated;
    }
    return std::string();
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
    if (!d_.attended || !d_.attended()) return ToolResult::fail(kNotAutomated);
    const std::vector<nimbus::orch::ConnectorInfo> want = wanted();   // looked at now: a no he said since counts
    const nimbus::orch::ConnectorInfo* c = find(want, slug);
    if (!c) return ToolResult::fail(mc::nextStepError(mc::ErrorKind::Connect, slug, "server not configured or not approved"));
    Server& s = servers_[slug];
    const uint32_t now = vclock::steadyMs();
    last_ = Last{};
    if (!s.rest.allow(now))
      return ToolResult::fail(mc::coolingDownError(c->name, s.rest.cooldownRemaining(now) / 1000));
    std::string argsJson;
    serializeJson(args, argsJson);
    const Answer a = send(*c, s, mc::buildToolsCall(tool, argsJson));
    mc::CallToolResult out = mc::callOutcome(a.r.sent, a.r.kind, a.r.status, a.r.contentType, a.r.body, c->name);
    last_ = {a.r.sent && !mc::refusedUnread(a.r.status), a.r.sent && !out.unsure};
    // What the turn had read before this call was written (lane E2-ASK1), as on the device: none the service refused unread.
    if (last_.sent && d_.log && agent::plain::dispatchAfterOutside()) d_.log->ran(slug, tool);
    if (out.ok) s.rest.onSuccess();
    else if (a.missing != ServerToken::Why::Ended) s.rest.onFailure(vclock::steadyMs());   // the server itself has no fault in that
    hide(out.ok ? out.text : out.errorMsg, a.token);
    return told(out, a.missing, c->name);
  }

  // Of the last call: whether it went out, and whether the server answered it.
  struct Last {
    bool sent = false, answered = false;
  };
  const Last& last() const { return last_; }
  void forgetLast() { last_ = Last{}; }

 private:
  static constexpr const char* kNotAutomated = "External tools are turned off during automated turns.";
  struct Server {
    std::string url, session;
    bool read = false;
    bool given = false;   // an AI provider runs its reading tools
    bool passing = false, missed = false;   // the last failure to read its list may pass by itself; there was one
    bool told = false;                      // Deps::unread was told of it
    uint32_t askedMs = 0, pass = 0;         // when it was asked last, and in which pass of syncAll
    nimbus::orch::mcp::ErrorKind why = nimbus::orch::mcp::ErrorKind::Connect;   // what the last try to read its list ended in
    nimbus::orch::mcp::CircuitBreaker rest;
  };

  // Fail-closed (orch::deviceAsks): a server of his that this instance calls itself, approved; or one he gave to an AI provider,
  // for its list and for the calls that change something (lane E2-ASK2). Switched on, with an address.
  std::vector<nimbus::orch::ConnectorInfo> wanted() const {
    std::vector<nimbus::orch::ConnectorInfo> out;
    for (nimbus::orch::ConnectorInfo& c : d_.connectors())
      if (nimbus::orch::deviceAsks(c)) out.push_back(std::move(c));
    return out;
  }
  static bool given(const nimbus::orch::ConnectorInfo& c) { return !c.deviceDialed && !c.ownOnly; }
  static const nimbus::orch::ConnectorInfo* find(const std::vector<nimbus::orch::ConnectorInfo>& all, const std::string& slug) {
    for (const nimbus::orch::ConnectorInfo& c : all)
      if (nimbus::orch::mcp::slugifyServer(c.name) == slug) return &c;
    return nullptr;
  }

  void dropGone(nimbus::orch::ToolRegistry& reg, const std::vector<nimbus::orch::ConnectorInfo>& want) {
    for (auto it = servers_.begin(); it != servers_.end();) {
      const nimbus::orch::ConnectorInfo* c = find(want, it->first);
      if (c && c->url == it->second.url) {
        ++it;
        continue;
      }
      (void)reg.removeByPrefix("mcp." + it->first + ".");
      tellUnread(it->first, false);
      it = servers_.erase(it);
    }
  }
  // A request names the tools of a list not read yet as they were when it was read last (as on the device: reconcileAndPick).
  void nameUnread(nimbus::orch::ToolRegistry& reg, const std::vector<nimbus::orch::ConnectorInfo>& want) const {
    for (const nimbus::orch::ConnectorInfo& c : want) {
      const std::string slug = nimbus::orch::mcp::slugifyServer(c.name);
      const auto s = servers_.find(slug);
      if (d_.log && find(want, slug) == &c && (s == servers_.end() || !s->second.read)) reg.setUnread(slug, d_.log->named(slug, given(c)));
    }
  }
  void tellUnread(const std::string& name, bool unread) const {
    if (d_.unread) d_.unread(name, unread);
  }
  // The list of `c` could not be read. He is told once, of one an AI provider runs: when that will not pass by itself, or the
  // second time.
  void notRead(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& slug) {
    s.rest.onFailure(vclock::steadyMs());
    s.askedMs = nimbus::orch::mcp::askedAt(vclock::steadyMs());   // it rests from now on, however long it hung (mc::listAskedInCall)
    const bool lasts = s.missed || !s.passing, known = d_.log && d_.log->known(slug);
    s.missed = true;
    if (s.given && lasts && !known && !s.told) tellUnread(c.name, s.told = true);
  }
  // The list of `c`, read, and its tools put in the registry.
  void readIn(nimbus::orch::ToolRegistry& reg, const nimbus::orch::ConnectorInfo& c) {
    namespace mc = nimbus::orch::mcp;
    const uint32_t now = vclock::steadyMs();
    const std::string slug = mc::slugifyServer(c.name);
    Server& s = servers_[slug];
    (void)s.rest.allow(now);
    s.askedMs = mc::askedAt(now);
    s.pass = pass_;
    std::vector<mc::ToolDef> tools;
    mc::ErrorKind why = mc::ErrorKind::None;
    if (!readList(c, s, tools, why)) {
      std::fprintf(stderr, "[nimbusd] mcp: the tools of %s could not be read (%d)\n", slug.c_str(), int(why));
      s.why = why == mc::ErrorKind::None ? mc::ErrorKind::Connect : why;
      return notRead(c, s, slug);
    }
    if (d_.log) d_.log->listRead(slug, tools);
    tellUnread(c.name, s.told = false);
    for (mc::ToolDef& t : tools)
      if (t.description.empty()) t.description = slug + " tool";
    if (s.given)   // what only reads runs at the AI provider; here stands what changes something
      tools.erase(std::remove_if(tools.begin(), tools.end(), [&](const mc::ToolDef& t) {   // as on the device: one that says so only now stays here
        return t.mark == mc::ToolMark::Reads && (!d_.log || d_.log->mark(slug, t.name) == 'r');
      }), tools.end());
    (void)reg.removeByPrefix("mcp." + slug + ".");
    mc::registerServerTools(reg, slug, tools,
                            [this](const std::string& server, const std::string& tool, ArduinoJson::JsonObjectConst a,
                                   const nimbus::orch::Principal& who) { return call(server, tool, a, who); });
    if (s.given && !tools.empty() && d_.changes) d_.changes(c);
    s.read = true;
    s.rest.onSuccess();
    std::fprintf(stderr, "[nimbusd] mcp: %s ready (%d tools)\n", slug.c_str(), int(tools.size()));
  }
  // The place in `want` of the one server to ask for its list now, -1 for none.
  int nextToAsk(const std::vector<nimbus::orch::ConnectorInfo>& want, bool alone, uint32_t now) {
    std::vector<nimbus::orch::mcp::ListAsk> asks(want.size());
    for (size_t i = 0; i < want.size(); ++i) {
      const nimbus::orch::mcp::ListAsk ask = askOf(want, want[i], now);   // for each: dropGone forgets only what it knows
      if (!alone || given(want[i])) asks[i] = ask;
    }
    return nimbus::orch::mcp::nextListToAsk(asks, now);
  }
  // Is the list of `c` still to be read, and when was it asked for last?
  nimbus::orch::mcp::ListAsk askOf(const std::vector<nimbus::orch::ConnectorInfo>& want, const nimbus::orch::ConnectorInfo& c, uint32_t now) {
    const std::string slug = nimbus::orch::mcp::slugifyServer(c.name);
    if (find(want, slug) != &c) return {};   // its tools would have the names of an earlier entry's (orch::connectorSetError)
    Server& s = servers_[slug];   // as many as he can store (ConnectorsStore::kMaxConnectors), as on the device
    s.url = c.url;
    s.read = s.read && s.given == given(c) && (!d_.log || d_.log->known(slug));   // approved anew since: read anew
    s.given = given(c);
    return {!s.read && (!pass_ || s.pass != pass_) && s.rest.cooldownRemaining(now) == 0, s.askedMs};
  }
  // What the model reads of a call.
  static nimbus::orch::ToolResult told(const nimbus::orch::mcp::CallToolResult& out, ServerToken::Why missing, const std::string& name) {
    using nimbus::orch::ToolResult;
    if (missing == ServerToken::Why::Ended)
      return ToolResult::fail("The sign-in at " + name + " has ended, so nothing was sent. It works again once the owner presses "
                              "Sign in again on its card (under Connected apps).");
    if (missing == ServerToken::Why::Away)
      return ToolResult::fail("The sign-in service of " + name + " did not answer, so nothing was sent. A later try may work.");
    if (out.ok && !out.isError) return ToolResult::ok(out.text);
    if (out.ok) return ToolResult::fail(out.text.empty() ? "the tool reported an error" : out.text);
    ToolResult failed = ToolResult::fail(out.errorMsg);
    failed.unsure = out.unsure;
    return failed;
  }

  // What a request brought, the token it went out with, and why it did not go out for the want of one.
  struct Answer {
    PublicResponse r;
    std::string token;
    ServerToken::Why missing = ServerToken::Why::None;
  };
  // The time several requests have together.
  struct Until {
    explicit Until(uint32_t ms) : from(vclock::steadyMs()), all(ms) {}
    uint32_t left() const {
      const uint32_t gone = vclock::steadyMs() - from;
      return gone < all && !gDaemonStop ? all - gone : 0;
    }
    uint32_t from, all;
  };

  // `token` out of `text`. One of a few characters stands in any text: left alone.
  static void hide(std::string& text, const std::string& token) {
    if (token.size() < 8) return;
    for (size_t at = text.find(token); at != std::string::npos; at = text.find(token, at)) text.replace(at, token.size(), "[token]");
  }

  // One call; where the server forgot the session, once more in a new one.
  Answer send(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body) {
    Answer a, fresh;
    exchange(c, s, body, d_.callMs, a, /*opening=*/false);
    if (nimbus::orch::mcp::sessionGone(a.r.status, !s.session.empty()) && open(c, s, nullptr, Until(d_.readMs), fresh))
      exchange(c, s, body, d_.callMs, a, /*opening=*/false);
    return a;
  }

  // One request; a refused token is renewed once.
  void exchange(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body, uint32_t timeoutMs, Answer& a,
                bool opening = true) {
    request(c, s, body, timeoutMs, a);
    if (d_.refusals && a.missing == ServerToken::Why::None) d_.refusals->answered(c.name, c.url, a.token, a.r.status, opening);
  }
  void request(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body, uint32_t timeoutMs, Answer& a) {
    for (bool renew : {false, true}) {
      const ServerToken t = d_.bearer ? d_.bearer(c, renew) : ServerToken();
      a.missing = t.missing;
      if (t.missing != ServerToken::Why::None) {
        a.r = PublicResponse{};
        return;
      }
      if (renew && t.token.empty()) return;
      a.token = t.token;
      PublicRequest q;
      q.method = "POST";
      q.url = c.url;
      q.timeoutMs = timeoutMs;
      q.stop = &gDaemonStop;
      q.whole = nimbus::orch::mcp::holdsAnswer;
      q.headers = {{"Content-Type", "application/json"},
                   {"Accept", "application/json, text/event-stream"},
                   {"MCP-Protocol-Version", nimbus::orch::mcp::kProtocolVersion}};
      if (!t.token.empty()) q.headers.push_back({"Authorization", "Bearer " + t.token});
      if (!s.session.empty()) q.headers.push_back({"Mcp-Session-Id", s.session});
      q.body = body;
      http_.exec(q, a.r);
      hide(a.r.body, t.token);
      if (!a.r.session.empty()) s.session = a.r.session;
      if (a.r.status != 401) return;
    }
  }

  // For reading the list only: a second try after a passing failure, within `until`.
  void twice(const nimbus::orch::ConnectorInfo& c, Server& s, const std::string& body, const Until& until, Answer& a) {
    namespace mc = nimbus::orch::mcp;
    for (int attempt = 0; attempt < 2; ++attempt) {
      const uint32_t left = until.left();
      if (left == 0) return timeUp(a);
      exchange(c, s, body, std::min(kDiscoverMs, left), a);
      const PublicResponse& r = a.r;
      const bool good = r.status >= 200 && r.status < 300 && r.kind == mc::ErrorKind::None;
      if (good || a.missing != ServerToken::Why::None || r.notPublic ||
          !(r.status == 0 || r.status >= 500 || mc::isRetryable(r.kind, r.status)) || attempt == 1)
        return;
      static std::minstd_rand rng{std::random_device{}()};
      const uint32_t pause = mc::retryDelayMs(mc::RetryConfig{}, attempt, uint32_t(rng()));
      if (pause >= until.left()) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(pause));
    }
  }
  static void timeUp(Answer& a) {
    a.r = PublicResponse{};
    a.r.kind = nimbus::orch::mcp::ErrorKind::Timeout;
  }

  // initialize and its notification. `out`: what the server offers (null: not asked for).
  bool open(const nimbus::orch::ConnectorInfo& c, Server& s, nimbus::orch::mcp::InitializeResult* out, const Until& until,
            Answer& a) {
    namespace mc = nimbus::orch::mcp;
    s.session.clear();
    twice(c, s, mc::buildInitialize("nimbus", ""), until, a);
    if (mc::isTransportError(a.r.kind) || a.missing != ServerToken::Why::None) return false;
    const mc::InitializeResult ir = mc::parseInitialize(a.r.status, a.r.contentType, a.r.body, c.name);
    if (out) *out = ir;
    if (!ir.ok) return false;
    Answer n;
    if (const uint32_t left = until.left()) exchange(c, s, mc::buildInitializedNotification(), std::min(kDiscoverMs, left), n);
    return true;
  }

  // No answer in time, a server that is out of order or has no room for now, a sign-in service that is silent: not a refusal.
  static bool mayPass(const Answer& a, nimbus::orch::mcp::ErrorKind parsed) {
    namespace mc = nimbus::orch::mcp;
    if (a.missing != ServerToken::Why::None) return a.missing == ServerToken::Why::Away;
    return !a.r.notPublic && (a.r.status == 429 || mc::isRetryable(a.r.kind, a.r.status) || mc::isRetryable(parsed, a.r.status));
  }
  // All of it or nothing: half a list would read as another one than the owner approved.
  bool readList(const nimbus::orch::ConnectorInfo& c, Server& s, std::vector<nimbus::orch::mcp::ToolDef>& tools,
                nimbus::orch::mcp::ErrorKind& why) {
    namespace mc = nimbus::orch::mcp;
    const Until until(d_.readMs);
    Answer a;
    mc::InitializeResult ir;
    s.passing = false;
    if (!open(c, s, &ir, until, a)) {
      s.passing = mayPass(a, ir.error);
      why = a.missing != ServerToken::Why::None ? mc::ErrorKind::Unauthorized : mc::isTransportError(a.r.kind) ? a.r.kind : ir.error;
      return false;
    }
    std::string cursor;
    for (int page = 0; ir.hasTools && page < kMaxPages; ++page) {
      twice(c, s, mc::buildToolsList(cursor), until, a);
      const mc::ToolsListResult lr = mc::isTransportError(a.r.kind) ? mc::ToolsListResult()
                                                                    : mc::parseToolsList(a.r.status, a.r.contentType, a.r.body, c.name);
      if (!lr.ok) {
        why = mc::isTransportError(a.r.kind) ? a.r.kind : lr.error;
        s.passing = mayPass(a, lr.error);
        return false;
      }
      const size_t dropped = mc::appendToolsWithinBudget(tools, lr.tools, size_t(kMaxToolsPerServer));
      if (dropped)
        std::fprintf(stderr, "[nimbusd] mcp: %s offers more than %d tools, %d left out\n", c.name.c_str(), kMaxToolsPerServer,
                     int(dropped));
      if (lr.nextCursor.empty() || tools.size() >= size_t(kMaxToolsPerServer)) break;
      cursor = lr.nextCursor;
    }
    for (mc::ToolDef& t : tools)
      for (std::string* text : {&t.description, &t.inputSchemaJson}) hide(*text, a.token);   // one the JSON had written otherwise
    return true;
  }

  Deps d_;
  Last last_;
  PublicHttps http_;
  std::map<std::string, Server> servers_;   // by the name its tools carry
  uint32_t pass_ = 0, passes_ = 0;          // the pass of syncAll that runs (0: none), and how many there were
};

}  // namespace nimbusd
