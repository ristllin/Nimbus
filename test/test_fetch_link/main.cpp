// The download approval's address (review copyc2-4): the host whole, the path cut to what is left, and how much was cut
// (lane E2-ASK1, item 229: the end of an address can carry out what the assistant has read, so the person hears that there is one).
#include <unity.h>

#include <cstdlib>
#include <string>

#include "nimbus/fetch_link.h"

using nimbus::approvalLink;

void setUp() {}
void tearDown() {}

static void test_a_short_address_is_shown_whole_without_its_scheme() {
  TEST_ASSERT_EQUAL_STRING("github.com/x/y/releases/z.bin", approvalLink("https://github.com/x/y/releases/z.bin").c_str());
  TEST_ASSERT_EQUAL_STRING("example.com", approvalLink("https://example.com").c_str());
}

static void test_a_long_path_is_cut_but_the_host_is_whole() {
  const std::string url = "https://example.com/" + std::string(200, 'p');
  TEST_ASSERT_EQUAL_STRING(("example.com/" + std::string(85, 'p') + "... and 115 more characters").c_str(), approvalLink(url).c_str());
}

static void test_a_120_character_host_is_shown_whole_with_no_path() {
  const std::string host = "github.com.releases.download.mirror-cdn-assets-" + std::string(120 - 47 - 8, 'x') + ".evil.io";
  TEST_ASSERT_EQUAL_UINT(120, host.size());
  const std::string l = approvalLink("https://" + host + "/tool.bin");
  TEST_ASSERT_EQUAL_STRING((host + "... and 9 more characters").c_str(), l.c_str());   // the host whole; the path dropped
  TEST_ASSERT_TRUE(l.find(".evil.io") != std::string::npos);
}

static void test_a_98_character_host_with_a_path_keeps_its_end_and_marks_the_path() {
  const std::string host = std::string(95, 'h') + ".io";   // 98: no room for the path
  TEST_ASSERT_EQUAL_STRING((host + "... and 7 more characters").c_str(), approvalLink("https://" + host + "/abcdef").c_str());
  // No room at all: one character is one character.
  TEST_ASSERT_EQUAL_STRING((std::string(97, 'h') + ".io... and 1 more character").c_str(),
                           approvalLink("https://" + std::string(97, 'h') + ".io/").c_str());
}

static void test_a_long_query_with_no_path_is_cut() {
  TEST_ASSERT_EQUAL_STRING(("h.io?q=" + std::string(90, 'q') + "... and 210 more characters").c_str(),
                           approvalLink("https://h.io?q=" + std::string(300, 'q')).c_str());
}

// Whatever the length: what is shown and what is counted are the whole address, no letter is cut in half, and an address
// that fits says nothing of the kind.
static void test_what_is_shown_and_what_is_counted_make_the_whole_address() {
  for (const std::string letter : {"a", "\xC3\xA9", "\xE2\x82\xAC"})
    for (size_t n = 0; n <= 260; ++n) {
      std::string rest = "example.com/";
      for (size_t i = 0; i < n; ++i) rest += letter;
      const std::string l = approvalLink("https://" + rest);
      const size_t cut = l.find("... and ");
      if (rest.size() <= 100) {
        TEST_ASSERT_EQUAL_STRING(rest.c_str(), l.c_str());
        continue;
      }
      TEST_ASSERT_TRUE_MESSAGE(cut != std::string::npos, l.c_str());
      const std::string shown = l.substr(0, cut);
      TEST_ASSERT_EQUAL_STRING(rest.substr(0, shown.size()).c_str(), shown.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)((shown.size() - 12) % letter.size()), l.c_str());
      TEST_ASSERT_EQUAL_MESSAGE((int)n, (int)((shown.size() - 12) / letter.size()) + std::atoi(l.c_str() + cut + 8), l.c_str());
    }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_short_address_is_shown_whole_without_its_scheme);
  RUN_TEST(test_a_long_path_is_cut_but_the_host_is_whole);
  RUN_TEST(test_a_120_character_host_is_shown_whole_with_no_path);
  RUN_TEST(test_a_98_character_host_with_a_path_keeps_its_end_and_marks_the_path);
  RUN_TEST(test_a_long_query_with_no_path_is_cut);
  RUN_TEST(test_what_is_shown_and_what_is_counted_make_the_whole_address);
  return UNITY_END();
}
