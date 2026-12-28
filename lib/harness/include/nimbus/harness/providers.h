#pragma once
#include <ArduinoJson.h>

#include <cstdint>
#include <functional>
#include <string>

#include "nimbus/harness/fabric.h"      // Directive / ResultEnvelope / FabricErr
#include "nimbus/harness/head_tools.h"  // HeadTools - the multi-turn tool-use loop glue
#include "nimbus/harness/http.h"        // HttpTransport - the device/host seam
#include "nimbus/orch/body_budget.h"    // bodyBudgetError - the refusal the tool loop reads back
#include "nimbus/harness/reply_overflow.h"  // noteUnseenRun / takeUnseenRun (lane QW4)
#include "nimbus/harness/websearch.h"   // websearch::Result - the provider-hosted search
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/orch/ability_route.h"   // AbilityView, AbilityRoute (lane E2-ABL1)
#endif
#include "nimbus/orch/head_loop.h"      // StepErr - the typed step error
#include "nimbus/orch/provider_park.h"  // the one per-provider park (the host park's store)
#include "nimbus/orch/request_budget.h"  // RequestBudget - each request's own budget (lane W)
#include "nimbus/orch/token_usage.h"
#include "nimbus/orch/turn_spend.h"     // TurnSpend - per-host spend of a fabric turn
#include "nimbus/orch/wire_limits.h"    // kJsonStrGuard, foldDigestCap - the string ceilings

// providers - the PORTABLE provider wire layer (Stage H of the harness
// extraction). Everything that used to live inside the device adapters except
// the socket: request URL/header/body construction, structured-output config,
// the head tool-use loop steps (via nimbus::orch::runHeadLoop), response
// parsing, usage extraction, and error mapping - all in std::string space over
// the agent::HttpTransport contract, so the full provider wire is host-tested
// with FakeHttpTransport (test/test_harness_wire_*).
//
// The DEVICE keeps only: the TLS transport (src/agent/transport_tls.cpp -
// WiFiClientSecure + tls_arbiter, the body written as 4,096 B slices of the one
// buffer, paced while the DMA pool is short) and thin String<->std::string wrappers
// in src/agent/adapters/*.cpp (public surfaces unchanged).
//
// Every AGENTS.md wire lesson moved verbatim - the comments ride with the code:
// Anthropic ADVISORY schema + echo-assistant-only-with-tool_use, OpenAI strict
// json_schema + previous_response_id + the F20 chain-poison guard, Mistral
// tool_choice "required" (NOT "any") + no built-in connectors on loop turns,
// custom keyless-on-http. Bodies are built as ONE contiguous std::string and
// handed to the transport whole (on the device, malloc >=128 B spills to PSRAM
// via heap_caps_malloc_extmem_enable(128) - see main.cpp - so large bodies
// never sit on internal SRAM). The transport writes that buffer as 4,096 B slices
// (the record size the TLS client cuts a big write into anyway), with the photos
// base64-encoded into each slice at send time (http.h BodySplice).
#include "nimbus/orch/turn_images.h"   // TurnImage: TurnPhotoIds holds a card copy (E2-PHO1)

namespace agent {
namespace providers {

// The body budget every head had in v5.1.1, and the floor no head's own budget goes
// below (R3, 22 Oct: the measured worst healthy case assembled at 62.8-64.9 KB, about
// 80 KB mid-loop). Each request now carries its OWN budget: the one the host and model
// that send it have (wireBudgetFor below, nimbus/orch/request_budget.h), so a failover
// to a host with a smaller budget refuses the oversize round locally, before anything
// is sent. A body over its budget is REFUSED before the send (fail closed, named, the
// way serializeChecked refuses an over-long string). The refusal is recoverable:
// nothing was sent, so the turn gives up what it can in a defined order (older tool
// rounds, then history and the rest, turn_fit.h) and runs the round again
// (orch_head_loop.cpp). Photos splice in after the check; their share of the window
// comes off the text budget (photoTextBudget, image_parts.h) and their bytes count in
// the round's time fit (RoundLoad, output_caps.h).
inline constexpr size_t kWireBodyMax = 85000;
static_assert(kWireBodyMax % 1000 == 0, "bodyBudgetError states the budget in whole KB");

// The Cumulo router's socket ceiling for one round (lane W, v5.1.2): the egress gives up
// at 95 s, so the device gives up first and fails over instead of waiting for a 504. A
// routed round's ceiling is min(its host's ceiling, this), and every routed request
// carries x-cumulo-deadline-ms = its socket deadline less kRoutedDeadlineSlackMs, so the
// router starts no retry or fallback it cannot finish in time.
inline constexpr uint32_t kRoutedRoundCeilingMs = 90000;
inline constexpr uint32_t kRoutedDeadlineSlackMs = 5000;
inline constexpr const char* kRoutedDeadlineHeader = "x-cumulo-deadline-ms";
// With less than this left Cumulo asks no provider and answers 504 at once (its ROUTER_MIN_ATTEMPT_MS).
inline constexpr uint32_t kRoutedMinAttemptMs = 5000;
// The same header as a line, for a request the device writes on a socket of its own (a picture, voice, a memory, the check
// of a fetched page) and waits `leftMs` more for. "" on a person's own key. Also "" when Cumulo would have too little time:
// `tooLate` says so, and the caller sends nothing or, where the answer costs next to nothing, sends without it.
std::string routedDeadlineLine(const std::string& path, int32_t leftMs, bool* tooLate = nullptr);

// The budget of one request: the host and model that SEND it (`routed`: through the
// Cumulo router, upstream named as the host). requestBudgetFor's, unless a test build
// pins it (below). Every wire reads it per round, never a turn-global value.
nimbus::orch::RequestBudget wireBudgetFor(const std::string& host, const std::string& model, bool routed);

// Test and host builds only (NIMBUS_TEST / NIMBUS_NATIVE): `bytes` != 0 pins every
// wire budget's body bytes (the console's BUDGET <bytes|0>, the HIL legs' calibration,
// test_turn_never_dies' 85,000 B rig); `fn` != nullptr replaces requestBudgetFor for
// the wires (a host suite's per-model table). Both return true when they took effect.
using WireBudgetFn = nimbus::orch::RequestBudget (*)(const std::string& host, const std::string& model,
                                                     bool routed);
bool setTestBudgetOverride(uint32_t bytes);
uint32_t testBudgetOverride();
bool setTestBudgetSource(WireBudgetFn fn);

// The budget of a flat single shot's one prompt string (the custom wire, a loop-off
// Mistral or Z.ai head): the provider string guard less 4 KB for the turn's input and the
// envelope, so the history fitted into it is announced, never cut by the guard (lane W
// fits it). The request budget's own figure (request_budget.h kFlatPromptBytes): the head's
// turn budget sizes a flat turn from it (turnBudgetFor).
inline constexpr size_t flatPromptBudget() { return nimbus::orch::kFlatPromptBytes; }

// A model pinned for one host while this object lives (RAII): a fold rung asks a host
// on a model other than the owner's pick (the Sub step-down) without touching the
// stored pick. The device's and the VN's orchModel closures read modelOverrideFor
// first. Only a direct host (anthropic, openai, mistral: the hosts whose requests read
// orchModel) or the Cumulo router head (its pick reads the pin) can be pinned; another
// host logs and pins nothing. One pin at a time: a pin
// made while another is held logs and pins nothing, so the outer value stays. An empty
// host or model pins nothing. The pin is the pinning thread's own (thread-local, like
// the connector grant's scope): a request on another task never sees it.
class ScopedModelOverride {
 public:
  ScopedModelOverride(std::string host, std::string model);
  ~ScopedModelOverride();
  ScopedModelOverride(const ScopedModelOverride&) = delete;
  ScopedModelOverride& operator=(const ScopedModelOverride&) = delete;
  bool active() const { return active_; }   // this object holds the pin
  const std::string& host() const { return host_; }
  const std::string& model() const { return model_; }

 private:
  std::string host_;
  std::string model_;
  bool active_ = false;
};
// The model the live pin names for `host`, "" when none does.
std::string modelOverrideFor(const char* host);

// The last step of a body build, after serializeChecked: hold the assembled body
// under the request's own `budget` (wireBudgetFor(...).wireBodyBytes, less a photo
// round's share). False + err (the provider refuses the send) when the turn outgrew
// it; err is nimbus::orch::bodyBudgetError's wording, which the refit reads back.
inline bool bodyWithinBudget(const std::string& body, size_t budget, std::string& err) {
  if (body.size() <= budget) return true;
  err = nimbus::orch::bodyBudgetError(budget, body.size());
  return false;
}

// A flat single shot's one prompt string, and a loop's seeded user message: over
// flatPromptBudget() the request is refused with the same size wording (never the
// string ceiling's "request field over 60 KB", which no refit reads), so the turn's
// give-up order runs and the request is built again.
inline bool fieldWithinFlatBudget(const std::string& field, std::string& err) {
  if (field.size() <= flatPromptBudget()) return true;
  err = nimbus::orch::bodyBudgetError(flatPromptBudget(), field.size());
  return false;
}

// The dependency bundle every portable provider function takes. All closures
// are nullable unless noted; a missing closure reads as "" / false / no-op.
// The device builds ONE of these (src/agent/transport_tls.cpp
// deviceProviderDeps()) over store:: + connectors:: + PsramJsonAllocator;
// tests build it over fakes.
struct ProviderDeps {
  HttpTransport* http = nullptr;   // REQUIRED

  // Credentials + models (host = "openai" | "anthropic" | "mistral").
  std::function<std::string(const char* host)> key;
  std::function<std::string(const char* host)> orchModel;

  // The head tool-loop master switch (store::orchToolLoop). The engine also
  // gates by passing tools=nullptr; both must be on for a loop turn (the
  // pre-split adapters checked store::orchToolLoop() themselves - preserved).
  std::function<bool()> toolLoopOn;

  // Anthropic managed-agents NVS caches (sub-sessions only): the shared cloud
  // environment id + the per-model agent map "model=agentid;...".
  std::function<std::string()> antEnvId;
  std::function<void(const std::string&)> setAntEnvId;
  std::function<std::string()> antAgentMap;
  std::function<void(const std::string&)> setAntAgentMap;

  // Custom/proxy endpoint (backend "custom"): base URL ("http://host:port[/..]"
  // = plain HTTP + keyless; "https://"/bare host = TLS), key, wire convention
  // ("openai"|"mistral"|"anthropic"), model.
  std::function<std::string()> customBase, customKey, customConv, customModel;
  // Optional API base path that REPLACES the default "/v1" segment of the request
  // path (parseBase strips any path from customBase, so a router under a sub-path
  // carries it here). Unset/"" = the plain "/v1/...". So the Cumulo head sets
  // "/router/openai/v1" (-> /router/openai/v1/chat/completions) and the Z.ai head
  // sets "/api/paas/v4" (-> /api/paas/v4/chat/completions, which has no /v1).
  std::function<std::string()> customPathPrefix;
  // Optional structured-output mode for the custom HEAD (orchTurnCustom).
  // Unset/"" = response_format json_schema (strict) carrying the orch schema;
  // "object" = response_format {type:"json_object"} plus the JSON-only nudge,
  // for backends that answer 200 but IGNORE json_schema (Z.ai GLM answered in
  // Markdown, 2 of 2 live turns, while json_object returned valid turns - CUM-495).
  std::function<std::string()> customJsonMode;
  // Optional reasoning effort for the custom HEAD body (orchTurnCustom). Non-empty
  // = "reasoning_effort":"<value>" on every attempt; unset/"" = no field (LAN and
  // custom endpoints, byte-identical). CUM-544: Z.ai GLM always reasons and
  // cannot switch it off, and with no bound it out-thinks Z.ai's ~60 s gateway cut
  // on a substantive turn (glm-5.3 replay: no answer at 61 s; "low": 13.5 s).
  std::function<std::string()> customReasoningEffort;
  // Optional per-request budget for the custom HEAD in ms; 0 = the 120 s head
  // default (CUST_HEAD_TIMEOUT_MS). The Z.ai heads set kZaiHeadTimeoutMs.
  uint32_t customHeadTimeoutMs = 0;
  // The custom HEAD runs the tool loop (zaiLoopStep) when the engine passes tools. Set
  // by applyZaiHeadPolicy. A LAN model keeps the single shot: a small model can wedge
  // itself in a forced tool loop.
  bool customToolLoop = false;
  // Whose request budget the custom wire sends under (wireBudgetFor's host): "zai" once
  // applyZaiHeadPolicy pointed these deps at Z.ai (direct or the router's zai upstream);
  // null = "custom" (a LAN or proxy endpoint: the floor, on the flat wire).
  const char* customBudgetHost = nullptr;
  // Points a copy of these deps at the Z.ai head, so the fabric can run a round there.
  // Unset = no Z.ai step on this surface.
  std::function<void(ProviderDeps&)> zaiHead;

  // Cumulo router HEAD override (CUM-242 tool loop). When routerBase() is
  // non-empty, the three native head-turn wire helpers (antRequest / the OpenAI
  // Responses exchange / mistralRequest) rewrite their request to travel THROUGH
  // the router instead of the direct provider host: host = bare routerBase(),
  // scheme/port taken from routerBase (http:// = plain 80, else TLS 443), path =
  // "/router/<upstream>" + path, and the client auth (x-api-key / Bearer) is
  // replaced by a single "Authorization: Bearer routerKey()" (the router injects
  // the upstream's real key server-side and drops the client's). This lets a
  // Cumulo-only device run the SELECTED upstream's native tool loop over the
  // router with no per-provider loop duplication. Unset/"" = direct provider
  // hosts, byte-identical to the pre-router wire (so every existing wire test and
  // every direct-key turn is untouched). Only the cumulo head closure sets these,
  // on a pd it builds per turn - deviceProviderDeps() leaves them null, so a
  // direct anthropic/openai/mistral turn on a device that ALSO holds a Cumulo key
  // is never silently rerouted.
  std::function<std::string()> routerBase;
  std::function<std::string()> routerKey;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // Lane E2-ABL1 (design v6.5.0 B4; the earlier engine has neither, so its image keeps its bytes):
  // Who does a search, and whose key pays (nimbus/orch/ability_route.h). Unset: hostedWebSearch goes by the keys and
  // their parks alone, Mistral, then Z.ai.
  std::function<nimbus::orch::AbilityView()> abilityView;
  // Points a copy of these deps at the Cumulo router, as zaiHead does at Z.ai. Unset: no Cumulo step on this surface.
  std::function<void(ProviderDeps&)> cumuloHead;
#endif

  // Provider-side connector/MCP attach (device: connectors::attach* append tool
  // entries to the request doc). Nullable = none. attachOpenAI rides the OpenAI
  // Responses head + sub-agent dispatch; attachMistral the Conversations
  // single-shot head; attachAnthropic the managed-agent CREATION body
  // (mcp_servers[], sub-agents only).
  std::function<void(JsonDocument&)> attachOpenAI;
  std::function<void(JsonDocument&)> attachMistral;
  std::function<void(JsonDocument&)> attachAnthropic;

  // Platform (loop deadline/heap re-gate). nowMs required for loop turns.
  std::function<uint32_t()> nowMs;
  // Lane QW4 round 3: a plain clock read (no side effect on a test rig's clock) for how
  // long a request was held open, which the estimate of a request with no answer uses.
  // Nullable: such a request then counts no output.
  std::function<uint32_t()> monoMs;
  std::function<uint32_t()> freeHeap;
  // Optional: largest contiguous free INTERNAL block (fragmentation trace for the
  // per-round headloop log - free-vs-largest divergence IS fragmentation).
  std::function<uint32_t()> largestBlock;
  // Optional: largest free block of the DMA-capable pool, the one the transport paces
  // its body slices on (http.h kDmaChunkFloor). Sampled at round start: under that
  // floor the round is FRAGMENTED and its time fit counts the pacing (RoundLoad).
  // Null (host tests, the hosted daemon) = never fragmented.
  std::function<uint32_t()> dmaLargestBlock;
  // Optional: block the calling task for ms (device: vTaskDelay - yields, no new
  // task). Used to let the internal heap recover before the one same-host resend
  // of a request the device could not finish sending (CUM-477). Null = no wait:
  // the resend runs only if the heap is already back past the round floor.
  std::function<void(uint32_t)> delayMs;

  // JsonDocument allocator for the big loop docs (device: PsramJsonAllocator).
  // nullptr = ArduinoJson's default (host tests; also fine on device since
  // malloc spills to PSRAM at >=128 B, but the explicit allocator keeps the
  // node pools off internal SRAM deterministically).
  ArduinoJson::Allocator* alloc = nullptr;
};

// ---- R1: the turn's photos as image parts (nimbus/orch/turn_images.h) -----------
// Every head loop seeds its transcript with the photos of the turn in flight
// (activeTurnImages) and its renderer puts them into the seeded user message as the
// provider's image parts, or their machine transcriptions when the model cannot see
// them. On an Anthropic head with a direct key each photo is uploaded once per turn
// (the Files API) and referenced by file_id in every round; when the loop ends the
// uploads are kept for re-attach (below) or queued for deletion, which the device runs
// one at a time on its idle step (deletePendingUploads), never inside a turn and never
// before the reply.
size_t pendingUploadDeletes();
// Delete up to `max` queued uploads; returns how many were settled (deleted, gone,
// or refused for good). A transient failure keeps the id for a later call.
int deletePendingUploads(const ProviderDeps& pd, int max = 1);
// Lane E2-Z7 (review of wave 1, money), shared with the device by lane E2-FIX610: a failed photo-upload DELETE (a 429, a
// 5xx, no network) is asked again after 60 s, then twice as long each time it fails, at most 30 minutes; a settled one
// lets the next go at once.
struct UploadDeleteBackoff {
  static constexpr uint32_t kFirstMs = 60000, kMaxMs = 30 * 60000;
  uint32_t fromMs = 0, waitMs = 0;
  bool due(uint32_t nowMs) const { return nowMs - fromMs >= waitMs; }
  void settled(int done, uint32_t nowMs) {
    waitMs = done > 0 ? 0 : !waitMs ? kFirstMs : waitMs * 2 < kMaxMs ? waitMs * 2 : kMaxMs;
    fromMs = nowMs;
  }
  // The other side named a wait itself (the router's retryAfterMs): the least one, within the longest; the doubling goes on.
  void asked(uint32_t ms) {
    ms = ms < kMaxMs ? ms : kMaxMs;
    if (ms > waitMs) waitMs = ms;
  }
};
// Engine 2's idle step: a delete is due now, and one attempt (true: settled). E2-PHO2: each home (photoHomeOf) has a wait
// of its own, so one that is down neither holds back another's deletions nor is asked at every pass.
bool uploadDeleteDue(uint32_t nowMs);
bool uploadDeleteStep(const ProviderDeps& pd, uint32_t nowMs);
// Lane IMG: an Anthropic head keeps a turn's uploads to re-attach the photos to their
// history messages in later turns (RAM only; every upload also expires at the provider:
// engine 1's two hours after it was made, engine 2's after 30 days). The idle step tends
// them: engine 1's unused for an hour, engine 2's near its expiry, are queued for
// deletion. Due: there is such work now.
bool keptUploadsDue(uint32_t nowMs);
// Queue the deletion of every such upload; returns how many.
int tendKeptUploads(uint32_t nowMs);
// Lane E2-REP4, engine 2 on a head with a home (below): uploads the photos of a set once to the home the turn opened
// (imageparts::openIds; the Files API; a failed one stays inline) and returns the count; `lastStatus` (when given) the last
// upload's HTTP status (0 or less: no answer).
int uploadTurnPhotos(const ProviderDeps& pd, nimbus::orch::TurnImages& imgs, int* lastStatus = nullptr);
// Lane E2-FIX610: the conversation `chatKey` is over (a /clear, a chat that lost its access): the deletion of its photo
// copies at the provider is queued now (the idle step deletes one a pass): the kept ids and those of `record`, its
// head.json's (tx::keptIdsOf). Returns how many.
int dropChatPhotoCopies(const std::string& chatKey, const std::vector<std::string>& record, uint32_t nowMs, uint64_t epochNow);
// Lane E2-PHO2: where the photo copies of a head on `provider` live, with a direct key: 0 Anthropic, 1 OpenAI; -1: that head
// is sent the bytes (Mistral, Z.ai, a custom endpoint). E2-PHO4: 2 and 3 are the same two through the Cumulo router
// (plain/photo_caps.h photoHomeOfHead, image_parts.cpp kFileHomes). The deps of the calls about a copy (uploadTurnPhotos,
// uploadDeleteStep) name the router in routerBase and routerKey; only the copies kept there go through it.
int photoHomeOf(const std::string& provider);
// E2-PHO1: a turn's renewal rule, fixed at its open: on (a cold open) renews every id that was older than ageMs at atMs
// (device clock), so no id changes later in the turn as the clock moves.
struct KeptRenew {
  bool on = false;
  uint32_t atMs = 0, ageMs = 0;
};
// E2-PHO1, read once at a turn's open: 0 while a request named one of the chat's ids within `lifetimeMs` (the cache may
// be warm: no id changes), else the age past which a kept id is renewed now (it would reach the provider's expiry
// inside the next warm window).
uint32_t keptIdRenewAge(const std::string& chatKey, uint32_t nowMs, uint32_t lifetimeMs);
inline constexpr int kUploadStatusNone = 1;   // no upload made yet
inline constexpr int kUploadOtherKey = 2;     // E2-PHO3: none made between turns: not the key of the last turn
// No answer, a 429 or a 5xx: the Files API is not taking uploads now (no more this turn).
inline bool uploadsDownStatus(int s) { return s <= 0 || s == 429 || s >= 500; }
// Review e: a set's status is its first down status, else its last one, so a 429 inside an album is never hidden by a
// later success.
inline int worseUploadStatus(int have, int code) { return have != kUploadStatusNone && uploadsDownStatus(have) ? have : code; }
// A photo's stored copy, borrowed while its holder keeps it (no ownership, no string copied).
struct CardCopy {
  const uint8_t* bytes = nullptr;
  size_t len = 0;
  const char* mime = "image/jpeg";
};
// What a host gives for its photos, by ref: plain functions and their context (no std::function on the device's photo path).
struct PhotoIo {
  bool (*read)(void* ctx, const std::string& ref, CardCopy& copy) = nullptr;   // its bytes into memory (false: not read); required
  void (*drop)(void* ctx, const std::string& ref) = nullptr;                   // free what `read` took
  bool (*gone)(void* ctx, const std::string& ref) = nullptr;                   // the card answers and has no such photo any more (E2-FIX610)
  int (*upload)(void* ctx, nimbus::orch::TurnImages& one, int& status) = nullptr;   // uploadTurnPhotos over the host's deps
  void* ctx = nullptr;
};

// E2-PHO1, E2-PHO3: one turn's photos on a head with a home for their copies, the composition the device's photo hook and
// the tests both run (src/agent/orchestrator_plain.cpp photoFor). begin() before the turn opens: every id the turn names is
// pinned (never evicted during it), and its first photo fixes the renewal rule (a cold open: no request named the chat's ids
// within the cache lifetime). A photo has one form for the whole turn: a head whose thinking is bound to the request refuses
// the turn's own thinking after a photo in it changed form. The form, by the provider row's two limits (model_caps.h, read at
// the open: imageparts::openForms):
//  - the photos in view together small (photoStayKB): bytes, whatever copies are held;
//  - else the photo's held copy, by id, with no card read;
//  - else bytes, for all such photos together up to photoFirstKB: the owner waits for no upload, the copy is made after the
//    reply (imageparts::copyStep);
//  - else uploaded now, before the request. A photo the provider refused by itself is not asked again for a day (E2-PHO2),
//    and after no answer, a 429 or a 5xx none more for any photo this turn: bytes when `inlineOk` (the planner's inline
//    budget), else its line.
class TurnPhotoIds {
 public:
  enum class Form : uint8_t { Id, Inline, None };
  struct Ask {   // `ref` and `inlineOk` in; the id or the copy out
    std::string ref;
    bool inlineOk = true;
    std::string id;
    CardCopy copy;
  };
  void begin(const std::string& chatKey);   // the home and the cache life are openIds', which the engine calls at the turn's open
  void end();
  bool on() const { return !chat_.empty(); }
  Form form(Ask& a, const PhotoIo& io, uint32_t nowMs);
  bool uploadsDown() const { return down_; }

 private:
  const KeptRenew& renew(uint32_t nowMs);
  bool held(Ask& a, uint32_t nowMs);
  bool goneHere(Ask& a, const PhotoIo& io);
  Form fromCard(Ask& a, const PhotoIo& io, uint32_t nowMs);
  std::string chat_;
  std::vector<std::string> bytes_;   // the photos this turn sends as bytes
  KeptRenew renew_;
  bool renewKnown_ = false;
  bool down_ = false;
};

// ---- head-orchestrator turns (std::string space) ----------------------------
// Same contract as the engine's ProviderTurnFn: send system(instructions) +
// user(inputs), get the strict orch_turn JSON in outJson. convId is in-out
// provider continuity; tools non-null (AND toolLoopOn) => the bounded
// multi-turn tool-use loop.
bool orchTurnAnthropic(const ProviderDeps& pd, std::string& convId,
                       const std::string& instructions, const std::string& inputs,
                       std::string& outJson, std::string& err,
                       const HeadTools* tools, nimbus::orch::TokenUsage* usage);
bool orchTurnOpenAI(const ProviderDeps& pd, std::string& convId,
                    const std::string& instructions, const std::string& inputs,
                    std::string& outJson, std::string& err,
                    const HeadTools* tools, nimbus::orch::TokenUsage* usage);
bool orchTurnMistral(const ProviderDeps& pd, std::string& convId,
                     const std::string& instructions, const std::string& inputs,
                     std::string& outJson, std::string& err,
                     const HeadTools* tools, nimbus::orch::TokenUsage* usage);
// Mistral reserved-connector-name guard (web_search collides with our Tavily
// tool → 422). safeName renames on the wire; unsafeName inverts before dispatch.
std::string mistralSafeName(const std::string& n);
std::string mistralUnsafeName(const std::string& n);

// ---- per-provider STEP FACTORIES (Stage 2 phase 5) --------------------------
// Each returns a HeadStepFn performing ONE model turn on that provider, rendered
// from (and paired with) the SHARED canonical transcript - the building block of
// the engine's mid-turn failover: a failed round on host A re-runs on host B
// against the same transcript (results are data; nothing re-dispatches).
// ⚠ Lifetime: `instructions`/`ht`/`usage`/`tr` are captured BY REFERENCE - the
// caller's frame must outlive every call of the returned step. `pd` is copied.
nimbus::orch::HeadStepFn antLoopStep(const ProviderDeps& pd, const std::string& instructions,
                                     const HeadTools& ht, nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr);
nimbus::orch::HeadStepFn oaiLoopStep(const ProviderDeps& pd, const std::string& instructions,
                                     const HeadTools& ht, nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr);
nimbus::orch::HeadStepFn misLoopStep(const ProviderDeps& pd, const std::string& instructions,
                                     const HeadTools& ht, nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr);

// One round on the custom-endpoint deps (Z.ai): pd already carries the endpoint,
// applyZaiHeadPolicy's effort and budget, and the model.
nimbus::orch::HeadStepFn zaiLoopStep(const ProviderDeps& pd, const std::string& instructions,
                                     const HeadTools& ht, nimbus::orch::TokenUsage* usage,
                                     nimbus::orch::Transcript& tr);

// ---- web search hosted by the provider ------------------------------------------
// web.search with no Tavily key (VN reality check, 1 Nov: "Every model answered that it
// cannot look anything up"; CUM-823). Mistral's built-in search first: it answered with
// the current release and its sources, live 1 Nov. Z.ai's second: it answered with a
// release eight months old from Chinese-language blogs, so its results carry their dates.
// Available when a provider with such a search has a key and is not parked.
bool hostedWebSearchAvailable(const ProviderDeps& pd);
websearch::Result hostedWebSearch(const ProviderDeps& pd, const std::string& query, int maxResults);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// The same with abilityView set, and nothing of the older path in its frame: the device calls it deep in a turn.
websearch::Result searchByTable(const ProviderDeps& pd, const std::string& query, int maxResults);
#endif
websearch::Result mistralWebSearch(const ProviderDeps& pd, const std::string& query);
websearch::Result zaiWebSearch(const ProviderDeps& pd, const std::string& query, int maxResults);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Lane E2-ABL1: one search with the provider's own tool, a small request of its own (never in the head's turn, so the
// conversation's cache stands): OpenAI's Responses and Anthropic's Messages, over the key or the router `pd` carries,
// with the model and the most searches of `route`.
websearch::Result openaiWebSearch(const ProviderDeps& pd, const nimbus::orch::AbilityRoute& route, const std::string& query);
websearch::Result anthropicWebSearch(const ProviderDeps& pd, const nimbus::orch::AbilityRoute& route, const std::string& query);
// The words over a search (mistralWebSearch's), for both.
const char* searchInstructions();
#endif

// True iff the fabric loop can drive this host (anthropic/openai/mistral/zai - the
// custom LAN backend is single-shot only). The engine consults this before
// routing a turn to the fabric; keep in sync with loop_common's makeStep.
bool fabricSupports(const std::string& host);

// The engine-owned multi-provider fabric loop (impl: providers/loop_common.cpp).
// One canonical Transcript; a failed round retries same-host once, then switches
// to the next host in `hostList` (bounded ≤2 switches), re-running the SAME
// round - executed results ride the transcript, nothing re-dispatches. `notify`
// fires once per switch (fromHost, toHost); lastFabricSwitch() says why.
// CUM-477: wrap a loop step with ONE same-host resend for a request the device
// could not finish SENDING (a short head/body write - the provider never saw it,
// so the resend duplicates nothing). Under heap pressure (free internal heap
// below cfg.roundMinHeap, the largest block below cfg.roundMinLargest, or the
// transport's "low memory" tag) it first waits, bounded, for the heap to recover
// past that floor; if it does not, the step fails with "low memory: ..." so the
// owner hears the device ran out of working memory, not "check the connection".
// The per-host loops (runOaiLoop/runAntLoop/runMisLoop - the Cumulo router head
// runs these, never the fabric) use it, and so does every host step of the fabric
// (runFabricLoop), whose own same-host retry and switch come after it.
// The caller keeps the context (and what it points at) alive for the whole loop;
// the returned step holds only the pointer.
struct ResendCtx {
  const ProviderDeps* pd;
  const nimbus::orch::HeadLoopConfig* cfg;
  const nimbus::orch::HeadStepFn* inner;
  const char* who;
  // OUT: the last step's request was not sent and this wrapper settled it (resent
  // it once, or refused to for memory), so a caller's own same-host retry must not
  // send it again (the fabric loop).
  mutable bool settled = false;
};
nimbus::orch::HeadStepFn resendUnsentOnce(const ResendCtx* ctx);

// One host's tool loop: what the Cumulo router head, the hosted Virtual Nimbus and a device with
// mid-turn failover off run. A round too big for the wire or the provider's window gives things
// up and runs again, and a cut round runs once more with the note, exactly as in the fabric, with
// no other host to move to. `make` builds the host's step on the prompt the requests send; it is
// called again when a refit changes that prompt, so any state a step keeps must outlive it.
using HostStepMaker = std::function<nimbus::orch::HeadStepFn(const std::string& instructions, nimbus::orch::Transcript& tr)>;
struct HostLoop {
  const ProviderDeps& pd;
  const HeadTools& ht;
  const char* who;    // the log's name for it
  const char* host;
  HostStepMaker make;
};
bool runHostLoop(const HostLoop& loop, const std::string& instructions, const std::string& inputs,
                 std::string& outJson, std::string& err);

// ---- the fabric's typed failover (lane K) --------------------------------------
// Every failed round is classified (nimbus::orch::StepErr) and the fabric acts on
// the kind (fabricRuleFor): one same-host resend only for a cause in transit
// (Transport, RateLimited, ServerError); an immediate switch for a refusal of this
// request on this host (Timeout, Rejected, Cut, Auth, Billing); neither for a
// request that is unreadable anywhere (BadRequest) or a device that could not make
// or send it (LowMemory, Unsent). A billing or auth refusal also PARKS the host:
// later turns start on the next host with no request, retry or notice spent on it,
// until its key changes, a request there succeeds, or kParkProbeMs passes (then one
// probe request; a second refusal re-parks it quietly).
//
// The park is the Chat seam of the one per-provider park (nimbus/orch/provider_park.h):
// a refusal learned on any seam (embeddings, the caption step, a spawn, speech, the
// download scan) parks the host here too, and the state is kept on flash across a
// restart. A host closed by a refusal (out of credit, or a refused key) gets no
// request outside its re-check or a key change: with no open host the turn ends with
// parkedRefusalError. A PAUSED host (the pause switch: the owner, the spend ceiling)
// is never asked at all.
inline constexpr uint32_t kParkProbeMs = nimbus::orch::ProviderPark::kRecheckMs;
// Why a host is parked (hostParked). kind None = not parked; kind Paused = the pause
// switch holds it (`paused` = its causes, provider_park.h PauseCause).
struct HostPark {
  nimbus::orch::StepErr kind = nimbus::orch::StepErr::None;
  int httpStatus = 0;
  uint8_t paused = 0;
  nimbus::orch::ParkCause cause = nimbus::orch::ParkCause::Unspecified;   // what the router said
};
// Closed now? `why` (optional) receives the refusal or pause that closed it. A host
// whose key changed since it was parked is open again (a new start). A READ: a host whose
// re-check is due reads open, and asking takes nothing (a candidate list asks about hosts
// it will not call). The one probe is claimed by the wire when the request really leaves
// (wire::exchange), so it cannot be spent on a host nobody called.
bool hostParked(const ProviderDeps& pd, const std::string& host, HostPark* why = nullptr);
// The park's re-check outcome lines reach the one log (idempotent; the wire and the
// fabric call it, so a seam that only ever sends still logs them).
void wireParkLog();
void parkHost(const ProviderDeps& pd, const std::string& host, nimbus::orch::StepErr kind,
              int httpStatus);
// A failed round there: parks on a billing or auth refusal; re-arms an existing
// park when the failed round was its probe (whatever the failure).
void noteHostFailed(const ProviderDeps& pd, const std::string& host, nimbus::orch::StepErr kind,
                    int httpStatus);
void unparkHost(const std::string& host);   // a request there succeeded
void clearHostParks();                      // tests: every park, latch and pause

// The last provider switch the fabric made (or a parked head it started past),
// read by the engine's notify callback for the owner notice. Single-task by
// design, so the record read inside notify is exact.
struct FabricSwitch {
  std::string from, to;
  nimbus::orch::StepErr kind = nimbus::orch::StepErr::None;
  int httpStatus = 0;
  bool parkedStart = false;   // the turn started past a parked head: nothing new to tell
};
const FabricSwitch& lastFabricSwitch();

// Test rigs only (host tests): pin the record the engine's notify callback reads
// inside the notify call, so a scripted fabric can say WHY a host changed without
// the real provider loop. Single-task exact, like the record it replaces.
void setTestFabricSwitch(const FabricSwitch& sw);

// Test builds (the bench billing leg): every request to API host `host`
// ("api.anthropic.com") is answered locally with `status` and `body` - nothing is
// sent - until cleared. The test console wires it. Defined only in test and host
// builds (NIMBUS_TEST / NIMBUS_NATIVE): the production image has neither the
// setter nor the check. Paired with setTestFirstAttemptCap (output_caps.h). Both
// return true when the override took effect: one signature for every declaration
// (a void here and a bool in another header is two functions with one mangled name).
bool setTestStatusOverride(const std::string& host, int status, const std::string& body);
bool clearTestStatusOverride();
// The override status for "the request could not be sent": the first write left 0
// bytes (L19-14), so the step fails Unsent with no request to the provider.
inline constexpr int kTestUnsentStatus = -1;
bool testStatusOverride(const std::string& host, int& status, std::string& body);

// Spend (lane T): each host bills into its own counter, and on EVERY exit each host
// that billed is filed into `spend` once, under the model configured for it then and
// its own served echo - never one sum filed under the last host. No default on
// purpose: a caller still passing a TokenUsage* fails to compile. Every failed
// attempt is reported to ht.onStepError with its host, including the early exits for
// a kind that is neither retried nor switched (BadRequest, LowMemory); a parked head
// the turn starts past was not asked, so it reports nothing. `err` stays the LAST
// error, as the classifiers expect.
bool runFabricLoop(const ProviderDeps& pd, const std::vector<std::string>& hostList,
                   const std::string& instructions, const std::string& inputs,
                   std::string& outJson, std::string& err, const HeadTools& ht,
                   nimbus::orch::TurnSpend* spend,
                   const std::function<void(const std::string& fromHost,
                                            const std::string& toHost)>& notify);
// Normalize a tool_call id to chat-completions' required 9-alphanumeric shape.
// Mistral's own ids pass through; a FOREIGN id (an Anthropic/OpenAI id in a
// transcript carried over by mid-turn failover) maps to a deterministic 9-char
// digest - applied consistently to a call and its paired tool message.
std::string mistralCallId(const std::string& id);
// NEW (Stage H): the head on a custom/LAN endpoint - ONE single-shot structured
// turn over the OpenAI chat-completions dialect (response_format json_schema
// when the backend accepts it, or json_object when pd.customJsonMode says so;
// on a 400 it retries once schema-less with a JSON-only nudge, leaning on the
// engine's lenient parseHeadReply + salvage). Each request may take up to the
// head budget: pd.customHeadTimeoutMs, else 120 s (the OpenAI/Anthropic ceiling).
// The Z.ai heads share this path with their own 50 s budget (kZaiHeadTimeoutMs), and
// run the tool loop when tools are passed (pd.customToolLoop). A LAN head has NO tool
// loop (`tools` advertises nothing; when the engine passes it, its round floor drives
// the one resend of a request that never left, CUM-477);
// customConv "anthropic" is refused (the head speaks chat-completions only).
// Registered in orchestrator.cpp ONLY when store::hasCustom().
// A request that reached the provider but got no answer inside the budget fails
// with err "timeout: ..." (the engine reads it as a Timeout - no same-host retry,
// an honest "did not answer in time" notice); any other transport failure is
// "network".
bool orchTurnCustom(const ProviderDeps& pd, std::string& convId,
                    const std::string& instructions, const std::string& inputs,
                    std::string& outJson, std::string& err,
                    const HeadTools* tools, nimbus::orch::TokenUsage* usage);

// ---- one provider time policy (lane K) ------------------------------------------
// Every request is non-streamed: nothing arrives until the model has finished, so
// the socket deadline is the whole round. One table for every head and every
// synchronous sub (a test walks every adapter against it). Mistral ran at 60 s
// while every other provider had 120 s, and a slow Mistral round read as a dead
// network, was retried for another 60 s, then failed over.
inline constexpr uint32_t kHeadRoundCeilingMs = 120000;   // anthropic, openai, mistral, custom heads
inline constexpr uint32_t kSyncSubCeilingMs   = 120000;   // a sub that runs inside its POST
inline constexpr uint32_t kMinRoundMs         = 8000;     // a near-exhausted final round still gets a shot
// Mistral's gateway closes a non-streamed request at 60 s: measured 1 Nov on
// mistral-large-4-0 and mistral-medium-latest (60.1 s, no response). A deadline just past
// it reads the close as a timeout, so the turn fails over at once. At 120 s the close read
// as a dead network and paid a same-host retry for another 60 s (the 3m56s album, 31 Oct).
inline constexpr uint32_t kMistralRoundMs     = 65000;

// ---- Z.ai (GLM) wire policy (CUM-544) ---------------------------------------
// ONE place for every Z.ai request path: the direct BYOK head, the Cumulo
// router's zai upstream head, and both sub-agent dispatches. GLM always reasons;
// "low" bounds it (the owner has no effort knob - none exists to reuse, and NVS
// keys are frozen). The head budget sits under Z.ai's ~60 s gateway cut, and a
// timeout fails over without a same-host retry, so an owner waits about 50 s
// before the fallback provider answers - never the old 2 x 120 s.
inline constexpr const char* kZaiReasoningEffort = "low";
inline constexpr uint32_t    kZaiHeadTimeoutMs   = 50000;
// The reasoning effort a request to this upstream/backend must carry ("" = none).
// "zai" -> kZaiReasoningEffort; every other name -> "".
const char* reasoningEffortFor(const std::string& upstream);
// Apply the Z.ai head policy to a pd already pointed at a Z.ai endpoint:
// json_object mode for a single shot (CUM-495), the tool loop, kZaiReasoningEffort,
// kZaiHeadTimeoutMs.
void applyZaiHeadPolicy(ProviderDeps& pd);
// Point pd at the Cumulo router's single-shot chat-completions head for an
// upstream the native fabric does not drive (zai, or any unknown name):
// base = pd.routerBase(), path prefix "/router/<upstream>" (no /v1 - the zai
// upstream path has none), key = pd.routerKey(), convention openai, json_object
// mode, the given bare model, and the Z.ai policy when upstream is "zai".
void configureRouterCompatHead(ProviderDeps& pd, const std::string& upstream,
                               const std::string& model);

// ---- sub-session dispatch/poll/cancel/answer --------------------------------
// Anthropic Managed Agents (cloud sandbox sessions; env/agent cached via the
// ant* closures). defaultModel = the device's ANT_MODEL fallback. The cached ids
// are loaded once per boot into RAM and written through to the closures; a
// write that does not read back (a full NVS partition) is logged and RAM keeps
// serving the id until restart, so no spawn re-creates them (CUM-481). A non-2xx
// on any call of the spawn chain logs the provider's reason (<= 150 chars) and
// classifies: 429 -> RateLimited (+ Directive::rateLimit), 401/403 -> Auth,
// 404 -> NotFound, other 4xx -> BadRequest, 5xx -> RemoteFail (CUM-474). A
// session create that names a cached id dead (404, or a 400 "... is archived")
// drops both cached ids so the next dispatch re-creates them.
FabricErr antDispatch(const ProviderDeps& pd, const char* defaultModel,
                      const Directive& d, char outJobId[72]);
std::string antModelRun(const char* defaultModel, const Directive& d);   // the model that run takes
FabricErr antPoll(const ProviderDeps& pd, const char* jobId, ResultEnvelope& env);
// Cancels (antCancel, oaiCancel): Ok on any 2xx, NotFound when the provider no longer
// has the job (404, 410: nothing left running), else RemoteFail (lane QW4: the job engine
// keeps a job whose cancel was not confirmed and asks again).
FabricErr antCancel(const ProviderDeps& pd, const char* jobId);
FabricErr antAnswer(const ProviderDeps& pd, const char* jobId, const char* userText);
// Drop the boot-lifetime RAM copy of the managed-agent ids; the next dispatch
// reloads them from the closures. Host suites call it between cases.
void antForgetIds();

// OpenAI Responses background mode, host/key/model-parameterized (kept generic
// exactly like the pre-split openai_responses:: so a proxy could reuse it).
FabricErr oaiDispatch(const ProviderDeps& pd, const char* host, const std::string& key,
                      const char* model, const char* backend, const Directive& d,
                      char outJobId[72]);
FabricErr oaiPoll(const ProviderDeps& pd, const char* host, const std::string& key,
                  const char* backend, const char* jobId, ResultEnvelope& env);
FabricErr oaiCancel(const ProviderDeps& pd, const char* host, const std::string& key,
                    const char* jobId);

// Mistral sub-session: ONE synchronous chat/completions call, result cached in
// a RAM slot; poll serves it as Done. model = the resolved sub model.
FabricErr mistralDispatch(const ProviderDeps& pd, const std::string& model,
                          const Directive& d, char outJobId[72]);
// The model that run takes. A run that the provider moves to another one says so in Directive::ran.
std::string mistralModelRun(const ProviderDeps& pd, const std::string& model, const Directive& d);
FabricErr mistralPoll(const ProviderDeps& pd, const char* jobId, ResultEnvelope& env);
FabricErr mistralCancel(const ProviderDeps& pd, const char* jobId);

// Custom/proxy sub-session: synchronous chat-completion per the configured wire
// convention (openai/mistral -> /v1/chat/completions; anthropic -> /v1/messages).
FabricErr customDispatch(const ProviderDeps& pd, const Directive& d, char outJobId[72]);
std::string customModelRun(const ProviderDeps& pd, const Directive& d);   // the model that run takes
FabricErr customPoll(const ProviderDeps& pd, const char* jobId, ResultEnvelope& env);
FabricErr customCancel(const ProviderDeps& pd, const char* jobId);

// Generic OpenAI-compatible sub-session (Z.ai GLM, Cumulo router, or any other
// chat-completions endpoint). Synchronous: dispatch runs the call inline against
// host+basePath (basePath+"/chat/completions", Bearer key) and caches the answer;
// poll returns it. jobId = "<backendTag>:<id>"; the SAME backendTag routes poll/
// cancel back here via the device adapter. A small multi-slot RAM cache lets Z.ai
// and Cumulo coexist. The endpoint is passed explicitly (not via the pd.custom*
// closures) so several such providers run at once.
// The upstream's native wire. A router (Cumulo) proxies each upstream on ITS OWN
// wire under /router/<upstream>/v1/: OpenAI/Mistral/Z.ai speak chat-completions,
// Anthropic speaks Messages. Auth is Bearer either way (the router key).
enum class CompatWire { OpenAIChat, AnthropicMessages };

struct CompatEndpoint {
  const char* host = nullptr;
  uint16_t    port = 443;
  bool        tls = true;
  std::string basePath;     // e.g. "/api/paas/v4" or "/router/anthropic/v1"
  std::string key;          // Bearer token ("" = no auth header)
  std::string model;
  const char* backendTag = "compat";  // jobId prefix + adapter route key
  CompatWire  wire = CompatWire::OpenAIChat;
  // "" = no field; else "reasoning_effort":"<value>" on the chat-completions body
  // (the Z.ai sub-agents: reasoningEffortFor("zai"), CUM-544).
  std::string reasoningEffort;
};
FabricErr openaiCompatDispatch(const ProviderDeps& pd, const CompatEndpoint& ep,
                               const Directive& d, char outJobId[72]);
// The read deadline of that one POST: kZaiHeadTimeoutMs for a Z.ai sub (backend
// "zai", or the router's zai upstream at basePath /router/zai), else 120 s.
uint32_t compatSubDeadlineMs(const CompatEndpoint& ep);
FabricErr openaiCompatPoll(const ProviderDeps& pd, const char* backendTag, const char* jobId,
                           ResultEnvelope& env);
FabricErr openaiCompatCancel(const ProviderDeps& pd, const char* jobId);

}  // namespace providers
}  // namespace agent
