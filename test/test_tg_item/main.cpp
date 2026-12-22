// Lane E2-LAT3: a photo, a file or a voice note is brought into memory once (nimbus/net/tg_item.h) and everybody reads
// that block. Over the archive tests' card and Telegram (test_tg_archive/fakes.h):
//   - the archive holds it: the card's file is opened and read once, Telegram is not asked;
//   - the card refuses the read, or the archive holds none: one download, straight into the block;
//   - a download cut short is fetched again whole, never kept as a part; twice at most;
//   - too large, and no block that large: nothing is kept and nothing is held;
//   - the block is the file, byte for byte, whatever its size, with the length known or not;
//   - the device: nothing of it is written to the internal flash.
#include <unity.h>

#include <cstdlib>
#include <string>

#include "../test_tg_archive/fakes.h"
#include "nimbus/net/tg_item.h"

using fakes::Card;
using fakes::TgSource;
using nimbus::net::ItemGot;
using nimbus::net::TgItem;

namespace {

constexpr size_t kCap = 512 * 1024;
const char kPath[] = "/mem/tg/9/2026-12-22/31.jpg";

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

ItemGot bring(nimbus::tgarc::Fs& card, const char* held, TgSource& tg, const char* id, TgItem& it) {
  return nimbus::net::bringItem(card, tg, nimbus::net::ItemAsk{held, id, kCap, kMem}, it);
}
std::string text(const TgItem& it) { return std::string((const char*)it.data, it.len); }
void drop(TgItem& it) {
  if (it.data) give(it.data);
  it = TgItem{};
}

// A card whose file can refuse to be read, or ends early (a bad sector).
struct BadCard : Card {
  size_t endAt = SIZE_MAX;
  bool error = false;
  struct Short : nimbus::tgarc::Reader {
    std::unique_ptr<nimbus::tgarc::Reader> r;
    size_t left;
    bool error;
    int read(uint8_t* d, size_t cap) override {
      if (!left) return error ? -1 : 0;
      const int n = r->read(d, std::min(cap, left));
      left -= (size_t)n;
      return n;
    }
  };
  std::unique_ptr<nimbus::tgarc::Reader> openRead(const std::string& p) override {
    auto s = std::make_unique<Short>();
    s->r = Card::openRead(p);
    s->left = endAt;
    s->error = error;
    return s;
  }
};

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

static void test_what_the_card_holds_is_read_once_and_not_downloaded() {
  for (size_t size : {size_t(1), size_t(511), nimbus::net::kItemSlice, nimbus::net::kItemSlice + 1, size_t(82000), kCap - 1}) {
    Card card;
    card.files[kPath] = fakes::bytes(size, 3);
    TgSource tg;
    TgItem it;
    TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(card, kPath, tg, "P", it));
    TEST_ASSERT_TRUE(text(it) == card.files[kPath]);
    TEST_ASSERT_EQUAL_INT(1, card.readOpens);
    TEST_ASSERT_EQUAL_size_t(size, card.bytesServed);   // once, whole
    TEST_ASSERT_EQUAL_INT(0, card.writeCalls);
    TEST_ASSERT_EQUAL_INT(0, tg.opens);
    TEST_ASSERT_EQUAL_INT(1, g_live);
    drop(it);
  }
}

static void test_a_card_that_refuses_is_asked_no_more() {
  const std::string photo = fakes::bytes(82000, 5);
  for (int kind = 0; kind < 4; ++kind) {   // no such file; it cannot be opened; it ends early; a read error
    BadCard card;
    if (kind) card.files[kPath] = photo;
    if (kind == 2) card.endAt = 40000;
    if (kind == 3) card.endAt = 40000, card.error = true;
    TgSource tg;
    tg.files["P"] = photo;
    TgItem it;
    struct Closed : Card {
      std::unique_ptr<nimbus::tgarc::Reader> openRead(const std::string&) override { return nullptr; }
    } closed;
    closed.files[kPath] = photo;
    nimbus::tgarc::Fs& from = kind == 1 ? static_cast<nimbus::tgarc::Fs&>(closed) : card;
    TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(from, kPath, tg, "P", it));
    TEST_ASSERT_TRUE(text(it) == photo);
    TEST_ASSERT_EQUAL_INT(1, tg.opens);
    TEST_ASSERT_EQUAL_INT(1, g_live);   // the half read from the card is released
    drop(it);
  }
}

static void test_a_download_is_whole_or_nothing() {
  const std::string photo = fakes::bytes(82000, 6);
  for (const bool total : {true, false}) {
    Card card;
    TgSource tg;
    tg.files["P"] = photo;
    tg.reportTotal = total;
    TgItem it;
    TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(card, "", tg, "P", it));
    TEST_ASSERT_TRUE(text(it) == photo);
    TEST_ASSERT_EQUAL_INT(1, tg.opens);
    drop(it);
  }
  Card card;
  TgSource tg;   // cut at 30,000 bytes: again, whole
  tg.files["P"] = photo;
  tg.failAtByte = 30000;
  TgItem it;
  TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(card, "", tg, "P", it));
  TEST_ASSERT_TRUE(text(it) == photo);
  TEST_ASSERT_EQUAL_INT(2, tg.opens);
  TEST_ASSERT_EQUAL_INT(1, g_live);
  drop(it);
  tg.failOpens = 5;   // no connection: twice, then the turn says so
  tg.opens = 0;
  TEST_ASSERT_EQUAL((int)ItemGot::Failed, (int)bring(card, "", tg, "P", it));
  TEST_ASSERT_EQUAL_INT(2, tg.opens);
  tg.failOpens = tg.opens = 0;
  tg.gone.insert("P");   // Telegram no longer has it: asked once
  TEST_ASSERT_EQUAL((int)ItemGot::Failed, (int)bring(card, "", tg, "P", it));
  TEST_ASSERT_EQUAL_INT(1, tg.opens);
  TEST_ASSERT_NULL(it.data);
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

static void test_too_large_and_no_block_keep_nothing() {
  Card card;
  card.files[kPath] = fakes::bytes(kCap, 7);
  TgSource tg;
  tg.files["big"] = fakes::bytes(kCap, 8);
  tg.files["P"] = fakes::bytes(82000, 9);
  TgItem it;
  TEST_ASSERT_EQUAL((int)ItemGot::TooLarge, (int)bring(card, kPath, tg, "big", it));
  TEST_ASSERT_EQUAL_INT(0, tg.opens);
  TEST_ASSERT_EQUAL((int)ItemGot::TooLarge, (int)bring(card, "", tg, "big", it));
  TEST_ASSERT_EQUAL_INT(0, g_asked);   // its size was known: no block was taken for it
  tg.reportTotal = false;
  TEST_ASSERT_EQUAL((int)ItemGot::TooLarge, (int)bring(card, "", tg, "big", it));
  g_largest = 50000;   // no block that large: the caller goes over a file; nothing is downloaded for nothing
  tg.reportTotal = true;
  card.files[kPath] = fakes::bytes(82000, 9);
  tg.opens = 0;
  TEST_ASSERT_EQUAL((int)ItemGot::NoMemory, (int)bring(card, kPath, tg, "P", it));
  TEST_ASSERT_EQUAL_INT(0, tg.opens);
  TEST_ASSERT_EQUAL((int)ItemGot::NoMemory, (int)bring(card, "", tg, "P", it));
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
  TEST_ASSERT_TRUE(item.find("shelf().take(m.fileId, item_)") < item.find("agent::tgarchive::fetchItem("));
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
  RUN_TEST(test_what_the_card_holds_is_read_once_and_not_downloaded);
  RUN_TEST(test_a_card_that_refuses_is_asked_no_more);
  RUN_TEST(test_a_download_is_whole_or_nothing);
  RUN_TEST(test_too_large_and_no_block_keep_nothing);
  RUN_TEST(test_a_block_reads_as_a_file_does);
  RUN_TEST(test_a_block_is_written_in_slices);
  RUN_TEST(test_the_device_takes_the_block);
  return UNITY_END();
}
