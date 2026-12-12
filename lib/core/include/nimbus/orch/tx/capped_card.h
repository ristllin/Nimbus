#pragma once
#include <cstddef>
#include <string>
#include <vector>

#include "nimbus/orch/tx/card_files.h"

// capped_card.h - a store with a byte cap over one flat folder (lane E2-Z5 G13, ruling 130 item 6): the
// internal-flash tier of a device with no card keeps its routine state files and outboxes in at most
// `cap` bytes. Every call goes to `inner`; a write that would take the folder's files past the cap is
// refused (0 bytes written), so the caller sees a refused write, never a cut file. Portable, host-tested.
namespace nimbus {
namespace orch {
namespace tx {

class CappedCard : public CardOps {
 public:
  CappedCard(CardOps& inner, std::string root, size_t cap) : in_(inner), root_(std::move(root)), cap_(cap) {}

  bool present() override { return in_.present(); }
  bool mayWrite() override { return in_.mayWrite(); }
  uint32_t largestInternal() override { return in_.largestInternal(); }
  uint32_t nowMs() override { return in_.nowMs(); }
  void lock() override { in_.lock(); }
  void unlock() override { in_.unlock(); }
  void pace() override { in_.pace(); }   // lane E2-Z72 closing round: the reads under it yield too
  bool exists(const std::string& p) override { return in_.exists(p); }
  bool isDir(const std::string& p) override { return in_.isDir(p); }
  bool mkdir(const std::string& p) override { return in_.mkdir(p); }
  size_t append(const std::string& p, const char* d, size_t n) override {
    return fits(p, sizeOf(p) + n) ? in_.append(p, d, n) : 0;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    return in_.readAt(p, off, buf, want, got);
  }
  bool fileSize(const std::string& p, size_t& out) override { return in_.fileSize(p, out); }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override { return fits(p, n) ? in_.writeWhole(p, d, n) : 0; }
  bool rename(const std::string& a, const std::string& b) override { return in_.rename(a, b); }
  bool remove(const std::string& p) override { return in_.remove(p); }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override { return in_.listFiles(dir, names); }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override { return in_.listNames(dir, names); }

  // The bytes the folder's files hold now (0 when it cannot be listed).
  size_t used() {
    std::vector<std::string> names;
    if (!in_.listFiles(root_, names)) return 0;
    size_t total = 0;
    for (const std::string& n : names) total += sizeOf(root_ + "/" + n);
    return total;
  }

 private:
  size_t sizeOf(const std::string& p) {
    size_t n = 0;
    return in_.fileSize(p, n) ? n : 0;
  }
  // `path` holding `after` bytes keeps the folder within the cap (an unlistable folder refuses).
  bool fits(const std::string& path, size_t after) {
    std::vector<std::string> names;
    if (!in_.listFiles(root_, names) && in_.isDir(root_)) return false;
    const size_t all = used(), mine = sizeOf(path);
    const size_t others = all >= mine ? all - mine : all;
    return after <= cap_ && others <= cap_ - after;
  }

  CardOps& in_;
  std::string root_;
  size_t cap_;
};

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
