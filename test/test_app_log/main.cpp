// Lane E2-ASK1 (A3): what the device keeps about the tools of connected apps (nimbus/orch/app_log.h). Per tool server the
// checksum of the tool list the owner's approval was given to; per day, app and tool how often a call that changes
// something, or does not say, ran after the turn had read outside content. No content, no address, no argument.
#include <unity.h>

#include <string>
#include <vector>

#include "nimbus/orch/app_log.h"

using nimbus::orch::AppLog;
using nimbus::orch::mcp::ToolDef;
using nimbus::orch::mcp::ToolMark;

void setUp() {}
void tearDown() {}

namespace {
constexpr uint32_t kDay = 20451;   // 29 December 2025, as days since 1970

size_t lines(const std::string& s) {
  size_t n = 0;
  for (char c : s) n += c == '\n';
  return n;
}
bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

ToolDef tool(const std::string& name, ToolMark mark) {
  ToolDef t;
  t.name = name;
  t.mark = mark;
  return t;
}
const std::vector<ToolDef> kMail = {tool("find", ToolMark::Reads), tool("send", ToolMark::Changes), tool("file it", ToolMark::NotSaid)};
}  // namespace

static void test_a_fresh_device_has_nothing_and_nothing_to_write() {
  AppLog log;
  log.text = "";
  log.wholeLines();
  log.trim(kDay);
  log.forget("mail");
  TEST_ASSERT_EQUAL_STRING("", log.text.c_str());
  TEST_ASSERT_EQUAL_STRING("", log.says.c_str());
  TEST_ASSERT_FALSE(log.owed);
}

static void test_calls_are_counted_by_day_app_and_tool() {
  AppLog log;
  (void)log.listRead("mail", kMail, "aa");
  (void)log.listRead("mai", {tool("find", ToolMark::Changes)}, "bb");
  log.owed = false;
  log.ran(kDay, "mail", "find");   // it only reads
  TEST_ASSERT_FALSE(log.owed);
  log.ran(kDay, "mail", "send");
  log.ran(kDay, "mail", "file it");
  log.ran(kDay, "mai", "find");
  log.ran(kDay, nullptr, "docs__find");
  log.ran(kDay, "mail", "send");
  log.ran(kDay + 1, "mail", "send");
  log.ran(kDay + 1, "gone", "send");   // a server whose list was not read since the start
  TEST_ASSERT_TRUE(log.owed);
  TEST_ASSERT_EQUAL_STRING("@mail aa\n@mai bb\n20451 1 mail__file_it n\n20451 1 mai__find c\n20451 1 docs__find n\n"
                           "20451 2 mail__send c\n20452 1 mail__send c\n20452 1 gone__send n\n", log.text.c_str());
  // The clock was not set yet: counted all the same, under no day, and it drops nothing.
  log.ran(0, "mail", "send");
  TEST_ASSERT_TRUE(has(log.text, "\n0 1 mail__send c\n"));
  TEST_ASSERT_EQUAL(9, (int)lines(log.text));
  // Past nine: the number is read whole.
  for (int i = 0; i < 1200; ++i) log.ran(kDay + 1, "mai", "find");
  TEST_ASSERT_TRUE(has(log.text, "\n20452 1200 mai__find c\n"));
}

// The names come from a server or a provider. Whatever they hold, a line stays a line and a word a word.
static void test_a_name_is_cut_and_cleaned() {
  AppLog log;
  log.ran(kDay, nullptr, "my mail\n0 9 x__se\xC3\xA9nd\r");
  log.ran(kDay, "mail", (std::string(500, 'x')).c_str());
  log.ran(kDay, nullptr, "a__@mail");
  log.ran(kDay, nullptr, "");
  TEST_ASSERT_EQUAL_STRING(("20451 1 my_mail_0_9_x__se__nd_ n\n20451 1 mail__" + std::string(64, 'x') + " n\n20451 1 a___mail n\n20451 1  n\n").c_str(), log.text.c_str());
  const std::string text = log.text;
  log.forget("mail");   // "@mail " is a checksum's row, whatever a tool is called
  TEST_ASSERT_EQUAL_STRING(text.c_str(), log.text.c_str());
  (void)log.listRead("odd", {tool("a\nc send", ToolMark::Reads)}, "aa");
  TEST_ASSERT_EQUAL_STRING(" odd__a_c_send r\n", log.says.c_str());
  // A server's name longer than its room: its rows are still its own to replace and to drop.
  const std::string slug(80, 's');
  (void)log.listRead(slug.c_str(), kMail, "aa");
  TEST_ASSERT_FALSE(log.listRead(slug.c_str(), kMail, "aa"));
  TEST_ASSERT_EQUAL(4, (int)lines(log.says));
  log.forget(slug.c_str());
  TEST_ASSERT_EQUAL_STRING(" odd__a_c_send r\n", log.says.c_str());
}

static void test_the_log_is_bounded_and_drops_the_oldest() {
  AppLog log;
  (void)log.listRead("mail", kMail, "aa");
  for (int i = 0; i < 1000; ++i) log.ran(kDay, "mail", ("t" + std::to_string(i)).c_str());
  TEST_ASSERT_TRUE(log.text.size() <= AppLog::kMaxBytes && log.text.size() > AppLog::kMaxBytes / 2);
  TEST_ASSERT_TRUE(has(log.text, "__t999 ") && !has(log.text, "__t0 "));
  TEST_ASSERT_FALSE_MESSAGE(log.listRead("mail", kMail, "aa"), "the counts pushed an approval's list out");
  // More servers than the file has room for: no end is reached by dropping counts.
  AppLog many;
  for (int i = 0; i < 300; ++i) (void)many.listRead(("server" + std::to_string(i)).c_str(), {}, "0123456789abcdef012345");
  many.ran(kDay, nullptr, "docs__send");
  TEST_ASSERT_FALSE(has(many.text, "docs"));
}

static void test_counts_are_kept_for_thirty_days() {
  AppLog log;
  (void)log.listRead("mail", kMail, "aa");
  log.ran(kDay, "mail", "old");
  log.ran(kDay + AppLog::kKeepDays - 1, "mail", "newer");
  TEST_ASSERT_EQUAL(3, (int)lines(log.text));
  log.trim(0);   // a clock that is not set drops nothing
  TEST_ASSERT_EQUAL(3, (int)lines(log.text));
  log.trim(kDay + AppLog::kKeepDays);
  TEST_ASSERT_EQUAL_STRING("@mail aa\n20480 1 mail__newer n\n", log.text.c_str());
}

static void test_the_file_reads_back_as_it_was_and_a_torn_one_does_no_harm() {
  AppLog log;
  (void)log.listRead("mail", kMail, "0123456789abcdef012345");
  log.ran(kDay, "mail", "send");
  log.ran(kDay, "linear", "create_issue");
  const std::string whole = log.text;
  AppLog back;
  back.text = whole;
  back.wholeLines();
  TEST_ASSERT_EQUAL_STRING(whole.c_str(), back.text.c_str());
  TEST_ASSERT_FALSE(back.owed);
  TEST_ASSERT_FALSE(back.listRead("mail", kMail, "0123456789abcdef012345"));
  back.ran(kDay, "mail", "send");
  TEST_ASSERT_TRUE(has(back.text, "\n20451 2 mail__send c\n"));
  for (size_t cut = 0; cut <= whole.size(); ++cut) {
    AppLog torn;
    torn.text = whole.substr(0, cut);
    torn.wholeLines();
    TEST_ASSERT_TRUE(whole.rfind(torn.text, 0) == 0 && (torn.text.empty() || torn.text.back() == '\n'));   // whole lines only
    torn.ran(kDay + 100, "mail", "send");
    TEST_ASSERT_TRUE(has(torn.text, "20551 1 mail__send n\n"));
  }
  // What is not ours: every step ends, and a count made now is there.
  for (const std::string& junk : {std::string("x"), std::string("\n\n\n"), std::string(9000, 'q') + "\n", std::string(300, '\0') + "\n",
                                  std::string("-5 a b\n99999999999999999999 1 a\n@\n@mail\n 1 mail__send c\n")}) {
    AppLog odd;
    odd.text = junk;
    odd.wholeLines();
    odd.trim(kDay);
    odd.forget("mail");
    odd.ran(kDay, "mail", "send");
    TEST_ASSERT_TRUE(has(odd.text, "20451 1 mail__send n\n") && odd.text.size() <= AppLog::kMaxBytes);
  }
}

// The checksum stays the one the approval was given to: a changed list is told, not taken over.
static void test_a_changed_list_is_told_until_it_is_approved_again() {
  AppLog log;
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "aa"));
  TEST_ASSERT_TRUE(log.owed);
  log.owed = false;
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "aa"));
  TEST_ASSERT_TRUE(log.listRead("mail", kMail, "bb"));
  TEST_ASSERT_TRUE(log.listRead("mail", kMail, "bb"));
  TEST_ASSERT_FALSE(log.owed);
  TEST_ASSERT_FALSE(log.listRead("mai", {}, "bb"));      // a name that is the start of another's
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "aa"));
  // The approval goes: its checksum and its tools go with it, the other server's and the counts stay.
  log.ran(kDay, "mail", "send");
  log.owed = false;
  log.forget("mail");
  TEST_ASSERT_TRUE(log.owed);
  TEST_ASSERT_EQUAL_STRING("@mai bb\n20451 1 mail__send c\n", log.text.c_str());
  TEST_ASSERT_EQUAL_STRING("", log.says.c_str());
  log.owed = false;
  log.forget("mail");
  TEST_ASSERT_FALSE(log.owed);
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "bb"));     // approved again: the list it has now
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "bb"));
}

static void test_the_marks_of_each_server_for_the_page_and_the_count() {
  AppLog log;
  (void)log.listRead("mail", kMail, "aa");
  (void)log.listRead("mai", {tool("find", ToolMark::Changes)}, "bb");
  TEST_ASSERT_EQUAL_STRING(" mail__find r\n mail__send c\n mail__file_it n\n mai__find c\n", log.says.c_str());
  // Two names that read alike once cleaned: never the milder of the two.
  (void)log.listRead("mail", {tool("a b", ToolMark::Reads), tool("a\tb", ToolMark::Changes), tool("c d", ToolMark::NotSaid), tool("c\td", ToolMark::Reads)}, "aa");
  log.ran(kDay, "mail", "a b");
  log.ran(kDay, "mail", "c d");
  log.ran(kDay, "mail", "a");   // the start of a name is not the name
  TEST_ASSERT_EQUAL_STRING(" mai__find c\n mail__a_b r\n mail__a_b c\n mail__c_d n\n mail__c_d r\n", log.says.c_str());
  TEST_ASSERT_EQUAL_STRING("@mail aa\n@mai bb\n20451 1 mail__a_b c\n20451 1 mail__c_d n\n20451 1 mail__a n\n", log.text.c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_fresh_device_has_nothing_and_nothing_to_write);
  RUN_TEST(test_calls_are_counted_by_day_app_and_tool);
  RUN_TEST(test_a_name_is_cut_and_cleaned);
  RUN_TEST(test_the_log_is_bounded_and_drops_the_oldest);
  RUN_TEST(test_counts_are_kept_for_thirty_days);
  RUN_TEST(test_the_file_reads_back_as_it_was_and_a_torn_one_does_no_harm);
  RUN_TEST(test_a_changed_list_is_told_until_it_is_approved_again);
  RUN_TEST(test_the_marks_of_each_server_for_the_page_and_the_count);
  return UNITY_END();
}
