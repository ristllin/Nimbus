// What the web chat's Attach brings (chat_attach.h, lane E2-IN1): the name a file is stored under and the entries a
// message names. Class rules, each over a made class of names:
//   - whatever a person's file is called, the store accepts the name it is stored under, and a valid name stays as it is;
//   - in the chat's folder no name that exists is taken again, and the ending survives; elsewhere an upload replaces;
//   - `att` gives back exactly the entries the store could hold, at most ten, in order.
#include <unity.h>

#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#include "nimbus/net/tg_inbox.h"
#include "nimbus/orch/chat_attach.h"
#include "nimbus/orch/file_store.h"
#include "nimbus/orch/path_rules.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

namespace {

std::string endingOf(const std::string& n) { return n.rfind('.') == std::string::npos ? std::string() : n.substr(n.rfind('.')); }

const std::vector<std::string> kNames = {"report.csv", "my tax notes 2026.txt", "Übersicht März.csv", "фото отпуск.png", "écran.JPG",
  std::string(80, 'a') + ".pdf", std::string(80, 'u') + " and more.md", "a/b\\c:d*e?.txt", "\"quoted\" <b>.json", ".hidden", "no ending",
  "two..dots..txt", "trailing.", "日本語の長い名前のファイル.csv", "report (1).pdf", "x", std::string("nul\0in.txt", 10), "\xff\xfe broken.txt"};

void test_every_name_is_stored_under_one_the_store_takes() {
  for (const char* project : {"chat", "uploads", "notes"})
    for (const std::string& asked : kNames) {
      const std::string n = uploadName(project, asked, [](const std::string&) { return false; });
      TEST_ASSERT_TRUE_MESSAGE(FileStore::validSegment(n, kStoreNameMax), asked.c_str());
      TEST_ASSERT_EQUAL_STRING(n.c_str(), uploadName(project, n, [](const std::string&) { return false; }).c_str());
      if (FileStore::validSegment(asked, kStoreNameMax) && storePathFor("x/" + asked).name == asked) TEST_ASSERT_EQUAL_STRING(asked.c_str(), n.c_str());
    }
  TEST_ASSERT_EQUAL_STRING("Ubersicht-Marz.csv", uploadName("chat", "Übersicht März.csv", [](const std::string&) { return false; }).c_str());
  TEST_ASSERT_EQUAL_STRING("file", uploadName("chat", "", [](const std::string&) { return false; }).c_str());
}

void test_a_name_that_exists_gets_a_number_in_the_chat_folder_only() {
  for (const std::string& asked : kNames) {
    std::set<std::string> held;
    const auto taken = [&](const std::string& n) { return held.count(n) != 0; };
    std::string ending;
    for (int i = 0; i < 120; ++i) {
      const std::string n = uploadName(kChatAttachProject, asked, taken);
      TEST_ASSERT_TRUE_MESSAGE(FileStore::validSegment(n, kStoreNameMax), n.c_str());
      TEST_ASSERT_TRUE_MESSAGE(held.insert(n).second, n.c_str());   // never one that is there
      if (!i) ending = endingOf(n);
      if (ending.size() <= kStoreExtMax) TEST_ASSERT_EQUAL_STRING(ending.c_str(), endingOf(n).c_str());
    }
    const std::string first = uploadName("notes", asked, taken);
    TEST_ASSERT_EQUAL_STRING(first.c_str(), uploadName("notes", asked, [](const std::string&) { return true; }).c_str());   // replaced, as before
  }
  int asks = 0;
  TEST_ASSERT_EQUAL_STRING("report-3.pdf", uploadName("chat", "report.pdf", [&](const std::string&) { return ++asks < 3; }).c_str());
}

void test_the_folder_is_made_valid_and_a_way_out_stays_refused() {
  TEST_ASSERT_EQUAL_STRING("uploads", uploadProject("").c_str());
  TEST_ASSERT_EQUAL_STRING("chat", uploadProject("chat").c_str());
  TEST_ASSERT_EQUAL_STRING("Meine-Bucher", uploadProject("Meine Bücher").c_str());
  for (const char* out : {".", ".."}) TEST_ASSERT_FALSE(FileStore::validSegment(uploadProject(out), kStoreProjectMax));
  for (const char* p : {"a/b", "../x", "/abs", "a\\b"}) TEST_ASSERT_TRUE(FileStore::validSegment(uploadProject(p), kStoreProjectMax));
}

void test_a_message_names_only_what_the_store_could_hold() {
  const auto a = chatAttachments("chat/att-1.png\nchat/report.csv\n\nnope\n../x\nchat/..\nchat/a b.txt\nchat/x/y\nnotes/IMG_1.HEIC\nchat/att-9.bin");
  TEST_ASSERT_EQUAL_size_t(4, a.size());
  TEST_ASSERT_EQUAL_STRING("chat/att-1.png", a[0].path().c_str());
  TEST_ASSERT_TRUE(a[0].picture && a[0].passing());
  TEST_ASSERT_TRUE(!a[1].picture && !a[1].passing());
  TEST_ASSERT_TRUE(a[2].picture && !a[2].passing());   // HEIC: a picture, whose line says it cannot be shown
  TEST_ASSERT_TRUE(a[3].picture);                       // a photo the page sent, whatever its ending
  std::string many;
  for (int i = 0; i < 25; ++i) many += "chat/f" + std::to_string(i) + ".txt\n";
  TEST_ASSERT_EQUAL_size_t(kChatAttachMax, chatAttachments(many).size());
  TEST_ASSERT_EQUAL_size_t(0, chatAttachments("").size());
}

// A photo whose message never went is the page's own, a day old, by a clock that was set when it came and is set now.
void test_a_photo_no_message_took_goes_after_a_day() {
  constexpr uint32_t kDay = 86400, kNow = 1798400000;
  FileStore s;
  const auto put = [&s](const char* project, const char* name, uint32_t at) {
    FileEntry e;
    e.project = project;
    e.name = name;
    e.bytes = 10;
    e.createdAt = at;
    std::string err;
    TEST_ASSERT_TRUE(s.add(e, err));
  };
  put("chat", "att-today.jpg", kNow - kDay);
  put("chat", "att-ahead.jpg", kNow + 60);   // the clock went back since
  put("chat", "att-unknown.jpg", 0);         // stored before the clock was set
  put("chat", "report.pdf", kNow - 9 * kDay);
  put("chat-5", "att-old.jpg", kNow - 9 * kDay);
  put("notes", "att-old.jpg", kNow - 9 * kDay);
  TEST_ASSERT_EQUAL_STRING("", unsentPhoto(s, kNow).c_str());
  put("chat", "att-old.jpg", kNow - kDay - 1);
  put("chat", "att-older.jpg", kNow - 3 * kDay);
  TEST_ASSERT_EQUAL_STRING("", unsentPhoto(s, 0).c_str());   // no clock: nothing goes
  std::string gone;
  for (std::string n; !(n = unsentPhoto(s, kNow)).empty() && gone.size() < 200; gone += n + " ") TEST_ASSERT_TRUE(s.remove("chat", n));
  TEST_ASSERT_EQUAL_STRING("att-old.jpg att-older.jpg ", gone.c_str());
}

// The device's half (web_files.cpp, files_subsystem.cpp, pinned in their source): before the first byte of an upload into the
// chat's folder is stored, at most three, each under a card lock of its own.
void test_the_board_removes_them_one_lock_at_a_time() {
  const auto source = [](const char* path) {
    std::ifstream f(path);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  const auto body = [](const std::string& src, const char* head) {
    const size_t at = src.find(head);
    return at == std::string::npos ? std::string() : src.substr(at, src.find("\n}\n", at) - at);
  };
  const std::string web = source("src/net/web_files.cpp"), sweep = body(web, "void dropUnsentPhotos(");
  size_t at = 0;
  for (const char* step : {"!= nimbus::orch::kChatAttachProject) return;", "i < 3", "agent::memory::WebLock card;", "if (!card || !files::dropUnsentPhoto()) return;"}) {
    at = sweep.find(step, at);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, step);
  }
  const size_t call = web.find("dropUnsentPhotos(r);"), chunk = web.find("agent::memory::WebLock card;", call);
  TEST_ASSERT_TRUE(call != std::string::npos && web.rfind("webAuthOk(r)", call) != std::string::npos && chunk < web.find("openUpload(r, filename, st)", call));
  const std::string one = body(source("src/agent/files_subsystem.cpp"), "bool dropUnsentPhoto() {");
  TEST_ASSERT_TRUE(one.find("unsentPhoto(g_store, nowEpoch())") != std::string::npos && one.find("removeFile(nimbus::orch::kChatAttachProject, ") != std::string::npos);
  TEST_ASSERT_TRUE(one.find("while") == std::string::npos && one.find("for (") == std::string::npos);
}

void test_the_refusal_names_both_sizes_and_the_next_step() {
  const std::string s = webChatTooLong(40000);
  TEST_ASSERT_EQUAL_STRING("That message is too long for the chat: 40 KB, and it takes 32 KB. Shorten it, or attach it as a text file.", s.c_str());
  TEST_ASSERT_TRUE(s.find_first_of("\"\\") == std::string::npos);   // it stands in a JSON body as it is
}

}  // namespace

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_name_is_stored_under_one_the_store_takes);
  RUN_TEST(test_a_name_that_exists_gets_a_number_in_the_chat_folder_only);
  RUN_TEST(test_the_folder_is_made_valid_and_a_way_out_stays_refused);
  RUN_TEST(test_a_message_names_only_what_the_store_could_hold);
  RUN_TEST(test_a_photo_no_message_took_goes_after_a_day);
  RUN_TEST(test_the_board_removes_them_one_lock_at_a_time);
  RUN_TEST(test_the_refusal_names_both_sizes_and_the_next_step);
  return UNITY_END();
}
