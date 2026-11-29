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
//   - after kFailsToClose consecutive calls that fail or take longer than kSlowMs, the
//     latch CLOSES: every later call fails at once, without touching the bus;
//   - a card that never answered this boot is absent, not faulted (the absent paths
//     already handle it), so its failures do not count;
//   - while closed, one probe at most every kProbeEveryMs (the memory system's remount
//     on the Telegram task asks beginProbe(); the probe's calls pass, the first one that
//     fails closes the latch again at once), and a probe that answers OPENS it;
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

  enum class State : uint8_t { Open, Closed, Probing };

  State state() const { return state_; }
  bool usable() const { return state_ == State::Open; }
  bool admit() const { return state_ != State::Closed; }   // may this call reach the bus?
  bool heldUntilRestart() const { return held_; }
  bool answered() const { return answered_; }
  uint8_t fails() const { return fails_; }
  uint32_t closures() const { return closures_; }

  // The outcome of one call that reached the bus.
  void note(bool ok, uint32_t elapsedMs, uint32_t nowMs) {
    if (ok && elapsedMs <= kSlowMs) {
      answered_ = true;
      fails_ = 0;
      return;
    }
    if (state_ == State::Probing) { close(nowMs); return; }   // one failure ends a probe
    if (state_ != State::Open || !answered_) return;
    if (++fails_ >= kFailsToClose) close(nowMs);
  }

  bool probeDue(uint32_t nowMs) const {
    return state_ == State::Closed && !held_ && nowMs - lastProbeMs_ >= kProbeEveryMs;
  }
  bool beginProbe(uint32_t nowMs) {
    if (!probeDue(nowMs)) return false;
    state_ = State::Probing;
    lastProbeMs_ = nowMs;
    return true;
  }
  // The probe's verdict (the remount mounted and a write read back): open, or closed again.
  void endProbe(bool ok, uint32_t nowMs) {
    if (state_ != State::Probing) return;
    if (!ok) { close(nowMs); return; }
    state_ = State::Open;
    fails_ = 0;
  }
  void holdUntilRestart() { held_ = true; }

 private:
  void close(uint32_t nowMs) {
    if (state_ != State::Closed) closures_++;
    state_ = State::Closed;
    fails_ = 0;
    lastProbeMs_ = nowMs;   // the first probe waits a full interval
  }

  State state_ = State::Open;
  bool answered_ = false;
  bool held_ = false;
  uint8_t fails_ = 0;
  uint32_t closures_ = 0;
  uint32_t lastProbeMs_ = 0;
};

// ---- the device's one latch (thread-safe: the wraps run on every task) -----------

using Clock = uint32_t (*)();
using Sleep = void (*)(uint32_t ms);
using Op = bool (*)(void* ctx);   // one call on the bus; true when it succeeded

// Runs `op` unless the latch is closed, and notes its outcome. False: refused at once
// (the op did not run). The latch lock is never held while op runs.
bool gate(Op op, void* ctx, Clock now, Sleep sleep);

bool usable();
bool heldUntilRestart();
uint32_t closures();
bool probeDue(uint32_t nowMs);
bool beginProbe(uint32_t nowMs);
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
#endif

}  // namespace nimbus::card
