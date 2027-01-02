// Lane E2-ASK1 (A3): the PRODUCT device files that keep what connected apps' tools say of themselves and count what ran after
// outside content (src/agent/app_log_store.cpp) and that call such a tool (src/agent/tools_plain_connectors.cpp), over a test
// directory. Which call counts, when the flash is written, and what a restart in the middle of a reply loses.
#include <unity.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>   // getpid: one test directory per run

#define NIMBUS_ENGINE 2
#include "../../src/agent/fs_atomic.cpp"
// An overwrite in place counts as a change of the flash, as a write and a rename do.
int countedOpen(const char* path, int flags) {
  const int fd = ::open(path, flags);
  if (fd >= 0) LittleFS.changes.push_back("i " + std::string(path));
  return fd;
}
#define open countedOpen
#include "../../src/agent/fs_inplace.cpp"
#undef open
#include "../../src/agent/app_log_store.cpp"
#include "../../src/agent/tools_plain_connectors.cpp"
#include "nimbus/harness/plain/kept_calls.h"

using nimbus::orch::Principal;
using nimbus::orch::Role;
using nimbus::orch::ToolRegistry;
using nimbus::orch::ToolResult;
using nimbus::orch::mcp::ToolDef;
using nimbus::orch::mcp::ToolMark;
namespace applog = agent::applog;

namespace fake {
bool erasing = false;
bool sent = true;          // the server was reached
int marked = 0;            // markOutsideCall
bool own = false;          // the owner's tick: only he writes in this app
int scans = 0;             // asksdev::dirty: the desk looks again
ToolRegistry reg;
}  // namespace fake

namespace nimbus::errlog {
void append(const std::string&, const char*) {}
}  // namespace nimbus::errlog
namespace agent {
std::string inPlaceRoot() { return LittleFS.root; }
namespace memory {
bool erasing() { return fake::erasing; }
nimbus::orch::ToolRegistry& registry() { return fake::reg; }
}  // namespace memory
namespace tools {
void markOutsideCall() { ++fake::marked; }
}  // namespace tools
namespace connectors::mcp {
ToolResult callTool(const std::string&, const std::string&, ArduinoJson::JsonObjectConst, const Principal&, bool* sent, bool* answered) {
  if (sent) *sent = fake::sent;
  if (answered) *answered = fake::sent;
  return fake::sent ? ToolResult::ok("done") : ToolResult::fail("not reached");
}
void sync(ToolRegistry&, bool) {}
}  // namespace connectors::mcp
namespace asksdev {
bool vouched(const std::string&) { return fake::own; }
void dirty() { ++fake::scans; }
}  // namespace asksdev
}  // namespace agent

void setUp() {}
void tearDown() {}

namespace {
constexpr const char *kFile = "/data/app_log.txt", *kTools = "/data/app_tools.txt";

ToolDef tool(const char* name, ToolMark mark) {
  ToolDef t;
  t.name = name;
  t.inputSchemaJson = "{}";
  t.mark = mark;
  return t;
}
const std::vector<ToolDef> kMail = {tool("find", ToolMark::Reads), tool("send", ToolMark::Changes), tool("archive", ToolMark::NotSaid)};

// The device starts: RAM is empty, the files stay.
void restart() {
  applog::s_log = nimbus::orch::AppLog();
  applog::s_loaded = applog::s_unread = false;
}
// A device that never had such an app.
void fresh() {
  LittleFS.remove(kFile);
  LittleFS.remove(kTools);
  LittleFS.failOpen.clear();
  restart();
  fake::erasing = false;
  fake::sent = true;
}
std::string fileText() {
  std::ifstream in(LittleFS.at(kFile), std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  for (size_t at; (at = s.find(';')) != std::string::npos;) s.erase(at, 5);   // without the short checksum of each tool as a whole
  return s;
}
size_t written() { return LittleFS.changes.size(); }
// What stands for each tool, whatever the day: "<number> <app>__<tool> <mark>\n".
std::string counted() {
  std::string out;
  std::istringstream in(applog::counts());
  for (std::string line; std::getline(in, line);)
    if (line[0] != '@') out += line.substr(line.find(' ') + 1) + "\n";
  return out;
}
std::string sumLine(const std::vector<ToolDef>& tools) {   // and the short checksum of the name of the one that only reads, "find"
  return "@mail " + nimbus::orch::mcp::toolListSum(tools) + (tools[0].mark == ToolMark::Reads ? ",bdf0855a\n" : ",\n");
}
// The assistant calls mcp.mail.<tool> in a turn that had read outside content before the call was written, or had not: another
// call of the same answer then brought it in.
void call(const char* name, bool outsideBefore) {
  const agent::plain::DispatchTaint turn(/*tainted=*/true, nullptr, nullptr, outsideBefore);
  ArduinoJson::JsonDocument none;
  none.to<ArduinoJson::JsonObject>();
  (void)fake::reg.dispatch(std::string("mcp.mail.") + name, none.as<ArduinoJson::JsonObjectConst>(),
                           nimbus::orch::principalForRole("1001", Role::Admin));
}
void mailServer() {
  applog::listRead("mail", kMail);
  fake::reg.removeByPrefix("mcp.mail.");
  agent::tools::connectorsdev::addServer(fake::reg, "mail", kMail);
}
}  // namespace

// Counted: it followed outside content, it went out, and the server does not say that it only reads.
static void test_which_call_is_counted() {
  struct Case {
    const char* tool;
    bool outsideBefore, sent;
    const char* counted;
  };
  const Case cases[] = {
      {"send", true, true, "1 mail__send c\n"},    {"archive", true, true, "1 mail__archive n\n"}, {"find", true, true, ""},
      {"send", false, true, ""},                  {"archive", false, true, ""},                  {"find", false, true, ""},
      {"send", true, false, ""},                  {"archive", true, false, ""},                  {"send", false, false, ""},
  };
  for (const Case& c : cases) {
    fresh();
    mailServer();
    fake::sent = c.sent;
    fake::marked = 0;
    call(c.tool, c.outsideBefore);
    const std::string what = std::string(c.tool) + (c.outsideBefore ? " after" : " before") + (c.sent ? "" : ", not reached");
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.counted, counted().c_str(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, fake::marked, what.c_str());   // the turn is marked by every one of them, as before
  }
  // An app in which only the owner writes (his tick, lane E2-ASK2): what it answers is no outside content.
  fake::own = true, fake::marked = 0;
  call("find", false);
  fake::own = false;
  TEST_ASSERT_EQUAL(0, fake::marked);
  // What the provider ran itself: it does not say there what the tool does.
  fresh();
  applog::ranAtProvider("docs__send__now");
  applog::ranAtProvider("alone");
  TEST_ASSERT_EQUAL_STRING("1 docs__send__now n\n1 alone n\n", counted().c_str());
}

// The same with the owner's yes between: what he approved runs later, outside a turn, and counts once (the board round of v6.6.0,
// step 18: the card and the run were right, and Safety showed nothing).
struct Tapped : agent::plain::KeptHost {
  std::string blob;
  bool write(size_t, const std::string& b) override { return blob = b, true; }
  bool read(size_t slot, std::string& b) override { return b = blob, slot == 0 && !blob.empty(); }
  uint32_t random() override { return 7; }
  uint64_t now() override { return 1800000000; }
  std::string listSum(const std::string&) override { return applog::listSum("mail"); }
  std::string otherList(const std::string&) override { return applog::otherList("mail"); }
  void said(const agent::plain::TurnCtx&, const std::string&, agent::plain::KeptIds&) override {}
  agent::plain::KeptFact fact(const std::string&, const std::string&) override { return {}; }
  std::string who(const std::string&) override { return ""; }
  std::string closed(const agent::plain::KeptCall&, const std::string&) override { return ""; }
  agent::plain::KeptRun run(const agent::plain::KeptCall& k, const std::string&) override {
    ArduinoJson::JsonDocument none;
    none.to<ArduinoJson::JsonObject>();
    const ToolResult r = fake::reg.dispatch(k.tool, none.as<ArduinoJson::JsonObjectConst>(), nimbus::orch::principalForRole("1001", Role::Admin));
    return {fake::sent, fake::sent, r.success, r.success ? r.output : r.error};
  }
};
static void test_what_he_approved_is_counted_too() {
  const struct {
    const char* tool;
    bool outside, sent;
    const char* counted;
  } cases[] = {{"send", true, true, "1 mail__send c\n"}, {"archive", true, true, "1 mail__archive n\n"}, {"send", false, true, ""}, {"send", true, false, ""}};
  for (const auto& c : cases) {
    fresh();
    mailServer();
    fake::sent = c.sent;
    Tapped host;
    agent::plain::KeptCalls calls(host);
    agent::plain::TurnCtx t;
    t.chatId = "1001", t.turn = 3, t.outsideBefore = c.outside, t.outsideBy = c.outside ? "web_search" : nullptr;
    agent::plain::ToolCall call;
    call.name = std::string("mcp.mail.") + c.tool, call.argsJson = "{}";
    TEST_ASSERT_TRUE(agent::plain::KeptCalls::Keep::Kept == calls.keep(t, call));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", counted().c_str(), "it waits: nothing ran");
    std::vector<agent::plain::AskThing> card;
    calls.waiting(card);
    std::string line, answer;
    (void)calls.carry(card.at(0).id, true, line, answer);
    (void)calls.carry(card.at(0).id, true, line, answer);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.sent ? c.counted : "", counted().c_str(), c.tool);
  }
}

// No flash is touched by a call, nor by a turn that counted nothing; a turn that did writes the file once, after its reply.
static void test_the_flash_is_written_once_after_a_turn_that_counted() {
  fresh();
  mailServer();
  applog::writeOwed();   // the first reading of an approved server's list is kept
  TEST_ASSERT_EQUAL_STRING(sumLine(kMail).c_str(), fileText().c_str());
  size_t at = written();
  for (int i = 0; i < 5; ++i) call("send", true);
  call("find", true);
  TEST_ASSERT_EQUAL_MESSAGE(at, written(), "a call wrote to the flash");
  TEST_ASSERT_EQUAL_STRING("5 mail__send c\n", counted().c_str());
  applog::writeOwed();
  TEST_ASSERT_EQUAL_MESSAGE(at + 1, written(), "once, in place");
  TEST_ASSERT_TRUE(fileText().find(" 5 mail__send c\n") != std::string::npos);
  at = written();
  call("send", false);
  call("find", true);
  mailServer();   // the list again, as at every start
  for (int i = 0; i < 3; ++i) applog::writeOwed();
  TEST_ASSERT_EQUAL_MESSAGE(at, written(), "a turn that counted nothing wrote");
}

// A power cut, or a restart in the middle of a reply, loses that reply's counts and nothing that was written before.
static void test_a_cut_in_the_middle_of_a_reply_loses_that_replys_counts() {
  fresh();
  mailServer();
  call("send", true);
  applog::writeOwed();
  call("send", true);
  call("archive", true);
  restart();
  TEST_ASSERT_EQUAL_STRING("1 mail__send c\n", counted().c_str());
  call("send", true);   // what the tools do is known before the list is read again
  call("find", true);
  TEST_ASSERT_EQUAL_STRING("2 mail__send c\n", counted().c_str());
}

static void test_a_changed_list_keeps_the_approved_checksum() {
  fresh();
  mailServer();
  applog::writeOwed();
  std::vector<ToolDef> other = kMail;
  other[0].mark = ToolMark::Changes;
  restart();
  const size_t at = written();
  for (int i = 0; i < 3; ++i) applog::listRead("mail", other), applog::writeOwed();
  TEST_ASSERT_EQUAL_MESSAGE(at + 1, written(), "only what the list says now, once");
  TEST_ASSERT_EQUAL_STRING(sumLine(kMail).c_str(), fileText().c_str());
  TEST_ASSERT_EQUAL_STRING(" mail__find c\n mail__send c\n mail__archive n\n", applog::says().c_str());   // the page shows what it says now
}

// The owner takes an approval back and gives it again on the page, or in chat, with no message between the two and a restart
// after: the list the server has then is the one he approved, and is no changed one.
static void test_an_approval_given_anew_between_two_messages_starts_afresh() {
  const std::string on = R"([{"name":"Mail","kind":"mcp","url":"https://mail.example/mcp","en":1,"dev":1,"appr":1}])";
  const std::string off = R"([{"name":"Mail","kind":"mcp","url":"https://mail.example/mcp","en":1,"dev":1,"appr":0}])";
  const std::string moved = R"([{"name":"Mail","kind":"mcp","url":"https://else.example/mcp","en":1,"dev":1,"appr":1}])";
  const std::string token = R"([{"name":"Mail","kind":"mcp","url":"https://mail.example/mcp","en":1,"dev":1,"appr":1,"tok":"t"}])";
  std::vector<ToolDef> other = kMail;
  other[0].mark = ToolMark::Changes;
  const struct {
    const char* what;
    std::vector<std::string> stored;
    bool fresh;
  } cases[] = {{"taken back and given", {off, on}, true}, {"removed, added, given", {"[]", off, on}, true}, {"removed, added at another address", {"[]", moved}, true},
               {"every connector cleared", {"", on}, true},  {"a new token", {token}, false},              {"stored as it was", {on}, false}};
  for (const auto& c : cases)
    for (bool restarted : {false, true}) {
      fresh();
      mailServer();
      applog::writeOwed();
      for (const std::string& now : c.stored) applog::approvals(now.c_str());   // store::setConnectorsJson
      if (restarted) restart();
      const std::string what = std::string(c.what) + (restarted ? ", then a restart" : "");
      TEST_ASSERT_EQUAL_STRING_MESSAGE(c.fresh ? "" : sumLine(kMail).c_str(), fileText().c_str(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!c.fresh, applog::known("mail"), what.c_str());   // false: the next message reads its list
      applog::listRead("mail", other);
      applog::writeOwed();
      TEST_ASSERT_EQUAL_STRING_MESSAGE(sumLine(c.fresh ? other : kMail).c_str(), fileText().c_str(), what.c_str());
    }
  // What leaves every approval as it is touches no flash.
  const size_t at = written();
  applog::approvals(token.c_str());
  TEST_ASSERT_EQUAL(at, written());
}

static void test_a_write_that_failed_is_owed() {
  fresh();
  mailServer();
  call("send", true);
  fake::erasing = true;   // a reset is erasing the store: nothing is written
  applog::writeOwed();
  TEST_ASSERT_FALSE(LittleFS.exists(kFile));
  fake::erasing = false;
  applog::writeOwed();
  TEST_ASSERT_TRUE(fileText().find(" 1 mail__send c\n") != std::string::npos);
}

// The file is there and can't be opened: nothing is written over it, and no list read meanwhile counts as the approved one. Once it
// can be read, what it holds stands again, and the calls counted meanwhile too. The second file can always go.
static void test_a_file_that_could_not_be_read_is_not_written_over() {
  fresh();
  mailServer();
  call("send", true);
  applog::writeOwed();
  const std::string file = fileText();
  std::vector<ToolDef> other = kMail;
  other[0].mark = ToolMark::Changes;
  restart();
  LittleFS.failOpen = {kFile};
  applog::listRead("mail", other);
  call("archive", true);
  applog::writeOwed();
  applog::approvals(R"([{"name":"Mail","kind":"mcp","url":"https://mail.example/mcp","en":1,"dev":1,"appr":1}])");
  TEST_ASSERT_EQUAL_STRING_MESSAGE(file.c_str(), fileText().c_str(), "written over");
  TEST_ASSERT_FALSE(applog::known("mail"));   // its list is read again before the next message
  TEST_ASSERT_EQUAL('n', applog::mark("mail", "find"));
  LittleFS.failOpen.clear();
  TEST_ASSERT_TRUE(applog::known("mail"));
  applog::listRead("mail", other);
  TEST_ASSERT_TRUE_MESSAGE(applog::listChanged("mail"), "the changed list counts as approved");
  TEST_ASSERT_EQUAL_STRING("1 mail__send c\n1 mail__archive n\n", counted().c_str());
  applog::writeOwed();
  TEST_ASSERT_TRUE(fileText().find(file) == 0 && fileText().find(" 1 mail__archive n\n") != std::string::npos);
  restart();
  LittleFS.failOpen = {kTools};
  TEST_ASSERT_TRUE(!applog::known("mail") && !applog::listChanged("mail"));
  applog::listRead("mail", other);
  TEST_ASSERT_TRUE(applog::listChanged("mail"));
}

static void test_a_damaged_file_is_read_as_far_as_it_goes() {
  fresh();
  std::ofstream(LittleFS.at(kFile), std::ios::binary) << "0 4 mail__send c\n0 1 mail__arch";
  TEST_ASSERT_EQUAL_STRING("4 mail__send c\n", counted().c_str());
}

// The device's wiring, in the sources no host build runs: every turn's scope is followed by the one write, the provider's
// calls reach the count, the list is read under no lock, and the page's route sends what the card shows.
static std::string sourceOf(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}
static size_t countOf(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
  return n;
}
// By the name Nimbus gave the tool, as the rails ask (asksdev::appTool): the app spells it its own way.
static void test_a_tool_of_another_spelling() {
  fresh();
  applog::listRead("mail", {tool("Find-Mail", ToolMark::Reads), tool("send-mail", ToolMark::Changes)});
  TEST_ASSERT_TRUE(applog::reads("mail", "find_mail") && !applog::reads("mail", "send_mail"));
  TEST_ASSERT_TRUE(applog::lets("mail", "send_mail", {"send-mail"}) && !applog::lets("mail", "send_mail", {"Find-Mail"}));
}

static void test_the_device_wires_it() {
  const std::string orch = sourceOf("src/agent/orchestrator_plain.cpp");
  size_t turns = 0;
  for (size_t at = orch.find("const store::TurnFigures figures;"); at != std::string::npos;
       at = orch.find("const store::TurnFigures figures;", at + 1), ++turns) {
    const size_t end = orch.find("\n  }\n", at);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("  applog::writeOwed();", orch.substr(end + 5, 22).c_str(), "a turn's end does not write");
  }
  TEST_ASSERT_EQUAL(3, (int)turns);
  // ... and a call he approved, which runs between two turns: the count stays after a restart.
  const size_t run = orch.find("plain::KeptRun runKept(");
  const std::string approved = orch.substr(run, orch.find("\n}\n", run) - run);
  TEST_ASSERT_TRUE(approved.find("dispatch(tool, ") < approved.find("  applog::writeOwed();") && approved.find("  applog::writeOwed();") != std::string::npos);
  TEST_ASSERT_EQUAL(4, (int)countOf(orch, "applog::writeOwed();"));
  TEST_ASSERT_EQUAL(1, (int)countOf(orch, "d.ranAfterOutside = applog::ranAtProvider;"));
  const std::string con = sourceOf("src/agent/connectors.cpp");
  const size_t sync = con.find("static void readList(ToolRegistry& reg, const Desired& pick) {");
  TEST_ASSERT_TRUE(sync != std::string::npos);
  const std::string body = con.substr(sync, con.find("\n}\n", sync) - sync);
  TEST_ASSERT_TRUE(body.find("discover(") < body.find("applog::listRead(") && body.find("applog::listRead(") < body.find("commitDiscovery("));
  TEST_ASSERT_TRUE(body.find("memory::Lock") == std::string::npos);
  // Every write of the connectors goes through the one setter, which tells the log; a server whose list went is read anew.
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "st->discovered = st->discovered && agent::applog::known(d.slug.c_str()) && st->given == d.given;"));
  // Which list is read next is the core's choice (test_mcp_resilience), over every server that waits, and the one asked is noted.
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "const int at = mc::nextListToAsk(asks, now);"));
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "st->askedMs = mc::askedAt(now);"));
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "st->askedMs = mc::askedAt(millis());"));   // ... and again when the reading has failed
  // E2-ASK2: a place for every server the owner can have; a call whose session the server ended is made once more in a new one; a
  // tool that says only now that it only reads stays here, and is not the provider's.
  // E2-CURH: after a start one list is read every 5 s (mc::ListPace), and the wait for Telegram ends when the next one is due; a
  // call to a tool that is not registered asks for its app's list in the call, and so does his yes to one that was kept.
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "if (first && (WiFi.status() != WL_CONNECTED || !s_pace.due(millis()))) return;"));
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "s_pace.found(one);"));
  TEST_ASSERT_EQUAL(1, (int)countOf(sourceOf("src/agent/telegram.cpp"), "waitS = nimbus::net::tgPollBesideAgentsS(connectors::mcp::msToNextList(), waitS);"));
  const std::string asks = sourceOf("src/agent/asks_device.cpp");
  TEST_ASSERT_EQUAL(1, (int)countOf(asks, "if (memory::registry().resolveName(tool).empty()) return notHere(tool);"));
  TEST_ASSERT_EQUAL(1, (int)countOf(asks, "(void)connectors::mcp::reach(memory::registry(), k.tool, /*pressed=*/true);"));
  // The rails ask by the name Nimbus gave the tool; the app's list and his ticks hold the app's own ("find-page").
  TEST_ASSERT_EQUAL(1, (int)countOf(asks, "out.reads = applog::reads(server.c_str(), name.c_str());"));
  TEST_ASSERT_EQUAL(1, (int)countOf(sourceOf("src/agent/connectors_approval.cpp"), "return tool.empty() ? c.ownOnly : applog::lets(slug.c_str(), tool.c_str(), c.freeTools);"));
  // ... and until then a request names the tools it had when its list was read last.
  TEST_ASSERT_EQUAL(1, (int)countOf(con, "if (!st->discovered) reg.setUnread(d.slug.c_str(), agent::applog::named(d.slug.c_str(), d.given));"));
  for (const char* line : {"ServerState* s_srv[kMaxConnectors];", "if (mc::sessionGone(resp.status, q.session.length() > 0) && openAnew(q, name)) exchange(q, resp);",
                           "if (sent) *sent = resp.sent && !mc::refusedUnread(resp.status);", "return readsOnly(slug, t);"})
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)countOf(con, line), line);
  const std::string kept = sourceOf("src/agent/store.cpp");
  const size_t setter = kept.find("bool   setConnectorsJson(const String& v) {");
  const std::string set = kept.substr(setter, kept.find("\n}\n", setter) - setter);
  TEST_ASSERT_TRUE(set.find("if (!putStrShrinkSafe(AKEY_CONNECTORS, v)) return false;") < set.find("applog::approvals(v.c_str());"));
  TEST_ASSERT_EQUAL(1, (int)countOf(kept, "(AKEY_CONNECTORS, v)"));
  const std::string web = sourceOf("src/net/webui.cpp");
  for (const char* field : {"nimbus::orch::connectorCard(c, o)", "return nimbus::orch::connectorSetError(cs);", "out[\"says\"] = agent::applog::says();"})
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)countOf(web, field), field);
  TEST_ASSERT_EQUAL(1, (int)countOf(sourceOf("src/net/safety_routes.cpp"), "agent::applog::counts()"));
}

int main(int, char**) {
  const std::filesystem::path root = std::filesystem::temp_directory_path() / ("applog-" + std::to_string(getpid()));
  std::filesystem::create_directories(root);
  LittleFS.root = root.string();
  LittleFS.mkdir("/data");
  UNITY_BEGIN();
  RUN_TEST(test_which_call_is_counted);
  RUN_TEST(test_what_he_approved_is_counted_too);
  RUN_TEST(test_the_flash_is_written_once_after_a_turn_that_counted);
  RUN_TEST(test_a_cut_in_the_middle_of_a_reply_loses_that_replys_counts);
  RUN_TEST(test_a_changed_list_keeps_the_approved_checksum);
  RUN_TEST(test_an_approval_given_anew_between_two_messages_starts_afresh);
  RUN_TEST(test_a_write_that_failed_is_owed);
  RUN_TEST(test_a_file_that_could_not_be_read_is_not_written_over);
  RUN_TEST(test_a_damaged_file_is_read_as_far_as_it_goes);
  RUN_TEST(test_a_tool_of_another_spelling);
  RUN_TEST(test_the_device_wires_it);
  const int failed = UNITY_END();
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  return failed;
}
