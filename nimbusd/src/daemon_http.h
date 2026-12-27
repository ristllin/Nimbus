#pragma once
#include <curl/curl.h>

#include <atomic>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>

#include "nimbus/harness/http.h"
#include "nimbus/orch/key_owner.h"   // lane E2-Z74: the documented key-owner headers (RAM only)

// daemon_http - the daemon's agent::HttpTransport over libcurl.
//
// Same seam the device implements over WiFiClientSecure and the lab over a
// per-exchange curl_easy_init. The difference here is daemon-grade: ONE
// persistent CURL easy handle is reused across exchanges, so its connection +
// TLS-session cache is kept warm (the lab's per-call init/cleanup is fine for a
// CLI, wasteful for a long-lived process doing thousands of provider round
// trips). Only a GET reuses a kept-alive connection; every other request (each
// POST: a paid head round or sub dispatch) goes out on a new one, see
// failureText. recordBodies is hard-off by construction - the log-discipline rule
// (§3.4) is that nimbusd never keeps prompt/completion content in memory or
// logs; only the injected transport ever sees the bytes, and it drops them. (The
// one exception is the owner's own turn anatomy, GET /api/lastturn: a single
// token-gated RAM slot of the LAST turn, capped, never logged, gone on restart -
// the device's diagnostic, which CUM-546 asked for. The conversation itself is
// the episodic history on the instance volume, as on the device.)
// Response headers are dropped too, except the bounded error-header capture a
// request asks for (HttpRequest::errHeaders: a 429's x-ratelimit-* quota window).
//
// The handle is guarded by a mutex: the engine runs on one thread, but the
// control surface / health path can also probe, so exec() is made reentrant-safe
// rather than assuming a single caller.
namespace nimbusd {

// Lane E2-MOV1: every service of a test instance on one stand-in (tools/vn_move), http://127.0.0.1:<port>, which gets each
// request under /<host><path>. Only the process environment sets it (NIMBUSD_TEST_PROVIDER, never config.env on the
// volume), and only behind the test clock's gate: that flag, a web token and the 127.0.0.1 bind. `line` is what startup
// prints ("" when it is not set).
inline bool testProviderGate(const std::string& base, bool testClock, const std::string& token, const std::string& addr,
                             std::string& line) {
  static const std::string kLoopback = "http://127.0.0.1:";
  line.clear();
  if (base.empty()) return false;
  const std::string port = base.compare(0, kLoopback.size(), kLoopback) == 0 ? base.substr(kLoopback.size()) : std::string();
  const bool loopback = !port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos;
  if (!loopback || !testClock || token.empty() || addr != "127.0.0.1") {
    line = "NIMBUSD_TEST_PROVIDER ignored: it needs an address http://127.0.0.1:<port>, the test clock, a web token and the "
           "127.0.0.1 bind";
    return false;
  }
  line = "TEST PROVIDER ON (NIMBUSD_TEST_PROVIDER): every request goes to " + base + ", none leaves this machine";
  return true;
}
// Set once at startup, before the first transport is made ("" in every real instance).
inline std::string& testProviderBase() {
  static std::string base;
  return base;
}

// The daemon is told to stop (SIGTERM, or a person's Stop of the instance). main.cpp's signal handler stores it and does
// nothing else, so it has to be lock-free.
inline std::atomic<bool> gDaemonStop{false};
static_assert(std::atomic<bool>::is_always_lock_free, "a signal handler stores it");

class DaemonHttpTransport : public agent::HttpTransport {
 public:
  DaemonHttpTransport() {
    // curl_global_init/cleanup are process-global and NOT refcounted by libcurl.
    // The daemon holds several transports (the engine's, plus the Telegram
    // poll/send pair), so guard the global init/cleanup with a refcount: init on
    // the first, cleanup only when the last is destroyed. Without this, the first
    // transport's destructor would tear down global curl state the others still
    // use.
    if (globalRefs().fetch_add(1) == 0) curl_global_init(CURL_GLOBAL_DEFAULT);
    handle_ = curl_easy_init();
  }
  ~DaemonHttpTransport() override {
    if (handle_) curl_easy_cleanup(handle_);
    if (globalRefs().fetch_sub(1) == 1) curl_global_cleanup();
  }

  DaemonHttpTransport(const DaemonHttpTransport&) = delete;
  DaemonHttpTransport& operator=(const DaemonHttpTransport&) = delete;

  bool exec(const agent::HttpRequest& req, agent::HttpResponse& out,
            std::string& err) override {
    return execWaiting(req, out, err, nullptr);
  }

  // As exec; `waiting` runs on this thread about once a second while the exchange is under way (lane E2-HST1: a person's
  // chat shows that the assistant still works on a picture). False ends the exchange: the daemon is told to stop. It must
  // not use this transport. Null: exec, option for option (tests/test_wait_sign.cpp).
  bool execWaiting(const agent::HttpRequest& req, agent::HttpResponse& out, std::string& err,
                   const std::function<bool()>& waiting) {
    std::lock_guard<std::mutex> lk(mu_);
    out.status = 0;
    out.body.clear();
    err.clear();
    if (!handle_) { err = "curl handle unavailable"; return false; }

    curl_easy_reset(handle_);

    const std::string url = buildUrl(req);

    curl_slist* hdrs = nullptr;
    for (const auto& h : req.headers)
      hdrs = curl_slist_append(hdrs, (h.first + ": " + h.second).c_str());
    hdrs = curl_slist_append(hdrs, "Expect:");  // no 100-continue stall

    curl_easy_setopt(handle_, CURLOPT_URL, url.c_str());
    if (!testProviderBase().empty()) curl_easy_setopt(handle_, CURLOPT_NOPROXY, "*");   // the stand-in is on this machine
    curl_easy_setopt(handle_, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(handle_, CURLOPT_TIMEOUT_MS, (long)req.timeoutMs);
    curl_easy_setopt(handle_, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    BodySink bodySink{&out.body, req.maxResponseBytes, false};
    curl_easy_setopt(handle_, CURLOPT_WRITEFUNCTION, &DaemonHttpTransport::onWrite);
    curl_easy_setopt(handle_, CURLOPT_WRITEDATA, &bodySink);
    // Error-header capture (HttpRequest::errHeaders), only when the caller asked:
    // a Mistral 429's x-ratelimit-* headers are the only thing that names the
    // quota window, since its body reads the same for all of them (CUM-465). The sink
    // lives for this exchange only; curl_easy_reset above clears it from the
    // persistent handle before the next one.
    // Lane E2-Z74: a provider's answer is read for its documented key-owner headers too
    // (key_owner.h), so the header callback is set for every TLS exchange.
    HeaderSink sink{&req, 0};
    if ((req.errHeaders && req.errHeaderPrefix) || (req.tls && nimbus::orch::keyowner::providerForHost(req.host))) {
      curl_easy_setopt(handle_, CURLOPT_HEADERFUNCTION, &DaemonHttpTransport::onHeader);
      curl_easy_setopt(handle_, CURLOPT_HEADERDATA, &sink);
    }
    curl_easy_setopt(handle_, CURLOPT_NOSIGNAL, 1L);
    // Keep the connection alive between exchanges (the whole point of the
    // persistent handle) and cap redirects off - provider APIs never redirect.
    curl_easy_setopt(handle_, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(handle_, CURLOPT_FOLLOWLOCATION, 0L);
    // A request that is not safe to repeat never rides a kept-alive connection
    // (the rule beside failureText's "no response").
    if (req.method != "GET") curl_easy_setopt(handle_, CURLOPT_FRESH_CONNECT, 1L);

    // R1: a body with photos spliced in (http.h BodySplice) goes out whole here.
    // Named local on purpose: CURLOPT_POSTFIELDS does not copy, so the body must
    // outlive curl_easy_perform below.
    const std::string body = agent::materializeBody(req);
    setMethodAndBody(req, body);
    if (waiting) {
      curl_easy_setopt(handle_, CURLOPT_XFERINFOFUNCTION, &DaemonHttpTransport::onWaiting);
      curl_easy_setopt(handle_, CURLOPT_XFERINFODATA, static_cast<const void*>(&waiting));
      curl_easy_setopt(handle_, CURLOPT_NOPROGRESS, 0L);
    }

    const CURLcode rc = curl_easy_perform(handle_);
    long code = 0;
    curl_easy_getinfo(handle_, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);

    // The read bound stopped this on purpose: what it holds is the answer.
    if (rc == CURLE_WRITE_ERROR && bodySink.overLimit) {
      out.tooLong = true;
      out.status = (int)code;
      return true;
    }
    if (rc != CURLE_OK) {
      err = failureText(rc, howFarSent(req));
      out.status = 0;
      return false;
    }
    out.status = (int)code;
    return true;
  }

  static std::string buildUrl(const agent::HttpRequest& req) {
    if (!testProviderBase().empty()) return testProviderBase() + "/" + req.host + req.path;
    return std::string(req.tls ? "https://" : "http://") + req.host +
           (req.port && req.port != (req.tls ? 443 : 80) ? ":" + std::to_string(req.port) : "") +
           req.path;
  }

  void setMethodAndBody(const agent::HttpRequest& req, const std::string& body) {
    if (req.method == "POST") {
      curl_easy_setopt(handle_, CURLOPT_POST, 1L);
      curl_easy_setopt(handle_, CURLOPT_POSTFIELDS, body.data());
      curl_easy_setopt(handle_, CURLOPT_POSTFIELDSIZE, (long)body.size());
      return;
    }
    if (req.method == "GET") return;
    curl_easy_setopt(handle_, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    if (!body.empty()) {
      curl_easy_setopt(handle_, CURLOPT_POSTFIELDS, body.data());
      curl_easy_setopt(handle_, CURLOPT_POSTFIELDSIZE, (long)body.size());
    }
  }

  // How far a failed exchange got before it failed: not out (no connection, or
  // the TLS handshake never finished), part of the request, or all of it.
  enum class Sent : uint8_t { No, Partly, Whole };

  // A failure in the words the provider wire reads (wire.h exchange(), the same
  // words the device transport uses, CUM-538): "no response" once the whole
  // request was out and no answer came back (the peer closed, the read or a later
  // send failed, or the deadline passed: a sub that runs inside its POST may have
  // started, so the head must not spawn it again), "request body truncated" when
  // it never fully left (a resend duplicates nothing), and "connect failed" before
  // anything was sent. curl's own text stays in front for the log.
  //
  // "no response" is final only because a POST is never sent on a reused
  // connection (CUM-538): when a REUSED connection dies before any answer, libcurl
  // silently sends the same request again on a new one, and a gateway that read
  // the POST, ran the paid work and then closed would bill it twice while the
  // owner is told once that it may have started. On a new connection libcurl has
  // nothing to retry, so a cut is one cut. Every request but a GET therefore
  // opens a new connection (CURLOPT_FRESH_CONNECT); the handle's TLS session
  // cache still shortens that handshake. A GET (a poll, a model list) is safe to
  // repeat and keeps the warm connection.
  static std::string failureText(CURLcode rc, Sent sent) {
    const std::string what = curl_easy_strerror(rc);
    if (sent == Sent::No) return "connect failed: " + what;
    if (sent == Sent::Partly) return what + ": request body truncated";
    return what + ": no response";
  }

 private:
  // Whether the request left, read from the handle after a failure: the transfer
  // phase starts once the connection (and TLS) is up, and the upload count says
  // how much of the body went out. A count curl cannot give reads as Whole: when
  // in doubt the work may have started (never spawned twice).
  Sent howFarSent(const agent::HttpRequest& req) {
    curl_off_t pretransfer = 0, uploaded = 0;
    if (curl_easy_getinfo(handle_, CURLINFO_PRETRANSFER_TIME_T, &pretransfer) != CURLE_OK ||
        curl_easy_getinfo(handle_, CURLINFO_SIZE_UPLOAD_T, &uploaded) != CURLE_OK)
      return Sent::Whole;
    if (pretransfer <= 0) return Sent::No;
    return uploaded >= (curl_off_t)agent::bodyLength(req) ? Sent::Whole : Sent::Partly;
  }

  static int onWaiting(void* waiting, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return (*static_cast<const std::function<bool()>*>(waiting))() ? 0 : 1;
  }

  struct BodySink {
    std::string* body;
    size_t limit;   // 0 = none
    bool overLimit;
  };
  static size_t onWrite(char* p, size_t sz, size_t nm, void* ud) {
    auto* s = static_cast<BodySink*>(ud);
    const size_t n = sz * nm;
    if (s->limit && s->body->size() + n >= s->limit) {
      s->body->append(p, s->limit - s->body->size());
      s->overLimit = true;
      return 0;   // curl stops the transfer here
    }
    s->body->append(p, n);
    return n;
  }

  // One curl header callback per line. A status line opens a header block and
  // sets its status, so a 1xx block or a proxy's CONNECT 200 keeps nothing;
  // each "Name: value" line of an error block then goes through the
  // shared captureErrHeader rule (error status, requested prefix, bounded), the
  // same capture-while-reading the device transport does. out.headers stays
  // empty, so the default execJson never captures a header twice.
  struct HeaderSink {
    const agent::HttpRequest* req;
    int status;
  };
  static size_t onHeader(char* p, size_t sz, size_t nm, void* ud) {
    const size_t n = sz * nm;
    auto* sink = static_cast<HeaderSink*>(ud);
    std::string line(p, n);
    line.erase(line.find_last_not_of(" \t\r\n") + 1);
    if (line.rfind("HTTP/", 0) == 0) {
      const size_t sp = line.find(' ');
      sink->status = sp == std::string::npos ? 0 : std::atoi(line.c_str() + sp + 1);
      return n;
    }
    if (sink->req->tls)
      nimbus::orch::keyowner::noteResponseHeader(sink->req->host, sink->req->headers, line.c_str(), line.size());
    if (!agent::wantsErrHeader(*sink->req, sink->status, line.c_str())) return n;
    const size_t colon = line.find(':');
    if (colon == std::string::npos) return n;
    const size_t v = line.find_first_not_of(" \t", colon + 1);
    agent::captureErrHeader(*sink->req, sink->status, line.substr(0, colon),
                            v == std::string::npos ? std::string() : line.substr(v));
    return n;
  }

  // Process-wide refcount for curl_global_init/cleanup.
  static std::atomic<int>& globalRefs() {
    static std::atomic<int> refs{0};
    return refs;
  }

  std::mutex mu_;
  CURL* handle_ = nullptr;
};

}  // namespace nimbusd
