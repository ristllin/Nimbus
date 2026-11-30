#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "nimbus/orch/tx/card_files.h"

// flash_tier.h - the conversation's internal-flash tier of a device with no card (lane E2-Z8, gap G61;
// ruling 130 item 6): every chat's transcript folder (/mem/tx/<chatKey>/) and its /clear number file
// in at most `cap` bytes (384 KB on the device). A write that would take the tier past the cap first
// lets the oldest summarised content leave: a whole segment (seg-N.jsonl) whose number is below the
// segment its chat's head.json names as thru_seg (everything in it is inside that chat's summary), the
// lowest number of the conversation holding the most bytes first. The open segment, the head, the
// bulk payloads and anything a summary does not cover never leave. When nothing summarised is left,
// the write is refused whole (0 bytes written): the log keeps the item in RAM, NotStored, and says so.
// What left is counted (evicted(), evictions()) so the device can tell the person. Portable,
// host-tested (test_tx_card_files).
namespace nimbus {
namespace orch {
namespace tx {

class FlashTier : public CardOps {
 public:
  FlashTier(CardOps& inner, std::string root, size_t cap) : in_(inner), root_(std::move(root)), cap_(cap) {}

  bool present() override { return in_.present(); }
  bool mayWrite() override { return in_.mayWrite(); }
  uint32_t largestInternal() override { return in_.largestInternal(); }
  uint32_t nowMs() override { return in_.nowMs(); }
  void lock() override { in_.lock(); }
  void unlock() override { in_.unlock(); }
  bool exists(const std::string& p) override { return in_.exists(p); }
  bool isDir(const std::string& p) override { return in_.isDir(p); }
  bool mkdir(const std::string& p) override { return in_.mkdir(p); }
  size_t append(const std::string& p, const char* d, size_t n) override {
    if (!room(sizeOf(p) + n, p)) return 0;
    const size_t w = in_.append(p, d, n);
    used_ += w;
    return w;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    return in_.readAt(p, off, buf, want, got);
  }
  bool fileSize(const std::string& p, size_t& out) override { return in_.fileSize(p, out); }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    const size_t old = sizeOf(p);
    if (!room(n, p)) return 0;
    const size_t w = in_.writeWhole(p, d, n);
    used_ = used_ + w >= old ? used_ + w - old : 0;
    return w;
  }
  bool rename(const std::string& a, const std::string& b) override { return in_.rename(a, b); }
  bool remove(const std::string& p) override {
    const size_t n = sizeOf(p);
    if (!in_.remove(p)) return false;
    used_ = used_ >= n ? used_ - n : 0;
    return true;
  }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override { return in_.listFiles(dir, names); }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override { return in_.listNames(dir, names); }

  // The bytes the tier holds (walked once, then kept up to date); false when it cannot be read.
  bool used(size_t& out) {
    if (!known_ && !walk(out)) return false;
    known_ = true;
    out = used_;
    return true;
  }
  uint64_t evicted() const { return evicted_; }      // summarised bytes that left since boot
  uint32_t evictions() const { return evictions_; }  // segments that left since boot

 private:
  size_t sizeOf(const std::string& p) {
    size_t n = 0;
    return in_.fileSize(p, n) ? n : 0;
  }
  // `path` holding `after` bytes fits the cap, once summarised segments left if they must.
  bool room(size_t after, const std::string& path) {
    size_t all = 0;
    if (!used(all)) return false;   // an unreadable tier refuses: never written past the cap
    for (;;) {
      const size_t mine = sizeOf(path), others = all >= mine ? all - mine : 0;
      if (after <= cap_ && others <= cap_ - after) return true;
      if (!evictOne()) return false;
      all = used_;
    }
  }
  static bool segNumber(const std::string& name, uint32_t& n) {
    if (name.size() != 16 || name.compare(0, 4, "seg-") != 0 || name.compare(10, 6, ".jsonl") != 0) return false;
    n = (uint32_t)std::strtoul(name.substr(4, 6).c_str(), nullptr, 10);
    return n > 0;
  }
  // thru_seg of a chat's head.json; 0 when it cannot be read (nothing of that chat leaves).
  uint32_t thruSeg(const std::string& dir) {
    const std::string p = dir + "/head.json";
    size_t n = 0;
    if (!in_.fileSize(p, n) || n == 0 || n > 4096) return 0;
    std::string text(n, '\0');
    size_t got = 0;
    if (!in_.readAt(p, 0, &text[0], n, got) || got != n) return 0;
    const size_t at = text.find("\"thru_seg\":");
    return at == std::string::npos ? 0 : (uint32_t)std::strtoul(text.c_str() + at + 11, nullptr, 10);
  }
  struct Pick {
    std::string path;
    size_t bytes = 0;
    size_t chatBytes = 0;
    bool any = false;
  };
  void consider(const std::string& dir, Pick& best) {
    std::vector<std::string> names;
    if (!in_.listFiles(dir, names)) return;
    const uint32_t thru = thruSeg(dir);
    size_t chat = 0, low = 0;
    uint32_t lowN = 0;
    for (const std::string& f : names) {
      const size_t b = sizeOf(dir + "/" + f);
      chat += b;
      uint32_t n = 0;
      if (segNumber(f, n) && n < thru && (!lowN || n < lowN)) lowN = n, low = b;
    }
    if (!lowN || (best.any && chat <= best.chatBytes)) return;
    char name[20];
    std::snprintf(name, sizeof name, "/seg-%06u.jsonl", (unsigned)lowN);
    best.path = dir + name;
    best.bytes = low;
    best.chatBytes = chat;
    best.any = true;
  }
  bool evictOne() {
    std::vector<std::string> chats;
    if (!in_.listNames(root_, chats)) return false;
    Pick best;
    for (const std::string& c : chats)
      if (in_.isDir(root_ + "/" + c)) consider(root_ + "/" + c, best);
    if (!best.any || !remove(best.path)) return false;
    evicted_ += best.bytes;
    ++evictions_;
    return true;
  }
  // Every file under the root, one folder level of chats and their b/ folder.
  bool walkDir(const std::string& dir, int depth, size_t& total) {
    std::vector<std::string> names;
    if (!in_.listNames(dir, names)) return false;
    for (const std::string& n : names) {
      const std::string p = dir + "/" + n;
      if (in_.isDir(p)) {
        if (depth < 2 && !walkDir(p, depth + 1, total)) return false;
      } else {
        total += sizeOf(p);
      }
    }
    return true;
  }
  bool walk(size_t& out) {
    size_t total = 0;
    if (!in_.isDir(root_)) {   // nothing stored yet
      used_ = out = 0;
      return true;
    }
    if (!walkDir(root_, 0, total)) return false;
    used_ = out = total;
    return true;
  }

  CardOps& in_;
  std::string root_;
  size_t cap_;
  size_t used_ = 0;
  bool known_ = false;
  uint64_t evicted_ = 0;
  uint32_t evictions_ = 0;
};

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
