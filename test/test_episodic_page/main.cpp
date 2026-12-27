// Lane E2-FIX650 (item 109): what one read of the memory log (GET /api/mem/episodic, src/net/episodic_page.h) costs in
// the small internal memory. A host has one memory, a board has two: there a block of 128 B or less goes into the internal
// one (nimbus/heap_watch.h kSmallAllocInternalLimit) unless a PsramFirstScope is open. So every block made here remembers
// whether it was small and made outside a scope, and the most of them held at one moment is the page's dip. The document
// is not counted: the device gives it an allocator of its own (ps_json.h).
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <new>
#include <sstream>
#include <string>
#include <vector>

#include "../../src/net/episodic_page.h"
#include "nimbus/harness/turn_memory.h"
#include "nimbus/heap_watch.h"
#include "nimbus/orch/episodic_log.h"
#include "nimbus/orch/row_overlay.h"

using namespace nimbus::orch;

// ---- the blocks a board would make in internal memory --------------------------------------------------------------

namespace held {
constexpr size_t kHead = 16;
struct Head { size_t size; size_t internal; };
bool counting = false;
size_t blocks = 0, bytes = 0, topBlocks = 0, topBytes = 0;
void* take(size_t n) {
  Head* h = (Head*)std::malloc(kHead + n);
  if (!h) throw std::bad_alloc();
  h->size = n;
  h->internal = counting && n <= nimbus::heapwatch::kSmallAllocInternalLimit && agent::PsramFirstScope::depth() == 0;
  blocks += h->internal;
  bytes += h->internal * n;
  if (bytes > topBytes) topBytes = bytes;
  if (blocks > topBlocks) topBlocks = blocks;
  return (char*)h + kHead;
}
void give(void* p) {
  if (!p) return;
  Head* h = (Head*)((char*)p - kHead);
  blocks -= h->internal;
  bytes -= h->internal * h->size;
  std::free(h);
}
void start() { blocks = bytes = topBlocks = topBytes = 0; counting = true; }
void stop() { counting = false; }
}  // namespace held
void* operator new(size_t n) { return held::take(n); }
void* operator new[](size_t n) { return held::take(n); }
void operator delete(void* p) noexcept { held::give(p); }
void operator delete[](void* p) noexcept { held::give(p); }
void operator delete(void* p, size_t) noexcept { held::give(p); }
void operator delete[](void* p, size_t) noexcept { held::give(p); }

void setUp() {}
void tearDown() { held::stop(); }

namespace {

struct Card : EpiFs {
  std::map<std::string, std::string> files;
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
    auto it = files.find(path);
    if (it == files.end() || offset < 0 || len < 0 || (size_t)(offset + len) > it->second.size()) return std::string();
    return it->second.substr((size_t)offset, (size_t)len);
  }
  void forEachName(const std::string& dir, const std::function<void(const char*)>& fn) const override {
    for (const std::string& n : list(dir)) fn(n.c_str());
  }
  std::vector<std::string> list(const std::string& dir) const override {
    std::vector<std::string> out;
    const std::string prefix = dir + "/";
    for (const auto& kv : files)
      if (kv.first.compare(0, prefix.size(), prefix) == 0 && kv.first.find('/', prefix.size()) == std::string::npos)
        out.push_back(kv.first.substr(prefix.size()));
    return out;
  }
  bool remove(const std::string& path) override { return files.erase(path) > 0; }
  bool exists(const std::string& path) const override { return files.count(path) > 0; }
};

constexpr uint32_t kDay = 20000;   // the first day of the history
constexpr const char* kDir = "/mem/episodic";

// `n` rows over six days, from the page, the microphone, the device and a Telegram chat, `len` characters each. `chat`:
// all of them from people of one named chat, so that a row's session and tag are blocks of their own as its text is.
constexpr const char* kLongChat = "-1001234567890:thread:0000000042";
void fill(Card& card, int n, size_t len, bool chat = false) {
  AppendLogEpisodicStore st(card, kDir, 8);
  const char* sessions[] = {"web", "123456789", "voice", "system", "serial"};
  const char* roles[] = {"user", "assistant", "tool"};
  const MsgKind kinds[] = {MsgKind::Message, MsgKind::Message, MsgKind::ToolOutput, MsgKind::Image};
  for (int i = 0; i < n; ++i) {
    char id[16];
    std::snprintf(id, sizeof id, "m%08x", (unsigned)(i + 1));
    EpisodicMessage m;
    m.id = id;
    m.sessionId = chat ? kLongChat : sessions[i % 5];
    m.tsHours = kDay * 24 + (uint32_t)((long)i * 6 * 24 / n);
    m.role = roles[i % 3];
    m.kind = kinds[i % 4];
    m.text = "row " + std::to_string(i) + (i % 7 == 0 ? " the boat" : "") + (i % 11 == 0 ? " \"harbour\"\n" : "") + " ";
    while (m.text.size() < len) m.text += "abcdefgh ijk ";
    m.text.resize(len);
    if (m.kind == MsgKind::Image) m.blobPath = "/sd/mem/blobs/0123456789abcdef.jpg";
    if (chat || i % 3 == 0) m.tags = "from:Somebody Longname (123456789)";
    st.addMessage(m);
  }
}

// The handler's loop as it stood before this lane (v6.4.1, web_memory.cpp:512-545), over the same store.
std::string before(const EpisodicStore& store, const MsgQuery& q, bool indexComplete) {
  JsonDocument d;
  JsonArray arr = d["messages"].to<JsonArray>();
  EpiQueryInfo qinfo;
  for (const auto& m : store.query(q, &qinfo)) {
    JsonObject o = arr.add<JsonObject>();
    o["id"] = m.id; o["session"] = m.sessionId; o["ts"] = m.tsHours;
    o["role"] = m.role; o["kind"] = kindName(m.kind);
    o["text"] = m.text; o["blob"] = m.blobPath;
    o["tags"] = m.tags;
    o["channel"] = (m.sessionId == "web")    ? "web"
                 : (m.sessionId == "voice")  ? "voice"
                 : (m.sessionId == "serial") ? "serial"
                 : (m.sessionId == "system") ? "system"
                                             : "telegram";
  }
  d["total"] = store.messageCount();
  d["indexComplete"] = indexComplete;
  d["searchedTo"]  = AppendLogEpisodicStore::civilDate(qinfo.searchedToDay);
  d["olderExists"] = qinfo.olderExists;
  d["nextBefore"]  = qinfo.nextBefore;
  d["coldFiles"]   = qinfo.coldFiles;
  d["coldBytes"]   = (unsigned long)qinfo.coldBytes;
  d["matched"]     = qinfo.matched;
  std::string out;
  serializeJson(d, out);
  return out;
}

std::string page(const EpisodicStore& store, const MsgQuery& q, bool indexComplete) {
  JsonDocument d;
  nimbus::net::episodicPage(store, q, indexComplete, d);
  std::string out;
  serializeJson(d, out);
  return out;
}

std::string nextOf(const std::string& body) {
  JsonDocument d;
  deserializeJson(d, body);
  return d["nextBefore"] | "";
}
size_t rowsOf(const std::string& body) {
  JsonDocument d;
  deserializeJson(d, body);
  return d["messages"].as<JsonArrayConst>().size();
}

// The most small internal blocks one page of 200 rows of `len` characters holds.
void dip(size_t len, const char* text, bool chat, size_t& blocks, size_t& bytes) {
  Card card;
  fill(card, 200, len, chat);
  AppendLogEpisodicStore st(card, kDir, 512);
  st.hydrate();
  MsgQuery q;
  q.limit = 200;
  q.textContains = text;
  JsonDocument d;
  held::start();
  nimbus::net::episodicPage(st, q, true, d);
  held::stop();
  TEST_ASSERT_TRUE(d["messages"].as<JsonArrayConst>().size() > 20);
  if (chat)   // past every library's own buffer in the string (15 or 22 characters), small enough for the internal memory
    for (JsonObjectConst o : d["messages"].as<JsonArrayConst>())
      for (const char* k : {"text", "tags", "session"}) {
        const size_t n = std::strlen(o[k] | "");
        TEST_ASSERT_TRUE_MESSAGE(n > 22 && n < nimbus::heapwatch::kSmallAllocInternalLimit, k);
      }
  blocks = held::topBlocks;
  bytes = held::topBytes;
}

void noDip(size_t len, const char* text, bool chat = false) {
  size_t blocks = 0, bytes = 0;
  dip(len, text, chat, blocks, bytes);
  const std::string say = "200 rows of " + std::to_string(len) + " characters, search '" + text + "': at most " + std::to_string(blocks) +
                          " small blocks, " + std::to_string(bytes) + " B, in internal memory at one moment";
  TEST_ASSERT_EQUAL_MESSAGE(0, blocks, say.c_str());
}

std::string readFile(const char* path) {
  std::ifstream f(path);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

}  // namespace

void test_fix650_109_a_page_of_short_rows_takes_no_internal_memory() { noDip(100, ""); }
void test_fix650_109_nor_does_a_chat_whose_text_tag_and_name_are_blocks_each() { noDip(80, "", true); }
void test_fix650_109_nor_does_a_page_of_long_rows() { noDip(350, ""); }
void test_fix650_109_nor_does_a_search_that_ranks_its_rows() { noDip(100, "boat harbour row"); }

// Every filter of the route, alone and together, over a card whose older days only the deep read reaches: the same bytes.
struct Tally {
  size_t cases = 0, filled = 0, empty = 0, byId = 0, byOffset = 0;
};
// One filter and up to two pages after it, by the cursor of the page before: a row's id or "<day>:<offset>".
static void sameBytes(const EpisodicStore& store, MsgQuery q, Tally& t) {
  for (int hop = 0; hop < 3; ++hop) {
    const bool complete = (t.cases & 1) != 0;
    const std::string want = before(store, q, complete), got = page(store, q, complete);
    TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str());
    ++t.cases;
    ++(rowsOf(got) ? t.filled : t.empty);
    q.before = nextOf(got);
    if (q.before.empty()) return;
    ++(q.before.find(':') == std::string::npos ? t.byId : t.byOffset);
  }
}
static void everyTime(const EpisodicStore& store, MsgQuery q, Tally& t) {
  const uint32_t now = (kDay + 6) * 24;
  for (uint32_t since : {0u, 30u})
    for (uint32_t until : {0u, 20u})
      for (bool cold : {false, true})
        for (bool image : {false, true}) {
          q.sinceHours = since ? now - since : 0;
          q.beforeHours = until ? now - until : 0;
          q.coldScan = cold;
          q.haveKind = image;
          q.kind = image ? MsgKind::Image : MsgQuery().kind;
          sameBytes(store, q, t);
        }
}
void test_fix650_109_the_answer_is_byte_for_byte_the_same_over_every_filter() {
  Card card;
  fill(card, 900, 90);
  AppendLogEpisodicStore st(card, kDir, 64);
  st.hydrate(/*maxRows=*/300, /*maxBytes=*/0);
  TEST_ASSERT_TRUE(st.hydrateTruncated());
  RowTextOverlay over;   // the store the device reads through
  over.bind(&st);
  over.put("m00000380", "a replaced text");
  Tally t;
  for (int limit : {1, 50, 200})
    for (const char* session : {"", "web", "123456789", "nobody"})
      for (const char* text : {"", "boat", "boat harbour", "the", "nothingholdsthis"}) {
        MsgQuery q;
        q.limit = limit;
        q.sessionId = session;
        q.textContains = text;
        everyTime(over, q, t);
      }
  char say[120];
  std::snprintf(say, sizeof say, "%u cases: %u with rows, %u without, %u row cursors, %u offset cursors", (unsigned)t.cases,
                (unsigned)t.filled, (unsigned)t.empty, (unsigned)t.byId, (unsigned)t.byOffset);
  TEST_MESSAGE(say);
  TEST_ASSERT_TRUE_MESSAGE(t.filled > 100 && t.empty > 20 && t.byId > 20 && t.byOffset > 20, say);
}

static std::string bodyOf(const std::string& src, const char* head) {
  const size_t at = src.find(head), end = src.find("\n}\n", at);
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos && end != std::string::npos, head);
  return src.substr(at, end - at);
}

// What a route does after its locked block: nothing of the store is read again, and the answer is written and sent with
// small blocks in internal memory again (the network's own need it).
static void sendsAlone(const std::string& body) {
  const size_t lock = body.find("mem::WebLock card;"), closed = body.find("\n  }\n", lock), send = body.find("sendJsonPsram(r, d);");
  TEST_ASSERT_TRUE(lock != std::string::npos && closed != std::string::npos && send != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(closed < send, "the card is held while the answer is written");
  const std::string after = body.substr(closed);
  for (const char* no : {"mem::", "memory::", "PsramFirstScope", "PageRowsScope", "WebLock"})
    TEST_ASSERT_TRUE_MESSAGE(after.find(no) == std::string::npos, no);
  const std::string open = body.substr(0, lock);   // and none opened before the locked block, which would last to the end
  for (const char* scope : {"PsramFirstScope", "PageRowsScope"})
    TEST_ASSERT_TRUE_MESSAGE(open.find(scope) == std::string::npos, "a scope over the whole route");
}

// The route goes through episodicPage, whose scope ends with it, inside the lock. The list of memories copies the whole
// store for one page of it: in the large memory too.
void test_fix650_109_the_routes_use_it() {
  const std::string src = readFile("src/net/web_memory.cpp");
  const std::string log = bodyOf(src, "void handleEpisodicGet("), list = bodyOf(src, "void handleVectorGet(");
  sendsAlone(log);
  const size_t use = log.find("episodicPage(mem::episodic(), q, mem::episodicIndexComplete(), d);");
  TEST_ASSERT_TRUE_MESSAGE(use != std::string::npos && log.find("mem::WebLock card;") < use && use < log.find("sendJsonPsram("), "episodicPage");
  TEST_ASSERT_TRUE_MESSAGE(log.find(".query(") == std::string::npos, "a copy of the rows outside episodicPage");
  sendsAlone(list);
  const size_t scope = list.find("const PageRowsScope largeFirst;"), all = list.find("mem::vectors().getAll()");
  TEST_ASSERT_TRUE_MESSAGE(scope != std::string::npos && list.find("mem::WebLock card;") < scope && scope < all,
                           "the list of memories is copied into internal memory");
  TEST_ASSERT_TRUE_MESSAGE(list.find("embeddings::embed(") < list.find("mem::WebLock card;"), "the search text's own request comes before both");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fix650_109_a_page_of_short_rows_takes_no_internal_memory);
  RUN_TEST(test_fix650_109_nor_does_a_chat_whose_text_tag_and_name_are_blocks_each);
  RUN_TEST(test_fix650_109_nor_does_a_page_of_long_rows);
  RUN_TEST(test_fix650_109_nor_does_a_search_that_ranks_its_rows);
  RUN_TEST(test_fix650_109_the_answer_is_byte_for_byte_the_same_over_every_filter);
  RUN_TEST(test_fix650_109_the_routes_use_it);
  return UNITY_END();
}
