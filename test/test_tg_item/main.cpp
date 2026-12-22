// Lane E2-LAT3: a photo, a file or a voice note is brought into memory once (nimbus/net/tg_item.h) and everybody reads
// that block. Over the archive tests' Telegram (test_tg_archive/fakes.h):
//   - a download cut short is fetched again whole, never kept as a part; twice at most;
//   - too large, and no block that large: nothing is kept and nothing is held;
//   - the block is the file, byte for byte, whatever its size, with the length known or not;
//   - the device: nothing of it is written to the internal flash.
#include <unity.h>

#include <cstdlib>
#include <string>

#include "../test_tg_archive/fakes.h"
#include "nimbus/net/tg_item.h"

using fakes::TgSource;
using nimbus::net::ItemGot;
using nimbus::net::TgItem;

namespace {

constexpr size_t kCap = 512 * 1024;

int g_live = 0;                 // blocks handed out and not released
size_t g_largest = SIZE_MAX;    // the largest block there is
int g_asked = 0;
void* take(size_t n) {
  ++g_asked;
  if (n > g_largest) return nullptr;
  ++g_live;
  return std::malloc(n);
}
void give(void* p) {
  --g_live;
  std::free(p);
}
const nimbus::net::ItemMem kMem{take, give};

ItemGot bring(TgSource& tg, const char* id, TgItem& it) {
  return nimbus::net::downloadItem(tg, nimbus::net::ItemAsk{id, kCap, kMem}, it);
}
std::string text(const TgItem& it) { return std::string((const char*)it.data, it.len); }
void drop(TgItem& it) {
  if (it.data) give(it.data);
  it = TgItem{};
}

std::string slurp(const char* path) {
  std::string out;
  if (FILE* f = std::fopen(path, "rb")) {
    char b[4096];
    for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) out.append(b, n);
    std::fclose(f);
  }
  return out;
}

}  // namespace

void setUp() {
  g_live = g_asked = 0;
  g_largest = SIZE_MAX;
}
void tearDown() {}

static void test_a_download_is_whole_or_nothing() {
  const std::string photo = fakes::bytes(82000, 6);
  for (const bool total : {true, false}) {
    TgSource tg;
    tg.files["P"] = photo;
    tg.reportTotal = total;
    TgItem it;
    TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(tg, "P", it));
    TEST_ASSERT_TRUE(text(it) == photo);
    TEST_ASSERT_EQUAL_INT(1, tg.opens);
    drop(it);
  }
  TgSource tg;   // cut at 30,000 bytes: again, whole
  tg.files["P"] = photo;
  tg.failAtByte = 30000;
  TgItem it;
  TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(tg, "P", it));
  TEST_ASSERT_TRUE(text(it) == photo);
  TEST_ASSERT_EQUAL_INT(2, tg.opens);
  TEST_ASSERT_EQUAL_INT(1, g_live);
  drop(it);
  tg.failOpens = 5;   // no connection: twice, then the turn says so
  tg.opens = 0;
  TEST_ASSERT_EQUAL((int)ItemGot::Failed, (int)bring(tg, "P", it));
  TEST_ASSERT_EQUAL_INT(2, tg.opens);
  tg.failOpens = tg.opens = 0;
  tg.gone.insert("P");   // Telegram no longer has it: asked once
  TEST_ASSERT_EQUAL((int)ItemGot::Failed, (int)bring(tg, "P", it));
  TEST_ASSERT_EQUAL_INT(1, tg.opens);
  TEST_ASSERT_NULL(it.data);
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

static void test_too_large_and_no_block_keep_nothing() {
  TgSource tg;
  tg.files["big"] = fakes::bytes(kCap, 8);
  tg.files["P"] = fakes::bytes(82000, 9);
  TgItem it;
  TEST_ASSERT_EQUAL((int)ItemGot::TooLarge, (int)bring(tg, "big", it));
  TEST_ASSERT_EQUAL_INT(0, g_asked);   // its size was known: no block was taken for it
  tg.reportTotal = false;
  TEST_ASSERT_EQUAL((int)ItemGot::TooLarge, (int)bring(tg, "big", it));
  g_largest = 50000;   // no block that large: asked once
  tg.reportTotal = true;
  tg.opens = 0;
  TEST_ASSERT_EQUAL((int)ItemGot::NoMemory, (int)bring(tg, "P", it));
  TEST_ASSERT_EQUAL_INT(1, tg.opens);
  TEST_ASSERT_NULL(it.data);
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

static void test_a_block_reads_as_a_file_does() {
  const std::string item = fakes::bytes(3000, 11);
  for (size_t cap : {size_t(1), size_t(512), size_t(2999), size_t(3000), size_t(9000)}) {
    nimbus::net::BytesReader r(reinterpret_cast<const uint8_t*>(item.data()), item.size());
    std::string got;
    std::string buf(cap, '\0');
    for (int n; (n = r.read(reinterpret_cast<uint8_t*>(&buf[0]), cap)) > 0;) got.append(buf, 0, (size_t)n);
    TEST_ASSERT_TRUE(got == item);
    TEST_ASSERT_EQUAL_INT(0, r.read(reinterpret_cast<uint8_t*>(&buf[0]), cap));
  }
  nimbus::net::BytesReader none(nullptr, 0);
  uint8_t b;
  TEST_ASSERT_EQUAL_INT(0, none.read(&b, 1));
}

// Review T7: a download ends when it is told to, between two slices: nothing is kept, and it is not tried again (its turn
// asks for the item itself). Without a stop, or one that never says so, it runs to its end however long that is.
int g_slices = 0, g_stopAt = 0;
bool stopsAt() { return ++g_slices > g_stopAt; }
static void test_a_download_ends_when_it_is_told_to() {
  const std::string item = fakes::bytes(300000, 14);
  for (const int at : {0, 1, 5, 100000}) {
    TgSource tg;
    tg.files["P"] = item;
    g_slices = 0, g_stopAt = at;
    TgItem it;
    const ItemGot got = nimbus::net::downloadItem(tg, nimbus::net::ItemAsk{"P", kCap, kMem, stopsAt}, it);
    TEST_ASSERT_EQUAL_INT(1, tg.opens);
    if (at == 100000) {
      TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)got);
      TEST_ASSERT_TRUE(text(it) == item);
      drop(it);
      continue;
    }
    TEST_ASSERT_EQUAL((int)ItemGot::Stopped, (int)got);
    TEST_ASSERT_NULL(it.data);
    TEST_ASSERT_EQUAL_INT(0, g_live);
  }
  const std::string tg = slurp("src/agent/telegram.cpp");   // the hold gives way; the turn only to a device that stops
  TEST_ASSERT_TRUE(tg.find("static bool aheadEnds() { return idleWaitEnds() || millis() - s_aheadSince > kAheadMaxMs; }") != std::string::npos);
  TEST_ASSERT_TRUE(tg.find("budgetOf(u->attachment.kind), item, aheadEnds);") != std::string::npos);
  TEST_ASSERT_TRUE(tg.find("fetchItem(m.fileId, g_token, cap, item_, [] { return !g_running; });") != std::string::npos);
}

// A block goes to a file whole, in slices of 16 KB; a file that takes less ends it, and the figure says so.
static void test_a_block_is_written_in_slices() {
  for (size_t size : {size_t(1), size_t(16384), size_t(16385), size_t(82000)}) {
    const std::string item = fakes::bytes(size, 12);
    std::string file;
    int writes = 0;
    auto put = [&](const uint8_t* d, size_t n) {
      ++writes;
      file.append(reinterpret_cast<const char*>(d), n);
      return n;
    };
    TEST_ASSERT_EQUAL_size_t(size, nimbus::net::putItem(reinterpret_cast<const uint8_t*>(item.data()), size, put));
    TEST_ASSERT_TRUE(file == item);
    TEST_ASSERT_EQUAL_INT((int)((size + 16383) / 16384), writes);
  }
  size_t room = 20000;   // a card that fills up
  auto put = [&](const uint8_t*, size_t n) {
    const size_t took = std::min(n, room);
    room -= took;
    return took;
  };
  const std::string item = fakes::bytes(60000, 13);
  TEST_ASSERT_EQUAL_size_t(20000, nimbus::net::putItem(reinterpret_cast<const uint8_t*>(item.data()), item.size(), put));
}

// The device's half: a photo, a file and a voice note come through StagedItem, which on the new engine knows no file at
// all; what keeps, hashes, shows or sends the item reads it through ItemBytes.
static void test_the_device_takes_the_block() {
  const std::string tg = slurp("src/agent/telegram.cpp");
  const size_t cls = tg.find("class StagedItem {");
  const std::string item = tg.substr(cls, tg.find("\n};\n", cls) - cls);
  TEST_ASSERT_TRUE(item.find("shelf().take(m.updateId, item_)") < item.find("agent::tgarchive::fetchItem("));
  for (const char* no : {"LittleFS", "path_", "fetchToLfs("}) TEST_ASSERT_TRUE_MESSAGE(item.find(no) == std::string::npos, no);
  for (const char* use : {"StagedItem item(\"/audio/tgattach.bin\");", "StagedItem note(\"/audio/tgvoice.ogg\");"})
    TEST_ASSERT_TRUE_MESSAGE(tg.find(use) != std::string::npos, use);
  size_t calls = 0;
  for (size_t at = tg.find("fetchToLfs("); at != std::string::npos; at = tg.find("fetchToLfs(", at + 1)) ++calls;
  TEST_ASSERT_EQUAL_size_t(2, calls);   // its definition and StagedItem's one use
  TEST_ASSERT_TRUE(tg.find("captureMediaFile(\n      m.chatId") != std::string::npos);
  TEST_ASSERT_TRUE(tg.find("g_stt(note.bytes(), \"audio/ogg\")") != std::string::npos);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_download_is_whole_or_nothing);
  RUN_TEST(test_too_large_and_no_block_keep_nothing);
  RUN_TEST(test_a_block_reads_as_a_file_does);
  RUN_TEST(test_a_download_ends_when_it_is_told_to);
  RUN_TEST(test_a_block_is_written_in_slices);
  RUN_TEST(test_the_device_takes_the_block);
  return UNITY_END();
}
