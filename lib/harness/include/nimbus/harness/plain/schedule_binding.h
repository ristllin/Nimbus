#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/unattended.h"
#include "nimbus/harness/schedule_fire.h"
#include "nimbus/orch/tx/log.h"

// plain/schedule_binding.h - the fires of engine 2's schedule entries over one device chat (lane
// E2-SCHED). The loops tick picks a due entry and resolves the chat it delivers to; the seam boots
// that chat's ChatBinding and builds the FireBinding here:
//   - a reminder: its stored text to the chat through the binding's channel, no model request, the
//     routine note in the chat's transcript (schedule::fireReminder over ChatBinding::ownerSink);
//   - a routine: plain::runRoutine on its own transcript routine-<id> with the binding's parts
//     (ChatBinding::routineDeps: the registry cut to its tools, the money guard's cost, its
//     ceiling), on the host's small model, its outbox on the card (a quiet-hours note waits there),
//     its state at /mem/routines/<id>.state (schedule::fire), and a fire whose state holds an output
//     that came from outside content opens tainted.
// Only lib headers: test/test_schedule_binding drives it with a scripted provider and a fake card.
namespace agent {
namespace plain {

struct ScheduleBindingDeps {
  HeldStore* held = nullptr;        // the chat's outbox (heldFileOn); null: a routine fire is refused
  QuietHours quiet;                 // the owner's quiet hours
  bool grants = false;              // the owner's "/loop grants on"
  int16_t tzMinutes = 0;            // the local offset now
  std::string routineModel;         // the head of a routine fire ("" = the chat's head)
  bool standIn = false;             // review R8: the head is held, a stand-in is open: the fire starts there
  // After each routine run: its report (the device files its spend in usage). Null: none.
  std::function<void(const FireReport& rep)> fired;
};

// The outbox file of one chat on the card, written by temp and rename (a cut leaves the old file).
inline HeldFile heldFileOn(nimbus::orch::tx::TxFiles& files, const std::string& path) {
  HeldFile h;
  nimbus::orch::tx::TxFiles* f = &files;
  h.load = [f, path] {
    size_t n = 0;
    std::string text;
    if (!f->size(path, n) || n == 0) return text;
    text.resize(n);
    size_t got = 0;
    if (!f->readAt(path, 0, &text[0], n, got) || got != n) text.clear();   // damaged: an empty outbox
    return text;
  };
  h.save = [f, path](const std::string& text) {
    const std::string tmp = path + nimbus::orch::schedule::store::kTmpExt;
    return f->writeWhole(tmp, text) && f->rename(tmp, path);
  };
  return h;
}

inline std::string heldPathFor(const std::string& chatKey) {
  return std::string(nimbus::orch::schedule::kStateDir) + "/held-" + chatKey + ".json";
}

// The FireBinding of one fire into `chat` (booted). `files` is the card (null: routines are not
// run, reminders still go).
inline nimbus::orch::schedule::FireBinding fireBindingFor(ChatBinding& chat, nimbus::orch::tx::TxFiles* files,
                                                          const ScheduleBindingDeps& d) {
  nimbus::orch::schedule::FireBinding b;
  b.owner = chat.ownerSink();
  b.tzMinutes = d.tzMinutes;
  b.dayStartMin = chat.config().dayStartMin;
  b.files = files;
  b.grants = d.grants;
  if (!d.held) return b;   // no outbox: a routine is skipped (no runner), a reminder still goes
  ChatBinding* c = &chat;
  b.run = [c, d](const RoutineFire& f, bool tainted, FireReport& out) {
    // On the heap: the routine fire runs deep on the tg_poll stack (lane E2-FIX2B).
    std::unique_ptr<RoutineDeps> rp(new (std::nothrow) RoutineDeps(c->routineDeps(d.routineModel)));
    if (!rp) return Status::fail(nimbus::orch::tx::Err::TooLarge, "plain::fireBindingFor.memory");
    RoutineDeps& r = *rp;
    r.head.tainted = tainted;
    r.tzMinutes = d.tzMinutes;
    r.held = d.held;
    r.quiet = d.quiet;
    if (d.standIn) c->standInRoutine(r);
    const Status st = runRoutine(r, f, out);
    if (d.fired) d.fired(out);
    return st;
  };
  return b;
}

// A note the outbox drops: past its expiry, or one already delivered.
inline bool heldOver(const HeldStore& held, const HeldNote& n, uint64_t now) {
  return n.state != HeldState::Sent && (n.expires <= now || held.wasDelivered(n));
}
// A note that can go now: its append is owed, or quiet hours are over.
inline bool heldDue(const HeldNote& n, uint64_t now, int16_t tzMinutes, const QuietHours& quiet) {
  return n.state == HeldState::Sent || !inQuiet(quiet, now, tzMinutes);
}

// The outbox's due work for the chat of `sink` (a quiet-hours note once they end, an append that
// was owed): one note per call, oldest first; a note past its expiry, or one already delivered, is
// dropped. True when it did work. (plain_unattended.cpp's idle step, for a host that steps no idle.)
inline bool drainHeld(HeldStore& held, const OwnerSink& sink, uint64_t now, int16_t tzMinutes, const QuietHours& quiet,
                      uint16_t dayStartMin) {
  if (!now) return false;
  for (const HeldNote& n : held.notes()) {
    if (heldOver(held, n, now)) {
      (void)held.remove(n.id);
      return true;
    }
    if (!n.chatId.empty() && n.chatId != sink.chatId) continue;
    if (heldDue(n, now, tzMinutes, quiet)) {
      const std::string id = n.id;
      if (deliverHeld(held, sink, id, now, tzMinutes, dayStartMin).ok()) return true;
    }
  }
  return false;
}

}  // namespace plain
}  // namespace agent
