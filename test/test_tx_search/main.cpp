// test_tx_search - reading one chat's stored conversation back (lane E2-SRCH, tx/search.h):
//   - a fact stored three weeks and 600 turns back is found with a date range and without one;
//   - the remainder is true: following the cursors from the newest line reaches the start, and every
//     matching line is found exactly once across the pages (whatever the page's budget);
//   - the earlier engine's rows below the import's verbatim floor are searched after the transcript,
//     the rows the import brought over are not searched twice, engine 2's own rows never;
//   - an outside result keeps its class (the hit is marked outside), the search and view tools' own
//     results and the open turn are never searched;
//   - view's lookups: an item by q (across segments), its whole text paged exactly (a bulk payload
//     included), a photo of this conversation only;
//   - nothing is written by a search (the card is byte-identical after it), a malformed cursor is
//     refused, a refused read is Io (never "nothing found").
#include <unity.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../support/tx_battery/mem_files.h"
#include "nimbus/orch/tx/log.h"
#include "nimbus/orch/tx/old_engine.h"
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/tx/search.h"

namespace tx = nimbus::orch::tx;

void setUp() {}
void tearDown() {}

namespace {

constexpr uint64_t kNow = 1794920520ULL;    // Tue 17 Nov 2026 13:02 UTC
constexpr uint64_t kDay = 86400;
const char* kChat = "1001";

// A chat written through the real log.
struct Chat {
  txb::MemFiles files;
  tx::TxLog log{files, kChat};
  uint64_t q = 1;
  uint32_t turn = 0;
  Chat() {
    tx::HeadState h;
    TEST_ASSERT_TRUE(log.open(h).ok());
  }
  uint64_t put(tx::Item it) {
    it.q = q++;
    if (!it.turn) it.turn = turn;
    tx::StoreState s;
    const tx::Status st = log.append(it, s);
    TEST_ASSERT_TRUE_MESSAGE(st.ok() && s == tx::StoreState::Stored, st.where);
    return it.q;
  }
  uint64_t owner(const std::string& text, uint64_t t, uint64_t m = 0) {
    ++turn;
    tx::Item o;
    o.kind = tx::ItemKind::TurnOpen;
    o.t = t;
    put(o);
    tx::Item u;
    u.kind = tx::ItemKind::User;
    u.x = text;
    u.t = t;
    u.m = m;
    return put(u);
  }
  uint64_t reply(const std::string& text, uint64_t t) {
    tx::Item a;
    a.kind = tx::ItemKind::Assistant;
    a.x = text;
    a.t = t;
    a.fin = true;
    const uint64_t at = put(a);
    tx::Item e;
    e.kind = tx::ItemKind::TurnEnd;
    e.t = t;
    e.end.cause = "reply";
    put(e);
    return at;
  }
  uint64_t result(const std::string& tool, const std::string& text, uint64_t t, bool outside) {
    tx::Item c;
    c.kind = tx::ItemKind::Call;
    c.id = "c" + std::to_string(q);
    c.n = tool;
    c.args = "{}";
    c.t = t;
    put(c);
    tx::Item r;
    r.kind = tx::ItemKind::Result;
    r.id = c.id;
    r.n = tool;
    r.t = t;
    r.bytes = (uint32_t)text.size();
    r.cls = outside ? tx::ResultClass::Outside : tx::ResultClass::Receipt;
    if (outside || text.size() > tx::kTier1Receipt) {
      if (!outside) r.cls = tx::ResultClass::Bulk;
      TEST_ASSERT_TRUE(log.appendBulk(turn, text, r.handle).ok());
    } else {
      r.x = text;
    }
    return put(r);
  }
  std::string snapshot() const {
    std::string s;
    for (const auto& kv : files.files) s += kv.first + "\n" + kv.second + "\n";
    return s;
  }
};

// The earlier engine's rows of the chat, newest first by row id (the store's `before` cursor).
class FakeOld : public tx::OldRows {
 public:
  tx::Status newest(uint64_t& id) override {   // E2-Z75: the chat's newest row
    id = 0;
    for (const tx::DayRow& r : rows) id = std::max(id, r.id);
    return tx::Status::success();
  }
  std::vector<tx::DayRow> rows;   // any order
  uint32_t reads = 0;
  bool refuse = false;
  uint64_t watch = 0;   // E2-Z75: rows handed out past this id are counted in `past`
  uint32_t past = 0;
  uint32_t unbounded = 0;   // E2-Z75 round 2: reads with no bound (the catch-up's past `seen`, or the fallback)
  tx::Status read(uint64_t after, uint64_t upTo, size_t max, std::vector<tx::DayRow>& out, bool& end,
                  tx::ReadStats& st) override {
    if (refuse) return tx::Status::fail(tx::Err::Io, "fake.old");
    ++reads;
    unbounded += upTo == 0;
    std::vector<tx::DayRow> sorted = rows;
    std::sort(sorted.begin(), sorted.end(), [](const tx::DayRow& x, const tx::DayRow& y) { return x.id < y.id; });
    out.clear();
    end = true;
    for (const tx::DayRow& r : sorted) {
      if (r.id <= after) continue;
      if (upTo && r.id > upTo) break;   // E2-Z75: nothing past the bound
      if (out.size() == max) {
        end = false;
        break;
      }
      out.push_back(r);
      past += watch && r.id > watch;
    }
    st.add(1, 64 * out.size());
    return tx::Status::success();
  }
};

tx::DayRow oldRow(uint64_t id, uint64_t t, tx::RowRole role, const std::string& text, bool ours = false) {
  tx::DayRow r;
  r.id = id;
  r.t = t;
  r.role = role;
  r.text = text;
  r.ours = ours;
  return r;
}

// Three weeks of chat: 600 turns, one fact planted at the start, ordinary turns after it.
const char* kFact = "Mira's flight EZ8123 lands at 07:40 on 14 December";
uint64_t kFactQ = 0;
const uint64_t kStart = kNow - 21 * kDay;

void threeWeeks(Chat& c, uint32_t turns = 600) {
  const std::string pad(1900, 'x');   // about 2 KB a turn: the log rolls into a second segment
  for (uint32_t i = 0; i < turns; ++i) {
    const uint64_t t = kStart + i * (21 * kDay / turns);
    if (i == 3) kFactQ = c.owner(std::string("note this: ") + kFact, t);
    else c.owner("ordinary message " + std::to_string(i) + " about the garden " + pad, t);
    c.reply("ok " + std::to_string(i), t + 5);
  }
}

// Every page from the newest line to the start.
std::vector<tx::SearchOutcome> allPages(const tx::SearchDeps& d, tx::SearchAsk a, size_t maxPages = 100000) {
  std::vector<tx::SearchOutcome> pages;
  while (pages.size() < maxPages) {
    tx::SearchOutcome o;
    const tx::Status st = tx::search(d, a, o);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    pages.push_back(o);
    if (o.next.empty()) break;
    TEST_ASSERT_FALSE(o.next.empty());
    TEST_ASSERT_TRUE(tx::cursorOk(o.next));
    a.before = o.next;
  }
  return pages;
}

}  // namespace

static void test_words_match_all_case_insensitive() {
  const auto w = tx::queryWords("Mira  FLIGHT, ez8123?");
  TEST_ASSERT_EQUAL(3, (int)w.size());
  TEST_ASSERT_EQUAL_STRING("mira", w[0].c_str());
  TEST_ASSERT_TRUE(tx::matchesAll("Mira's flight EZ8123 lands", w));
  TEST_ASSERT_FALSE(tx::matchesAll("Mira's train EZ8123", w));
  TEST_ASSERT_FALSE(tx::matchesAll("anything", tx::queryWords("  ,.; ")));   // no word: nothing
  TEST_ASSERT_TRUE(tx::matchesAll("Café Zürich", tx::queryWords("café")));    // bytes over 0x7f are letters
  // A hit needs the words near each other: one line, or two lines in a row.
  const auto near = tx::queryWords("kettle hedge 18");
  TEST_ASSERT_TRUE(tx::matchesNear("a\nchecked the kettle and the hedge, 18 minutes\nb", near));
  TEST_ASSERT_TRUE(tx::matchesNear("Mira's flight:\nthe kettle hedge 18", near));
  TEST_ASSERT_TRUE(tx::matchesNear("kettle\nhedge 18", near));
  TEST_ASSERT_FALSE(tx::matchesNear("kettle\nx\nhedge 18", near));   // three lines apart
  TEST_ASSERT_TRUE(tx::matchesAll("kettle\nx\nhedge 18", near));
  TEST_ASSERT_TRUE(tx::matchesNear("one long line with kettle then hedge then 18", near));
}

static void test_a_fact_three_weeks_and_600_turns_back_is_found_without_and_with_a_range() {
  Chat c;
  threeWeeks(c);
  TEST_ASSERT_TRUE_MESSAGE(c.files.segments("/mem/tx/1001").size() >= 2, "the log rolled");
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  // No range: newest first, in pages; following the remainder reaches it.
  tx::SearchAsk a;
  a.query = "mira flight";
  const auto pages = allPages(d, a);
  size_t found = 0;
  for (const auto& p : pages)
    for (const auto& h : p.hits) {
      TEST_ASSERT_EQUAL_STRING(("r" + std::to_string(kFactQ)).c_str(), h.id.c_str());
      TEST_ASSERT_TRUE(h.source == tx::HitSource::Person);
      ++found;
    }
  TEST_ASSERT_EQUAL(1, (int)found);
  TEST_ASSERT_TRUE(pages.back().next.empty());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)pages.size(), "one call reads the whole conversation (1.3 MB)");
  TEST_ASSERT_TRUE(pages[0].complete);
  // A range that holds the day: found in one call.
  tx::SearchAsk r = a;
  r.fromT = kStart - kDay;
  r.toT = kStart + 2 * kDay;
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, r, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.hits.size());
  TEST_ASSERT_TRUE(o.next.empty());
  // A range that does not hold it: nothing, and the whole conversation was read.
  r.fromT = kNow - 3 * kDay;
  r.toT = kNow;
  TEST_ASSERT_TRUE(tx::search(d, r, o).ok());
  TEST_ASSERT_EQUAL(0, (int)o.hits.size());
  TEST_ASSERT_TRUE(o.next.empty() && o.complete);
}

// The remainder is true at any window size: the pages together hold every match exactly once.
static void test_the_remainder_is_true_and_every_match_is_found_once() {
  Chat c;
  threeWeeks(c, 300);
  for (size_t budget : {size_t(8192), size_t(20000), size_t(70000), tx::kSearchWindowBytes}) {
    tx::SearchDeps d;
    d.files = &c.files;
    d.chatKey = kChat;
    d.limits.windowBytes = budget;
    d.limits.maxHits = 5;
    tx::SearchAsk a;
    a.query = "garden";
    const auto pages = allPages(d, a);
    std::vector<std::string> ids;
    for (const auto& p : pages)
      for (const auto& h : p.hits) ids.push_back(h.id);
    TEST_ASSERT_EQUAL_MESSAGE(299, (int)ids.size(), ("budget " + std::to_string(budget)).c_str());
    std::vector<std::string> uniq = ids;
    std::sort(uniq.begin(), uniq.end());
    TEST_ASSERT_TRUE(std::unique(uniq.begin(), uniq.end()) == uniq.end());
    TEST_ASSERT_TRUE(pages.size() >= 60);   // five hits a page at most
  }
}

// Lane E2-CURG: a reply of a turn that read outside content is marked outside in a window of any size, also when a note with an
// older number stands behind it (v6.0.0 to v6.5.1 stored one after a summary): a window that stops inside the turn has not read
// what the reply came from.
static void test_a_reply_from_outside_is_marked_behind_a_note_with_an_older_number() {
  for (size_t window = 200; window <= 9000; window += 200) {
    Chat c;
    for (int i = 0; i < 11; ++i) c.owner("ordinary message", kNow - 9000 + i), c.reply("ok", kNow - 8999 + i);
    c.owner("when does it open?", kNow - 600);
    c.result("web_search", "The harbour office: " + std::string(5000, 'p'), kNow - 590, /*outside=*/true);
    c.reply("The harbour opens at nine.", kNow - 580);
    tx::Item h;
    h.kind = tx::ItemKind::DeviceNote;
    h.turn = 1;
    h.t = kNow - 500;
    h.x = "[device] a notice";
    c.put(h);
    tx::SearchDeps d;
    d.files = &c.files;
    d.chatKey = kChat;
    d.limits.windowBytes = window;
    tx::SearchAsk a;
    a.query = "harbour opens";
    size_t found = 0;
    for (const auto& p : allPages(d, a))
      for (const auto& hit : p.hits) {
        if (hit.source != tx::HitSource::Assistant) continue;
        TEST_ASSERT_TRUE_MESSAGE(hit.outside, std::to_string(window).c_str());
        ++found;
      }
    TEST_ASSERT_EQUAL(1, (int)found);
  }
}

static void test_old_rows_below_the_import_floor_are_searched_after_the_transcript() {
  Chat c;
  FakeOld old;
  // The earlier engine's rows 1..40: 1..20 were digested or named by the import, 21..40 imported.
  for (uint64_t id = 1; id <= 40; ++id)
    old.rows.push_back(oldRow(id, kStart + id * 3600, id % 2 ? tx::RowRole::Owner : tx::RowRole::Assistant,
                              id == 7 ? "the boiler pressure is 1.3 bar" : "old row " + std::to_string(id)));
  old.rows.push_back(oldRow(41, kStart + 41 * 3600, tx::RowRole::Tool, "boiler tool output 1.3 bar"));   // tool rows never
  old.rows.push_back(oldRow(50, kNow - 100, tx::RowRole::Owner, "boiler 1.3 bar again", /*ours=*/true));   // engine 2's own
  for (uint64_t id = 21; id <= 40; id += 2) c.owner("old row " + std::to_string(id), kStart + id * 3600, id);
  c.owner("boiler 1.3 bar, said now", kNow - 60);
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "boiler 1.3";
  const auto pages = allPages(d, a);
  std::vector<std::string> ids;
  for (const auto& p : pages)
    for (const auto& h : p.hits) ids.push_back(h.id);
  TEST_ASSERT_EQUAL(2, (int)ids.size());
  TEST_ASSERT_EQUAL_STRING("m00000007", ids[1].c_str());
  TEST_ASSERT_TRUE(ids[0][0] == 'r');
  uint64_t floor = 0;
  TEST_ASSERT_TRUE(tx::verbatimFloor(c.files, kChat, floor).ok());
  TEST_ASSERT_EQUAL(21, (int)floor);
  // The rows the import brought over (21..40) are not read twice: one row id below the floor each.
  tx::SearchAsk any;
  any.query = "old row";
  std::vector<std::string> oldIds;
  for (const auto& p : allPages(d, any))
    for (const auto& h : p.hits)
      if (h.id[0] == 'm') oldIds.push_back(h.id);
  TEST_ASSERT_EQUAL(19, (int)oldIds.size());   // 1..20 without row 7
  for (const std::string& id : oldIds) TEST_ASSERT_TRUE(tx::rowIdNumber(id) < 21);
  // A small budget pages through both parts and still finds each once.
  d.limits.maxHits = 2;
  std::vector<std::string> paged;
  for (const auto& p : allPages(d, any))
    for (const auto& h : p.hits) paged.push_back(h.id);
  TEST_ASSERT_EQUAL(29, (int)paged.size());   // 10 imported in the transcript + 19 old
  std::sort(paged.begin(), paged.end());
  TEST_ASSERT_TRUE(std::unique(paged.begin(), paged.end()) == paged.end());
}

static void test_outside_content_keeps_its_class_and_own_results_and_the_open_turn_are_skipped() {
  Chat c;
  c.owner("look up the opening hours", kNow - 600);
  c.result("web_search", "The museum opens at 09:30 on weekdays (page text).", kNow - 590, /*outside=*/true);
  c.result("calc", "museum budget 42", kNow - 580, false);
  c.result("search", "r3 museum opens 09:30", kNow - 570, false);   // the search tool's own result
  c.reply("It opens at 09:30.", kNow - 560);
  c.owner("when does the museum open?", kNow - 10);   // the open turn: the question itself
  const uint32_t open = c.turn;
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  tx::SearchAsk a;
  a.query = "museum";
  a.openTurn = open;
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL(2, (int)o.hits.size());   // the page and calc; not search's own result, not the question
  int outside = 0;
  for (const auto& h : o.hits) {
    if (h.outside) {
      ++outside;
      TEST_ASSERT_EQUAL_STRING("web_search", h.tool.c_str());
      TEST_ASSERT_TRUE(h.excerpt.find("09:30") != std::string::npos);
    }
    TEST_ASSERT_TRUE(h.tool != "search");
  }
  TEST_ASSERT_EQUAL(1, outside);
}

static void test_a_search_writes_nothing_and_a_refused_read_is_io() {
  Chat c;
  threeWeeks(c, 50);
  const std::string before = c.snapshot();
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  tx::SearchAsk a;
  a.query = "garden";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL_STRING(before.c_str(), c.snapshot().c_str());
  TEST_ASSERT_TRUE(o.card.reads > 0 && o.card.bytes > 0);
  a.before = "t1.x";
  TEST_ASSERT_TRUE(tx::search(d, a, o).err == tx::Err::InvalidArgument);
  a.before = "../1002";
  TEST_ASSERT_TRUE(tx::search(d, a, o).err == tx::Err::InvalidArgument);
  // Old rows that do not answer: Io, and the cursor to try again.
  FakeOld old;
  old.refuse = true;
  d.old = &old;
  a.before.clear();
  a.query = "message 12";
  const tx::Status st = tx::search(d, a, o);
  TEST_ASSERT_TRUE(st.err == tx::Err::Io);
  TEST_ASSERT_EQUAL(0, (int)o.hits.size());   // a window is never returned half-ranked
  TEST_ASSERT_EQUAL_STRING("", o.next.c_str());   // the same call again
}

static void test_view_finds_an_item_and_pages_its_whole_text() {
  Chat c;
  threeWeeks(c, 600);
  tx::Item it;
  TEST_ASSERT_TRUE(tx::findItem(c.files, kChat, kFactQ, it).ok());
  TEST_ASSERT_TRUE(it.x.find(kFact) != std::string::npos);
  const uint64_t last = c.q - 1;
  TEST_ASSERT_TRUE(tx::findItem(c.files, kChat, last, it).ok());   // in the second segment
  TEST_ASSERT_EQUAL((int)last, (int)it.q);
  TEST_ASSERT_TRUE(tx::findItem(c.files, kChat, c.q + 5, it).err == tx::Err::NotFound);
  // A bulk payload, paged exactly.
  std::string big;
  for (int i = 0; i < 2000; ++i) big += "line " + std::to_string(i) + "\n";
  const uint64_t rq = c.result("read_file", big, kNow, false);
  TEST_ASSERT_TRUE(tx::findItem(c.files, kChat, rq, it).ok());
  std::string all, page;
  size_t total = 0;
  for (size_t off = 0; off < big.size(); off += page.size()) {
    TEST_ASSERT_TRUE(tx::itemText(c.files, kChat, it, tx::TextPage{off, 4096}, page, total).ok());
    TEST_ASSERT_EQUAL((int)big.size(), (int)total);
    TEST_ASSERT_TRUE(!page.empty());
    all += page;
  }
  TEST_ASSERT_EQUAL_STRING(big.c_str(), all.c_str());
}

static void test_a_photo_is_found_only_in_its_own_conversation() {
  Chat c, other;
  tx::Item u;
  u.kind = tx::ItemKind::User;
  u.x = "a photo";
  u.t = kNow - 100;
  tx::Part p;
  p.ref = "p0123abcd";
  p.mime = "image/jpeg";
  u.parts.push_back(p);
  c.put(u);
  c.owner("later", kNow);
  other.owner("no photos here", kNow);
  tx::Item owner;
  bool found = false;
  tx::PhotoScan scan;
  TEST_ASSERT_TRUE(tx::findPhoto(c.files, kChat, "p0123abcd", owner, found, scan).ok());
  TEST_ASSERT_TRUE(found);
  TEST_ASSERT_EQUAL((int)(kNow - 100), (int)owner.t);
  TEST_ASSERT_TRUE(tx::findPhoto(other.files, kChat, "p0123abcd", owner, found, scan).ok());
  TEST_ASSERT_FALSE(found);
  TEST_ASSERT_TRUE(tx::findPhoto(c.files, kChat, "p0123", owner, found, scan).ok());   // a prefix is not the photo
  TEST_ASSERT_FALSE(found);
}


// A long assistant text keeps its rest in the bulk file: a word only there is found. A bulk read the
// card refuses stops the call with Io (never "searched to the start"), and the next call reads that
// line again.
static void test_a_long_reply_is_searched_whole_and_a_refused_bulk_read_is_io() {
  Chat c;
  c.owner("write me a long story", kNow - 100);
  const std::string whole = std::string(13000, 'a') + " the hidden word zanzibar at the end";
  tx::Item a;
  a.kind = tx::ItemKind::Assistant;
  a.t = kNow - 90;
  a.x = whole.substr(0, 12288);
  TEST_ASSERT_TRUE(c.log.appendBulk(c.turn, whole, a.handle).ok());
  c.put(a);
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  tx::SearchAsk q;
  q.query = "zanzibar";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, q, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.hits.size());
  TEST_ASSERT_TRUE(o.hits[0].source == tx::HitSource::Assistant);
  // The bulk file is cut short (pruned): counted as unreadable, the search goes on.
  txb::MemFiles& f = c.files;
  std::string saved;
  for (auto& kv : f.files)
    if (kv.first.find("/b/") != std::string::npos) saved = kv.first;
  TEST_ASSERT_FALSE(saved.empty());
  const std::string bytes = f.files[saved];
  f.files[saved] = bytes.substr(0, 10);
  TEST_ASSERT_TRUE(tx::search(d, q, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.unreadBulk);
  TEST_ASSERT_TRUE(o.complete && o.next.empty());
  f.files[saved] = bytes;
  // The card refuses the bulk read: Io, no "to the start", and the cursor reads that line again.
  struct Refusing : tx::TxFiles {
    tx::TxFiles& in;
    explicit Refusing(tx::TxFiles& i) : in(i) {}
    bool append(const std::string&, const char*, size_t) override { return false; }
    bool readAt(const std::string& p, size_t off, char* b, size_t w, size_t& g) override {
      if (p.find("/b/") != std::string::npos) return false;
      return in.readAt(p, off, b, w, g);
    }
    bool size(const std::string& p, size_t& n) override { return in.size(p, n); }
    bool writeWhole(const std::string&, const std::string&) override { return false; }
    bool rename(const std::string&, const std::string&) override { return false; }
    bool remove(const std::string&) override { return false; }
    bool list(const std::string& dir, std::vector<std::string>& n) override { return in.list(dir, n); }
  } refusing(c.files);
  d.files = &refusing;
  const tx::Status st = tx::search(d, q, o);
  TEST_ASSERT_TRUE(st.err == tx::Err::Io);
  TEST_ASSERT_EQUAL(0, (int)o.hits.size());
  TEST_ASSERT_TRUE(o.next.empty());   // the same (fresh) call again
  d.files = &c.files;
  q.before = o.next;
  TEST_ASSERT_TRUE(tx::search(d, q, o).ok());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)o.hits.size(), "the refused line is read again from the cursor");
}


// Lane E2-SRCH2 (red on 4f776c621, where the five newest matches came first): a fact stated once 600
// turns back, whose words are also in ten newer rows as scattered words, is the first hit of the first
// call; with the exact phrase it is hit one whatever the number of newer partial matches.
static void test_the_best_match_is_first_whatever_its_age() {
  Chat c;
  const uint64_t start = kNow - 21 * kDay;
  uint64_t factQ = 0;
  for (uint32_t i = 0; i < 600; ++i) {
    const uint64_t t = start + i * (20 * kDay / 600);
    if (i == 0) factQ = c.owner("the spare key hangs behind the blue watering can in the shed", t);
    else if (i % 50 == 0)   // ten newer rows with every word, over two lines (a weaker match)
      c.owner("the spare blue key ring\nby the watering can", t);
    else if (i % 25 == 0)   // and more, scattered over lines (not a match)
      c.owner("the blue paint\nis in the shed\nnext to the watering can\nwith the spare\nbrush and the key ring", t);
    else if (i % 7 == 0) c.owner("the spare blue key", t);   // two of the words in one line
    else c.owner("ordinary message " + std::to_string(i), t);
    c.reply("ok", t + 5);
  }
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  tx::SearchAsk a;
  a.query = "spare key blue watering can";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_TRUE(o.complete);
  TEST_ASSERT_FALSE(o.hits.empty());
  TEST_ASSERT_EQUAL_STRING(("r" + std::to_string(factQ)).c_str(), o.hits[0].id.c_str());
  TEST_ASSERT_TRUE(o.hits[0].rank == tx::MatchRank::Line);
  // The exact phrase: hit one over every newer partial match.
  for (uint32_t i = 0; i < 40; ++i) c.owner("behind the shed: the blue can, the watering hose", kNow - 1000 + i);
  a.query = "behind the blue watering can";
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL_STRING(("r" + std::to_string(factQ)).c_str(), o.hits[0].id.c_str());
  TEST_ASSERT_TRUE(o.hits[0].rank == tx::MatchRank::Phrase);
  TEST_ASSERT_TRUE(o.hits[0].excerpt.find("behind the blue watering can") != std::string::npos);
  // The count of the rest is true, and the cursor reaches each of them once.
  std::set<std::string> seen;
  uint32_t total = o.matches;
  tx::SearchOutcome cur = o;
  for (int guard = 0; guard < 100; ++guard) {
    for (const auto& h : cur.hits) TEST_ASSERT_TRUE(seen.insert(h.id).second);
    TEST_ASSERT_EQUAL(total, cur.matches);
    TEST_ASSERT_EQUAL((int)total - (int)seen.size(), (int)cur.further);
    if (cur.next.empty()) break;
    a.before = cur.next;
    TEST_ASSERT_TRUE(tx::search(d, a, cur).ok());
  }
  TEST_ASSERT_EQUAL((int)total, (int)seen.size());
}


// ---- lane E2-SRCH2: the second read's findings (each red on 4f776c621) ---------------------------

// The earlier engine's store as the device reads it: rows of one chat by id, hour stamps.
struct OldStore {
  nimbus::orch::InMemoryEpisodicStore store{8000};
  uint32_t next = 0x100;
  uint64_t row(const char* role, const std::string& text, uint32_t hours, const std::string& tags = std::string()) {
    nimbus::orch::EpisodicMessage m;
    m.id = tx::rowIdString(next++);
    m.sessionId = kChat;
    m.tsHours = hours;
    m.role = role;
    m.kind = nimbus::orch::MsgKind::Message;
    m.text = text;
    m.tags = tags;
    store.addMessage(m);
    return tx::rowIdNumber(m.id);
  }
};

// Finding 1 (high): every row of the earlier engine's store below the import is read, through the same
// forward reader the import uses; a fact more than 500 rows below the floor is the first hit.
static void test_every_earlier_row_below_the_import_is_read() {
  OldStore os;
  const uint32_t h0 = 491000;   // 2026-01-05, hours since 1970
  uint64_t fact = 0;
  for (int i = 0; i < 2000; ++i) {
    const std::string text = i == 100 ? "the locker code at the pool is 4417" : "ordinary row " + std::to_string(i);
    const uint64_t id = os.row(i % 2 ? "assistant" : "user", text, h0 + uint32_t(i / 10));
    if (i == 100) fact = id;
  }
  // The import brought the newest 400 rows over (owner rows mirrored by u.m).
  Chat c;
  for (int i = 1600; i < 2000; i += 2) c.owner("ordinary row " + std::to_string(i), (h0 + i / 10) * 3600ULL, 0x100 + i);
  tx::EpisodicRowSource src(kChat, [&os](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    return os.store.query(q, &info);
  });
  tx::RowSourceRows old(src, nullptr, [&src] { return src.unreadable().size(); });
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "locker code 4417";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_TRUE(o.complete && o.oldRead);
  TEST_ASSERT_FALSE(o.hits.empty());
  TEST_ASSERT_EQUAL_STRING(tx::rowIdString(fact).c_str(), o.hits[0].id.c_str());
  TEST_ASSERT_TRUE(o.hits[0].hourOnly);
  // Imported rows are not counted twice: "ordinary row 1800" is in the transcript once.
  a.query = "ordinary row 1800";
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.matches);
}

// Finding 2: rows before the chat's earlier-engine /clear are never returned; rows after it are.
static void test_rows_before_an_earlier_clear_are_never_read() {
  OldStore os;
  os.row("user", "the gate code before the clear is 1111", 491000);
  os.row("system", "conversation cleared", 491001, "ev:clear");
  os.row("user", "the gate code after the clear is 2222", 491002);
  Chat c;
  tx::EpisodicRowSource src(kChat, [&os](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    return os.store.query(q, &info);
  });
  tx::RowSourceRows old(src, nullptr);
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "gate code";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.matches);
  TEST_ASSERT_TRUE(o.hits[0].excerpt.find("2222") != std::string::npos);
}

// Finding 4: the rows a later (re-entry) import named, newer than the first import's rows and not in the
// transcript, are searched.
static void test_rows_a_reentry_named_are_searched() {
  Chat c;
  FakeOld old;
  for (uint64_t id = 1; id <= 60; ++id)
    old.rows.push_back(oldRow(id, kStart + id * 3600, id % 2 ? tx::RowRole::Owner : tx::RowRole::Assistant,
                              id == 45 ? "the bike lock is 3390" : "row " + std::to_string(id)));
  for (uint64_t id = 21; id <= 39; id += 2) c.owner("row " + std::to_string(id), kStart + id * 3600, id);   // first import
  for (uint64_t id = 51; id <= 59; id += 2) c.owner("row " + std::to_string(id), kStart + id * 3600, id);   // re-entry: 41..50 named
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "bike lock";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.hits.size());
  TEST_ASSERT_EQUAL_STRING("m0000002d", o.hits[0].id.c_str());
}

// Finding 7, amended by lane E2-Z73 (the classic's card): a span the store could not read is skipped and said, the hits
// before and after it come back once each, and the gap lies between the rows read around it (it was Io before, and
// the head searched again and again). Through the device's row source over a store that names the span mid-page.
static void test_an_unreadable_old_span_keeps_the_hits_around_it_and_says_so() {
  const uint32_t h0 = 491000;   // hours since 1970
  std::vector<nimbus::orch::EpisodicMessage> all;
  for (uint32_t i = 1; i <= 30; ++i) {
    nimbus::orch::EpisodicMessage m;
    m.id = tx::rowIdString(0x100 + i);
    m.sessionId = kChat;
    m.tsHours = h0 + i;
    m.role = i % 2 ? "user" : "assistant";
    m.kind = nimbus::orch::MsgKind::Message;
    m.text = i == 5 ? "the bike lock code is 1111" : i == 25 ? "the new bike lock code is 2222" : "row " + std::to_string(i);
    all.push_back(m);
  }
  // Rows 11 to 18 lie in the span the card will not give back: the store hands out 1-10, names the span with 10 rows
  // before it, then 19-30 (as the device's cold walk does: the rest of that day-stream skipped, the next one read).
  tx::EpisodicRowSource src(kChat, [&](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    std::vector<nimbus::orch::EpisodicMessage> out;
    const uint64_t after = tx::rowIdNumber(q.after);
    bool spanned = false;
    for (const auto& m : all) {
      const uint64_t id = tx::rowIdNumber(m.id);
      if (id <= after) continue;
      if (id >= 0x100 + 11 && id <= 0x100 + 18) {
        if (!spanned && info.unreadable.empty()) info.unreadable = "20454:4096-8192", info.unreadableAt = out.size();
        spanned = true;
        continue;
      }
      out.push_back(m);
    }
    return out;
  });
  tx::RowSourceRows old(src, nullptr, [&src] { return src.unreadable().size(); });
  Chat c;
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "bike lock code";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE_MESSAGE(tx::search(d, a, o).ok(), "the call stands: a span it could not read is said, not Io");
  TEST_ASSERT_EQUAL(2, (int)o.hits.size());
  int seen1111 = 0, seen2222 = 0;
  for (const auto& h : o.hits) {
    seen1111 += h.excerpt.find("1111") != std::string::npos;
    seen2222 += h.excerpt.find("2222") != std::string::npos;
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, seen1111, "the hit before the span, once");
  TEST_ASSERT_EQUAL_MESSAGE(1, seen2222, "the hit after the span, once");
  TEST_ASSERT_EQUAL(1, (int)o.gapCount);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(h0 + 10) * 3600ULL, o.gaps[0].fromT);   // the row read before it
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(h0 + 19) * 3600ULL, o.gaps[0].toT);     // the row read after it
  TEST_ASSERT_TRUE(o.card.gaps >= 1);
  // A store with no bad span: no gap, the same hits.
  tx::EpisodicRowSource clean(kChat, [&](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo&) {
    std::vector<nimbus::orch::EpisodicMessage> out;
    for (const auto& m : all)
      if (tx::rowIdNumber(m.id) > tx::rowIdNumber(q.after)) out.push_back(m);
    return out;
  });
  tx::RowSourceRows cleanOld(clean, nullptr, [&clean] { return clean.unreadable().size(); });
  d.old = &cleanOld;
  tx::SearchOutcome o2;
  TEST_ASSERT_TRUE(tx::search(d, a, o2).ok());
  TEST_ASSERT_EQUAL(0, (int)o2.gapCount);
  TEST_ASSERT_EQUAL(0, (int)o2.card.gaps);
  TEST_ASSERT_EQUAL(2, (int)o2.hits.size());
}

static void test_a_bulk_file_the_card_cannot_stat_is_io() {
  // A bulk file the card cannot stat, in a folder it cannot list, is Io, not "gone".
  struct NoStat : txb::MemFiles {
    bool size(const std::string&, size_t&) override { return false; }
    bool list(const std::string&, std::vector<std::string>&) override { return false; }
  } ns;
  tx::TxLog log(ns, kChat);
  std::string out;
  TEST_ASSERT_TRUE(log.readBulk("b/3.txb@0+10", 0, 10, out).err == tx::Err::Io);
  txb::MemFiles empty;
  tx::TxLog gone(empty, kChat);
  TEST_ASSERT_TRUE(gone.readBulk("b/3.txb@0+10", 0, 10, out).err == tx::Err::NotFound);   // truly gone
}

// Finding 8: an earlier row is stamped to the hour; a minute bound inside that hour keeps it.
static void test_an_hour_stamped_row_is_kept_by_a_minute_bound() {
  Chat c;
  FakeOld old;
  old.rows.push_back(oldRow(1, 1794920400ULL /* 13:00 */, tx::RowRole::Owner, "tea at the market"));
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "tea market";
  a.fromT = 1794920400ULL + 30 * 60;   // 13:30
  a.toT = 1794920400ULL + 50 * 60;
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL(1, (int)o.hits.size());
  TEST_ASSERT_TRUE(o.hits[0].hourOnly);
}


// Windows smaller than the range: every match once across pages even when a window starts inside the
// old rows (the imported rows are still known, not counted twice), and a /clear row in a later window
// drops the rows before it from every page.
static void test_small_windows_keep_the_old_rows_true() {
  Chat c;
  FakeOld old;
  for (uint64_t id = 1; id <= 300; ++id)
    old.rows.push_back(oldRow(id, kStart + id * 600, id % 2 ? tx::RowRole::Owner : tx::RowRole::Assistant,
                              "kettle note " + std::to_string(id)));
  for (uint64_t id = 201; id <= 299; id += 2) c.owner("kettle note " + std::to_string(id), kStart + id * 600, id);
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  d.limits.windowBytes = 4000;
  d.limits.maxHits = 7;
  tx::SearchAsk a;
  a.query = "kettle note";
  std::vector<std::string> ids;
  for (const auto& p : allPages(d, a))
    for (const auto& h : p.hits) ids.push_back(h.id);
  TEST_ASSERT_EQUAL(250, (int)ids.size());   // 50 in the transcript, rows 1..200 of the store
  std::sort(ids.begin(), ids.end());
  TEST_ASSERT_TRUE(std::unique(ids.begin(), ids.end()) == ids.end());
  // A /clear at row 260: nothing before it in any page, however the windows fall.
  tx::DayRow clear = oldRow(260, kStart + 260 * 600, tx::RowRole::Other, "cleared");
  clear.clearBoundary = true;
  for (auto& r : old.rows)
    if (r.id == 260) r = clear;
  ids.clear();
  for (const auto& p : allPages(d, a))
    for (const auto& h : p.hits) ids.push_back(h.id);
  for (const std::string& id : ids) TEST_ASSERT_TRUE_MESSAGE(id[0] == 'r', id.c_str());   // the store's are all before it
}


// Lane E2-Z72 (P-A): on the Nimbus Classic one search of the whole history (1.0 to 1.2 MB) ran 5.2 to 6.6 s on the
// turn task without a pause, and the task watchdog's loop waited on a lock a task below it held the whole time.
// A store whose reads take 100 ms each (a fake clock): every call ends inside its wall budget with a cursor, the
// next call goes on from there, every match is returned once, and the pace runs at every chunk boundary.
struct SlowFiles : tx::TxFiles {
  tx::TxFiles& in;
  uint32_t& ms;
  SlowFiles(tx::TxFiles& i, uint32_t& clock) : in(i), ms(clock) {}
  bool append(const std::string& p, const char* d, size_t n) override { return in.append(p, d, n); }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    ms += 100;
    return in.readAt(p, off, buf, want, got);
  }
  bool size(const std::string& p, size_t& out) override { return in.size(p, out); }
  bool writeWhole(const std::string& p, const std::string& d) override { return in.writeWhole(p, d); }
  bool rename(const std::string& a, const std::string& b) override { return in.rename(a, b); }
  bool remove(const std::string& p) override { return in.remove(p); }
  bool list(const std::string& dir, std::vector<std::string>& names) override { return in.list(dir, names); }
};
struct SlowOld : FakeOld {
  uint32_t* ms = nullptr;
  tx::Status read(uint64_t after, uint64_t upTo, size_t max, std::vector<tx::DayRow>& out, bool& end,
                  tx::ReadStats& st) override {
    *ms += 150;
    return FakeOld::read(after, upTo, max, out, end, st);
  }
};

// The pace is a plain function (tx::PaceFn): its state lives here.
struct Pace72 {
  uint32_t ms = 1000, lastPace = 1000, worstGap = 0, paces = 0;
};
Pace72 g72;

static void test_e2z72_a_search_longer_than_its_time_budget_hands_a_cursor_and_paces_its_scan() {
  Chat c;
  threeWeeks(c, 300);   // about 600 KB: 75 reads of 8 KB, 7.5 s of fake card time
  uint32_t& ms = g72.ms;
  g72 = Pace72{};
  SlowFiles slow(c.files, ms);
  SlowOld old;
  old.ms = &ms;
  for (uint64_t id = 1; id <= 120; ++id)
    old.rows.push_back(oldRow(id, kStart - kDay + id * 60, tx::RowRole::Owner, "garden row " + std::to_string(id)));
  tx::SearchDeps d;
  d.files = &slow;
  d.chatKey = kChat;
  d.old = &old;
  d.nowMs = [&ms] { return ms; };
  d.pace = [] {
    g72.worstGap = std::max(g72.worstGap, g72.ms - g72.lastPace);
    g72.lastPace = g72.ms;
    ++g72.paces;
  };
  d.limits.wallMs = tx::kSearchDeviceWallMs;
  d.limits.maxHits = 12;
  tx::MirrorMemo memo;
  d.mirror = &memo;
  tx::SearchAsk a;
  a.query = "garden";
  std::vector<std::string> ids;
  size_t pages = 0, budgetEnds = 0, overBudget = 0;
  for (;;) {
    tx::SearchOutcome o;
    g72.lastPace = ms;
    const uint32_t t0 = ms;
    const tx::Status st = tx::search(d, a, o);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    // One call: its budget plus the few reads that finish the line or page that crossed it. The one exception is
    // the first call of the window that steps into the earlier engine's rows: it reads the transcript's owner
    // lines once to know which rows they mirror (Scan's mirrored list); that pass is paced like the rest.
    if (ms - t0 > tx::kSearchDeviceWallMs + 1000) ++overBudget;
    TEST_ASSERT_TRUE_MESSAGE(ms - t0 <= 2 * tx::kSearchDeviceWallMs + 8000, ("a call ran " + std::to_string(ms - t0)).c_str());
    for (const auto& h : o.hits) ids.push_back(h.id);
    ++pages;
    if (!o.complete && !o.next.empty()) ++budgetEnds;   // the call stopped with the range not all read
    if (o.next.empty()) break;
    TEST_ASSERT_TRUE(tx::cursorOk(o.next));
    a.before = o.next;
    TEST_ASSERT_TRUE(pages < 400);
  }
  TEST_ASSERT_TRUE_MESSAGE(budgetEnds >= 2, "the store is longer than one budget: a window ended there");
  // Closing round (review claim 7): the step into the earlier engine's rows is bounded too (its mirror pass resumes
  // from the memo in the next call).
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)overBudget, "a call passed its budget");
  TEST_ASSERT_EQUAL(299 + 120, (int)ids.size());   // every match of the transcript and the store, once
  std::vector<std::string> uniq = ids;
  std::sort(uniq.begin(), uniq.end());
  TEST_ASSERT_TRUE(std::unique(uniq.begin(), uniq.end()) == uniq.end());
  TEST_ASSERT_TRUE(g72.paces > 0);
  TEST_ASSERT_TRUE_MESSAGE(g72.worstGap <= 150, ("a stretch of the scan with no pace: " + std::to_string(g72.worstGap)).c_str());
}


// Round 3 (ruling 154, review z72-closing:0): time never decides whether an old row's hit is returned or dropped. A
// cursor chain over a 6,000-row earlier-engine store under the device's wall budget, a fake card at 150 ms a page of
// 64 rows: every call ends within its budget and a page; with no /clear every matching row comes back exactly once;
// with a /clear at row 2,900 no row before it ever does, every one after it once (a match in every tenth row: a
// window holds fewer than its 600 ranks). `calls` counts the chain.
static void chain72(uint64_t rows, uint64_t clearAt, std::vector<std::string>& ids, int& calls, tx::ClearMemo& clears,
                    tx::MirrorMemo& memo) {
  Chat c;
  c.owner("kettle note in the transcript", kNow - 60);
  uint32_t& ms = g72.ms;
  SlowFiles slow(c.files, ms);
  SlowOld old;
  old.ms = &ms;
  for (uint64_t id = 1; id <= rows; ++id) {
    const std::string text = (id % 10 ? "plain row " : "kettle note ") + std::to_string(id);   // a match in ten
    tx::DayRow r = oldRow(id, kStart + id * 60, tx::RowRole::Owner, text);
    if (id == clearAt) r = oldRow(id, kStart + id * 60, tx::RowRole::Other, "cleared"), r.clearBoundary = true;
    old.rows.push_back(r);
  }
  tx::SearchDeps d;
  d.files = &slow;
  d.chatKey = kChat;
  d.old = &old;
  d.nowMs = [&ms] { return ms; };
  d.limits.wallMs = tx::kSearchDeviceWallMs;
  d.limits.maxHits = 50;
  d.mirror = &memo;
  d.clears = &clears;
  tx::SearchAsk a;
  a.query = "kettle note";
  calls = 0;
  for (; calls < 2000; ++calls) {
    tx::SearchOutcome o;
    const uint32_t t0 = ms;
    const tx::Status st = tx::search(d, a, o);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    TEST_ASSERT_TRUE_MESSAGE(ms - t0 <= tx::kSearchDeviceWallMs + 2 * 150 + 100, ("a call ran " + std::to_string(ms - t0)).c_str());
    for (const auto& h : o.hits) ids.push_back(h.id);
    if (o.next.empty()) break;
    TEST_ASSERT_TRUE_MESSAGE(o.next != a.before || !o.hits.empty() || ms - t0 >= 150, "a call that moved nothing on");
    a.before = o.next;
  }
  ++calls;
}

static void assertOnce72(const std::vector<std::string>& ids, uint64_t from, uint64_t to, uint64_t skip) {
  std::vector<uint64_t> got;
  for (const std::string& id : ids)
    if (id[0] == 'm') got.push_back(tx::rowIdNumber(id));
  std::sort(got.begin(), got.end());
  TEST_ASSERT_TRUE_MESSAGE(std::unique(got.begin(), got.end()) == got.end(), "a row came back twice");
  std::vector<uint64_t> want;
  for (uint64_t id = from; id <= to; ++id)
    if (id != skip && id % 10 == 0) want.push_back(id);
  TEST_ASSERT_EQUAL_MESSAGE((int)want.size(), (int)got.size(), "every matching row, once");
  TEST_ASSERT_TRUE(want == got);
}

static void test_e2z72_r3_a_long_store_with_no_clear_returns_every_match_once() {
  g72 = Pace72{};
  std::vector<std::string> ids;
  int calls = 0;
  tx::ClearMemo clears;
  tx::MirrorMemo memo;
  chain72(6000, 0, ids, calls, clears, memo);
  assertOnce72(ids, 1, 6000, 0);
  TEST_ASSERT_TRUE_MESSAGE(calls > 2, "the store is longer than one budget");
  printf("E2Z72R3 6000 rows: first search %d calls\n", calls);
  // The same boot, a second search: the /clear scan is known, only the windows remain.
  std::vector<std::string> again;
  int calls2 = 0;
  chain72(6000, 0, again, calls2, clears, memo);
  assertOnce72(again, 1, 6000, 0);
  TEST_ASSERT_TRUE_MESSAGE(calls2 < calls, "the second search does not scan again");
  printf("E2Z72R3 6000 rows: second search %d calls\n", calls2);
}

static void test_e2z72_r3_a_clear_at_row_2900_returns_only_the_rows_after_it_once() {
  g72 = Pace72{};
  std::vector<std::string> ids;
  int calls = 0;
  tx::ClearMemo clears;
  tx::MirrorMemo memo;
  chain72(6000, 2900, ids, calls, clears, memo);
  assertOnce72(ids, 2901, 6000, 0);
}

// Lane E2-Z75 (ruling 156 item 1): a cursor chain over 6,000 earlier-engine rows followed by `ours` rows engine 2
// appended. `record`: the chat's record names the bound (the import wrote it); `loseAt`: the memo is lost (a restart)
// before that call. Every match comes back exactly once; `past` counts rows the store handed out past the bound.
struct Chain75 {
  uint64_t ours = 0;
  bool record = false;
  int loseAt = -1;
  int calls = 0;
  uint32_t past = 0;
  uint32_t unbounded = 0;
  std::vector<std::string> ids;
  tx::ClearMemo clears;
};
static void chain75(Chain75& k) {
  Chat c;
  c.owner("kettle note in the transcript", kNow - 60);
  uint32_t& ms = g72.ms;
  SlowFiles slow(c.files, ms);
  SlowOld old;
  old.ms = &ms;
  for (uint64_t id = 1; id <= 6000; ++id)
    old.rows.push_back(oldRow(id, kStart + id * 60, tx::RowRole::Owner, (id % 10 ? "plain row " : "kettle note ") + std::to_string(id)));
  for (uint64_t id = 6001; id <= 6000 + k.ours; ++id)
    old.rows.push_back(oldRow(id, kStart + id * 60, tx::RowRole::Owner, "kettle note of engine two", true));
  if (k.record) TEST_ASSERT_TRUE(tx::writeOldRecord(c.files, kChat, tx::OldRecord{6000, 0, 0, 6000 + k.ours}).ok());
  tx::MirrorMemo memo;
  tx::SearchDeps d;
  d.files = &slow;
  d.chatKey = kChat;
  d.old = &old;
  d.nowMs = [&ms] { return ms; };
  d.limits.wallMs = tx::kSearchDeviceWallMs;
  d.limits.maxHits = 50;
  d.mirror = &memo;
  d.clears = &k.clears;
  tx::SearchAsk a;
  a.query = "kettle note";
  for (k.calls = 0; k.calls < 3000; ++k.calls) {
    if (k.calls == k.loseAt) k.clears = tx::ClearMemo{}, memo = tx::MirrorMemo{};
    old.watch = k.clears.known ? 6000 : 0;   // the scan may read to the end once; nothing else past the bound
    tx::SearchOutcome o;
    const tx::Status st = tx::search(d, a, o);
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    for (const auto& h : o.hits) k.ids.push_back(h.id);
    if (o.next.empty()) break;
    a.before = o.next;
  }
  ++k.calls;
  k.past = old.past;
  k.unbounded = old.unbounded;
}

static void test_e2z75_with_the_record_no_row_past_the_bound_is_read() {
  g72 = Pace72{};
  Chain75 k;
  k.ours = 20000;
  k.record = true;
  chain75(k);
  assertOnce72(k.ids, 1, 6000, 0);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)k.past, "rows of engine 2 past the bound were read");
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)k.unbounded, "a record whose seen is the newest row: no scan read");
  printf("E2Z75 6000 old rows + 20000 engine-2 rows, with the record: %d calls\n", k.calls);
}

static void test_e2z75_without_a_record_the_scan_learns_the_bound_once() {
  g72 = Pace72{};
  Chain75 k;
  k.ours = 2000;
  chain75(k);
  assertOnce72(k.ids, 1, 6000, 0);
  TEST_ASSERT_TRUE(k.clears.known);
  TEST_ASSERT_EQUAL_UINT64_MESSAGE(6000, k.clears.bnd, "the bound is the newest earlier-engine row");
  TEST_ASSERT_TRUE_MESSAGE(k.clears.dirty, "the caller writes the record");
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)k.past, "after the scan, no window read past the bound");
  printf("E2Z75 6000 old rows + 2000 engine-2 rows, no record: %d calls\n", k.calls);
}

static void test_e2z75_a_memo_lost_in_the_middle_of_the_chain_returns_every_match_once() {
  for (int lose : {3, 8, 14}) {
    g72 = Pace72{};
    Chain75 k;
    k.loseAt = lose;
    chain75(k);
    assertOnce72(k.ids, 1, 6000, 0);
  }
}

// Lane E2-Z75 (z73-span-naming:1): two spans with no row of the chat between them fold into one gap before the row
// after them; no trailing span line is made up from the count (the line after the last row only when a span was
// named after it).
static void test_e2z75_two_adjacent_spans_make_one_line_and_no_trailing_one() {
  const uint32_t h0 = 491000;
  std::vector<nimbus::orch::EpisodicMessage> all;
  for (uint32_t i = 1; i <= 30; ++i) {
    nimbus::orch::EpisodicMessage m;
    m.id = tx::rowIdString(0x100 + i);
    m.sessionId = kChat;
    m.tsHours = h0 + i;
    m.role = "user";
    m.kind = nimbus::orch::MsgKind::Message;
    m.text = "lantern row " + std::to_string(i);
    all.push_back(m);
  }
  tx::EpisodicRowSource src(kChat, [&](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    std::vector<nimbus::orch::EpisodicMessage> out;
    if (q.after.find(':') == std::string::npos) {   // the first page: rows 1-10, then span 1 (no row after it)
      for (const auto& m : all)
        if (tx::rowIdNumber(m.id) <= 0x100 + 10 && tx::rowIdNumber(m.id) > tx::rowIdNumber(q.after)) out.push_back(m);
      info.unreadable = "20454:4096-8192";
      info.unreadableAt = out.size();
      info.newerExists = true;
      info.nextAfter = "20455:0";
      return out;
    }
    info.unreadable = "20455:0-9000";   // the second page: span 2 at once, then rows 19-30
    info.unreadableAt = 0;
    for (const auto& m : all)
      if (tx::rowIdNumber(m.id) >= 0x100 + 19) out.push_back(m);
    return out;
  });
  tx::RowSourceRows old(src, nullptr, [&src] { return src.unreadable().size(); });
  Chat c;
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  tx::SearchAsk a;
  a.query = "lantern row";
  a.before.clear();
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)o.gapCount, "one line for the two adjacent spans, none trailing");
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(h0 + 10) * 3600ULL, o.gaps[0].fromT);
  TEST_ASSERT_EQUAL_UINT64((uint64_t)(h0 + 19) * 3600ULL, o.gaps[0].toT);
}

// Round 2 (record-bound:2): a span the store met past the bound (in engine 2's rows after the earlier engine's newest
// row) is never named as the earlier engine's.
static void test_e2z75_r2_a_span_past_the_bound_is_not_named() {
  std::vector<nimbus::orch::EpisodicMessage> all;
  for (uint32_t i = 1; i <= 20; ++i) {
    nimbus::orch::EpisodicMessage m;
    m.id = tx::rowIdString(i);
    m.sessionId = kChat;
    m.tsHours = 491000 + i;
    m.role = "user";
    m.kind = nimbus::orch::MsgKind::Message;
    m.text = "marsh row " + std::to_string(i);
    if (i > 10) m.tags = "e2";
    all.push_back(m);
  }
  tx::EpisodicRowSource src(kChat, [&](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    std::vector<nimbus::orch::EpisodicMessage> out;
    for (const auto& m : all)
      if (tx::rowIdNumber(m.id) > tx::rowIdNumber(q.after) && out.size() < (size_t)q.limit) out.push_back(m);
    for (size_t i = 0; i < out.size(); ++i)   // a span in engine 2's rows, before row 16
      if (tx::rowIdNumber(out[i].id) == 16) info.unreadable = "20454:9000-9500", info.unreadableAt = i;
    return out;
  });
  tx::RowSourceRows old(src, nullptr, [&src] { return src.unreadable().size(); });
  Chat c;
  TEST_ASSERT_TRUE(tx::writeOldRecord(c.files, kChat, tx::OldRecord{10, 0, 0, 20}).ok());
  tx::ClearMemo memo;
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  d.clears = &memo;
  tx::SearchAsk a;
  a.query = "marsh row";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)o.gapCount, "a span past the bound named");
}

// Round 2 (fallback-held-call:1): no record; the earlier engine's rows end in a /clear, and the fallback scan's last
// page names a span with no row after it (in engine 2's rows): the windows read no old row, and no trailing span
// line is printed from the row source's left-over state.
static void test_e2z75_r2_no_trailing_line_without_a_read_of_this_call() {
  std::vector<nimbus::orch::EpisodicMessage> all;
  for (uint32_t i = 1; i <= 15; ++i) {
    nimbus::orch::EpisodicMessage m;
    m.id = tx::rowIdString(i);
    m.sessionId = kChat;
    m.tsHours = 491000 + i;
    m.role = i == 10 ? "system" : "user";
    m.kind = i == 10 ? nimbus::orch::MsgKind::Log : nimbus::orch::MsgKind::Message;
    m.text = i == 10 ? "conversation cleared" : "fen row " + std::to_string(i);
    m.tags = i == 10 ? "ev:clear" : i > 10 ? "e2" : "";
    all.push_back(m);
  }
  tx::EpisodicRowSource src(kChat, [&](const nimbus::orch::MsgQuery& q, nimbus::orch::EpiQueryInfo& info) {
    std::vector<nimbus::orch::EpisodicMessage> out;
    for (const auto& m : all)
      if (tx::rowIdNumber(m.id) > tx::rowIdNumber(q.after) && out.size() < (size_t)q.limit) out.push_back(m);
    if (q.after.find(':') == std::string::npos && !out.empty() && tx::rowIdNumber(out.back().id) == 15)
      info.unreadable = "20454:9000-9500", info.unreadableAt = out.size();   // a torn tail after the newest row
    return out;
  });
  tx::RowSourceRows old(src, nullptr, [&src] { return src.unreadable().size(); });
  Chat c;
  tx::ClearMemo memo;
  tx::SearchDeps d;
  d.files = &c.files;
  d.chatKey = kChat;
  d.old = &old;
  d.clears = &memo;
  tx::SearchAsk a;
  a.query = "fen row";
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_TRUE(memo.known);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)o.gapCount, "a trailing span line from another read's state");
}

// Round 2 (fallback-held-call:2): a continued window (its end in the old rows, a rank) whose /clear scan is not done
// (the memo lost) gives the call's budget to the scan: held at once, the transcript part not read again.
static void test_e2z75_r2_a_held_continued_call_spends_its_budget_on_the_scan() {
  g72 = Pace72{};
  uint32_t& ms = g72.ms;
  Chat c;
  threeWeeks(c, 300);   // about 7.5 s of fake card time for the transcript
  SlowFiles slow(c.files, ms);
  SlowOld old;
  old.ms = &ms;
  for (uint64_t id = 1; id <= 6000; ++id) old.rows.push_back(oldRow(id, kStart - kDay + id, tx::RowRole::Owner, "pebble " + std::to_string(id)));
  tx::ClearMemo memo;
  tx::SearchDeps d;
  d.files = &slow;
  d.chatKey = kChat;
  d.old = &old;
  d.nowMs = [&ms] { return ms; };
  d.limits.wallMs = tx::kSearchDeviceWallMs;
  d.clears = &memo;
  tx::SearchAsk a;
  a.query = "pebble";
  a.before = "t" + std::to_string(c.log.segment()) + "." + std::to_string(c.log.segmentBytes()) + ",om00000100~0,12";
  TEST_ASSERT_TRUE(tx::cursorOk(a.before));
  const uint32_t t0 = ms, reads0 = old.reads;
  tx::SearchOutcome o;
  TEST_ASSERT_TRUE(tx::search(d, a, o).ok());
  TEST_ASSERT_TRUE(o.held);
  TEST_ASSERT_EQUAL_STRING(a.before.c_str(), o.next.c_str());
  TEST_ASSERT_TRUE_MESSAGE(old.reads - reads0 >= 10, ("the scan got " + std::to_string(old.reads - reads0) + " pages").c_str());
  TEST_ASSERT_TRUE_MESSAGE(ms - t0 <= tx::kSearchDeviceWallMs + 400, ("the call ran " + std::to_string(ms - t0)).c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_words_match_all_case_insensitive);
  RUN_TEST(test_the_best_match_is_first_whatever_its_age);
  RUN_TEST(test_every_earlier_row_below_the_import_is_read);
  RUN_TEST(test_rows_before_an_earlier_clear_are_never_read);
  RUN_TEST(test_rows_a_reentry_named_are_searched);
  RUN_TEST(test_an_unreadable_old_span_keeps_the_hits_around_it_and_says_so);
  RUN_TEST(test_a_bulk_file_the_card_cannot_stat_is_io);
  RUN_TEST(test_an_hour_stamped_row_is_kept_by_a_minute_bound);
  RUN_TEST(test_small_windows_keep_the_old_rows_true);
  RUN_TEST(test_e2z72_a_search_longer_than_its_time_budget_hands_a_cursor_and_paces_its_scan);
  RUN_TEST(test_e2z72_r3_a_long_store_with_no_clear_returns_every_match_once);
  RUN_TEST(test_e2z72_r3_a_clear_at_row_2900_returns_only_the_rows_after_it_once);
  RUN_TEST(test_e2z75_two_adjacent_spans_make_one_line_and_no_trailing_one);
  RUN_TEST(test_e2z75_r2_a_span_past_the_bound_is_not_named);
  RUN_TEST(test_e2z75_r2_no_trailing_line_without_a_read_of_this_call);
  RUN_TEST(test_e2z75_r2_a_held_continued_call_spends_its_budget_on_the_scan);
  RUN_TEST(test_e2z75_with_the_record_no_row_past_the_bound_is_read);
  RUN_TEST(test_e2z75_without_a_record_the_scan_learns_the_bound_once);
  RUN_TEST(test_e2z75_a_memo_lost_in_the_middle_of_the_chain_returns_every_match_once);
  RUN_TEST(test_a_fact_three_weeks_and_600_turns_back_is_found_without_and_with_a_range);
  RUN_TEST(test_the_remainder_is_true_and_every_match_is_found_once);
  RUN_TEST(test_a_reply_from_outside_is_marked_behind_a_note_with_an_older_number);
  RUN_TEST(test_old_rows_below_the_import_floor_are_searched_after_the_transcript);
  RUN_TEST(test_outside_content_keeps_its_class_and_own_results_and_the_open_turn_are_skipped);
  RUN_TEST(test_a_search_writes_nothing_and_a_refused_read_is_io);
  RUN_TEST(test_view_finds_an_item_and_pages_its_whole_text);
  RUN_TEST(test_a_photo_is_found_only_in_its_own_conversation);
  RUN_TEST(test_a_long_reply_is_searched_whole_and_a_refused_bulk_read_is_io);
  return UNITY_END();
}
