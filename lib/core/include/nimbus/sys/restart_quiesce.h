#pragma once
#include <cstdint>
#include <functional>

// nimbus/sys/restart_quiesce.h - a planned restart or a deep sleep leaves the memory card idle (lanes E2-Z58, E2-Z63).
// Board twelve: this card stops sending read data after any write until it is initialized again, and the likely
// trigger is a chip reset in the middle of a card transaction. Board thirteen (R3-2): unmounting in this step
// panicked a planned restart, because the sound task was inside FatFs reading the card with no card lock and the
// driver's entry was gone under it. So the step tears nothing down:
//   0. nothing at all when no card was mounted at boot;
//   1. the card lock (agent::memory::Lock) within the bound; if had and the card answers, the durable log's file is
//      flushed and closed and the log goes to RAM only (the memory stores open and close their files under the lock);
//   2. lock had or not, the card gate STOPS (nimbus::card::stop: every later card call refused at once, as a closed
//      latch refuses) and the calls inside the gate are awaited, all inside the same bound;
//   3. no unmount, no unregistering: a task still inside its own code gets the refused call's error.
// So a reset never lands in a card transaction, whoever holds or skips the lock. The lock is not given back.
// Portable, so the host suite drives the order and the bound with a reader thread on the real gate.

namespace nimbus::sys {

struct CardQuiesceOps {
  std::function<bool()> mountedAtBoot;         // a card was mounted when memory opened (else: nothing at all)
  std::function<bool()> cardUsable;            // mounted, and the card latch is open
  std::function<bool(uint32_t ms)> tryLock;    // the card lock within ms
  std::function<void()> closeFiles;            // the durable log closed and suspended (RAM only)
  std::function<void()> stopGate;              // nimbus::card::stop(): every later card call refused at once
  std::function<bool(uint32_t ms)> waitIdle;   // the calls inside the gate ended within ms
  std::function<uint32_t()> now;
};

enum class CardQuiesce : uint8_t { NoCard, Done, LockBusy, InFlight };

inline constexpr uint32_t kCardQuiesceMs = 3000;
// Round two (claims 1, 3, 7): the part of the bound kept for the drain: the lock wait never takes it, so a lock holder
// that writes past the bound still has its call in flight end before the reset (one sector call takes milliseconds,
// the card recovery's hand init up to about 450 ms). The total stays kCardQuiesceMs.
inline constexpr uint32_t kCardDrainReserveMs = 1000;

inline CardQuiesce quiesceCard(const CardQuiesceOps& o, uint32_t budgetMs = kCardQuiesceMs) {
  if (!o.mountedAtBoot || !o.mountedAtBoot()) return CardQuiesce::NoCard;   // no card this boot: nothing at all
  const uint32_t t0 = o.now();
  // The lock first (E2-Z58 round 3): a latch probe re-initializes and writes the card under it, so it ends first.
  const bool locked = o.tryLock(budgetMs > kCardDrainReserveMs ? budgetMs - kCardDrainReserveMs : 0);
  if (locked && o.cardUsable && o.cardUsable()) o.closeFiles();   // under the lock, a card that answers
  // Lock had or not (E2-Z63): the gate stops and the calls in flight end, inside the same bound; nothing torn down.
  o.stopGate();
  const uint32_t used = o.now() - t0;
  const bool idle = o.waitIdle(used < budgetMs ? budgetMs - used : 0);
  if (!idle) return CardQuiesce::InFlight;
  return locked ? CardQuiesce::Done : CardQuiesce::LockBusy;
}

}  // namespace nimbus::sys
