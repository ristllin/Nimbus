#pragma once
#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>   // unique_ptr: the request off the poll task stack (lane STACK)
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/log.h"
#include "nimbus/harness/providers.h"
#include "nimbus/harness/rate_limit.h"
#include "nimbus/harness/reply_overflow.h"   // the whole text of a reply the envelope cut (L19-36)
#include "nimbus/orch/router_refusals.h"   // the router's refusal contract
#include "nimbus/orch/provider_error.h"   // providerErrLine, oneLineText - the one error-line shape (CUM-620)
#include "nimbus/orch/model_key.h"      // lane QW4: kModelKeyCap - the model an estimate names
#include "nimbus/orch/seam_meter.h"     // lane QW4: a cancelled job's usage counted
#include "nimbus/orch/spend_guard.h"    // lane QW4: sentWithoutAnswer, sentRequestEstimate
#include "nimbus/orch/spend_ceiling.h"  // lane DEF: the paid-call gate before any request
#include "nimbus/orch/token_usage_json.h"   // lane QW4: tokenUsageFromJson - that usage read
#include "nimbus/orch/usage_ledger.h"  // billBeyond: a run counted before (lane E2-SML4)
#include "nimbus/orch/wire_limits.h"   // kJsonStrGuard - the provider-bound string ceiling
#include "nimbus/json_strict.h"        // serializeStrictJson: no raw control byte leaves
#include "nimbus/utf8.h"               // utf8Valid / utf8Repair / boundary-safe cuts
#include "wire_budget.h"               // each request's own budget, load and cap (lane W)

// wire.h - INTERNAL helpers shared by the four portable provider files. Not part
// of the public harness surface (lives under src/, not include/).
namespace agent {
namespace providers {
namespace wire {

// What the most recent exchange()'s transport failure looked like (CUM-477,
// CUM-544). The turn path is single-task by design (AGENTS.md: no on-device
// concurrency), so one static record read right after a failed step is exact;
// exchange() resets it on entry, so a step that fails before reaching the
// transport never inherits an older call's flags. `unsent`: the request never
// fully left the device (short head/body write) - a resend duplicates nothing;
// `unsentAtStart`: its first write left 0 bytes (the device's fault, L19-14).
// `lowMem`: the transport tagged the failure as memory pressure. `noResponse`:
// the request went out and no status line came back (deadline or peer close).
// `partial`: a 2xx whose body did not parse whole (cut mid-body by the deadline or
// a peer close, or not JSON): a transport failure, never an empty answer.
// `tooLarge`: the 2xx body was more than the device can hold. `allocFailed`: the
// memory EVIDENCE - the transport saw a heap allocation fail during this exchange
// (the device's failed-allocation counter advanced; its error text says "alloc
// failed"), and only then is a failure classed LowMemory on that evidence alone.
// Without it the CUM-404 v2 rule below holds: a fragmented but healthy board's
// outage must still fail over.
struct LastExchange {
  bool unsent = false;
  bool unsentAtStart = false;   // ...and its FIRST write left 0 bytes (L19-14: Unsent)
  bool lowMem = false;
  bool noResponse = false;
  bool partial = false;
  bool tooLarge = false;
  bool allocFailed = false;
  bool spendFrozen = false;   // lane DEF: refused before the send (monthly spend ceiling)
  // Lane QW4 round 3: a cancel the provider accepted (2xx) whose job has not settled yet
  // (an interrupted Anthropic session still running, or a read-back that failed): nothing
  // was counted, and the caller reads the stop as not yet confirmed.
  bool cancelUnsettled = false;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  bool sentForNothing = false;   // lane E2-ABL1: it went out, gave nothing usable, and was counted at an estimate
#endif
  // Candidate 5, G1: the wait after this exchange's unsent failure ended StayedLow (the total
  // stayed under the resend threshold the whole wait). Only this stops the floor resend.
  bool stayedLow = false;
};
inline LastExchange& lastExchange() {
  static LastExchange s;
  return s;
}

// The head/step error for a transport failure (status 0). "low memory: ..." on
// allocation evidence (an allocation failed during the exchange), or when the
// transport tagged the exchange as begun starved (largest block under the handshake
// need) AND total free heap is genuinely short now - the tag alone also fires on a
// fragmented-but-healthy Freenove, where a real outage must still fail over
// (CUM-404 v2). Then the engine answers with the memory reply instead of a retry, a
// failover and "check the connection" (CUM-477); else "network".
inline constexpr uint32_t kStarvedTotalFree = 12000;   // == ORCH_TURN_HARD_FLOOR
inline std::string transportError(const ProviderDeps& pd) {
  if (lastExchange().spendFrozen) return nimbus::orch::kSpendFrozenError;
  if (lastExchange().allocFailed) return "low memory: the device could not make the request";
  const bool shortNow = !pd.freeHeap || pd.freeHeap() < kStarvedTotalFree;
  return (lastExchange().lowMem && shortNow)
             ? std::string("low memory: the device could not make the request")
             : std::string("network");
}

// The FabricErr for a sub dispatch whose request failed in the transport (status
// 0), ONE rule for every sub dispatcher on the device and the hosted builds
// (CUM-538). A request that never fully left never delivered the work: Network
// ("did not start", a respawn duplicates nothing). One that went out with no
// answer back ("no response": the peer closed, or the deadline passed) may have
// started a paid run - a synchronous sub runs inside its POST, an async one was
// created by it - so it is Timeout ("may have started", never spawned again).
// Otherwise a failure that took about the whole `deadlineMs` since `sentAtMs` most
// likely started it too, and a fast one (connect, DNS, TLS) did not.
inline FabricErr subTransportErr(const ProviderDeps& pd, uint32_t sentAtMs, uint32_t deadlineMs) {
  if (lastExchange().unsent) return FabricErr::Network;
  if (lastExchange().noResponse) return FabricErr::Timeout;
  const uint32_t elapsedMs = (pd.nowMs ? pd.nowMs() : 0) - sentAtMs;
  return elapsedMs >= (deadlineMs / 10) * 9 ? FabricErr::Timeout : FabricErr::Network;
}

// A synchronous sub's non-200 that is not a key or quota refusal. A gateway that lost its
// upstream (502, 504) leaves the run going: Mistral's and Z.ai's close at 60 s while the
// model writes on, so it may have run and billed. Any other status is the API's own word
// that the request failed.
inline FabricErr subHttpErr(int code) {
  return code == 502 || code == 504 ? FabricErr::Timeout : FabricErr::RemoteFail;
}

// ---- the one per-provider park, fed by every harness request (L19-8) -------------
// The provider a request belongs to: the four API hosts, the Cumulo router (a routed
// request's host is the router's, and its path says so whatever deps carried it: a
// sub-agent's has no router override), else "" (a LAN endpoint, a test host).
inline std::string parkProviderOf(const ProviderDeps& pd, const std::string& host, const std::string& path) {
  if (host == "api.anthropic.com") return "anthropic";
  if (host == "api.openai.com") return "openai";
  if (host == "api.mistral.ai") return "mistral";
  if (host == "api.z.ai" || host == "open.bigmodel.cn") return "zai";
  if (path.rfind("/router/", 0) == 0) return "cumulo";
  std::string base = pd.routerBase ? pd.routerBase() : std::string();
  const size_t sch = base.find("://");
  if (sch != std::string::npos) base = base.substr(sch + 3);
  base = base.substr(0, base.find_first_of("/:"));
  return !base.empty() && base == host ? "cumulo" : std::string();
}

// An answered request that refused for billing (a provider's every 402, the shared token
// table; the router by its reason)
// or with a refused key (401) closes the provider for EVERY seam, whatever called
// it: the head, a fold, a sub-agent dispatch or poll. One place, so no adapter can
// forget. A 403 is left to the typed seams (it may name one model or endpoint), and
// a success is noted only where a model call succeeded (a free session poll that
// answers 200 says nothing about the account's credit).
// `resending`: the wire sends this request once more, so that answer is the verdict.
inline void noteParkRefusal(const ProviderDeps& pd, const std::string& host, const std::string& path, int status,
                            const JsonDocument& doc, bool resending = false) {
  if (status < 400) return;
  const std::string prov = parkProviderOf(pd, host, path);
  if (prov.empty()) return;
  std::string text;
  serializeJson(doc, text);
  const uint32_t now = pd.nowMs ? pd.nowMs() : 0;
  const nimbus::orch::ParkKind kind = nimbus::orch::parkKindForProvider(prov.c_str(), status, text);
  // account_suspended is a 403 that closes every seam (the contract's park_auth); another
  // 403 may name one model or endpoint and stays with the typed seams.
  const nimbus::orch::ParkCause cause = nimbus::orch::parkCauseFor(text);
  const bool closes = kind == nimbus::orch::ParkKind::Billing ||
                      (kind == nimbus::orch::ParkKind::Auth &&
                       (status == 401 || cause == nimbus::orch::ParkCause::Suspended));
  if (!closes) {
    // Answered with no verdict on the account. A router answer that shows the account
    // stands ends a park outright; otherwise a due re-check waits another interval.
    if (nimbus::orch::providerPark().answerEndsPark(prov.c_str(), text))
      nimbus::orch::providerPark().noteSuccess(prov.c_str(), nimbus::orch::PaidSeam::Chat);
    else if (!resending && kind == nimbus::orch::ParkKind::None && nimbus::orch::providerPark().isProbing(prov.c_str()))
      nimbus::orch::providerPark().noteFailure(prov.c_str(), now);   // a poll says nothing: only the probe's own answer
    return;
  }
  const std::string key = prov == "cumulo" ? (pd.routerKey ? pd.routerKey() : std::string())
                                           : (pd.key ? pd.key(prov.c_str()) : std::string());
  nimbus::orch::providerPark().park(prov.c_str(), nimbus::orch::PaidSeam::Chat, nimbus::orch::parkKeyFingerprint(key),
                                    nimbus::orch::ProviderPark::Refusal{kind, status, cause}, now);
  hlog::logf("provider: %s parked for every seam (%s, HTTP %d)", prov.c_str(),
             nimbus::orch::parkKindSlug(kind), status);
}

// ---- the router's refusals that resend the same request (the refusal contract) --------
// A filter that keeps what a router refusal says on top of what the caller wants: the
// reason decides what the device does, so no route may filter it away.
inline JsonDocument routerRefusalFilter(const ProviderDeps& pd, const JsonDocument& filter) {
  JsonDocument wide = pd.alloc ? JsonDocument(pd.alloc) : JsonDocument();
  wide.set(filter);
  for (const char* k : {"reason", "error", "message", "retryable", "retryAfterMs", "maxAffordableOutputTokens"})
    wide[k] = true;
  return wide;
}

// The clamp: the wallet has credits, this call's worst case does not fit, and the body
// says what would. Lower the output cap to that number. False when no useful cap fits or
// this path takes none. Photo splices hold offsets into the body, so they move with it.
inline bool capRouterRequest(HttpRequest& req, const nimbus::orch::RouterAnswer& a) {
  if (a.maxAffordableOutputTokens < (int64_t)nimbus::orch::kRouterCapFloorTokens) return false;
  nimbus::orch::CapEdit edits[nimbus::orch::kCapEditMax];
  size_t n = 0;
  if (!nimbus::orch::capOutputTokens(req.body, req.path, (uint32_t)a.maxAffordableOutputTokens, edits, n)) return false;
  for (BodySplice& sp : req.splices) sp.at = nimbus::orch::applyCapEdits(sp.at, edits, n);
  req.cappedResend = true;
  hlog::logf("router: %s %s - resending once with the output capped at %u", req.path.c_str(), a.reason.c_str(),
             (unsigned)a.maxAffordableOutputTokens);
  return true;
}

// Whether the refusal in `doc` resends once, and the request made ready for it: the clamp
// capped, or (the same request, unchanged) a wait short enough to sit out here. Anything
// else is the caller's: fail the call or fail over. Never parks, never loops: the caller
// resends at most once.
inline bool prepareRouterResend(const ProviderDeps& pd, HttpRequest& req, const JsonDocument& doc) {
  std::string text;
  serializeJson(doc, text);
  const nimbus::orch::RouterAnswer a = nimbus::orch::readRouterAnswer(text);
  if (a.action() == nimbus::orch::RouterAction::RetryCapped && capRouterRequest(req, a)) return true;
  const bool waits = a.action() == nimbus::orch::RouterAction::RetryLater ||
                     (a.action() == nimbus::orch::RouterAction::RetryCapped && a.retryable);
  if (!waits || a.retryAfterMs == 0 || a.retryAfterMs > nimbus::orch::kRouterInlineRetryMaxMs || !pd.delayMs)
    return false;
  hlog::logf("router: %s %s - resending once after %u ms", req.path.c_str(), a.reason.c_str(),
             (unsigned)a.retryAfterMs);
  pd.delayMs(a.retryAfterMs);
  return true;
}

// ---- a cancel always goes out, and what the job spent is counted (lane QW4) -------
// The two requests that STOP paid work on the provider's side: OpenAI's
// POST .../v1/responses/<id>/cancel and Anthropic's user.interrupt event
// (POST .../v1/sessions/<id>/events with nothing but interrupts in it), direct or
// through the router (".../router/<upstream>/v1/..."). While the monthly ceiling pauses
// paid calls every other POST is refused before it leaves the device, but refusing a
// cancel leaves the job billing on the provider's side, so a cancel always goes out.
// The job engine forgets a cancelled job at once (it is never polled to its end), so
// the usage the job reached is read right after the cancel, with a free GET of the job
// itself, and counted toward the ceiling; a read that fails counts the session estimate
// (fail-closed, never zero).
enum class CancelKind : uint8_t { None = 0, Response, Session };
inline constexpr uint32_t kCancelUsageReadMs = 30000;   // the GET of the cancelled job
struct CancelOf {
  CancelKind kind = CancelKind::None;
  std::string jobPath;   // the job's own object: GET it for the usage so far
};

// True for a path whose first `end` characters read ".../<prefix><id><suffix>" with an id
// of one non-empty segment. Reads in place: every request passes here, and nothing that
// is not a cancel allocates.
inline bool isJobPath(const std::string& path, size_t end, const char* prefix, const char* suffix) {
  const size_t sl = std::strlen(suffix);
  if (end < sl || path.compare(end - sl, sl, suffix) != 0) return false;
  const size_t at = path.find(prefix);
  if (at == std::string::npos || at >= end) return false;
  const size_t from = at + std::strlen(prefix);
  if (end - sl <= from) return false;
  return path.find('/', from) >= end - sl;   // no '/' inside the id
}

// True when every event in an Anthropic events body is a user.interrupt (and there is
// one): an answer (user.message) starts paid work and is never let through.
inline bool onlyInterrupts(const std::string& body) {
  static const char kType[] = "\"type\":\"";
  static const char kInterrupt[] = "user.interrupt\"";
  size_t at = body.find(kType), n = 0;
  for (; at != std::string::npos; at = body.find(kType, at + 1), ++n)
    if (body.compare(at + sizeof(kType) - 1, sizeof(kInterrupt) - 1, kInterrupt) != 0) return false;
  return n > 0;
}

inline CancelOf cancelRequestOf(const char* method, const std::string& path, const std::string& body) {
  CancelOf c;
  if (std::strcmp(method, "POST") != 0) return c;
  const size_t end = std::min(path.find('?'), path.size());   // the path without a query
  if (isJobPath(path, end, "/v1/responses/", "/cancel")) {
    c.kind = CancelKind::Response;
    c.jobPath = path.substr(0, end - std::strlen("/cancel"));
  } else if (isJobPath(path, end, "/v1/sessions/", "/events") && onlyInterrupts(body)) {
    c.kind = CancelKind::Session;
    c.jobPath = path.substr(0, end - std::strlen("/events"));
  }
  return c;
}

inline bool meterCancelledJob(const ProviderDeps& pd, const char* host, uint16_t port, bool tls,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              const CancelOf& c);

// ---- a paid request that got no answer is counted (lane QW4, CUM-776) --------------
// A request that left the device and got no usable answer (no response by the deadline,
// a peer close, an answer cut in its headers or body) may well have been billed: the
// provider ran it whether or not the device heard back. No step meters a request with
// no answer, so the wire counts it at a conservative estimate (sentRequestEstimate: one
// input token per two characters sent, each photo at the image estimate, no output), on
// the provider and model the request named. One place for every head round, fold,
// single shot and sub-agent dispatch on every provider.

// The model a request body names ("" when none: priced at the provider's highest row).
inline std::string bodyModel(const std::string& body) {
  static const char kKey[] = "\"model\":\"";
  const size_t at = body.find(kKey);
  if (at == std::string::npos) return std::string();
  const size_t from = at + sizeof(kKey) - 1;
  const size_t end = body.find('"', from);
  if (end == std::string::npos || end - from >= nimbus::orch::kModelKeyCap) return std::string();
  return body.substr(from, end - from);
}

// True when `host` is the custom endpoint's (the base URL read like the custom adapter's
// parseBase: scheme, path and port dropped).
inline bool isCustomHost(const ProviderDeps& pd, const char* host) {
  std::string base = pd.customBase ? pd.customBase() : std::string();
  const size_t sch = base.find("://");
  if (sch != std::string::npos) base = base.substr(sch + 3);
  base = base.substr(0, base.find_first_of("/:"));
  return !base.empty() && base == host;
}

// Where an estimate is filed: by seamRouteFor (a routed request at its upstream's price, a
// known provider host on that provider, even when a head borrows the custom adapter as
// the Z.ai head does); an unknown host that is the custom endpoint as "custom" (priced by
// its switch: a keyless local model stays free); any other host fail-closed at the
// highest row.
inline nimbus::orch::SeamRoute estimateRoute(const ProviderDeps& pd, const char* host, const std::string& path,
                                             const std::string& model) {
  nimbus::orch::SeamRoute r = nimbus::orch::seamRouteFor(host, path.c_str(), model.c_str());
  const bool routed = path.rfind("/router/", 0) == 0;
  if (!routed && r.provider == "cumulo" && isCustomHost(pd, host)) r.provider = "custom";
  return r;
}

// Lane E2-UNA2: a call that only sets a helper up at Anthropic (its environment, its agent, its session) runs no model and
// costs nothing; the message to the session starts the run. The earlier engine counts such a one as before.
inline bool setsUpOnly(const char* host, const std::string& path) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  static const char kRouted[] = "/router/anthropic";
  const bool routed = path.rfind(kRouted, 0) == 0;
  if (!routed && std::strcmp(host, "api.anthropic.com") != 0) return false;
  const std::string p = routed ? path.substr(sizeof(kRouted) - 1) : path;
  return p.rfind("/v1/agents", 0) == 0 || p == "/v1/environments" || p == "/v1/sessions";
#else
  (void)host, (void)path;
  return false;
#endif
}

inline void meterUnanswered(const ProviderDeps& pd, const char* host, const HttpRequest& req, uint32_t heldMs) {
  if (setsUpOnly(host, req.path)) return;
  nimbus::orch::UnansweredRequest ur;   // round 3: output for the time it was held, a run's start
  ur.bodyChars = req.body.size();
  for (const BodySplice& s : req.splices) {   // a photo or a PDF as a picture, never by its length; a text by its length (E2-SUB1)
    if (s.base64) ++ur.images;
    else ur.bodyChars += spliceLen(s);
  }
  ur.heldMs = heldMs;
  ur.outputCap = nimbus::orch::bodyOutputCap(req.body);
  ur.startsRun = nimbus::orch::bodyStartsRun(req.path, req.body);
  const nimbus::orch::TokenUsage u = nimbus::orch::unansweredEstimate(ur);
  const std::string model = bodyModel(req.body);
  const nimbus::orch::SeamRoute r = estimateRoute(pd, host, req.path, model);
  nimbus::orch::meterSeamUsage(nimbus::orch::SpendSeam::Wire, r.provider.c_str(), r.model.c_str(), u);
  hlog::logf("provider: %s%s sent but no usable answer - counted at an estimate (%s %s, in=%u out=%u)",
             host, req.path.c_str(), r.provider.c_str(), r.model.empty() ? "(no model)" : r.model.c_str(),
             (unsigned)u.promptTokens, (unsigned)u.completionTokens);
}

// Runs meterCancelledJob when exchange() returns from a confirmed cancel (every return
// path), keeping the cancel's own transport record for its caller.
struct CancelMeterOnExit {
  const ProviderDeps& pd;
  const char* host;
  uint16_t port;
  bool tls;
  std::vector<std::pair<std::string, std::string>> headers;   // copied: the request moves its own
  CancelOf cancel;
  int status = 0;   // the cancel's own answer (exchange sets it on its return)
  CancelMeterOnExit(const ProviderDeps& p, const char* h, uint16_t po, bool t,
                    const std::vector<std::pair<std::string, std::string>>& hd, const CancelOf& c)
      : pd(p), host(h), port(po), tls(t), cancel(c) {
    if (cancel.kind != CancelKind::None) headers = hd;
  }
  CancelMeterOnExit(const CancelMeterOnExit&) = delete;
  CancelMeterOnExit& operator=(const CancelMeterOnExit&) = delete;
  // A confirmed cancel (2xx) only: one the provider did not confirm leaves the job with
  // the job engine, which keeps polling it and counts its spend when it ends (CUM-774);
  // reading it back here as well would count it twice.
  ~CancelMeterOnExit() {
    if (cancel.kind == CancelKind::None || status < 200 || status >= 300) return;
    const LastExchange cancelled = lastExchange();
    const bool settled = meterCancelledJob(pd, host, port, tls, headers, cancel);
    lastExchange() = cancelled;
    lastExchange().cancelUnsettled = !settled;
  }
};

// One provider REST exchange through the transport: complete request in, HTTP
// status out, response body filter-parsed into `doc` (the same bounded-memory
// ArduinoJson filter reads the pre-split adapters did from the socket - now
// from the returned body string). Returns the HTTP status code; 0 on transport
// failure (connect/TLS/timeout/arbiter - the pre-split adapters' 0 and -1
// returns both mapped to "network" at every call site, so they collapse here).
// `rateLimitHeaders` (optional): on an error response, the provider's
// x-ratelimit-* headers land there (see HttpRequest::errHeaders) - the quota
// window a 429 refused on. `splices` (optional): payloads written into the body at
// send time (http.h BodySplice: the photos of an R1 image turn).
inline int exchange(const ProviderDeps& pd, const char* host, uint16_t port, bool tls,
                    const char* method, const std::string& path,
                    std::vector<std::pair<std::string, std::string>> headers,
                    std::string body, uint32_t timeoutMs,
                    JsonDocument& doc, const JsonDocument& filter,
                    HeaderList* rateLimitHeaders = nullptr,
                    const BodySplices* splices = nullptr) {
  doc.clear();
  lastExchange() = LastExchange{};
  // Lane DEF: the monthly spend ceiling. A request that starts paid work (anything but
  // a GET poll, a DELETE, or a cancel of work already running) is refused before it
  // leaves the device - head rounds, sub dispatch, the fold, every provider and the
  // router - so the freeze never relies on the provider to stop (auto-recharge cannot
  // run away). Ahead of the bench's scripted answer below, so a fake provider is
  // refused too. Lane QW4: a cancel stops spend, so it always goes out (cancelRequestOf).
  const CancelOf cancel = cancelRequestOf(method, path, body);
  const bool paidRequest = std::strcmp(method, "GET") != 0 && std::strcmp(method, "DELETE") != 0 &&
                           cancel.kind == CancelKind::None;
  if (paidRequest && !nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Wire)) {
    lastExchange().spendFrozen = true;
    hlog::logf("provider: %s%s refused - %s", host, path.c_str(), nimbus::orch::kSpendFrozenError);
    return 0;
  }
  if (!pd.http) return 0;
  // Lane QW4: once a cancel was answered (or failed), on whichever return below, the
  // job's usage so far is read and counted; the caller still reads the cancel's outcome.
  CancelMeterOnExit meterAfter(pd, host, port, tls, headers, cancel);
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
  {   // test and host builds only: the bench's UNSENT verb (kTestUnsentStatus). The
    // scripted ANSWER (any other status) is the transport's seat now: the device
    // wraps its transport in TestAnswerTransport, so a scripted refusal walks the
    // production path - the RouterTap a Cumulo head holds above the transport, the
    // resend loop below - instead of bypassing both. Answering here read the router's
    // clamp 402 as an out-of-credit failover and could never show the capped resend
    // (lane CLAMP, bench row S10).
    int ovStatus = 0;
    std::string ovBody;
    if (testStatusOverride(host, ovStatus, ovBody) && ovStatus == kTestUnsentStatus) {
      lastExchange().unsent = lastExchange().unsentAtStart = true;
      hlog::logf("provider: TEST override: request to %s%s not sent (first write)", host, path.c_str());
      return 0;
    }
  }
#endif
  // On the heap (lane STACK): every provider request is built here, deep in a turn on
  // the Telegram poll task.
  const std::unique_ptr<HttpRequest> request(new HttpRequest());
  HttpRequest& req = *request;
  req.method = method;
  req.host = host;
  req.port = port;
  req.tls = tls;
  req.path = path;
  req.headers = std::move(headers);
  if (paidRequest) addRoutedDeadline(req.headers, path, timeoutMs);
  req.body = std::move(body);
  if (splices) req.splices = *splices;   // R1: photos written into the body at send time
  req.timeoutMs = timeoutMs;
  if (rateLimitHeaders) {
    req.errHeaderPrefix = "x-ratelimit";
    req.errHeaders = rateLimitHeaders;
  }
  // execJson parses the response into `doc` through the filter - on the device it
  // STREAMS off the socket (never buffering a fat connector-write body); on the
  // host/fake it filter-parses the scripted body string. Either way only the
  // filter-retained fields land in `doc`. Empty/garbage bodies leave doc cleared.
  std::string terr;
  const std::string parkProv = parkProviderOf(pd, host, req.path);
  wireParkLog();
  // The one re-check request of a parked provider is THIS request, claimed as it leaves:
  // nothing that merely reads the park can spend it (CUM-889).
  if (paidRequest && !parkProv.empty() && nimbus::orch::providerPark().isParked(parkProv.c_str()) &&
      nimbus::orch::providerPark().claimProbe(parkProv.c_str(), nimbus::orch::PaidSeam::Chat,
                                              pd.nowMs ? pd.nowMs() : 0))
    hlog::logf("fabric: %s re-check due - one probe request (%s)", parkProv.c_str(), path.c_str());
  const bool viaRouter = parkProv == "cumulo";
  JsonDocument routerFilter;
  if (viaRouter) routerFilter = routerRefusalFilter(pd, filter);
  const JsonDocument& answerFilter = viaRouter ? routerFilter : filter;
  int status = 0;
  for (int sends = 0;; ++sends) {
    const uint32_t sentAt = pd.monoMs ? pd.monoMs() : 0;
    status = pd.http->execJson(req, doc, answerFilter, terr);
    // Lane QW4 (CUM-776): sent, no usable answer: counted at an estimate.
    if (paidRequest && nimbus::orch::sentWithoutAnswer(status, terr)) {
      meterUnanswered(pd, host, req, pd.monoMs ? pd.monoMs() - sentAt : 0);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
      lastExchange().sentForNothing = true;
#endif
    }
    lastExchange().allocFailed = terr.find("alloc failed") != std::string::npos;
    const bool resend = sends == 0 && viaRouter && status >= 400 && terr.empty() && prepareRouterResend(pd, req, doc);
    noteParkRefusal(pd, host, req.path, status, doc, resend);
    if (!resend) break;
    doc.clear();
  }
  if (status == 0) {
    LastExchange& last = lastExchange();
    last.unsent = terr.find("body truncated") != std::string::npos ||
                  terr.find("head write failed") != std::string::npos;
    // The request head, or the first body slice ("write failed after 0 of N bytes"):
    // nothing reached the provider, and the device could not write at all.
    last.unsentAtStart = terr.find("head write failed") != std::string::npos ||
                         terr.find("after 0 of ") != std::string::npos;
    last.lowMem = terr.find("low memory") != std::string::npos;
    last.noResponse = terr.find("no response") != std::string::npos;
  }
  if (status == 0 && !terr.empty())
    hlog::logf("provider: transport fail %s%s: %s", host, path.c_str(), terr.c_str());
  // A response that arrived but did not parse leaves `doc` holding whatever was
  // read before the break - a fragment that looks like a thin-but-valid reply.
  // Drop it and log loudly: a partial provider response silently became an empty
  // or truncated answer with nothing anywhere to say why.
  else if (status != 0 && !terr.empty()) {
    hlog::logf("provider: %s%s status %d but %s -- discarding partial response",
               host, path.c_str(), status, terr.c_str());
    doc.clear();
    // A 2xx that did not arrive whole is a TRANSPORT failure (status 0), so every
    // step takes its transport branch: a cut body (the deadline or a peer close
    // mid-body) reads as no answer, a body too big for the device as such. It
    // used to return 200 with an empty doc, which the loops read as a model that
    // said nothing and answered with a forced "stalled" round. An error status
    // keeps its code (a Cloudflare HTML 502 is still an HTTP 502).
    if (status >= 200 && status < 300) {
      LastExchange& last = lastExchange();
      last.partial = true;
      last.tooLarge = terr.find("NoMemory") != std::string::npos ||
                      terr.find("too large") != std::string::npos;
      last.noResponse = terr.find("IncompleteInput") != std::string::npos;
      return 0;
    }
  }
  return meterAfter.status = status;
}

// Lane QW4: what a cancelled job's own object says it billed: the tokens, the model, and
// the runs billed per call beside the tokens (OpenAI's web_search_call and
// code_interpreter_call output items; an Anthropic session's server tool counts).
struct CancelledBill {
  nimbus::orch::TokenUsage u;
  std::string model;
  uint32_t webRuns = 0;
  bool container = false;
  bool worked = false;   // the job lists output: it ran, whatever its usage says
};

inline CancelledBill openaiJobBill(const JsonDocument& doc) {
  CancelledBill b;
  b.u = nimbus::orch::tokenUsageFromJson(doc["usage"].as<ArduinoJson::JsonObjectConst>());
  b.model = doc["model"] | "";
  for (ArduinoJson::JsonObjectConst item : doc["output"].as<ArduinoJson::JsonArrayConst>()) {
    b.worked = true;
    const std::string ty = item["type"] | "";
    if (ty == "web_search_call") ++b.webRuns;
    if (ty == "code_interpreter_call") b.container = true;
  }
  return b;
}

inline CancelledBill anthropicJobBill(const JsonDocument& doc) {
  CancelledBill b;
  b.u = nimbus::orch::anthropicSessionUsage(doc["usage"].as<ArduinoJson::JsonVariantConst>());
  const ArduinoJson::JsonVariantConst m = doc["agent"]["model"];
  b.model = m.is<const char*>() ? std::string(m.as<const char*>()) : std::string(m["id"] | "");
  const ArduinoJson::JsonVariantConst tools = doc["usage"]["server_tool_use"];
  b.webRuns = (tools["web_search_requests"] | 0u) + (tools["web_fetch_requests"] | 0u);
  return b;
}

// Lane QW4: the usage a cancelled job reached, read with a GET of the job (it passes
// the paid-call gate) and counted as the sub-agent's spend. A job that never started
// (no tokens, no output: a cancelled OpenAI run reports 0/0, as recorded live on
// 26 Oct 2026) counts nothing, and so does a job the provider no longer has (404, 410);
// a job that lists output but reports no tokens, or whose read could not be made
// (no answer, a refused key, a busy or failing provider), counts the session estimate at
// the provider's price (fail-closed).
// Round 3 (merge review blocker 2): an Anthropic interrupt is processed asynchronously and
// a session reports its tokens once it is idle, so its read counts only when the session
// says it stopped (idle, terminated). Still running, or not readable: nothing is counted
// here and false is returned (the stop is not settled), so the job engine keeps the
// helper on its stop list and counts the final usage when it settles. An OpenAI cancel
// answers with the cancelled run itself, so its read is always final.
// Idle is also how a session reads before its message started the run (a fresh session
// is idle), so only an idle session that ran (active time, or usage) has stopped.
inline bool sessionSettled(int code, const JsonDocument& doc) {
  const char* st = doc["status"] | "";
  if (code != 200) return false;
  if (std::strcmp(st, "terminated") == 0) return true;
  if (std::strcmp(st, "idle") != 0) return false;
  const ArduinoJson::JsonVariantConst usage = doc["usage"];
  if ((usage["active_seconds"] | 0.0) > 0.0) return true;
  const nimbus::orch::TokenUsage u = nimbus::orch::anthropicSessionUsage(usage);
  return !u.empty() || u.cacheReadTokens || u.cacheWriteTokens;
}

// What the read says the cancelled job billed; `estimate` set when it is the session
// estimate (unread, or work listed with no tokens).
inline CancelledBill cancelledBillOf(const CancelOf& c, int code, const JsonDocument& doc, bool& estimate) {
  CancelledBill b;
  if (code == 200) b = c.kind == CancelKind::Response ? openaiJobBill(doc) : anthropicJobBill(doc);
  const bool noTokens = b.u.empty() && !b.u.cacheReadTokens && !b.u.cacheWriteTokens;
  const bool unread = code <= 0 || code == 401 || code == 403 || code == 429 || code >= 500;
  estimate = unread || (code == 200 && b.worked && noTokens);
  if (estimate) {
    b.u = nimbus::orch::TokenUsage{};
    b.u.promptTokens = nimbus::orch::kSessionInputEstimateTokens;   // unread or unreported: never zero
    b.u.responses = 1;
  }
  return b;
}

inline bool meterCancelledJob(const ProviderDeps& pd, const char* host, uint16_t port, bool tls,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              const CancelOf& c) {
  // On the heap (lane STACK): this runs inside exchange()'s own exit, deep in a turn on
  // the Telegram poll task (two documents, the bill and the route: about 260 B).
  struct MeterLocals {
    JsonDocument filter;
    JsonDocument doc;
  };
  const std::unique_ptr<MeterLocals> locals(new MeterLocals());
  JsonDocument& filter = locals->filter;
  filter["usage"] = true;
  filter["model"] = true;
  filter["status"] = true;
  filter["agent"]["model"] = true;
  filter["output"].add<JsonObject>()["type"] = true;
  JsonDocument& doc = locals->doc;
  const int code = exchange(pd, host, port, tls, "GET", c.jobPath, headers, std::string(),
                            kCancelUsageReadMs, doc, filter);
  if (c.kind == CancelKind::Session && !sessionSettled(code, doc)) {
    hlog::logf("provider: interrupt of %s%s accepted, the session has not stopped yet (read %d, %s) - "
               "counted when it does", host, c.jobPath.c_str(), code, doc["status"] | "unread");
    return false;
  }
  bool estimate = false;
  const std::unique_ptr<CancelledBill> bill(new CancelledBill(cancelledBillOf(c, code, doc, estimate)));
  CancelledBill& b = *bill;
  const std::unique_ptr<const nimbus::orch::SeamRoute> route(
      new nimbus::orch::SeamRoute(nimbus::orch::seamRouteFor(host, c.jobPath.c_str(), b.model.c_str())));
  const nimbus::orch::SeamRoute& r = *route;
  nimbus::orch::billBeyond(r.provider, r.model, countedAlready(), b.u);
  nimbus::orch::meterSeamUsage(nimbus::orch::SpendSeam::Sub, r.provider.c_str(), r.model.c_str(), b.u);
  nimbus::orch::meterSubSearchRuns(r.provider.c_str(), b.webRuns);
  if (b.container)
    nimbus::orch::meterSeamMicro(nimbus::orch::SpendSeam::Sub, r.provider.c_str(),
                                 nimbus::orch::kProviderContainerMicro);
  hlog::logf("provider: cancelled job %s%s counted (%s in=%u out=%u web=%u%s)", host, c.jobPath.c_str(),
             r.provider.c_str(), (unsigned)b.u.promptTokens, (unsigned)b.u.completionTokens,
             (unsigned)b.webRuns, estimate ? ", estimated" : "");
  return true;
}

// ---- typed step failures (lane K) ------------------------------------------------

// A provider's error message as one log-safe line: control bytes become spaces
// (provider text can never forge a second log line, or reach the owner's reply
// with them), capped at 300 bytes on a character boundary.
inline std::string oneLine(std::string s) { return nimbus::orch::oneLineText(std::move(s)); }

// "<what> HTTP <status>[: <provider message>]" - the one shape every adapter's
// error line takes (classifyStepError reads the status back from it).
inline std::string httpErrLine(const char* what, int code, const std::string& msg) {
  return nimbus::orch::providerErrLine(what, code, msg);   // the one helper (CUM-620)
}

// F25 + the one time policy: a round's socket timeout is the turn's remaining
// budget, at most `ceilingMs` (the host's head ceiling), at least kMinRoundMs so a
// near-exhausted final round still gets a real answer. budgetMs == UINT32_MAX (no
// deadline) gives the ceiling.
inline uint32_t clampRoundMs(uint32_t budgetMs, uint32_t ceilingMs) {
  if (budgetMs >= ceilingMs) return ceilingMs;
  return budgetMs < kMinRoundMs ? kMinRoundMs : budgetMs;
}

// The error line for a request that got no usable HTTP answer, one rule for every
// head (CUM-544 hoisted from the custom head): "timeout: the provider did not
// answer in time" when the request went out and the silence used (nearly) the whole
// round, so the fabric fails over without a same-host retry and the owner hears the
// real reason; "low memory: ..." on memory evidence; else "network" (one retry).
// Memory evidence wins over a body too large to hold: a parse that ran out of memory
// (NoMemory) while an allocation failure was recorded is the device out of memory,
// LowMemory (no retry, no switch: another provider cannot give the device more
// memory, it only spends money). Without evidence a body too large stays Cut.
inline std::string headTransportError(const ProviderDeps& pd, uint32_t sentAtMs, uint32_t timeoutMs) {
  const LastExchange& last = lastExchange();
  if (last.allocFailed) return "low memory: the device could not make the request";
  if (last.tooLarge) return "response too large for the device";
  const uint32_t waited = pd.nowMs ? pd.nowMs() - sentAtMs : timeoutMs;
  if (last.noResponse && waited >= timeoutMs - timeoutMs / 10)
    return "timeout: the provider did not answer in time";
  return transportError(pd);
}

// Fail a head step on a transport failure, typed (Timeout / LowMemory / Cut for a
// body too large to hold / Transport).
inline void transportFailure(const ProviderDeps& pd, uint32_t sentAtMs, uint32_t timeoutMs,
                             nimbus::orch::HeadStep& out) {
  out.ok = false;
  out.error = headTransportError(pd, sentAtMs, timeoutMs);
  out.kind = nimbus::orch::classifyStepError(out.error);
  // A request the spend ceiling refused fails the same way on every host: typed like
  // an unreadable request (never retried, never switched, never parks a provider).
  if (lastExchange().spendFrozen) out.kind = nimbus::orch::StepErr::BadRequest;
}

// Fail a head step on an HTTP answer that is not a 200: `error` is the log/owner
// line ("messages HTTP 400: ..."), `providerText` everything the provider said
// (message, type, code) for the billing and unreadable-body markers.
inline void httpFailure(nimbus::orch::HeadStep& out, int code, const std::string& error,
                        const std::string& providerText) {
  out.ok = false;
  out.error = error;
  out.httpStatus = code;
  out.kind = nimbus::orch::classifyHttpStatus(code, providerText);
}

// A loop that ended without a final turn: `err` names why, and a cut keeps what it
// wrote (CUM-621): the engine salvages the finished part of the cut orch_turn with
// its honest marker (lane L) instead of the bare cut line. Always false.
inline bool loopFailed(const nimbus::orch::HeadOutcome& res, std::string& outJson, std::string& err) {
  err = res.error.empty() ? std::string("loop failed") : res.error;
  if (!res.partialTurn.empty()) outJson = res.partialTurn;
  return false;
}

// A cut that survived the in-step headroom retry: never finished, never
// dispatched; the cut orch_turn arguments stay in finalTurn for the salvage.
inline void cutFailure(nimbus::orch::HeadStep& out, const std::string& why, uint32_t tokens) {
  out.ok = false;
  out.finished = false;
  out.toolCalls.clear();
  out.cut = why;
  out.kind = nimbus::orch::StepErr::Cut;
  out.error = tokens ? "cut at the output limit (" + std::to_string(tokens) + " tokens)"
                     : "cut at the output limit (" + why + ")";
  hlog::logf("provider: %s", out.error.c_str());
}

// Cumulo router HEAD rewrite (CUM-242). When `pd` carries a router override
// (routerBase() non-empty), rewrite an upstream head request IN PLACE to travel
// through the router: host <- bare routerBase() (scheme/port honoured: an
// "http://" base is plain HTTP on port 80, anything else is TLS on 443, an
// explicit ":port" wins), path <- "/router/<upstream>" + path, and the client's
// own auth (Authorization / x-api-key) is dropped and replaced by a single
// "Authorization: Bearer routerKey()" - the router validates that cumulo key and
// injects the upstream's real provider key server-side. `upstream` is the wire's
// own provider ("anthropic" | "openai" | "mistral"). Returns true when it
// rewrote; a no-op returning false leaves everything byte-identical to the direct
// wire (so a device with no Cumulo head, and every existing wire test, is
// untouched). Kept here, next to exchange(), so all three provider files share
// ONE rewrite and it cannot drift between them.
// The mutable request coordinates applyRouter rewrites in place. Bundled into one
// struct so callers build it once and hand it straight to exchange() (and so the
// helper stays under the args<=6 complexity gate).
struct UpstreamReq {
  std::string host;
  uint16_t port = 443;
  bool tls = true;
  std::string path;
  std::vector<std::pair<std::string, std::string>> headers;
};
// Drop the client's own upstream auth headers in place (case-insensitive). The
// router sets the real provider auth itself, so Authorization / x-api-key from the
// device must not ride the request. Split out to keep applyRouter under the gate.
inline void dropClientAuth(std::vector<std::pair<std::string, std::string>>& headers) {
  std::vector<std::pair<std::string, std::string>> kept;
  kept.reserve(headers.size() + 1);
  for (auto& h : headers) {
    std::string k = h.first;
    for (char& c : k) c = (char)tolower((unsigned char)c);
    if (k == "authorization" || k == "x-api-key") continue;
    kept.push_back(std::move(h));
  }
  headers.swap(kept);
}
inline bool applyRouter(const ProviderDeps& pd, const char* upstream, UpstreamReq& r) {
  std::string base = pd.routerBase ? pd.routerBase() : std::string();
  if (base.empty()) return false;
  const bool http = base.rfind("http://", 0) == 0;   // plain HTTP only when explicit
  r.tls  = !http;
  r.port = http ? 80 : 443;
  size_t sch = base.find("://"); if (sch != std::string::npos) base = base.substr(sch + 3);
  size_t sl  = base.find('/');   if (sl  != std::string::npos) base = base.substr(0, sl);
  size_t colon = base.find(':');
  if (colon != std::string::npos) {
    r.port = (uint16_t)atoi(base.c_str() + colon + 1);
    base = base.substr(0, colon);
  }
  r.host = base;
  r.path = std::string("/router/") + upstream + r.path;
  dropClientAuth(r.headers);
  std::string rk = pd.routerKey ? pd.routerKey() : std::string();
  // SECURITY (mirror custom.cpp's keyless-http contract): the Cumulo key is the
  // master "one key, all upstreams" credential - NEVER put it on a cleartext
  // socket. A plain-http base (a LAN rig) gets NO Authorization header rather than
  // leaking cumulo_sk_ to a passive sniffer; the router requires auth, so an http
  // base then fails honestly (use https). A missing routerKey also adds nothing.
  if (rk.empty()) return true;
  if (http)
    hlog::logf("router: base is http:// - NOT sending the Cumulo key in cleartext (use https)");
  else
    r.headers.push_back({"Authorization", "Bearer " + rk});
  return true;
}

// A sub-session dispatch the provider refused with HTTP 429: hand the quota window
// back through the Directive (when the caller asked for it) and report RateLimited,
// so the spawn refusal names the window the way a head-turn 429 does (CUM-465).
inline FabricErr rateLimited(const Directive& d, RateLimit window) {
  if (d.rateLimit) *d.rateLimit = window;
  return FabricErr::RateLimited;
}
// The same, for a provider that names the window only in its error text (OpenAI's
// "... requests per day (RPD)", an Anthropic-style "per minute", Z.ai, the Cumulo
// router): logged, then read the way a head turn's 429 text is read.
inline FabricErr rateLimitedByText(const Directive& d, const char* who, const char* text) {
  hlog::logf("%s: dispatch HTTP 429: %s", who, text);
  return rateLimited(d, rateLimitFromText(text));
}

// Serialize a request document into ONE contiguous string (the transport then
// writes it in a single client.write - the serialize-into-one-buffer rule; on
// the device the string's storage lands in PSRAM via the >=128 B malloc spill).
inline std::string serializeBody(const JsonDocument& d) {
  std::string out;
  nimbus::serializeStrictJson(d, out);
  return out;
}

// ---- the provider-bound string class (UTF-8 + the 64 KB ceiling) -------------
// A provider rejects a body that is not valid UTF-8, or one where a string went
// missing, with a 400 that is decided before any output: free, deterministic, and
// identical on every other host. Two layers keep a request clean:
//   1. putModelStr / putFieldStr at every renderer: repair invalid UTF-8 and (for
//      clippable data) clip under kJsonStrGuard with a visible note;
//   2. serializeChecked over the whole document: the last line of defence. It
//      refuses a request with a dropped string, a string over kJsonStrGuard, or
//      invalid UTF-8, and names the tool (or field) the bad text came from, so a
//      renderer that skipped layer 1 fails closed and loudly, before the send.

// Tool results, call arguments and replayed prose: repaired, then clipped
// UTF-8-safe to kJsonStrGuard with a "[cut: kept K of N bytes]" note inside the
// cap. `what` names the source in the one log line a repair or clip writes.
// `dst` is the member or element proxy being written (c["text"]): a proxy is
// assigned, never converted to a JsonVariant first - a converted proxy for a
// member that does not exist yet is a null variant that ignores the write.
template <typename Dst>
inline void putModelStr(Dst&& dst, const std::string& v, const char* what) {
  if (v.size() <= nimbus::orch::kJsonStrGuard && nimbus::utf8Valid(v)) {
    dst = v;
    return;
  }
  std::string t = v;
  const size_t fixed = nimbus::utf8Repair(t);
  const bool clipped = nimbus::utf8ClipNoted(t, nimbus::orch::kJsonStrGuard);
  if (fixed) hlog::logf("utf8: repaired %u sequence(s) in %s", (unsigned)fixed, what);
  if (clipped) hlog::logf("wire: clipped %s from %u B", what, (unsigned)v.size());
  dst = t;
}

// The system prompt and the user seed: repaired, never clipped - a longer one is
// refused whole by serializeChecked ("request field over 60 KB") rather than sent
// with its tail silently gone.
template <typename Dst>
inline void putFieldStr(Dst&& dst, const std::string& v, const char* what) {
  if (nimbus::utf8Valid(v)) {
    dst = v;
    return;
  }
  std::string t = v;
  const size_t fixed = nimbus::utf8Repair(t);
  hlog::logf("utf8: repaired %u sequence(s) in %s", (unsigned)fixed, what);
  dst = t;
}

namespace detail {
// Bounded id -> tool-name pairs: a tool_use/function_call/tool_calls entry names
// the tool, its result names only the id.
struct ToolIds {
  static constexpr size_t kMax = 48;
  const char* id[kMax];
  const char* name[kMax];
  size_t n = 0;
  const char* find(const char* want) const {
    for (size_t i = 0; want && i < n; i++)
      if (!strcmp(id[i], want)) return name[i];
    return nullptr;
  }
};
inline const char* objName(JsonObjectConst o) {
  const char* nm = o["name"] | (const char*)nullptr;
  return nm ? nm : (o["function"]["name"] | (const char*)nullptr);
}
inline void collectToolIds(JsonVariantConst v, ToolIds& ids) {
  if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>()) collectToolIds(e, ids);
    return;
  }
  if (!v.is<JsonObjectConst>()) return;
  JsonObjectConst o = v.as<JsonObjectConst>();
  const char* nm = objName(o);
  const char* id = o["id"] | (const char*)nullptr;
  if (!id) id = o["call_id"] | (const char*)nullptr;
  if (nm && id && ids.n < ToolIds::kMax) {
    ids.id[ids.n] = id;
    ids.name[ids.n] = nm;
    ids.n++;
  }
  for (JsonPairConst kv : o) collectToolIds(kv.value(), ids);
}
// The first string that would make the body bad; `top` is the request field it
// sits under, `tool` the tool it belongs to (nullptr = none).
struct BadText {
  bool found = false;
  bool tooLong = false;
  size_t size = 0;
  std::string where;
};
// Where a bad string sits, for the error: the tool it belongs to, else the field.
struct TextPlace {
  const char* top;    // the request field (system, messages, input, ...)
  const char* key;    // the string's own key
  const char* tool;   // the tool it belongs to; nullptr = none
};
inline void checkText(JsonVariantConst v, const TextPlace& at, BadText& bad) {
  const JsonString s = v.as<JsonString>();
  const bool tooLong = s.size() > nimbus::orch::kJsonStrGuard;
  if (!tooLong && nimbus::utf8Valid(s.c_str(), s.size())) return;
  bad.found = true;
  bad.tooLong = tooLong;
  bad.size = s.size();
  bad.where = at.tool ? std::string("tool ") + at.tool : std::string(at.top);
  if (at.key && *at.key && strcmp(at.key, at.top) != 0) bad.where += std::string(" (") + at.key + ")";
}
// The tool an object belongs to: a result names it by id, a call or a tool message
// by name; otherwise it inherits its parent's.
inline const char* toolOf(JsonObjectConst o, const ToolIds& ids, const char* parent) {
  for (const char* idKey : {"tool_use_id", "call_id", "tool_call_id"}) {
    const char* nm = ids.find(o[idKey] | (const char*)nullptr);
    if (nm) return nm;
  }
  const char* nm = objName(o);
  return nm ? nm : parent;
}
inline void findBadText(JsonVariantConst v, const TextPlace& at, const ToolIds& ids, BadText& bad) {
  if (bad.found) return;
  if (v.is<const char*>()) {
    checkText(v, at, bad);
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst e : v.as<JsonArrayConst>()) findBadText(e, at, ids, bad);
  } else if (v.is<JsonObjectConst>()) {
    JsonObjectConst o = v.as<JsonObjectConst>();
    const char* tool = toolOf(o, ids, at.tool);
    for (JsonPairConst kv : o)
      findBadText(kv.value(), TextPlace{at.top, kv.key().c_str(), tool}, ids, bad);
  }
}
}  // namespace detail

// Serialize `d` into `out` only when every string in it is whole, at most
// kJsonStrGuard bytes and valid UTF-8. Otherwise `out` is left empty, `err` names
// what is wrong and where ("request text is not valid UTF-8: tool files_search
// (content)"), and the caller fails the step as a bad request (no
// same-host retry and no switch: the same body is just as bad on every host).
inline bool serializeChecked(const JsonDocument& d, std::string& out, std::string& err) {
  out.clear();
  if (d.overflowed()) {
    err = "request field over 64 KB (dropped while the request was built)";
    hlog::logf("wire: %s", err.c_str());
    return false;
  }
  detail::ToolIds ids;
  detail::collectToolIds(d.as<JsonVariantConst>(), ids);
  detail::BadText bad;
  if (d.is<JsonObjectConst>()) {
    for (JsonPairConst kv : d.as<JsonObjectConst>()) {
      const char* top = kv.key().c_str();
      detail::findBadText(kv.value(), detail::TextPlace{top, top, nullptr}, ids, bad);
    }
  } else {
    detail::findBadText(d.as<JsonVariantConst>(), detail::TextPlace{"body", "", nullptr}, ids, bad);
  }
  if (bad.found) {
    err = bad.tooLong ? "request field over 60 KB: " + bad.where + " (" +
                            std::to_string((unsigned)bad.size) + " B)"
                      : "request text is not valid UTF-8: " + bad.where;
    hlog::logf("wire: %s", err.c_str());
    return false;
  }
  nimbus::serializeStrictJson(d, out);
  return true;
}

// A sub-agent's result into the fixed ResultEnvelope.reply buffer: whole when it
// fits, else cut on a character boundary with a visible "[cut at 16 KB]" marker
// inside the buffer, and repaired when the provider text was not valid UTF-8. A
// raw byte cut used to split a character that then rode the next head prompt.
// Appends in pieces (several agent messages, a closing note); the first piece that
// does not fit ends the buffer with the marker. L19-36: from that piece on, the
// writer keeps the WHOLE reply in the overflow record (reply_overflow.h), so a
// caller keeps feeding it every piece even after append() returns false, and the
// job engine spills it to the card (the envelope used to be the only copy).
inline constexpr const char* kReplyCutMarker = nimbus::orch::kEnvelopeCutMarker;   // "\n[cut at 16 KB]"
struct ReplyWriter {
  char* out;
  size_t cap;        // sizeof the buffer, NUL included
  size_t used = 0;
  size_t textEnd = 0;   // where the reply text ends (a marker or a tail may follow)
  size_t whole = 0;     // bytes of reply so far, what the buffer did not take included
  bool cut = false;
  ReplyWriter(char* o, size_t c) : out(o), cap(c) {
    if (cap) out[0] = 0;
    replyOverflowReset();
  }
  // Append `n` bytes of `s`; false once the buffer is full (the marker is in).
  bool append(const char* s, size_t n) {
    if (cap == 0) return false;
    std::string fixed;
    if (!nimbus::utf8Valid(s, n)) {
      fixed.assign(s, n);
      nimbus::utf8Repair(fixed);
      s = fixed.data();
      n = fixed.size();
    }
    whole += n;
    if (cut) {
      replyOverflowAppend(s, n);
      return false;
    }
    if (used + n <= cap - 1) {
      memcpy(out + used, s, n);
      used += n;
      textEnd = used;
      out[used] = 0;
      return true;
    }
    replyOverflowStart(out, textEnd);   // the reply so far, before any tail
    replyOverflowAppend(s, n);
    const size_t mk = strlen(kReplyCutMarker);
    size_t room = cap - 1 > used + mk ? cap - 1 - used - mk : 0;
    if (room == 0) {   // no room left after what is in: back the text up for the marker
      used = cap - 1 > mk ? (size_t)nimbus::utf8CapLen(out, (int)used, (int)(cap - 1 - mk)) : 0;
    } else {
      const size_t keep = (size_t)nimbus::utf8CapLen(s, (int)n, (int)room);
      memcpy(out + used, s, keep);
      used += keep;
    }
    textEnd = used;
    const size_t m = mk < cap - 1 - used ? mk : cap - 1 - used;
    memcpy(out + used, kReplyCutMarker, m);
    used += m;
    out[used] = 0;
    cut = true;
    return false;
  }
  bool append(const std::string& s) { return append(s.data(), s.size()); }
  // Append `tail` WHOLE (a note that is the only channel for what it reports, so it
  // must never be the thing that gets dropped): when text and tail do not both fit,
  // the text before it is cut on a character boundary, marker included.
  void appendTail(const std::string& tail) {
    if (cap == 0 || tail.size() >= cap) return;
    const size_t target = cap - 1 - tail.size();
    if (!cut && used <= target) {
      memcpy(out + used, tail.data(), tail.size());
      used += tail.size();
      out[used] = 0;
      return;
    }
    if (!cut) replyOverflowStart(out, textEnd);   // the tail cuts the reply: keep it whole (L19-36)
    const size_t mk = strlen(kReplyCutMarker);
    const size_t text = textEnd;   // the reply text, before any marker or earlier tail
    const size_t room = target > mk ? target - mk : 0;
    used = (size_t)nimbus::utf8CapLen(out, (int)text, (int)(text < room ? text : room));
    textEnd = used;
    if (used + mk <= target) {
      memcpy(out + used, kReplyCutMarker, mk);
      used += mk;
    }
    memcpy(out + used, tail.data(), tail.size());
    used += tail.size();
    out[used] = 0;
    cut = true;
  }
};

// JsonDocument bound to the deps allocator (device: PSRAM) or the default.
inline JsonDocument makeDoc(const ProviderDeps& pd) {
  return pd.alloc ? JsonDocument(pd.alloc) : JsonDocument();
}

inline std::string s(const std::function<std::string()>& f) { return f ? f() : std::string(); }

// The system prompt for ONE round. On the forced tool-less round (capReason set)
// it carries kFinalRoundNotice, which tells the model its tools are gone, why,
// and that there is no later turn.
//
// ⚠ Without this every provider confabulated: the loop removed the tools
// silently, and rather than admit it could not finish, each model promised work
// it would never do ("I'll report back when the scan finishes"). The device then
// went quiet. Reproduced on the host against all three providers - see
// kFinalRoundNotice in nimbus/orch/head_loop.h.
inline std::string roundInstructions(const std::string& instructions,
                                     const std::string& capReason) {
  if (capReason.empty()) return instructions;
  const char* why = nimbus::orch::capReasonText(capReason);
  std::string notice = nimbus::orch::kFinalRoundNotice;
  const size_t at = notice.find("%s");
  if (at != std::string::npos) notice.replace(at, 2, why);
  // The notice is the load-bearing part of the final round, so it always fits:
  // when the prompt plus the notice would pass the string ceiling, the prompt's
  // tail gives way (on a character boundary) instead of the whole field going null.
  if (instructions.size() + notice.size() > nimbus::orch::kJsonStrGuard) {
    const int keep = nimbus::utf8CapLen(instructions.data(), (int)instructions.size(),
                                        (int)(nimbus::orch::kJsonStrGuard - notice.size()));
    return instructions.substr(0, (size_t)keep) + notice;
  }
  return instructions + notice;
}

}  // namespace wire
}  // namespace providers
}  // namespace agent
