// What the web chat's Attach brings (chat_attach.h, lane E2-IN1): the name a file is stored under and the entries a
// message names. Class rules, each over a made class of names:
//   - whatever a person's file is called, the store accepts the name it is stored under, and a valid name stays as it is;
//   - in the chat's folder no name that exists is taken again, and the ending survives; elsewhere an upload replaces;
//   - `att` gives back exactly the entries the store could hold, at most ten, in order.
#include <unity.h>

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
  RUN_TEST(test_the_refusal_names_both_sizes_and_the_next_step);
  return UNITY_END();
}
