#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/status.h"

// plain/turn.h - the types every part of the plain engine (namespace agent::plain)
// shares: the turn's context, the wire dialect, tool calls and results. It includes
// nothing from the old engine, so engine-2 code never drags engine-1 headers in.
//
// Seam declared by lane RB-B0a.
namespace nimbus {
namespace orch {
struct Principal;   // tool_registry.h: who is calling (the per-person data boundary)
namespace tx { class TxArena; class TxLog; }   // arena.h, log.h
}  // namespace orch
}  // namespace nimbus

namespace agent {
namespace plain {

using Status = nimbus::orch::tx::Status;
using Err = nimbus::orch::tx::Err;

// What started a turn. Slugs are stored on the t item: frozen.
enum class Trigger : uint8_t {
  Owner = 0,        // a person's chat message
  Console = 1,      // the serial or test console
  Routine = 2,      // a routine fire (its own transcript routine:<id>)
  AgentResult = 3,  // a sub-agent report arrived
  Notice = 4,       // a device notice with no model call (update notice, reminder)
  Resume = 5,       // the one automatic resume after a crash
};
inline const char* triggerSlug(Trigger t) {
  switch (t) {
    case Trigger::Owner: return "owner";
    case Trigger::Console: return "console";
    case Trigger::Routine: return "routine";
    case Trigger::AgentResult: return "agent";
    case Trigger::Notice: return "notice";
    case Trigger::Resume: return "resume";
  }
  return "owner";
}
// A turn a person is waiting on (progress signals, the late-message join). The one
// automatic resume answers an owner message, so it counts.
inline bool personTrigger(Trigger t) { return t == Trigger::Owner || t == Trigger::Console || t == Trigger::Resume; }

// The request shape a head speaks (PRD section 1, "Request on each wire").
enum class Dialect : uint8_t {
  AnthropicMessages = 0,   // plain_wire_anthropic.cpp
  OpenAIResponses = 1,     // plain_wire_openai.cpp
  ChatCompletions = 2,     // plain_wire_chat.cpp: Mistral, Z.ai, OpenAI-compatible, routed
  Flat = 3,                // plain_wire_flat.cpp: custom endpoints, with tools or text mode
};
inline constexpr Dialect kAllDialects[] = {Dialect::AnthropicMessages, Dialect::OpenAIResponses,
                                           Dialect::ChatCompletions, Dialect::Flat};
inline const char* dialectSlug(Dialect d) {
  switch (d) {
    case Dialect::AnthropicMessages: return "anthropic";
    case Dialect::OpenAIResponses: return "responses";
    case Dialect::ChatCompletions: return "chat";
    case Dialect::Flat: return "flat";
  }
  return "chat";
}

// The complete list of harness-written messages (PRD section 8.9). Slugs are the
// exemption names of the delivered-bytes test: frozen. Append only.
enum class StatusLine : uint8_t {
  None = 0,
  UpdateNotice = 1,
  VoiceHeard = 2,
  LimitReached = 3,
  CutAnswer = 4,
  ProviderError = 5,
  CrashNotice = 6,
  PausedSpend = 7,
  FailedWrite = 8,
  SummarizerTrouble = 9,
  StorageState = 10,
  Stopped = 11,
  ModerationBlock = 12,
  NothingSaved = 13,   // E2-Z36: the truth check's line on a flagged reply that no failed write explains
};
inline constexpr StatusLine kAllStatusLines[] = {
    StatusLine::UpdateNotice,  StatusLine::VoiceHeard,   StatusLine::LimitReached,      StatusLine::CutAnswer,
    StatusLine::ProviderError, StatusLine::CrashNotice,  StatusLine::PausedSpend,       StatusLine::FailedWrite,
    StatusLine::SummarizerTrouble, StatusLine::StorageState, StatusLine::Stopped,       StatusLine::ModerationBlock,
    StatusLine::NothingSaved,
};
inline const char* statusLineSlug(StatusLine s) {
  switch (s) {
    case StatusLine::None: return "none";
    case StatusLine::UpdateNotice: return "update-notice";
    case StatusLine::VoiceHeard: return "voice-heard";
    case StatusLine::LimitReached: return "limit-reached";
    case StatusLine::CutAnswer: return "cut-answer";
    case StatusLine::ProviderError: return "provider-error";
    case StatusLine::CrashNotice: return "crash-notice";
    case StatusLine::PausedSpend: return "paused-spend";
    case StatusLine::FailedWrite: return "failed-write";
    case StatusLine::SummarizerTrouble: return "summarizer-trouble";
    case StatusLine::StorageState: return "storage-state";
    case StatusLine::Stopped: return "stopped";
    case StatusLine::ModerationBlock: return "moderation-block";
    case StatusLine::NothingSaved: return "nothing-saved";
  }
  return "none";
}

// One tool call as the model made it, and what the model is shown back.
struct ToolCall {
  std::string id;        // the provider's call id
  std::string name;      // the tool name as advertised (read_file, edit_file, ...)
  std::string argsJson;  // the raw JSON arguments object ("{}" if none)
  bool complete = true;  // false: cut or not valid JSON; never dispatched
};
// An effect a tool asks to run only after the turn is closed (PRD section 1 step 6): the reply
// is delivered and the d and e items are stored first. The binding runs them in this order.
// Ask (lane E2-Z5 G42): a send with ask true; the binding raises the needs-you state after the turn.
enum class Deferred : uint8_t { None = 0, HeadSwitch = 1, Install = 2, Restart = 3, Ask = 4 };
inline constexpr size_t kDeferredKinds = 5;
struct DeferredEffects {
  uint8_t mask = 0;                       // bit (1 << kind) for each effect to run
  std::string arg[kDeferredKinds];        // its argument (the head to switch to, the image), by kind
  bool has(Deferred d) const { return (mask >> static_cast<uint8_t>(d)) & 1u; }
};
// How a registry tool asks for one (lane E2-P-TOOLS): its ToolResult::code is "deferred:<kind>" or
// "deferred:<kind>:<arg>"; the binding's dispatch reads it into ToolOutput::deferred. A code of any
// other shape (stored, queued, ...) asks for nothing.
inline std::string deferredCode(Deferred d, const std::string& arg = std::string()) {
  return "deferred:" + std::to_string(static_cast<unsigned>(d)) + (arg.empty() ? std::string() : ":" + arg);
}
inline bool deferredFromCode(const std::string& code, Deferred& d, std::string& arg) {
  static const char kLead[] = "deferred:";
  const size_t lead = sizeof(kLead) - 1;
  if (code.size() <= lead || code.compare(0, lead, kLead) != 0) return false;
  const char k = code[lead];
  if (k < '1' || k >= static_cast<char>('0' + kDeferredKinds)) return false;
  if (code.size() > lead + 1 && code[lead + 1] != ':') return false;
  d = static_cast<Deferred>(k - '0');
  arg = code.size() > lead + 2 ? code.substr(lead + 2) : std::string();
  return true;
}

struct ToolOutput {
  std::string id;        // echoes ToolCall::id
  std::string name;
  std::string text;      // what the model sees
  bool isError = false;
  bool outside = false;  // outside content (web, fetch, connectors): taints the turn
  bool account = false;  // it states the owner's account (a key, a credit, a limit): orch::kToolCodeAccount
  bool unsure = false;   // it may have gone through all the same (orch::ToolResult::unsure; a hosted instance's kept call reads it)
  bool told = false;     // a failure the device told the person of itself: no note repeats it (kToolCodeAccountTold)
  std::string others;    // what a chat that is not his gets instead (account set; "": tool unavailable)
  // Lane E2-C2: the provider whose connector answered (connector_call): the turn's request may then go only to
  // that provider's head, or to another's with the owner's consent (a fall-back included). "" for every other tool.
  std::string connector;
  Deferred deferred = Deferred::None;   // run after the turn is closed (a restart, an install, a head switch)
  std::string deferredArg;
};

// One advertised tool (name, description at most 240 B, JSON schema).
struct ToolSpec {
  std::string name;
  std::string description;
  std::string schemaJson;
};

// The device's day start in minutes after local midnight (RB-REC5): the running day before it
// belongs to the day before. The default is 04:00; hosts fill the device setting.
inline constexpr uint16_t kDayStartDefaultMin = 240;       // 04:00

// The turn every seam is told about. Borrowed by the hooks for the length of one call.
// E2-Z35 (rulings 137 item 2, 138 item 2): the host's own photo caps, given by the binding: how many earlier-turn
// photos stay in view and their stored bytes, how many viewed photos one request carries and their stored bytes.
// The route's limits (the provider row, the body cap, the routed real-byte limit) bound the whole request on top.
struct ViewCapacity {
  uint16_t inView = 4;              // tx::kInlinePhotosInViewMax (the device)
  uint32_t inViewBytes = 600000;    // tx::kInlinePhotoBytesInViewMax
  uint16_t count = 4;               // viewed photos a request carries
  uint32_t bytes = 600000;          // their stored bytes
  // E2-Z68 (ruling 147 item 2; round two): on a direct head that is not a floor head, the views of one request may
  // carry the LARGER of the count and bytes above and the arrival turn's own limits less what is in view
  // (arrivalCount photos; min(arrivalBytes less the bytes in view, viewsBytesMax) stored bytes, viewsBytesMax being
  // the device's PSRAM bound). 0 for arrivalBytes: the count and bytes above on every head.
  uint16_t arrivalCount = 0;
  uint32_t arrivalBytes = 0;
  uint32_t viewsBytesMax = 0;
  // E2-PHO1: earlierCount > 0 gives the earlier photos their own budget beside the arrival turn's (which never
  // take its room): earlierCount / earlierBytes inline (the owner's photo budget; the oldest leave it the turn after an
  // album), fileRefCount on a head that names photos by provider file id (a direct Anthropic or OpenAI
  // key), fileRefWarmCount the most the set may hold while the cache is warm (nothing leaves until a
  // cold open), routedBytes for the earlier ones on a routed head (so the router's real-byte limit never sheds one).
  // 0: the caps above count the arrivals too (the hosted daemon's rule).
  uint16_t earlierCount = 0;
  uint32_t earlierBytes = 0;
  uint16_t fileRefCount = 0;
  uint16_t fileRefWarmCount = 0;
  uint32_t routedBytes = 0;
  // E2-PHO4: the host keeps photo copies through the Cumulo router too (the device). A routed head's photos in view stay the
  // ones above either way: a copy changes how a photo travels, not how many are shown. false: bytes (the hosted daemon).
  bool routedIds = false;
};

// E2-Z35 (ruling 138 item 3): a turn's view placements, in the engine's turn state, counted from ANSWERED requests:
// a placement is a viewed photo gaining a place in an answered request. At most kPlacementsPerPhoto a photo and
// kPlacementsPerTurn a turn; after the first refusal the places freeze for the rest of the turn.
inline constexpr uint8_t kPlacementsPerPhoto = 2;
inline constexpr uint16_t kPlacementsPerTurn = 20;   // 2 x orch::kTurnImageMax
struct TurnPhotos {
  std::vector<std::pair<std::string, uint8_t>> placements;   // per photo ref
  uint16_t total = 0;
  bool frozen = false;
  std::vector<std::string> placedLast;     // view refs that held a place in the last answered request
  std::vector<std::string> attachedLast;   // every photo the last answered request carried
  std::vector<std::string> everPlaced;     // view refs that held a place in an answered request of this turn
  std::vector<std::string> everSent;       // every photo an answered request of this turn carried
  uint16_t viewPlaces = 0;                 // the view places of the last plan (its route, its photos in view)
  // Lane E2-MDL1: what the last answered request sent before the answer (PlanPhotos::forms), and whether the turn's
  // signed thinking stays out from here on (something before it changed, or a plain 400 on a request that carried it).
  uint32_t formCount = 0, formHash = 0;
  bool thinkingOff = false;
  // Lane E2-CON1 (connector_watch.h): the turn's first request, the only one that tries a connector left out before; a later
  // one; a connector was left out of the resend and its verdict is open; refused without them too: no more on their account.
  enum class Connectors : uint8_t { First, Later, Open, Checked } connectors = Connectors::First;
  // E2-Z64 round three: what the host said of a photo's size this turn (a seen line's way back reads it once a turn).
  struct SizeSeen {
    std::string ref;
    Err err = Err::None;
    size_t len = 0;
    std::string mime;
  };
  mutable std::vector<SizeSeen> sizes;
  uint8_t placementsOf(const std::string& ref) const {
    for (const auto& p : placements)
      if (p.first == ref) return p.second;
    return 0;
  }
};
// What one render of the planner attached (the engine commits the last render of an answered request).
struct PlanPhotos {
  std::vector<std::string> attached;     // every photo the request carries
  std::vector<std::string> viewPlaced;   // of them, the view results' photos
  uint16_t viewPlaces = 0;
  std::vector<std::string> never;        // the views no place on this route can take (state d)
  std::vector<std::string> fileIds;      // E2-PHO1: the provider file ids the request names
  uint32_t sentBytes = 0;                // E2-PHO1: the stored bytes of the photos it carries inline
  // Lane E2-MDL1: the blocks the request sends, the thinking not counted, and a hash of what each one holds as the
  // provider reads it (a photo by its file id, its bytes or its line); whether bound thinking rides it, and whether it
  // was left out because a block the last answered request sent holds something else now (or may: a resumed turn).
  uint32_t formCount = 0, formHash = 0;
  bool thinking = false, formsChanged = false;
  bool connectors = false;               // lane E2-CON1: whether it carries one of the owner's (connector_watch.h)
};

struct TurnCtx {
  std::string chatKey;          // the transcript key (/mem/tx/<chatKey>)
  std::string chatId;           // the routing chat
  uint32_t turn = 0;
  Trigger trigger = Trigger::Owner;
  std::string host;             // the head answering this turn
  std::string model;
  Dialect dialect = Dialect::AnthropicMessages;
  nimbus::orch::tx::Profile profile = nimbus::orch::tx::kDefaultProfile;   // full (ruling 83)
  uint8_t attempt = 0;
  uint16_t roundNo = 0;         // the round about to run or just run
  uint64_t startedAt = 0;       // epoch seconds; 0 = clock not set
  uint32_t startedMs = 0;       // monotonic
  bool tainted = false;         // the request carries an outside result whole
  bool closed = false;          // lane E2-CCH2: nobody wrote it and the unattended policy closes changes to it (ChatMessage::closed)
  // Lane E2-P-PHOTO: the head takes no image input (plain::seesPhotos, the binding's call): no
  // photo is shown as pixels; each renders as its line with the description stored at arrival.
  bool photosBlind = false;
  bool outsideBefore = false;   // lane E2-ASK1: outside content was read before the call now run was written, its answer's others not counted
  const char* outsideBy = nullptr;   // lane E2-ASK2, for the owner's card: the first tool of this turn that brought some (null: it came with the turn)
  const nimbus::orch::tx::TxArena* shown = nullptr;   // ... and the conversation, while the engine runs the turn
  nimbus::orch::tx::TxLog* kept = nullptr;            // ... with the files its long and outside results are in (lane E2-SIGN1)
  uint16_t dayStartMin = kDayStartDefaultMin;   // every message stamp's running-day clause
  const nimbus::orch::Principal* who = nullptr;
};

}  // namespace plain
}  // namespace agent
