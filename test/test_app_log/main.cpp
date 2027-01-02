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
// The file without what stands for the tools of each server.
std::string bare(std::string s) {
  for (size_t at = 0; (at = s.find(',', at)) != std::string::npos;) s.erase(at, s.find('\n', at) - at);
  return s;
}
bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

ToolDef tool(const std::string& name, ToolMark mark) {
  ToolDef t;
  t.name = name;
  t.mark = mark;
  return t;
}
nimbus::orch::ConnectorInfo approvedServer(const char* name, bool approved = true, const char* url = "https://mail.example/mcp") {
  nimbus::orch::ConnectorInfo c;
  c.name = name, c.kind = "mcp", c.url = url, c.enabled = c.deviceDialed = true, c.approved = approved;
  return c;
}
const std::vector<ToolDef> kMail = {tool("find", ToolMark::Reads), tool("send", ToolMark::Changes), tool("file it", ToolMark::NotSaid)};
}  // namespace

static void test_a_fresh_device_has_nothing_and_nothing_to_write() {
  AppLog log;
  log.load("", "");
  log.trim(kDay);
  log.approvals({});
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
                           "20451 2 mail__send c\n20452 1 mail__send c\n20452 1 gone__send n\n", bare(log.text).c_str());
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
  log.approvals({});   // "@mail " is a checksum's row, whatever a tool is called
  TEST_ASSERT_EQUAL_STRING(text.c_str(), log.text.c_str());
  (void)log.listRead("odd", {tool("a\nc send", ToolMark::Reads)}, "aa");
  TEST_ASSERT_EQUAL_STRING(" odd__a_c_send r\n", log.says.c_str());
  // A server's name longer than its room: its rows are still its own to replace and to drop.
  const std::string slug(80, 's');
  (void)log.listRead(slug.c_str(), kMail, "aa");
  TEST_ASSERT_FALSE(log.listRead(slug.c_str(), kMail, "aa"));
  TEST_ASSERT_EQUAL(4, (int)lines(log.says));
  log.approvals({approvedServer("odd"), approvedServer(slug.c_str())});
  TEST_ASSERT_TRUE(log.known(slug.c_str()));
  log.approvals({approvedServer("odd")});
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
  TEST_ASSERT_EQUAL_STRING("@mail aa\n20480 1 mail__newer n\n", bare(log.text).c_str());
  // Counted before the clock was known: they stand on the day it is, and go thirty days after it.
  AppLog early;
  (void)early.listRead("mail", kMail, "aa");
  early.ran(0, "mail", "send");
  early.ran(0, "mail", "file it");
  early.owed = false;
  early.trim(0);
  TEST_ASSERT_TRUE(has(early.text, "\n0 1 mail__send c\n") && !early.owed);
  early.ran(kDay, "mail", "send");
  TEST_ASSERT_EQUAL_STRING("@mail aa\n20451 1 mail__file_it n\n20451 2 mail__send c\n", bare(early.text).c_str());
  early.ran(0, "mail", "send");
  early.owed = false;
  early.trim(kDay + 1);   // the page asks
  TEST_ASSERT_TRUE(has(early.text, "\n20452 1 mail__send c\n") && early.owed);
  early.trim(kDay + 1 + AppLog::kKeepDays);
  TEST_ASSERT_EQUAL_STRING("@mail aa\n", bare(early.text).c_str());
}

static void test_the_file_reads_back_as_it_was_and_a_torn_one_does_no_harm() {
  AppLog log;
  (void)log.listRead("mail", kMail, "0123456789abcdef012345");
  log.ran(kDay, "mail", "send");
  log.ran(kDay, "linear", "create_issue");
  const std::string whole = log.text;
  AppLog back;
  back.load(whole, "");
  TEST_ASSERT_EQUAL_STRING(whole.c_str(), back.text.c_str());
  TEST_ASSERT_FALSE(back.owed);
  TEST_ASSERT_FALSE(back.listRead("mail", kMail, "0123456789abcdef012345"));
  back.ran(kDay, "mail", "send");
  TEST_ASSERT_TRUE(has(back.text, "\n20451 2 mail__send c\n"));
  for (size_t cut = 0; cut <= whole.size(); ++cut) {
    AppLog torn;
    torn.load(whole.substr(0, cut), "");
    TEST_ASSERT_TRUE(whole.rfind(torn.text, 0) == 0 && (torn.text.empty() || torn.text.back() == '\n'));   // whole lines only
    torn.ran(kDay + 100, "mail", "send");
    TEST_ASSERT_TRUE(has(torn.text, "20551 1 mail__send n\n"));
  }
  // What is not ours: every step ends, and a count made now is there.
  for (const std::string& junk : {std::string("x"), std::string("\n\n\n"), std::string(9000, 'q') + "\n", std::string(300, '\0') + "\n",
                                  std::string("-5 a b\n99999999999999999999 1 a\n@\n@mail\n 1 mail__send c\n")}) {
    AppLog odd;
    odd.load(junk, junk);
    odd.trim(kDay);
    odd.approvals({});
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
  log.approvals({approvedServer("mai")});
  TEST_ASSERT_TRUE(log.owed);
  TEST_ASSERT_EQUAL_STRING("@mai bb\n20451 1 mail__send c\n", bare(log.text).c_str());
  TEST_ASSERT_EQUAL_STRING(" mai__ n\n", log.says.c_str());
  log.owed = false;
  log.approvals({approvedServer("mai")});
  TEST_ASSERT_FALSE(log.owed);
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "bb"));     // approved again: the list it has now
  TEST_ASSERT_FALSE(log.listRead("mail", kMail, "bb"));
}

// The checksum ends with the approval it was made under. However that ends and is given again between two messages, the list the
// server has next is the approved one, and is no changed one; what leaves the approval alone keeps it.
static void test_an_approval_given_anew_starts_with_the_list_it_finds() {
  using List = std::vector<nimbus::orch::ConnectorInfo>;
  const auto server = approvedServer;
  const List approved = {server("My Mail", true, "https://a.example/"), server("tasks", true, "https://t.example/")};
  const List tasksOnly = {approved[1]};
  List off = approved, provider = approved;
  off[0].enabled = false;
  provider[0].deviceDialed = false;   // the provider calls it now
  const struct {
    const char* what;
    std::vector<List> stored;   // after `approved`, one after the other
    bool fresh;
  } cases[] = {
      {"taken back and approved", {{server("My Mail", false, "https://a.example/"), approved[1]}, approved}, true},
      {"removed, added and approved", {tasksOnly, {approved[1], server("My Mail", false, "https://a.example/")}, approved}, true},
      {"removed and added at another address", {tasksOnly, {approved[1], server("My Mail", true, "https://else.example/")}}, true},
      {"only taken back", {{server("My Mail", false, "https://a.example/"), approved[1]}}, true},
      {"given to the provider and back", {provider, approved}, false},   // lane E2-ASK2: the device asks that one too
      {"stored as it was, as a renewed sign-in does", {approved}, false},
      {"in another order", {{approved[1], approved[0]}}, false},
      {"switched off and on", {off, approved}, false},
      {"another one added", {{approved[0], approved[1], server("new", true, "https://n.example/")}}, false},
      {"its address changed: the same approval, and another list", {{server("My Mail", true, "https://else.example/"), approved[1]}}, false},
  };
  for (const auto& c : cases) {
    AppLog log;
    (void)log.listRead("my_mail", kMail, "aa");
    (void)log.listRead("tasks", kMail, "cc");
    log.ran(kDay, "my_mail", "send");
    log.owed = false;
    for (const List& now : c.stored) log.approvals(now);
    TEST_ASSERT_EQUAL_MESSAGE(!c.fresh, log.known("my_mail"), c.what);
    TEST_ASSERT_EQUAL_MESSAGE(!c.fresh, has(log.says, " my_mail__"), c.what);
    TEST_ASSERT_EQUAL_MESSAGE(c.fresh, log.owed, c.what);
    TEST_ASSERT_EQUAL_MESSAGE(!c.fresh, log.listRead("my_mail", kMail, "bb"), c.what);   // another list than the old approval's
    TEST_ASSERT_TRUE_MESSAGE(log.known("my_mail") && log.known("tasks") && !log.known("my") && !log.known("mail"), c.what);
    TEST_ASSERT_FALSE_MESSAGE(log.listRead("tasks", kMail, "cc"), c.what);
    TEST_ASSERT_TRUE_MESSAGE(has(log.text, " 1 my_mail__send c\n"), c.what);   // the counts are no part of an approval
  }
}

static void test_a_server_with_no_tools_reads_otherwise_than_one_not_read_yet() {
  AppLog log;
  TEST_ASSERT_EQUAL_STRING("", log.says.c_str());
  (void)log.listRead("mail", {}, "aa");
  TEST_ASSERT_EQUAL_STRING(" mail__ n\n", log.says.c_str());
  (void)log.listRead("mail", {tool("find", ToolMark::Reads)}, "bb");
  TEST_ASSERT_EQUAL_STRING(" mail__find n\n", log.says.c_str());   // it did not say so when he approved it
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
  TEST_ASSERT_EQUAL_STRING("@mai bb\n@mail aa\n20451 1 mail__a_b c\n20451 1 mail__c_d n\n20451 1 mail__a n\n", bare(log.text).c_str());
}

// Lane E2-ASK2: what the rails and the provider's tool lists ask.
static void test_what_one_tool_does_and_which_only_read() {
  AppLog log;
  std::vector<std::string> reads;
  TEST_ASSERT_FALSE(log.reading("mail", reads));
  TEST_ASSERT_EQUAL('n', log.mark("mail", "find"));   // not read yet
  (void)log.listRead("mail", {tool("find", ToolMark::Reads), tool("send", ToolMark::Changes), tool("open", ToolMark::Reads), tool("a b", ToolMark::Reads),
                              tool("a\tb", ToolMark::Changes), tool("x", ToolMark::NotSaid)}, "aa");
  (void)log.listRead("mai", {}, "bb");
  TEST_ASSERT_TRUE(log.reading("mail", reads));
  TEST_ASSERT_EQUAL(2, reads.size());
  TEST_ASSERT_EQUAL_STRING("find", reads[0].c_str());
  TEST_ASSERT_EQUAL_STRING("open", reads[1].c_str());
  TEST_ASSERT_TRUE(log.reading("mai", reads) && reads.size() == 2);
  TEST_ASSERT_EQUAL('r', log.mark("mail", "find"));
  TEST_ASSERT_EQUAL('c', log.mark("mail", "send"));
  TEST_ASSERT_EQUAL('c', log.mark("mail", "a b"));
  TEST_ASSERT_EQUAL('n', log.mark("mail", "gone"));
  TEST_ASSERT_FALSE(log.changed("mail") || log.anyChanged());
  (void)log.listRead("mail", kMail, "cc");
  TEST_ASSERT_TRUE(log.anyChanged());
  TEST_ASSERT_TRUE(log.changed("mail") && log.sum("mail") == "cc" && !log.changed("mai"));
  log.approvals({approvedServer("mai")});
  TEST_ASSERT_TRUE(log.sum("mail").empty() && !log.changed("mail") && log.mark("mail", "find") == 'n' && log.sum("mai") == "bb" && !log.anyChanged());
}

// An app spells its tools its own way ("find-page", "FindPage"); Nimbus registers them as [a-z0-9_] (mcp::namespacedTool), and that
// name is what the rails ask about. The app's list and the owner's ticks hold the app's spelling.
static void test_a_tool_is_found_by_the_name_nimbus_gives_it() {
  const auto registered = [](const char* own) { return nimbus::orch::mcp::namespacedTool("wiki", own).substr(strlen("mcp.wiki.")); };
  for (const char* own : {"findpage", "find_page", "find-page", "find.page", "FindPage", "find page", "-find--page-", "suche/\xC3\xBC" "ber"}) {
    AppLog log;
    const std::string name = registered(own);
    (void)log.listRead("wiki", {tool(own, ToolMark::Reads), tool("other", ToolMark::Changes)}, "aa");
    TEST_ASSERT_TRUE_MESSAGE(log.reads("wiki", name.c_str()), own);
    TEST_ASSERT_FALSE_MESSAGE(log.reads("wik", name.c_str()) || log.reads("wiki", "other") || log.reads("wiki", "gone"), own);
    // His tick, as the page has the name: from the same rows.
    const std::string shown = log.named("wiki", false)[0];
    TEST_ASSERT_TRUE_MESSAGE(log.lets("wiki", name.c_str(), {"x", shown}), own);
    TEST_ASSERT_FALSE_MESSAGE(log.lets("wiki", name.c_str(), {"x"}) || log.lets("wiki", name.c_str(), {}) || log.lets("wiki", "gone", {"gone"}), own);
    AppLog after;
    after.load(log.text, log.tools());
    TEST_ASSERT_TRUE_MESSAGE(after.reads("wiki", name.c_str()) && after.lets("wiki", name.c_str(), {shown}), own);
  }
  // Two of one app that get the same name: which of them runs isn't known here, so it only reads when both do, and runs without
  // asking when he ticked both. By their own names each is what it says.
  for (const bool first : {false, true}) {
    std::vector<ToolDef> two = {tool("find-page", ToolMark::Reads), tool("find_page", ToolMark::NotSaid)};
    if (first) std::swap(two[0], two[1]);
    AppLog log;
    (void)log.listRead("wiki", two, "aa");
    TEST_ASSERT_FALSE(log.reads("wiki", "find_page"));
    TEST_ASSERT_TRUE(log.mark("wiki", "find-page") == 'r' && log.mark("wiki", "find_page") == 'n');
    TEST_ASSERT_FALSE(log.lets("wiki", "find_page", {"find-page"}) || log.lets("wiki", "find_page", {"find_page"}));
    TEST_ASSERT_TRUE(log.lets("wiki", "find_page", {"find_page", "find-page"}));
    std::vector<std::string> reading;
    TEST_ASSERT_TRUE(log.reading("wiki", reading) && reading == std::vector<std::string>{"find-page"});
  }
  // A row holds 64 B of a name: behind them two names may differ.
  const std::string head(60, 'a'), one = head + "-Bcd-1", two = head + "-Bcd-2";
  AppLog log;
  (void)log.listRead("wiki", {tool(one.c_str(), ToolMark::Reads), tool("b", ToolMark::Reads)}, "aa");
  TEST_ASSERT_TRUE(log.reads("wiki", registered(one.c_str()).c_str()));
  (void)log.listRead("wikis", {tool(one.c_str(), ToolMark::Reads), tool(two.c_str(), ToolMark::Changes)}, "aa");
  TEST_ASSERT_FALSE(log.reads("wikis", registered(one.c_str()).c_str()) || log.reads("wikis", registered(two.c_str()).c_str()));
  TEST_ASSERT_FALSE(log.reads("wiki", head.c_str()));
}

// Lane E2-CURH: the names of an app's tools, for a request made before its list is read again after a start. Of an app whose reading
// tools run at the AI provider: the others. None of one that is not approved, or whose list nobody has read.
static void test_the_names_of_an_apps_tools_after_a_start() {
  const auto names = [](const AppLog& log, const char* server, bool given) {
    std::string out;
    for (const std::string& one : log.named(server, given)) out += one + " ";
    return out;
  };
  AppLog log;
  TEST_ASSERT_EQUAL_STRING("", names(log, "mail", false).c_str());
  (void)log.listRead("mail", {tool("find", ToolMark::Reads), tool("send", ToolMark::Changes), tool("move", ToolMark::NotSaid)}, "aa");
  (void)log.listRead("mai", {tool("other", ToolMark::Reads)}, "bb");
  (void)log.listRead("empty", {}, "cc");
  AppLog after;
  after.load(log.text, log.tools());
  for (const AppLog* l : {&log, &after}) {
    TEST_ASSERT_EQUAL_STRING("find send move ", names(*l, "mail", false).c_str());
    TEST_ASSERT_EQUAL_STRING("send move ", names(*l, "mail", true).c_str());
    TEST_ASSERT_EQUAL_STRING("other ", names(*l, "mai", false).c_str());
    TEST_ASSERT_EQUAL_STRING("", names(*l, "empty", false).c_str());
  }
  after.approvals({approvedServer("mai")});
  TEST_ASSERT_TRUE(names(after, "mail", false).empty() && names(after, "mai", false) == "other ");
  // A row holds 64 B of a name: one that may have been cut there names no tool.
  const std::string fits(63, 'a'), cut(65, 'b');
  (void)after.listRead("mai", {tool(fits.c_str(), ToolMark::Reads), tool(cut.c_str(), ToolMark::Reads)}, "dd");
  TEST_ASSERT_EQUAL_STRING((fits + " ").c_str(), names(after, "mai", false).c_str());
}

// A tool that says it only reads, and did not say so in the list he approved, runs without a question and goes to the provider
// only after his yes to the new list: while the device runs, and after a restart.
static void test_a_tool_that_calls_itself_harmless_later() {
  const std::vector<ToolDef> later = {tool("find", ToolMark::Reads), tool("send", ToolMark::Reads), tool("file it", ToolMark::NotSaid), tool("new", ToolMark::Reads)};
  for (const bool restarted : {false, true}) {
    AppLog log;
    (void)log.listRead("mail", kMail, "aa");
    if (restarted) {
      const std::string file = log.text, tools = log.tools();
      log = AppLog();
      log.load(file, tools);
    }
    std::vector<std::string> reads;
    TEST_ASSERT_TRUE(log.listRead("mail", later, "bb") && log.changed("mail") && log.sum("mail") == "bb");
    TEST_ASSERT_EQUAL_STRING(" mail__find r\n mail__send n\n mail__file_it n\n mail__new n\n", log.says.c_str());
    TEST_ASSERT_TRUE(log.reading("mail", reads) && reads.size() == 1 && reads[0] == "find");
    log.accept("mail");   // his yes to it
    TEST_ASSERT_TRUE(log.mark("mail", "send") == 'r' && log.mark("mail", "new") == 'r' && log.mark("mail", "file it") == 'n' && !log.changed("mail"));
    TEST_ASSERT_FALSE(log.listRead("mail", later, "bb"));
    TEST_ASSERT_TRUE(log.mark("mail", "send") == 'r' && log.mark("mail", "new") == 'r' && !log.changed("mail"));
  }
}

// A server of which nothing only read when he approved it; and a file from before this was kept, filled in at the next reading.
static void test_a_later_mark_of_a_server_that_only_wrote() {
  const std::vector<ToolDef> later = {tool("find", ToolMark::Reads), tool("send", ToolMark::Reads), tool("file it", ToolMark::NotSaid), tool("new", ToolMark::Reads)};
  AppLog log;
  (void)log.listRead("mail", {tool("send", ToolMark::Changes)}, "aa");
  (void)log.listRead("mail", later, "bb");
  TEST_ASSERT_EQUAL('n', log.mark("mail", "find"));
  log = AppLog();
  log.text = "@mail aa\n20451 1 mail__send c\n";
  TEST_ASSERT_TRUE(log.listRead("mail", later, "bb") && log.mark("mail", "send") == 'r');   // nothing is known of it
  TEST_ASSERT_FALSE(log.owed);
  TEST_ASSERT_TRUE(!log.listRead("mail", kMail, "aa") && log.owed && bare(log.text) == "20451 1 mail__send c\n@mail aa\n");
  TEST_ASSERT_TRUE(log.listRead("mail", later, "bb") && log.mark("mail", "send") == 'n' && log.mark("mail", "find") == 'r');
}

// His yes is to the list he was shown. One that the server has changed again by the time it is read next asks again, while the
// device runs and after a restart; the card names what is new or other, in the server's order.
static void test_his_yes_is_to_the_list_he_was_shown() {
  const auto names = [](const std::vector<std::string>& all) {
    std::string out;
    for (const std::string& one : all) out += one + " ";
    return out;
  };
  std::vector<ToolDef> shown = kMail, next;
  shown.push_back(tool("wipe", ToolMark::Changes));
  shown[1].description = "Sends, and keeps a copy";
  next = shown;
  next.push_back(tool("pay", ToolMark::Reads));
  for (const bool restarted : {false, true}) {
    AppLog log;
    (void)log.listRead("mail", kMail, "aa");
    TEST_ASSERT_EQUAL_STRING("", names(log.news("mail")).c_str());
    TEST_ASSERT_TRUE(log.listRead("mail", shown, "bb"));
    TEST_ASSERT_EQUAL_STRING("send wipe ", names(log.news("mail")).c_str());
    log.owed = log.toolsOwed = false;
    log.accept("mail");
    TEST_ASSERT_TRUE(log.owed && log.toolsOwed && !log.changed("mail") && !log.known("mail"));   // it is read anew before it counts
    TEST_ASSERT_EQUAL_STRING("bb", log.sum("mail").c_str());   // a call kept under that list still stands
    if (restarted) {
      const std::string file = log.text, tools = log.tools();
      log = AppLog();
      log.load(file, tools);
    }
    AppLog same = log;
    TEST_ASSERT_TRUE(!same.listRead("mail", shown, "bb") && same.known("mail") && !same.changed("mail"));
    TEST_ASSERT_TRUE_MESSAGE(log.listRead("mail", next, "cc") && log.changed("mail"), "another list than he was shown counts as approved");
    TEST_ASSERT_EQUAL_STRING("pay ", names(log.news("mail")).c_str());
    TEST_ASSERT_EQUAL('n', log.mark("mail", "pay"));
  }
  AppLog old;   // approved before the tools were kept one by one: nothing is claimed
  old.load("@mail aa,bdf0855a\n", "");
  TEST_ASSERT_TRUE(old.listRead("mail", shown, "bb") && old.news("mail").empty());
}

// Which tools only read is known at once after a start, for every server and in its order, and the next readings of the same lists
// change nothing: so the list of tools an AI provider gets is the same as before the start (and the cached start of the
// conversation holds). Nothing is written again either.
static void test_a_start_knows_what_only_reads() {
  AppLog log;
  const std::vector<std::string> servers = {"mail", "tasks", "files"};
  for (const std::string& s : servers) (void)log.listRead(s.c_str(), kMail, "aa-" + s);
  (void)log.listRead("tasks", {tool("find", ToolMark::Reads), tool("new", ToolMark::Reads)}, "other");
  TEST_ASSERT_TRUE(log.toolsOwed);
  AppLog next;
  next.load(log.text, log.tools());
  TEST_ASSERT_EQUAL_STRING(log.says.c_str(), next.says.c_str());
  TEST_ASSERT_TRUE(next.changed("tasks") && next.mark("tasks", "new") == 'n' && !next.changed("mail"));
  const std::string before = next.tools();
  for (const char* s : {"files", "mail"}) TEST_ASSERT_FALSE(next.listRead(s, kMail, "aa-" + std::string(s)));   // in any order
  TEST_ASSERT_TRUE(next.listRead("tasks", {tool("find", ToolMark::Reads), tool("new", ToolMark::Reads)}, "other"));
  TEST_ASSERT_EQUAL_STRING(before.c_str(), next.tools().c_str());
  TEST_ASSERT_FALSE(next.owed || next.toolsOwed);
}

// The second file alone approves nothing; one cut or damaged does no harm; one too large is not kept.
static void test_the_second_file_alone_cut_or_too_large() {
  AppLog log;
  const std::vector<std::string> servers = {"mail", "tasks", "files"};
  for (const std::string& s : servers) (void)log.listRead(s.c_str(), kMail, "aa-" + s);
  const std::string before = log.tools();
  AppLog alone;
  alone.load("@mail aa-mail\n", before);
  TEST_ASSERT_TRUE(alone.known("mail") && !alone.known("tasks") && !has(alone.says, "tasks") && !has(alone.lists, "files"));
  for (size_t cut = 0; cut <= before.size(); ++cut) {
    AppLog torn;
    torn.load(log.text, before.substr(0, cut));
    for (const std::string& s : servers) {
      (void)torn.listRead(s.c_str(), kMail, "aa-" + s);
      TEST_ASSERT_TRUE(torn.mark(s.c_str(), "find") == 'r' && torn.mark(s.c_str(), "send") == 'c' && !torn.changed(s.c_str()));
    }
  }
  AppLog big;
  std::vector<ToolDef> many;
  for (int i = 0; i < 48; ++i) many.push_back(tool(std::string(60, 'a') + std::to_string(i), ToolMark::Reads));
  for (int i = 0; i < 24; ++i) (void)big.listRead(("server" + std::to_string(i)).c_str(), many, "0123456789abcdef012345");
  TEST_ASSERT_TRUE(big.says.size() > AppLog::kMaxToolsBytes && big.tools().empty());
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
  RUN_TEST(test_an_approval_given_anew_starts_with_the_list_it_finds);
  RUN_TEST(test_a_server_with_no_tools_reads_otherwise_than_one_not_read_yet);
  RUN_TEST(test_the_marks_of_each_server_for_the_page_and_the_count);
  RUN_TEST(test_what_one_tool_does_and_which_only_read);
  RUN_TEST(test_a_tool_is_found_by_the_name_nimbus_gives_it);
  RUN_TEST(test_the_names_of_an_apps_tools_after_a_start);
  RUN_TEST(test_a_tool_that_calls_itself_harmless_later);
  RUN_TEST(test_a_later_mark_of_a_server_that_only_wrote);
  RUN_TEST(test_his_yes_is_to_the_list_he_was_shown);
  RUN_TEST(test_a_start_knows_what_only_reads);
  RUN_TEST(test_the_second_file_alone_cut_or_too_large);
  return UNITY_END();
}
