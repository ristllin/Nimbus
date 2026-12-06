#pragma once
#include <cstdint>
#include <functional>

// nimbus/sys/restart_quiesce.h - a planned restart leaves the memory card idle (lane E2-Z58, from lane E2-Z57's
// findings). Board twelve: this card stops sending read data after any write until it is initialized again, and the
// likely trigger is a chip reset in the middle of a card transaction; no restart path closed a file or unmounted, and
// the durable log writes the card on every line. So every software restart, after engine 2 has stored held turns,
// runs this step, bounded:
//   0. nothing at all when no card was mounted at boot; the usable check comes under the lock (a probe ends first);
//   1. the card lock (agent::memory::Lock) within the bound, so no task is in the middle of a card write; closing
//      the durable log needs the same lock, so the lock comes first. Not had within the bound: nothing more is done
//      and nothing more is written to the card here; the restart goes ahead;
//   2. under it, the durable log's file is flushed and closed and the log goes to RAM only from here (an unmount does
//      not flush an open file); the memory stores open and close their files per call, under this lock;
//   3. solide::storage::end(): GO_IDLE to the card, the filesystem unregistered.
// The lock is not given back: nothing writes the card before the reset. Only for a mounted card the latch calls
// usable: never a call to a held or closed card. Portable, so the host suite drives the order and the bound.

namespace nimbus::sys {

struct CardQuiesceOps {
  std::function<bool()> mountedAtBoot;         // a card was mounted when memory opened (else: nothing at all)
  std::function<bool()> cardUsable;            // mounted, and the card latch is open
  std::function<bool(uint32_t ms)> tryLock;    // the card lock within ms
  std::function<void()> closeFiles;            // the durable log closed and suspended (RAM only)
  std::function<void()> end;                   // solide::storage::end()
};

enum class CardQuiesce : uint8_t { NoCard, Done, LockBusy };

inline constexpr uint32_t kCardQuiesceMs = 3000;

inline CardQuiesce quiesceCard(const CardQuiesceOps& o, uint32_t budgetMs = kCardQuiesceMs) {
  if (!o.mountedAtBoot || !o.mountedAtBoot()) return CardQuiesce::NoCard;   // no card this boot: nothing at all
  // The lock first (round 3, claim 5): a latch probe re-initializes and writes the card under it, so it ends first.
  if (!o.tryLock(budgetMs)) return CardQuiesce::LockBusy;   // a task stays mid-write: touch nothing more
  if (!o.cardUsable || !o.cardUsable()) return CardQuiesce::NoCard;   // under the lock: held or closed, no call
  o.closeFiles();
  o.end();
  return CardQuiesce::Done;
}

}  // namespace nimbus::sys
