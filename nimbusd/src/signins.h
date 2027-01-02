#pragma once
#include <mutex>
#include <string>

#include "connectors_store.h"
#include "signin_flow.h"
#include "signin_store.h"

// signins - the browser sign-ins of this Virtual Nimbus (lane E2-SIGN1): the flow, what is kept of it, and the token a
// request goes out with. A pasted token of a connector comes before its sign-in, as on the device; signing in takes the
// pasted one away, and pasting one ends the sign-in, so there is one of them at a time.
namespace nimbusd {

class Signins {
 public:
  struct View {
    bool any = false;     // somebody signed in here for this connector
    bool ended = false;   // ... and the service has taken it back
    std::string who;
  };

  Signins(ConnectorsStore& conns, const std::string& file, const std::string& instance)
      : conns_(conns), flow_(store_, SigninFlow::Deps{instance,
                                                      [&conns](const std::string& name) { return addressOf(conns, name); },
                                                      [&conns](const std::string& name, const std::string& url) {
                                                        return conns.signedIn(name, url);
                                                      }}) {
    store_.setPath(file);
  }

  SigninFlow& flow() { return flow_; }
  // A sign-in for this connector is open now.
  bool at(const std::string& name) {
    const SigninFlow::Status s = flow_.status();
    using P = SigninFlow::Phase;
    return s.name == name && (s.phase == P::Preparing || s.phase == P::Consent || s.phase == P::Finishing);
  }

  // After every change of the connectors: a sign-in whose connector is gone, has another address or a pasted token is dropped.
  void prune() {
    const auto cs = conns_.parsed();
    store_.keepOnly([&cs](const std::string& name, const std::string& url) {
      for (const nimbus::orch::ConnectorInfo& c : cs)
        if (c.name == name) return c.kind == "mcp" && c.url == url && !c.hasToken;
      return false;
    });
  }

  View view(const nimbus::orch::ConnectorInfo& c) const {
    Signin s;
    View v;
    if (!store_.get(c.name, c.url, s)) return v;
    v.any = true;
    v.ended = s.ended;
    v.who = s.who;
    return v;
  }

  // The token that is there for `c` now, pasted or from a sign-in, "" for none. Asks nobody, so any thread.
  std::string held(const nimbus::orch::ConnectorInfo& c) const {
    if (c.nameTaken) return std::string();
    const std::string pasted = conns_.bearerForName(c.name);
    Signin s;
    return !pasted.empty() || !store_.get(c.name, c.url, s) ? pasted : s.access;
  }

  // The token `c` is called with, and why there is none although somebody signed in. `renew`: the service refused the one given
  // before. May ask the sign-in service for a new one, so never on the HTTP thread.
  ServerToken token(const nimbus::orch::ConnectorInfo& c, bool renew = false) {
    if (c.nameTaken) return ServerToken();   // the pasted one is the entry's that stands before it
    const std::string pasted = conns_.bearerForName(c.name);
    if (!pasted.empty()) return ServerToken{renew ? std::string() : pasted};
    std::lock_guard<std::mutex> one(renewMu_);   // one refresh at a time: a service may take a second one for theft
    Signin s;
    if (!store_.get(c.name, c.url, s)) return ServerToken();
    if (s.ended) return none(ServerToken::Why::Ended);
    const bool over = s.accessUntil != 0 && vclock::epoch() + kEarlySec >= s.accessUntil;
    if (!renew && !over) return ServerToken{s.access};
    return refresh(c.name, s);
  }
  std::string bearer(const nimbus::orch::ConnectorInfo& c, bool renew = false) { return token(c, renew).token; }

 private:
  static constexpr uint64_t kEarlySec = 60;
  static constexpr uint32_t kRefreshMs = 10000;   // a person's message, or a call, waits for it

  static std::string addressOf(const ConnectorsStore& conns, const std::string& name) {
    for (const nimbus::orch::ConnectorInfo& c : conns.parsed())
      if (c.name == name && c.kind == "mcp") return c.url;
    return std::string();
  }

  static ServerToken none(ServerToken::Why why) { return ServerToken{std::string(), why}; }

  // Never cut by the daemon's stop: a service that had taken the old refresh token would leave the sign-in dead.
  ServerToken refresh(const std::string& name, const Signin& was) {
    using Why = ServerToken::Why;
    Signin now = was;
    if (was.refresh.empty()) {   // a sign-in without one lasts as long as its token
      now.ended = true;
      (void)store_.replace(name, was, now);
      return none(Why::Ended);
    }
    PublicRequest q = SigninFlow::tokenRequest(was, {{"grant_type", "refresh_token"}, {"refresh_token", was.refresh}});
    q.timeoutMs = kRefreshMs;
    PublicResponse r;
    http_.exec(q, r);
    const auto tok = nimbus::orch::mcp::oauth::parseTokenResponse(r.body);
    if (r.status >= 200 && r.status < 300 && SigninFlow::take(tok, now))
      return store_.replace(name, was, now) ? ServerToken{now.access} : none(Why::Away);   // changed meanwhile: the next request sees it
    // The specification's two words for "this sign-in is over" (RFC 6749, 5.2); anything else may pass.
    if ((r.status != 400 && r.status != 401) || (tok.error != "invalid_grant" && tok.error != "invalid_client")) return none(Why::Away);
    now = was;
    now.ended = true;
    now.access.clear();
    (void)store_.replace(name, was, now);
    return none(Why::Ended);
  }

  ConnectorsStore& conns_;
  SigninStore store_;
  PublicHttps http_;
  std::mutex renewMu_;
  SigninFlow flow_;   // last: its thread uses the others
};

}  // namespace nimbusd
