#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/unattended.h"   // RoutineFire, OwnerSink, FireReport (RB-U1a)
#include "nimbus/orch/schedule_tool.h"
#include "nimbus/orch/tx/log.h"                // TxFiles (the routine state files)

// schedule_fire.h - the fires of engine 2's schedule entries (lane RB-U1b). The tool and the loops2
// codec are lib/core's (nimbus/orch/schedule_tool.h); what needs the plain engine's types is here.
namespace nimbus {
namespace orch {
namespace schedule {

namespace plain = agent::plain;

// The state file (RB-U1a's codec). A missing file is an empty state (true); a write cut before
// its rename leaves the old file, a cut between the remove and the rename leaves only the temp,
// which is then read. False when the storage refused the read or the write.
bool loadState(tx::TxFiles& files, const std::string& id, std::vector<plain::RoutineOutput>& out);
bool saveState(tx::TxFiles& files, const std::string& id, const std::vector<plain::RoutineOutput>& last);

// The fire a routine record makes: its definition from loops.json and its entry (no entry: the
// default tools, no paths), its state, the time and the owner's switch.
plain::RoutineFire routineFire(const LoopRecord& l, const Extra* e, const std::vector<plain::RoutineOutput>& last,
                               uint64_t fireAt, bool grants);
// The next fire opens tainted while its state holds an output of a fire that read outside content.
bool opensTainted(const Extra* e, const std::vector<plain::RoutineOutput>& last);

// A wake-up (or an owner's reminder, G50) as a turn in its chat (lane E2-Z5 G07): engine 1 runs it in
// the chat it was set from, with that chat's conversation, as one turn of its class (TurnClass::Wakeup
// or Reminder) whose reply is an ordinary reply there.
struct ChatFire {
  std::string id;
  std::string chatId;
  std::string text;              // its device note: the instruction under the fire's stamp (routineInputText)
  TurnClass cls = TurnClass::Wakeup;
  uint8_t hops = 0;              // a wake-up's hop of its chain (UnattendedFacts::hops); 0 for a reminder
  uint64_t at = 0;               // the fire's epoch
  bool outside = false;          // lane E2-SML3: Extra::outside: the text is still this turn's task, and it runs under the rails
};

// What a binding gives one fire.
struct FireBinding {
  plain::OwnerSink owner;                 // the owner's chat: deliver and append (RB-I1)
  int16_t tzMinutes = 0;
  uint16_t dayStartMin = plain::kDayStartDefaultMin;
  tx::TxFiles* files = nullptr;           // the card (state files); null: no card
  bool grants = false;                    // the owner's "/loop grants on"
  // runRoutine with the binding's RoutineDeps; `tainted` goes to RoutineDeps::head.tainted.
  std::function<plain::Status(const plain::RoutineFire& f, bool tainted, plain::FireReport& out)> run;
  // G07, G50: the turn of a wake-up or an owner's reminder in its chat; unset, a wake-up runs through
  // `run` (isolated) and a reminder sends its stored text.
  std::function<FireOutcome(const ChatFire& f)> inChat;
  // Review of wave 2: inside quiet hours a reminder sends its stored text. E2-Z17 (B1): a wake-up with an
  // in-chat turn waits for the end of quiet hours (`quietLeftS` from now, not counted) and then runs in its
  // chat's conversation (engine 1 runs it there and holds its reply to the same end); with no in-chat turn it
  // runs through `run`, its note held in the outbox until they end.
  bool quiet = false;
  // Lane E2-Z28: when the owner last wrote (epoch s; 0 unknown). Engine 1 counts a wake-up's hops since the owner
  // last wrote (engine.cpp wakeHops_, reset by noteWrote): a wake-up set before his newest message is hop 1 again.
  uint64_t ownerWroteAt = 0;
  uint32_t quietLeftS = 0;
};

// Review of wave 2 (storage): the routine files a fire uses. The card while it is usable; the internal-flash
// tier only on a device that had no card fitted at boot (G13); a fitted card that was lost or latched gives
// none, so a routine waits as "no card" and its state's outside marks stay as the card wrote them.
inline tx::TxFiles* routineTier(bool cardUsable, bool noCardAtBoot, tx::TxFiles& card, tx::TxFiles& flash) {
  if (cardUsable) return &card;
  return noCardAtBoot ? &flash : nullptr;
}

// Lane E2-Z28 (board session 10: "parts=4294967293"): the parts a fire sent through its chat's binding. A chat
// turn resets the binding's count when it starts (ChatBinding::turn), so after one ran the count is the fire's
// own; else it is the growth since the fire began. Never negative.
inline uint32_t fireParts(bool chatTurnRan, uint32_t before, uint32_t after) {
  return chatTurnRan || after < before ? after : after - before;
}

// Review of wave 2: what an in-chat turn means for its fire. Answered only when the model's own reply went
// out (`replied`); a turn that sent only a status line (a provider error) is not, so a reminder then sends its
// stored text. A turn the chat could not start (Busy: its breaker holds turns no person started, a turn in
// flight) is deferred, tried again soon, never counted.
FireOutcome chatTurnOutcome(const plain::Status& st, bool replied, uint64_t now);

// A reminder's fire: its stored text, byte for byte, to the owner as a routine note
// (plain::deliverHeld), never held for quiet hours, no model call.
// `outside` (Extra::outside, lane E2-SML3): its note is fenced, so the chat's next turn reads it as outside content.
FireOutcome fireReminder(const FireBinding& b, const LoopRecord& l, const std::string& chatId, uint64_t now,
                         bool outside = false);
// The loops-subsystem fire hook for engine 2: a reminder (above) or a routine (runRoutine through
// `b.run`, then its state, its outside mark and its outcome). A routine with no card is not run:
// it is marked Skipped with lastErr "no card" and the fire reads as deferred (not counted). With
// `b.inChat`: a wake-up is its chat's turn (hop = its entry's hop + 1), and an owner's reminder too
// (class Reminder); a reminder whose turn did not answer sends its stored text (never lost).
FireOutcome fire(Host& host, const LoopFireRequest& req, const FireBinding& b, uint64_t now);
// The owner's line when one of their standing rules holds a routine or a wake-up back (schedule_tool.h holdByRule): once
// each time that begins (lane E2-SAY1). Device copy, never model text.
std::string heldByRuleLine(const LoopRecord& l, const std::string& rule, uint32_t id);
// The kind of entry `id` as a fire would read it (lane E2-SCHED: the seam checks the money guard
// before a routine only). False when there is no such record or loops2.json is unreadable.
bool entryKind(Host& host, const std::string& id, Kind& out);

}  // namespace schedule
}  // namespace orch
}  // namespace nimbus
