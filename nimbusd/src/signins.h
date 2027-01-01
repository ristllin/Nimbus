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
                                                        conns.signedIn(name, url);
                                                      }}) {
    store_.setPath(file);
  }

  SigninFlow& flow() { return flow_; }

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

  // The token `c` is called with, "" for none. `renew`: the service refused the one given before. May ask the sign-in
  // service for a new one, so never on the HTTP thread.
  std::string bearer(const nimbus::orch::ConnectorInfo& c, bool renew = false) {
    const std::string pasted = conns_.bearerForName(c.name);
    if (!pasted.empty()) return renew ? std::string() : pasted;
    std::lock_guard<std::mutex> one(renewMu_);   // one refresh at a time: a service may take a second one for theft
    Signin s;
    if (!store_.get(c.name, c.url, s) || s.ended) return std::string();
    const bool over = s.accessUntil != 0 && vclock::epoch() + kEarlySec >= s.accessUntil;
    if (!renew && !over) return s.access;
    return refresh(c.name, s);
  }

 private:
  static constexpr uint64_t kEarlySec = 60;

  static std::string addressOf(const ConnectorsStore& conns, const std::string& name) {
    for (const nimbus::orch::ConnectorInfo& c : conns.parsed())
      if (c.name == name && c.kind == "mcp") return c.url;
    return std::string();
  }

  std::string refresh(const std::string& name, const Signin& was) {
    Signin now = was;
    if (was.refresh.empty()) {   // a sign-in without one lasts as long as its token
      now.ended = true;
      (void)store_.replace(name, was, now);
      return std::string();
    }
    PublicResponse r;
    http_.exec(SigninFlow::tokenRequest(was, {{"grant_type", "refresh_token"}, {"refresh_token", was.refresh}}), r);
    const auto tok = nimbus::orch::mcp::oauth::parseTokenResponse(r.body);
    if (r.status >= 200 && r.status < 300 && SigninFlow::take(tok, now))
      return store_.replace(name, was, now) ? now.access : std::string();
    // The specification's two words for "this sign-in is over" (RFC 6749, 5.2); anything else may pass.
    if ((r.status == 400 || r.status == 401) && (tok.error == "invalid_grant" || tok.error == "invalid_client")) {
      now = was;
      now.ended = true;
      now.access.clear();
      (void)store_.replace(name, was, now);
    }
    return std::string();
  }

  ConnectorsStore& conns_;
  SigninStore store_;
  PublicHttps http_;
  std::mutex renewMu_;
  SigninFlow flow_;   // last: its thread uses the others
};

}  // namespace nimbusd
