#pragma once
#include <cstdint>

// nimbus::card - the memory-card fault latch (lane E2-Z10, CUM-1012).
//
// Every card call of both engines passes one place: FatFs's five disk entry points
// (ff_disk_initialize/status/read/write/ioctl), which the build wraps at link time
// (platformio.ini sd_wrap_flags, src/sys/card_latch_wrap.cpp). The wraps call gate().
//
// A card that stopped answering made each call wait about 1.5 s for the driver's own
// timeouts (three tries of 500 ms), so setup took 180 s and a loop pass outlived the
// 8 s task watchdog on every boot. The latch bounds that:
//   - after kFailsToClose consecutive calls that fail or take longer than kSlowMs, or
//     kFailsToClose such failures inside kWindowMs whatever succeeded between them, the
//     latch CLOSES: every later call fails at once, without touching the bus;
//   - a card that never answered this boot is absent, not faulted (the absent paths
//     already handle it), so its failures do not count;
//   - while closed, probes back off: 5, 10, 20 and 40 s apart, then one every
//     kProbeEveryMs (the memory system's remount on the Telegram task asks beginProbe();
//     the Rescan SD button probes at once). The probe's calls pass, the first one that
//     fails closes the latch again at once, and a probe that answers OPENS it;
//   - holdUntilRestart(): the card faulted before the stores were open, so this boot
//     runs without it and no probe is made (re-opening it live could write a partly
//     loaded store over the card's own data).
//
// The question other code asks: usable() ("does the card answer now?"). The memory
// system folds it into agent::memory::haveSd(), the one call the engines use.
//
// The latch itself is portable and pure (a fake clock drives it in the host suite).

namespace nimbus::card {

class CardLatch {
 public:
  static constexpr uint8_t kFailsToClose = 3;
  static constexpr uint32_t kSlowMs = 1000;            // above the SD spec's 500 ms write busy
  static constexpr uint32_t kProbeEveryMs = 60u * 1000u;
  static constexpr uint32_t kWindowMs = 10u * 1000u;   // longer than the 8 s watchdog
  static constexpr uint8_t kBackoffSteps = 4;            // 5, 10, 20, 40 s, then kProbeEveryMs

  enum class State : uint8_t { Open, Closed, Probing };

  State state() const { return state_; }
  bool usable() const { return state_ == State::Open; }
  bool admit() const { return state_ != State::Closed; }   // may this call reach the bus?
  bool heldUntilRestart() const { return held_; }
  bool answered() const { return answered_; }
  uint8_t fails() const { return fails_; }
  uint32_t closures() const { return closures_; }
  // Lane E2-Z73 round 3: how many times the latch reopened after a probe that answered (the card mounted again):
  // what was learned of the card before (a span that would not read) may be stale since.
  uint32_t epoch() const { return opens_; }
  // Lane E2-Z75 (ruling 156 item 4): remounts that answered while the latch stayed open (the owner's Rescan SD, the
  // recovery's timed remount): the card may be another one, so what was learned of it is forgotten.
  uint32_t mounts() const { return mounts_; }
  void noteRemounted() { ++mounts_; }
  // Lane E2-F1 (ruling 216 item 5): a card answered since the last rescan began (the owner's Rescan SD, a lost
  // card's remount). answered() is this boot's (it decides whether failures count); this one is forgotten when a
  // rescan starts, so a slot emptied and rescanned reads as having no card, not as a card that does not open.
  bool answeredSinceRescan() const { return heard_; }
  void rescanStarts() { heard_ = false; }

  // The outcome of one call that reached the bus.
  void note(bool ok, uint32_t elapsedMs, uint32_t nowMs) {
    if (ok && elapsedMs <= kSlowMs) {
      answered_ = true;
      heard_ = true;
      fails_ = 0;
      return;
    }
    if (state_ == State::Probing) { close(nowMs); return; }   // one failure ends a probe
    if (state_ != State::Open || !answered_) return;
    // The window: the oldest of the last kFailsToClose failures, successes ignored.
    for (uint8_t i = kFailsToClose - 1; i > 0; i--) failAt_[i] = failAt_[i - 1];
    failAt_[0] = nowMs;
    if (windowFails_ < kFailsToClose) windowFails_++;
    const bool windowFull =
        windowFails_ >= kFailsToClose && nowMs - failAt_[kFailsToClose - 1] <= kWindowMs;
    if (++fails_ >= kFailsToClose || windowFull) close(nowMs);
  }

  // The wait before the next probe: 5 s after the latch closed, doubling to 40 s, then
  // kProbeEveryMs for a card that stays dead.
  uint32_t probeGapMs() const {
    return probes_ >= kBackoffSteps ? kProbeEveryMs : 5000u << probes_;
  }
  bool probeDue(uint32_t nowMs) const {
    return state_ == State::Closed && !held_ && nowMs - lastProbeMs_ >= probeGapMs();
  }
  // now: the owner's Rescan SD button, which probes at once whatever the schedule.
  bool beginProbe(uint32_t nowMs, bool now = false) {
    if (!(now ? state_ == State::Closed && !held_ : probeDue(nowMs))) return false;
    state_ = State::Probing;
    lastProbeMs_ = nowMs;
    if (probes_ < kBackoffSteps) probes_++;
    return true;
  }
  // The probe's verdict (the remount mounted and a write read back): open, or closed again.
  void endProbe(bool ok, uint32_t nowMs) {
    if (state_ != State::Probing) return;
    if (!ok) { close(nowMs); return; }
    state_ = State::Open;
    fails_ = 0;
    probes_ = 0;   // the next outage starts the schedule again at 5 s
    ++opens_;
  }
  void holdUntilRestart() { held_ = true; }
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
  // E2-Z63: the test seam FAULT sd on boot: this boot runs as one whose card stopped answering before memory opened.
  void heldFromBootForTest() {
    if (state_ != State::Closed) closures_++;
    state_ = State::Closed;
    held_ = true;
  }
#endif

 private:
  void close(uint32_t nowMs) {
    if (state_ != State::Closed) closures_++;
    state_ = State::Closed;
    fails_ = 0;
    windowFails_ = 0;
    lastProbeMs_ = nowMs;   // the next probe waits its gap from here
  }

  State state_ = State::Open;
  bool answered_ = false;
  bool heard_ = false;   // answered since the last rescanStarts()
  bool held_ = false;
  uint8_t fails_ = 0;
  uint32_t closures_ = 0;
  uint32_t opens_ = 0;
  uint32_t mounts_ = 0;
  uint32_t lastProbeMs_ = 0;
  uint8_t probes_ = 0;        // probes since the latch last opened (the backoff step)
  uint8_t windowFails_ = 0;   // failures recorded in failAt_ (up to kFailsToClose)
  uint32_t failAt_[kFailsToClose] = {};   // newest first
};

// ---- the device's one latch (thread-safe: the wraps run on every task) -----------

using Clock = uint32_t (*)();
using Sleep = void (*)(uint32_t ms);
using Op = bool (*)(void* ctx);   // one call on the bus; true when it succeeded

// Runs `op` unless the latch is closed, and notes its outcome. False: refused at once
// (the op did not run). The latch lock is never held while op runs.
bool gate(Op op, void* ctx, Clock now, Sleep sleep);

bool usable();
// E2-Z63 (board thirteen, R3-2): a planned restart or a deep sleep STOPS the gate: every later card call is refused at
// once without touching the driver (as a closed latch refuses), no probe reopens it; the calls inside the gate are
// counted, and waitIdle() waits for them to end within its bound. Nothing is torn down: a task still inside its own
// code gets the refused call's error, as on a closed latch. Only esp_restart() and esp_deep_sleep_start() follow, and
// neither returns, so the gate is never reopened.
void stop();
bool stopped();
uint32_t inFlight();
bool waitIdle(uint32_t ms, Clock now, Sleep sleep);   // true: no call in flight
bool heldUntilRestart();
uint32_t closures();
uint32_t epoch();   // lane E2-Z73 round 3: CardLatch::epoch()
uint32_t mounts();   // lane E2-Z75: CardLatch::mounts()
void noteRemounted();
void rescanStarts();   // lane E2-F1: CardLatch::rescanStarts()
bool probeDue(uint32_t nowMs);
bool beginProbe(uint32_t nowMs, bool now = false);
void endProbe(bool ok, uint32_t nowMs);
void holdUntilRestart();
CardLatch snapshot();
const char* stateName();   // "open" | "closed" | "probing" | "held" (console and logs)

// The test console's fault seam (FAULT sd): fail every call at once, or stall each for
// kStallMs and then fail (the bench incident). Test and host builds only: a product
// image has no injection at all.
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
enum class Inject : uint8_t { Off, Fail, Stall };
static constexpr uint32_t kStallMs = 1500;
void setInject(Inject m);
Inject inject();
void resetForTest();   // host suite only: a fresh latch
void heldFromBootForTest();   // E2-Z63: FAULT sd on boot (test images): the card held from boot, before memory opens
#endif

}  // namespace nimbus::card
