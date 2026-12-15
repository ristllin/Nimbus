// The download approval's address (review copyc2-4): the host whole, the path cut to what is left.
#include <unity.h>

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
  const std::string l = approvalLink(url);
  TEST_ASSERT_EQUAL_UINT(100, l.size());
  TEST_ASSERT_EQUAL_STRING("example.com/", l.substr(0, 12).c_str());
  TEST_ASSERT_EQUAL_STRING("...", l.substr(97).c_str());
}

static void test_a_120_character_host_is_shown_whole_with_no_path() {
  const std::string host = "github.com.releases.download.mirror-cdn-assets-" + std::string(120 - 47 - 8, 'x') + ".evil.io";
  TEST_ASSERT_EQUAL_UINT(120, host.size());
  const std::string l = approvalLink("https://" + host + "/tool.bin");
  TEST_ASSERT_EQUAL_STRING((host + "...").c_str(), l.c_str());   // the host whole; "..." for the dropped path
  TEST_ASSERT_TRUE(l.find(".evil.io") != std::string::npos);
}

static void test_a_98_character_host_with_a_path_keeps_its_end_and_marks_the_path() {
  const std::string host = std::string(95, 'h') + ".io";   // 98: no room for the path
  const std::string l = approvalLink("https://" + host + "/abcdef");
  TEST_ASSERT_EQUAL_STRING((host + "...").c_str(), l.c_str());
}

static void test_a_long_query_with_no_path_is_cut() {
  const std::string l = approvalLink("https://h.io?q=" + std::string(300, 'q'));
  TEST_ASSERT_EQUAL_UINT(100, l.size());
  TEST_ASSERT_EQUAL_STRING("h.io?q=", l.substr(0, 7).c_str());
  TEST_ASSERT_EQUAL_STRING("...", l.substr(97).c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_short_address_is_shown_whole_without_its_scheme);
  RUN_TEST(test_a_long_path_is_cut_but_the_host_is_whole);
  RUN_TEST(test_a_120_character_host_is_shown_whole_with_no_path);
  RUN_TEST(test_a_98_character_host_with_a_path_keeps_its_end_and_marks_the_path);
  RUN_TEST(test_a_long_query_with_no_path_is_cut);
  return UNITY_END();
}
