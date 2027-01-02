// One exchange of the plain engine (plain/exchange.h), lane RB-EX: the output cap for the
// real body, the body budget and check, the post, the retry policy per error class, cut
// handling, and the qualification rule for fallback and ladder targets (PRD section 7).
#include "nimbus/harness/plain/exchange.h"

#include <algorithm>
#include <cctype>
#include <new>
#include <string>
#include <utility>

#include "nimbus/harness/log.h"   // hlog: a refusal's own words go to the log (E2-COPYA)
#include "nimbus/harness/output_caps.h"
#include "nimbus/harness/platform.h"
#include "nimbus/harness/plain/deliver.h"   // person_words: the person's lines (E2-COPYA)
#include "nimbus/harness/plain/guards.h"   // kGuardOutputTokens (E2-UNA1)
#include "nimbus/harness/plain/route.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/harness/providers.h"   // kRoutedDeadlineHeader, kRoutedDeadlineSlackMs
#include "nimbus/harness/router_refusal.h"   // the router's refusal ladder (E2-Z6 G30)
#include "nimbus/orch/spend_guard.h"         // sentWithoutAnswer, sentRequestEstimate (E2-UNA1)
#include "providers/wire.h"                 // lastExchange: a hung read against a body cut short (E2-Z6 G34)
#include "nimbus/orch/billing_refusal.h"
#include "nimbus/orch/head_loop.h"   // classifyHttpStatus: engine 1's switch rule (E2-P-FO)
#include "nimbus/orch/compact.h"   // isContextOverflowError: each provider's words for a size refusal
#include "nimbus/orch/provider_error.h"   // providerErrorText: the message of a provider's error body
#include "nimbus/orch/psram_alloc.h"   // workingAlloc: the exchange state off the stack
#include "nimbus/orch/request_budget.h"
#include "nimbus/orch/router_refusals.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/rules.h"   // kPhotoCapBytes: a photo against the body cap
#include "nimbus/orch/wire_errors.h"   // classifyProvider: the router's one error order
#include "nimbus/orch/wire_limits.h"
#include "nimbus/utf8.h"
#include "providers/plain_body.h"   // the body check counts strings as the writer does

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
namespace hq = nimbus::orch::headqual;

// The provider slugs of the qualification table.
constexpr const char* kSlugs[] = {"anthropic", "openai", "mistral", "zai", "cumulo", "custom"};

std::string lower(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = (char)std::tolower((unsigned char)c);
  return o;
}

// What one answer means for the policy.
struct Verdict {
  ExchangeErr err = ExchangeErr::None;
  orch::RouterAction action = orch::RouterAction::None;   // a routed refusal's contract action
  uint32_t retryAfterMs = 0;
  int64_t capTokens = -1;
  orch::caps::ErrClass cls = orch::caps::ErrClass::BadRequest;   // the classifier's class (when it classed one)
  uint16_t refusedFields = 0;   // the optional fields a 400 or 422 refused (caps::refused::)
  bool byText = false;          // E2-PARK1: a billing class the message words alone decided
};

// A routed refusal that names a reason the contract knows: decided by the reason.
bool routerVerdict(const std::string& body, Verdict& v) {
  const orch::RouterAnswer a = orch::wire::readRouterAnswerE2(body);
  if (!a.row) {
    if (a.reason.empty()) return false;
    v.err = ExchangeErr::Other;   // a reason this image does not know: a per-call failure
    return true;
  }
  v.action = a.action();
  v.retryAfterMs = a.retryAfterMs;
  v.capTokens = a.maxAffordableOutputTokens;
  switch (v.action) {
    case orch::RouterAction::ParkBilling:
    case orch::RouterAction::ParkAuth: v.err = ExchangeErr::KeyRefused; break;
    case orch::RouterAction::RetryLater:
    case orch::RouterAction::RetryCapped: v.err = ExchangeErr::RateLimited; break;
    case orch::RouterAction::FailOver: v.err = ExchangeErr::Server; break;
    default: v.err = a.reason == "request_too_large" ? ExchangeErr::ContextRefused : ExchangeErr::Other;
  }
  return true;
}

// By the order of ROUTER-DESIGN.md section 9 (nimbus/orch/wire_errors.h), with the marker rows
// of `provider` (a routed head's upstream; "" = the generic rules alone, as before the router).
Verdict classify(int status, const std::string& body, bool routed, const std::string& provider) {
  namespace w = orch::wire;
  using E = ExchangeErr;
  // By orch::caps::ErrClass: a refused field, an unknown model, a bad request and a refusal are Other.
  static constexpr ExchangeErr kByClass[] = {E::Transport,  E::RateLimited, E::Server, E::KeyRefused,
                                             E::KeyRefused, E::KeyRefused,  E::ContextRefused, E::Other,
                                             E::Other,      E::Other,       E::Other};
  static_assert(sizeof(kByClass) / sizeof(kByClass[0]) == (size_t)orch::caps::ErrClass::Refusal + 1, "one per class");
  Verdict v;
  const bool ok = status >= 200 && status < 300;
  if (!ok && status > 0 && routed && routerVerdict(body, v)) return v;
  // The contract parks the router only by its reason: a routed 401, 402 or 403 that names
  // none (a proxy, a balancer) is a per-call failure.
  if (routed && status >= 401 && status <= 403) {
    v.err = ExchangeErr::Other;
    return v;
  }
  const w::Classified c = w::classifyProvider(w::markerSetFor(provider), status, body);
  if (!c.error) return v;
  v.err = kByClass[(size_t)c.cls];
  v.cls = c.cls;
  v.byText = c.byText;
  v.refusedFields = c.cls == orch::caps::ErrClass::RefusedField ? c.refused : 0;
  return v;
}

// The provider in the stored line, as before the owner's copy pass (the person reads servicePhraseOf).
const char* providerName(const std::string& slug) {
  namespace n = texts::device_notes;
  if (slug == "anthropic") return n::kAnthropic;
  if (slug == "openai") return n::kOpenAI;
  if (slug == "mistral") return n::kMistral;
  if (slug == "zai") return n::kZai;
  if (slug == "cumulo") return n::kRouter;
  return n::kProvider;
}

uint32_t minU(uint32_t a, uint32_t b) { return a < b ? a : b; }

// The state of one exchange: its requests, waits and retries.
class Exchange {
 public:
  Exchange(const ExchangeDeps& d, const ExchangeRequest& r, ExchangeResult& o)
      : deps_(d), req_(r), out_(o), last_(r.last ? *r.last : ownLast_) {}

  Status run() {
    out_ = ExchangeResult{};
    orch::registerWorkingTask();   // E2-M1: this task's refused working allocations from here (psram_alloc.h)
    refused0_ = orch::workingAllocRefusals();
    Status st = setUp();
    if (!st.ok()) return st;
    for (;;) {
      bool sendable = false;
      st = prepare(sendable);
      if (!st.ok() && out_.requests == 0) {
        // E2-M1 round 2 (finding A): the request's own state was refused (the planner's PlanState, plain::plan.noMemory):
        // the device's memory, by the status code and the refusal count, never a provider's refusal.
        out_.localMemory = ownMemoryRefused(st);
        return st;
      }
      if (!st.ok()) {   // a render that fails after a request: the answer in hand still goes
        verdict_ = Verdict{};
        verdict_.err = ExchangeErr::Other;
        if (ownMemoryRefused(st)) {   // E2-M1: the resend's render or plan refused by the device's memory
          verdict_.err = ExchangeErr::Transport;
          localMemory_ = true;
        }
        return finish();
      }
      if (!sendable) return finish();
      send();
      if (!again()) return finish();
    }
  }

 private:
  uint32_t now() const { return deps_.platform->nowMs(); }
  // A failed render or plan that the device's memory refused: the wire's own marker, or a refusal of a working
  // allocation by this task since the exchange began (E2-M1; nested exchanges included, psram_alloc.h).
  bool ownMemoryRefused(const Status& st) const {
    return st.err == Err::TooLarge && (st.where == kRenderNoMemory || orch::workingAllocRefusals() != refused0_);
  }
  uint32_t elapsed() const { return now() - t0_; }
  uint32_t remaining() const {
    const uint32_t e = elapsed();
    return e >= req_.deadlineMs ? 0 : req_.deadlineMs - e;
  }
  // A wait of `ms` and then a request still fit the wall clock.
  bool fits(uint32_t ms) const {
    const uint32_t left = remaining();
    return ms <= left && left - ms >= kMinRequestMs;
  }

  Status setUp() {
    const RenderInput* in = req_.render;
    if (!deps_.transport || !deps_.platform || !deps_.platform->nowMs || !deps_.platform->delayMs || !req_.wire ||
        !in || !in->turn || !in->head || req_.deadlineMs == 0)
      return Status::fail(Err::InvalidArgument, "plain::runExchange");
    t0_ = now();
    base_ = *in;
    head_ = *in->head;
    base_.head = &head_;
    refused_ = deps_.refused ? deps_.refused : &ownRefused_;
    slug_ = headSlugOf(*in->turn, *in->head);
    const Status st = routeOf(*in->turn);
    if (st.ok() && req_.afterCut) {   // as the cut retry, with no cut answer in hand
      cutRetried_ = true;
      cutEffort_ = providers::tableCap(tableHost_, model_, kind()).retryEffort;
    }
    return st;
  }

  // The route (plain/route.h): the upstream and bare model of a routed head, the cap table's host,
  // the rows; a head no slug names keeps an empty route and needs the caller's body cap.
  Status routeOf(const TurnCtx& turn) {
    const bool routeOk = resolveRoute(head_, turn, route_, refused_).ok();
    capHost_ = route_.provider;
    tableHost_ = route_.capHost;
    model_ = route_.model;
    routed_ = route_.routed;
    // The read window is the route's at most: a caller's longer timeout is lowered to it.
    const uint32_t routeWindow = orch::readWindowMsFor(capHost_, model_, routed_);
    window_ = req_.timeoutMs && req_.timeoutMs < routeWindow ? req_.timeoutMs : routeWindow;
    // The body cap: the caller's, or with none given the head's full body (tx::budgetFor), the one
    // fallback figure the turn path uses too; never the 85,000 B floor by accident (ruling 83) and
    // never a head the setup did not name (ruling 91).
    bodyCap_ = req_.bodyCap ? req_.bodyCap : routeOk ? route_.bodyCap : 0;
    if (!bodyCap_) return Status::fail(Err::InvalidArgument, "plain::runExchange.head");
    return Status::success();
  }

  providers::RoundKind kind() const {
    if (req_.summary) return providers::RoundKind::Fold;   // router design section 6 item 8
    return base_.toolChoiceNone ? providers::RoundKind::FinalRound : providers::RoundKind::ToolRound;
  }

  // One render at `tokens`, through the pre-flight (plain/route.h) every time: the codec reads the
  // route, and what the row would refuse is left out and counted in dropped_.
  Status renderAt(uint32_t tokens) {
    asked_ = tokens;
    in_ = base_;
    in_.maxTokens = tokens;
    in_.bodyCap = bodyCap_;
    dropped_ = preflight(route_, ceiling(), pre_, in_);
    if (req_.once && !in_.maxTokens) in_.maxTokens = req_.capCeiling;   // R7: a cap on every codec (row omits)
    http_ = HttpRequest{};
    const Status st = req_.wire->render(in_, http_);
    dropped_ |= pre_.lateDropped;
    return st;
  }

  // The cap table's figure for the next request; the one after a cut answer (afterCut) has the first one's where no more fits.
  uint32_t tokensNow() const { return cutRetried_ && (haveCut_ || cap_.retryTokens) ? cap_.retryTokens : cap_.maxTokens; }

  // The cap the next request carries: main's load-aware cap for this body inside the time
  // left (rendered once at the table's cap to measure the body), the retry cap after a cut,
  // or the router's clamp.
  Status renderFitted() {
    if (cutRetried_ && *cutEffort_) head_.effort = cutEffort_;
    const providers::OutputCap table = providers::tableCap(tableHost_, model_, kind());
    Status st = renderAt(table.maxTokens);
    if (!st.ok()) return st;
    providers::RoundLoad load;
    load.bodyBytes = bodyLength(http_);
    load.imageBytes = load.bodyBytes - http_.body.size();
    load.routed = routed_;
    load.fragmented = deps_.platform->largestFreeBlock && providers::heapFragmented(deps_.platform->largestFreeBlock());
    cap_ = providers::outputCapFor(tableHost_, model_, kind(), minU(window_, remaining()), load);
    if (req_.capCeiling) ceilCaps(load);
    // the cut retry takes the retry cap of this request's own fit (the time left now)
    uint32_t tokens = tokensNow();
    if (routerCap_ && (!tokens || routerCap_ < tokens)) tokens = routerCap_;
    // a retry that would send what the cut request sent is not taken: it would be cut again
    noRoom_ = haveCut_ && cutRetried_ && tokens <= cutSentTokens_ && head_.effort == cutSentEffort_;
    if (tokens != asked_) st = renderAt(tokens);
    http_.cappedResend = routerCap_ != 0 && tokens == routerCap_;
    return st;
  }

  // Lane E2-R4b (router design section 6 item 8): the caller's ceilings (the summarizer's two rungs). The
  // first request carries at most capCeiling; the cut retry at most retryCeiling, inside the time fit, and
  // only when it gives kRetryGainTokens more (the shared retry-gain rule), at the same effort.
  uint32_t ceiling() const { return cutRetried_ && req_.retryCeiling ? req_.retryCeiling : req_.capCeiling; }
  void ceilCaps(const providers::RoundLoad& load) {
    if (!cap_.maxTokens && req_.once) {   // R7: the one-request check carries its cap on every codec
      cap_.maxTokens = req_.capCeiling;
      cap_.retryTokens = 0;
      return;
    }
    if (!cap_.maxTokens) return;   // an uncapped row sends no cap, the summarizer's included
    cap_.maxTokens = minU(cap_.maxTokens, req_.capCeiling);
    const uint32_t fit = providers::roundFitTokens(tableHost_, model_, minU(window_, remaining()), load);
    const uint32_t retry = minU(fit, req_.retryCeiling ? req_.retryCeiling : req_.capCeiling);
    cap_.retryTokens = retry >= cap_.maxTokens + providers::kRetryGainTokens ? retry : 0;
    cap_.retryEffort = "";
  }

  // What the body cap measures (lane E2-FIX4): the text of the body, and each photo spliced into it
  // as the text its tokens would be (tx::kPhotoCapBytes), never its base64. The cap sizes the
  // conversation in tokens; a photo's base64 is about a hundred times its tokens, and the photo caps
  // (tx::visiblePhotos) bound the pixels a request carries. Counted as base64, four photos in view
  // would push the conversation out of the request.
  static size_t capLength(const HttpRequest& r) { return r.body.size() + r.splices.size() * orch::tx::kPhotoCapBytes; }

  // A body over its cap: the ladder's next rung, then the photos' (E2-PHO1), then the last one (E2-CURG). False: nothing is left.
  bool climbOver(size_t capped) {
    if (!req_.climb) return false;
    if (capClimbs_ < kMaxCapClimbs && req_.climb(ClimbAsk{Climb::OverCap, capped, bodyCap_})) {
      ++capClimbs_;
      ++out_.climbs;
      return true;
    }
    if (carriesPhotos() && req_.climb(ClimbAsk{Climb::OverCap, capped, bodyCap_, true})) return true;
    return req_.climb(ClimbAsk{Climb::OverCap, capped, bodyCap_, false, true});
  }

  // Render until the body fits its cap (the ladder climbs a rung each time), then check it.
  // `sendable` false: nothing fits and nothing was sent.
  Status prepare(bool& sendable) {
    for (;;) {
      Status st = renderFitted();
      if (!st.ok()) return st;
      if (noRoom_) return Status::success();   // the cut answer in hand is delivered
      if (remaining() == 0) {                   // no time left to send anything
        verdict_ = Verdict{};
        verdict_.err = ExchangeErr::Transport;
        return Status::success();
      }
      const size_t capped = capLength(http_);
      if (capped <= bodyCap_) break;
      if (!climbOver(capped)) {
        verdict_ = Verdict{};
        verdict_.err = ExchangeErr::ContextRefused;
        httpStatus_ = 0;
        return Status::success();
      }
    }
    if (!body::detail::stringsWithinGuard(http_.body, orch::kJsonStrGuard) || !nimbus::utf8Valid(http_.body))
      return Status::fail(Err::InvalidArgument, "plain::runExchange.bodyCheck");
    sendable = true;
    return Status::success();
  }

  void send() {
    // E2-PHO1: the transport's one clock covers the connect, the body and the answer, so the photos' upload on the
    // device link (its pacing model, request_budget.h) is added to the read window: a long inline body never takes
    // the answer's time. The router is told only the answer's part, as before.
    const uint32_t answerMs = minU(readWindow(), remaining());
    http_.timeoutMs = minU(answerMs + photoUploadMs(), remaining());
    memoryResend_ = false;
    // A routed request tells the router when the device gives up on it (x-cumulo-deadline-ms).
    if (routed_ && answerMs > providers::kRoutedDeadlineSlackMs)
      http_.headers.emplace_back(providers::kRoutedDeadlineHeader,
                                 std::to_string(answerMs - providers::kRoutedDeadlineSlackMs));
    http_.shortenTexts = true;
    HttpResponse resp;
    std::string err;
    ++out_.requests;
    out_.requestBytes = (uint32_t)bodyLength(http_);
    out_.capBytes = (uint32_t)capLength(http_);   // the fail-over's size check (E2-CFIX3)
    out_.maxTokens = in_.maxTokens;
    out_.dropped = dropped_;
    recordRequest(in_, http_, out_.ref);   // the dossier keeps this request by reference (RB-E3)
    out_.ref.dropped = dropped_;
    const uint32_t sentAt = deps_.platform->nowMs();
    parseNoMemory_ = billed_ = false;
    const bool answered = deps_.transport->exec(http_, resp, err) && resp.status > 0;
    httpStatus_ = answered ? resp.status : 0;
    verdict_ = classify(httpStatus_, resp.body, routed_, capHost_);
    if (!answered && hungRead(sentAt)) verdict_.err = ExchangeErr::Timeout;
    routerRefusal(answered, resp);
    refusalAnswer_ = false;
    if (verdict_.err == ExchangeErr::Other) providerVerdict(resp.body);
    if (verdict_.err == ExchangeErr::None && !refusalAnswer_) read(resp);
    else if (verdict_.err == ExchangeErr::Other) refusedBody_ = resp.body.substr(0, 4096);
    // E2-FIX14: a key or credit refusal's own words, so the shared park can tell billing from the key.
    parkBody_ = verdict_.err == ExchangeErr::KeyRefused ? resp.body.substr(0, 4096) : std::string();
    // The reason belongs to this answer only (F7): a later answer of another class clears it, so a
    // line never joins one status to an earlier status's words. From the whole body: a long message
    // still parses.
    // E2-CFIX1: a billing refusal's reason too (a key's own usage limit names when it lifts).
    // (A router's billing reason is read by the park itself, with its cause: not marked here.)
    billing_ = verdict_.err == ExchangeErr::KeyRefused && verdict_.cls == orch::caps::ErrClass::Billing;
    refusedReason_ = verdict_.err == ExchangeErr::Other || billing_ ? refusalReason(resp.body) : std::string();
    // Lane E2-M1: the device's own memory failed the request (the transport's heap reading, never its text): sent
    // again or to another provider it fails the same way. After read(): an unreadable answer is Malformed only there.
    localMemory_ = memoryFailed(answered, resp);
    countIfLost(answered, err, std::max(resp.body.size(), resp.arrived));
  }

  // ---- lane E2-UNA1: what a request that went out and got no whole answer cost ------------------------------------
  // The provider may well have run and billed it (CUM-776), so it counts like an answered one, wherever a turn's usage
  // goes. On the high side, by the conversation's last request: its tokens are known, what it read and wrote stands in the
  // cache for its lifetime and is billed as read again, and what came since is one token per two characters, 3,000 a photo.
  // With no such request (the first after a restart, another model, a body a compaction made smaller): the whole body at that
  // rate, nothing cached, as the earlier engine counts it. A lost request that was run wrote its cache as well, where it marks
  // one or the last answer showed one: it is the last request from then on, so what it brought is new once, and a link that
  // stays bad counts the conversation whole once.
  void countIfLost(bool answered, const std::string& err, size_t arrived) {   // Malformed: a 2xx cut short, or one nobody can read
    const bool unread = verdict_.err == ExchangeErr::Malformed || verdict_.err == ExchangeErr::TooLong;
    if (answered ? unread && !billed_ : orch::sentWithoutAnswer(0, err)) countLost((uint32_t)(arrived / 7 * 2));
    // Review U1: this body is refused, so the lost tries of it were too and wrote nothing (what follows may be a new exchange).
    if (verdict_.err == ExchangeErr::Other && httpStatus_ / 100 == 4) lostWroteNothing(UINT32_MAX);
  }
  // This request is the conversation's last now: true when the one before it went to the same model by the same way.
  bool nextOnThisHead() {
    uint32_t h = 2166136261u + routed_ + ((uint32_t)route_.slot << 1) + ((uint32_t)route_.hasSlot << 8);
    for (const char c : model_) h = (h ^ (unsigned char)c) * 16777619u;
    const bool same = last_.head == h;
    last_.head = h;
    return same;
  }
  uint32_t photosSent() const { return (uint32_t)(http_.splices.size() + (req_.fileIds ? req_.fileIds->size() : 0)); }
  void lastIs(uint32_t whole, uint32_t size, uint32_t cached, uint32_t output, bool writes) {
    last_.textBytes = (uint32_t)http_.body.size();
    last_.photos = photosSent();
    last_.whole = whole;
    last_.size = size;
    last_.cached = cached;
    last_.output = output;
    last_.writes = writes;
    last_.atMs = now();
  }
  static uint32_t tokensOf(uint32_t text, uint32_t photos) {   // a photo is 1,600 tokens at the most (tx/rules.h)
    return (text + photos * orch::tx::kPhotoCapBytes + orch::kEstimateCharsPerToken - 1) / orch::kEstimateCharsPerToken;
  }
  uint32_t sizeOfBody() const {   // the request's tokens at noUsage's rate, a photo at the most it is
    return ((uint32_t)http_.body.size() + photosSent() * orch::tx::kPhotoCapBytes) / 7 * 2;
  }
  // `arrived`: the tokens of what came of the answer, at noUsage's rate. Lane E2-BIG1: an answer is long by what a connector
  // gave the model inside it, which the model read: what is over the output counted here is prompt no cache had.
  void countLost(uint32_t arrived) {
    LastRequest& l = last_;
    const uint32_t text = (uint32_t)http_.body.size(), photos = photosSent();
    if (!nextOnThisHead() || text < l.textBytes - l.textBytes / 8) lastIs(tokensOf(text, photos), sizeOfBody(), 0, 0, false);
    const uint32_t read = now() - l.atMs < cacheLifeS(*in_.head, *in_.turn, in_.longCache) * 1000u ? l.cached : 0;
    const uint32_t newText = text > l.textBytes ? text - l.textBytes : 0, newPhotos = photos > l.photos ? photos - l.photos : 0;
    const uint32_t whole = l.whole + tokensOf(newText, newPhotos);
    // A long request has a price of its own (lane E2-SML5): what is new counts here as measured, 3 B a token (tx/budget.h), for at
    // the rate above ordinary text would be long that is not.
    const uint32_t size = minU(whole, l.size + (newText + newPhotos * orch::tx::kPhotoCapBytes) / 3);
    const uint32_t rest = whole - read;
    usage_.cacheReadTokens += read;
    if (l.writes) {
      usage_.cacheWriteTokens += rest;
      if (in_.longCache) usage_.cacheWrite1hTokens += rest;
      lostWrite_ += rest;
    } else {
      usage_.promptTokens += rest;
      out_.lost.prompt += rest;
    }
    // A hang is no long answer: the output cap lets the slowest model end inside the wait.
    const uint32_t wrote = std::max(kGuardOutputTokens, l.output), given = arrived > wrote ? arrived - wrote : 0;
    usage_.completionTokens += wrote;
    out_.lost.output += wrote;
    usage_.promptTokens += given;
    out_.lost.prompt += given;
    lostGiven_ += given;
    usage_.maxRequestIn = std::max(usage_.maxRequestIn, given + size);
    ++usage_.responses;
    // Only a conversation's own request marks its cache: a summary's or the park's check does not (they keep no `last`).
    const orch::caps::CacheStyle c = route_.caps.row.cacheStyle;
    if (req_.last && (l.cached || c == orch::caps::CacheStyle::Explicit4 || c == orch::caps::CacheStyle::OpenaiBreakpoints))
      lastIs(whole, size, whole, l.output, l.writes);
    hlog::logf("plain: sent, no whole answer: counted at an estimate");   // the figures: the engine's usage line
  }
  // Lane E2-UNA2 (review Z5): the answer after lost tries wrote to the cache itself, an eighth of what one was counted for or
  // more: then the lost one had written nothing. Its tokens count as read, not as the same conversation written twice. (With
  // one that reads instead, the lost one did write: it stays as counted.) An eighth, because the start of the request can be
  // warm from another chat (review U3): after a lost try that did write, the same body writes next to nothing.
  void lostWroteNothing(uint32_t answerWrote) {
    const uint32_t wrote = answerWrote >= lostWrite_ / 8 ? lostWrite_ : 0;
    const uint32_t asked = out_.lost.prompt - lostGiven_;   // what a connector gave stays new: no request held it (E2-BIG1)
    const uint32_t prompt = answerWrote >= asked / 8 ? asked : 0;
    if (in_.longCache) usage_.cacheWrite1hTokens -= wrote;
    usage_.cacheWriteTokens -= wrote;
    usage_.promptTokens -= prompt;
    usage_.cacheReadTokens += wrote + prompt;
    lostWrite_ -= wrote;
    out_.lost.prompt -= prompt;
  }
  // An answer that names no usage: both ways at about 3.5 B a token (ruling 79 item 1), the photos' bytes with them.
  void noUsage(orch::TokenUsage& u, size_t answerBytes) {
    u.promptTokens = out_.requestBytes / 7 * 2;
    u.completionTokens = (uint32_t)answerBytes / 7 * 2;
    u.responses = 1;
    out_.usageMissing = true;
  }
  void noteAnswered(const orch::TokenUsage& u) {
    if (!u.maxRequestIn) return;
    const bool wrote = nextOnThisHead() && last_.writes;   // (none in this answer: nothing was new)
    lastIs(u.maxRequestIn, u.maxRequestIn, minU(u.cacheReadTokens + u.cacheWriteTokens, u.maxRequestIn), u.completionTokens, wrote || u.cacheWriteTokens);
  }

  // E2-PHO1: the request carries a photo (inline or by its file id): only then is the photo rung asked.
  bool carriesPhotos() const { return req_.climb && (!http_.splices.empty() || (req_.fileIds && !req_.fileIds->empty())); }

  // E2-PHO1: the predicted upload of the body's photo splices on the device link (worst case: a fragmented heap's
  // pacing), 0 with none or on a server link.
  uint32_t photoUploadMs() const {
    size_t b = 0;
    for (const BodySplice& sp : http_.splices) b += spliceLen(sp);
    if (!b || orch::budgetLink() != orch::BudgetLink::Device) return 0;
    return orch::roundOverheadMs(orch::BudgetLink::Device, b, true, 0, 0) - orch::kBudgetConnectMs;
  }

  // The read window of the next request: the route's, or the memory resend's shorter one (E2-M1 round 3).
  // Only the memory resend itself reads with the short window (final round, finding C): the flag is spent by send().
  uint32_t readWindow() const { return memoryResend_ ? minU(window_, kMemoryResendMs) : window_; }

  // No answer, or an answer cut short and unreadable (round 2 finding F1: a 2xx whose body the device's memory cut).
  bool memoryFailed(bool answered, const HttpResponse& resp) const {
    if (answered && verdict_.err == ExchangeErr::Malformed && parseNoMemory_) return true;
    return resp.localMemory && (!answered || verdict_.err == ExchangeErr::Malformed);
  }

  // E2-Z6 G30: a routed refusal's reason and message, for the router's refusal ladder (the engine's).
  void routerRefusal(bool answered, const HttpResponse& resp) {
    out_.routerReason.clear();
    out_.routerMessage.clear();
    if (!routed_ || !answered || (resp.status >= 200 && resp.status < 300)) return;
    out_.routerReason = orch::wire::readRouterAnswerE2(resp.body).reason;
    out_.routerMessage = orch::wire::readErrorObject(resp.body).message.substr(0, 512);
  }

  // E2-Z6 G34 (engine 1's headTransportError, wire.h): no answer, and the wait used at least 90% of the read
  // window. A body cut short, a body too large or a failed allocation is not a timeout.
  bool hungRead(uint32_t sentAt) const {
    const providers::wire::LastExchange& last = providers::wire::lastExchange();
    if (last.partial || last.tooLarge || last.allocFailed || !http_.timeoutMs) return false;
    return deps_.platform->nowMs() - sentAt >= http_.timeoutMs - http_.timeoutMs / 10;
  }

  // What the provider's class of an Other answer means (router design section 9): a refusal code is
  // the model's refusal answer (nothing to run), an unknown model is marked unusable.
  void providerVerdict(const std::string& body) {
    // E2-PHO1: a 404 on a request that named file ids is first the files' (forgotten and uploaded again by refusedRef,
    // once); a second 404 after that resend, every id fresh, is the model's, as is one on a request that named none.
    // E2-PHO2: and one whose body has a typed code (OpenAI's model_not_found; a lost file has none there, and Anthropic's
    // errors have no code at all).
    const bool namedIds = req_.fileIds && !req_.fileIds->empty() && orch::wire::readErrorObject(body).code.empty();
    if (verdict_.cls == orch::caps::ErrClass::UnknownModel && (!namedIds || refResent_)) out_.modelUnusable = true;
    if (verdict_.cls != orch::caps::ErrClass::Refusal) return;
    step_ = ParsedStep{};
    step_.stop = StopReason::Refusal;
    step_.refusal = orch::wire::readErrorObject(body).message;
    verdict_.err = ExchangeErr::None;
    refusalAnswer_ = true;
  }

  // What the answer cost. One that was read to its end and is refused names it too (E2-BIG1, review B7).
  void count(bool whole, size_t bytes, nimbus::orch::TokenUsage& u) {
    if (whole && u.empty() && !u.maxRequestIn) noUsage(u, bytes);   // E2-UNA1
    billed_ = !u.empty();
    if (!billed_ && !whole) return;
    if (whole) noteAnswered(u);   // E2-SML5: what connectors gave in a refused one stands in no request after it
    lostWroteNothing(u.cacheWriteTokens);
    usage_ += u;
  }

  void read(const HttpResponse& resp) {
    ParsedStep step;
    const Status ps = req_.wire->parse(resp, step);
    count(ps.ok(), resp.body.size(), step.usage);
    if (billed_ && !step.ran.empty()) {   // E2-SML5: what connectors gave inside the answer is in no request after it
      last_.whole = minU(last_.whole, tokensOf((uint32_t)http_.body.size(), photosSent()));
      last_.cached = minU(last_.cached, last_.whole);
      last_.size = minU(last_.size, sizeOfBody());
    }
    if (!ps.ok()) {
      parseNoMemory_ = ps.where == kParseNoMemory;   // E2-M1 round 3: the parse's own memory, by pointer
      verdict_.err = resp.tooLong && !parseNoMemory_ ? ExchangeErr::TooLong : ExchangeErr::Malformed;
      return;
    }
    const bool cut = step.stop == StopReason::MaxTokens, full = step.stop == StopReason::Context;
    if (cut || full || step.stop == StopReason::Refusal)
      for (ToolCall& c : step.calls) c.complete = false;   // cut, cut short or refused arguments never run
    if (!cut && !full) {
      step_ = std::move(step);
      return;
    }
    // A cut is retried with more room; a full window climbs a rung (a larger cap cannot help). Either
    // one after a window-full climb is delivered as it stands.
    verdict_.err = full ? ExchangeErr::ContextRefused : ExchangeErr::Cut;
    if (contextClimbed_) verdict_.err = ExchangeErr::Cut;
    cutStep_ = std::move(step);
    haveCut_ = true;
  }

  // Whether the exchange sends again (after any wait), by the class of the last answer.
  bool again() {
    if (req_.once) return false;   // E2-PARK1: the re-check is one request
    // Lane E2-MCT1: the connector calls the provider ran in the cut answer did run; the same request would not show them.
    if (haveCut_ && !cutStep_.ran.empty()) return false;
    // E2-M1: never another head; the same one once at most, and never after a hung read (G34 first: round 2 finding B).
    if (localMemory_) return verdict_.err != ExchangeErr::Timeout && retryAfterMemory();
    switch (verdict_.err) {
      case ExchangeErr::Cut: return retryCut();
      case ExchangeErr::ContextRefused: return retryClimb();
      case ExchangeErr::Other: return retryRefusedField() || retryRefusedRef();
      case ExchangeErr::Transport:
      case ExchangeErr::Server:
      case ExchangeErr::RateLimited:
        return verdict_.action == orch::RouterAction::None ? retrySameHost() : retryRouter();
      default: return false;
    }
  }

  void wait(uint32_t ms) {
    deps_.platform->delayMs(ms);
    out_.waitedMs += ms;
  }

  bool retrySameHost() {
    constexpr size_t kLastWait = sizeof(kRetryWaitMs) / sizeof(kRetryWaitMs[0]) - 1;
    const uint32_t ms = kRetryWaitMs[sameHost_ < kLastWait ? sameHost_ : kLastWait];
    if (sameHost_ >= kMaxSameHostRetries || !fits(ms)) return false;
    ++sameHost_;
    wait(ms);
    return true;
  }

  // E2-M1: one resend on the same host, only when internal free is back at the floor after the first wait
  // (a squeeze by other work that passed); a lasting one ends the exchange after that wait.
  bool retryAfterMemory() {
    if (memoryRetried_ || !deps_.platform->freeHeap || !fits(kRetryWaitMs[0])) return false;
    memoryRetried_ = true;
    wait(kRetryWaitMs[0]);
    if (deps_.platform->freeHeap() < kLocalMemoryFloor) return false;
    ++sameHost_;
    memoryResend_ = true;
    return true;
  }

  bool retryRouter() {
    if (verdict_.action == orch::RouterAction::FailOver) {
      out_.failOver = true;
      return false;
    }
    if (routerResent_) return false;
    if (verdict_.action == orch::RouterAction::RetryCapped && verdict_.capTokens >= orch::kRouterCapFloorTokens) {
      if (!fits(0)) return false;
      routerResent_ = true;
      routerCap_ = (uint32_t)std::min<int64_t>(verdict_.capTokens, UINT32_MAX);
      return true;
    }
    const uint32_t ms = verdict_.retryAfterMs;
    if (ms == 0 || ms > orch::kRouterInlineRetryMaxMs || !fits(ms)) return false;
    routerResent_ = true;
    wait(ms);
    return true;
  }

  // The one retry of a cut answer, at the retry cap of the cut request's own fit.
  bool retryCut() {
    if (cutRetried_ || contextClimbed_ || !cap_.retryTokens || !fits(0)) return false;
    cutRetried_ = true;
    cutSentTokens_ = in_.maxTokens;
    cutSentEffort_ = head_.effort;
    cutEffort_ = cap_.retryEffort;
    return true;
  }

  // A file reference the provider no longer holds: the caller forgets it and the same stored
  // state renders once more without it (inline bytes or the stub line).
  bool retryRefusedRef() {
    if (refResent_ || out_.modelUnusable || !req_.refusedRef || (httpStatus_ != 400 && httpStatus_ != 404) || !fits(0)) return false;
    if (!req_.refusedRef(httpStatus_, refusedBody_)) return false;
    refResent_ = true;
    return true;
  }

  // A request refused for an optional field it named (reasoning effort, a schema, tool choice none, ...):
  // remembered for the boot, the route narrowed, the same stored state rendered once more without it.
  // Refusals a caller already owns keep their paths: a photo (the refused-photo line), a file id
  // (refusedRef) and the summarizer's structured form (the compaction driver asks in lines and marks).
  bool retryRefusedField() {
    namespace rf = orch::caps::refused;
    const uint16_t fields = verdict_.refusedFields & (uint16_t)~(rf::kImage | rf::kFileRef | rf::kStructured);
    if (fieldResent_ || !fields || !route_.hasSlot || !fits(0)) return false;
    if (!orch::wire::resendWithout(*refused_, route_.slot, model_.c_str(), routed_, fields)) return false;
    resolveRow(head_, *base_.turn, route_, refused_);
    fieldResent_ = true;
    return true;
  }

  bool retryClimb() {
    // E2-PHO1: a size refusal on a request with photos sends them as their lines first; the history climb stays for
    // the next refusal (photos first, history after).
    if (!photoRungUsed_ && carriesPhotos() && fits(0) && req_.climb(ClimbAsk{Climb::Refused, 0, bodyCap_, true})) {
      photoRungUsed_ = true;
      ++out_.climbs;
      return true;
    }
    if (!req_.climb || !fits(0) || !climbRefused()) return false;
    contextClimbed_ = haveCut_;   // a window-full answer climbed: its resend is not cut-retried
    ++out_.climbs;
    return true;
  }

  // The one history climb after a size refusal, then (E2-CURG) the last rung, once: the same message with less before it.
  bool climbRefused() {
    if (!refusedClimbed_ && req_.climb(ClimbAsk{Climb::Refused, 0, bodyCap_})) return refusedClimbed_ = true;
    if (lastRefused_ || !req_.climb(ClimbAsk{Climb::Refused, capLength(http_), bodyCap_, false, true})) return false;
    return lastRefused_ = refusedClimbed_ = true;
  }

  // The owner's copy pass (E2-COPYA): the model picked is not one the service lets this account use; moving to the
  // service's current default by itself is deferred.
  void unusableModelLine() {
    hlog::logf("plain: %s does not know the model %s", capHost_.c_str(), model_.c_str());
    out_.errorLineStored = model_ + texts::stubs::kNotAvailableOn + providerName(capHost_) + ".";
    out_.errorLine = person_lines::modelGone(servicePhraseOf(capHost_));
    out_.quotes = false;
  }

  // The person's line and the stored line (the owner's copy pass, E2-COPYA): the provider's own words go to the log
  // and, where the device does not know the cause, after the person's line as the service's; never to the stored
  // line (E2-FIX11: text from an outside server is not kept where a model reads it).
  void lines(ExchangeErr err) {
    if (!out_.reason.empty()) hlog::logf("plain: %s refused (HTTP %d): %s", slug_.c_str(), httpStatus_, out_.reason.c_str());
    out_.words = refusalWords(err);
    // A refusal the provider typed as about the content (ErrClass::Refusal, e.g. Z.ai 1301) never reaches here: the
    // exchange makes it an answer with the refusal stop reason (providerVerdict), and the engine's settle() gives the
    // content line.
    out_.quotes = false;
    out_.errorLine = exchangeLine(err, slug_, httpStatus_, out_.words, out_.reason, LineFor{false, false, &out_.quotes});
    out_.errorLineStored = exchangeLineStored(err, slug_, httpStatus_);
    if (out_.modelUnusable) unusableModelLine();   // lane E2-R4b: the provider does not know the model (PC-0259)
  }
  // The one cause decision (orch::refusalWordsFor): a routed park by the router's typed reason, a billing class by
  // HTTP 402 alone; the router's clamp (insufficient_credits_for_call, RetryCapped) by its action.
  orch::RefusalWords refusalWords(ExchangeErr err) const {
    if (err == ExchangeErr::RateLimited && verdict_.action == orch::RouterAction::RetryCapped)
      return orch::RefusalWords::RouterClamp;
    if (err != ExchangeErr::KeyRefused) return orch::RefusalWords::Key;
    return refusalWordsOf(routed_ ? std::string("cumulo") : slug_, billing_, false, httpStatus_, parkBody_);
  }

  Status finish() {
    ExchangeErr err = verdict_.err;
    if (err != ExchangeErr::None && haveCut_) {   // the cut answer in hand is delivered
      err = ExchangeErr::Cut;
      step_ = std::move(cutStep_);
    }
    out_.err = err;
    out_.httpStatus = httpStatus_;
    out_.retries = out_.requests ? out_.requests - 1 : 0;
    out_.cutRetried = cutRetried_;
    out_.ms = elapsed();
    out_.parkHost = verdict_.err == ExchangeErr::KeyRefused;   // a park holds even when a cut is delivered
    out_.localMemory = localMemory_;
    step_.usage = usage_;
    out_.step = std::move(step_);
    if (err == ExchangeErr::None) return Status::success();
    out_.status = err == ExchangeErr::Cut       ? StatusLine::CutAnswer
                  : err == ExchangeErr::Blocked ? StatusLine::ModerationBlock
                                                : StatusLine::ProviderError;
    out_.reason = err == ExchangeErr::Other || (err == ExchangeErr::KeyRefused && billing_) ? refusedReason_ : std::string();
    lines(err);
    if (err == ExchangeErr::Other) out_.providerBody = refusedBody_;
    if (out_.parkHost) out_.parkBody = parkBody_;
    out_.billing = out_.parkHost && billing_;
    out_.byText = out_.parkHost && verdict_.byText;   // E2-PARK1: the account is asked before a park
    return Status::success();
  }

  const ExchangeDeps& deps_;
  const ExchangeRequest& req_;
  ExchangeResult& out_;
  LastRequest ownLast_;   // E2-UNA1: with none of the caller's
  LastRequest& last_;
  RenderInput base_, in_;   // the caller's input (endpoint copied) and the pre-flighted one of the render
  HeadEndpoint head_;
  Route route_;
  PreflightState pre_;
  orch::caps::RefusedFields ownRefused_;
  orch::caps::RefusedFields* refused_ = nullptr;
  uint32_t asked_ = 0;     // the cap the last render was asked for (before the pre-flight)
  uint16_t dropped_ = 0;
  std::string slug_, capHost_, tableHost_, model_;
  bool routed_ = false;
  uint32_t t0_ = 0, window_ = 0, bodyCap_ = 0;
  providers::OutputCap cap_;
  HttpRequest http_;
  Verdict verdict_;
  int httpStatus_ = 0;
  ParsedStep step_, cutStep_;
  bool haveCut_ = false;
  nimbus::orch::TokenUsage usage_;
  uint32_t lostWrite_ = 0;   // E2-UNA2: what the lost tries of it were counted to write to the cache (countLost)
  uint32_t lostGiven_ = 0;   // E2-BIG1: the part of out_.lost.prompt that connectors gave inside lost answers (countLost)
  uint8_t sameHost_ = 0, capClimbs_ = 0;
  bool cutRetried_ = false, refusedClimbed_ = false, lastRefused_ = false, routerResent_ = false, refResent_ = false;
  bool photoRungUsed_ = false;   // E2-PHO1: the size refusal's photo rung, once an exchange
  bool contextClimbed_ = false, fieldResent_ = false, refusalAnswer_ = false;
  std::string refusedBody_, refusedReason_, parkBody_;
  bool billing_ = false;   // a KeyRefused that is a billing refusal (E2-CFIX1)
  uint32_t routerCap_ = 0;
  uint32_t cutSentTokens_ = 0;
  std::string cutSentEffort_;
  const char* cutEffort_ = "";
  bool noRoom_ = false;
  bool localMemory_ = false;     // the last request failed for the device's own memory (E2-M1)
  uint32_t refused0_ = 0;        // the working-allocation refusal count when this exchange began (E2-M1)
  bool memoryRetried_ = false;   // its one resend was considered (E2-M1)
  bool memoryResend_ = false;    // the next request is that resend: its read is capped (E2-M1 final round)
  bool billed_ = false;          // the last answer named its cost (E2-BIG1: one that is refused can too)
  bool parseNoMemory_ = false;   // the last answer's parse was refused by the device's memory (E2-M1 round 3)
};

}  // namespace

// The exchange's state (two RenderInput copies, the head, the request and the route: about 2.3 KB)
// lives in the working set (PSRAM on the device), not on the caller's stack: a summarizer request
// runs at the bottom of the Telegram task's deepest chain (lane E2-STACK2). Freed on every way out.
Status runExchange(const ExchangeDeps& deps, const ExchangeRequest& req, ExchangeResult& out) {
  void* mem = orch::workingAlloc(sizeof(Exchange));
  if (!mem) {
    out = ExchangeResult{};
    out.localMemory = true;   // E2-M1: the device's own memory, said as that by the caller
    return Status::fail(Err::TooLarge, "plain::runExchange.noMemory");
  }
  struct Owned {
    Exchange* ex;
    ~Owned() {
      ex->~Exchange();
      orch::workingFree(ex);
    }
  } owned{new (mem) Exchange(deps, req, out)};
  return owned.ex->run();
}

ExchangeErr classifyAnswer(int status, const std::string& body, bool routed) {
  return classify(status, body, routed, std::string()).err;
}

namespace {
// The provider of a known API host, else empty.
std::string knownHostSlug(const std::string& host) {
  const std::string h = lower(host);
  if (h == "api.anthropic.com") return "anthropic";
  if (h == "api.openai.com") return "openai";
  if (h == "api.mistral.ai") return "mistral";
  if (h == "api.z.ai" || h == "open.bigmodel.cn") return "zai";
  return "";
}
// The provider a dialect speaks for: native dialects name theirs, a compatible one is a custom endpoint.
const char* dialectProvider(Dialect d) {
  if (d == Dialect::AnthropicMessages) return "anthropic";
  if (d == Dialect::OpenAIResponses) return "openai";
  return "custom";
}
}  // namespace

std::string headSlugOf(const TurnCtx& turn, const HeadEndpoint& head, bool* byDialect) {
  if (byDialect) *byDialect = false;
  for (const char* s : kSlugs)
    if (turn.host == s) return s;
  const std::string host = head.host.empty() ? turn.host : head.host;
  const std::string known = knownHostSlug(host);
  if (!known.empty() || host.empty()) return known;   // a known host, or nothing names the head
  if (head.routed) return "cumulo";
  const std::string slug = dialectProvider(turn.dialect);
  if (byDialect) *byDialect = slug != "custom";
  return slug;
}

std::string providerOfHost(const TurnCtx& turn) {
  for (const char* s : kSlugs)
    if (turn.host == s) return s;
  return knownHostSlug(turn.host);
}

std::string providerSlugOf(const TurnCtx& turn, const HeadEndpoint& head) {
  bool byDialect = false;
  const std::string s = headSlugOf(turn, head, &byDialect);
  return byDialect ? "custom" : s;   // a line never names a provider the endpoint is not
}

namespace {
// A word of letters and digits this long that mixes both, or any word this long, reads as a key or
// a token (words split on every other character, so a dated model id or a JSON path is not one).
constexpr size_t kKeyMixed = 16, kKeyAny = 32;
bool alnum(char c) { return std::isalnum((unsigned char)c) != 0; }

// True when `s` could carry a credential: a key's own markers ("sk-" at the start of a word only),
// or a key-like word.
bool looksLikeSecret(const std::string& s) {
  const std::string low = lower(s);
  for (const char* m : {"bearer", "x-api-key", "api_key", "api-key", "apikey", "authorization", "password", "secret"})
    if (low.find(m) != std::string::npos) return true;
  for (size_t at = low.find("sk-"); at != std::string::npos; at = low.find("sk-", at + 1))
    if (at == 0 || !alnum(low[at - 1])) return true;
  size_t run = 0;
  bool letter = false, digit = false;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i < s.size() && alnum(s[i])) {
      ++run;
      letter |= std::isalpha((unsigned char)s[i]) != 0;
      digit |= std::isdigit((unsigned char)s[i]) != 0;
      continue;
    }
    if (run >= kKeyAny || (run >= kKeyMixed && letter && digit)) return true;
    run = 0;
    letter = digit = false;
  }
  return false;
}

// The code point at s[i] (valid UTF-8, checked before), and its length in `len`.
uint32_t codePointAt(const std::string& s, size_t i, size_t& len) {
  const unsigned char c = (unsigned char)s[i];
  len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
  uint32_t cp = len == 1 ? c : len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
  for (size_t k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3Fu);
  return cp;
}

// The text as one line of printable ASCII (F2, F6): every control character (C0, DEL, C1, NEL) and
// U+2028 / U+2029 is a space, runs of spaces are one, the ends trimmed; any other non-ASCII code
// point (bidi controls, zero-width, letters) is one '?'. One line by construction.
std::string asciiLineOf(const std::string& raw) {
  std::string text;
  for (size_t i = 0, len = 1; i < raw.size(); i += len) {
    const uint32_t cp = codePointAt(raw, i, len);
    const bool space = cp <= 0x20 || (cp >= 0x7F && cp <= 0x9F) || cp == 0x2028 || cp == 0x2029;
    if (space) {
      if (!text.empty() && text.back() != ' ') text += ' ';
    } else {
      text += cp < 0x7F ? (char)cp : '?';
    }
  }
  while (!text.empty() && text.back() == ' ') text.pop_back();
  return text;
}

// No markup of the reason is read (F1). The line goes out through Telegram's Markdown-to-HTML mapping
// (nimbus::tgHtml) and the web chat's Markdown (ui_js.h _mdInline): a [text](url) link, `code` and
// ``` blocks, **bold**, *italic* and _italic_. Headings, bullets and fences need a line start, which a
// reason never has (the line begins with the device's words). '<', '>' and '&' are escaped there.
std::string literalOf(std::string text) {
  for (size_t i = 0; i < text.size(); ++i) {
    char& c = text[i];
    if (c == '[') c = '(';
    else if (c == ']') c = ')';
    else if (c == '`' || c == '*') c = '\'';
    else if (c == '_' && (i == 0 || text[i - 1] == ' ')) c = '\'';   // _italic_ opens only there
  }
  return text;
}

// At most `max` bytes (ASCII by now), with "..." where it was cut.
std::string cutTo(std::string text, size_t max) {
  if (text.size() <= max) return text;
  text.resize(max - 3);
  while (!text.empty() && text.back() == ' ') text.pop_back();
  return text + "...";
}
}  // namespace

std::string refusalReason(const std::string& body) {
  constexpr size_t kBodyMax = 16384;   // a larger body is not parsed: the device keeps its memory
  constexpr size_t kReasonMax = 160;
  if (body.empty() || body.size() > kBodyMax) return std::string();
  const std::string raw = orch::providerErrorText(body);
  if (raw.empty() || !nimbus::utf8Valid(raw)) return std::string();
  const std::string text = asciiLineOf(raw);
  if (text.empty() || looksLikeSecret(text)) return std::string();
  return cutTo(literalOf(text), kReasonMax);
}

namespace {
// "<who> refused the request (HTTP n)", then the provider's reason when there is one.
std::string refusedLine(const std::string& who, const std::string& code, const std::string& reason) {
  namespace n = texts::device_notes;
  if (reason.empty() || code.empty()) return who + n::kRefused + code + ".";
  const char last = reason.back();
  return who + n::kRefused + code + n::kReasonSep + reason + (last == '.' || last == '!' || last == '?' ? "" : ".");
}
// The classes whose stored line names no provider; null for the others.
const char* storedPlain(ExchangeErr err) {
  namespace n = texts::device_notes;
  switch (err) {
    case ExchangeErr::None: return "";
    case ExchangeErr::Cut: return n::kCut;
    case ExchangeErr::Blocked: return n::kBlocked;
    case ExchangeErr::TooLong: return n::kAnswerTooLong + n::kTagBytes;
    default: return nullptr;
  }
}
}  // namespace

// The stored line for a failed exchange (texts.h device_notes, as before the owner's copy pass): what happened, then
// the one next step, and the provider's own reason (refusalReason, one safe line) where it has one (ruling B of the
// copy pass's review: the model can still say what the provider answered).
std::string exchangeLineStored(ExchangeErr err, const std::string& slug, int httpStatus, const std::string& reason) {
  namespace n = texts::device_notes;
  if (const char* line = storedPlain(err)) return line;
  const std::string who = std::string(n::kNoReply) + providerName(slug);
  const std::string code = httpStatus > 0 ? n::kHttp + std::to_string(httpStatus) + ")" : "";
  switch (err) {
    case ExchangeErr::Transport: return who + n::kUnreachable + n::kSendAgain;
    case ExchangeErr::Timeout: return who + n::kTimedOut + n::kSendAgain;   // ruling 132 item 1
    case ExchangeErr::Server: return who + n::kServerError + code + n::kTryLater;
    case ExchangeErr::RateLimited: return who + n::kLimiting + code + n::kTryLater;
    case ExchangeErr::ContextRefused: return std::string(n::kNoReply) + n::kTooLarge;
    case ExchangeErr::KeyRefused:   // E2-CFIX1: a billing refusal at 400 with its reason reads as a refusal
      if (!reason.empty() && httpStatus == 400) break;
      return who + n::kKeyRefused + code + n::kCheckKey;
    case ExchangeErr::Malformed: return who + n::kUnreadable + n::kTryAgain;
    default: break;   // Other
  }
  return refusedLine(who, code, reason);
}

std::string failoverLineStored(const std::string& fromSlug, ExchangeErr err, int httpStatus, const std::string& reason,
                         const std::string& toModel) {
  namespace n = texts::device_notes;
  const std::string code = httpStatus > 0 ? n::kHttp + std::to_string(httpStatus) + ")" : "";
  std::string s = providerName(fromSlug);
  switch (err) {
    case ExchangeErr::Transport: s += n::kUnreachable; break;
    case ExchangeErr::Timeout: s += n::kTimedOut; break;
    case ExchangeErr::Server: s += n::kServerError + code; break;
    case ExchangeErr::RateLimited: s += n::kLimiting + code; break;
    case ExchangeErr::KeyRefused: s += (reason.empty() ? n::kKeyRefused : n::kRefused) + code; break;
    case ExchangeErr::Cut: s += texts::stubs::kCutAnswer; break;
    case ExchangeErr::Malformed: s += n::kUnreadable; break;
    default: s += n::kRefused + code;
  }
  if (!reason.empty()) {
    std::string r = reason;
    while (!r.empty() && (r.back() == '.' || r.back() == ' ')) r.pop_back();
    s += n::kReasonSep + r;
  }
  return s + texts::stubs::kAnswerFrom + toModel + ".";
}

// The person's line for a failed exchange (plain/deliver.h person_lines; the owner's copy pass, E2-COPYA): what
// happened, the one next step, the support reference. Never stored: the stored line is exchangeLineStored.
namespace {
// A refusal's person line: the owner's (the decision's clause and step, the service's words where the cause is not
// known) or a member's (neither).
std::string refusedLine(const std::string& who, orch::RefusalWords words, int httpStatus, const std::string& said,
                        LineFor f) {
  return f.member ? person_lines::memberRefused(who)
                  : person_lines::refused(who, words, httpStatus, ServiceWords(said, f.quoted));
}
// The router's credit clamp: its credit words; after an effect landed, no "shorter message" resend.
std::string clampLine(const std::string& who, int httpStatus, const std::string& said, LineFor f) {
  if (f.landed && !f.member) return person_lines::clampLanded(httpStatus);
  return refusedLine(who, orch::RefusalWords::RouterClamp, httpStatus, said, f);
}
}  // namespace

std::string exchangeLine(ExchangeErr err, const std::string& slug, int httpStatus, orch::RefusalWords words,
                         const std::string& said, LineFor f) {
  namespace l = person_lines;
  const std::string who = servicePhraseOf(slug);
  switch (err) {
    case ExchangeErr::None: return "";
    case ExchangeErr::Transport: return l::unreachable(who, f.landed);
    case ExchangeErr::Timeout: return l::timedOut(who, f.landed);   // ruling 132 item 1
    case ExchangeErr::Server: return l::serverError(who, httpStatus, f.landed);
    case ExchangeErr::RateLimited:
      return words == orch::RefusalWords::RouterClamp ? clampLine(who, httpStatus, said, f)
                                                      : l::busy(who, httpStatus, f.landed);
    case ExchangeErr::ContextRefused: return l::tooLarge(f.landed);
    case ExchangeErr::KeyRefused: return refusedLine(who, words, httpStatus, said, f);
    case ExchangeErr::Cut: return l::cut();
    case ExchangeErr::Malformed: return l::unreadable(f.landed);
    case ExchangeErr::TooLong: return l::tooLong(f.landed);
    case ExchangeErr::Blocked: return l::blocked(f.landed);
    case ExchangeErr::Other: break;
  }
  return f.member ? l::memberOther(who, f.landed) : l::other(who, httpStatus, ServiceWords(said, f.quoted), f.landed);
}

std::string failoverLine(const std::string& fromSlug, int httpStatus, orch::RefusalWords words,
                         const std::string& said, bool* quoted) {
  return person_lines::standIn(servicePhraseOf(fromSlug), words, httpStatus, ServiceWords(said, quoted));
}

bool switchesHost(ExchangeErr err, int httpStatus, const std::string& body) {
  switch (err) {
    case ExchangeErr::Transport:
    case ExchangeErr::Timeout:
    case ExchangeErr::Server:
    case ExchangeErr::RateLimited:
    case ExchangeErr::KeyRefused:
    case ExchangeErr::Cut:
    case ExchangeErr::Malformed: return true;
    case ExchangeErr::Other:   // engine 1's Rejected moves, its BadRequest does not
      return httpStatus > 0 && nimbus::orch::classifyHttpStatus(httpStatus, body) != nimbus::orch::StepErr::BadRequest;
    default: return false;
  }
}

RouterStep routerLadderStep(const RouterAsk& ask, const std::string& lastGood, const std::string& routerDefault) {
  namespace rr = router_refusal;
  rr::RouterRefusal rf;
  rf.status = ask.status;
  rf.reason = ask.reason;
  rf.message = ask.message;
  rf.firstRequest = true;   // a round is rendered again from what is stored: no tool runs twice
  const rr::RefusalKind kind = rr::classifyRefusal(rf);
  RouterStep s;
  s.next = rr::fallbackFor(ask.current, lastGood, routerDefault, kind);
  if (s.next.empty()) return s;
  s.notice = rr::fallbackNotice(kind, ask.picked.empty() ? ask.current : ask.picked, s.next);
  s.movesPick = kind == rr::RefusalKind::Selector;
  return s;
}

bool sameRouterRoute(const std::string& a, const std::string& b) { return router_refusal::sameRoute(a, b); }

bool targetQualified(const HeadTarget& t, hq::Line line) {
  return hq::lookup(t.host.c_str(), t.model.c_str(), line, t.wire).state == hq::State::Qualified;
}

namespace {
// Design section 6 item 7: a target's body budget holds the request it replaces.
bool bodyHolds(const HeadTarget& t, uint32_t capLength) {
  if (!capLength) return true;
  nimbus::orch::tx::HeadBudget b;
  return nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{t.host, t.model, t.routed}, nimbus::orch::tx::kDefaultProfile, b)
             .ok() &&
         b.bodyCap >= capLength;
}
}  // namespace

Status pickFallback(const FallbackFacts& facts, int& index) {
  index = -1;
  if (!facts.order) return Status::fail(Err::InvalidArgument, "plain::pickFallback");
  if (!facts.freshAttempt || facts.effectRun || !facts.headParked) return Status::success();
  for (size_t i = 0; i < facts.order->size(); ++i) {
    const HeadTarget& t = (*facts.order)[i];
    if (!t.parked && bodyHolds(t, facts.capLength) && targetQualified(t, facts.line)) {
      index = (int)i;
      break;
    }
  }
  return Status::success();
}

Status qualifiedTargets(const std::vector<HeadTarget>& ladder, hq::Line line, std::vector<HeadTarget>& out) {
  std::vector<HeadTarget> kept;
  for (const HeadTarget& t : ladder)
    if (targetQualified(t, line)) kept.push_back(t);
  out.swap(kept);
  return Status::success();
}

}  // namespace plain
}  // namespace agent
