#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/engine.h"
#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/unattended_policy.h"

namespace nimbus {
namespace orch {
class ToolRegistry;
namespace tx {
class TxFiles;
}  // namespace tx
}  // namespace orch
}  // namespace nimbus

// plain/unattended.h - isolated routine runs and held delivery (PRD section 6, lane RB-U1a).
//
// A routine fire runs on its own engine and its own transcript, `routine-<id>`: the system core,
// the person's notes, the routine's last outputs (its state, its only continuity) and its stored
// instruction stamped with the fire time. Zero bytes of the owner's chat reach its request: it is
// another log, another arena, no recent-files list, no digests, no recall. Each fire starts from
// its state alone (the earlier fires stay stored on the card, out of the request). Its tools are
// the ones its definition names (none named: every tool of the device, as engine 1, lane E2-Z5
// G06) that RB-Q2a's policy row for its class grants (nimbus::orch::unattendedMayList): the one
// policy table, bound here, never
// copied; every call is checked again with its arguments (nimbus::orch::unattendedRefusal) in
// HookSlot::Policy, so a write reaches only a path the definition lists. Its limits are its own
// (TurnSetup::ceiling, routineCeiling: the owner's rounds and loop deadline, never under 6 rounds
// and 180 s, and 0.25 USD a fire; the tool rounds run to the deadline, then one last round with no
// tools of at most 90 s) and a routine that reaches one ends honestly: what reaches the owner says it
// stopped at that limit, naming it (rounds, time or spend).
//
// Delivery is held delivery: the routine's reply is first stored as a note (the outbox, with
// HeldFile persistence), then sent to the owner's chat through the owner's delivery and appended
// WHOLE to the owner's transcript as one device note "[routine <name> <stamp>] <text>" (owner
// ruling 81: isolation bounds what the routine's request sees, never what the owner's later
// requests carry). During quiet hours the note is held with an expiry (12 h, or the routine's own)
// and sent as stored when they end, by the idle step (HookSlot::Routines), dropped when it expired
// or was already delivered; there is no second model turn. Status lines of the routine's own
// engine (a provider error, storage) are reported to the binding, not sent to the owner.
//
// Seam declared by lane RB-B0a; the body (plain_unattended.cpp) is lane RB-U1a's.
namespace agent {
namespace plain {

// A routine's own limits (PRD section 6; ruling 84 item 9). Lane E2-PAR1 (parity audit automation-routine-limits,
// the coordinator's rulings of 15 Dec 2026): a fire runs under the owner's rounds setting (orchLoopRnds, default 8,
// 1 to 32) and loop deadline (orchLoopDlS, default 600 s, 30 to 3600 s), with PRD section 6's 6 rounds and 180 s as
// the floor. Its tool rounds run to max(the deadline, 180 s), as v5.2.1's loop ran them; the last round, with no
// tools, may run at most kRoutineLastRoundMs (PRD section 6's own gap between its 90 s guard and its 180 s wall) past
// it, as v5.2.1's final round could (review par2-1). The money cap a fire is a runaway stop, not a budget, and new
// on engine 2 (v5.2.1 had none): 0.25 USD.
inline constexpr uint8_t kRoutineRounds = 6;          // the floor
inline constexpr uint32_t kRoutineHardMs = 180000;    // the floor of the deadline
inline constexpr uint32_t kRoutineLastRoundMs = 90000;   // the last round's own time past the deadline
inline constexpr int kRoutineDefaultRounds = 8;       // orchLoopRnds unset (v5.2.1's default)
inline constexpr uint32_t kRoutineDefaultDeadlineS = 600;   // orchLoopDlS unset (v5.2.1's default)
inline constexpr uint32_t kRoutineMaxMicroUsd = 250000;   // 0.25 USD a fire
inline constexpr uint32_t kHeldNoteExpiryS = 12 * 3600;
// A routine id as a transcript key takes: [a-z0-9_-], at most this long ("lp" + 6 hex today).
inline constexpr size_t kRoutineIdMax = 32;
// The state: the last outputs, at most this many and this many bytes rendered.
inline constexpr size_t kRoutineStateOutputs = 3;
inline constexpr size_t kRoutineStateMax = 2048;
// A routine's arena: one fire, from its state (each fire starts fresh).
inline constexpr size_t kRoutineArenaBytes = 128 * 1024;
// The outbox: held notes at most, and the keys of delivered texts kept for "already delivered".
inline constexpr size_t kHeldNotesMax = 8;
inline constexpr size_t kDeliveredKeysMax = 16;

// The transcript key of a routine's own conversation: "routine-<id>". InvalidArgument (and "")
// for an id that is empty, longer than kRoutineIdMax or has a character a chat key cannot hold.
Status routineChatKey(const std::string& routineId, std::string& out);
// Is `chatKey` a routine's own transcript?
bool isRoutineChat(const std::string& chatKey);

// A routine as its definition stores it (loops.json and loops2.json; RB-U1b reads them).
struct RoutineDef {
  std::string id;
  std::string name;
  std::string instruction;
  std::vector<std::string> tools;   // the tools it names; empty: every tool the policy row allows (G06)
  std::vector<std::string> paths;   // the files it may write; an entry ending in '/' lists a folder
  uint32_t holdS = 0;               // a held note's expiry in seconds; 0: kHeldNoteExpiryS
  bool wakeup = false;              // a wakeup the assistant set (lane E2-P-MEM): the policy row TurnClass::Wakeup
};

// One earlier output of a routine (its state file holds its last kRoutineStateOutputs).
struct RoutineOutput {
  uint64_t at = 0;    // epoch seconds of the fire
  std::string text;   // what reached the owner (the reply; empty when it was silent)
};

// One fire.
struct RoutineFire {
  RoutineDef def;
  uint64_t fireAt = 0;                 // epoch seconds; 0: the clock is not set (refused)
  std::vector<RoutineOutput> last;     // its state, oldest first
  bool grants = false;                 // the owner's switch "/loop grants on" (ruling 76 item 7); never for a marked entry
};

// The policy facts of a fire (class Routine, the owner's switch, the definition's paths as the
// listed ones). `f` must outlive the facts (listed points into it).
nimbus::orch::UnattendedFacts routineFacts(const RoutineFire& f, bool outside = false);
// The tools a fire is offered: the names its definition lists (none: every tool `base` lists,
// engine 1's rule, lane E2-Z5 G06) that the policy row lets its class be offered at all, in that
// order, each once; never a router.
std::vector<std::string> routineTools(const RoutineFire& f, const nimbus::orch::ToolRegistry& base);
// The registry a fire's request is composed from: `base` with every tool that is not in
// routineTools removed, and `more` always (a copy's router still reaches the base registry).
// runRoutine then registers the fire's own `more` on its copy when a tool it keeps is behind
// more: it lists and resolves only the fire's tools, and a call through it that reaches no tool
// of the fire is answered by that router, never run. Handlers, classes, gates, policies and the
// access rule are the base's. Copied per fire.
Status routineRegistry(const nimbus::orch::ToolRegistry& base, const RoutineFire& f, nimbus::orch::ToolRegistry& out);
// The routine's own bounds as the engine takes them.
// A fire's ceiling from the owner's stored rounds and loop deadline (0: unset, the defaults); each is held to its
// setting's own range (1 to 32 rounds, 30 to 3600 s) and to the floor. Its time replaces the unattended turn's
// (TurnCeiling::ownTime): the tool rounds run to the deadline (softWallMs) and the last round may run
// kRoutineLastRoundMs past it (hardWallMs).
TurnCeiling routineCeiling(int storedRounds, uint32_t loopDeadlineS);

// The state file (RB-U1b binds its path, /mem/routines/<id>.state): one JSON object per line,
// {"at":<epoch>,"text":"..."}, oldest first. decode keeps what reads and skips the rest.
std::string encodeRoutineState(const std::vector<RoutineOutput>& last);
std::vector<RoutineOutput> decodeRoutineState(const std::string& text);
// The state after a fire: `now` appended (a silent fire adds nothing), the oldest dropped past
// kRoutineStateOutputs, then past kRoutineStateMax bytes of text (a single output over it is cut
// on a character boundary).
void nextRoutineState(std::vector<RoutineOutput>& last, const RoutineOutput& now);

// The device note a routine's text is shown by, in the routine's own request (its state) and in
// the owner's transcript: "[routine <name> <message stamp without its '['> <text>". The stamp is
// tx::messageStamp's (with the year); no clock: the stamp's "time unknown" form.
std::string routineNoteText(const std::string& name, uint64_t at, int16_t tzMinutes, uint16_t dayStartMin,
                            const std::string& text);
// The text a fire starts from (its device note in its own transcript): each state output as a
// routineNoteText line, then the instruction under the fire's message stamp.
std::string routineInputText(const RoutineFire& f, int16_t tzMinutes, uint16_t dayStartMin);

// ---- held delivery (the outbox) ----------------------------------------------------
enum class HeldState : uint8_t {
  Pending = 0,   // stored by the fire's delivery; the fire has not finished (a cut: boot readies it)
  Ready = 1,     // final; sent when not quiet
  Sent = 2,      // sent to the owner; its append to his transcript is still owed
};
struct HeldNote {
  std::string id;           // "<routine id>-<fire epoch>"
  std::string routine;      // the routine's id
  std::string name;         // its name (the note's label)
  std::string chatId;       // the owner's chat it goes to
  uint64_t at = 0;          // the fire's time (the label's stamp)
  uint64_t expires = 0;     // epoch seconds; past it the note is dropped unsent
  std::string text;         // the routine's reply, exactly as the model wrote it
  std::string stop;         // the guard slug when the fire stopped at a limit; kRailStop (E2-SML3); "" for neither
  bool outside = false;     // the fire read outside content (its e item's change:outside): for the rails
  HeldState state = HeldState::Pending;
  // Review of wave 4: the staleness re-check ran (or could not run) for this note: it is never asked again, so a
  // delivery that keeps failing makes no second paid request; stored with the note.
  bool rechecked = false;
  uint64_t key() const;     // fnv1a-64 of routine, stop and text: "already delivered"
};

// Where the outbox lives (the binding's file, for example /mem/routines/held.json).
struct HeldFile {
  std::function<std::string()> load;                   // "" when there is none
  std::function<bool(const std::string& text)> save;   // false: storage refused it
};

// The outbox: held notes and the keys of the last delivered texts, saved whole at every change.
class HeldStore {
 public:
  explicit HeldStore(HeldFile file) : file_(std::move(file)) {}
  // Read the file (a missing or damaged file is an empty outbox). Pending notes become Ready:
  // the fire that wrote them is gone (a restart).
  Status load();
  // Put or replace a note by id. TooLarge when kHeldNotesMax notes are held already and none
  // of them is this one (the caller reports it; the outbox never drops a note to make room).
  Status put(const HeldNote& n);
  Status remove(const std::string& id);
  // A note went out at `at`: removed and its key remembered (the newest kDeliveredKeysMax), one save.
  Status done(const std::string& id, uint64_t key, uint64_t at);
  // Was the same note (routine, stop and text) delivered at or after it was made?
  bool wasDelivered(const HeldNote& n) const;
  // Drop the notes past their expiry that were never sent (true when one was dropped).
  bool dropExpired(uint64_t now);
  // Lane E2-SML2 (review W2): drop them all, sent or not: their chat lost its access. How many went.
  size_t dropAll();
  const std::vector<HeldNote>& notes() const { return notes_; }
  const HeldNote* find(const std::string& id) const;

 private:
  Status save();
  HeldFile file_;
  std::vector<HeldNote> notes_;
  struct Delivered {
    uint64_t key = 0, at = 0;
  };
  std::vector<Delivered> keys_;
};

// HeldNote::stop of a fire that was kept from setting or changing an entry only because outside content was read first, in
// it or before its text was written (lane E2-SML3): stopLine says it with the reply, so it is not silent.
inline constexpr char kRailStop[] = "rail";

// How a note reaches the owner: his chat's delivery (deliverTurn over the channel, or the
// binding's own EngineDeps::deliver) and an append to his transcript (appendOwnerNote).
struct OwnerSink {
  std::string chatKey;   // the owner chat's transcript key
  std::string chatId;    // where its messages go
  DeliverFn deliver;
  std::function<Status(const std::string& note, uint64_t at)> append;
  // Lane E2-SML2: the chat's history row of a note that went (the web page draws rows and nothing else), asked before
  // the append and again after a restart that came between the two; the sink writes it once, found by the note's id.
  // `fresh`: this run sent it. Null: no rows are kept.
  std::function<void(const HeldNote& n, bool fresh)> shown;
  // E2-Z17 (G102, ruling 130 item 14): engine 1's staleness check of a note held kHeldRecheckAfterS or longer,
  // asked before it is sent: Drop (the answer was empty), Rewrite (`text` is sent in its place), or AsStored
  // (no check could run: no key, a limit, a held provider; the note goes as it was stored). Null: as stored.
  enum class Recheck : uint8_t { AsStored = 0, Drop, Rewrite };
  std::function<Recheck(const std::string& note, std::string& text)> recheck;
};
// The sink of a chat whose conversation cannot start (only a reminder goes there, a routine waits): `deliver` sends, there is
// no transcript to append to, and what went (the whole text, else the stop line) is given to `record` with the note's
// mark, so that the chat's next turn takes it in fenced when it came from outside content (lane E2-SML3 U4).
OwnerSink bareOwnerSink(const std::string& chatId, DeliverFn deliver,
                        std::function<void(const std::string& words, bool outside)> record);
inline constexpr uint64_t kHeldRecheckAfterS = 3 * 3600;   // engine 1 rechecked a self-wakeup note held this long
// Review of wave 4: what a re-check's reply means. Only a reply that ended its turn normally (`endTurn`) after an
// answered request counts; then an empty text is the one well-formed "nothing to send" (Drop) and a text with
// words replaces the note (Rewrite). A refusal, a tool or length stop, an error, or a whitespace-only text: the
// note goes as stored (AsStored), never dropped or blanked.
OwnerSink::Recheck recheckVerdict(bool answered, bool endTurn, const std::string& text);
// One device note (class routine) appended to a chat's transcript between its turns: stored
// after every item it holds, resident in its arena, head.json moved on. The engine's next turn
// takes its q after it. TooLarge when the arena is full (the note is stored on the card only and
// the next restart fill brings it back); InvalidArgument before boot.
Status appendOwnerNote(PlainEngine& owner, const std::string& note, uint64_t at);
// The same append for any note class (lane E2-NTC1: a device notice is NoteClass::Notice), mirroring day-stream row
// `row` (0: none): the item carries it (h.m), and the log counts the row delivered once storage holds the note (at
// once, or when a held note is flushed), so a replay of the chat's notice rows never adds it again.
Status appendNote(PlainEngine& owner, const std::string& note, uint64_t at, nimbus::orch::tx::NoteClass cls,
                  uint64_t row = 0);

// The owner's quiet hours as the policy reads them (self_wakeup.h: 22:00 to the owner's end).
struct QuietHours {
  bool respected = true;
  uint16_t endMinute = 540;     // the owner's setting (orch::kQuietHoursEndDefault)
};
// Is `now` (local offset tzMinutes) inside quiet hours? No clock (0): yes (a note waits for one).
bool inQuiet(const QuietHours& q, uint64_t now, int16_t tzMinutes);
// The first moment after `now` at which quiet hours end (local minute endMinute); `now` when not
// quiet or no clock. Lane E2-FIX2B (finding P8): a note held for quiet hours expires no earlier than
// its hold after this, so quiet hours longer than the hold never drop it.
uint64_t quietEndAfter(const QuietHours& q, uint64_t now, int16_t tzMinutes);

// ---- one fire ------------------------------------------------------------------------
// What the binding gives a fire. The routine's engine is built for the fire on `files` under its
// own key; `head` is the turn context of the head that answers (host, model, dialect, profile,
// who, dayStartMin): the host's sub model unless the definition names the head (the binding's).
struct RoutineDeps {
  const Platform* platform = nullptr;
  HttpTransport* transport = nullptr;
  nimbus::orch::tx::TxFiles* files = nullptr;
  const nimbus::orch::ToolRegistry* reg = nullptr;   // the device's registry (cut per fire)
  ToolDispatchFn dispatch;                           // the binding's dispatch
  TurnSetupFn setup;                                 // the binding's setup for this head
  TurnCtx head;
  int16_t tzMinutes = 0;
  std::function<void(PlainHooks&)> moreHooks;        // the routine engine's other seams (not Policy)
  size_t arenaBytes = kRoutineArenaBytes;
  HeldStore* held = nullptr;
  OwnerSink owner;
  // Lane E2-HST1: the chat this fire's note is for where it is not owner.chatId: on an instance the owner's phone and his web
  // chat are one conversation. Only HeldNote::chatId reads it. Null: owner.chatId; else it outlives the run.
  const std::string* noteChat = nullptr;
  QuietHours quiet;
  // Review R8: the head is held and a stand-in is open: the fire starts on it (TurnInput::startPast), no line of
  // its own, no latch. failover: the binding's fall-back order (EngineDeps::failover). Unset: on the head.
  FailoverFn failover;
  FailoverAsk startPast;
  uint32_t loopDeadlineS = 0;   // the owner's loop deadline (orchLoopDlS); 0: unset
  // E2-PAR1 rework (review par-behaviour-1): a fire runs on tg_poll, so its engine yields after each tool call
  // (EngineDeps::pace, lane E2-Z72) and, at each progress event, acknowledges a message that arrived meanwhile
  // (v5.2.1's checkQueue on loop turns). ack shows no typing and no line, and nothing of it reaches a model.
  void (*pace)() = nullptr;
  std::function<void()> ack;
  // E2-LAT2: each answered exchange's usage, in the ledger's counts (EngineDeps::pendingSpend): the fire's spend counts
  // toward the limits, and toward what a cut may lose, before `fired` files it whole. Null: none.
  std::function<void(const std::string& provider, const std::string& model, const nimbus::orch::TokenUsage& u)> pendingSpend;
  // Lane E2-SML3: EngineDeps::paidHeld, asked before each further request of the fire: a limit of the owner's that the fire
  // crossed stops it there, and FireReport::ownerLine says so. Null: the limits are read between fires only.
  std::function<std::string(const std::string& provider)> paidHeld;
  void (*ranAfterOutside)(const std::string& name) = nullptr;   // lane E2-ASK1: EngineDeps::ranAfterOutside
};

enum class FireResult : uint8_t {
  Silent = 0,    // no text and no limit: nothing reaches the owner
  Sent = 1,      // sent and appended to the owner's transcript
  Held = 2,      // held for the end of quiet hours
  Failed = 3,    // the engine refused or failed (status); nothing reached the owner
};
struct FireReport {
  FireResult result = FireResult::Silent;
  uint16_t tools = 0;             // E2-Z21 (item 6): the tools the fire offered, for its log line
  TurnOutcome outcome;            // the routine engine's turn (rounds, trip, status, end facts)
  std::string noteId;
  RoutineOutput output;           // for the state file (nextRoutineState)
  // Lane E2-SML3: the owner's one line when his limit stopped the fire partway: which routine and why ("" else). The host
  // sends it to him, whatever chat the routine's note goes to.
  std::string ownerLine;
  // Lane E2-CURA: why the run did not happen: its provider refused the key or the credit before it answered anything ("" for
  // every other end). A whole sentence and its step, in lower case, for the routine's record and refusedRunLine.
  std::string refusal;
  Status status = Status::success();
};
// Run one fire: its own engine on routine-<id>, starting from its state alone, the Policy hook
// installed, its ceiling, its delivery into the outbox, then sent (and appended) or held.
// InvalidArgument for a bad id, a fire with no clock, or missing deps; Busy when moreHooks took
// the Policy slot (a fire never runs without the policy).
Status runRoutine(const RoutineDeps& deps, const RoutineFire& fire, FireReport& out);
// Lane E2-CURA: the owner's line about such a run; "" when there is nothing to say. For a host that keeps no notice of the
// refusal for his next message (nimbusd).
std::string refusedRunLine(const RoutineFire& fire, const FireReport& rep);

// Send one Ready note now: its reply and, after a limit, the stop line (the status-line class
// LimitReached), then the append. Sent marks it before the append; a note already Sent is only
// appended. Removed from the outbox at the end and its key remembered.
Status deliverHeld(HeldStore& held, const OwnerSink& owner, const std::string& id, uint64_t now, int16_t tzMinutes,
                   uint16_t dayStartMin);
// What reaches the owner's transcript for a note: routineNoteText of its text, then on a new line
// the stop line when it stopped at a limit. A note whose fire read outside content (outside) has its
// text whole inside the outside-content fence (jobs.h fenceOutsideContent; lane RB-RL), so it taints
// the owner's next turn (plain/rails.h itemOutside).
std::string heldNoteText(const HeldNote& n, int16_t tzMinutes, uint16_t dayStartMin);
// A note's stop slug (HeldNote::stop) in the person's words: "Stopped partway (this is a big job)."
std::string stopLine(const std::string& slug);

// The owner engine's side, registered once at boot in HookSlot::Routines: bootResume loads the
// outbox; idleStep (one unit a step) drops an expired or already delivered note, finishes the
// append of a Sent one, sends a Ready one when quiet hours are over, else runs one due fire
// (`due`, optional: the binding's scheduler hands it over).
struct UnattendedDeps {
  HeldStore* held = nullptr;
  OwnerSink owner;
  QuietHours quiet;
  uint16_t dayStartMin = kDayStartDefaultMin;
  std::function<bool(uint64_t now, RoutineFire& out)> due;   // a fire is due now
  std::function<RoutineDeps()> fireDeps;                     // what runRoutine needs for it
  std::function<void(const FireReport&)> fired;              // after each fire (state, lastErr)
};
Status installUnattended(PlainHooks& hooks, const UnattendedDeps& deps);

}  // namespace plain
}  // namespace agent
