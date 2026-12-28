#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <ArduinoJson.h>

#include "engine_thread.h"
#include "nimbus/harness/plain/helper_files.h"   // kPageFileMax
#include "posix_platform.h"
#include "reply_buffer.h"
#include "rig.h"
#include "web_api.h"
#include "web_ui.h"

// http_control - the daemon's LOCAL control surface, bound 127.0.0.1 ONLY.
//
// This is the seam the Phase-1 relay sidecar forwards each tunneled HTTP frame
// to (injecting the instance's web token); nimbusd keeps the token gate on
// everything here, so the sidecar's forward is authenticated exactly like a
// physical device's web surface. Bound to loopback so nothing but the co-located
// sidecar can reach it (no hostNetwork, §3.4).
//
// A deliberately tiny HTTP/1.0 server (one request per connection, Connection:
// close) - enough for the sidecar's one-request-per-frame model and the Docker
// healthcheck. State/health reads are served from the engine-thread SNAPSHOT, so
// they never queue behind a turn; /mcp is dispatched onto the engine thread and
// awaited.
//
//   GET  /              the assembled Nimbus web app (UNGATED - static shell)
//   GET  /index.html    alias of "/"
//   GET  /logo.svg      the brand mark (UNGATED - a logo is not sensitive)
//   GET  /healthz       liveness  (never gated - the kubelet probe)
//   GET  /readyz        readiness (200 iff the engine thread is running)
//   GET  /api/state     the state snapshot as JSON (gated)
//   GET  /api/replies?after=<seq>  last-N chat entries newer than <seq> (gated)
//   POST /api/message   {"chat_id","text"} -> 202, enqueues a turn (gated)
//   POST /mcp           JSON-RPC to the tool registry, run on the engine (gated)
//   GET|POST /test/clock  the test clock (gated), ONLY when the process started with
//                       NIMBUSD_TEST_CLOCK=1, a web token and the 127.0.0.1 bind;
//                       otherwise the route does not exist (404)
//
// Auth decision (CUM-263 / CUM-265): "/", "/index.html" and "/logo.svg" are
// served UNGATED. The page is a static shell that carries no instance data -
// every byte of data it shows is fetched from the gated /api/* routes, which stay
// gated exactly as before. The relay sidecar injects the web token on every
// forwarded request, so ungating the shell only affects first paint (it renders
// before the API answers), never data exposure. The served shell also seeds the
// browser with this instance's web token (web_ui.h) so the app's client-side
// sign-in gate is satisfied inside the tunnel without a second sign-in; the DATA
// routes still require the token (X-Nimbus-Token header, ?t=, or Bearer).
namespace nimbusd {

// One wait of the HTTP thread, from now on. Counted as a difference: steadyMs() starts again at 0 after 49.7 days, and an end
// time would then end a wait at once, or not for weeks. The test clock moves none: /test/clock is served by the same thread.
struct HttpWait {
  uint32_t ms;
  uint32_t from = vclock::steadyMs();
  bool overAt(uint32_t now) const { return (uint32_t)(now - from) >= ms; }
  bool over() const { return overAt(vclock::steadyMs()); }
};

class HttpControl {
 public:
  // `token` empty = no gate (dev). Non-empty = require Authorization: Bearer or
  // ?token= on every path except /healthz.
  HttpControl(EngineThread* eng, const std::string& bindAddr, int port,
              std::string token, ReplyBuffer* replies = nullptr,
              NimbusdRig* rig = nullptr)
      : eng_(eng), bindAddr_(bindAddr), port_(port), token_(std::move(token)),
        dataDir_(rig ? rig->options().dataDir : std::string("/data")),
        replies_(replies), page_(buildWebUiPage(token_)), script_(buildWebUiScript()), api_(rig, eng, replies),
        testClock_(testClockArmed(bindAddr, token_)) {
    api_.setWebToken(token_);
    if (vclock::testClockEnabled() && !testClock_)
      std::fprintf(stderr, "[nimbusd] NIMBUSD_TEST_CLOCK=1 ignored: the test clock needs a web token and a "
                           "127.0.0.1 bind\n");
    if (testClock_)
      std::fprintf(stderr, "[nimbusd] TEST CLOCK ON (NIMBUSD_TEST_CLOCK=1): /test/clock can move time; "
                           "never set this on a client instance\n");
  }
  ~HttpControl() { stop(); }

  // Bind + listen synchronously (so a caller/test knows the port is ready), then
  // serve on a background thread. Returns the bound port (useful when port==0),
  // or -1 on failure.
  int start() {
    listenFd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd_ < 0) return -1;
    int one = 1;
    setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port_);
    addr.sin_addr.s_addr = inet_addr(bindAddr_.c_str());
    if (bind(listenFd_, (sockaddr*)&addr, sizeof(addr)) != 0) { ::close(listenFd_); listenFd_ = -1; return -1; }
    if (listen(listenFd_, 16) != 0) { ::close(listenFd_); listenFd_ = -1; return -1; }
    // Learn the actual port (port 0 -> ephemeral).
    socklen_t sl = sizeof(addr);
    if (getsockname(listenFd_, (sockaddr*)&addr, &sl) == 0) port_ = ntohs(addr.sin_port);
    receiveTime(listenFd_, 1000);   // a short accept timeout so the loop can observe stop()
    running_.store(true);
    thread_ = std::thread([this] { serve(); });
    return port_;
  }

  void stop() {
    if (!running_.exchange(false)) return;
    if (listenFd_ >= 0) { ::shutdown(listenFd_, SHUT_RDWR); ::close(listenFd_); listenFd_ = -1; }
    if (thread_.joinable()) thread_.join();
  }

  int port() const { return port_; }

 private:
  void serve() {
    while (running_.load()) {
      int fd = accept(listenFd_, nullptr, nullptr);
      if (fd < 0) continue;  // timeout or interrupt -> re-check running_
      receiveTime(fd, kSliceMs);   // its own: Linux gives it the listening socket's, macOS gives it none (ruling 716)
      handle(fd);
      ::close(fd);
    }
  }

  // The largest body, read before the token is checked: a chat line, a form. A file of the page may be larger (kPageFileMax,
  // and the form around it), so its token is checked first.
  static constexpr size_t kMaxBody = 1u * 1024 * 1024;
  static constexpr size_t kUploadBodyMax = agent::plain::kPageFileMax + 4096;

  // How long the one thread waits for a connection (ruling 716): for its first byte, since a browser opens some ahead and sends
  // nothing; for a head that has begun, from its first byte to its end; and for a body, from one byte to the next.
  static constexpr uint32_t kSilentMs = 1000, kHeadMs = 5000, kBodyMs = 10000, kSliceMs = 200;
  static void receiveTime(int fd, int ms) {
    const timeval tv{ms / 1000, (ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  }
  // The next bytes of an accepted socket. 0 or less: none came in time, the sender hung up, or the daemon stops.
  ssize_t receive(int fd, char* buf, size_t size, const HttpWait& wait) const {
    for (;;) {
      const ssize_t n = ::recv(fd, buf, size, 0);
      const bool goOn = n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
      if (!goOn || !running_.load() || wait.over()) return n;
    }
  }

  void handle(int fd) {
    std::string req;
    // Read until we have headers; then the body per Content-Length.
    char buf[4096];
    size_t headerEnd = std::string::npos;
    HttpWait wait{kSilentMs};
    while (headerEnd == std::string::npos) {
      const ssize_t n = receive(fd, buf, sizeof(buf), wait);
      if (n <= 0) return;
      if (req.empty()) wait = HttpWait{kHeadMs};
      else if (wait.over()) return;   // its bytes keep coming, its end does not
      req.append(buf, (size_t)n);
      headerEnd = req.find("\r\n\r\n");
      if (req.size() > 1u * 1024 * 1024) break;  // header flood guard
    }
    if (headerEnd == std::string::npos) { respond(fd, 400, "text/plain", "bad request"); return; }

    const std::string head = req.substr(0, headerEnd);
    // Parse the request line: METHOD SP PATH SP VERSION.
    std::string method, path;
    { size_t s1 = head.find(' '); size_t s2 = head.find(' ', s1 + 1);
      if (s1 == std::string::npos || s2 == std::string::npos) { respond(fd, 400, "text/plain", "bad request"); return; }
      method = head.substr(0, s1);
      path = head.substr(s1 + 1, s2 - s1 - 1); }

    std::string body = req.substr(headerEnd + 4);
    if (readBody(fd, method == "POST" && pathIs(path, "/api/files/upload"), path, head, body)) route(fd, method, path, head, body);
  }

  // The body per Content-Length, behind the part of it that came with the head. False: refused, and answered.
  // Content-Length is read BEFORE the auth gate (but for a file), so an unauthenticated peer must
  // not be able to make the daemon buffer an unbounded body. Cap it: a negative
  // or oversized length (atol -> huge size_t) is rejected with 413 rather than
  // read into memory.
  bool readBody(int fd, bool file, const std::string& path, const std::string& head, std::string& body) {
    if (file && !authorized(path, head)) {
      respond(fd, 401, "application/json", R"({"error":"unauthorized"})");
      return false;
    }
    const size_t p = ciFind(head, "content-length:");
    const long length = p == std::string::npos ? 0 : std::atol(head.c_str() + p + 15);
    if (length < 0 || (size_t)length > (file ? kUploadBodyMax : kMaxBody)) {
      if (!file) { respond(fd, 413, "text/plain", "request body too large"); return false; }
      const ApiResp r = WebApi::fileTooLarge();
      respond(fd, r.status, r.ctype.c_str(), r.body);
      dropRest(fd);
      return false;
    }
    body.reserve((size_t)length);   // one block of the body's size: growing by doubling would take twice that
    char buf[4096];
    while (body.size() < (size_t)length) {
      const ssize_t n = receive(fd, buf, sizeof(buf), HttpWait{kBodyMs});
      if (n <= 0) {   // half a message, half a name or half a file is not what was sent: nobody acts on it
        respond(fd, 400, "application/json", R"({"ok":false,"error":"Only part of this arrived, so nothing was done with it. Try again."})");
        return false;
      }
      body.append(buf, (size_t)n);
    }
    return true;
  }
  // The answer went out at the head. A sender that did not wait for it is still sending: a connection closed with bytes unread
  // is reset, and the answer is lost to the page. So what comes is thrown away until it stops for 200 ms or the sender hangs
  // up (one that waited does so at once), for 3 seconds at most.
  static void dropRest(int fd) {
    ::shutdown(fd, SHUT_WR);
    const HttpWait wait{3000};
    char buf[4096];
    while (!wait.over() && ::recv(fd, buf, sizeof(buf), 0) > 0) {}   // the socket's own 200 ms (kSliceMs)
  }

  // One route: method + path -> handler (fd, path, body). Gated iff !ungated.
  struct Route {
    const char* method;
    const char* path;
    void (HttpControl::*fn)(int, const std::string&, const std::string&);
    bool ungated;  // true = served without the token gate (health + static page)
  };

  void route(int fd, const std::string& method, const std::string& path,
             const std::string& head, const std::string& body) {
    static const Route kRoutes[] = {
        {"GET", "/", &HttpControl::handleIndex, true},
        {"GET", "/index.html", &HttpControl::handleIndex, true},
        {"GET", "/logo.svg", &HttpControl::handleLogo, true},
        {"GET", "/app.js", &HttpControl::handleScript, true},   // the page's own script
        {"GET", "/healthz", &HttpControl::handleHealthz, true},
        {"GET", "/readyz", &HttpControl::handleReadyz, false},
        {"GET", "/api/replies", &HttpControl::handleReplies, false},
        {"GET", "/backup", &HttpControl::handleBackup, false},
        {"POST", "/api/message", &HttpControl::handleMessage, false},
        {"POST", "/mcp", &HttpControl::handleMcp, false},
    };
    // The test clock exists only in a process started with the flag (fixed here at
    // construction): without it the path falls through to the plain 404 below, so
    // nothing tells it apart from a page that is not there.
    if (testClock_ && pathIs(path, "/test/clock") && (method == "GET" || method == "POST")) {
      if (!authorized(path, head)) {
        respond(fd, 401, "application/json", R"({"error":"unauthorized"})");
        return;
      }
      handleTestClock(fd, method, body);
      return;
    }
    for (const auto& r : kRoutes) {
      if (method != r.method || !pathIs(path, r.path)) continue;
      if (!r.ungated && !authorized(path, head)) {
        respond(fd, 401, "application/json", R"({"error":"unauthorized"})");
        return;
      }
      (this->*r.fn)(fd, path, body);
      return;
    }
    // The web API surface: all token-gated data, handled by WebApi with honest
    // Virtual Nimbus semantics. Nothing here is ungated - the served page already
    // seeds the token, so there is no pre-auth endpoint to disclose the secret.
    if (path.rfind("/api/", 0) == 0) {
      if (!authorized(path, head)) {
        respond(fd, 401, "application/json", R"({"error":"unauthorized"})");
        return;
      }
      ApiResp r;
      if (api_.handle(method, path, body, r, headerValue(head, "content-type:"))) {
        respond(fd, r.status, r.ctype.c_str(), r.body);
        return;
      }
    }
    respond(fd, 404, "application/json", R"({"error":"not found"})");
  }

  void handleIndex(int fd, const std::string&, const std::string&) {
    respond(fd, 200, "text/html; charset=utf-8", page_);
  }

  void handleScript(int fd, const std::string& path, const std::string&) {
    if (script_.empty()) { respond(fd, 404, "application/json", R"({"error":"not found"})"); return; }
    // Kept by a browser that asks for this very build's script (page_split.h), as on the device.
    const bool same = path == std::string("/app.js?v=") + kWebUiScriptV;
    respond(fd, 200, "text/javascript; charset=utf-8", script_, same ? nimbus::net::kPageScriptKeep : "no-store");
  }

  void handleLogo(int fd, const std::string&, const std::string&) {
    respond(fd, 200, "image/svg+xml", kLogoSvg);
  }

  void handleHealthz(int fd, const std::string&, const std::string&) { respond(fd, 200, "text/plain", "ok"); }

  void handleReadyz(int fd, const std::string&, const std::string&) {
    const bool ready = eng_ && eng_->running();
    respond(fd, ready ? 200 : 503, "text/plain", ready ? "ready" : "not ready");
  }

  // Read-only poll of the recent chat ring. `after` filters to entries with a
  // higher sequence; the response also carries the live turn/provider state the
  // page needs for its honest indicators. Never clears on read (multi-tab safe).
  void handleReplies(int fd, const std::string& path, const std::string&) {
    uint64_t after = queryU64(path, "after");
    const StateSnapshot s = eng_ ? eng_->snapshot() : StateSnapshot{};
    std::string arr = replies_ ? replies_->sinceJsonArray(after) : std::string("[]");
    uint64_t last = replies_ ? replies_->lastSeq() : 0;
    std::string j = "{";
    j += "\"replies\":" + arr + ",";
    j += "\"lastSeq\":" + std::to_string(last) + ",";
    j += "\"turnInFlight\":" + std::string(s.turnInFlight ? "true" : "false") + ",";
    j += "\"turnCount\":" + std::to_string(s.turnCount) + ",";
    j += "\"providerConfigured\":" + std::string(s.providerConfigured ? "true" : "false");
    j += "}";
    respond(fd, 200, "application/json", j);
  }

  void handleMessage(int fd, const std::string&, const std::string& body) {
    const std::string chat = jsonField(body, "chat_id");
    const std::string text = jsonField(body, "text");
    if (text.empty()) { respond(fd, 400, "application/json", R"({"error":"missing text"})"); return; }
    const std::string chatId = chat.empty() ? "owner" : chat;
    // Record the owner's prompt synchronously so every polling tab renders it
    // (the assistant reply is recorded later by the engine delivery hook).
    if (replies_) replies_->push("user", text);
    eng_->postMessage(chatId, text);
    respond(fd, 202, "application/json", R"({"queued":true})");
  }

  void handleBackup(int fd, const std::string&, const std::string&) {
    // Flush to a consistent on-disk state, then stream a tar of the mem tree.
    // nimbusd owns the write discipline, so only it can produce a consistent
    // archive (plan §3.4); a CronJob drives this to GCS nightly.
    eng_->flushNow();
    std::string tar;
    if (!makeBackupTar(tar)) { respond(fd, 500, "text/plain", "backup failed"); return; }
    respond(fd, 200, "application/x-tar", tar);
  }

  void handleMcp(int fd, const std::string&, const std::string& body) {
    const McpReply r = mcpReply(*eng_, body, kMcpWaitMs);
    respond(fd, r.status, "application/json", r.body);
  }

 public:
  // Lane E2-HST1: a call may outlast the wait (a picture takes up to 90 seconds) and is paid for all the same, so the
  // client is never invited to send it again: one that has started says so; one that has not is withdrawn, and "engine
  // busy" is then true. Shorter than the 25 s after which the sidecar in front of a hosted instance gives up on a request
  // (cumulo-nimbus apps/relay-sidecar/src/forward.ts), so that the answer still has a way.
  static constexpr uint32_t kMcpWaitMs = 24000;
  struct McpReply { int status; std::string body; };
  static McpReply mcpReply(EngineThread& eng, const std::string& body, uint32_t waitMs) {
    const EngineThread::McpTicket ticket = std::make_shared<std::atomic<bool>>(false);
    return awaitMcp(eng.dispatchMcp(body, nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin), ticket), *ticket, body, waitMs);
  }
  static McpReply awaitMcp(std::future<std::string> fut, std::atomic<bool>& ticket, const std::string& body, uint32_t waitMs) {
    const McpReply busy{503, R"({"error":"engine busy"})"};
    if (fut.wait_for(std::chrono::milliseconds(waitMs)) == std::future_status::ready) {
      try { return {200, fut.get()}; } catch (...) { return busy; }   // a daemon stopping drops the call unrun
    }
    if (!ticket.exchange(true)) return busy;
    ArduinoJson::JsonDocument asked, d;
    (void)deserializeJson(asked, body);
    d["jsonrpc"] = "2.0";
    d["id"] = asked["id"];
    d["error"]["code"] = -32000;
    std::string line = "still running: the call goes on and may already be paid for.";
    if (std::string(asked["params"]["name"] | "") == "image_generate") line += " A finished picture is listed under Files.";
    d["error"]["message"] = line;
    std::string out;
    serializeJson(d, out);
    return {200, out};
  }

 private:
  // GET reads the clock. POST {"advance_s":N} or {"to_epoch":E} moves it forward
  // (never back, at most vclock::kMaxAdvanceSec) and answers once one idle step ran
  // on the engine thread after the move (EngineThread::advanceClock; the run loop's
  // own pump follows, so idle_steps grows by at least one). The answer is
  // {"offset_s","epoch","idle_steps"} either way. Test-only, so it may hold the one
  // HTTP thread for as long as a due routine or a fold takes (cap 600 s; on a 504 the
  // advance still lands when the engine reaches it).
  void handleTestClock(int fd, const std::string& method, const std::string& body) {
    if (method == "POST") {
      uint64_t sec = 0;
      std::string why;
      if (!testClockAdvance(body, sec, why)) {
        respond(fd, 400, "application/json", "{\"error\":\"" + why + "\"}");
        return;
      }
      auto fut = eng_->advanceClock(sec);
      // A due routine or a fold may run a paid call in this idle step: wait for it.
      if (fut.wait_for(std::chrono::seconds(600)) != std::future_status::ready) {
        respond(fd, 504, "application/json", R"({"error":"the idle step is still running"})");
        return;
      }
      bool moved = false;
      try { moved = fut.get(); } catch (...) {}   // a daemon stopping drops the task unrun
      if (!moved) {
        respond(fd, 400, "application/json", R"({"error":"the clock refused the advance"})");
        return;
      }
    }
    respond(fd, 200, "application/json",
            "{\"offset_s\":" + std::to_string(vclock::offsetSec()) + ",\"epoch\":" +
                std::to_string(vclock::epoch()) + ",\"idle_steps\":" + std::to_string(eng_->idleSteps()) + "}");
  }
  // The test clock route exists only with the flag, a web token and a loopback bind:
  // an ungated or exposed surface never gets a way to move time.
  static bool testClockArmed(const std::string& bindAddr, const std::string& token) {
    return vclock::testClockEnabled() && !token.empty() && bindAddr == "127.0.0.1";
  }
  // Seconds to advance from a POST body: a whole advance_s, or a to_epoch not in the past.
  static bool testClockAdvance(const std::string& body, uint64_t& sec, std::string& why) {
    JsonDocument d;
    if (deserializeJson(d, body) || !d.is<JsonObject>()) { why = "the body is not a JSON object"; return false; }
    if (d["advance_s"].is<uint64_t>()) {
      sec = d["advance_s"].as<uint64_t>();
    } else if (d["to_epoch"].is<uint64_t>()) {
      const uint64_t to = d["to_epoch"].as<uint64_t>(), now = vclock::epoch();
      if (to < now) { why = "to_epoch is in the past"; return false; }
      sec = to - now;
    } else {
      why = "give advance_s (whole seconds, not negative) or to_epoch";
      return false;
    }
    if (sec > vclock::kMaxAdvanceSec) { why = "at most a year and a day per advance"; return false; }
    return true;
  }

  bool authorized(const std::string& path, const std::string& head) const {
    if (token_.empty()) return true;  // no gate configured (dev)
    // Authorization: Bearer <token> - match the header VALUE exactly (trimmed),
    // not a substring, so a token can't be accepted merely for appearing somewhere
    // in the header.
    size_t p = ciFind(head, "authorization:");
    if (p != std::string::npos) {
      size_t eol = head.find("\r\n", p);
      std::string val = head.substr(p + 14, (eol == std::string::npos ? head.size() : eol) - (p + 14));
      val = trim(val);
      if (val == "Bearer " + token_) return true;
    }
    // X-Nimbus-Token: <token> - the header the device web app's fetch shim sends
    // on every request (CUM-45). Kept compatible so the same page authenticates
    // against a hosted instance exactly as against the device. Exact value match.
    if (headerValueIs(head, "x-nimbus-token:", token_)) return true;
    // ?token=<token> as an exact query parameter value (the sidecar may inject
    // either; both are the same secret). Match "token=<tok>" bounded by ? & or end.
    const std::string needle = "token=" + token_;
    size_t qs = path.find('?');
    if (qs != std::string::npos) {
      const std::string query = path.substr(qs + 1);
      size_t at = 0;
      while (at < query.size()) {
        size_t amp = query.find('&', at);
        const std::string kv = query.substr(at, (amp == std::string::npos ? query.size() : amp) - at);
        if (kv == needle) return true;
        if (amp == std::string::npos) break;
        at = amp + 1;
      }
    }
    return false;
  }

  // Parse an unsigned integer query parameter (?key=<n>) from a request path.
  // Returns 0 when absent or non-numeric.
  static uint64_t queryU64(const std::string& path, const std::string& key) {
    size_t qs = path.find('?');
    if (qs == std::string::npos) return 0;
    const std::string query = path.substr(qs + 1);
    const std::string needle = key + "=";
    size_t at = 0;
    while (at < query.size()) {
      size_t amp = query.find('&', at);
      const std::string kv = query.substr(at, (amp == std::string::npos ? query.size() : amp) - at);
      if (kv.rfind(needle, 0) == 0)
        return (uint64_t)std::strtoull(kv.c_str() + needle.size(), nullptr, 10);
      if (amp == std::string::npos) break;
      at = amp + 1;
    }
    return 0;
  }

  // ---- tiny helpers ---------------------------------------------------------
  static bool pathIs(const std::string& path, const char* p) {
    const std::string base = path.substr(0, path.find('?'));
    return base == p;
  }
  // The trimmed value of header `headerLower` (case-insensitive, matched at the start
  // of a header line), or "" when the request does not carry it.
  static std::string headerValue(const std::string& head, const std::string& headerLower) {
    const size_t p = ciFind(head, "\r\n" + headerLower);
    if (p == std::string::npos) return std::string();
    const size_t vs = p + 2 + headerLower.size();
    const size_t eol = head.find("\r\n", vs);
    return trim(head.substr(vs, (eol == std::string::npos ? head.size() : eol) - vs));
  }
  // True iff the request carries header `headerLower` (case-insensitive) whose
  // trimmed value equals `want` exactly.
  static bool headerValueIs(const std::string& head, const std::string& headerLower,
                            const std::string& want) {
    size_t p = ciFind(head, headerLower);
    if (p == std::string::npos) return false;
    size_t vs = p + headerLower.size();
    size_t eol = head.find("\r\n", vs);
    std::string val = head.substr(vs, (eol == std::string::npos ? head.size() : eol) - vs);
    return trim(val) == want;
  }
  static size_t ciFind(const std::string& hay, const std::string& needleLower) {
    std::string low = hay;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    return low.find(needleLower);
  }
  static std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
  }
  // Minimal "\"key\":\"value\"" or "\"key\":value" extractor for tiny bodies.
  static std::string jsonField(const std::string& body, const std::string& key) {
    const std::string k = "\"" + key + "\"";
    size_t p = body.find(k);
    if (p == std::string::npos) return std::string();
    p = body.find(':', p + k.size());
    if (p == std::string::npos) return std::string();
    p++;
    while (p < body.size() && (body[p] == ' ' || body[p] == '\t')) p++;
    if (p < body.size() && body[p] == '"') return jsonQuotedValue(body, p + 1);
    return jsonBareValue(body, p);
  }
  // Read a double-quoted value starting at `p` (the char after the opening ").
  static std::string jsonQuotedValue(const std::string& body, size_t p) {
    std::string out;
    for (; p < body.size() && body[p] != '"'; p++) {
      if (body[p] == '\\' && p + 1 < body.size()) {
        p++;
        if (body[p] == 'n') { out += '\n'; continue; }
      }
      out += body[p];
    }
    return out;
  }
  // Read a bare (unquoted) value up to a delimiter.
  static std::string jsonBareValue(const std::string& body, size_t p) {
    size_t e = p;
    while (e < body.size() && body[e] != ',' && body[e] != '}' && body[e] != ' ') e++;
    return body.substr(p, e - p);
  }

  // Produce a tar of the durable mem tree via the system tar (present in the
  // runtime image). The daemon has already flushed, and the archive is read
  // wholly into memory - fine for the small mem set at MVP scale (a chunked
  // stream is a later optimization). Returns false on any failure.
  bool makeBackupTar(std::string& out) {
    out.clear();
    // -C <dataDir> mem: archive the "mem" subtree with stable relative paths.
    const std::string cmd = "tar -cf - -C '" + shellEscape(dataDir_) + "' mem 2>/dev/null";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) out.append(buf, n);
    const int rc = pclose(p);
    return rc == 0 && !out.empty();
  }
  static std::string shellEscape(const std::string& s) {
    std::string o;
    for (char c : s) { if (c == '\'') o += "'\\''"; else o += c; }
    return o;
  }

  void respond(int fd, int status, const char* ctype, const std::string& body, const char* cache = "no-store") {
    const char* reason = status == 200 ? "OK" : status == 202 ? "Accepted"
                         : status == 400 ? "Bad Request" : status == 401 ? "Unauthorized"
                         : status == 404 ? "Not Found" : status == 413 ? "Payload Too Large"
                         : status == 500 ? "Internal Server Error" : status == 503 ? "Service Unavailable"
                         : "OK";
    std::string h = "HTTP/1.0 " + std::to_string(status) + " " + reason + "\r\n";
    h += "Content-Type: " + std::string(ctype) + "\r\n";
    h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    // Not cached, but for a script asked for by its version (handleScript): the page and its
    // script must come from the same build, and every API answer is live state.
    h += "Cache-Control: " + std::string(cache) + "\r\n";
    h += "Connection: close\r\n\r\n";
    ::send(fd, h.data(), h.size(), 0);
    ::send(fd, body.data(), body.size(), 0);
  }

  EngineThread* eng_;
  std::string bindAddr_;
  int port_;
  std::string token_;
  std::string dataDir_;
  ReplyBuffer* replies_ = nullptr;
  std::string page_;    // the assembled web app, token seeded, built once
  std::string script_;  // its script, served as GET /app.js (built once)
  WebApi api_;        // the /api/* surface (honest Virtual Nimbus semantics)
  const bool testClock_;   // NIMBUSD_TEST_CLOCK=1 at construction: /test/clock exists
  int listenFd_ = -1;
  std::atomic<bool> running_{false};
  std::thread thread_;
};

}  // namespace nimbusd
