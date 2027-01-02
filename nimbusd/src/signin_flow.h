#pragma once
#include <ArduinoJson.h>
#include <sys/random.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nimbus/orch/key_shape.h"   // credentialCharsOk
#include "nimbus/orch/mcp_oauth.h"
#include "nimbus/util/b64url.h"
#include "posix_platform.h"   // vclock
#include "public_https.h"
#include "signin_store.h"

// signin_flow - signing in at a service in the person's browser, for a tool server of this Virtual Nimbus (lane E2-SIGN1).
//
// What the MCP authorization specification asks of a client, over PublicHttps only: the server says who signs people in
// (RFC 9728), that service describes itself (RFC 8414 or OpenID discovery), this instance registers itself there (RFC
// 7591), and the person's browser goes to its page with a PKCE challenge (S256), the server's resource name (RFC 8707) and
// a state. The browser comes back through one fixed page of Cumulo, which checks who is signed in there and hands code and
// state to this instance's own page; that posts them here.
//
// The state is 32 random bytes and, after a dot, this instance's id, which is how Cumulo's page finds it. It is good for ten
// minutes, once, for the one sign-in it was made for: a code comes back to the server and the service the sign-in began with
// and to no other (`iss`, RFC 9207, is compared when the service says it sends it). An answer with another state is refused
// and the sign-in under way stays as it was.
//
// One sign-in at a time. Its network steps run on a thread of their own, so the one HTTP thread never waits; a new start or a
// cancel ends the earlier one. Neither code, state, verifier nor token is logged, and status() gives out none but the address
// the browser goes to, to the signed-in page.
namespace nimbusd {

constexpr char kSigninReturn[] = "https://app.cumulo-nimbus.ai/connect/return";
constexpr int64_t kSigninLifeSec = 600;

class SigninFlow {
 public:
  struct Deps {
    std::string instance;   // this instance's id at Cumulo, "": not one of Cumulo's, no browser sign-in
    std::function<std::string(const std::string& name)> address;   // a connector's tool server, "" for none
    // Signed in: the store has it. "", or why it does not count after all (a line for the person): it is dropped then.
    std::function<std::string(const std::string& name, const std::string& url)> connected;
  };
  enum class Phase : uint8_t { Idle, Preparing, Consent, Finishing, Done, Failed };
  struct Status {
    Phase phase = Phase::Idle;
    std::string name, authorizeUrl, error, who;
    std::string at, server;   // the host of authorizeUrl, and of the tool server it is for
  };

  SigninFlow(SigninStore& store, Deps deps) : store_(store), deps_(std::move(deps)) {}
  ~SigninFlow() {
    std::unique_lock<std::mutex> lk(mu_);
    if (now_) now_->stop = true;
    idle_.wait(lk, [this] { return running_ == 0; });
  }
  SigninFlow(const SigninFlow&) = delete;
  SigninFlow& operator=(const SigninFlow&) = delete;

  // "" when the sign-in has begun, else why not.
  std::string begin(const std::string& name) {
    if (deps_.instance.empty()) return "Signing in with a browser works on a Virtual Nimbus that Cumulo runs, not here.";
    const std::string url = deps_.address ? deps_.address(name) : std::string();
    if (url.empty()) return "Signing in needs the service's web address first. Save it, then sign in.";
    if (!PublicUrl::parse(url).ok) return kNotPublicAddress;
    auto f = std::make_shared<Flow>();
    f->name = name;
    f->url = url;
    uint8_t rnd[32];
    if (!fill(rnd)) return kNoRandom;
    f->pkce = nimbus::orch::mcp::oauth::makePkce(rnd);
    if (!fill(rnd)) return kNoRandom;
    f->state = nimbus::b64::urlEncode(rnd, sizeof rnd) + "." + deps_.instance;
    std::lock_guard<std::mutex> lk(mu_);
    if (running_ >= kMaxRunning) return "The last sign-in is still ending. Try again in a minute.";
    if (now_) now_->stop = true;
    f->phase = Phase::Preparing;
    now_ = f;
    run(f, &SigninFlow::prepare);
    return std::string();
  }

  // What the browser brought back. "" when it belongs to the sign-in under way (status() tells how that goes), else why it
  // does not count; the one under way, if any, is untouched then.
  std::string finish(const std::string& state, const std::string& code, const std::string& iss, const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    const std::shared_ptr<Flow> f = now_;
    if (!f || f->phase != Phase::Consent || !same(f->state, state) || expired(*f))
      return "This sign-in is no longer open. It may have taken more than 10 minutes, or been used already. To connect the "
             "service, press Sign in again.";
    f->state.clear();   // one use
    f->authorizeUrl.clear();
    if (f->issSent && iss.empty()) return failed(*f, kWrongService);
    if (!iss.empty() && !sameIssuer(iss, f->issuer)) return failed(*f, kWrongService);
    if (!error.empty())
      return failed(*f, error == "access_denied"
                            ? "The service was not connected: access was declined on its page."
                            : "The service's own page ended the sign-in with an error. A later try may work.");
    if (code.empty() || code.size() > 4096) return failed(*f, kBadAnswer);
    f->code = code;
    f->phase = Phase::Finishing;
    run(f, &SigninFlow::exchange);
    return std::string();
  }

  void cancel() {
    std::lock_guard<std::mutex> lk(mu_);
    if (now_) now_->stop = true;
    now_.reset();
  }

  Status status() {
    std::lock_guard<std::mutex> lk(mu_);
    Status s;
    if (!now_) return s;
    if (now_->phase == Phase::Consent && expired(*now_)) {
      now_->state.clear();
      now_->authorizeUrl.clear();
      failed(*now_, "The sign-in was open for more than 10 minutes, so it ended. To connect the service, press Sign in again.");
    }
    s.phase = now_->phase;
    s.name = now_->name;
    s.authorizeUrl = now_->authorizeUrl;
    s.at = PublicUrl::parse(s.authorizeUrl).host;
    s.server = PublicUrl::parse(now_->url).host;
    s.error = now_->error;
    s.who = now_->who;
    return s;
  }

  // The device's words (src/agent/connectors.cpp phaseName): one page reads both.
  static const char* word(Phase p) {
    switch (p) {
      case Phase::Idle: return "idle";
      case Phase::Preparing: return "discovering";
      case Phase::Consent: return "awaiting-consent";
      case Phase::Finishing: return "finishing";
      case Phase::Done: return "connected";
      case Phase::Failed: return "failed";
    }
    return "idle";
  }

  // The token request's client proof, for the code and for a refresh.
  static PublicRequest tokenRequest(const Signin& s, std::vector<std::pair<std::string, std::string>> form) {
    namespace oa = nimbus::orch::mcp::oauth;
    PublicRequest q;
    q.method = "POST";
    q.url = s.tokenUrl;
    q.timeoutMs = 15000;
    q.headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}};
    if (s.basicAuth) {
      const std::string pair = oa::pctEncode(s.clientId) + ":" + oa::pctEncode(s.clientSecret);
      q.headers.push_back({"Authorization", "Basic " + base64(pair)});
    } else {
      form.push_back({"client_id", s.clientId});
      form.push_back({"client_secret", s.clientSecret});
    }
    form.push_back({"resource", s.resource});
    q.body = oa::formEncode(form);
    return q;
  }
  // An answer's tokens into `s`. False: nothing in it can be used.
  static bool take(const nimbus::orch::mcp::oauth::TokenResponse& tok, Signin& s) {
    if (!tok.ok || !usable(tok.accessToken) || !(tok.refreshToken.empty() || usable(tok.refreshToken))) return false;
    s.access = tok.accessToken;
    if (!tok.refreshToken.empty()) s.refresh = tok.refreshToken;
    s.accessUntil = tok.expiresIn > 0 ? vclock::epoch() + uint64_t(tok.expiresIn) : 0;
    s.ended = false;
    return true;
  }

 private:
  struct Flow {
    std::atomic<bool> stop{false};
    std::string name, url;
    nimbus::orch::mcp::oauth::Pkce pkce;
    Signin s;   // what the store gets at the end
    std::string issuer;
    bool issSent = false;
    // Below: under SigninFlow::mu_ once the flow is under way.
    Phase phase = Phase::Idle;
    std::string state, authorizeUrl, code, error, who;
    int64_t since = 0;
  };
  using FlowPtr = std::shared_ptr<Flow>;
  static constexpr int kMaxRunning = 3;

  static constexpr char kNotPublicAddress[] =
      "A Virtual Nimbus reaches only public web addresses that start with https://. This one is not.";
  static constexpr char kNoRandom[] = "The sign-in could not start. Try again in a minute.";
  static constexpr char kBadAnswer[] = "The service's answer could not be used, so it was not connected. To try again, press Sign in.";
  static constexpr char kWrongService[] =
      "The answer came from another sign-in service than the one this sign-in began with, so it was not used.";
  static constexpr char kUnreachable[] = "The service's sign-in could not be reached. A later try may work.";
  static constexpr char kNotOffered[] =
      "This service does not offer a sign-in that a Virtual Nimbus can use. If it gives you an access token (in its own "
      "settings), paste it in the token box instead.";
  static constexpr char kNotSecure[] =
      "This service's sign-in does not meet the security rules here, so it was not used. If the service gives you an access "
      "token, paste it in the token box instead.";
  static constexpr char kNoRegistration[] =
      "This service does not let a Virtual Nimbus register itself for a sign-in. If it gives you an access token (in its own "
      "settings), paste it in the token box instead.";

  static bool fill(uint8_t (&b)[32]) { return ::getentropy(b, sizeof b) == 0; }
  static bool usable(const std::string& tok) {
    return !tok.empty() && tok.size() <= 16384 && nimbus::orch::credentialCharsOk(tok);
  }
  static bool same(const std::string& a, const std::string& b) {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d = (unsigned char)(d | (a[i] ^ b[i]));
    return d == 0;
  }
  static std::string bare(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
  }
  static bool sameIssuer(const std::string& a, const std::string& b) { return !a.empty() && bare(a) == bare(b); }
  static bool expired(const Flow& f) { return vclock::steadySec() - f.since >= kSigninLifeSec; }
  static bool ok2xx(const PublicResponse& r) { return r.status >= 200 && r.status < 300; }
  static bool silent(const PublicResponse& r) { return (r.status == 0 && !r.notPublic) || r.status >= 500; }
  static bool unreachable(const PublicResponse& r) { return silent(r) || r.kind == nimbus::orch::mcp::ErrorKind::Timeout; }
  static std::string failed(Flow& f, const std::string& why) {
    f.phase = Phase::Failed;
    f.error = why;
    return std::string();
  }
  static std::string base64(const std::string& in) {
    static constexpr char kA[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
      const size_t n = in.size() - i < 3 ? in.size() - i : 3;
      uint32_t v = 0;
      for (size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? uint8_t(in[i + k]) : 0);
      for (size_t k = 0; k < 4; ++k) out += k <= n ? kA[v >> (18 - 6 * k) & 63] : '=';
    }
    return out;
  }

  // mu_ held. The step works on the flow's own fields, which nothing else reads while it runs, and sets the outcome under mu_.
  void run(const FlowPtr& f, void (SigninFlow::*step)(Flow&)) {
    ++running_;
    std::thread([this, f, step] {
      (this->*step)(*f);
      std::lock_guard<std::mutex> lk(mu_);
      --running_;
      idle_.notify_all();
    }).detach();
  }
  void end(Flow& f, Phase p, const std::string& error = std::string()) {
    std::lock_guard<std::mutex> lk(mu_);
    f.phase = p;
    f.error = error;
    f.since = vclock::steadySec();
  }

  // --- before the browser goes ---
  void prepare(Flow& f) {
    std::string why, go;
    prepareSteps(f, go, why);
    std::lock_guard<std::mutex> lk(mu_);
    f.since = vclock::steadySec();
    if (!why.empty()) {
      failed(f, why);
      return;
    }
    f.authorizeUrl = go;
    f.phase = Phase::Consent;
  }

  void prepareSteps(Flow& f, std::string& go, std::string& why) {
    namespace oa = nimbus::orch::mcp::oauth;
    std::string scope, metaUrl;
    PublicResponse r;
    askServer(f, r);
    if (silent(r)) return void(why = kUnreachable);
    metaUrl = oa::resourceMetadataFromWwwAuth(r.wwwAuthenticate);
    scope = quoted(r.wwwAuthenticate, "scope");
    oa::ProtectedResourceMeta pr;
    for (const std::string& at : {metaUrl, oa::wellKnownProtectedResourcePath(f.url), oa::wellKnownProtectedResource(f.url)})
      if (!at.empty() && serverMeta(f, at, pr)) break;
    // A server of the earlier specification is its own sign-in service.
    f.issuer = pr.ok ? pr.authorizationServers[0] : PublicUrl::parse(f.url).origin();
    f.s.url = f.url;
    f.s.resource = pr.ok ? pr.resource : f.url;
    if (scope.empty()) scope = oa::scopeStringFor(pr.scopesSupported);
    oa::AuthServerMeta as;
    if (!serviceMeta(f, as, why)) return;
    if (!trusted(f, as)) return void(why = kNotSecure);
    if (!PublicUrl::parse(as.registrationEndpoint).ok) return void(why = kNoRegistration);
    f.s.tokenUrl = as.tokenEndpoint;
    askRefresh(as, scope);
    if (!registerHere(f, as, scope, why)) return;
    oa::AuthorizeParams ap;
    ap.authorizationEndpoint = as.authorizationEndpoint;
    ap.clientId = f.s.clientId;
    ap.redirectUri = kSigninReturn;
    ap.codeChallenge = f.pkce.challenge;
    ap.state = f.state;
    ap.scope = scope;
    ap.resource = f.s.resource;
    go = oa::buildAuthorizeUrl(ap);
  }

  // A refresh is what keeps the service connected: asked for where the service names it (the specification's advice).
  static void askRefresh(const nimbus::orch::mcp::oauth::AuthServerMeta& as, std::string& scope) {
    for (const std::string& s : as.scopesSupported)
      if (s == "offline_access" && !scope.empty() && (" " + scope + " ").find(" offline_access ") == std::string::npos)
        scope += " offline_access";
  }

  // A hostile server can name another service's page and itself as the place that takes the code. A service that names itself
  // in its answer is caught there (finish); of one that does not, page and token address are on one host, as they are at
  // every service on the page's cards.
  static bool trusted(const Flow& f, const nimbus::orch::mcp::oauth::AuthServerMeta& as) {
    const PublicUrl page = PublicUrl::parse(as.authorizationEndpoint), token = PublicUrl::parse(as.tokenEndpoint);
    return nimbus::orch::mcp::oauth::supportsS256(as) && page.ok && token.ok && (f.issSent || page.host == token.host);
  }

  // What the server answers to somebody who is not signed in: where its metadata is, and what to ask for.
  void askServer(Flow& f, PublicResponse& r) const {
    PublicRequest q;
    q.method = "POST";
    q.url = f.url;
    q.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json, text/event-stream"}};
    q.body = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},)"
             R"("clientInfo":{"name":"nimbus","version":"1"}}})";
    q.stop = &f.stop;
    q.whole = [](const std::string&, const std::string&) { return true; };   // its status and headers say it all
    http_.exec(q, r);
  }

  // The server's own metadata: it must be about this very server, or a part of its address above it.
  bool serverMeta(Flow& f, const std::string& at, nimbus::orch::mcp::oauth::ProtectedResourceMeta& out) const {
    PublicResponse r;
    http_.fetchDocument(at, r, &f.stop);
    if (!ok2xx(r)) return false;
    auto m = nimbus::orch::mcp::oauth::parseProtectedResourceMetadata(r.body);
    if (!m.ok || !covers(m.resource, f.url)) return false;
    out = std::move(m);
    return true;
  }
  static bool covers(const std::string& resource, const std::string& url) {
    const PublicUrl a = PublicUrl::parse(resource), b = PublicUrl::parse(url);
    if (!a.ok || !b.ok || a.host != b.host) return false;
    const std::string top = bare(a.target), at = bare(b.target.substr(0, b.target.find('?')));
    return top.empty() || at == top || (at.size() > top.size() && at.compare(0, top.size(), top) == 0 && at[top.size()] == '/');
  }

  // The sign-in service's metadata, which must carry the very name it was asked for.
  bool serviceMeta(Flow& f, nimbus::orch::mcp::oauth::AuthServerMeta& out, std::string& why) const {
    const PublicUrl u = PublicUrl::parse(f.issuer);
    why = kNotSecure;
    if (!u.ok) return false;
    const std::string path = bare(u.target);
    const std::string first = u.origin() + "/.well-known/oauth-authorization-server" + path;
    const std::string second = u.origin() + "/.well-known/openid-configuration" + path;
    const std::string third = path.empty() ? std::string() : u.origin() + path + "/.well-known/openid-configuration";
    bool down = false;
    for (const std::string& at : {first, second, third}) {
      if (at.empty()) continue;
      PublicResponse r;
      http_.fetchDocument(at, r, &f.stop);
      down = down || unreachable(r);
      if (!ok2xx(r)) continue;
      auto m = nimbus::orch::mcp::oauth::parseAuthServerMetadata(r.body);
      if (!m.ok) continue;
      if (!sameIssuer(m.issuer, f.issuer)) return false;
      JsonDocument d;
      f.issSent = !deserializeJson(d, r.body) && (d["authorization_response_iss_parameter_supported"] | false);
      out = std::move(m);
      why.clear();
      return true;
    }
    why = down ? kUnreachable : kNotOffered;
    return false;
  }

  bool registerHere(Flow& f, const nimbus::orch::mcp::oauth::AuthServerMeta& as, const std::string& scope,
                    std::string& why) const {
    namespace oa = nimbus::orch::mcp::oauth;
    const std::vector<std::string>& offers = as.tokenEndpointAuthMethodsSupported;
    const auto offered = [&offers](const char* m) {
      for (const std::string& o : offers)
        if (o == m) return true;
      return offers.empty();
    };
    oa::RegistrationParams p;
    p.redirectUris = {kSigninReturn};
    p.scope = scope;
    p.tokenEndpointAuthMethod = offered("none") ? "none" : offered("client_secret_post") ? "client_secret_post" : "client_secret_basic";
    PublicRequest q;
    q.method = "POST";
    q.url = as.registrationEndpoint;
    q.timeoutMs = 10000;
    q.headers = {{"Content-Type", "application/json"}, {"Accept", "application/json"}};
    q.body = oa::buildRegistrationRequest(p);
    q.stop = &f.stop;
    PublicResponse r;
    http_.exec(q, r);
    const oa::RegistrationResult reg = oa::parseRegistrationResponse(r.body);
    if (!ok2xx(r) || !reg.ok) {
      why = unreachable(r) ? kUnreachable : kNoRegistration;
      return false;
    }
    f.s.clientId = reg.clientId;
    f.s.clientSecret = reg.clientSecret;
    JsonDocument d;   // the service may have settled on another way than the one asked for
    deserializeJson(d, r.body);
    f.s.basicAuth = !reg.clientSecret.empty() &&
                    std::string(d["token_endpoint_auth_method"] | p.tokenEndpointAuthMethod.c_str()) == "client_secret_basic";
    return true;
  }

  // --- after it came back ---
  void exchange(Flow& f) {
    namespace oa = nimbus::orch::mcp::oauth;
    PublicRequest q = tokenRequest(f.s, {{"grant_type", "authorization_code"},
                                         {"code", f.code},
                                         {"redirect_uri", kSigninReturn},
                                         {"code_verifier", f.pkce.verifier}});
    q.stop = &f.stop;
    PublicResponse r;
    http_.exec(q, r);
    f.code.clear();
    const oa::TokenResponse tok = ok2xx(r) ? oa::parseTokenResponse(r.body) : oa::TokenResponse();
    if (f.stop) return end(f, Phase::Failed, "The sign-in was stopped.");
    if (!take(tok, f.s)) return end(f, Phase::Failed, unreachable(r) ? kUnreachable : kBadAnswer);
    f.s.who = accountName(r.body);
    if (!store_.put(f.name, f.s))
      return end(f, Phase::Failed, "The storage of this Virtual Nimbus is full, so the sign-in could not be kept.");
    // The connector this was for may be gone, or point somewhere else by now: its token goes nowhere then. Looked at after
    // the write, so a change at this very moment leaves nothing behind either.
    std::string why;
    if (!deps_.address || deps_.address(f.name) != f.url)
      why = "The service was changed or removed while you were signing in, so it was not connected.";
    else if (deps_.connected)
      why = deps_.connected(f.name, f.url);
    if (!why.empty()) {
      store_.keepOnly([&f](const std::string& name, const std::string& url) { return name != f.name || url != f.url; });
      return end(f, Phase::Failed, why);
    }
    f.who = f.s.who;
    end(f, Phase::Done);
  }

  // The name of the account or workspace, when the service puts one beside its tokens. Somebody else's text: shown as text
  // on the owner's page, never to a model.
  static std::string accountName(const std::string& body) {
    JsonDocument d;
    if (deserializeJson(d, body)) return std::string();
    for (const char* k : {"workspace_name", "account_name", "organization_name", "team_name"}) {
      std::string v = d[k] | "";
      std::string out;
      for (unsigned char c : v)
        if (c >= 0x20 && c != 0x7F) out += char(c);
      if (out.size() > 60) {
        size_t n = 60;
        while (n > 0 && (uint8_t(out[n]) & 0xC0) == 0x80) --n;
        out.resize(n);
      }
      if (!out.empty()) return out;
    }
    return std::string();
  }

  // key="value" of a WWW-Authenticate header.
  static std::string quoted(const std::string& header, const std::string& key) {
    for (size_t at = header.find(key + "=\""); at != std::string::npos; at = header.find(key + "=\"", at + 1)) {
      if (at > 0 && header[at - 1] != ' ' && header[at - 1] != ',' && header[at - 1] != '\t') continue;
      const size_t from = at + key.size() + 2, to = header.find('"', from);
      return to == std::string::npos ? std::string() : header.substr(from, to - from);
    }
    return std::string();
  }

  SigninStore& store_;
  Deps deps_;
  PublicHttps http_;
  std::mutex mu_;
  std::condition_variable idle_;
  FlowPtr now_;
  int running_ = 0;
};

}  // namespace nimbusd
