#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <new>
#include <type_traits>
#include <vector>

#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/exchange.h"   // ExchangeErr: the class a fail-over is asked for (E2-P-FO)
#include "nimbus/harness/plain/guards.h"
#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/no_answer.h"
#include "nimbus/harness/plain/request.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/harness/plain/wire.h"
#include "nimbus/orch/fallback_rules.h"   // ErrorClass: a held head's fall-back class (E2-PARK1)
#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/digest.h"
#include "nimbus/orch/tx/item.h"

namespace agent {
struct Platform;
struct Channel;
struct HarnessConfig;
class HttpTransport;
}  // namespace agent
namespace nimbus {
namespace orch {
namespace tx {
class TxArena;
class TxFiles;
class TxLog;
struct HeadState;
}  // namespace tx
}  // namespace orch
}  // namespace nimbus

// plain/engine.h - the plain engine (PRD section 1). One turn is the simplest agent loop
// with durability around it:
//
//   store the owner message; open the turn (t item, the stub pointer's move, the system
//   text and tools fixed for the turn)
//   loop: render the stored transcript, post it, read the answer (plain/exchange.h);
//         store what the model said (k, a, c items) before anything runs;
//         no call: that text is the reply;
//         else each call: beforeDispatch, an intent item for an effect tool (it runs only
//         when the intent is stored), one dispatch, its result stored before the next
//         request leaves, afterResult
//   the guards (rounds, wall clock; RB-E1b scales them and adds spend and size): one
//   '[device] limit reached (...)' item and one last round with tool choice none
//   beforeDeliver (the truth seam: at most one hold, one more round), deliver, the d and e
//   items, afterDeliver
//
// Nothing in the loop reads, edits or appends to the model's text: the text it returns is
// the text delivered. A failed exchange ends the turn with the exchange's one plain line; a
// cut answer is delivered with the cut line and its calls are answered "not run".
// Durability: every item goes through TxLog::store before the next request leaves; an item
// the card refused stays in RAM (not stored), the model is told once and the owner once per
// episode; a call stored without a result (the turn stopped while it ran) gets an "outcome
// unknown" result at the next turn open and is never run again.
//
// It runs on the existing single task and TLS slot behind the existing contracts
// (Platform, HttpTransport, Channel) and the seams of plain/hooks.h. runTurn's own frame
// stays at most 512 B: the turn's state lives on the heap (PSRAM under the device's
// PSRAM-first scope). A refused allocation ends the turn with a status, never an abort.
//
// Seam declared by lane RB-B0a; the body (plain_engine.cpp) is written only by lanes
// RB-E1a and RB-E1b.
namespace agent {
namespace providers {
struct PhotoIo;   // nimbus/harness/providers.h
}
namespace plain {

// One registry dispatch, with the caller's Principal (TurnCtx::who).
using ToolDispatchFn = std::function<ToolOutput(const ToolCall& call, const TurnCtx& turn)>;

// An unattended turn's own bounds (plain/unattended.h: a routine's 6 rounds, 90 s soft, 180 s
// hard, 0.05 USD a fire; ruling 84 item 9). Each nonzero field lowers the limit the head scales
// to; zero leaves it. Lane RB-U1a.
struct TurnCeiling {
  uint16_t rounds = 0;
  uint32_t softWallMs = 0;
  uint32_t hardWallMs = 0;
  uint32_t spendMicroUsd = 0;
  // E2-PAR1: the time is the turn's own (a routine's deadline): it replaces the unattended time guard and hard wall
  // instead of lowering them, so a routine's tool rounds run to its deadline as v5.2.1's did and its last round
  // to the hard wall past it (rounds and spend still only lower).
  bool ownTime = false;
};
// The limits after a ceiling: the lower of each pair, and the hard wall the last round runs to.
inline void applyCeiling(const TurnCeiling& c, GuardLimits& limits, uint32_t& hardWallMs) {
  auto lower = [](auto& v, uint32_t cap) {
    if (cap && v > cap) v = static_cast<std::remove_reference_t<decltype(v)>>(cap);
  };
  lower(limits.rounds, c.rounds);
  lower(limits.hardRounds, c.rounds);         // the round guard itself (lane RB-X3's hard rounds)
  lower(limits.maxSpendMicroUsd, c.spendMicroUsd);
  if (c.ownTime) {
    limits.softWallMs = limits.timeLimitMs = c.softWallMs;
    hardWallMs = c.hardWallMs;
    return;
  }
  lower(limits.softWallMs, c.softWallMs);
  lower(limits.timeLimitMs, c.softWallMs);    // the time guard itself (lane RB-X3's time limit)
  lower(hardWallMs, c.hardWallMs);
}

// What the binding gives for one turn, asked at turn open (and, with EngineDeps::stablePrefix, once
// more at the close of a turn that ran calls, to see what the turn itself changed). The engine sets
// facts.turn, facts.digestBlock and facts.recentFiles itself (it owns the digests and the
// recent-files list); the rest is the binding's: the registry (classOf decides effect and
// pure), notes, skills, the time zone, the person's flags.
struct TurnSetup {
  RequestFacts facts;
  HeadEndpoint head;                 // host, key, effort, routed
  const WireCodec* wire = nullptr;   // nullptr: wireFor(turn.dialect)
  PhotoFn photo;                     // pixels of the visible photos (may be empty)
  PhotoSizeFn photoSize;             // E2-Z45: ChatBindingDeps::photoSize
  ViewCapacity viewCap;              // E2-Z35: the host's view capacity (ChatBindingDeps::viewCapacity)
  std::function<void(const std::vector<std::string>&)> photosHeld;   // E2-Z35: ChatBindingDeps::photosHeld
  int storedRounds = 0;              // the stored orchLoopRnds (guardLimitsFor)
  // Lane E2-CCH1: with EngineDeps::stablePrefix, the owner chose the 1-hour cache lifetime (tx::kCacheMinLong). Read
  // once at the turn open; the turn's stable marks ("ttl":"1h") and its frozen prefix's expiry
  // (PrefixNow::lifetimeS) both follow it. False: 5 minutes for both.
  bool longCache = false;
  HeadCost cost;                     // what the spend and size guards scale from (RB-E1b)
  bool qualified = false;            // qualified on engine 2: routing and truth mode only, never the window
  uint16_t dayStartMin = kDayStartDefaultMin;   // the device's day start (TurnCtx::dayStartMin)
  TurnCeiling ceiling;               // an unattended turn's own bounds (RB-U1a); none by default
  // A test rig's smaller request body cap, bytes (lane E2-FIX9: the overflow ladder on a real provider at a
  // small cost); 0: the head's own (tx::HeadBudget::bodyCap). Never larger than the head's.
  uint32_t bodyCapLimit = 0;
  // Lane E2-PARK1: the same photos with no provider file id, for a head the turn moved to (a fall-back never
  // reads the head provider's file ids, so nothing is uploaded there for it); null: `photo` stays.
  PhotoFn photoInline;
};
using TurnSetupFn = std::function<Status(const TurnCtx& turn, TurnSetup& out)>;

// Lane E2-P-FO (router design section 9, "Fail-over"): a round that failed on a class engine 1 switches
// on (transport, server, rate limit, a refused key or credit, a cut, an unreadable answer, a refusal of
// this request by this host; never a request unreadable everywhere, a context refusal or a moderation
// block) runs again on another head, at most kMaxFailovers times a turn (E2-FBK1: the main one and three others, a start
// past a held head counted; none once the turn has waited kServicesWaitMs for heads that gave nothing). The binding names
// the heads in the owner's fallback order (only keyed ones, none parked, paused or over its budget; none at all with
// midTurnFailover off); the engine takes the first whose body budget holds the request it replaces.
inline constexpr uint8_t kMaxFailovers = 3;
inline constexpr uint8_t kMaxRouterMoves = 2;   // the router ladder's own (routerFallback), beside them
// Lane E2-FBK1: does a message bring photos; and those of them that no description stands in for (Part::note: his own pick
// takes none, so he loses nothing by a backup that takes none either).
bool bringsPhotos(const std::vector<nimbus::orch::tx::Part>& parts);
std::vector<std::string> ownPhotos(const std::vector<nimbus::orch::tx::Part>& parts);
struct FailoverAsk {
  std::string provider;            // the head that failed: its slot and model
  std::string model;
  ExchangeErr err = ExchangeErr::None;
  int httpStatus = 0;
  // Lane E2-PARK1: the head is held by the park (a refused key or credit, a pause) before any request: the
  // owner's rules are asked for `heldClass`, engine 1's class for that cause (startPastParkedHead).
  bool held = false;
  nimbus::orch::ErrorClass heldClass = nimbus::orch::ErrorClass::None;
  // E2-Z6 G30: a routed refusal (EngineDeps::routerFallback): the router's reason and message, and the pick
  // the turn started on (the notice names it).
  std::string routerReason, routerMessage, routerPicked;
  bool photos = false;             // E2-FBK1: the turn has photos he sent in it (bringsPhotos): a head that sees them goes first
};
struct FailoverTarget {
  std::string provider;            // its slot: price, spend, park ("openai")
  std::string host;                // TurnCtx::host (HeadSlot::turnHost)
  std::string model;
  Dialect dialect = Dialect::AnthropicMessages;
  HeadEndpoint head;               // with its own key
  HeadCost cost;                   // its rates (a target with no price row is never named)
  bool seesPhotos = false;         // its row takes images: pixels (E2-CFIX1); else each photo's line
  std::string notice;              // E2-Z6 G30: the person's line for this move ("": failoverLine's)
  bool movesPick = false;          // E2-Z6 G30: the router refused the model itself: the stored pick moves
};
using FailoverFn = std::function<void(const FailoverAsk& ask, std::vector<FailoverTarget>& out)>;
// What one head of a switched turn was billed (TurnOutcome::shares), booked to the model that answered.
struct HeadShare {
  std::string provider;
  std::string model;
  uint32_t promptTokens = 0, outputTokens = 0, cacheReadTokens = 0, cacheWriteTokens = 0, cacheWrite1hTokens = 0;
  uint32_t longest = 0;   // its longest request (lane E2-SML5: TokenUsage::maxRequestIn)
  uint16_t requests = 0;
};
// One delivery (plain/deliver.h); unset: deliverTurn over the channel. A test or a host may
// put its own here; it keeps deliverTurn's contract (progress recorded per send, fromPart).
using DeliverFn = std::function<Status(const DeliverInput& in, DeliverOutcome& out)>;

// Where a chat stands under a provider's dollar limit (E2-CFIX3; the device's answers).
struct LimitChat {
  bool notice = false;   // the limits store's freeze notice reaches it (the owner's chat, the web chat)
  bool owner = false;    // the owner's own chat: the owner's words, else the members' neutral line
};
using LimitChatFn = std::function<LimitChat(const std::string& chat)>;
// Lane E2-FIX610: no such answer (the hosted daemon, a rig): every chat there is the owner's, as ChatBinding::ownerChat.
inline LimitChat limitChatOr(const LimitChatFn& f, const std::string& chat) {
  return f ? f(chat) : LimitChat{false, true};
}

struct EngineDeps {
  const Platform* platform = nullptr;        // nowMs, delayMs and nowEpoch are required
  const HarnessConfig* config = nullptr;     // not read: the limits come from TurnSetup
  HttpTransport* transport = nullptr;
  const Channel* channel = nullptr;
  PlainHooks* hooks = nullptr;               // may be null: no seam runs
  nimbus::orch::tx::TxLog* log = nullptr;    // the chat's log (one engine per chat)
  nimbus::orch::tx::TxArena* arena = nullptr;
  nimbus::orch::tx::TxFiles* files = nullptr;   // the same storage, for the digests; null: none
  std::string chatKey;                       // the chat the log and arena belong to
  ToolDispatchFn dispatch;
  TurnSetupFn setup;
  nimbus::orch::tx::RecentFilesBlock::Source recentFiles;   // the live file store; null: no list
  DeliverFn deliver;                         // null: deliverTurn(DeliverDeps{channel, hooks, log})
  // Ruling 91 blockers/F6 (lane RB-H81): boot refuses, with one log line, when no compaction is
  // installed on the idle seam (HookSlot::Compaction): without it the overflow ladder and the
  // full-arena drop would take old turns with no digest. A binding that compacts no chat on
  // purpose (a test of something else, a rig before its compaction lane) says so here, by name.
  const char* noCompaction = nullptr;
  // Progress the engine itself reports (lane RB-X3, ruling 84 items 2 and 3): a soft guard a
  // progressing attended turn passed (ProgressKind::SoftGuard, its slug as detail) and a request
  // about to leave (ProgressKind::ProviderWait). The binding forwards them to its
  // ProgressReporter (RB-E3's status-line class); null: nothing is reported.
  std::function<void(const ProgressEvent& e)> progress;
  // Lane E2-Z72 (P-A): called where the turn's work has advanced: after each tool call (so between two calls of
  // one response and between the last call and the next request) and at the chunk boundaries of the engine's own
  // scan (the recall at open). The device yields the turn task for one tick, so the tasks below it on its core
  // release what they hold (a lower task held the NVS lock the task watchdog's loop waited on). Null: nothing.
  void (*pace)() = nullptr;
  // True when the device has no card fitted at all: an Io from the log's open() then means
  // the chat runs from RAM by design. Null or false: an Io is an outage, the chat is unloaded
  // and reopen() loads it when storage answers (lane E2-STORE).
  std::function<bool()> noCard;
  // True when nothing may be stored for this chat yet (lane E2-FIX2B, finding P3: the history
  // import has not answered Done, tx/migrate.h's contract): boot does not open the log and the
  // chat runs unloaded, as after an Io. Null or false: boot opens the log.
  std::function<bool()> holdUnloaded;
  // Lane E2-CACHE (plain/prefix.h): a person's conversation keeps its system blocks frozen between the
  // listed events (a record beside the transcript, so a chat switch or a restart sends the same bytes)
  // and its stable cache points carry the lifetime TurnSetup::longCache names. False (a routine's own run, the
  // battery by default): the blocks are composed afresh at every turn open and every point has 5 minutes.
  bool stablePrefix = false;
  // E2-Z6 G09 (ruling 90 item 4, ruling 105 item 2): at a person's turn open, one bounded lexical search of
  // this chat's stored conversation older than what the request shows (at or below the summary's thru, and
  // the earlier engine's imported rows) by the message's subject words; at most three lines of at most 320 B
  // with their date and speaker, stored as one device note after the message (the turn's own part, after
  // the cached prefix). No paid call. Off: nothing is searched.
  bool recallAtOpen = false;
  // Lane E2-P-FO: the heads a failed round may move to (FailoverFn). Null: no fail-over.
  FailoverFn failover;
  // Lane E2-FBK1: his services with a key, in his order, and what closes each now: read when nobody answered, for the
  // message that says so. Null: only those the turn met are named.
  ServicesFn services;
  // Lane E2-C2: may a connector answer of `connectorProvider` go to a head of another provider (the owner's switch,
  // read now)? A turn holding such an answer never fails over to another provider without it. Null: never.
  std::function<bool(const std::string& connectorProvider)> connectorShare;
  // E2-Z6 G30 (engine 1's CUM-539 refusal ladder): a routed head ("cumulo") the router refused for the model
  // (Selector) or its upstream (Upstream) asks this for the same slot's next selector (the last good one,
  // else the router default; then the default once more), before the cross-provider failover and whatever
  // midTurnFailover says. Null: none.
  FailoverFn routerFallback;
  // Lane E2-REP1 (review F): the monthly limits inside a turn, as engine 1's wire keeps them. pendingSpend:
  // each answered exchange's usage on its head (slot, model), counted toward the limits at once (the turn's
  // own booking at its end replaces it). paidHeld: asked before each further request of the turn; a line
  // ("" = go on) ends the turn there with that line (StatusLine::PausedSpend), keeping what it already did.
  std::function<void(const std::string& provider, const std::string& model, const nimbus::orch::TokenUsage& u)> pendingSpend;
  std::function<std::string(const std::string& provider)> paidHeld;
  // Lane E2-ASK1: told of each connector call the provider ran inside an answer after this turn had read outside content (the
  // turn's marked entry, or an earlier call's result), by ranName's "<connector>__<tool>"; one the answer was cut on may have
  // run and is told too. The device counts them. Null: nothing.
  void (*ranAfterOutside)(const std::string& name) = nullptr;
  // Lane E2-ASK2: does what this tool of an app (its registry name) answers bring nothing from outside, because only the owner
  // writes in that app? "": nor the list of the connected apps' tools, which is as he approved it. Null: both are from outside.
  bool (*vouched)(const std::string& tool) = nullptr;
  // E2-CFIX3: where this chat stands under a dollar limit (plain/head_gate.h limitTurnLine). Null: limitChatOr.
  LimitChatFn limitChat;
  // Lane E2-PARK1: may the engine ask `provider`'s account now (one small request after a refusal no status,
  // type or code explains)? The binding's bound: once per provider per ten minutes. Null: never asked, the
  // classifier's verdict stands as before.
  std::function<bool(const std::string& provider)> accountCheckDue;
};

// `t` as a new one, its memory given back, in its own place: no second one on the stack under a turn (E2-PHO2).
template <class T>
void renew(T& t) {
  t.~T();
  new (&t) T();   // noexcept: TurnInput's and TurnOutcome's own
}

// What a turn starts from. A person's message (Owner, Console) is stored as a u item before
// any model call; a Routine or Notice text as one device note of its class, and each of a report turn's results as one; a
// Resume carries no text (the message is already stored).
struct TurnInput {
  TurnInput() noexcept;          // out of line (plain_engine.cpp): the image holds it once
  TurnCtx ctx;                   // turn 0: the next turn number
  std::string text;
  std::vector<nimbus::orch::tx::Part> parts;
  std::vector<uint64_t> src;     // Telegram update ids folded into the message
  std::string ch = "tg";         // u.ch: the channel slug
  int16_t tzMinutes = 0;         // local offset from UTC: the message stamp and stub times
  uint64_t m = 0;                // u.m: the day-stream row the message mirrors
  // Lane E2-FIX10: the file-store paths the device itself stored for this very message (a
  // Telegram photo, an album's photos, a document, a long paste kept in the inbox), only those
  // whose store succeeded. At the open they count as the turn's own change to the recent-files
  // list (plain/prefix.h): the conversation holds the message that carries them.
  std::vector<std::string> stored;
  // Lane E2-RPT2: a report turn's notes, one for each result, each stored as its own agent note ("": that one is not stored
  // here). untold: the oldest note that the conversation holds already and this turn is to tell (0: none): every request of the turn
  // holds it and what stands behind it whole, or none goes out (review W7).
  std::vector<std::string> reports;
  uint64_t untold = 0;
  // Lane E2-PARK1: the head is held (startPast.held): the turn starts on the first fall-back the binding's
  // order names and sends nothing to the head. startLine: the person's line on the stand-in's reply ("":
  // none, the episode was told), startStored its form with no provider words; startKept: startLine without the
  // service's own words when it quotes them ("": it does not; E2-FIX610).
  FailoverAsk startPast;
  std::string startLine, startStored, startKept;
  // Review R11: the chat is not the owner's: a switch line carries no provider reason and no money words, only
  // the model that answered ("This answer came from <model>.").
  bool neutralSwitch = false;
  // The third read of the copy pass: the chat is not the owner's: a refusal's line carries no service words and no
  // owner-only step (exchangeLine's member forms); the stored form is unchanged.
  bool memberLines = false;
  // E2-OWN1 (B2c): device facts that arrived for this chat since its last turn (a download's outcome,
  // plain/fetch_notes.h), stored at the open as Notice device notes after the message; never a turn of their own.
  std::vector<std::string> notes;
  // E2-NTC1: the day-stream notice row each of `notes` mirrors (shorter or empty: 0, none); stored as the note's h.m,
  // so the log counts the row delivered once storage holds the note (tx::TxLog::delivered).
  std::vector<uint64_t> noteRows;
};

// Lane E2-DRM1 (RAM only): the turn's first request when it went out once and clean on stable marks
// (cleanFirstRequest): its cache read plus write and the read part in tokens, and whether its stable marks kept 1 hour.
// prefix 0: no such request.
struct FirstRequest {
  uint32_t prefix = 0, read = 0;
  bool hour = false;
};

inline constexpr char kCausePaused[] = "paused";   // TurnEndFacts::cause: a limit of the owner's stopped the turn (paidHeld)
inline constexpr char kCauseReply[] = "reply";     // ... the model ended it itself, with its answer or with a blank one

struct TurnOutcome {
  TurnOutcome() noexcept;        // out of line, as TurnInput's
  bool delivered = false;        // the model's text went out
  std::string text;              // what was delivered (the model's text, unchanged)
  uint16_t rounds = 0;           // requests that returned an answer
  uint16_t toolCalls = 0;        // calls dispatched
  uint16_t headRequests = 0;
  LostTokens lost;               // E2-UNA2: of end's prompt and output tokens
  GuardTrip trip = GuardTrip::None;
  StatusLine status = StatusLine::None;   // the one harness-written line, when one went out
  std::string statusText;
  // statusText as it may be stored or reach a model (the chat's history row): without a provider's own
  // reason, which rides only in the line the person gets (E2-FIX11). Equal to statusText otherwise.
  std::string statusStored;
  bool parkHost = false;         // the head's key or credit was refused: the binding parks it
  bool parkUntold = false;       // E2-COPYA: it failed over and the fallback failed too: the head's line never went out
  int parkStatus = 0;            // that refusal's HTTP status and its body (first 4 KB): the shared park reads
  std::string parkText;          // its kind from them (lane E2-FIX14); never stored, never shown
  bool parkBilling = false;      // the engine's classifier read it as billing (E2-CFIX1): parked as no credit
  bool parkModel = false;        // E2-PARK1: the account check was refused too: this head model's requests (chat seam)
  bool modelUnusable = false;    // the provider does not know the head model (E2-R8a: the device marks it)
  std::string unusableProvider, unusableModel;   // review R2: the head that did not know it (a stand-in's own)
  bool failOver = false;         // routed: the router said fail over to the next target
  // Lane E2-M1: a request of the turn failed for the device's own memory (ExchangeResult::localMemory): no
  // provider answered or refused, so a parked head's re-check stays unanswered (the probe is given back).
  bool localMemory = false;
  // Lane E2-P-FO: rounds moved to another head (at most kMaxFailovers), and then what each head was
  // billed, in order (empty with no switch: the whole turn is the head's). parkHost is the first head's.
  uint8_t switches = 0;
  std::vector<HeadShare> shares;
  // E2-Z6 G30: the router's refusal ladder answered this turn on routerUsed instead of routerPicked; with
  // routerMovesPick the router refused the model itself, so the stored pick moves (settleFallback's rule).
  std::string routerPicked, routerUsed;
  bool routerMovesPick = false;
  // Lane E2-REP1: a fallback head that refused its key or credit, for the binding to park as it parks the
  // head (its slot, its key's fingerprint, the refusal's status and body; never stored, never shown).
  struct FallbackRefusal {
    std::string provider;
    uint32_t keyFp = 0;
    int status = 0;
    std::string text;
    bool billing = false;   // as parkBilling (E2-CFIX1)
    bool model = false;     // as parkModel (E2-PARK1)
  };
  std::vector<FallbackRefusal> fallbackRefusals;
  // Effects the turn's tools asked for after the turn (a stored, successful result each): the
  // binding runs them in Deferred order once runTurn returns, the reply and the turn's items
  // already stored. The mask survives a refused allocation; an argument may not.
  DeferredEffects deferred;
  nimbus::orch::tx::TurnEndFacts end;
  FirstRequest first;            // E2-DRM1: the daily check's record (last: no other field's offset moves)
  // Lane E2-BIG1: the whole prompt of the longest request the turn's last head was paid for, a refused and a lost one (E2-SML5)
  // and what connectors gave inside it counted too: no size of the conversation. It only tells the ledger that one was long.
  uint32_t paidPrompt = 0;
  uint32_t reportsRefused = 0;   // lane E2-RPT2: bit i: the conversation could not keep TurnInput::reports[i]
};

// What the host answers for a report turn (lane E2-UNA2), whatever the turn's own code was, for only these four mean something to
// deliverReports:
//   ok        told: some of a reply went out, or the outbound screen withheld it (`withheld`: done with, never tried again), or it was
//             told before and no turn ran (no cause);
//   Busy      nothing was stored, or a limit of the owner's stopped it (review Z1): the result stays waiting. It is told when a turn
//             may run again, or goes out as it is after the minute (JobEngine::deliverOwnerFallback);
//   NotFound  the model ended it without a word (list item 81): the result goes out as it is, now, but not a routine's helper's,
//             where silence can be the answer;
//   Untold    it ended without a word for any other cause: the rounds used up, a failed provider, an answer too long for the device
//             (lane E2-BIG1), a limit of its own, the device's memory (review U2, U7, U8); or it has an answer of which nothing went
//             out, whatever the turn's code (lane E2-RPT2, review R6, W2). The result goes out as it is, a routine's helper's too. Had
//             the turn's end not been stored, the next start would send that answer: not once the result is told (ResumeDeps::toldElsewhere).
inline Status reportTurnEnd(const Status& st, const TurnOutcome& out, bool withheld) {
  using nimbus::orch::tx::Err;
  if (st.err == Err::Busy) return st;
  const bool paused = st.ok() && out.end.cause == kCausePaused, words = !out.text.empty();
  const bool done = words ? withheld : st.ok() && out.end.cause.empty();
  if (out.delivered || (!paused && done)) return Status::success();
  const Err why = paused ? Err::Busy : st.ok() && !words && out.end.cause == kCauseReply ? Err::NotFound : Err::Untold;
  return Status::fail(why, "plain::reportTurnEnd");
}

// Lane E2-CFIX1: the model that answered the turn: the last head's share after a switch, else `head`
// (the turn's log line names it, as the usage rows do).
inline std::string answeringModel(const TurnOutcome& out, const std::string& head) {
  return out.switches && !out.shares.empty() ? out.shares.back().model : head;
}

// Lane E2-P-SURF: the last closed turn, kept for the turn inspector. Not the request (that is a
// reference, plain/deliver.h): the system blocks, the tools and the facts a render needs, so
// PlainEngine::rebuildLast renders the request again from the stored items. RAM only; the head's key
// is never copied into it.
struct LastTurn {
  TurnCtx ctx;                    // `who` is null
  SystemBlocks system;
  std::vector<ToolSpec> tools;
  HeadEndpoint head;              // key empty
  const WireCodec* wire = nullptr;
  nimbus::orch::tx::TurnEndFacts end;
  uint64_t endQ = 0;              // the e item's q
  nimbus::orch::tx::BoundTools bound;
  PhotoFn photo;
  bool longCache = false;
  std::vector<std::string> refusedPhotos;
};

// Whether a turn's stable cache points carry the 1-hour lifetime (RenderInput::longCache): a person's
// chat (stablePrefix) whose owner chose 1 hour (TurnSetup::longCache, lane E2-CCH1). The one place it is
// decided: the turn latches it at its open, and the binding prices a cold request's writes by it (E2-PRC1).
inline bool longCacheMarks(bool stablePrefix, bool ownerLong) { return stablePrefix && ownerLong; }
inline bool longCacheMarks(const EngineDeps& d, bool ownerLong) { return longCacheMarks(d.stablePrefix, ownerLong); }

// Lane E2-DRM1: whether an exchange is a turn's first request sent once and clean on stable marks, so its cache read
// and write are the turn's cached prefix (tx::TurnEndFacts::firstPrefix): the first exchange of the turn (no head
// request before it, no head switched), one request (no resend), no ladder rung, no photo or file reference left out
// (the other dropped bits change parameters, not the cached prefix), no fail-over, no error, a person chat's stable
// marks.
bool cleanFirstRequest(const ExchangeResult& ex, uint16_t requestsBefore, uint8_t switches, bool stablePrefix);

class PlainEngine {
 public:
  explicit PlainEngine(const EngineDeps& deps);
  ~PlainEngine();
  PlainEngine(const PlainEngine&) = delete;
  PlainEngine& operator=(const PlainEngine&) = delete;

  // One whole turn, from the owner item to the e item. InvalidArgument for missing deps or
  // a turn before boot; not ok when composition, the wire or the arena refused (the turn is
  // closed with an e item naming the cause where storage allows).
  Status runTurn(const TurnInput& in, TurnOutcome& out);
  // One unit of idle work through the idleStep seam.
  Status idle(const IdleCtx& ctx, IdleOutcome& out);
  // E2-PHO3, between turns, after the reply went out (the host calls it, never while a message waits): a photo of the last
  // turn still wants its copy at the provider and one may be made now (the clock was set at a turn's open, its home is not waiting after a failure);
  // the step uploads one and writes its id into head.json (true: a copy was made). A new binding of the chat (/clear, another
  // chat, a restart) wants none until its next turn.
  bool photoCopyDue() const;
  bool photoCopyStep(const providers::PhotoIo& io);
  // No copy is wanted any more, until the chat's next turn: it lost its access, a /clear that keeps the binding ended the
  // conversation, or the owner picked another provider. (The host's call; another key ends the list by itself.)
  void dropWantedCopies();
  // Lane E2-BFIX1: the items storage refused, written now in order (tx::TxLog::flushHeld); a
  // refusal leaves them held. heldItems(): how many are held in RAM only.
  Status flushHeld();
  uint32_t heldItems() const;
  // Once at boot: open the log (Io: run from RAM), fill the arena after thru, load the
  // digests, then the bootResume seam.
  Status boot(const BootCtx& ctx);
  // The stored conversation could not be loaded at boot (open() answered Io and a card is
  // fitted, EngineDeps::noCard): the chat runs from RAM and nothing is written to the log
  // (lane E2-STORE, finding S5).
  bool unloaded() const;
  // longCacheMarks(deps, ownerLong) for this engine: what its next turn's marks carry.
  bool longCacheMarks(bool ownerLong) const;
  // While unloaded, before a turn: open the log again, append every item held in RAM after
  // the stored conversation (in order, renumbered past it, each once), then refill the arena
  // from the log. Not ok: still unloaded, nothing held in RAM given up (the next call resumes
  // after the items already appended). Success and no change when the chat is loaded.
  Status reopen();
  // Lane E2-FIX3 (finding R1): reopen() into another transcript (`log`, under `chatKey`): the RAM
  // items are stored there, in order, each once, and nothing is written to this chat's own log.
  // /clear on a chat held by a history import that cannot finish. After success the engine is
  // done (its log is not `log`): the caller boots a binding on `chatKey`. Not ok: still unloaded,
  // the next call into the same log resumes after the items already stored there.
  Status reopenAs(nimbus::orch::tx::TxLog& log, const std::string& chatKey);

  // Lane E2-P-SURF: the last closed turn since boot (null: none yet), and request `exchange` of it
  // rendered again from the stored items (plain::rebuildRequest: byte for byte, or a status that says why
  // not: NotFound when compaction took items of the range, Torn when a photo's pixels are gone).
  // `alloc` and `release` give the range's own block (PSRAM on the device; empty: malloc). Read and call
  // only where the engine runs its turns: the web side asks the turn task (src/net/web_engine2.cpp).
  const LastTurn* lastTurn() const;
  Status rebuildLast(size_t exchange, HttpRequest& out, nimbus::orch::tx::ArenaAllocFn alloc = nullptr,
                     nimbus::orch::tx::ArenaFreeFn release = nullptr) const;

  const EngineDeps& deps() const { return deps_; }
  // The chat's head state, shared with the compaction driver (RB-C2), which moves thru and
  // nextQ and writes it; the engine writes it at every turn close and takes its next q from
  // max(its own, head.nextQ, the arena's last q + 1) before each turn. Null before boot.
  nimbus::orch::tx::HeadState* head();
  // The digests in force (RB-C2 replaces them after a compaction; the next turn shows them).
  std::vector<nimbus::orch::tx::DigestEntry>* digests();
  // The newest q the restart fill gave up (stored, not resident; 0: none): the compaction
  // driver's CompactDeps::omittedThru.
  uint64_t omittedThru() const;
  // Lane E2-CURG: the number of this conversation's newest turn, resident or not (0: none yet): what the device keeps
  // between two turns (plain::appendNote) belongs to it, whatever was stored last.
  uint32_t newestTurn() const;
  // ... and a note it kept there has `turn`. Before the first message notes are a turn of their own and the message begins the
  // next, as after a restart: with their number it could not leave them out of its request and was refused.
  void noteKept(uint32_t turn);

  struct ChatState;   // the chat between turns (plain_engine.cpp)

 private:
  EngineDeps deps_;
  std::unique_ptr<ChatState> chat_;
};

}  // namespace plain
}  // namespace agent
