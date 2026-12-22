#pragma once
#include <cstdint>

// tg_poll_sched - when the tg_poll loop ends an idle wait early for a waiting
// local turn (CUM-462).
//
// On-device voice, web and serial turns reach the orchestrator through
// telegram::injectMessage(): a queue the tg_poll task drains once per loop cycle.
// On a device with a bot token that task spends almost all of its time idle,
// blocked in the getUpdates long-poll (30 s, 18 s while jobs run), then in the
// inter-cycle pause or a poll-error backoff, and none of those waits looked at the
// queue. So a hold-to-talk turn whose transcript was ready sat there for up to the
// whole long-poll before it started.
//
// This is the portable rule the device loop consults at each idle wait. It adds NO
// concurrency (AGENTS.md section 4): the same single task, the same single TLS
// session, the same serialized turn path. It only decides when an idle wait ends;
// the local turn then runs on tg_poll exactly as it always did. The rules, each
// pinned by test/test_tg_poll_sched:
//   1. Cycle top (TgPollScheduler::plan): with a local turn waiting, the cycle
//      skips its Telegram poll and runs the turn at once - but never two cycles
//      running. The cycle after a skip, if a local turn is waiting again, gives
//      Telegram a Check first: an immediate getUpdates (timeout 0) that is read
//      whole, so Telegram is served at least every other cycle however steady
//      the local stream and however slow the link.
//   2. Long-poll (tgWaitStep): a local turn that arrives while a long-poll waits
//      for its answer cuts the wait short. Only an idle wait is ever cut: never
//      once a decrypted response byte is available, and never a Check (it answers
//      within a round trip). The offset is not advanced, so anything Telegram held
//      is re-served by the next poll: at-least-once, nothing lost.
//   3. Pauses (tgIdleSleepMs): a waiting local turn ends the inter-cycle pause and
//      the poll-error backoff at once. They are slept in kTgIdleSliceMs slices,
//      checked between.
namespace nimbus::net {

// Slice length of the inter-cycle pause and the poll-error backoff: the longest a
// waiting local turn can sit in either before the loop notices it.
constexpr uint32_t kTgIdleSliceMs = 50;

// What one loop cycle does about Telegram.
enum class TgPoll : uint8_t {
  LongPoll,  // nothing local waiting: the normal long-poll
  Skip,      // a local turn waits: no poll this cycle, run the turn now
  Check,     // a local turn waits again right after a skip: Telegram's turn first,
             // as an immediate getUpdates (timeout 0), read whole
};

// Rule 1. The only state: whether the previous cycle skipped its poll.
class TgPollScheduler {
 public:
  // Called once per loop cycle, at its top. Never Skip twice running.
  TgPoll plan(bool localWaiting) {
    if (!localWaiting) {
      skippedLast_ = false;
      return TgPoll::LongPoll;
    }
    skippedLast_ = !skippedLast_;
    return skippedLast_ ? TgPoll::Skip : TgPoll::Check;
  }

 private:
  bool skippedLast_ = false;
};

// The getUpdates timeout (seconds) a planned poll asks for: a Check asks Telegram
// to answer at once; a long-poll keeps the loop's own timeout.
constexpr int tgPollTimeoutS(TgPoll plan, int longPollS) {
  return plan == TgPoll::Check ? 0 : longPollS;
}

// Rule 5 (lane E2-TLS1, engine 2): beside running agents the long poll lasts until one of them is asked again
// (JobEngine::msToNextLook), a second at least and `mostS` at most: with none to ask, or a provider that is asked slowly
// because it fails, it is as long as before. One connection at a time still: the poll's closes, the look's opens.
constexpr int tgPollBesideAgentsS(uint32_t lookInMs, int mostS) {
  if (lookInMs <= 1000) return 1;
  return lookInMs > (uint32_t)mostS * 1000u ? mostS : (int)((lookInMs + 999u) / 1000u);
}

// Rule 2: one pass of the wait for the first byte of a getUpdates response that
// asked for `timeoutS`.
enum class TgWait : uint8_t {
  Keep,    // nothing yet: sleep a tick and look again
  Read,    // the response has started: read it whole (never abandoned mid-response)
  GiveUp,  // the socket closed or the deadline passed: the caller's failure path
  Yield,   // give the idle long-poll up for the waiting local turn
};

// The checks run in this order so a response in progress always wins, and a dead
// socket or a passed deadline keeps the caller's existing failure path.
constexpr TgWait tgWaitStep(bool bytesReady, bool connected, bool pastDeadline,
                            bool localWaiting, int timeoutS) {
  if (bytesReady) return TgWait::Read;
  if (!connected || pastDeadline) return TgWait::GiveUp;
  if (localWaiting && timeoutS > 0) return TgWait::Yield;
  return TgWait::Keep;
}

// Lane E2-LAT3 (review T6), engine 2: a brief poll on a session kept open that ended with no status line is asked once more
// on a new one, as the link asks its own questions (tg_link.h): the server had closed it, nothing was answered, and
// getUpdates at the same offset changes nothing. A long poll is not: its session may well end while it waits.
constexpr bool askKeptPollAgain(bool kept, int timeoutS) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return kept && timeoutS == 0;
#else
  return (void)kept, (void)timeoutS, false;
#endif
}

// Rule 3: the next sleep of an idle pause of `pauseMs`, `elapsedMs` in. 0 ends the
// pause: its time is up, or a local turn is waiting.
constexpr uint32_t tgIdleSleepMs(bool localWaiting, uint32_t elapsedMs, uint32_t pauseMs) {
  if (localWaiting || elapsedMs >= pauseMs) return 0;
  return pauseMs - elapsedMs < kTgIdleSliceMs ? pauseMs - elapsedMs : kTgIdleSliceMs;
}

// Lane E2-FIX5: what ends an idle wait (rules 2 and 3) on engine 2: a waiting local turn, staged
// work, something staged from the web page for this task's next pass, or a quiesce (not running).
// From the page: a routine change (applied by the loops tick: a delete waited out up to a whole 30 s
// long-poll, and a restart meanwhile dropped it) and, lane E2-LAT2, a page's question to the turn
// task, Summarize now and Clear conversation. The next pass takes whatever it was, so nothing staged
// once ends two waits.
constexpr bool tgIdleEnds(bool localTurn, bool stagedWork, bool fromThePage, bool running) {
  return localTurn || stagedWork || fromThePage || !running;
}

// Rule 4 (lane E2-LAT2, engine 2): what the device does for itself after a turn (a photo's copy at the provider, lane
// E2-PHO3) waits until Telegram was asked once, at once and briefly: a message sent there during the turn is known to nobody
// before that, and goes first. One look a turn; a poll that failed counts, so nothing waits for a Telegram that is away.
class AfterTurnLook {
 public:
  void turnEnded() { owed_ = true; }
  void asked() { owed_ = false; }
  bool owed() const { return owed_; }
  TgPoll plan(TgPoll p) const { return owed_ && p == TgPoll::LongPoll ? TgPoll::Check : p; }

 private:
  bool owed_ = true;   // a start too: a resumed turn may have wanted a copy
};

// A person's message stands before whatever this task does for itself (a photo's copy and its deletion at the provider, the
// archive, an agent's report): a local one in the queue, however long it has been there; a held page; or one that may
// wait at Telegram, which was not asked since the last turn.
inline bool messageWaits(bool localQueued, bool pageHeld, bool telegramOn, const AfterTurnLook& look) {
  return localQueued || pageHeld || (telegramOn && look.owed());
}

}  // namespace nimbus::net
