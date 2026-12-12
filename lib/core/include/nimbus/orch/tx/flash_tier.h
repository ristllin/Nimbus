#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "nimbus/orch/tx/card_files.h"

// flash_tier.h - the conversation's internal-flash tier of a device with no card (lane E2-Z8, gap G61;
// ruling 130 item 6): every chat's transcript folder (/mem/tx/<chatKey>/) and its /clear number file
// in at most `cap` bytes (384 KB on the device). A write that would take the tier past the cap first
// lets the oldest summarised content leave: a whole segment (seg-N.jsonl) whose number is below the
// segment its chat's head.json names as thru_seg (everything in it is inside that chat's summary), the
// lowest number of the conversation holding the most bytes first.
// Lane E2-Z15 (review of wave 3, HIGH): a conversation /clear closed is never summarised again, so it is
// the first to leave, whole and oldest first (a folder <chat>_c<n> whose n is below the number in
// <chat>.gen, or the bare <chat> once that number is above 0): its segments lowest first, then its other
// files and its bulk payloads. Only then the live chats' summarised segments, and last the live chats'
// oldest bulk payloads (the stored turn keeps its stub; view says the payload is gone). The open segment,
// the head, the .gen files and the file being written never leave. Only when none of these is left is a
// write refused whole (0 bytes written): the log keeps the item in RAM, NotStored, and says so. What
// left is counted (evicted(), evictions(), closedEvictions()) so the device can tell the person.
// Portable, host-tested (test_tx_card_files).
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
  void pace() override { in_.pace(); }   // lane E2-Z72 closing round: the reads under it yield too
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
  // Lane E2-Z22: the bytes still free under the cap (0 when the tier cannot be read or is over it). E2STATE?
  // printed evicted() as "left", which read 0 while the tier held 307,163 of 393,216 B.
  size_t left() {
    size_t u = 0;
    return used(u) && u < cap_ ? cap_ - u : 0;
  }
  size_t cap() const { return cap_; }
  uint64_t evicted() const { return evicted_; }      // summarised bytes that left since boot
  uint32_t evictions() const { return evictions_; }  // files that left since boot
  uint32_t closedEvictions() const { return closedEvictions_; }   // of them, files of closed conversations
  uint64_t closedEvicted() const { return closedEvicted_; }        // and their bytes
  // E2-Z24 (review item 3): of them, the bulk payloads (attachments, long tool results) of live conversations: a
  // payload is named by its turn and the tier cannot tell whether that turn is summarised, so these are counted
  // apart and the person is told that attachments left, never that only summarised history did.
  uint32_t bulkEvictions() const { return bulkEvictions_; }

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
      if (!evictOne(path)) return false;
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
  // The /clear number of `chat` (<chat>.gen, or its whole temp); 0 when none can be read.
  uint32_t genOf(const std::string& chat) {
    for (const char* ext : {".gen.tmp", ".gen"}) {
      char buf[16] = {0};
      size_t got = 0;
      if (in_.readAt(root_ + "/" + chat + ext, 0, buf, sizeof buf - 1, got) && got && buf[got - 1] == '\n')
        return (uint32_t)std::strtoul(buf, nullptr, 10);
    }
    return 0;
  }
  // A folder of a conversation /clear closed: its number (0 for the bare first one); false: live.
  bool closedNumber(const std::string& name, std::map<std::string, uint32_t>& gens, uint32_t& n) {
    std::string base = name;
    n = 0;
    const size_t at = name.rfind("_c");
    if (at != std::string::npos && at + 2 < name.size() &&
        name.find_first_not_of("0123456789", at + 2) == std::string::npos) {
      base = name.substr(0, at);
      n = (uint32_t)std::strtoul(name.c_str() + at + 2, nullptr, 10);
    }
    auto it = gens.find(base);
    if (it == gens.end()) it = gens.emplace(base, genOf(base)).first;
    return n < it->second;
  }
  // One file of a closed folder: its lowest segment, else any other file, else a bulk payload ("": empty).
  std::string closedFile(const std::string& dir) {
    std::vector<std::string> names;
    if (!in_.listFiles(dir, names)) return std::string();
    uint32_t low = 0;
    for (const std::string& f : names) {
      uint32_t n = 0;
      if (segNumber(f, n) && (!low || n < low)) low = n;
    }
    char seg[20];
    std::snprintf(seg, sizeof seg, "/seg-%06u.jsonl", (unsigned)low);
    if (low) return dir + seg;
    if (!names.empty()) return dir + "/" + names.front();
    std::vector<std::string> bulk;
    return in_.listFiles(dir + "/b", bulk) && !bulk.empty() ? dir + "/b/" + bulk.front() : std::string();
  }
  // The oldest closed conversation's next file ("": none closed holds a file).
  std::string closedVictim(const std::vector<std::string>& chats) {
    std::map<std::string, uint32_t> gens;
    std::vector<std::pair<uint32_t, std::string>> closed;
    for (const std::string& c : chats) {
      uint32_t n = 0;
      if (in_.isDir(root_ + "/" + c) && closedNumber(c, gens, n)) closed.emplace_back(n, c);
    }
    std::sort(closed.begin(), closed.end());
    for (const auto& c : closed) {
      const std::string f = closedFile(root_ + "/" + c.second);
      if (!f.empty()) return f;
    }
    return std::string();
  }
  // A live bulk payload, not `skip` ("": none): from the chat whose payloads take the most bytes, its oldest turn's
  // (as consider() picks segments). A payload's name is its chat's turn number, so turns are never compared across
  // chats (E2-Z24 review item 3: a minute-old payload of a quiet chat no longer goes before a busy chat's old one).
  std::string bulkVictim(const std::vector<std::string>& chats, const std::string& skip) {
    std::string best;
    size_t bestBytes = 0;
    for (const std::string& c : chats) {
      std::vector<std::string> names;
      const std::string dir = root_ + "/" + c + "/b";
      if (!in_.listFiles(dir, names)) continue;
      std::string low;
      unsigned long lowTurn = 0;
      size_t bytes = 0;
      for (const std::string& f : names) {
        bytes += sizeOf(dir + "/" + f);
        const unsigned long t = std::strtoul(f.c_str(), nullptr, 10);
        if (dir + "/" + f != skip && (low.empty() || t < lowTurn)) low = dir + "/" + f, lowTurn = t;
      }
      if (!low.empty() && (best.empty() || bytes > bestBytes)) best = low, bestBytes = bytes;
    }
    return best;
  }
  bool drop(const std::string& path, bool closed) {
    const size_t n = sizeOf(path);
    if (path.empty() || !remove(path)) return false;
    evicted_ += n;
    ++evictions_;
    if (closed) ++closedEvictions_, closedEvicted_ += n;
    return true;
  }
  bool evictOne(const std::string& writing) {
    std::vector<std::string> chats;
    if (!in_.listNames(root_, chats)) return false;
    const std::string closed = closedVictim(chats);
    if (!closed.empty() && closed != writing) return drop(closed, true);
    Pick best;
    for (const std::string& c : chats)
      if (in_.isDir(root_ + "/" + c)) consider(root_ + "/" + c, best);
    if (best.any && best.path != writing) return drop(best.path, false);
    if (!drop(bulkVictim(chats, writing), false)) return false;
    ++bulkEvictions_;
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
  uint32_t closedEvictions_ = 0;
  uint32_t bulkEvictions_ = 0;
  uint64_t closedEvicted_ = 0;
};

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
