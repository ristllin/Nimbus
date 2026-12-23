// test_tx_card_files - the transcript's card store (lane E2-DEV, nimbus/orch/tx/card_files.h) over a
// fake card with a FAT card's rules: a file needs its folder, rename does not replace an existing
// target, a folder listing shows folders too. Pins what the device binding promises the log:
//   - a write creates every missing folder on its path (/mem, /mem/tx, the chat, its b/);
//   - no card, a task that may not touch a file, or the internal memory floor: every write is
//     refused (false), nothing is written, and the refusal is counted;
//   - rename replaces its target (removed first, as the TxFiles contract allows);
//   - list of a missing folder is true with no names only when its parent listed whole without
//     it; an exists() or a listing that fails is false (cannot tell), never "empty" (lane
//     E2-STORE, finding S1); names are bare and folders are skipped;
//   - nothing outside /mem/tx is read or written;
//   - the card lock is held for every call and released after it, and each kind's longest hold
//     is kept;
//   - a TxLog over it gives back after a reopen what it stored (the restart the bench proves).
#include <cstdio>
#include <unity.h>

#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nimbus/orch/tx/arena.h"
#include "nimbus/orch/tx/card_files.h"
#include "nimbus/orch/tx/flash_tier.h"
#include "nimbus/orch/tx/capped_card.h"
#include "nimbus/harness/plain/flash_carry.h"
#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tx/log.h"

namespace tx = nimbus::orch::tx;

namespace {

class FakeCard : public tx::CardOps {
 public:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs{"/"};
  bool card = true, task = true;
  uint32_t largest = 64 * 1024;
  uint32_t ms = 0, stepMs = 3;   // every card call takes stepMs of virtual time
  int depth = 0, maxDepth = 0, locks = 0, calls = 0;
  int failExists = 0;            // the next N exists() calls answer false (a bad read, a refused allocation)
  bool failListNames = false;    // every listNames() fails
  std::string failAppend;        // E2-Z24: an append to this path is refused (a short card write)
  std::string failWrite;         // E2-Z37: a whole write of this path is refused (the conversation number's temp)
  std::string failRemove;        // E2-Z44: a removal of this path is refused once (a flash removal that fails)

  bool present() override { return card; }
  bool mayWrite() override { return task; }
  uint32_t largestInternal() override { return largest; }
  uint32_t nowMs() override { return ms; }
  void lock() override {
    ++depth;
    ++locks;
    if (depth > maxDepth) maxDepth = depth;
  }
  void unlock() override { --depth; }
  bool exists(const std::string& p) override {
    step();
    if (failExists > 0) return --failExists, false;
    return files.count(p) || dirs.count(p);
  }
  bool isDir(const std::string& p) override { return step() && dirs.count(p); }
  bool mkdir(const std::string& p) override {
    step();
    if (!dirs.count(parent(p)) || files.count(p)) return false;
    return dirs.insert(p).second;
  }
  size_t append(const std::string& p, const char* d, size_t n) override {
    step();
    if (!dirs.count(parent(p)) || dirs.count(p) || p == failAppend) return 0;
    files[p].append(d, n);
    return n;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    step();
    got = 0;
    auto it = files.find(p);
    if (it == files.end()) return false;
    if (off >= it->second.size()) return true;
    got = it->second.copy(buf, want, off);
    return true;
  }
  bool fileSize(const std::string& p, size_t& out) override {
    step();
    auto it = files.find(p);
    if (it == files.end()) return false;
    out = it->second.size();
    return true;
  }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    step();
    if (!dirs.count(parent(p)) || p == failWrite) return 0;
    files[p].assign(d, n);
    return n;
  }
  bool rename(const std::string& from, const std::string& to) override {
    step();
    if (files.count(to) || !files.count(from)) return false;   // FAT: never over an existing file
    files[to] = files[from];
    files.erase(from);
    return true;
  }
  bool remove(const std::string& p) override {
    step();
    if (p == failRemove) return failRemove.clear(), false;
    return files.erase(p) > 0;
  }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    step();
    const std::string pre = dir + "/";
    for (const auto& kv : files)
      if (kv.first.rfind(pre, 0) == 0 && kv.first.find('/', pre.size()) == std::string::npos)
        names.push_back(kv.first.substr(pre.size()));
    return true;
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {
    step();
    names.clear();
    if (failListNames || !dirs.count(dir)) return false;
    const std::string pre = dir == "/" ? std::string("/") : dir + "/";
    auto child = [&](const std::string& p) {
      if (p.size() > pre.size() && p.rfind(pre, 0) == 0 && p.find('/', pre.size()) == std::string::npos)
        names.push_back(p.substr(pre.size()));
    };
    for (const auto& kv : files) child(kv.first);
    for (const std::string& d : dirs) child(d);
    return true;
  }

 private:
  bool step() {
    TEST_ASSERT_TRUE_MESSAGE(depth > 0, "every card step runs under the card lock");
    ms += stepMs;
    ++calls;
    return true;
  }
  static std::string parent(const std::string& p) {
    const size_t s = p.rfind('/');
    return s == 0 ? "/" : p.substr(0, s);
  }
};

}  // namespace

void setUp() {}
void tearDown() {}

static void test_a_write_creates_every_missing_folder() {
  FakeCard c;
  tx::CardTxFiles f(c);
  TEST_ASSERT_TRUE(f.append("/mem/tx/123/b/7.txb", "abc", 3));
  TEST_ASSERT_TRUE(c.dirs.count("/mem") && c.dirs.count("/mem/tx") && c.dirs.count("/mem/tx/123") &&
                   c.dirs.count("/mem/tx/123/b"));
  TEST_ASSERT_EQUAL_STRING("abc", c.files["/mem/tx/123/b/7.txb"].c_str());
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/head.json.tmp", "{}\n"));
  TEST_ASSERT_TRUE(c.dirs.count("/mem/tx/web"));
  TEST_ASSERT_TRUE(f.append("/mem/tx/123/b/7.txb", "de", 2));
  TEST_ASSERT_EQUAL_STRING("abcde", c.files["/mem/tx/123/b/7.txb"].c_str());   // append only adds at the end
  TEST_ASSERT_EQUAL(0, c.depth);
}

static void test_refusals_write_nothing_and_are_counted() {
  FakeCard c;
  tx::CardTxFiles f(c);
  c.card = false;
  TEST_ASSERT_FALSE(f.append("/mem/tx/1/seg-000001.jsonl", "x", 1));
  TEST_ASSERT_FALSE(f.writeWhole("/mem/tx/1/head.json", "x"));
  size_t n = 0, got = 0;
  char buf[4];
  TEST_ASSERT_FALSE(f.size("/mem/tx/1/head.json", n));
  TEST_ASSERT_FALSE(f.readAt("/mem/tx/1/head.json", 0, buf, 4, got));
  std::vector<std::string> names;
  TEST_ASSERT_FALSE(f.list("/mem/tx/1", names));   // no card: Io, the log runs from RAM
  c.card = true;
  c.task = false;
  TEST_ASSERT_FALSE(f.append("/mem/tx/1/seg-000001.jsonl", "x", 1));
  c.task = true;
  c.largest = tx::kCardWriteInternalFloor - 1;
  TEST_ASSERT_FALSE(f.append("/mem/tx/1/seg-000001.jsonl", "x", 1));
  TEST_ASSERT_FALSE(f.rename("/mem/tx/1/a", "/mem/tx/1/b"));
  TEST_ASSERT_TRUE(c.files.empty());
  TEST_ASSERT_EQUAL(1, (int)c.dirs.size());   // not even a folder
  TEST_ASSERT_EQUAL(2u, f.holds().refusedNoCard);
  TEST_ASSERT_EQUAL(1u, f.holds().refusedTask);
  TEST_ASSERT_EQUAL(2u, f.holds().refusedFloor);
  c.largest = tx::kCardWriteInternalFloor;   // at the floor: allowed
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/seg-000001.jsonl", "x", 1));
  // E2-BFIX1: the owner's everyday heap (largest internal block 7,156 B on the bench) writes.
  c.largest = 7156;
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/seg-000001.jsonl", "y", 1));
  TEST_ASSERT_EQUAL(2u, f.holds().refusedFloor);
}

static void test_rename_replaces_its_target() {
  FakeCard c;
  tx::CardTxFiles f(c);
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/1/head.json", "old"));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/1/head.json.tmp", "new"));
  TEST_ASSERT_TRUE(f.rename("/mem/tx/1/head.json.tmp", "/mem/tx/1/head.json"));
  TEST_ASSERT_EQUAL_STRING("new", c.files["/mem/tx/1/head.json"].c_str());
  TEST_ASSERT_EQUAL(0, (int)c.files.count("/mem/tx/1/head.json.tmp"));
  TEST_ASSERT_FALSE(f.rename("/mem/tx/1/missing", "/mem/tx/1/head.json"));
  TEST_ASSERT_EQUAL_STRING("new", c.files["/mem/tx/1/head.json"].c_str());   // a missing source removes nothing
}

static void test_list_is_bare_names_and_a_missing_folder_is_empty() {
  FakeCard c;
  tx::CardTxFiles f(c);
  std::vector<std::string> names{"stale"};
  TEST_ASSERT_TRUE(f.list("/mem/tx/9", names));
  TEST_ASSERT_TRUE(names.empty());
  TEST_ASSERT_TRUE(f.append("/mem/tx/9/seg-000001.jsonl", "a\n", 2));
  TEST_ASSERT_TRUE(f.append("/mem/tx/9/b/1.txb", "b", 1));
  TEST_ASSERT_TRUE(f.list("/mem/tx/9", names));
  TEST_ASSERT_EQUAL(1, (int)names.size());
  TEST_ASSERT_EQUAL_STRING("seg-000001.jsonl", names[0].c_str());
  TEST_ASSERT_TRUE(f.list("/mem/tx/9/b", names));
  TEST_ASSERT_EQUAL_STRING("1.txb", names[0].c_str());
}

static void test_nothing_outside_the_root() {
  FakeCard c;
  tx::CardTxFiles f(c);
  for (const char* p : {"/mem/fx/a", "/data/x", "/mem/tx", "/mem/tx/", "/mem/tx/1/../../x", "/mem/tx//x", "mem/tx/1/a"}) {
    TEST_ASSERT_FALSE_MESSAGE(f.append(p, "x", 1), p);
    TEST_ASSERT_FALSE_MESSAGE(f.writeWhole(p, "x"), p);
  }
  TEST_ASSERT_FALSE(f.rename("/mem/tx/1/a", "/data/a"));
  std::vector<std::string> names;
  TEST_ASSERT_FALSE(f.list("/mem/fx", names));
  TEST_ASSERT_TRUE(c.files.empty());
  TEST_ASSERT_EQUAL(0, c.calls);
}

static void test_each_call_holds_the_lock_once_and_the_longest_hold_is_kept() {
  FakeCard c;
  tx::CardTxFiles f(c);
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/seg-000001.jsonl", "abc", 3));   // 4 folders checked, 3 made, 1 append
  TEST_ASSERT_EQUAL(1, c.maxDepth);
  TEST_ASSERT_EQUAL(0, c.depth);
  TEST_ASSERT_TRUE(f.holds().appendMs >= 3u * c.stepMs);
  const uint32_t first = f.holds().appendMs;
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/seg-000001.jsonl", "d", 1));   // folders exist: a shorter hold
  TEST_ASSERT_EQUAL(first, f.holds().appendMs);
  TEST_ASSERT_EQUAL(2u, f.holds().appends);
  f.resetHolds();
  TEST_ASSERT_EQUAL(0u, f.holds().appendMs);
}

// Lane E2-BENCH: the read calls' hold times and bytes add up (the card time a turn's requests spend
// re-reading earlier results), beside the longest one; a reset clears them.
static void test_read_holds_add_up_their_time_and_bytes() {
  FakeCard c;
  tx::CardTxFiles f(c);
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/b/1.txb", "abcdefgh", 8));
  f.resetHolds();
  char buf[8];
  size_t got = 0, sz = 0;
  TEST_ASSERT_TRUE(f.size("/mem/tx/1/b/1.txb", sz));
  TEST_ASSERT_TRUE(f.readAt("/mem/tx/1/b/1.txb", 0, buf, 5, got));
  TEST_ASSERT_TRUE(f.readAt("/mem/tx/1/b/1.txb", 5, buf, 5, got));
  TEST_ASSERT_EQUAL(2u, f.holds().reads);
  TEST_ASSERT_EQUAL(8u, f.holds().readBytes);
  TEST_ASSERT_TRUE(f.holds().readTotalMs >= 3u * c.stepMs);
  TEST_ASSERT_TRUE(f.holds().readTotalMs >= f.holds().readMs);
  TEST_ASSERT_TRUE(f.holds().readTotalMs < 3u * f.holds().readMs + 1u);
  f.resetHolds();
  TEST_ASSERT_EQUAL(0u, f.holds().readTotalMs);
  TEST_ASSERT_EQUAL(0u, f.holds().readBytes);
}

// The restart the bench proves, on the fake: what the log stored comes back after a reopen.
static void test_a_log_over_the_card_reopens_with_its_items() {
  FakeCard c;
  tx::CardTxFiles f(c);
  tx::HeadState head;
  {
    tx::TxLog log(f, "1001");
    TEST_ASSERT_TRUE(log.open(head).ok());   // a card with no folder yet: an empty chat
    tx::Item u;
    u.q = head.nextQ;
    u.kind = tx::ItemKind::User;
    u.turn = 1;
    u.t = 1794920520;
    u.x = "the cat is called Biscuit";
    tx::StoreState st = tx::StoreState::NotStored;
    TEST_ASSERT_TRUE(log.append(u, st).ok());
    TEST_ASSERT_TRUE(st == tx::StoreState::Stored);
  }
  tx::TxLog again(f, "1001");
  tx::HeadState h2;
  TEST_ASSERT_TRUE(again.open(h2).ok());
  tx::TxArena arena;
  TEST_ASSERT_TRUE(arena.init(64 * 1024, [](size_t n) { return std::malloc(n); }, [](void* q) { std::free(q); }).ok());
  TEST_ASSERT_TRUE(again.fill(h2, arena).ok());
  TEST_ASSERT_EQUAL(1, (int)arena.count());
  tx::Item back;
  TEST_ASSERT_TRUE(arena.get(0, back).ok());
  TEST_ASSERT_EQUAL_STRING("the cat is called Biscuit", back.x.c_str());
}

// Lane E2-STORE, finding S1: an exists() that fails once on a chat folder that is there is
// "cannot tell" (false), not "no files"; the parent's listing is the evidence.
static void test_a_failed_exists_is_cannot_tell_never_empty() {
  FakeCard c;
  tx::CardTxFiles f(c);
  TEST_ASSERT_TRUE(f.append("/mem/tx/9/seg-000001.jsonl", "a\n", 2));
  std::vector<std::string> names{"stale"};
  c.failExists = 1;
  TEST_ASSERT_FALSE(f.list("/mem/tx/9", names));
  TEST_ASSERT_TRUE(names.empty());
  TEST_ASSERT_TRUE(f.list("/mem/tx/9", names));   // the next call reads it whole
  TEST_ASSERT_EQUAL(1, (int)names.size());
  // The parent cannot be listed either: cannot tell, at every level.
  c.failExists = 1000;
  c.failListNames = true;
  TEST_ASSERT_FALSE(f.list("/mem/tx/9", names));
  TEST_ASSERT_FALSE(f.list("/mem/tx/new", names));
  c.failExists = 0;
  c.failListNames = false;
  TEST_ASSERT_EQUAL(0, c.depth);
}

// A folder that is truly absent: its parent lists without it (or the parent is absent the same
// way, up to the card's root).
static void test_an_absent_folder_needs_its_parent_listed() {
  FakeCard c;
  tx::CardTxFiles f(c);
  std::vector<std::string> names;
  TEST_ASSERT_TRUE(f.list("/mem/tx/1", names));   // an empty card: /, then /mem absent
  TEST_ASSERT_TRUE(names.empty());
  TEST_ASSERT_TRUE(f.append("/mem/tx/1/seg-000001.jsonl", "a\n", 2));
  TEST_ASSERT_TRUE(f.list("/mem/tx/2", names));   // /mem/tx lists without "2"
  TEST_ASSERT_TRUE(names.empty());
  c.failListNames = true;
  TEST_ASSERT_FALSE(f.list("/mem/tx/2", names));   // no listing: no proof
  c.failListNames = false;
  c.files["/mem/tx/3"] = "x";   // a file where the folder should be: not a folder, not absent
  TEST_ASSERT_FALSE(f.list("/mem/tx/3", names));
}

static tx::Item userItem(uint64_t q, uint32_t turn, const char* text) {
  tx::Item u;
  u.q = q;
  u.kind = tx::ItemKind::User;
  u.turn = turn;
  u.t = 1794920520;
  u.x = text;
  return u;
}

// The S1 path end to end: a stored conversation, then one failed exists() at open. open() is
// Io, nothing is written anywhere (no line, no head file), and the next open gives it all back.
static void test_a_failed_exists_at_open_writes_nothing_and_the_next_open_has_it_all() {
  FakeCard c;
  tx::CardTxFiles f(c);
  {
    tx::TxLog log(f, "1001");
    tx::HeadState h;
    TEST_ASSERT_TRUE(log.open(h).ok());
    for (uint64_t q = 1; q <= 3; ++q) {
      tx::StoreState st = tx::StoreState::NotStored;
      TEST_ASSERT_TRUE(log.append(userItem(q, (uint32_t)q, "kept"), st).ok());
      TEST_ASSERT_TRUE(st == tx::StoreState::Stored);
    }
    TEST_ASSERT_TRUE(log.writeHead(h).ok());
  }
  const std::map<std::string, std::string> before = c.files;
  tx::TxLog log(f, "1001");
  tx::HeadState h;
  c.failExists = 1;
  const tx::Status st = log.open(h);
  TEST_ASSERT_TRUE(st.err == tx::Err::Io);
  TEST_ASSERT_FALSE(log.isOpen());
  tx::StoreState state = tx::StoreState::Stored;
  (void)log.append(userItem(1, 1, "lost?"), state);
  TEST_ASSERT_TRUE(state == tx::StoreState::NotStored);
  TEST_ASSERT_FALSE(log.writeHead(h).ok());
  TEST_ASSERT_TRUE(c.files == before);   // not one byte anywhere
  TEST_ASSERT_TRUE(log.open(h).ok());
  TEST_ASSERT_EQUAL(4, (int)h.nextQ);
  tx::TxArena arena;
  TEST_ASSERT_TRUE(arena.init(64 * 1024, [](size_t n) { return std::malloc(n); }, [](void* q) { std::free(q); }).ok());
  TEST_ASSERT_TRUE(log.fill(h, arena).ok());
  TEST_ASSERT_EQUAL(3, (int)arena.count());
}

// A store whose listing comes back empty although files are there (the S1 shape from any
// binding): open() still refuses the fresh chat, because a head file or the first segment reads.
class BlindList : public tx::TxFiles {
 public:
  explicit BlindList(tx::TxFiles& f) : f_(f) {}
  bool append(const std::string& p, const char* d, size_t n) override { return f_.append(p, d, n); }
  bool readAt(const std::string& p, size_t o, char* b, size_t w, size_t& g) override { return f_.readAt(p, o, b, w, g); }
  bool size(const std::string& p, size_t& out) override { return f_.size(p, out); }
  bool writeWhole(const std::string& p, const std::string& d) override { return f_.writeWhole(p, d); }
  bool rename(const std::string& a, const std::string& b) override { return f_.rename(a, b); }
  bool remove(const std::string& p) override { return f_.remove(p); }
  bool list(const std::string&, std::vector<std::string>& names) override {
    names.clear();
    return true;
  }

 private:
  tx::TxFiles& f_;
};

static void storeThree(tx::TxFiles& f, bool head) {
  tx::TxLog log(f, "1001");
  tx::HeadState h;
  TEST_ASSERT_TRUE(log.open(h).ok());
  for (uint64_t q = 1; q <= 3; ++q) {
    tx::StoreState st = tx::StoreState::NotStored;
    TEST_ASSERT_TRUE(log.append(userItem(q, (uint32_t)q, "kept"), st).ok());
  }
  if (head) TEST_ASSERT_TRUE(log.writeHead(h).ok());
}

static void test_open_refuses_a_fresh_chat_while_stored_state_reads() {
  for (int withHead = 0; withHead < 2; ++withHead) {
    FakeCard c;
    tx::CardTxFiles f(c);
    storeThree(f, withHead != 0);
    if (!withHead) TEST_ASSERT_EQUAL(0, (int)c.files.count("/mem/tx/1001/head.json"));
    BlindList blind(f);
    tx::TxLog log(blind, "1001");
    tx::HeadState h;
    const std::map<std::string, std::string> before = c.files;
    TEST_ASSERT_TRUE(log.open(h).err == tx::Err::Io);
    TEST_ASSERT_FALSE(log.isOpen());
    TEST_ASSERT_TRUE(c.files == before);
  }
  // A head file that names nothing stored (written before the first line) is still a fresh chat.
  FakeCard c;
  tx::CardTxFiles f(c);
  {
    tx::TxLog log(f, "1001");
    tx::HeadState h;
    TEST_ASSERT_TRUE(log.open(h).ok());
    h.pinned.push_back("pinned before any line");
    TEST_ASSERT_TRUE(log.writeHead(h).ok());
  }
  tx::TxLog log(f, "1001");
  tx::HeadState h;
  TEST_ASSERT_TRUE(log.open(h).ok());
}

// Defect S1 of an earlier build appended a session's lines with restarted numbers to the end of
// the first segment. No device ran it, but the reader must not trip on such a file: the first
// line of each q wins, the rest are skipped.
static void test_a_segment_with_restarted_numbers_reads_without_a_fault() {
  FakeCard c;
  tx::CardTxFiles f(c);
  storeThree(f, true);
  std::string line;   // what the old fresh branch wrote: lines q 1 and 2 again, at the end
  for (uint64_t q = 1; q <= 2; ++q) {
    TEST_ASSERT_TRUE(tx::encodeLine(userItem(q, (uint32_t)q, "restarted"), line).ok());
    TEST_ASSERT_TRUE(f.append("/mem/tx/1001/seg-000001.jsonl", line.data(), line.size()));
  }
  tx::TxLog log(f, "1001");
  tx::HeadState h;
  TEST_ASSERT_TRUE(log.open(h).ok());
  tx::TxArena arena;
  TEST_ASSERT_TRUE(arena.init(64 * 1024, [](size_t n) { return std::malloc(n); }, [](void* q) { std::free(q); }).ok());
  TEST_ASSERT_TRUE(log.fill(h, arena).ok());
  TEST_ASSERT_EQUAL(3, (int)arena.count());
  tx::Item first;
  TEST_ASSERT_TRUE(arena.get(0, first).ok());
  TEST_ASSERT_EQUAL_STRING("kept", first.x.c_str());
  TEST_ASSERT_TRUE(h.nextQ >= 4);
}

// Lane E2-Z8 G61 (ruling 130 item 6): the no-card conversation tier. Its segments roll small; at the cap
// the oldest summarised segment of the largest conversation leaves first (counted), never the open
// segment or anything after the summary; with nothing summarised left a write is refused whole.
static void test_the_flash_tier_lets_the_oldest_summarised_segment_go_first() {
  FakeCard c;
  tx::FlashTier tier(c, "/mem/tx", 2048);
  tx::CardTxFiles f(tier);
  f.setSegmentRoll(600);
  TEST_ASSERT_EQUAL(600, (int)f.segmentRollBytes());
  const std::string chat = "/mem/tx/owner";
  const std::string body(800, 'a');
  TEST_ASSERT_TRUE(f.writeWhole(chat + "/seg-000001.jsonl", body));
  TEST_ASSERT_TRUE(f.writeWhole(chat + "/seg-000002.jsonl", body));
  TEST_ASSERT_TRUE(f.writeWhole(chat + "/head.json", std::string("{\"v\":1,\"thru_seg\":3,\"z\":\"0\"}\n")));
  TEST_ASSERT_EQUAL(0, (int)tier.evictions());
  // 1,600 B of segments and the head: 600 B more does not fit 2,048 B until segment 1 leaves.
  TEST_ASSERT_TRUE(f.append(chat + "/seg-000003.jsonl", std::string(600, 'b').data(), 600));
  TEST_ASSERT_EQUAL(1, (int)tier.evictions());
  TEST_ASSERT_EQUAL(800, (int)tier.evicted());
  TEST_ASSERT_FALSE(c.files.count(chat + "/seg-000001.jsonl"));
  TEST_ASSERT_TRUE(c.files.count(chat + "/seg-000002.jsonl"));
  size_t used = 0;
  TEST_ASSERT_TRUE(tier.used(used));
  TEST_ASSERT_TRUE(used <= 2048);
  TEST_ASSERT_EQUAL((int)(2048 - used), (int)tier.left());   // E2-Z22: free under the cap, not the evicted bytes
  // 600 B more fits; then 900 B lets segment 2 go, still does not fit, and is refused whole.
  TEST_ASSERT_TRUE(f.append(chat + "/seg-000003.jsonl", std::string(600, 'c').data(), 600));
  TEST_ASSERT_EQUAL(1, (int)tier.evictions());
  TEST_ASSERT_FALSE(f.append(chat + "/seg-000003.jsonl", std::string(900, 'd').data(), 900));
  TEST_ASSERT_EQUAL(2, (int)tier.evictions());
  TEST_ASSERT_EQUAL(1200, (int)c.files[chat + "/seg-000003.jsonl"].size());
  // A log over the tier rolls at the store's size.
  FakeCard c2;
  tx::FlashTier t2(c2, "/mem/tx", 64 * 1024);
  tx::CardTxFiles f2(t2);
  f2.setSegmentRoll(600);
  tx::TxLog log(f2, "1001");
  tx::HeadState head;
  TEST_ASSERT_TRUE(log.open(head).ok());
  for (uint64_t i = 0; i < 12; ++i) {
    tx::Item u;
    u.q = head.nextQ + i;
    u.kind = tx::ItemKind::User;
    u.turn = (uint32_t)(i + 1);
    u.t = 1794920520;
    u.x = std::string(100, 'x');
    tx::StoreState st = tx::StoreState::NotStored;
    TEST_ASSERT_TRUE(log.append(u, st).ok());
  }
  TEST_ASSERT_TRUE(log.segment() > 1);
}

// Lane E2-Z15 (review of wave 3, HIGH): conversations /clear closed are never summarised, so they leave first,
// whole and oldest first; the live chat, its head and the /clear number always find room, and a full tier of
// unsummarised live content still lets the oldest bulk payloads go before a write is refused.
static void test_the_flash_tier_lets_closed_conversations_go_first_and_never_stops_storing() {
  FakeCard c;
  tx::FlashTier tier(c, "/mem/tx", 4096);
  tx::CardTxFiles f(tier);
  const std::string big(1200, 'a');
  // Two closed conversations (the bare first and _c1, both under .gen 2), no summary in either (thru_seg 0).
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/seg-000001.jsonl", big));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/head.json", std::string("{\"thru_seg\":0}\n")));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web_c1/seg-000001.jsonl", big));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web_c1/b/7.txb", std::string(400, 'b')));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web.gen", std::string("2\n")));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web_c2/seg-000001.jsonl", std::string(800, 'c')));
  // The live chat (web_c2) keeps writing: the bare first conversation leaves first, then _c1.
  for (int i = 0; i < 6; ++i) TEST_ASSERT_TRUE_MESSAGE(f.append("/mem/tx/web_c2/seg-000001.jsonl", big.data(), 400), "live append");
  TEST_ASSERT_TRUE(tier.closedEvictions() >= 2 && tier.closedEvicted() >= 2400);
  TEST_ASSERT_FALSE(c.files.count("/mem/tx/web/seg-000001.jsonl"));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web_c2/head.json", std::string(100, 'h')));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web.gen", std::string("3\n")));
  size_t used = 0;
  TEST_ASSERT_TRUE(tier.used(used) && used <= 4096);
  // web_c2 is closed now (.gen 3): it leaves before a new live chat's write is refused.
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE_MESSAGE(f.append("/mem/tx/web_c3/seg-000001.jsonl", big.data(), 400), "next conversation");
  TEST_ASSERT_TRUE(c.files.count("/mem/tx/web.gen") == 1);
  // Unsummarised live content with bulk payloads: the oldest payload goes before a refusal.
  FakeCard c2;
  tx::FlashTier t2(c2, "/mem/tx", 2048);
  tx::CardTxFiles f2(t2);
  TEST_ASSERT_TRUE(f2.writeWhole("/mem/tx/1001/b/3.txb", std::string(900, 'p')));
  TEST_ASSERT_TRUE(f2.writeWhole("/mem/tx/1001/seg-000001.jsonl", std::string(900, 'q')));
  TEST_ASSERT_TRUE(f2.append("/mem/tx/1001/seg-000001.jsonl", big.data(), 400));
  TEST_ASSERT_FALSE(c2.files.count("/mem/tx/1001/b/3.txb"));
  TEST_ASSERT_EQUAL(1, (int)t2.bulkEvictions());   // counted apart: the person is told attachments left
}

// E2-Z24 (review item 3): bulk payloads are named by their chat's turn, so a quiet chat's minute-old b/5.txb never
// goes before a busy chat's b/300.txb: the chat whose payloads take the most bytes gives up its oldest first.
// Red before: the smallest turn number across chats (b/5) left first.
static void test_the_flash_tier_takes_bulk_from_the_chat_with_the_most_and_never_compares_turns_across_chats() {
  FakeCard c;
  tx::FlashTier tier(c, "/mem/tx", 3000);
  tx::CardTxFiles f(tier);
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/1001/b/5.txb", std::string(300, 'n')));    // a photo a minute ago
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/b/300.txb", std::string(900, 'o')));   // the busy chat's old payloads
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/b/301.txb", std::string(900, 'o')));
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/web/seg-000001.jsonl", std::string(700, 'q')));
  TEST_ASSERT_TRUE(f.append("/mem/tx/web/seg-000001.jsonl", std::string(400, 'r').data(), 400));
  TEST_ASSERT_FALSE(c.files.count("/mem/tx/web/b/300.txb"));
  TEST_ASSERT_TRUE(c.files.count("/mem/tx/1001/b/5.txb") == 1);
  TEST_ASSERT_TRUE(c.files.count("/mem/tx/web/b/301.txb") == 1);
  TEST_ASSERT_EQUAL(1, (int)tier.bulkEvictions());
}

// Lane E2-Z15 item 12 (ruling 133 item 4): at the first boot where the card answers, the conversations the flash
// tier kept go to the card once, after the card's own, as the chat's next numbers; the card's conversations stay
// where they are; a member's notes merge by key with the flash (newer) value winning and no key lost.
static void test_the_flash_conversations_and_notes_are_carried_to_the_card_once() {
  FakeCard flashCard, sd;
  tx::CardTxFiles flash(flashCard), card(sd);
  // The card's own conversation (number 1) and the flash tier's two (bare and _c1, number 1 on flash).
  TEST_ASSERT_TRUE(card.writeWhole("/mem/tx/web_c1/seg-000001.jsonl", std::string("card line\n")));
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(card, "web", 1));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web/seg-000001.jsonl", std::string(5000, 'f')));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web/b/4.txb", std::string("bulk")));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web_c1/seg-000001.jsonl", std::string("flash newest\n")));
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(flash, "web", 1));
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, {"web", "web_c1"});
  TEST_ASSERT_EQUAL(2, (int)r.conversations);
  TEST_ASSERT_EQUAL(0, (int)r.kept);
  // E2-Z37 (review item 4): the card's own conversation moved above the carried ones (number 4), so they are
  // earlier conversations search reaches; its old folder is empty.
  TEST_ASSERT_EQUAL_STRING("card line\n", sd.files["/mem/tx/web_c4/seg-000001.jsonl"].c_str());
  TEST_ASSERT_FALSE(sd.files.count("/mem/tx/web_c1/seg-000001.jsonl"));
  TEST_ASSERT_EQUAL(5000, (int)sd.files["/mem/tx/web_c2/seg-000001.jsonl"].size());
  TEST_ASSERT_EQUAL_STRING("bulk", sd.files["/mem/tx/web_c2/b/4.txb"].c_str());
  TEST_ASSERT_EQUAL_STRING("flash newest\n", sd.files["/mem/tx/web_c3/seg-000001.jsonl"].c_str());
  uint32_t g = 0;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  // E2-Z24 (ruling 133 item 4 as written): the card had a conversation of its own (web_c1): it stays current;
  // the flash ones are earlier conversations search reaches (E2-Z37: it goes on at number 4, above them).
  TEST_ASSERT_EQUAL(4, (int)g);
  TEST_ASSERT_EQUAL(0, (int)r.current);
  TEST_ASSERT_EQUAL(1, (int)r.stayed);
  TEST_ASSERT_EQUAL(0, (int)r.unreached);
  TEST_ASSERT_FALSE(flashCard.files.count("/mem/tx/web/seg-000001.jsonl"));   // carried, then removed
  // Once: a second run finds nothing left to carry.
  TEST_ASSERT_EQUAL(0, (int)agent::plain::carryConversations(flash, card, {"web", "web_c1"}).conversations);
  // A card whose number cannot be told keeps the flash copy whole.
  FakeCard f2, s2;
  tx::CardTxFiles flash2(f2), card2(s2);
  TEST_ASSERT_TRUE(flash2.writeWhole("/mem/tx/1001/seg-000001.jsonl", std::string("kept")));
  s2.failListNames = true;
  TEST_ASSERT_EQUAL(1, (int)agent::plain::carryConversations(flash2, card2, {"1001"}).kept);
  TEST_ASSERT_TRUE(f2.files.count("/mem/tx/1001/seg-000001.jsonl") == 1);
  // A card with no conversation of its own: the newest flash conversation becomes current.
  {
    FakeCard f3, s3;
    tx::CardTxFiles flash3(f3), card3(s3);
    TEST_ASSERT_TRUE(flash3.writeWhole("/mem/tx/1001/seg-000001.jsonl", std::string("older\n")));
    TEST_ASSERT_TRUE(flash3.writeWhole("/mem/tx/1001_c1/seg-000001.jsonl", std::string("newest\n")));
    const agent::plain::CarryReport r3 = agent::plain::carryConversations(flash3, card3, {"1001", "1001_c1"});
    TEST_ASSERT_EQUAL(2, (int)r3.conversations);
    TEST_ASSERT_EQUAL(1, (int)r3.current);
    uint32_t g3 = 0;
    TEST_ASSERT_TRUE(agent::plain::readGeneration(card3, "1001", g3) == agent::plain::GenRead::Value);
    TEST_ASSERT_EQUAL(2, (int)g3);
    TEST_ASSERT_EQUAL_STRING("newest\n", s3.files["/mem/tx/1001_c2/seg-000001.jsonl"].c_str());
  }
  // Notes: the flash value wins for a key both hold; a key only the card has stays.
  const std::string merged = agent::plain::mergeNotes("tea: green\nbike: blue\n", "tea: black\ncar: red\n");
  TEST_ASSERT_EQUAL_STRING("tea: black\nbike: blue\ncar: red\n", merged.c_str());
}

// E2-Z24 (review item 2): a carry cut by a refused write stops at that folder, removes what it wrote of it, never
// carries a later folder ahead of it and never makes an older one current. On the retry (the person has talked on
// the card since) the rest goes as earlier conversations and the card's number stays where the person is.
static void test_a_cut_carry_leaves_no_partial_folder_and_never_puts_an_old_conversation_in_front() {
  FakeCard flashCard, sd;
  tx::CardTxFiles flash(flashCard), card(sd);
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web/seg-000001.jsonl", std::string("before the clear\n")));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web/b/4.txb", std::string("bulk")));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/web_c1/seg-000001.jsonl", std::string("live on flash\n")));
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(card, "web", 5));
  TEST_ASSERT_TRUE(card.writeWhole("/mem/tx/web_c5/seg-000001.jsonl", std::string("card's own\n")));
  sd.failAppend = "/mem/tx/web_c6/b/4.txb";   // the first folder's second file is refused
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, {"web", "web_c1"});
  TEST_ASSERT_EQUAL(0, (int)r.conversations);
  TEST_ASSERT_EQUAL(2, (int)r.kept);
  for (const auto& kv : sd.files) TEST_ASSERT_TRUE_MESSAGE(kv.first.find("web_c6") == std::string::npos, kv.first.c_str());
  TEST_ASSERT_FALSE(sd.files.count("/mem/tx/web_c7/seg-000001.jsonl"));   // the later folder did not jump ahead
  uint32_t g = 0;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  TEST_ASSERT_EQUAL(5, (int)g);
  TEST_ASSERT_TRUE(flashCard.files.count("/mem/tx/web/seg-000001.jsonl") == 1);   // still on flash, whole
  // The retry: both go, in order, as earlier conversations; the card's conversation stays current (E2-Z37: moved
  // above them, to number 8).
  sd.failAppend.clear();
  TEST_ASSERT_EQUAL(2, (int)agent::plain::carryConversations(flash, card, {"web", "web_c1"}).conversations);
  TEST_ASSERT_EQUAL_STRING("before the clear\n", sd.files["/mem/tx/web_c6/seg-000001.jsonl"].c_str());
  TEST_ASSERT_EQUAL_STRING("live on flash\n", sd.files["/mem/tx/web_c7/seg-000001.jsonl"].c_str());
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  TEST_ASSERT_EQUAL(8, (int)g);
  TEST_ASSERT_EQUAL_STRING("card's own\n", sd.files["/mem/tx/web_c8/seg-000001.jsonl"].c_str());
}

// E2-Z27 (with E2-Z24's carry): the carry at boot can move a chat's current number (a card with no conversation
// of its own takes the newest flash one), so the boot's copy of the numbers (plain::GenerationCache) is read after
// it. A copy read before the carry names the old conversation; the device drops its copy when the carry runs and
// reads it again after (the order is pinned in the device source).
static void test_e2z27_the_conversation_numbers_are_read_after_the_carry() {
  FakeCard f, s;
  tx::CardTxFiles flash(f), card(s);
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/1001/seg-000001.jsonl", std::string("older\n")));
  TEST_ASSERT_TRUE(flash.writeWhole("/mem/tx/1001_c1/seg-000001.jsonl", std::string("newest\n")));
  agent::plain::GenerationCache early, late;
  TEST_ASSERT_TRUE(early.prime(card));
  uint32_t g = 9;
  TEST_ASSERT_TRUE(early.known("1001", g));
  TEST_ASSERT_EQUAL_UINT32(0, g);   // before the carry: the card had none
  TEST_ASSERT_EQUAL(1, (int)agent::plain::carryConversations(flash, card, {"1001", "1001_c1"}).current);
  TEST_ASSERT_TRUE(late.prime(card));
  TEST_ASSERT_TRUE(late.known("1001", g));
  TEST_ASSERT_EQUAL_UINT32(2, g);   // the newest flash conversation is current now
  TEST_ASSERT_TRUE(early.known("1001", g) && g == 0);   // the early copy is stale: never used after a carry
  // The device: the carry clears the copy, and every pass reads the numbers only after the carry ran.
  std::string src;
  if (FILE* fp = std::fopen("src/agent/orchestrator_plain.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  const size_t carry = src.find("r = plain::carryConversations(");
  TEST_ASSERT_TRUE(carry != std::string::npos);
  TEST_ASSERT_TRUE(src.find("s_gens.clear();", carry) != std::string::npos);
  TEST_ASSERT_TRUE(src.find("s_gens.clear();", carry) < src.find("\n}\n", carry));   // inside carryFlashOnce
  // E2-Z34: one more read in begin(), before the poll task runs any carry: the carry drops that copy.
  const size_t beginAt = src.find("void begin(HeavyFabric*"), beginEnd = src.find("\n}\n", beginAt);
  int sites = 0, inBegin = 0;
  for (size_t at = src.find("primeGenerations();"); at != std::string::npos; at = src.find("primeGenerations();", at + 1)) {
    if (at > beginAt && at < beginEnd) {
      ++inBegin;
      continue;
    }
    const size_t before = src.rfind("carryFlashOnce();", at);
    TEST_ASSERT_TRUE_MESSAGE(before != std::string::npos && at - before < 120, "a read of the numbers before the carry");
    ++sites;
  }
  TEST_ASSERT_EQUAL(2, sites);
  TEST_ASSERT_EQUAL(1, inBegin);
}

// Lane E2-SML3 (U9, U10): which chats a /clear made without the card reaches, and what the host is asked. The whole life of
// such chats, step by step: test_card1_sequences.
namespace {
struct ClearCase {
  const char* what;
  std::vector<std::string> card, flash;   // files, below /mem/tx/
  uint32_t cardAt, flashAt;
  bool earlier;                // the card holds an earlier engine's rows of the chat
  bool cleared;                // the /clear row is asked for
  uint32_t now;                // the chat's number on the card afterwards
};
void put(tx::CardTxFiles& f, const std::vector<std::string>& files, uint32_t at) {
  for (const std::string& name : files) TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/" + name, "x " + name));
  if (at) TEST_ASSERT_TRUE(agent::plain::storeGeneration(f, "web", at));
}
uint32_t numberOf(tx::CardTxFiles& f) {
  uint32_t n = 99;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(f, "web", n) != agent::plain::GenRead::Unknown);
  return n;
}
void clearCarried(const ClearCase& k, bool refused) {   // `refused`: the history does not take the row
  FakeCard cc, fc;
  tx::CardTxFiles card(cc), flash(fc);
  put(card, k.card, k.cardAt);
  put(flash, k.flash, k.flashAt);
  std::vector<std::string> asked, folders;
  agent::plain::CarryAsk ask;
  ask.importDue = [&k](const std::string&) { return k.earlier; };
  ask.earlierRows = ask.importDue;
  ask.cleared = [&asked, refused](const std::string& chat) { return asked.push_back(chat), !refused; };
  for (const std::string& f : k.flash) folders.push_back(f.substr(0, f.find('/')));
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, folders, ask);
  TEST_ASSERT_EQUAL_MESSAGE(k.cleared ? 1 : 0, asked.size(), k.what);
  const bool stays = refused && k.cleared;   // nothing moves then: the next boot tries again
  TEST_ASSERT_EQUAL_MESSAGE(stays ? k.cardAt : k.now, numberOf(card), k.what);
  TEST_ASSERT_EQUAL_MESSAGE(stays ? k.flashAt : 0, numberOf(flash), k.what);
  TEST_ASSERT_EQUAL_MESSAGE(stays ? folders.size() : 0, r.kept, k.what);
  TEST_ASSERT_EQUAL_MESSAGE(k.cleared && !stays ? 1 : 0, r.cleared, k.what);
}
}  // namespace
void test_sml3_a_clear_made_on_flash_is_carried_out_on_the_card() {
  const std::string seg = "/seg-000001.jsonl", mark = "/migrated.json";
  const ClearCase cases[] = {
      {"nothing said there, the card's own empty", {"web_c1" + mark}, {}, 1, 1, false, true, 2},
      {"nothing said there, the card's first empty", {"web" + mark, "web/head.json"}, {}, 0, 1, false, true, 1},
      {"talk, then the /clear", {"web_c1" + mark}, {"web" + seg}, 1, 1, false, true, 2},
      {"the /clear, then talk", {"web_c1" + mark}, {"web_c1" + seg}, 1, 1, false, true, 3},
      {"talk, the /clear, talk", {}, {"web" + seg, "web_c1" + seg}, 0, 1, false, true, 3},
      {"the card's own holds something", {"web_c1" + seg}, {"web" + seg}, 1, 1, false, false, 3},
      {"no /clear there", {"web_c1" + mark}, {"web" + seg}, 1, 0, false, false, 2},
      {"an earlier engine's conversation is due", {}, {"web" + seg}, 0, 1, true, false, 0},
  };
  for (const ClearCase& k : cases)
    for (const bool refused : {false, true}) clearCarried(k, refused);
}

// ---- E2-Z37 (review items 5 and 6): the carry is exactly once and restartable at every step ----------------------
namespace {

struct Cut {};   // a power cut: nothing after it runs
struct Steps {
  long n = 0;
  long cutAt = -1;       // the call with this index is cut (before it acts; an append is torn when `torn`)
  bool torn = false;
  long refuseFrom = -1;  // the card refuses this call and every one after (it stops answering)
};

// A store that counts every call over both stores (flash and card share one count).
class StepFiles : public tx::TxFiles {
 public:
  StepFiles(tx::TxFiles& in, Steps& s, bool card) : in_(in), s_(s), card_(card) {}
  bool append(const std::string& p, const char* d, size_t n) override {
    if (!step()) return false;
    if (cut_) {
      if (s_.torn && n > 1) (void)in_.append(p, d, n / 2);
      throw Cut{};
    }
    return in_.append(p, d, n);
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    return go() && in_.readAt(p, off, buf, want, got);
  }
  bool size(const std::string& p, size_t& out) override { return go() && in_.size(p, out); }
  bool writeWhole(const std::string& p, const std::string& d) override { return go() && in_.writeWhole(p, d); }
  bool rename(const std::string& a, const std::string& b) override { return go() && in_.rename(a, b); }
  bool remove(const std::string& p) override { return go() && in_.remove(p); }
  bool list(const std::string& dir, std::vector<std::string>& names) override { return go() && in_.list(dir, names); }

 private:
  bool step() {
    const long k = s_.n++;
    cut_ = k == s_.cutAt;
    return !(card_ && s_.refuseFrom >= 0 && k >= s_.refuseFrom);
  }
  bool go() {
    const bool ok = step();
    if (cut_) throw Cut{};
    return ok;
  }
  tx::TxFiles& in_;
  Steps& s_;
  bool card_;
  bool cut_ = false;
};

// One chat "web": two flash conversations (web: a 5,000-byte segment and a payload; web_c1: a segment and a head),
// and on the card, by `kind`: 0 none of its own; 1 its own at number 1 (and a closed one at 0); 2 its own at 0.
struct World {
  FakeCard fc, sc;
  tx::CardTxFiles flash{fc}, card{sc};
  int kind = 0;
};
std::string pattern(const std::string& tag, size_t n) {
  std::string s;
  while (s.size() < n) s += tag + " " + std::to_string(s.size()) + "\n";
  return s.substr(0, n);
}
const std::map<std::string, std::map<std::string, std::string>>& units() {
  static const std::map<std::string, std::map<std::string, std::string>> u{
      {"F0", {{"seg-000001.jsonl", pattern("F0", 5000)}, {"b/4.txb", "F0 bulk"}}},
      {"F1", {{"seg-000001.jsonl", pattern("F1", 700)}, {"head.json", "F1 head"}}},
      {"OWN", {{"seg-000001.jsonl", pattern("OWN", 4500)}, {"head.json", "OWN head"}, {"b/9.txb", "OWN bulk"}}},
      {"OLD", {{"seg-000001.jsonl", pattern("OLD", 300)}}}};
  return u;
}
void put(tx::TxFiles& f, const std::string& dir, const std::string& unit) {
  for (const auto& kv : units().at(unit)) TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/" + dir + "/" + kv.first, kv.second));
}
void seed(World& w, int kind) {
  w.kind = kind;
  put(w.flash, "web", "F0");
  put(w.flash, "web_c1", "F1");
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(w.flash, "web", 1));
  if (kind == 1) {
    put(w.card, "web", "OLD");
    put(w.card, "web_c1", "OWN");
    TEST_ASSERT_TRUE(agent::plain::storeGeneration(w.card, "web", 1));
  } else if (kind == 2) {
    put(w.card, "web", "OWN");
  }
}
const std::vector<std::string> kWebFolders{"web", "web_c1"};

// The card's folders of "web" with files: number -> name -> bytes.
std::map<uint32_t, std::map<std::string, std::string>> cardFolders(FakeCard& c) {
  std::map<uint32_t, std::map<std::string, std::string>> out;
  for (const auto& kv : c.files) {
    const std::string& p = kv.first;
    if (p.rfind("/mem/tx/", 0) != 0) continue;
    const std::string rest = p.substr(8);
    const size_t slash = rest.find('/');
    if (slash == std::string::npos) continue;
    uint32_t n = 0;
    if (!agent::plain::folderNumber("web", rest.substr(0, slash), n)) continue;
    out[n][rest.substr(slash + 1)] = kv.second;
  }
  return out;
}
// The number of the card folder that holds `unit` whole (and only it); -1: none, or more than one.
long unitAt(const std::map<uint32_t, std::map<std::string, std::string>>& folders, const std::string& unit) {
  long at = -1;
  for (const auto& f : folders)
    if (f.second == units().at(unit)) {
      if (at >= 0) return -1;
      at = (long)f.first;
    }
  return at;
}
bool flashHolds(FakeCard& fc) {
  for (const auto& kv : fc.files)
    if (kv.first.rfind("/mem/tx/web/", 0) == 0 || kv.first.rfind("/mem/tx/web_c", 0) == 0) return true;
  return false;
}

// After the carry finished: every conversation is on the card once and whole (no row doubled, none lost, no part
// of one left anywhere), nothing is left on flash, and the current one is the right one.
void assertWhole(World& w, const std::string& why) {
  const char* m = why.c_str();
  TEST_ASSERT_FALSE_MESSAGE(flashHolds(w.fc), m);
  TEST_ASSERT_FALSE_MESSAGE(w.sc.files.count("/mem/tx/web.carry"), m);
  const auto folders = cardFolders(w.sc);
  const size_t want = w.kind == 0 ? 2 : w.kind == 1 ? 4 : 3;
  TEST_ASSERT_EQUAL_MESSAGE((int)want, (int)folders.size(), m);   // nothing doubled, nothing partial
  const long f0 = unitAt(folders, "F0"), f1 = unitAt(folders, "F1");
  TEST_ASSERT_TRUE_MESSAGE(f0 >= 0 && f1 > f0, m);   // both whole, in their order
  uint32_t g = 99;
  const agent::plain::GenRead gr = agent::plain::readGeneration(w.card, "web", g);
  TEST_ASSERT_TRUE_MESSAGE(gr != agent::plain::GenRead::Unknown, m);
  if (w.kind == 0) TEST_ASSERT_EQUAL_MESSAGE(f1, (long)g, m);   // the card had none: the newest goes on
  if (w.kind == 1) {
    TEST_ASSERT_EQUAL_MESSAGE(unitAt(folders, "OWN"), (long)g, m);   // the card's own goes on ...
    TEST_ASSERT_TRUE_MESSAGE(f1 < (long)g && unitAt(folders, "OLD") == 0, m);   // ... after the carried ones
  }
  if (w.kind == 2) TEST_ASSERT_TRUE_MESSAGE(g == 0 && unitAt(folders, "OWN") == 0, m);
}

// The owner's line is true for the state the carry left: the kept line only while a conversation is still on
// flash; "now on it" only when none is; the ending names the conversation that is current; "search reaches them"
// only when every carried one is below the current one.
void assertTrueLine(World& w, const agent::plain::CarryReport& r, const std::string& why) {
  const char* m = why.c_str();
  TEST_ASSERT_EQUAL_MESSAGE(r.kept > 0, flashHolds(w.fc), m);
  if (r.kept || !r.conversations) return;
  const auto folders = cardFolders(w.sc);
  uint32_t g = 0;
  TEST_ASSERT_TRUE_MESSAGE(agent::plain::readGeneration(w.card, "web", g) != agent::plain::GenRead::Unknown, m);
  const agent::plain::CarryEnding e = agent::plain::carryEnding(r);
  auto at = [&](const std::string& unit) { return folders.count(g) && folders.at(g) == units().at(unit); };
  if (e == agent::plain::CarryEnding::Newest) TEST_ASSERT_TRUE_MESSAGE(at("F1"), m);
  if (e == agent::plain::CarryEnding::Own) TEST_ASSERT_TRUE_MESSAGE(at("OWN"), m);
  TEST_ASSERT_TRUE_MESSAGE(e == agent::plain::CarryEnding::Newest || e == agent::plain::CarryEnding::Own, m);
  // Search walks from the current number down: a carried one is reached when a whole copy sits at or below it.
  auto reached = [&](const std::string& unit) {
    for (const auto& f : folders)
      if (f.first <= g && f.second == units().at(unit)) return true;
    return false;
  };
  // "search reaches them" only when it does; "after the next /clear" is true either way (a /clear goes above all).
  if (!r.unreached) TEST_ASSERT_TRUE_MESSAGE(reached("F0") && reached("F1"), m);
}

agent::plain::CarryReport carryCounted(World& w, Steps& s) {
  StepFiles fl(w.flash, s, false), cd(w.card, s, true);
  return agent::plain::carryConversations(fl, cd, kWebFolders);
}

}  // namespace

// E2-Z37 (review item 5 (a)): a power cut, a torn write or a card that stops answering after ANY step of the carry
// (the copy, the marker, the number, the flash removal, the move of the card's own conversation): the next boot's
// carry finishes the job, no row is doubled and none lost, and the current conversation is the right one and whole.
// Every line the owner reads is true for the state it describes. A third boot finds nothing to do.
// Red before: a cut inside the flash removal copied the rest again to a new number (doubled rows).
static void test_e2z37_the_carry_is_exactly_once_and_restartable_at_every_step() {
  for (int kind = 0; kind < 3; ++kind) {
    World clean;
    seed(clean, kind);
    Steps s0;
    const agent::plain::CarryReport r0 = carryCounted(clean, s0);
    assertWhole(clean, "kind " + std::to_string(kind) + " clean");
    assertTrueLine(clean, r0, "kind " + std::to_string(kind) + " clean line");
    TEST_ASSERT_TRUE(s0.n > 20);
    for (long n = 0; n <= s0.n; ++n) {
      for (int mode = 0; mode < 3; ++mode) {   // 0 cut, 1 torn cut, 2 the card stops answering
        const std::string why = "kind " + std::to_string(kind) + " step " + std::to_string(n) + " mode " + std::to_string(mode);
        World w;
        seed(w, kind);
        Steps s;
        if (mode < 2) s.cutAt = n, s.torn = mode == 1;
        else s.refuseFrom = n;
        try {
          const agent::plain::CarryReport r = carryCounted(w, s);
          assertTrueLine(w, r, why + " first boot");
        } catch (const Cut&) {
        }
        Steps s2;
        const agent::plain::CarryReport r2 = carryCounted(w, s2);
        assertTrueLine(w, r2, why + " next boot line");
        assertWhole(w, why + " next boot");
        Steps s3;
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)carryCounted(w, s3).conversations, why.c_str());
        assertWhole(w, why + " third boot");
      }
    }
  }
}

// E2-Z37 (review item 5 (b), the skeptic's scenario): the card had no conversation of its own, every folder was
// copied, and the last write of the conversation number fails. The newest flash conversation stays on flash, the
// owner gets the kept line (never "the conversation already on the card goes on"), and the next boot finishes.
// Red before: the flash copy was removed, kept stayed 0 and the number never moved.
static void test_e2z37_a_failed_last_number_write_keeps_the_flash_copy() {
  World w;
  seed(w, 0);
  w.sc.failWrite = "/mem/tx/web.gen.tmp";
  const agent::plain::CarryReport r = agent::plain::carryConversations(w.flash, w.card, kWebFolders);
  TEST_ASSERT_TRUE(r.kept > 0);
  TEST_ASSERT_TRUE(w.fc.files.count("/mem/tx/web_c1/seg-000001.jsonl") == 1);
  uint32_t g = 0;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(w.card, "web", g) == agent::plain::GenRead::Absent);
  assertTrueLine(w, r, "refused number");
  w.sc.failWrite.clear();
  const agent::plain::CarryReport r2 = agent::plain::carryConversations(w.flash, w.card, kWebFolders);
  TEST_ASSERT_EQUAL(0, (int)r2.kept);
  TEST_ASSERT_EQUAL(1, (int)r2.current);
  assertWhole(w, "after the refused number");
}

// E2-Z37 (review item 6): two chats, one with its own conversation on the card and one without. The one line the
// owner reads takes its ending from both counters: neither "the card had none" nor "the one on the card goes on"
// is said for both chats. Red before: the ending was chosen by r.current alone ("the newest goes on").
static void test_e2z37_the_line_ending_counts_both_kinds_of_chat() {
  FakeCard fc, sc;
  tx::CardTxFiles flash(fc), card(sc);
  put(card, "1001_c1", "OWN");
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(card, "1001", 1));
  put(flash, "1001", "F0");   // the owner's chat: the card has its own
  put(flash, "web", "F1");    // the web chat: the card has none
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, {"1001", "web"});
  TEST_ASSERT_EQUAL(2, (int)r.conversations);
  TEST_ASSERT_EQUAL(1, (int)r.current);
  TEST_ASSERT_EQUAL(1, (int)r.stayed);
  TEST_ASSERT_TRUE(agent::plain::carryEnding(r) == agent::plain::CarryEnding::Each);
  agent::plain::CarryReport one;
  one.stayed = 1;
  TEST_ASSERT_TRUE(agent::plain::carryEnding(one) == agent::plain::CarryEnding::Own);
  one.stayed = 0;
  one.current = 1;
  TEST_ASSERT_TRUE(agent::plain::carryEnding(one) == agent::plain::CarryEnding::Newest);
  TEST_ASSERT_TRUE(agent::plain::carryEnding(agent::plain::CarryReport{}) == agent::plain::CarryEnding::None);
}

// E2-Z44 (review wave 6, confirmed 3): the card has its own conversation at number 3 and the flash folder's removal
// fails once after its copy. The folder counts as kept (the owner gets the kept line, never "search reaches them"
// while the carried copy sits above the current one); the next boot finds the copy whole, removes the rest, counts
// it once and moves the card's own conversation above it. Red before: kept 0 and conversations 1.
static void test_e2z44_a_failed_flash_removal_counts_as_kept() {
  FakeCard fc, sc;
  tx::CardTxFiles flash(fc), card(sc);
  put(card, "web_c3", "OWN");
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(card, "web", 3));
  put(flash, "web", "F0");
  fc.failRemove = "/mem/tx/web/seg-000001.jsonl";
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, {"web"});
  TEST_ASSERT_EQUAL(1, (int)r.kept);
  TEST_ASSERT_EQUAL(0, (int)r.conversations);
  uint32_t g = 0;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  TEST_ASSERT_EQUAL(3, (int)g);
  const agent::plain::CarryReport r2 = agent::plain::carryConversations(flash, card, {"web"});
  TEST_ASSERT_EQUAL(0, (int)r2.kept);
  TEST_ASSERT_EQUAL(1, (int)r2.conversations);
  TEST_ASSERT_EQUAL(0, (int)r2.unreached);
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  const auto folders = cardFolders(sc);
  TEST_ASSERT_TRUE(unitAt(folders, "OWN") == (long)g && unitAt(folders, "F0") >= 0 && unitAt(folders, "F0") < (long)g);
  TEST_ASSERT_FALSE(flashHolds(fc));
  TEST_ASSERT_FALSE(sc.files.count("/mem/tx/web.carry"));
}

// E2-Z44 (review wave 6, confirmed 4): the move of the card's own conversation above the carried ones fails partway
// (the card refuses a write: full). The move is undone: its partial copy and its marker leave, the card's own
// conversation stays current and whole, and the carried one is reported as reached only after the next /clear.
// Red before: the partial copy and the marker stayed.
static void test_e2z44_a_move_that_fails_is_undone() {
  FakeCard fc, sc;
  tx::CardTxFiles flash(fc), card(sc);
  put(card, "web_c1", "OWN");
  TEST_ASSERT_TRUE(agent::plain::storeGeneration(card, "web", 1));
  put(flash, "web", "F0");
  sc.failAppend = "/mem/tx/web_c3/b/9.txb";   // the move goes to 3 (the carried one is 2); its last file is refused
  const agent::plain::CarryReport r = agent::plain::carryConversations(flash, card, {"web"});
  TEST_ASSERT_EQUAL(1, (int)r.conversations);
  TEST_ASSERT_EQUAL(0, (int)r.kept);
  TEST_ASSERT_EQUAL(1, (int)r.unreached);
  for (const auto& kv : sc.files) TEST_ASSERT_TRUE_MESSAGE(kv.first.find("/web_c3/") == std::string::npos, kv.first.c_str());
  TEST_ASSERT_FALSE(sc.files.count("/mem/tx/web.carry"));
  uint32_t g = 0;
  TEST_ASSERT_TRUE(agent::plain::readGeneration(card, "web", g) == agent::plain::GenRead::Value);
  TEST_ASSERT_EQUAL(1, (int)g);
  TEST_ASSERT_EQUAL(1, (int)unitAt(cardFolders(sc), "OWN"));
}


// Lane E2-Z72 closing round (review claim 10): a read through the flash tier or the capped card reaches the device's
// one-tick pace (the card under it), as a read of the card itself does.
static void test_e2z72_the_flash_tier_and_the_capped_card_forward_the_pace() {
  struct Counting : FakeCard {
    int paces = 0;
    void pace() override { ++paces; }
  };
  Counting c;
  tx::FlashTier tier(c, "/mem/tx", 4096);
  tx::CardTxFiles f(tier);
  TEST_ASSERT_TRUE(f.writeWhole("/mem/tx/owner/seg-000001.jsonl", std::string("abc\n")));
  char buf[8];
  size_t got = 0;
  TEST_ASSERT_TRUE(f.readAt("/mem/tx/owner/seg-000001.jsonl", 0, buf, sizeof buf, got));
  TEST_ASSERT_EQUAL(1, c.paces);
  Counting c2;
  tx::CappedCard capped(c2, "/mem/tx", 4096);
  tx::CardTxFiles g(capped);
  TEST_ASSERT_TRUE(g.writeWhole("/mem/tx/owner/seg-000001.jsonl", std::string("abc\n")));
  TEST_ASSERT_TRUE(g.readAt("/mem/tx/owner/seg-000001.jsonl", 0, buf, sizeof buf, got));
  TEST_ASSERT_EQUAL(1, c2.paces);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_e2z72_the_flash_tier_and_the_capped_card_forward_the_pace);
  RUN_TEST(test_a_write_creates_every_missing_folder);
  RUN_TEST(test_refusals_write_nothing_and_are_counted);
  RUN_TEST(test_rename_replaces_its_target);
  RUN_TEST(test_list_is_bare_names_and_a_missing_folder_is_empty);
  RUN_TEST(test_nothing_outside_the_root);
  RUN_TEST(test_each_call_holds_the_lock_once_and_the_longest_hold_is_kept);
  RUN_TEST(test_read_holds_add_up_their_time_and_bytes);
  RUN_TEST(test_a_log_over_the_card_reopens_with_its_items);
  RUN_TEST(test_a_failed_exists_is_cannot_tell_never_empty);
  RUN_TEST(test_an_absent_folder_needs_its_parent_listed);
  RUN_TEST(test_a_failed_exists_at_open_writes_nothing_and_the_next_open_has_it_all);
  RUN_TEST(test_open_refuses_a_fresh_chat_while_stored_state_reads);
  RUN_TEST(test_a_segment_with_restarted_numbers_reads_without_a_fault);
  RUN_TEST(test_the_flash_tier_lets_the_oldest_summarised_segment_go_first);
  RUN_TEST(test_the_flash_tier_lets_closed_conversations_go_first_and_never_stops_storing);
  RUN_TEST(test_the_flash_tier_takes_bulk_from_the_chat_with_the_most_and_never_compares_turns_across_chats);
  RUN_TEST(test_the_flash_conversations_and_notes_are_carried_to_the_card_once);
  RUN_TEST(test_e2z27_the_conversation_numbers_are_read_after_the_carry);
  RUN_TEST(test_sml3_a_clear_made_on_flash_is_carried_out_on_the_card);
  RUN_TEST(test_e2z37_the_carry_is_exactly_once_and_restartable_at_every_step);
  RUN_TEST(test_e2z37_a_failed_last_number_write_keeps_the_flash_copy);
  RUN_TEST(test_e2z37_the_line_ending_counts_both_kinds_of_chat);
  RUN_TEST(test_e2z44_a_failed_flash_removal_counts_as_kept);
  RUN_TEST(test_e2z44_a_move_that_fails_is_undone);
  RUN_TEST(test_a_cut_carry_leaves_no_partial_folder_and_never_puts_an_old_conversation_in_front);
  return UNITY_END();
}
