#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/plain/deliver.h"   // StatusLine: the one status line of a failed exchange
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/head_qual.h"
#include "nimbus/orch/model_caps.h"

namespace agent {
struct Platform;
}  // namespace agent

// plain/exchange.h - one exchange (PRD section 7): render, post through the kept
// transport, read, the output cap, the retry policy for a direct head (same-host retry
// after 2 s then 8 s on transport, 5xx and 429, at most two per round), cut handling
// (one retry at the largest cap the window allows; cut tool arguments are never
// dispatched) and the checked body writer over providers/wire.h.
//
// Seam declared by lane RB-B0a; the body (plain_exchange.cpp) is lane RB-EX's.
//
// What one call does, in order:
//   1. The output cap. The request is rendered once with the table's cap
//      (providers::tableCap), measured (text bytes and spliced photos), and rendered again
//      with main's load-aware cap for that body inside the round's time
//      (providers::outputCapFor with a RoundLoad): RenderInput::maxTokens is the
//      exchange's, whatever the caller set. A round with tool choice none is a final round.
//   2. The budget. A body over the head's cap (bodyCap) is never sent: the caller's ladder
//      climbs a rung (climb(Climb::OverCap)) and the body is rendered again, until it fits
//      or no rung is left (then ContextRefused with httpStatus 0: nothing was sent). The climb
//      is told the body's size and the cap (ClimbAsk).
//   3. The body check: every JSON string of the body at most 60,000 B and the whole body
//      valid UTF-8. A wire that breaks it is refused before the send (InvalidArgument):
//      plain_body.h's writer keeps a wire inside it.
//   4. The post, with the read window bounded by the turn's remaining soft wall clock, and
//      the error class of the answer:
//        transport (no answer), 5xx, 429: the same request again after 2 s, then after
//          8 s, at most two such retries in the exchange, each only when the wait and a
//          request still fit the wall clock; then one plain line;
//        context refused (413, or a 400 or 422 naming the context): the ladder climbs
//          (climb(Climb::Refused): the caller goes to rung 3) and the request is rendered
//          and sent once more; a second refusal is one plain line;
//        billing or key refused (401, 402, 403, a billing marker): parkHost, one plain line;
//        a 2xx that does not parse: Malformed, one plain line; where the transport stopped at its size limit
//          (HttpResponse::tooLong): TooLong, one plain line, never sent again nor to another head: it would be as long
//          (lane E2-BIG1);
//        a window-full answer (StopReason::Context, lane E2-R4a): kept like a cut, the ladder
//          climbs one rung (climb(Climb::Refused)) and the request goes once more; cut or full
//          again, the kept answer is delivered as Cut;
//        a 400 or 422 naming a refused optional field: resent once without it (ExchangeDeps::refused);
//        a provider's refusal code (Z.ai 1301): an answer with StopReason::Refusal, nothing to run;
//        an unknown model: modelUnusable, one plain line;
//        a cut answer (StopReason::MaxTokens): one retry at the retry cap (more room, and a
//          lower effort where the table says so) when the window allows one, else or when
//          the retry is cut too: the text is kept, every call of the cut answer is marked
//          incomplete (never dispatched), err Cut and the CutAnswer status line; one whose connector
//          calls the provider ran (ParsedStep::ran) is not asked again here: the same request would
//          not show them (lane E2-MCT1; the engine asks on, `afterCut`);
//        anything else: one plain line.
//      A routed head follows the router refusal contract (router_refusals.h): the clamp
//      resends once with the output cap the router names, a short retry_after waits and
//      resends once, park_billing and park_auth park, fail_over sets failOver (the caller's
//      ladder moves to its next qualified target), request_too_large is a context refusal.
//   5. Every request of the exchange renders the same stored state, so a retry never runs
//      a tool again: the exchange dispatches nothing, and the caller stores and dispatches
//      only what the returned step holds.
//
// Status: ok when `out` holds the exchange's outcome (out.err says how it ended, None when
// out.step is the model's answer); InvalidArgument for missing inputs or a body that
// breaks the check; the render's own status when the wire refused to render.
namespace agent {
namespace plain {

// The error class of an exchange. Slugs ride the e item: frozen.
enum class ExchangeErr : uint8_t {
  None = 0,
  Transport = 1,       // connect, TLS, timeout
  Server = 2,          // 5xx
  RateLimited = 3,     // 429
  ContextRefused = 4,  // the provider refused the size: ladder rung 3 and one retry
  KeyRefused = 5,      // billing or key: park the host
  Cut = 6,             // the answer was cut after its retry
  Malformed = 7,       // the answer did not parse
  Other = 8,           // anything else: one plain line
  Blocked = 9,         // a moderation block (the router's): the moderation status line
  Timeout = 10,        // sent, and no answer for (nearly) the whole read window: no same-host retry (E2-Z6 G34)
  TooLong = 11,        // the answer was longer than the transport reads (lane E2-BIG1)
};
inline const char* exchangeErrSlug(ExchangeErr e) {
  switch (e) {
    case ExchangeErr::None: return "ok";
    case ExchangeErr::Transport: return "transport";
    case ExchangeErr::Server: return "server";
    case ExchangeErr::RateLimited: return "rate-limited";
    case ExchangeErr::ContextRefused: return "context";
    case ExchangeErr::KeyRefused: return "key";
    case ExchangeErr::Cut: return "cut";
    case ExchangeErr::Malformed: return "malformed";
    case ExchangeErr::Other: return "other";
    case ExchangeErr::Blocked: return "blocked";
    case ExchangeErr::Timeout: return "timeout";
    case ExchangeErr::TooLong: return "too-long";
  }
  return "other";
}

// The retry policy's numbers (PRD section 7).
inline constexpr uint32_t kRetryWaitMs[] = {2000, 8000};   // before the first and the second retry
inline constexpr uint8_t kMaxSameHostRetries = 2;          // transport, 5xx, 429 together
// A retry is taken only when, after its wait, at least this much of the wall clock is
// left for the request: a request with less time cannot be answered, it only spends.
inline constexpr uint32_t kMinRequestMs = 5000;
// Lane E2-M1: a request the device's own memory failed (HttpResponse::localMemory) is sent once
// more, to the same host only, when internal free is back at the turn floor after the first retry
// wait (kRetryWaitMs[0]); otherwise the exchange ends at once. The floor is the device's
// ORCH_TURN_HARD_FLOOR (a turn is admitted on it; the device asserts the two are equal).
inline constexpr uint32_t kLocalMemoryFloor = 12000;
// Round 3 (finding C): the memory resend's own read window, so the worst case is bounded: the first request (at most
// one read window), the 2 s wait, then at most this.
inline constexpr uint32_t kMemoryResendMs = 30000;
// How many rungs one exchange may climb for a body over its cap (the ladder has four, and rung 3 may take two climbs).
inline constexpr uint8_t kMaxCapClimbs = 7;   // and compaction first (lane RB-C3, ruling 105 item 3); the fourth: E2-CURE

// Why the ladder is asked to climb one rung.
enum class Climb : uint8_t {
  OverCap = 0,   // the rendered body is over the head's body cap: the next rung
  Refused = 1,   // the provider refused the size: rung 3 (PRD section 7)
};
// What the ladder is told: why, and for a body over its cap the body's size and the cap, so a
// rung that omits frees only what the request needs (ruling 44). A refusal knows no size:
// bodyBytes is 0 there.
struct ClimbAsk {
  Climb why = Climb::OverCap;
  size_t bodyBytes = 0;   // the rendered body, photos included (0: not known)
  size_t bodyCap = 0;     // the cap it must fit
  // E2-PHO1: the photo rung, not a history rung: the caller sends this request's photos as their lines (a provider's
  // size refusal: all of them, once; a body over its cap: the oldest one carried, each time) and answers true when the
  // render changed. A size refusal asks it first and keeps the history climb for the next refusal; a body over its cap
  // asks it after the ladder has no rung left, so a turn never fails because of its photos.
  bool photoRung = false;
  // E2-CURG: the last rung, asked when neither the history rungs nor the photos have anything left: earlier messages whatever
  // they are, the newest six of his too, so a message that fits by itself is answered whatever the conversation behind it
  // looks like. Each time it is asked for a body over its cap; once after a size refusal. bodyBytes is known both times.
  bool lastRung = false;
};
// The caller's ladder: climb one rung by changing the state its RenderInput renders (the
// stub-through point, the omission span); false when no rung is left. The exchange renders
// again after every true.
using ClimbFn = std::function<bool(const ClimbAsk& ask)>;
// A request refused for something it named that the provider no longer holds (a photo's
// file id that expired or is unknown). The caller decides by status (engine 2: a 404,
// imageparts::forgetFileIdsOn404) and answers true: the exchange renders once more, the photo
// uploaded again or as its stub, so the turn never fails on an id. False: the refusal stands.
using RefusedRefFn = std::function<bool(int httpStatus, const std::string& body)>;

struct ExchangeDeps {
  HttpTransport* transport = nullptr;
  const Platform* platform = nullptr;   // nowMs and delayMs are required
  // Lane E2-R4a: the boot's refused optional fields (router design section 9; the caller's PSRAM
  // state). A 400 or 422 naming one is resent once without it and remembered here; null: the
  // exchange remembers for itself only.
  nimbus::orch::caps::RefusedFields* refused = nullptr;
};

// Lane E2-UNA1: a conversation's last request, as its provider billed it (a lost one: as it is counted). The caller keeps it
// beside the conversation (RAM) and the exchange writes it; the next one that goes out and gets no whole answer goes by it.
struct LastRequest {
  uint32_t head = 0;        // a hash of provider and model (0: none yet)
  uint32_t textBytes = 0;   // its body, the photos left out
  uint32_t photos = 0;      // its photos, as bytes or by a file id
  uint32_t whole = 0;       // its prompt in tokens, the cached ones too
  uint32_t cached = 0;      // of them read from the cache or written to it: what the next one reads
  uint32_t output = 0;
  uint32_t atMs = 0;
  uint32_t size = 0;        // the tokens that choose its price row: an answer's own, else as near as can be said, where `whole` is
                            // on the high side (lane E2-SML5)
  bool writes = false;      // what is not cached yet is billed as a cache write
};

// Lane E2-UNA2: of a usage's prompt and output tokens, those estimated for requests nobody answered (no cached ones: they are
// in no count of tokens).
struct LostTokens {
  uint32_t prompt = 0, output = 0;
};

struct ExchangeRequest {
  const WireCodec* wire = nullptr;
  const RenderInput* render = nullptr;   // turn and head are required; maxTokens is the exchange's
  uint32_t timeoutMs = 0;      // a read window; 0 or above the route's (readWindowMsFor): the route's
  uint32_t deadlineMs = 0;     // the turn's remaining soft wall clock; required
  uint32_t bodyCap = 0;        // the head's body cap (tx::budgetFor); 0 = its released row (requestBudgetFor)
  ClimbFn climb;               // the overflow ladder; empty = no rung to climb
  RefusedRefFn refusedRef;     // a refused file reference, once per exchange; empty = none
  // E2-PHO1: the provider file ids the last render named (a 404 on such a request is the file's, never the model's).
  const std::vector<std::string>* fileIds = nullptr;
  uint32_t capCeiling = 0;     // the caller's output cap ceiling (the summarizer's rungs); 0 = none
  uint32_t retryCeiling = 0;   // E2-R4b: the cut retry's ceiling under capCeiling (the summarizer's second rung); 0 = capCeiling
  bool summary = false;        // E2-REP5: the summarizer's request: its cap table and time fit are RoundKind::Fold's
  bool once = false;           // E2-PARK1: one request, never sent again (the park's re-check)
  LastRequest* last = nullptr;   // E2-UNA1: this conversation's; null: a lost request counts by its size alone
  bool afterCut = false;       // E2-MCT1: the request that goes on after a cut answer: the cut retry's cap and effort
};

struct ExchangeResult {
  ParsedStep step;             // the answer; usage is the sum of every answered request. E2-UNA1: with an estimate for
                               // each that was sent and got no whole answer, or whose answer names no usage. maxRequestIn is
                               // the longest of them all, a lost one's too (E2-SML5): for the price, no conversation's size
  bool usageMissing = false;   // E2-UNA1: an answer named no usage
  LostTokens lost;             // E2-UNA2: their part of step.usage
  ExchangeErr err = ExchangeErr::None;
  int httpStatus = 0;          // the last answer's status (0: no answer, or nothing sent)
  uint8_t retries = 0;         // requests sent beyond the first
  uint8_t requests = 0;        // requests sent (head requests for the e item)
  uint8_t climbs = 0;          // ladder rungs climbed in this exchange
  uint32_t requestBytes = 0;   // the last request's body, photos included
  uint32_t capBytes = 0;       // the same as the body cap counts it: each photo its share, never its base64 (E2-CFIX3)
  uint32_t ms = 0;             // the whole exchange, waits included
  uint32_t waitedMs = 0;       // of which waits before retries
  uint32_t maxTokens = 0;      // the output cap the last request carried (0 = none sent)
  bool cutRetried = false;     // a cut answer was asked again with the retry cap
  bool failOver = false;       // the router said fail over: the ladder's next target
  bool parkHost = false;       // billing or key refused: the caller parks the host
  bool billing = false;        // that refusal is billing by the classifier's markers (E2-CFIX1: the park's kind)
  // Lane E2-PARK1: that refusal was read from the provider's message words alone (no status, type or code
  // said it): the engine asks the account (one small request) before anything is parked.
  bool byText = false;
  bool refusesModel = false;   // E2-PARK1: the account check was refused too, no billing class: the head model is refused
  bool modelUnusable = false;  // the provider does not know the model: the caller marks it unusable
  // Lane E2-M1: the device could not make, send or read the request for its own memory
  // (HttpResponse::localMemory, or the exchange's own state refused): not retried, never a
  // provider's fault, so the caller ends the turn with its memory line and moves to no other head.
  bool localMemory = false;
  uint16_t dropped = 0;        // what the last request's pre-flight left out (plain/route.h dropped::)
  StatusLine status = StatusLine::None;   // CutAnswer or ProviderError when err != None
  std::string errorLine;       // the one plain line for the owner when err != None
  bool quotes = false;         // errorLine quotes `reason` (E2-FIX610: set where it is built)
  std::string errorLineStored; // errorLine as it may be stored or reach a model: without the provider's reason
  nimbus::orch::RefusalWords words = nimbus::orch::RefusalWords::Key;   // the one cause decision of this refusal
  std::string reason;          // refusalReason of a refusal (Other, or a billing KeyRefused): the person's line only (E2-CFIX1)
  std::string providerBody;    // the provider's own refusal body (first 4 KB) when err is Other (lane E2-FIX7)
  std::string parkBody;        // the refusal body (first 4 KB) when parkHost: the park reads its kind (E2-FIX14)
  // E2-Z6 G30: a routed refusal's machine reason and message (router_refusal.h classifyRefusal reads them).
  std::string routerReason, routerMessage;
  nimbus::orch::tx::ExchangeFacts ref;   // the last request sent, by reference (RB-E3, recordRequest)
};

Status runExchange(const ExchangeDeps& deps, const ExchangeRequest& req, ExchangeResult& out);

// ---- E2-Z6 G30: the router's refusal ladder (engine 1's router_refusal.h, CUM-539) ----------------------
// One routed refusal (its HTTP status, the router's reason and message) of the selector `current` in a turn
// that started on `picked`: the selector to answer on next (a refused model: `lastGood` unless it is the same
// route, else `routerDefault`; a paused upstream: `routerDefault`), "" when none would help (an account,
// budget or tool refusal; the same route again). `notice` is engine 1's line for the person, `movesPick`
// true when the router refused the model itself (the stored pick moves, settleFallback's rule).
struct RouterAsk {
  int status = 0;
  std::string reason, message, picked, current;
};
struct RouterStep {
  std::string next, notice;
  bool movesPick = false;
};
RouterStep routerLadderStep(const RouterAsk& ask, const std::string& lastGood, const std::string& routerDefault);
// Two router selectors name the same route (router_refusal::sameRoute).
bool sameRouterRoute(const std::string& a, const std::string& b);

// ---- qualification: who may answer instead (PRD sections 7 and 9) ------------------------
// One head a fallback order or the router ladder names.
struct HeadTarget {
  std::string host;            // the qualification table's provider slug ("anthropic", ...)
  std::string model;
  nimbus::orch::headqual::Wire wire = nimbus::orch::headqual::Wire::Any;
  bool parked = false;         // the provider park holds this host
  bool routed = false;         // through the Cumulo router (its body budget is the routed one)
};

// True when the table qualifies `t` on `line` (assumed and held rows do not).
bool targetQualified(const HeadTarget& t, nimbus::orch::headqual::Line line);

struct FallbackFacts {
  bool freshAttempt = false;   // the turn's attempt has not sent its first request
  bool effectRun = false;      // an effect tool has run in this turn
  bool headParked = false;     // the turn's head is parked
  nimbus::orch::headqual::Line line = nimbus::orch::headqual::Line::E2;
  const std::vector<HeadTarget>* order = nullptr;   // the fallback order after the head
  // The body of the request a target would replace, in bytes (0: none sent yet). Router design section
  // 6 item 7 (lane E2-R8a): no automatic switch moves a conversation to a smaller body, so a target
  // qualifies only when tx::budgetFor(target).bodyCap holds it.
  uint32_t capLength = 0;
};
// The fallback host that answers instead of a parked head: only a fresh attempt with no
// effect run, only a target that is not parked, whose body budget holds capLength and that the table
// qualifies on `line`;
// index -1 when none may (the owner gets one plain line and no model is called).
Status pickFallback(const FallbackFacts& facts, int& index);

// The router ladder's targets the table qualifies on `line`, in their order; the rest are
// skipped.
Status qualifiedTargets(const std::vector<HeadTarget>& ladder, nimbus::orch::headqual::Line line,
                        std::vector<HeadTarget>& out);

// ---- the parts of the policy, for the tests and the e item -----------------------------
// The class of an answer that is not a usable 2xx: HTTP status and body, routed or not
// (ExchangeErr::None for a 2xx; Transport for status 0). A routed answer that names a
// reason of the router contract is classed by that reason, never by its status.
ExchangeErr classifyAnswer(int status, const std::string& body, bool routed);
// The provider slug of a turn's head (lane RB-T4b): TurnCtx::host when it is a slug, else a known API
// host (the endpoint's, else the turn's), else "cumulo" when routed, else the configured dialect:
// Anthropic Messages "anthropic" and OpenAI Responses "openai" (`byDialect` set: a fallback the engine
// logs), a compatible dialect "custom" (what a custom endpoint is configured as). Empty when the turn
// names no host and the endpoint none: nothing to size. The budget and the exchange's caps read it.
std::string headSlugOf(const TurnCtx& turn, const HeadEndpoint& head, bool* byDialect = nullptr);
// Lane E2-C2 (ruling 158 A2): the provider a turn's request reaches, by its host only: TurnCtx::host when it is
// a slug ("custom", "cumulo" as configured), else a known API host's provider, else "" (an unknown host is no
// known provider). Never the dialect: a custom endpoint or the router is never Mistral, whatever it speaks.
std::string providerOfHost(const TurnCtx& turn);
// The provider an owner's line names: headSlugOf, but "custom" where only the dialect named it (a
// proxy is not the provider).
std::string providerSlugOf(const TurnCtx& turn, const HeadEndpoint& head);
// The provider's own reason from a refusal body, fit for the person's line (lane E2-FIX11): the message
// of its JSON error body reduced to printable ASCII on one line (a control or line-breaking character is
// a space, any other non-ASCII character a '?'), with the characters Telegram's and the web chat's
// Markdown would read as markup replaced, at most 160 bytes. Empty when the body is not JSON, names no
// message, is over 16 KB, or the text looks like it carries a key or token (then no reason at all).
std::string refusalReason(const std::string& body);
// The person's plain line for an exchange that ended with `err` (empty for None): what happened, the one next step,
// then the support reference "(ref A03-500)" with the HTTP status inside it (the owner's copy pass of 15 Dec 2026,
// lane E2-COPYA). `words` is the one cause decision (orch::refusalWordsFor) for KeyRefused, and RouterClamp for the
// router's credit clamp (RateLimited by RetryCapped). `said` (refusalReason: one safe line, at most 160 B) follows
// the plain words as the service's own where the device does not know the cause (class Other, a model-or-account or a
// key-or-model refusal, a billing refusal with the neutral words), before the reference. Never stored.
// `For::landed`: an effect of the turn landed (no class's line then tells the person to resend); `For::member`: the
// chat is not the owner's (a refusal's line then has no service words and no owner-only step). The third read.
// `For::quoted` (optional) is set when the line quotes `said` (E2-FIX610).
struct LineFor {
  bool landed = false;
  bool member = false;
  bool* quoted = nullptr;
};
std::string exchangeLine(ExchangeErr err, const std::string& providerSlug, int httpStatus,
                         nimbus::orch::RefusalWords words = nimbus::orch::RefusalWords::Key,
                         const std::string& said = std::string(), LineFor f = LineFor{});
// The stored line (the chat's history row a model may read), as before the owner's copy pass: "<who> had a server
// error (HTTP 500)..."; no provider words are stored (E2-FIX11): the callers pass no `reason`.
std::string exchangeLineStored(ExchangeErr err, const std::string& providerSlug, int httpStatus,
                               const std::string& reason = std::string());
// Lane E2-PARK1: the person's one line when a held head's message is answered by a stand-in, or a round fails over
// for a refused key or credit: the cause and its step, then "A backup answers for now." and the reference.
std::string failoverLine(const std::string& fromSlug, int httpStatus, nimbus::orch::RefusalWords words,
                         const std::string& said = std::string(), bool* quoted = nullptr);
// Lane E2-P-FO: the stored line for one switch, as before the owner's copy pass: "<provider A> had a server error
// (HTTP 500); this answer came from <model B>." (a refusal's `reason` after the class).
std::string failoverLineStored(const std::string& fromSlug, ExchangeErr err, int httpStatus, const std::string& reason,
                               const std::string& toModel);
// Lane E2-P-FO: does engine 1 move a round that failed this way to another host (fabricRuleFor's switch
// classes)? Transport, server, rate limit, a refused key or credit, a cut, an unreadable answer, and a
// refusal of this request by this host (`httpStatus` and `body` say which: one the same body gets on every
// host, an invalid or unreadable request, never moves). Never a context refusal or a moderation block.
bool switchesHost(ExchangeErr err, int httpStatus, const std::string& body);

}  // namespace plain
}  // namespace agent
