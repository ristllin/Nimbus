#pragma once
#include <string>

#include "nimbus/harness/plain/engine.h"   // TurnOutcome
#include "nimbus/harness/plain/turn.h"     // Trigger
#include "nimbus/orch/notes.h"           // notes::Origin
#include "nimbus/orch/action_rules.h"    // actionAllowed - the needs-you ask is the owner's (G42)
#include <functional>

// plain/cues.h - when engine 2 plays engine 1's turn sound cues (lane E2-Z5 G41; engine 1: engine.cpp
// "turnstart", apply.cpp "reply" and "memsaved"). The binding plays each through ::sfx::fire, which
// applies the owner's level and volume (volume 0 is silent). Pure rules, host-tested.
namespace agent {
namespace plain {

// A turn a person started (a chat message or the console), never the system chat, a routine, a
// wake-up or a report turn: "Roger that."
inline bool turnStartCue(Trigger t, const std::string& chatId) {
  return (t == Trigger::Owner || t == Trigger::Console) && chatId != "system";
}
// The reply went out with text: once per turn, not once per part.
inline bool replySentCue(const TurnOutcome& o) { return o.delivered && !o.text.empty(); }
// A note set and stored now: an attended set that succeeded (a note kept for approval is not saved yet).
inline bool memSavedCue(bool success, nimbus::orch::notes::Origin origin, const std::string& op) {
  return success && origin == nimbus::orch::notes::Origin::Attended && op == "set";
}

// E2-Z17 (G42): the needs-you state (engine 1's IncomingAsk and AskCleared): a turn whose send asked (Deferred::Ask)
// raises it when the person may ask (engine 1's turn.ask row: the owner's turn only), and the person's next
// message clears it. `raise` and `clear` are the device's emitAsk and clearAsk.
struct AskCue {
  std::function<void()> raise, clear;
  // After a turn's deferred effects: true when the ask was raised.
  bool afterTurn(const DeferredEffects& d, const nimbus::orch::Principal& who, bool scheduled) const {
    if (!d.has(Deferred::Ask) || !nimbus::orch::actionAllowed("turn.ask", nimbus::orch::actionCaller(who, scheduled)))
      return false;
    if (raise) raise();
    return true;
  }
  // A person's message answers any pending ask.
  void onMessage() const {
    if (clear) clear();
  }
};

}  // namespace plain
}  // namespace agent
