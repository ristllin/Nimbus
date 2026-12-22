#pragma once
#include <cstdint>
#include <mutex>

// spend_hold - when the figures of a running turn reach flash (lane E2-LAT2).
//
// A paid call is counted in RAM the moment it is billed, and every limit reads RAM. The files behind the counts
// (the usage ledger, its models and history, the limits file) were written after each paid call: before the reply for
// the reply check's own call, and again when the turn was filed, about 2 s each time on a board. While a turn runs
// they wait instead: each file is written once, when the turn ends, so a power cut loses the running turn's figures
// at most. A long turn does not run up an unwritten bill: once what is billed and not yet written passes
// kMaxUnsavedMicro, everything owed is written at once, the running turn's own rounds with it, so a device that
// crashes again and again cannot spend past its record.
//
// Outside a turn nothing waits. The policy only: src/agent/store.cpp and spend_ceiling_store.cpp own the files.
// Thread-safe (the web task bills embeddings while the turn task runs a turn).
namespace nimbus::orch {

class SpendHold {
 public:
  static constexpr uint64_t kMaxUnsavedMicro = 50000;   // 0.05 USD

  // A turn starts. Turns nest (a routine's run holds the chat turn it fires): the outermost one counts.
  void begin() {
    std::lock_guard<std::mutex> lk(mx_);
    ++depth_;
  }
  // A turn ended. True for the outermost one: the caller writes what is owed.
  bool end() {
    std::lock_guard<std::mutex> lk(mx_);
    if (depth_) --depth_;
    return depth_ == 0;
  }
  // Writes wait now.
  bool open() const {
    std::lock_guard<std::mutex> lk(mx_);
    return depth_ != 0;
  }
  // `micro` was billed and is in no file yet. True when the caller writes what is owed now.
  bool billed(uint64_t micro) {
    std::lock_guard<std::mutex> lk(mx_);
    if (!depth_) return false;
    unsaved_ += micro;
    return unsaved_ > kMaxUnsavedMicro;
  }
  // The running turn was filed as a whole: its rounds, billed one by one before, are in that total.
  void roundsFiled(uint64_t micro) {
    std::lock_guard<std::mutex> lk(mx_);
    unsaved_ -= micro < unsaved_ ? micro : unsaved_;
  }
  // The files say what RAM says.
  void written() {
    std::lock_guard<std::mutex> lk(mx_);
    unsaved_ = 0;
  }

 private:
  mutable std::mutex mx_;
  uint32_t depth_ = 0;
  uint64_t unsaved_ = 0;
};

}  // namespace nimbus::orch
