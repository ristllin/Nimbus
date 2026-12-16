#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nimbus/orch/episodic.h"
#include "nimbus/orch/episodic_log.h"
#include "nimbus/sys/card_latch.h"
#include "nimbus/orch/row_overlay.h"

// The episodic `after` cursor (lane H of the history fix): rows STRICTLY NEWER than a
// row id, OLDEST FIRST, a page at a time, on every backend - the in-memory reference,
// the SD log's RAM ring, its index (card reads in blocks under the per-call budget) and
// its cold region (the day-streams the boot scan left out, under the cold budget, with a
// byte cursor) - and a span the card will not give back named, never skipped silently.
// The fold reads its slice forward from the summary's last row with it (thru), so a
// cursor that drops or repeats a row is a hole in the summary or a row summarized twice.

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

namespace {

struct FakeFs : EpiFs {
  std::map<std::string, std::string> files;
  std::set<std::string> unreadable;   // paths whose reads fail (a bad sector)
  std::map<std::string, long> badFrom;   // lane E2-Z73: a path's reads that reach this offset fail (a broken span)
  mutable int badReads = 0;              // reads that reached such a span
  bool answers = true;                   // round 3: the card's latch open
  uint32_t epoch = 0;                    // round 3: bumped when the latch reopens after a probe that answered
  bool cardAnswers() const override { return answers; }
  uint32_t cardEpoch() const override { return epoch; }
  mutable int readRanges = 0;
  mutable long bytesRead = 0;

  long size(const std::string& path) const override {
    auto it = files.find(path);
    return it == files.end() ? 0 : (long)it->second.size();
  }
  long append(const std::string& path, const std::string& bytes) override {
    std::string& f = files[path];
    const long off = (long)f.size();
    f += bytes;
    return off;
  }
  std::string readAll(const std::string& path) const override {
    auto it = files.find(path);
    return it == files.end() ? std::string() : it->second;
  }
  std::string readRange(const std::string& path, long offset, long len) const override {
    readRanges++;
    auto it = files.find(path);
    if (it == files.end() || unreadable.count(path) || offset < 0 || len < 0) return std::string();
    const auto bf = badFrom.find(path);
    if (bf != badFrom.end() && offset + len > bf->second) return badReads++, std::string();
    if ((size_t)(offset + len) > it->second.size()) return std::string();
    bytesRead += len;
    return it->second.substr((size_t)offset, (size_t)len);
  }
  void forEachName(const std::string& dir, const std::function<void(const char*)>& fn) const override {
    const std::string prefix = dir + "/";
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.compare(0, prefix.size(), prefix) == 0;
         ++it) {
      const char* rest = it->first.c_str() + prefix.size();
      if (std::strchr(rest, '/') == nullptr) fn(rest);
    }
  }
  std::vector<std::string> list(const std::string& dir) const override {
    std::vector<std::string> out;
    forEachName(dir, [&](const char* n) { out.push_back(n); });
    return out;
  }
  bool remove(const std::string& path) override { return files.erase(path) > 0; }
  bool exists(const std::string& path) const override { return files.count(path) > 0; }
};

const uint32_t kDay0 = 20400;   // 2025-11-08, an epoch day: rows land in distinct day-streams

std::string idOf(uint32_t n) {
  char b[16];
  snprintf(b, sizeof(b), "m%08x", (unsigned)n);
  return b;
}

// One chat ("c1") interleaved with trace rows and another chat, over several days: the
// cursor must skip what the filters drop and keep the chat's rows in id order.
struct Corpus {
  std::vector<EpisodicMessage> all;   // oldest first
  uint32_t seq = 0;
  void add(uint32_t day, const std::string& sess, MsgKind kind, const std::string& role, size_t bytes) {
    EpisodicMessage m;
    m.id = idOf(++seq);
    m.sessionId = sess;
    m.tsHours = (kDay0 + day) * 24 + (seq % 24);
    m.role = role;
    m.kind = kind;
    m.text = "row " + m.id + " " + std::string(bytes, 'x');
    all.push_back(m);
  }
  // `days` days of `perDay` exchanges in c1, each followed by a trace row and a row of c2.
  static Corpus make(int days, int perDay, size_t bytes = 200) {
    Corpus c;
    for (int d = 0; d < days; d++)
      for (int i = 0; i < perDay; i++) {
        c.add((uint32_t)d, "c1", MsgKind::Message, "user", bytes);
        c.add((uint32_t)d, "c1", MsgKind::ToolOutput, "tool", bytes);
        c.add((uint32_t)d, "c2", MsgKind::Message, "user", bytes);
        c.add((uint32_t)d, "c1", MsgKind::Message, "assistant", bytes);
      }
    return c;
  }
  // The chat's conversation rows strictly after `after`, oldest first.
  std::vector<std::string> expectAfter(const std::string& after) const {
    std::vector<std::string> out;
    for (const auto& m : all)
      if (m.sessionId == "c1" && m.kind == MsgKind::Message && epiIdSuffix(m.id) > epiIdSuffix(after))
        out.push_back(m.id);
    return out;
  }
};

MsgQuery chatAfter(const std::string& after, int limit, bool cold = false) {
  MsgQuery q;
  q.sessionId = "c1";
  q.haveKind = true;
  q.kind = MsgKind::Message;
  q.limit = limit;
  q.after = after;
  q.coldScan = cold;
  return q;
}

// Every page of an after-read from `start` until the store says nothing newer is left.
std::vector<std::string> pageAll(const EpisodicStore& s, const std::string& start, int limit, bool cold,
                                 int* pages = nullptr, std::string* unreadable = nullptr) {
  std::vector<std::string> out;
  std::string cursor = start;
  for (int p = 0; p < 400; p++) {
    EpiQueryInfo info;
    const auto rows = s.query(chatAfter(cursor, limit, cold), &info);
    for (const auto& m : rows) out.push_back(m.id);
    if (unreadable && !info.unreadable.empty()) *unreadable = info.unreadable;
    if (pages) *pages = p + 1;
    if (!info.newerExists) break;
    TEST_ASSERT_FALSE_MESSAGE(info.nextAfter.empty(), "a page that says more is newer names its cursor");
    cursor = info.nextAfter;
  }
  return out;
}

void assertSame(const std::vector<std::string>& want, const std::vector<std::string>& got) {
  TEST_ASSERT_EQUAL_MESSAGE((int)want.size(), (int)got.size(), "rows after the cursor, no gap and no repeat");
  for (size_t i = 0; i < want.size(); i++) TEST_ASSERT_EQUAL_STRING(want[i].c_str(), got[i].c_str());
}

}  // namespace

// Lane E2-SRCH5: the device's own first rows hold the smallest ids (here two of another session with the SAME ids as
// the chat's first rows, the classic's bench store) and sit at the start of the newest day, which the boot scan
// indexes; older days are still unindexed. An after read from any row id (the earlier engine's fold from the summary's
// last row, coldScan off; engine 2's row source, on) gives every row newer than the cursor once, oldest first. Before
// the cure a cursor above the smallest indexed id read the index only and skipped the unindexed rows.
static void test_low_id_rows_in_the_boot_index_never_hide_the_unindexed_rows() {
  Corpus c;
  c.seq = 100;
  for (int d = 0; d < 6; d++)
    for (int i = 0; i < 15; i++) {
      c.add((uint32_t)d, "c1", MsgKind::Message, "user", 1500);
      c.add((uint32_t)d, "c2", MsgKind::Message, "user", 1500);
      c.add((uint32_t)d, "c1", MsgKind::Message, "assistant", 1500);
    }
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (uint32_t id : {101u, 102u}) {   // minted before the import, same counter: the chat's first two ids again
      EpisodicMessage m;
      m.id = idOf(id);
      m.sessionId = "sys";
      m.tsHours = (kDay0 + 5) * 24;
      m.role = "system";
      m.text = "device started";
      w.addMessage(m);
    }
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(80, 0);
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  for (bool cold : {false, true})
    for (size_t k = 0; k < c.all.size(); k += 7) {
      const std::string after = c.all[k].id;
      assertSame(c.expectAfter(after), pageAll(s, after, 9, cold));
    }
  assertSame(c.expectAfter(idOf(0)), pageAll(s, idOf(0), 9, false));
}

// The reference store: strictly newer, oldest first, the limit, and `before` still bounds it.
static void test_in_memory_rows_after_a_cursor_oldest_first() {
  const Corpus c = Corpus::make(3, 10);
  InMemoryEpisodicStore s(100000);
  for (const auto& m : c.all) s.addMessage(m);
  const std::string after = idOf(37);
  const auto want = c.expectAfter(after);
  const auto page = s.query(chatAfter(after, 5));
  TEST_ASSERT_EQUAL(5, (int)page.size());
  for (int i = 0; i < 5; i++) TEST_ASSERT_EQUAL_STRING(want[(size_t)i].c_str(), page[(size_t)i].id.c_str());
  assertSame(want, pageAll(s, after, 7, false));
  // Both cursors: the rows between them, oldest first.
  MsgQuery q = chatAfter(idOf(10), 100);
  q.before = idOf(30);
  const auto between = s.query(q);
  TEST_ASSERT_TRUE(!between.empty());
  for (const auto& m : between) {
    TEST_ASSERT_TRUE(epiIdSuffix(m.id) > 10 && epiIdSuffix(m.id) < 30);
  }
  for (size_t i = 1; i < between.size(); i++)
    TEST_ASSERT_TRUE(epiIdSuffix(between[i - 1].id) < epiIdSuffix(between[i].id));
  // Nothing newer than the newest row.
  EpiQueryInfo info;
  TEST_ASSERT_EQUAL(0, (int)s.query(chatAfter(c.all.back().id, 10), &info).size());
  TEST_ASSERT_FALSE(info.newerExists);
}

// The SD log, every row in its RAM ring: the same rows, and not one card read.
static void test_ring_resident_after_reads_no_card() {
  const Corpus c = Corpus::make(2, 12);
  FakeFs fs;
  AppendLogEpisodicStore s(fs, "/mem/episodic", 512);
  for (const auto& m : c.all) s.addMessage(m);
  fs.readRanges = 0;
  assertSame(c.expectAfter(idOf(9)), pageAll(s, idOf(9), 6, false));
  TEST_ASSERT_EQUAL_MESSAGE(0, fs.readRanges, "a ring-resident history answers from RAM");
}

// The index beyond the ring: rows come off the card in blocks under the per-call budget,
// and a stopped call names the cursor that continues exactly after its last row.
static void test_index_after_pages_under_the_read_budget() {
  const Corpus c = Corpus::make(4, 20, 9000);   // ~9 KB rows: the 128 KB budget stops a call early
  FakeFs fs;
  AppendLogEpisodicStore s(fs, "/mem/episodic", 16);
  for (const auto& m : c.all) s.addMessage(m);
  TEST_ASSERT_EQUAL_INT((int)c.all.size(), s.hydrate(0, 0));
  int pages = 0;
  const std::string after = idOf(3);
  assertSame(c.expectAfter(after), pageAll(s, after, 200, false, &pages));
  TEST_ASSERT_TRUE_MESSAGE(pages > 1, "the per-call budget paged the read");
  // Each call stays inside the budget (plus one row, the first read of a call).
  fs.bytesRead = 0;
  EpiQueryInfo info;
  s.query(chatAfter(after, 200), &info);
  TEST_ASSERT_TRUE(info.newerExists);
  TEST_ASSERT_TRUE_MESSAGE(fs.bytesRead <= (long)(kIndexBytesPerCall + kColdWindow), std::to_string(fs.bytesRead).c_str());
}

// The cold region (rows the boot scan never indexed): an after-read with coldScan walks it
// forward from the cursor, pages with a byte cursor under the cold budget and continues
// into the index with no gap. Without coldScan it does not read the cold region and says
// rows may be missing below the index.
static void test_cold_after_reads_forward_then_joins_the_index() {
  const Corpus c = Corpus::make(6, 15, 1500);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(80, 0);   // a truncated boot: only the newest 80 rows are indexed
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  const std::string after = idOf(5);   // the summary's last row, far below the index
  int pages = 0;
  const auto got = pageAll(s, after, 1000, true, &pages);
  assertSame(c.expectAfter(after), got);
  TEST_ASSERT_TRUE_MESSAGE(pages > 1, "the cold budget paged the walk");
  // Every call within the cold budget (and the index's).
  EpiQueryInfo info;
  fs.bytesRead = 0;
  s.query(chatAfter(after, 1000, true), &info);
  TEST_ASSERT_TRUE(fs.bytesRead <= (long)(kColdMaxBytes + kColdWindowMax + kIndexBytesPerCall));
  TEST_ASSERT_TRUE(info.newerExists);
  TEST_ASSERT_TRUE_MESSAGE(info.nextAfter.find(':') != std::string::npos, "a cold page continues by byte cursor");
  // An after read walks the gap whether or not it asked for a cold scan: its reader (the
  // fold, from the summary's last row) must never be handed the index's rows as if they
  // followed the cursor.
  assertSame(c.expectAfter(after), pageAll(s, after, 1000, false));
}

// Rows stored before the clock was set sit in the day-0 stream, which a restart indexes first:
// the index is then out of id order. An after read still pages in id order, losing nothing.
static void test_after_reads_follow_ids_when_the_index_does_not() {
  FakeFs fs;
  std::vector<std::string> want;
  uint32_t seq = 0;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 512);
    for (int i = 0; i < 30; i++) {
      EpisodicMessage m;
      m.id = idOf(++seq);
      m.sessionId = "c1";
      m.role = "user";
      m.kind = MsgKind::Message;
      // A reboot with no clock in the middle: rows 11-15 are stamped with boot hours (day 0).
      m.tsHours = (i >= 10 && i < 15) ? (uint32_t)i : (kDay0 + (i < 10 ? 0u : 1u)) * 24 + 1;
      m.text = "row " + m.id;
      w.addMessage(m);
      if (i >= 3) want.push_back(m.id);
    }
  }
  for (int ring : {512, 4}) {   // the RAM ring alone, and the index read off the card
    AppendLogEpisodicStore s(fs, "/mem/episodic", ring);
    s.hydrate(0, 0);
    std::vector<uint32_t> order;
    s.forEachIndexed([&](uint32_t, uint32_t, uint32_t, uint32_t sfx) { order.push_back(sfx); });
    TEST_ASSERT_EQUAL_UINT32(11, order.front());   // the day-0 rows come first in the index
    assertSame(want, pageAll(s, idOf(3), 4, false));
  }
}

// A chat row for the two no-clock tests: `hours` picks its day-stream.
static EpisodicMessage chatRow(uint32_t n, uint32_t hours, size_t bytes) {
  EpisodicMessage m;
  m.id = idOf(n);
  m.sessionId = "c1";
  m.role = "user";
  m.kind = MsgKind::Message;
  m.tsHours = hours;
  m.text = "row " + m.id + " " + std::string(bytes, 'x');
  return m;
}

// Rows stored before the clock was set sit in a no-clock day-stream (day 0), whose ids
// interleave with the dated days'. A boot scan that stopped early leaves it unindexed (day 0
// sorts oldest), and the card alone cannot put its rows in id order: a forward read below the
// index would hand day-0 rows out ahead of older dated rows, and a reader that pages by the
// last id (the fold) would then anchor past rows it never read. So the read names the stream
// and returns nothing (its reader waits), and once the background indexing has read the card
// the same read is whole and in id order.
static void test_a_cold_no_clock_stream_is_named_not_misordered() {
  FakeFs fs;
  std::vector<std::string> want;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 512);
    for (uint32_t i = 1; i <= 300; i++) {
      // Rows 41-120 arrive during a restart with no clock (boot hours 0-7: day 0).
      const uint32_t hours = (i > 40 && i <= 120) ? (i - 41) / 10 : (kDay0 + (i <= 40 ? 0u : 1u)) * 24 + 1;
      w.addMessage(chatRow(i, hours, 200));
      if (i > 5) want.push_back(idOf(i));
    }
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 16);
  s.hydrate(40, 0);   // a truncated boot scan: the newest rows only
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  EpiQueryInfo info;
  const auto rows = s.query(chatAfter(idOf(5), 24), &info);
  TEST_ASSERT_TRUE_MESSAGE(rows.empty(), rows.empty() ? "" : rows.front().id.c_str());
  TEST_ASSERT_TRUE_MESSAGE(info.unreadable.compare(0, 2, "0:") == 0, info.unreadable.c_str());
  TEST_ASSERT_FALSE(info.newerExists);
  while (s.backfillStep()) {
  }
  TEST_ASSERT_FALSE(s.hydrateTruncated());
  assertSame(want, pageAll(s, idOf(5), 24, false));
}

// v5.1.2 fix review E: a cold no-clock stream blocks only the cursors it could hold rows after.
// A cursor newer than every row of the stream (the fold of a chat whose anchor is past the
// boot with no clock) reads on, in id order, while the stream is still cold.
static void test_a_cold_no_clock_stream_does_not_block_newer_cursors() {
  FakeFs fs;
  std::vector<std::string> want;
  const uint32_t kAfter = 200;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 512);
    for (uint32_t i = 1; i <= 300; i++) {
      // Rows 41-120 arrive during a restart with no clock (boot hours 0-7: day 0).
      const uint32_t hours = (i > 40 && i <= 120) ? (i - 41) / 10 : (kDay0 + (i <= 40 ? 0u : 1u + (i - 121) / 60)) * 24 + 1;
      w.addMessage(chatRow(i, hours, 200));
      if (i > kAfter) want.push_back(idOf(i));
    }
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 16);
  s.hydrate(40, 0);   // the newest rows only: the no-clock stream stays cold
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  EpiQueryInfo info;
  s.query(chatAfter(idOf(kAfter), 24), &info);
  TEST_ASSERT_TRUE_MESSAGE(info.unreadable.empty(), info.unreadable.c_str());
  assertSame(want, pageAll(s, idOf(kAfter), 24, false));
  EpiQueryInfo older;   // a cursor the stream could hold rows after is still blocked
  TEST_ASSERT_TRUE(s.query(chatAfter(idOf(50), 24), &older).empty());
  TEST_ASSERT_TRUE(older.unreadable.compare(0, 2, "0:") == 0);
}

// Fix review, candidate 2: the store says when a byte cursor is stale (its index completed, so
// the position the cursor names is gone), and only then. The real end of a cold walk reached
// through a byte cursor, while the index is still truncated, is an empty page with no flag.
static void test_the_store_names_a_stale_byte_cursor_and_only_that() {
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 512);
    for (uint32_t i = 1; i <= 400; i++) {   // c1's rows first, then other chats' rows on later days
      EpisodicMessage m = chatRow(i, (kDay0 + (i - 1) / 50) * 24 + 1, 600);
      if (i > 20) m.sessionId = "other";
      w.addMessage(m);
    }
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 16);
  s.hydrate(30, 0);   // a truncated boot scan: c1 is all cold
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  std::string cursor = idOf(20);   // after c1's last row: cold bytes with none of its rows
  bool sawByte = false;
  for (int call = 0; call < 50; call++) {
    EpiQueryInfo info;
    const auto rows = s.query(chatAfter(cursor, 24), &info);
    TEST_ASSERT_TRUE(rows.empty());
    TEST_ASSERT_FALSE_MESSAGE(info.cursorStale, "the real end is never named stale");
    if (!info.newerExists) break;   // the real end
    cursor = info.nextAfter;
    sawByte = sawByte || cursor.find(':') != std::string::npos;
  }
  TEST_ASSERT_TRUE_MESSAGE(sawByte, "the walk went on by byte cursor");
  while (s.backfillStep()) {
  }
  TEST_ASSERT_FALSE(s.hydrateTruncated());
  EpiQueryInfo stale;
  TEST_ASSERT_TRUE(s.query(chatAfter(cursor.find(':') != std::string::npos ? cursor : "3:0", 24), &stale).empty());
  TEST_ASSERT_TRUE_MESSAGE(stale.cursorStale, "a byte cursor on a complete index is named stale");
}

// A no-clock stream that is wholly indexed (it began this session) does not move where the
// cold walk starts: the walk still begins at the cursor's own dated day, so a page the cold
// budget cuts short continues by byte cursor past the cursor row, never from the first day
// (which would hand out rows at or before the cursor as if they followed it).
static void test_a_no_clock_stream_does_not_move_the_cold_start() {
  FakeFs fs;
  std::vector<std::string> want;
  const uint32_t kRows = 400, kAfter = 330;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (uint32_t i = 1; i <= kRows; i++) {   // five dated days of 80 rows
      w.addMessage(chatRow(i, (kDay0 + (i - 1) / 80) * 24 + 1, 600));
      if (i > kAfter) want.push_back(idOf(i));
    }
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(20, 0);   // rows 381-400 indexed: the cursor's day is cold below them
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  for (uint32_t i = kRows + 1; i <= kRows + 6; i++) {   // this session, before the clock is set
    s.addMessage(chatRow(i, 0, 600));
    want.push_back(idOf(i));
  }
  assertSame(want, pageAll(s, idOf(kAfter), 1000, false));
}

// A day-stream the card will not read is named as an unreadable span; the rows after it
// still come back, in order.
static void test_an_unreadable_span_is_reported() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string bad = s.dayFile(kDay0 + 1);
  fs.unreadable.insert(bad);
  std::string span;
  const auto got = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_FALSE_MESSAGE(span.empty(), "the unread day is named");
  TEST_ASSERT_TRUE_MESSAGE(span.find(std::to_string(kDay0 + 1)) == 0, span.c_str());
  // Every row of the other days, in order.
  std::vector<std::string> want;
  for (const auto& id : c.expectAfter(idOf(2))) {
    bool onBad = false;
    for (const auto& m : c.all)
      if (m.id == id) onBad = m.tsHours / 24 == kDay0 + 1;
    if (!onBad) want.push_back(id);
  }
  assertSame(want, got);
}

// Lane E2-Z73: a span of a day-stream that fails (the classic's card: its 6 Dec stream reads to 64 KiB and no
// further) is named each time it is met, with the rows before it in the page counted, and read only once a boot:
// the second walk does not touch it. The rows before it and every other day's come back each time.
static void test_a_failed_span_is_read_once_a_boot_and_named_each_time() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string bad = s.dayFile(kDay0 + 1);
  fs.badFrom[bad] = fs.size(bad) / 2;
  std::string span1, span2;
  const auto first = pageAll(s, idOf(2), 1000, true, nullptr, &span1);
  const int badAfterFirst = fs.badReads;
  TEST_ASSERT_TRUE_MESSAGE(badAfterFirst >= 1, "the span was tried once");
  TEST_ASSERT_TRUE_MESSAGE(span1.find(std::to_string(kDay0 + 1)) == 0, span1.c_str());
  const auto second = pageAll(s, idOf(2), 1000, true, nullptr, &span2);
  TEST_ASSERT_EQUAL_MESSAGE(badAfterFirst, fs.badReads, "the second walk does not read the failed span again");
  TEST_ASSERT_EQUAL_STRING_MESSAGE(span1.c_str(), span2.c_str(), "and names it again");
  assertSame(first, second);
  // The rows of that day before the span came back (the first half of the stream is readable).
  int onBadDay = 0;
  for (const auto& id : first)
    for (const auto& m : c.all)
      if (m.id == id && m.tsHours / 24 == kDay0 + 1) ++onBadDay;
  TEST_ASSERT_TRUE_MESSAGE(onBadDay > 0, "the rows before the span stand");
  // Where the span fell in its page: the rows the page held before it.
  EpiQueryInfo info;
  const auto page = s.query(chatAfter(idOf(2), 1000, true), &info);
  TEST_ASSERT_FALSE(info.unreadable.empty());
  TEST_ASSERT_TRUE(info.unreadableAt > 0 && info.unreadableAt <= page.size());
  TEST_ASSERT_TRUE(page[info.unreadableAt - 1].tsHours / 24 <= kDay0 + 1);
}

// Round 3 helpers: the c1 conversation rows on day `day` of the corpus, and the walk's rows that lie on it.
int rowsOnDay(const Corpus& c, const std::vector<std::string>& got, uint32_t day) {
  int n = 0;
  for (const auto& id : got)
    for (const auto& m : c.all)
      if (m.id == id && m.tsHours / 24 == day) ++n;
  return n;
}
std::string lastIdOnDay(const Corpus& c, uint32_t day, size_t fromEnd = 0) {
  std::vector<std::string> ids;
  for (const auto& m : c.all)
    if (m.sessionId == "c1" && m.kind == MsgKind::Message && m.tsHours / 24 == day) ids.push_back(m.id);
  return ids[ids.size() - 1 - fromEnd];
}

// Round 3 (review z73-scan:0): a read that failed while the whole card was failing is not remembered, and the memory
// is forgotten when the latch reopens after a probe that answered: the day is read again and its rows come back.
static void test_e2z73_r3_a_failure_of_the_whole_card_is_tried_again_after_the_reopen() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string day1 = s.dayFile(kDay0 + 1);
  // The latch closes during the walk: the reads fail and the card does not answer.
  fs.badFrom[day1] = 0;
  fs.answers = false;
  std::string span;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_FALSE_MESSAGE(span.empty(), "the walk names what it could not read");
  // Lane E2-Z75 (ruling 156 item 4): it is held, not confirmed: tried once after the latch reopens.
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
  // The latch reopens and the card answers: the day is read once more, its rows come back, and it is forgotten.
  fs.badFrom.clear();
  fs.answers = true;
  fs.epoch++;
  span.clear();
  const auto back = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), span.c_str());
  TEST_ASSERT_TRUE(rowsOnDay(c, back, kDay0 + 1) > 0);
  TEST_ASSERT_EQUAL(0, (int)s.badSpanCount());
  // A span remembered while the card answered is forgotten when the latch reopens (the epoch moves).
  fs.badFrom[day1] = 0;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
  fs.badFrom.clear();
  fs.epoch++;
  span.clear();
  const auto again = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), span.c_str());
  TEST_ASSERT_TRUE(rowsOnDay(c, again, kDay0 + 1) > 0);
  TEST_ASSERT_EQUAL(0, (int)s.badSpanCount());
  // hydrate starts with no memory either.
  fs.badFrom[day1] = 0;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
  s.hydrate(40, 0);
  TEST_ASSERT_EQUAL(0, (int)s.badSpanCount());
}

// Round 3 (review z73-scan:1 and z73-text-and-seams:2): a second walk from an id cursor inside the bad day (the more-
// cursor path) reads none of the bad range: its probes and its windows stop at the span's start. The rows before the
// span are served, and the memory holds one entry.
static void test_e2z73_r3_a_walk_from_a_cursor_inside_the_bad_day_never_reads_the_span() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string bad = s.dayFile(kDay0 + 1);
  fs.badFrom[bad] = fs.size(bad) / 2;
  std::string span;
  const auto first = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_FALSE(span.empty());
  const int readsBefore = fs.badReads;
  const int servedOnBad = rowsOnDay(c, first, kDay0 + 1);
  TEST_ASSERT_TRUE(servedOnBad > 1);
  // A cursor inside the bad day, before the span: the rows from it to the span, then the span named again.
  const std::string cursor = lastIdOnDay(c, kDay0 + 1, 0);   // a row near the day's end: inside the span
  std::string early;
  for (const auto& id : first)
    for (const auto& m : c.all)
      if (m.id == id && m.tsHours / 24 == kDay0 + 1) early = early.empty() ? id : early;
  span.clear();
  const auto second = pageAll(s, early, 1000, true, nullptr, &span);
  TEST_ASSERT_EQUAL_MESSAGE(readsBefore, fs.badReads, "no read of the bad range");
  TEST_ASSERT_EQUAL_MESSAGE(servedOnBad - 1, rowsOnDay(c, second, kDay0 + 1), "the rows before the span, after the cursor");
  TEST_ASSERT_FALSE(span.empty());
  span.clear();
  (void)pageAll(s, cursor, 1000, true, nullptr, &span);
  TEST_ASSERT_EQUAL_MESSAGE(readsBefore, fs.badReads, "no read of the bad range from a cursor inside it");
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
}

// Round 3 (review z73-scan:2 and z73-text-and-seams:0): two bad spans with readable rows between them. Every page
// names at most one; the page ends at the second, and the next page names it: no span is left unnamed, and every
// readable row comes back once.
static void test_e2z73_r3_two_bad_spans_are_both_named_and_every_readable_row_comes_back() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string b1 = s.dayFile(kDay0 + 1), b2 = s.dayFile(kDay0 + 2);
  fs.badFrom[b1] = fs.size(b1) / 2;
  fs.badFrom[b2] = fs.size(b2) / 2;
  std::vector<std::string> spans, got;
  // From a row early on the first bad day: one cold query reaches both day-streams (two files a query).
  std::string cursor = lastIdOnDay(c, kDay0 + 1, 19);   // the day's first conversation row
  const std::vector<std::string> want = c.expectAfter(cursor);
  for (int p = 0; p < 400; p++) {
    EpiQueryInfo info;
    const auto rows = s.query(chatAfter(cursor, 1000, true), &info);
    for (const auto& m : rows) got.push_back(m.id);
    if (!info.unreadable.empty()) spans.push_back(info.unreadable);
    if (!info.newerExists) break;
    cursor = info.nextAfter;
  }
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)spans.size(), "both spans named");
  TEST_ASSERT_TRUE(spans[0].find(std::to_string(kDay0 + 1)) == 0);
  TEST_ASSERT_TRUE(spans[1].find(std::to_string(kDay0 + 2)) == 0);
  std::vector<std::string> uniq = got;
  std::sort(uniq.begin(), uniq.end());
  TEST_ASSERT_TRUE_MESSAGE(std::unique(uniq.begin(), uniq.end()) == uniq.end(), "no row twice");
  TEST_ASSERT_TRUE(rowsOnDay(c, got, kDay0 + 1) > 0 && rowsOnDay(c, got, kDay0 + 2) > 0);
  for (const auto& id : want)
    if (std::find(got.begin(), got.end(), id) == got.end()) {
      bool onSpan = false;
      for (const auto& m : c.all)
        if (m.id == id) onSpan = m.tsHours / 24 == kDay0 + 1 || m.tsHours / 24 == kDay0 + 2;
      TEST_ASSERT_TRUE_MESSAGE(onSpan, ("a readable row lost: " + id).c_str());
    }
}

// Round 3 (review z73-text-and-seams:1): a day bad from byte 0 that lies wholly before the cursor is not named again
// after it, and is not probed on the card again.
static void test_e2z73_r3_a_span_before_the_cursor_is_not_named_after_it() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string bad = s.dayFile(kDay0 + 2);   // the day search's first probe
  fs.badFrom[bad] = 0;
  std::string span;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_FALSE(span.empty());
  const int reads = fs.badReads;
  span.clear();
  const std::string cursor = lastIdOnDay(c, kDay0 + 3, 5);   // a row in a later day
  const auto got = pageAll(s, cursor, 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), ("named after the cursor: " + span).c_str());
  TEST_ASSERT_EQUAL_MESSAGE(reads, fs.badReads, "the bad day was not probed again");
  assertSame(c.expectAfter(cursor), got);
}

// Lane E2-Z75 (ruling 156 item 4): three bad regions on a card that answers; their failed reads close the latch, and
// it reopens, twice. A span is tried once after a reopening and confirmed when it fails again: after the second cycle
// no bad region is read again and the latch stays open. A remount that answered with the latch open forgets them.
struct LatchFs : FakeFs {
  nimbus::card::CardLatch latch;
  mutable uint32_t now = 1000;
  mutable int refused = 0;
  bool cardAnswers() const override { return latch.usable(); }
  uint32_t cardEpoch() const override { return latch.epoch(); }
  uint32_t mounts = 0;
  uint32_t cardMounts() const override { return mounts; }
  std::string readRange(const std::string& path, long offset, long len) const override {
    if (!latch.admit()) return refused++, std::string();
    const int before = badReads;
    std::string s = FakeFs::readRange(path, offset, len);
    now += 50;
    const_cast<nimbus::card::CardLatch&>(latch).note(badReads == before, 5, now);
    return s;
  }
  void reopen() {
    now += 6000;
    TEST_ASSERT_TRUE(latch.beginProbe(now, true));
    latch.endProbe(true, now);
  }
};
static void test_e2z75_three_bad_regions_settle_after_two_latch_cycles() {
  const Corpus c = Corpus::make(6, 10, 600);
  LatchFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  for (uint32_t d : {1u, 2u, 3u}) fs.badFrom[s.dayFile(kDay0 + d)] = fs.size(s.dayFile(kDay0 + d)) / 2;
  fs.latch.note(true, 5, fs.now);   // the card answered once
  int cycles = 0;
  for (int walk = 0; walk < 6; ++walk) {
    const int reads = fs.badReads;
    std::string span;
    (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
    if (!fs.latch.usable()) {
      fs.reopen();
      ++cycles;
      continue;
    }
    if (cycles >= 2) {
      TEST_ASSERT_EQUAL_MESSAGE(reads, fs.badReads, "a bad region read again after the second cycle");
      TEST_ASSERT_TRUE(fs.latch.usable());
    }
  }
  TEST_ASSERT_EQUAL_MESSAGE(2, cycles, "the latch closed and reopened twice, then stayed open");
  // A remount that answered with the latch open: every span is forgotten (the card may be another one).
  fs.mounts++;
  fs.badFrom.clear();
  std::string span;
  const auto back = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), span.c_str());
  TEST_ASSERT_TRUE(rowsOnDay(c, back, kDay0 + 2) > 0);
}

// Lane E2-Z75 (z73-span-memory:2): an id-cursor walk keeps the latest span held before the cursor is decided: D1 bad
// from its middle, D2 bad from 0, the cursor in D2's readable start... D2 is named, not D1.
static void test_e2z75_the_latest_held_span_is_the_one_named() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string d1 = s.dayFile(kDay0 + 1), d2 = s.dayFile(kDay0 + 2);
  fs.badFrom[d1] = fs.size(d1) / 2;
  fs.badFrom[d2] = 0;
  std::string span;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);   // both remembered
  // A cursor whose row lies in D2 (its rows are unreadable now, but the cursor names one of them).
  const std::string cursor = lastIdOnDay(c, kDay0 + 2, 10);
  span.clear();
  (void)pageAll(s, cursor, 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.find(std::to_string(kDay0 + 2) + ":") == 0, ("named: " + span).c_str());
}

// Lane E2-Z75 (z73-span-memory:1): a remount that answered while the latch stayed open forgets the spans (the card
// may be another one): the day is read again.
static void test_e2z75_a_remount_with_the_latch_open_forgets_the_spans() {
  const Corpus c = Corpus::make(5, 10, 600);
  LatchFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  fs.latch.note(true, 5, fs.now);
  const std::string bad = s.dayFile(kDay0 + 1);
  fs.badFrom[bad] = fs.size(bad) / 2;
  std::string span;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
  TEST_ASSERT_TRUE(fs.latch.usable());
  fs.badFrom.clear();   // a good card in the slot
  fs.mounts++;
  span.clear();
  const auto back = pageAll(s, idOf(2), 1000, true, nullptr, &span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), span.c_str());
  assertSame(c.expectAfter(idOf(2)), back);
}

// Lane E2-Z75 (z73-span-naming:2, round 2 item 5): for engine 2's reads (MsgQuery::nameIndexSpans) a block of the
// indexed region that will not read is named as a span of its own byte range only and not read again for the rows
// that follow; the rows after it, and rows appended later, come back. The earlier engine's reads (no flag) are as at
// the base: the rows of the block drop out, nothing is named, the rest comes back.
struct BlockFs : FakeFs {
  std::string badPath;
  long badLo = 0, badHi = 0;   // reads that touch [badLo, badHi) fail
  std::string readRange(const std::string& path, long offset, long len) const override {
    if (path == badPath && offset < badHi && offset + len > badLo) return badReads++, std::string();
    return FakeFs::readRange(path, offset, len);
  }
};
std::vector<std::string> pageAllNamed(const EpisodicStore& s, const std::string& start, bool name, std::string& span) {
  std::vector<std::string> out;
  std::string cursor = start;
  for (int p = 0; p < 400; p++) {
    EpiQueryInfo info;
    MsgQuery q = chatAfter(cursor, 1000, false);
    q.nameIndexSpans = name;
    for (const auto& m : s.query(q, &info)) out.push_back(m.id);
    if (!info.unreadable.empty() && span.empty()) span = info.unreadable;
    if (!info.newerExists) break;
    cursor = info.nextAfter;
  }
  return out;
}
static void test_e2z75_an_indexed_block_that_will_not_read_names_the_rest_of_that_days_indexed_rows() {
  const Corpus c = Corpus::make(3, 20, 300);
  BlockFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 8);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 8);
  s.hydrate(100000, 0);   // every row indexed; the ring holds the newest 8
  TEST_ASSERT_FALSE(s.hydrateTruncated());
  fs.badPath = s.dayFile(kDay0 + 1);
  fs.badLo = fs.size(fs.badPath) / 3;
  fs.badHi = fs.badLo + 200;
  // The earlier engine's read: as at the base.
  std::string span;
  const auto base = pageAllNamed(s, idOf(2), false, span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), ("named for the earlier engine: " + span).c_str());
  // Engine 2's read: named, its own range only, the block read once.
  fs.badReads = 0;
  const auto got = pageAllNamed(s, idOf(2), true, span);
  TEST_ASSERT_FALSE_MESSAGE(span.empty(), "the block that would not read is named");
  TEST_ASSERT_TRUE_MESSAGE(span.find(std::to_string(kDay0 + 1) + ":") == 0, span.c_str());
  // Ruling 159: the span runs to the day's last indexed row (here the end of the day file); one failing read.
  const long to = std::atol(span.c_str() + span.find('-') + 1);
  TEST_ASSERT_EQUAL_MESSAGE(fs.size(fs.badPath) - 1, to, span.c_str());   // the last row's bytes, its newline after
  TEST_ASSERT_EQUAL_MESSAGE(1, fs.badReads, "the failed block read again");
  // The rows outside that day come back: what is missing against the base read lies in the bad day.
  for (const auto& id : base)
    if (std::find(got.begin(), got.end(), id) == got.end()) {
      bool onBad = false;
      for (const auto& m : c.all)
        if (m.id == id) onBad = m.tsHours / 24 == kDay0 + 1;
      TEST_ASSERT_TRUE_MESSAGE(onBad, ("a row of another day lost: " + id).c_str());
    }
  TEST_ASSERT_EQUAL(rowsOnDay(c, base, kDay0 + 2), rowsOnDay(c, got, kDay0 + 2));
}

// Round 2 (span-memory-latch:0): in the indexed region a span that reads on its one retry after a reopening is
// forgotten; a later failure elsewhere in that day is a span of its own, never the old one confirmed from its start.
static void test_e2z75_r2_an_indexed_span_that_reads_on_its_retry_is_forgotten() {
  const Corpus c = Corpus::make(3, 20, 300);
  struct EpochBlockFs : BlockFs {
    uint32_t epoch = 0;
    uint32_t cardEpoch() const override { return epoch; }
  } fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 8);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 8);
  s.hydrate(100000, 0);
  fs.badPath = s.dayFile(kDay0 + 1);
  const long size = fs.size(fs.badPath);
  fs.badLo = size / 4;
  fs.badHi = fs.badLo + 200;
  std::string span;
  (void)pageAllNamed(s, idOf(2), true, span);
  TEST_ASSERT_EQUAL(1, (int)s.badSpanCount());
  fs.epoch++;          // the latch reopened
  fs.badLo = fs.badHi = 0;   // the block reads now
  span.clear();
  (void)pageAllNamed(s, idOf(2), true, span);
  TEST_ASSERT_TRUE_MESSAGE(span.empty(), span.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)s.badSpanCount(), "it read on its retry: forgotten");
  // A later failure elsewhere in that day: named from its own start.
  fs.badLo = size * 3 / 4;
  fs.badHi = fs.badLo + 200;
  span.clear();
  (void)pageAllNamed(s, idOf(2), true, span);
  const long from = std::atol(span.c_str() + span.find(':') + 1);
  TEST_ASSERT_TRUE_MESSAGE(from > size / 2, ("confirmed from the old start: " + span).c_str());
}

// Round 2 (span-memory-latch:1): a held span is never dropped. The cursor is the last readable row before day 1's bad
// region, day 2 is bad from 0, day 3 reads: day 1's span (which holds the cursor's successors) is named, and then day
// 2's.
static void test_e2z75_r2_a_held_span_is_named_when_a_second_one_is_met() {
  const Corpus c = Corpus::make(5, 10, 600);
  FakeFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 64);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 64);
  s.hydrate(40, 0);
  const std::string d1 = s.dayFile(kDay0 + 1), d2 = s.dayFile(kDay0 + 2);
  // Day 1 bad from the line after its middle record: the cursor is that record (the last one that reads).
  const std::string& f1 = fs.files[d1];
  size_t mid = f1.find('\n', f1.size() / 2);
  const size_t lineStart = f1.rfind('\n', mid - 1) + 1;
  const size_t idAt = f1.find("\"id\":\"", lineStart) + 6;
  const std::string cursor = f1.substr(idAt, f1.find('"', idAt) - idAt);
  fs.badFrom[d1] = (long)mid + 1;
  fs.badFrom[d2] = 0;
  std::string span;
  (void)pageAll(s, idOf(2), 1000, true, nullptr, &span);   // both remembered
  std::vector<std::string> spans;
  std::string at = cursor;
  for (int p = 0; p < 50; p++) {
    EpiQueryInfo info;
    (void)s.query(chatAfter(at, 1000, true), &info);
    if (!info.unreadable.empty()) spans.push_back(info.unreadable);
    if (!info.newerExists) break;
    at = info.nextAfter;
  }
  bool d1Named = false, d2Named = false;
  for (const auto& sp : spans) {
    d1Named = d1Named || sp.find(std::to_string(kDay0 + 1) + ":") == 0;
    d2Named = d2Named || sp.find(std::to_string(kDay0 + 2) + ":") == 0;
  }
  TEST_ASSERT_TRUE_MESSAGE(d1Named, "day 1's span, which holds the rows after the cursor, was dropped");
  TEST_ASSERT_TRUE(d2Named);
}

// Closing (spans-and-engine1:1): a failed cold window on the floor day (part cold, part indexed, a truncated hydrate)
// is remembered to the cold walk's own end: engine 2's read gets that day's indexed rows back.
std::vector<std::string> walkNamed(const EpisodicStore& s, const std::string& start, std::vector<std::string>& spans) {
  std::vector<std::string> out;
  std::string cursor = start;
  for (int p = 0; p < 400; p++) {
    EpiQueryInfo info;
    MsgQuery q = chatAfter(cursor, 1000, true);
    q.nameIndexSpans = true;
    for (const auto& m : s.query(q, &info)) out.push_back(m.id);
    if (!info.unreadable.empty()) spans.push_back(info.unreadable);
    if (!info.newerExists) break;
    cursor = info.nextAfter;
  }
  return out;
}
static void test_e2z75_c_a_cold_span_on_the_floor_day_leaves_its_indexed_rows() {
  const Corpus c = Corpus::make(5, 10, 600);
  BlockFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 8);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 8);
  s.hydrate(30, 0);   // the newest 30 rows: day 4 is part cold (its first 10 rows), part indexed
  TEST_ASSERT_TRUE(s.hydrateTruncated());
  fs.badPath = s.dayFile(kDay0 + 4);
  fs.badLo = 0;
  fs.badHi = 50;   // the floor day's first record will not read
  std::vector<std::string> spans;
  const auto got = walkNamed(s, idOf(2), spans);
  TEST_ASSERT_FALSE_MESSAGE(spans.empty(), "the cold span is named");
  // Every conversation row of day 4 among the newest 30 (the indexed ones) comes back.
  int indexed = 0, back = 0;
  for (size_t i = c.all.size() - 30; i < c.all.size(); ++i) {
    const auto& m = c.all[i];
    if (m.sessionId != "c1" || m.kind != MsgKind::Message || m.tsHours / 24 != kDay0 + 4) continue;
    ++indexed;
    back += std::find(got.begin(), got.end(), m.id) != got.end();
  }
  TEST_ASSERT_TRUE(indexed > 0);
  TEST_ASSERT_EQUAL_MESSAGE(indexed, back, "the floor day's indexed rows were dropped");
}

// Closing (spans-and-engine1:0, ruling 159): about 300 touching failed blocks of the indexed region: ONE span named to
// the day's indexed end, exactly one failing card read for that day in the walk and none in the next, the next day's
// rows returned, and a row appended to the same day after the fault returned.
static void test_e2z75_c_a_run_of_failed_blocks_is_one_span_to_the_days_indexed_end() {
  const Corpus c = Corpus::make(2, 100, 9000);   // rows of 9 KB: each its own block; two days
  BlockFs fs;
  {
    AppendLogEpisodicStore w(fs, "/mem/episodic", 8);
    for (const auto& m : c.all) w.addMessage(m);
  }
  AppendLogEpisodicStore s(fs, "/mem/episodic", 8);
  s.hydrate(100000, 0);
  TEST_ASSERT_FALSE(s.hydrateTruncated());
  fs.badPath = s.dayFile(kDay0);
  const long size = fs.size(fs.badPath);
  fs.badLo = size / 20;
  fs.badHi = size * 4 / 5;   // about 300 rows (all sessions) in a row will not read
  std::vector<std::string> spans;
  const auto got = walkNamed(s, idOf(2), spans);
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)spans.size(), "one span for the run");
  TEST_ASSERT_EQUAL_MESSAGE(size - 1, std::atol(spans[0].c_str() + spans[0].find('-') + 1), spans[0].c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1, fs.badReads, "exactly one failing read for that day");
  TEST_ASSERT_EQUAL_MESSAGE(rowsOnDay(c, c.expectAfter(idOf(2)), kDay0 + 1), rowsOnDay(c, got, kDay0 + 1),
                            "the next day's rows");
  spans.clear();
  (void)walkNamed(s, idOf(2), spans);
  TEST_ASSERT_EQUAL_MESSAGE(1, fs.badReads, "the next walk read the day again");
  // A row appended to the faulty day after the fault lies past the span: it reads.
  EpisodicMessage m;
  m.id = idOf(100000);
  m.sessionId = "c1";
  m.tsHours = kDay0 * 24 + 23;
  m.role = "user";
  m.kind = MsgKind::Message;
  m.text = "written after the fault";
  s.addMessage(m);
  spans.clear();
  const auto after = walkNamed(s, idOf(2), spans);
  TEST_ASSERT_TRUE_MESSAGE(std::find(after.begin(), after.end(), m.id) != after.end(), "the row appended after it");
}

// The photo-record overlay applies to after-reads like any other read.
static void test_the_overlay_patches_after_reads() {
  const Corpus c = Corpus::make(1, 6);
  InMemoryEpisodicStore inner(1000);
  for (const auto& m : c.all) inner.addMessage(m);
  RowTextOverlay ov;
  ov.bind(&inner);
  const std::string target = c.expectAfter(idOf(0))[3];
  ov.put(target, "[image 1/1 ref=abc] a bowl of blueberries");
  bool seen = false;
  for (const auto& m : ov.query(chatAfter(idOf(0), 100)))
    if (m.id == target) seen = m.text == "[image 1/1 ref=abc] a bowl of blueberries";
  TEST_ASSERT_TRUE(seen);
}

// A text filter on an after-read is a yes/no filter: the order stays oldest first.
static void test_text_filter_keeps_the_order() {
  Corpus c = Corpus::make(1, 8);
  c.all[8].text = "blueberries 150 g";
  c.all[20].text = "blueberries 50 g";
  InMemoryEpisodicStore s(1000);
  for (const auto& m : c.all) s.addMessage(m);
  MsgQuery q = chatAfter(idOf(0), 10);
  q.textContains = "blueberries grams";
  const auto rows = s.query(q);
  TEST_ASSERT_EQUAL(2, (int)rows.size());
  TEST_ASSERT_EQUAL_STRING(c.all[8].id.c_str(), rows[0].id.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_in_memory_rows_after_a_cursor_oldest_first);
  RUN_TEST(test_low_id_rows_in_the_boot_index_never_hide_the_unindexed_rows);
  RUN_TEST(test_ring_resident_after_reads_no_card);
  RUN_TEST(test_index_after_pages_under_the_read_budget);
  RUN_TEST(test_cold_after_reads_forward_then_joins_the_index);
  RUN_TEST(test_after_reads_follow_ids_when_the_index_does_not);
  RUN_TEST(test_a_cold_no_clock_stream_is_named_not_misordered);
  RUN_TEST(test_a_cold_no_clock_stream_does_not_block_newer_cursors);
  RUN_TEST(test_the_store_names_a_stale_byte_cursor_and_only_that);
  RUN_TEST(test_a_no_clock_stream_does_not_move_the_cold_start);
  RUN_TEST(test_an_unreadable_span_is_reported);
  RUN_TEST(test_a_failed_span_is_read_once_a_boot_and_named_each_time);
  RUN_TEST(test_e2z73_r3_a_failure_of_the_whole_card_is_tried_again_after_the_reopen);
  RUN_TEST(test_e2z73_r3_a_walk_from_a_cursor_inside_the_bad_day_never_reads_the_span);
  RUN_TEST(test_e2z73_r3_two_bad_spans_are_both_named_and_every_readable_row_comes_back);
  RUN_TEST(test_e2z73_r3_a_span_before_the_cursor_is_not_named_after_it);
  RUN_TEST(test_e2z75_three_bad_regions_settle_after_two_latch_cycles);
  RUN_TEST(test_e2z75_the_latest_held_span_is_the_one_named);
  RUN_TEST(test_e2z75_a_remount_with_the_latch_open_forgets_the_spans);
  RUN_TEST(test_e2z75_an_indexed_block_that_will_not_read_names_the_rest_of_that_days_indexed_rows);
  RUN_TEST(test_e2z75_r2_an_indexed_span_that_reads_on_its_retry_is_forgotten);
  RUN_TEST(test_e2z75_r2_a_held_span_is_named_when_a_second_one_is_met);
  RUN_TEST(test_e2z75_c_a_cold_span_on_the_floor_day_leaves_its_indexed_rows);
  RUN_TEST(test_e2z75_c_a_run_of_failed_blocks_is_one_span_to_the_days_indexed_end);
  RUN_TEST(test_the_overlay_patches_after_reads);
  RUN_TEST(test_text_filter_keeps_the_order);
  return UNITY_END();
}
