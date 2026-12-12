#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/orch/tx/log.h"

// tx/card_files.h - the transcript's storage on a memory card (lane E2-DEV, the RB-I3 minimum):
// tx::TxFiles over a small card interface, so the device binding (src/agent/tx_store_device.cpp)
// and a host fake of the card run the same rules. Copied from the effect ring's CardFxFiles
// (src/agent/effect_ring_device.cpp) with three changes: the root is /mem/tx (every chat's folder
// and its b/ folder below it), a write creates every missing folder on its path, and a write is
// refused while the largest free internal block is under the card's memory floor (the card's
// bounce buffer and the TLS handshake share that memory).
//
// Each call is one card step under the card lock. A refusal answers false and never throws, so
// the log runs from RAM with no card (TxLog::open answers Io, appends NotStored). list() answers
// "no files" only on positive evidence that the folder is absent; a failure is never "empty". Nothing here
// cuts, drops or rewrites stored bytes: append only adds at the end, writeWhole replaces one whole
// file the log names (head.json.tmp), rename replaces its target (FAT cannot rename over a file:
// the target is removed first, as the TxFiles contract allows; a cut between the two leaves only
// head.json.tmp, which TxLog::open reads first).
namespace nimbus {
namespace orch {
namespace tx {

// The card, as the store needs it. Every path is absolute ("/mem/tx/...").
class CardOps {
 public:
  virtual ~CardOps() = default;
  virtual bool present() = 0;             // a card is mounted
  virtual bool mayWrite() = 0;            // this task may touch a file, no injected card fault
  virtual uint32_t largestInternal() = 0; // the largest free internal block, bytes
  virtual uint32_t nowMs() = 0;           // monotonic, for the hold times
  virtual void lock() = 0;                // the card lock (recursive)
  virtual void unlock() = 0;
  virtual bool exists(const std::string& path) = 0;
  virtual bool isDir(const std::string& path) = 0;
  virtual bool mkdir(const std::string& path) = 0;   // one level
  // Adds `len` bytes at the end (creates the file); the bytes written.
  virtual size_t append(const std::string& path, const char* data, size_t len) = 0;
  // false: no such file or a read error. Past the end: true with got = 0.
  virtual bool readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) = 0;
  virtual bool fileSize(const std::string& path, size_t& out) = 0;   // false: missing or a folder
  virtual size_t writeWhole(const std::string& path, const char* data, size_t len) = 0;   // bytes written
  virtual bool rename(const std::string& from, const std::string& to) = 0;   // `to` must not exist
  virtual bool remove(const std::string& path) = 0;
  // The bare names of the files (not folders) in an existing folder. false on any failure,
  // never a short listing.
  virtual bool listFiles(const std::string& dir, std::vector<std::string>& names) = 0;
  // The bare names of every entry (files and folders) of an existing folder. false on any
  // failure (a missing folder included), never a short listing: a name missing from a true
  // answer is positive evidence that the folder does not hold it (lane E2-STORE).
  virtual bool listNames(const std::string& dir, std::vector<std::string>& names) = 0;
  // Lane E2-Z72 (P-A): after each read, outside the card lock: the device yields its task one tick there, so a
  // long run of reads (a chat's boot, the recall at open, a search) lets the tasks below it on its core finish
  // what they hold. The default does nothing (the host, the tests).
  virtual void pace() {}
};

// The largest free internal block a card write needs left. Lane E2-BFIX1 (was 8 KB, lane E2-DEV):
// the owner's device runs every day with a largest internal block of 7 to 10 KB, so an 8 KB floor
// refused every transcript write there (bench E2-BENCH3: 39 refusals in one turn at 7,156 B, while
// the Telegram archive and the files store wrote to the same card at that heap). A write runs under
// the turn's PSRAM-first scope: the file's buffers come from PSRAM, and the SD driver bounces each
// sector through one 512 B DMA-capable internal block. 4 KB is the driver floor the card's own
// recovery uses (memory_subsystem.cpp kSetupMinDmaBlock), eight times that bounce; below it a
// refused item is held in RAM and written in order once the card takes a line (tx::TxLog::flushHeld).
inline constexpr uint32_t kCardWriteInternalFloor = 4096;

// The longest card-lock hold of each kind of call, and how many calls were refused. readTotalMs and
// readBytes add up every read and size call (lane E2-BENCH: the card time a turn's requests spend
// re-reading earlier results, which the longest hold alone does not show).
struct CardHolds {
  uint32_t appendMs = 0, wholeMs = 0, renameMs = 0, readMs = 0, listMs = 0;
  uint32_t appends = 0, wholes = 0, renames = 0, reads = 0;
  uint32_t refusedNoCard = 0, refusedFloor = 0, refusedTask = 0;
  uint32_t readTotalMs = 0, readBytes = 0;
};

class CardTxFiles : public TxFiles {
 public:
  // `root`: the one folder this store reaches (lane E2-SCHED: /mem/routines for the routine state files
  // and outboxes, beside the transcripts' /mem/tx).
  explicit CardTxFiles(CardOps& card, uint32_t floor = kCardWriteInternalFloor, std::string root = kTxRoot)
      : card_(card), floor_(floor), prefix_(std::move(root) + "/") {}
  // Lane E2-Z8 G61: a store whose segments roll at `roll` bytes (0: the log's kSegmentRollBytes).
  void setSegmentRoll(size_t roll) { roll_ = roll; }
  size_t segmentRollBytes() const override { return roll_ ? roll_ : kSegmentRollBytes; }

  bool append(const std::string& path, const char* data, size_t len) override {
    if (!writable(path)) return false;
    Hold h(card_, holds_.appendMs);
    ++holds_.appends;
    if (!makeParents(path)) return false;
    return card_.append(path, data, len) == len;
  }
  bool readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) override {
    got = 0;
    if (!inside(path) || !card_.present()) return false;
    bool ok = false;
    {
      Hold h(card_, holds_.readMs, &holds_.readTotalMs);
      ++holds_.reads;
      ok = card_.readAt(path, offset, buf, want, got);
      holds_.readBytes += static_cast<uint32_t>(got);
    }
    card_.pace();   // the lock is released: a chunk boundary of whatever reads
    return ok;
  }
  bool size(const std::string& path, size_t& out) override {
    if (!inside(path) || !card_.present()) return false;
    Hold h(card_, holds_.readMs, &holds_.readTotalMs);
    return card_.fileSize(path, out);
  }
  bool writeWhole(const std::string& path, const std::string& data) override {
    if (!writable(path)) return false;
    Hold h(card_, holds_.wholeMs);
    ++holds_.wholes;
    if (!makeParents(path)) return false;
    return card_.writeWhole(path, data.data(), data.size()) == data.size();
  }
  bool rename(const std::string& from, const std::string& to) override {
    if (!writable(from) || !inside(to)) return false;
    Hold h(card_, holds_.renameMs);
    ++holds_.renames;
    if (!card_.exists(from)) return false;
    if (card_.exists(to) && !card_.remove(to)) return false;
    return card_.rename(from, to);
  }
  bool remove(const std::string& path) override {
    if (!writable(path)) return false;
    Hold h(card_, holds_.wholeMs);
    return card_.remove(path);
  }
  // Three answers (lane E2-STORE, finding S1): the folder's files; true with no names only
  // when the folder is proven absent (its parent listed and does not hold the name, or the
  // parent is proven absent the same way); false when it cannot tell. An exists() that
  // answers false is not evidence: a bad read or a refused allocation answers false too.
  bool list(const std::string& dir, std::vector<std::string>& names) override {
    names.clear();
    if (!(inside(dir + "/") || dir + "/" == prefix_) || !card_.present()) return false;   // the root itself lists too
    Hold h(card_, holds_.listMs);
    if (card_.exists(dir)) {
      if (!card_.isDir(dir)) return false;
      if (card_.listFiles(dir, names)) return true;
      names.clear();
      return false;
    }
    return provenAbsent(dir);
  }

  const CardHolds& holds() const { return holds_; }
  void resetHolds() { holds_ = CardHolds{}; }

  // Inside the root (/mem/tx/ by default), no "..", no empty segment.
  bool inside(const std::string& path) const {
    if (path.rfind(prefix_, 0) != 0 || path.size() == prefix_.size()) return false;
    return path.find("/..") == std::string::npos && path.find("//") == std::string::npos;
  }

 private:
  // The lock for one call, and its hold time into the kind's maximum.
  struct Hold {
    Hold(CardOps& c, uint32_t& maxMs, uint32_t* totalMs = nullptr)
        : c_(c), max_(maxMs), total_(totalMs), t0_(c.nowMs()) { c_.lock(); }
    ~Hold() {
      c_.unlock();
      const uint32_t ms = c_.nowMs() - t0_;
      if (ms > max_) max_ = ms;
      if (total_) *total_ += ms;
    }
    CardOps& c_;
    uint32_t& max_;
    uint32_t* total_;
    uint32_t t0_;
  };

  // A write may run: inside the root, a card, a task that may touch a file, no injected card
  // fault, and the internal memory floor kept.
  bool writable(const std::string& path) {
    if (!inside(path)) return false;
    if (!card_.present()) return ++holds_.refusedNoCard, false;
    if (!card_.mayWrite()) return ++holds_.refusedTask, false;
    if (card_.largestInternal() < floor_) return ++holds_.refusedFloor, false;
    return true;
  }
  // `path` is not on the card: its parent listed whole and holds no such name, or the parent
  // is itself proven absent. Any failure on the way (the root's listing included) answers
  // false: cannot tell. The card lock held; at most one listing per level.
  bool provenAbsent(const std::string& path) {
    std::string at = path;
    std::vector<std::string> entries;
    for (;;) {   // a loop, not a recursion: one level up per pass (the tg_poll stack gate)
      const size_t slash = at.rfind('/');
      if (slash == std::string::npos || slash + 1 >= at.size()) return false;
      const std::string parent = slash == 0 ? std::string("/") : at.substr(0, slash);
      if (card_.listNames(parent, entries)) {
        const std::string name = at.substr(slash + 1);
        for (const std::string& e : entries)
          if (e == name) return false;   // there, yet exists() said no: cannot tell
        return true;
      }
      if (parent == "/" || card_.exists(parent)) return false;   // the parent is there: cannot tell
      at = parent;
    }
  }
  // Every folder from /mem down to the file's own (the card lock held).
  bool makeParents(const std::string& path) {
    const size_t last = path.rfind('/');
    if (last == std::string::npos || last == 0) return false;
    for (size_t at = path.find('/', 1); at != std::string::npos && at <= last; at = path.find('/', at + 1)) {
      const std::string dir = path.substr(0, at);
      if (card_.exists(dir)) {
        if (!card_.isDir(dir)) return false;
        continue;
      }
      if (!card_.mkdir(dir) && !card_.isDir(dir)) return false;
    }
    return true;
  }

  CardOps& card_;
  uint32_t floor_;
  std::string prefix_;
  size_t roll_ = 0;
  CardHolds holds_;
};

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
