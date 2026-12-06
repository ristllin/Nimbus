#pragma once
#include <cstdint>

// nimbus::card::Recovery - the card recovery of SPI-card boards (lane E2-Z57, CUM-1012).
//
// A no-name card on the bench (CID product name "asdfg", serial 18) reached a state where, after every write that
// it accepted, it sent no data for any read until it was initialized again (CMD0, CMD8, ACMD41). The framework's SPI
// driver never initializes a card again by itself, so its reads failed after 1.5 s each, the latch closed and the
// boot ran without the card. A hand init after each write made the whole boot, a turn and its recall work on that
// card (lanes/E2-Z57/PROGRESS.md, "Limp mode experiment").
//
// The decision, from the sequence of the card's DATA calls (a status or control call is no data call: the wedged
// card still answers CMD13, so those calls neither start nor end the pattern):
//   - a read that fails right after a write that returned OK, while the latch is open and recovery is off: run the
//     hand init now and retry that read ONCE;
//   - both passed: recovery is ON until the restart, and from then every write that returned OK is followed by a
//     hand init (the card never sees a read in the wedged state again);
//   - either failed: nothing differs from before (the latch counts the read's failure);
//   - a healthy card never meets the trigger, so it never sees a hand init.
// Pure and portable: the device's wrap (src/sys/card_latch_wrap.cpp) feeds it; the host suite drives it.

namespace nimbus::card {

class Recovery {
 public:
  // A write call returned; true: a hand init is due now (recovery is on and the write returned OK).
  bool afterWrite(bool ok) {
    lastOkWrite_ = ok;
    if (!(ok && on_)) return false;
    inits_++;
    return true;
  }
  // A read call returned OK.
  void readOk() { lastOkWrite_ = false; }
  // A read call failed; true: run the hand init and retry this read once (then report with retried()).
  bool readFailed(bool latchOpen) {
    const bool due = lastOkWrite_ && latchOpen && !on_;
    lastOkWrite_ = false;
    return due;
  }
  // The hand init's and the retry's outcome after readFailed() said so.
  void retried(bool initOk, bool retryOk) {
    retries_++;
    inits_++;
    if (!initOk) initFails_++;
    if (initOk && retryOk) {
      on_ = true;
      noticeDue_ = true;
    }
  }
  // An init that recovery ran after a write did not see the card ready again (counted, nothing else changes).
  void initFailed() { initFails_++; }

  bool on() const { return on_; }
  uint32_t inits() const { return inits_; }
  uint32_t retries() const { return retries_; }
  uint32_t initFails() const { return initFails_; }
  // The owner's one notice per boot that recovery is on.
  bool noticeDue() const { return noticeDue_; }
  void noticeTaken() { noticeDue_ = false; }

 private:
  bool on_ = false;
  bool lastOkWrite_ = false;
  bool noticeDue_ = false;
  uint32_t inits_ = 0;
  uint32_t retries_ = 0;
  uint32_t initFails_ = 0;
};

// One read call's whole path: the read; on a failure recovery takes, the hand init and one retry. Returns the call's
// result; recovered: the retry passed (the latch then notes the call as a quick success: markRecovered()).
template <class Read, class Init>
bool readThrough(Recovery& r, Read read, Init init, bool latchOpen, bool& recovered) {
  recovered = false;
  if (read()) {
    r.readOk();
    return true;
  }
  if (!r.readFailed(latchOpen)) return false;
  const bool initOk = init();
  const bool ok = initOk && read();
  r.retried(initOk, ok);
  recovered = ok;
  return ok;
}

// One write call's whole path: the write, then the hand init when recovery is on and the write returned OK.
template <class Write, class Init>
bool writeThrough(Recovery& r, Write write, Init init) {
  const bool ok = write();
  if (r.afterWrite(ok) && !init()) r.initFailed();
  return ok;
}

// The test seam that imitates the card (FAULT sd wedge): after a write that returned OK every read fails until a
// hand init has run. Test and host builds only.
class WedgeSeam {
 public:
  void set(bool on) { on_ = on; wedged_ = false; }
  bool active() const { return on_; }
  void afterWrite(bool ok) { if (on_ && ok) wedged_ = true; }
  bool readFails() const { return on_ && wedged_; }
  void handInit() { wedged_ = false; }

 private:
  bool on_ = false;
  bool wedged_ = false;
};

}  // namespace nimbus::card
