#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/http.h"
#include "nimbus/harness/output_caps.h"   // tableCap: the head's effort (E2-FIX14)
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/model_catalog.h"   // gptGeneration: an OpenAI reasoning head (E2-Z6 G31)
#include "nimbus/orch/model_defaults.h"  // BackgroundTurnScope: a routine's low effort (E2-Z6 G31)
#include "nimbus/orch/router_route.h"   // resolveRouterRoute: a routed slot's effort (E2-REP1)
#include "nimbus/orch/token_usage.h"
#include "nimbus/orch/tx/rules.h"   // BoundTools (E2-FIX5)

namespace nimbus {
namespace orch {
namespace tx {
class TxArena;
}  // namespace tx
struct ConnectorInfo;   // nimbus/orch/connectors_wire.h (lane E2-P-CONN2)
}  // namespace orch
}  // namespace nimbus

// plain/wire.h - the renderer and parser one dialect implements (PRD section 1,
// "Request on each wire"). render() is a pure function of stored state: the same
// RenderInput gives the same bytes, which is the prefix property the battery tests.
// parse() reads one response into a ParsedStep.
//
// Each wire lives in its own file (lib/harness/src/providers/plain_wire_<dialect>.cpp,
// lanes RB-W1a/W1b, RB-W2, RB-W3, RB-W4) and is reached through wireFor(), whose switch
// sits in lib/harness/src/plain_wire.cpp: a wire lane adds its one case there.
//
// Seam declared by lane RB-B0a.
namespace agent {
namespace plain {

struct Route;   // plain/route.h (lane E2-R4a)

// The system text in its three cache blocks: [core][skills index + pinned notes]
// [digests + recent files].
struct SystemBlocks {
  std::string core;
  std::string notes;
  std::string digests;
};

// Where the head lives and how it is asked: what render() needs beyond the transcript.
// The key is read through a function at render time and never stored by a wire.
struct HeadEndpoint {
  std::string host;                 // "api.anthropic.com", a custom base's host, the router
  uint16_t port = 443;
  bool tls = true;
  std::string basePath;             // "" = the dialect's default ("/v1")
  std::string effort;               // reasoning effort ("" = the provider default)
  bool routed = false;              // through the Cumulo router (deadline header, refusal contract)
  // A custom endpoint whose verify accepted a tool call and found a window that holds the fixed part
  // (router design section 3.3, lane E2-R8a): its route offers tools; false, its chat row is text mode.
  bool toolsVerified = false;
  std::function<std::string()> key;
  // Lane E2-P-CONN2: the owner's connectors as engine 1's attach builders read them
  // (nimbus/orch/connectors_wire.h, the Code sandbox switch applied) and each one's bearer, read at
  // render time and never stored. Null: no provider-side connector or sandbox rides the request.
  std::function<std::vector<nimbus::orch::ConnectorInfo>()> connectors;
  bool ownersChat = false;   // lane E2-CON1: the chat is the owner's own, so a request may say which of them is left out, and why
  std::function<std::string(const nimbus::orch::ConnectorInfo&)> bearer;
};

// The reasoning effort a head request carries for `model` at `provider` (lane E2-FIX14): the output
// table's head-round value (providers::tableCap, the one table engine 1's head rounds read: medium on a
// Claude family that takes the field, nothing on one that answers 400 to it). The device's binding and
// nimbusd's engine 2 both read it, so the same model gets the same effort from either.
// E2-REP1: a routed slot ("cumulo") reads the row of its route's upstream and bare model (as nimbusd
// does), so a routed head, fall-back or summarizer gets the effort its upstream takes. `kind`: the
// summarizer's requests read the Fold row.
// E2-Z6 G31: `background` (a routine or wake-up fire, no person waiting) reads the table under engine 1's
// BackgroundTurnScope, so a Claude head gets "low" as on engine 1, and an OpenAI reasoning head gets the
// "low" engine 1's openai.cpp sends for a background turn (gpt-5 and later except -chat, o<N>).
inline bool openAiReasons(const std::string& model) {
  if (nimbus::orch::gptGeneration(model) >= 5) return model.find("chat") == std::string::npos;
  return model.size() >= 2 && model[0] == 'o' && model[1] >= '1' && model[1] <= '9';
}
inline std::string headEffortFor(const std::string& provider, const std::string& model,
                                 providers::RoundKind kind = providers::RoundKind::ToolRound, bool background = false) {
  std::string host = provider, bare = model;
  if (provider == "cumulo") {
    const nimbus::orch::RouterRoute r = nimbus::orch::resolveRouterRoute(model);
    host = r.upstream;
    bare = r.model;
  }
  if (!background) return providers::tableCap(host, bare, kind).effort;
  nimbus::orch::BackgroundTurnScope scope;
  const std::string e = providers::tableCap(host, bare, kind).effort;
  return e.empty() && host == "openai" && openAiReasons(bare) ? "low" : e;
}

// A tier-2 payload shown whole, read back by the r item's handle at render time (lane E2-VERB:
// every turn's, until the overflow path stubs it; the payload lives in the bulk file only).
using BulkReadFn = std::function<Status(const std::string& handle, std::string& out)>;
// A visible photo by ref: its bytes for an inline splice, or a provider file id.
struct PhotoBytes {
  const uint8_t* bytes = nullptr;
  size_t len = 0;
  std::string mime;
  std::string fileId;               // Anthropic Files API id when uploaded, else ""
  // E2-PHO1, set by the planner before it asks: the photo's bytes may go inline in this request (an earlier photo
  // within the host's inline budget). False: by its id, or its line, so the host never holds a copy for it. The host's
  // answer (E2-PHO3): true with bytes when its own bound for the turn takes them (TurnPhotoIds), whatever the planner asked.
  bool inlineOk = true;
};
using PhotoFn = std::function<Status(const std::string& ref, PhotoBytes& out)>;
// E2-Z45 item 9: a photo's stored size and type without reading its bytes (the card file's size and its first
// bytes); null or a failure: the planner reads it through PhotoFn. A PhotoFn that fails with Err::Busy is short of
// memory for now (the device's PSRAM): tried again on the next request, never "unreadable".
using PhotoSizeFn = std::function<Status(const std::string& ref, size_t& len, std::string& mime)>;

// The overflow ladder's state for one request (PRD section 2, "Overflow ladder"; tx::nextRung),
// owned by the engine and changed by its climb between two renders of the same request, so a
// wire reads it through RenderInput::ladder. All zero: no rung applied.
struct LadderState {
  uint64_t closedThrough = 0;   // rung 1: render as if the stub pointer were max(stubPointer, this); reports: noteShown
  uint64_t stubThrough = 0;     // rung 2: tx::ShowFacts::ladderStubThrough (open-turn bulk)
  uint64_t omitThrough = 0;     // rung 3: whole turns whose items are all at or below this q are
                                // left out, and omissionLine stands in their place as user text
  std::string omissionLine;     // tx::omissionLine's text (set together with omitThrough)
  // Lane E2-C2 round 3: the connector providers whose stored answers this request shows as stubs (a resumed turn
  // whose head may not get them and that no head of theirs could take: tx::ShowFacts::stubConnectors).
  std::vector<std::string> stubConnectors;
};

// Lane E2-RPT2: how much of a device note's text a request shows: all of it, but of a helper's report at or below rung 1's line
// (`closedThrough`, never the stub pointer: a report stays as it was sent until a request does not fit) its first line alone, which
// the device wrote and which names the helper and the saved file. The line stays for a larger head too, until a summary or a restart.
// One with no saved file is shown whole. The wires' plan and the engine's ladder both ask here, so what is counted is what is sent.
size_t noteShown(const nimbus::orch::tx::Item& note, uint64_t closedThrough);

struct RenderInput {
  const TurnCtx* turn = nullptr;
  const HeadEndpoint* head = nullptr;
  const SystemBlocks* system = nullptr;
  const std::vector<ToolSpec>* tools = nullptr;
  const nimbus::orch::tx::TxArena* items = nullptr;   // the transcript to render
  uint64_t stubPointer = 0;                           // items at or below render as stubs
  bool toolChoiceNone = false;                        // the last round after a guard trip
  uint32_t maxTokens = 0;                             // the output cap for this request
  // A JSON schema the answer's text must follow (the provider's structured output, lane E2-CMP: the
  // summarizer's changes). Null: free text. A wire that has no structured output ignores it.
  const char* answerSchema = nullptr;
  BulkReadFn bulk;                                    // whole bulk results (every turn's, E2-VERB)
  PhotoFn photo;                                      // pixels of the visible photos
  PhotoSizeFn photoSize;                              // E2-Z45: a photo's size without its bytes
  nimbus::orch::tx::BoundTools bound;                 // E2-FIX5: the photo stub names view only when bound
  // Lane E2-P-PHOTO: photo refs a provider refused in this chat (an image refusal); each renders as
  // tx::photoAbsentLine(Refused), never as pixels. Null: none.
  const std::vector<std::string>* refusedPhotos = nullptr;
  bool photosOff = false;   // E2-FIX650 (107): this head refused a request with photos in this turn: none rides in the rest of it
  // E2-PHO1: photos the photo rung sent as their line this turn (a size refusal, a body over its cap): each renders as
  // tx::photoAbsentLine(OverLimit). Null: none.
  const std::vector<std::string>* overLimitPhotos = nullptr;
  // Lane E2-FBK1: the photos in view of the open turn where its stored open names none: its own head took no photos and the
  // backup that answers does. Null: the stored open's.
  const std::vector<std::string>* openPhotos = nullptr;
  const LadderState* ladder = nullptr;                // the overflow ladder (null: no rung)
  // Lane E2-CACHE: the cache points on the stable prefix (the system blocks and the end of the
  // previous turn) carry the provider's 1-hour lifetime; the moving last block keeps 5 minutes.
  // False: every point has the 5-minute lifetime (what the request carried before).
  bool longCache = false;
  // Lane E2-R4a: the head's route (plain/route.h: model, path, auth, version, the table rows), set by the
  // exchange's pre-flight on every render; null: the wire's defaults (a direct Anthropic head as before).
  const Route* route = nullptr;
  uint32_t bodyCap = 0;                               // the body cap this request is held to (0 = not given)
  // Lane E2-CURE: a floor head by its class (tx::HeadBudget::floorHead). A routed head's body cap is its model's own, and the
  // photos beside its conversation stay a floor head's.
  bool floorHead = false;
  // Lane E2-REP5: the pre-flight's late bits (route.h PreflightState::lateDropped): the planner marks a
  // photo it sent as its line for the route's real-byte limit (dropped::kPhotos). Null: not recorded.
  uint16_t* lateDropped = nullptr;
  // E2-Z35 (rulings 137, 138): the host's photo caps, the turn's placements so far (in), and what this render
  // attaches (out; the engine commits it when the request is answered). Null: not kept.
  ViewCapacity viewCap;
  // E2-PHO1: no photo of this request can go by file id (a fall-back head, a route that takes none): the earlier
  // photos in view past the host's inline budget are not read and render as their line.
  bool inlineOnly = false;
  // E2-PHO4: through the Cumulo router the photo hook may answer with the number of a copy kept there; false: a routed
  // request names no file (the route drops an id it is given).
  bool routedIds = false;
  const TurnPhotos* turnPhotos = nullptr;
  PlanPhotos* planPhotos = nullptr;
};

// Why the model stopped. Context (lane E2-R4a): the window filled, so a larger output cap cannot
// help; the exchange climbs one rung instead of the cut retry.
enum class StopReason : uint8_t { EndTurn = 0, ToolUse = 1, MaxTokens = 2, Refusal = 3, Other = 4, Context = 5 };
inline const char* stopSlug(StopReason s) {
  switch (s) {
    case StopReason::EndTurn: return "end";
    case StopReason::ToolUse: return "tool";
    case StopReason::MaxTokens: return "cut";
    case StopReason::Refusal: return "refusal";
    case StopReason::Other: return "other";
    case StopReason::Context: return "context";
  }
  return "other";
}

// The replay tag of a request (lane E2-R4b, router design section 5 item 4): "<dialect slug>/<d or r>/<model>",
// d direct, r routed. The engine stamps it on every k item it writes (the item's `wr`); the planner sends a
// stored k item only to a request with the same tag. A k item stored without one reads as
// replayTag(AnthropicMessages, false, <the model its turn's t item names>).
inline std::string replayTag(Dialect d, bool routed, const std::string& model) {
  return std::string(dialectSlug(d)) + (routed ? "/r/" : "/d/") + model;
}

// One opaque piece of round meta (signed thinking, a reasoning item), kept where it sat
// so a resume renders the same bytes: it came before call `beforeCall` (calls.size() =
// after the last call).
struct MetaPart {
  uint16_t beforeCall = 0;
  std::string bytes;
  uint16_t ranBefore = 0;   // how many of the step's ran calls came before it (lane E2-MCT1)
};

// Lane E2-MCT1: a connector call the provider ran inside this answer. The engine stores it as a call and its result, never
// runs it: it stands apart from ParsedStep::calls. `name` is ranName's; `complete` says nothing here.
struct ParsedStep;
struct RanCall : ToolCall {
  std::string result;       // the connector's words, or its error
  bool ok = true;           // false: the provider says it failed
  bool answered = false;    // a result came (false: the answer was cut while it ran, or `notRun`)
  bool notRun = false;      // no result in an answer that ended whole: the provider had not run it yet
  size_t textBefore = 0;    // the bytes of ParsedStep::text said before it
  uint8_t tail = 0;         // the last bytes of `result` that are the device's line: how much of it was not kept (E2-BIG1)
  uint32_t leftOut = 0;     // ... that many bytes: the stub says it too (E2-SML5)
};
// More of the answer's words. Lane E2-BIG1: where a connector call stood between them and those before, they start on a line of
// their own, or the person reads "...try it again.The two numbers". Text that follows text directly is joined as it came.
void addText(ParsedStep& step, const std::string& more);
// Ends the result with that line; nothing when `leftOut` is 0.
void sayLeftOut(RanCall& c, uint32_t leftOut);
// "<connector>__<tool>" as both providers take a tool name: [A-Za-z0-9_-], at most 64 bytes.
std::string ranName(const std::string& connector, const std::string& tool);

// One response, parsed.
struct ParsedStep {
  std::string text;                 // assistant text (empty when the round only calls)
  std::vector<RanCall> ran;         // the provider's own connector calls, in order
  std::vector<ToolCall> calls;
  std::vector<MetaPart> meta;       // stored as k items, in order
  std::string refusal;              // the provider's refusal text, when it refused
  StopReason stop = StopReason::Other;
  nimbus::orch::TokenUsage usage;
  // Lane E2-P-CONN2: a provider-side connector ran inside this answer (an Anthropic mcp_tool_result,
  // an OpenAI mcp_call): its result is outside content, so the turn is tainted.
  bool outside = false;
};

// Named WireCodec, not Wire: Arduino's global I2C object is called Wire.
// Lane E2-M1 round 3 (finding C): a render or a parse refused by the device's memory (a caught std::bad_alloc)
// answers Err::TooLarge with one of these as its `where`, the same object in every wire (C++17 inline), so the
// exchange reads it by pointer, never by text: the device's memory, not the provider's request or answer.
inline constexpr char kRenderNoMemory[] = "plain::wire.render.memory";
inline constexpr char kParseNoMemory[] = "plain::wire.parse.memory";

class WireCodec {
 public:
  virtual ~WireCodec() = default;
  virtual Dialect dialect() const = 0;
  // Fill `out` (host, path, headers, body, splices) for one request.
  virtual Status render(const RenderInput& in, HttpRequest& out) const = 0;
  // Read one 2xx response body. Refused, `out` holds nothing, or the usage alone of an answer that was read to its end.
  virtual Status parse(const HttpResponse& in, ParsedStep& out) const = 0;
};

// The wire of a dialect. NotImplemented until that dialect's wire is COMPLETE (render and
// parse): the engine only ever gets a wire that can read its own answers.
Status wireFor(Dialect dialect, const WireCodec*& out);
// The render half of a dialect, for the property suites: today every landed render belongs to
// a complete wire (Anthropic: render RB-W1a, parse RB-W1b), so it answers as wireFor does. The
// engine never uses it.
Status renderWireFor(Dialect dialect, const WireCodec*& out);

}  // namespace plain
}  // namespace agent
