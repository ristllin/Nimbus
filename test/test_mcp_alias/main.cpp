// Lane E2-Z7 (G39, ruling 130 item 10): engine 1's tool names on engine 2's LAN /mcp endpoint.
// A registry with engine 2's names and the access rows installed, called as the LAN principal through
// mcpWithAliases: an engine-1 name reaches its engine-2 tool with its arguments mapped, tools/list adds the
// aliases under the engine-2 tool's description, and the LAN keeps the engine-2 rows (no stop, no schedule).
#include <unity.h>

#include <string>
#include <vector>

#include "nimbus/orch/action_rules.h"
#include "nimbus/orch/mcp_alias.h"
#include "nimbus/orch/mcp_client.h"     // registerServerTools
#include "nimbus/orch/tool_groups.h"    // registerMore
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/vector_memory.h"   // kMcpNs
#include "nimbus/sys/web_guard.h"        // toolWaitsOnNetwork

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

namespace {

struct Lan {
  ToolRegistry reg;
  std::string lastTool, lastArgs;
  Principal who = principalForRole(kMcpNs, Role::User);

  Lan() {
    who.ns = kMcpNs;
    for (const char* n : {"read_file", "list_files", "note", "skill_list", "agent_stop", "schedule", "append_file",
                          "edit_file", "delete_file", "file_stat", "share_file", "fetch_url", "pdf_write"}) {
      const std::string name = n;
      reg.add(name, std::string("engine-2 ") + name, [this, name](ArduinoJson::JsonObjectConst a, const Principal&) {
        lastTool = name;
        lastArgs.clear();
        serializeJson(a, lastArgs);
        return ToolResult::ok("ran " + name);
      }, R"({"type":"object"})");
    }
    installActionRules(reg, [] { return false; }, [] { return std::string(); });
  }
  std::string rpc(const std::string& body) {
    return mcpWithAliases(body, [this](const std::string& b) { return reg.handleRpc(b, who); });
  }
  std::string call(const std::string& name, const std::string& args) {
    return rpc("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"" + name +
               "\",\"arguments\":" + args + "}}");
  }
};

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

}  // namespace

static void test_engine1_file_names_reach_the_engine2_tools() {
  Lan l;
  const std::string r = l.call("files.read", R"({"project":"notes","name":"a.md","offset":40})");
  TEST_ASSERT_TRUE_MESSAGE(has(r, "ran read_file") && has(r, "\"id\":7"), r.c_str());
  TEST_ASSERT_EQUAL_STRING(R"({"path":"notes/a.md","offset":40})", l.lastArgs.c_str());
  TEST_ASSERT_TRUE(has(l.call("files.list", R"({"project":"notes"})"), "ran list_files"));
  TEST_ASSERT_EQUAL_STRING(R"({"prefix":"notes/"})", l.lastArgs.c_str());
  TEST_ASSERT_TRUE(has(l.call("skill.list", "{}"), "ran skill_list"));
  TEST_ASSERT_TRUE(has(l.call("memory.write", R"({"content":"Tea: buy oolong on Friday"})"), "ran note"));
  TEST_ASSERT_EQUAL_STRING(R"({"op":"set","key":"tea-buy-oolong-on-friday","value":"Tea: buy oolong on Friday"})",
                           l.lastArgs.c_str());
}

static void test_tools_list_adds_the_aliases_of_listed_tools() {
  Lan l;
  const std::string r = l.rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
  for (const char* n : {"\"files.read\"", "\"files.list\"", "\"skill.list\"", "\"memory.write\"", "\"read_file\""})
    TEST_ASSERT_TRUE_MESSAGE(has(r, n), n);
  TEST_ASSERT_TRUE(has(r, R"("name":"files.read","description":"engine-2 read_file")"));
  TEST_ASSERT_FALSE(has(r, "memory.search"));   // no engine-2 tool the LAN may call
  // E2-Z17: the schemas built from each alias's field list read as engine 1's (type, properties, required).
  TEST_ASSERT_TRUE(has(r, R"("name":"files.read","description":"engine-2 read_file","inputSchema":{"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"offset":{"type":"integer"}},"required":["project","name"]}})"));
  TEST_ASSERT_TRUE(has(r, R"("name":"skill.list","description":"engine-2 skill_list","inputSchema":{"type":"object","properties":{}}})"));
  TEST_ASSERT_TRUE(has(r, R"("name":"files.list","description":"engine-2 list_files","inputSchema":{"type":"object","properties":{"project":{"type":"string"}}}})"));
}

static void test_the_lan_keeps_the_engine2_rows() {
  Lan l;
  TEST_ASSERT_TRUE(has(l.call("agent_stop", R"({"id":"j1"})"), "\"isError\":true"));
  TEST_ASSERT_TRUE(has(l.call("schedule", R"({"op":"list"})"), "\"isError\":true"));
  TEST_ASSERT_TRUE(has(l.call("note", R"({"op":"set","key":"k","value":"v"})"), "ran note"));   // the handler's line
  TEST_ASSERT_TRUE(has(l.call("memory.search", R"({"query":"tea"})"), "unknown"));
}

// Lane E2-Z14: the two steps the device's /mcp route takes (its dispatch stays inside its WebLock) answer as the
// one-call form does.
static void test_the_two_steps_answer_as_the_one_call() {
  Lan l;
  for (const std::string body : {std::string(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"files.read","arguments":{"project":"p","name":"a.md"}}})"),
                                 std::string(R"({"jsonrpc":"2.0","id":4,"method":"tools/list"})")}) {
    bool listing = false;
    const std::string req = mcpAliasRequest(body, listing);
    const std::string two = mcpAliasResponse(l.reg.handleRpc(req, l.who), listing);
    TEST_ASSERT_EQUAL_STRING(l.rpc(body).c_str(), two.c_str());
  }
}

// Lane E2-Z8 (ruling 132 item 2): the host answers memory.search (the connection's own search) and memory.write
// (a note HELD for the owner's approval); tools/list then names memory.search.
static void test_memory_search_and_a_held_memory_write_on_the_lan() {
  Lan l;
  std::string asked, heldKey, heldText;
  McpLocal local;
  local.search = [&](const std::string& q, bool& failed) {
    asked = q;
    failed = false;
    return std::string("1 memory: tea is oolong");
  };
  local.holdNote = [&](const std::string& key, const std::string& content, bool& failed) {
    heldKey = key;
    heldText = content;
    failed = false;
    return std::string("held for the owner's approval");
  };
  auto rpc = [&](const std::string& body) {
    return mcpWithAliases(body, [&l](const std::string& b) { return l.reg.handleRpc(b, l.who); }, local);
  };
  const std::string s = rpc(R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"memory.search","arguments":{"query":"tea"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(s, "tea is oolong") && has(s, "\"isError\":false") && has(s, "\"id\":3"), s.c_str());
  TEST_ASSERT_EQUAL_STRING("tea", asked.c_str());
  const std::string w = rpc(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"memory.write","arguments":{"content":"Tea: oolong"}}})");
  TEST_ASSERT_TRUE_MESSAGE(has(w, "held for the owner"), w.c_str());
  TEST_ASSERT_EQUAL_STRING("tea-oolong", heldKey.c_str());
  TEST_ASSERT_TRUE(l.lastTool.empty());   // the note tool never ran: nothing took effect
  TEST_ASSERT_TRUE(has(rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})"), "\"memory.search\""));
  TEST_ASSERT_TRUE(has(rpc(R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"files.list","arguments":{}}})"),
                       "ran list_files"));
}

// E2-Z17 (G39, ruling 130 item 10): every other engine-1 LAN-open file name reaches the engine-2 tool that does the
// same, its arguments mapped; a name with no engine-2 counterpart answers that it is not available, never unknown.
static void test_every_engine1_lan_name_maps_or_says_it_is_not_available() {
  Lan l;
  struct Case { const char* name; const char* args; const char* tool; const char* mapped; };
  const Case cases[] = {
      {"files.append", R"({"project":"p","name":"a.md","text":"x"})", "append_file", R"({"path":"p/a.md","text":"x"})"},
      {"files.edit", R"({"project":"p","name":"a.md","find":"x","replace":"y","all":true})", "edit_file",
       R"({"path":"p/a.md","old":"x","new":"y","all":true})"},
      {"files.delete", R"({"project":"p","name":"a.md"})", "delete_file", R"({"path":"p/a.md"})"},
      {"files.stat", R"({"project":"p","name":"a.md"})", "file_stat", R"({"path":"p/a.md"})"},
      {"files.share", R"({"project":"p","name":"a.md","share":true})", "share_file", R"({"path":"p/a.md","share":true})"},
      {"files.fetch", R"({"url":"https://x.test/f","project":"p","name":"f.bin"})", "fetch_url",
       R"({"path":"p/f.bin","url":"https://x.test/f"})"},
      {"files.pdf", R"({"project":"p","name":"r.pdf","title":"T","text":"x"})", "pdf_write",
       R"({"path":"p/r.pdf","title":"T","text":"x"})"},
  };
  for (const Case& c : cases) {
    const std::string r = l.call(c.name, c.args);
    TEST_ASSERT_TRUE_MESSAGE(has(r, std::string("ran ") + c.tool), (std::string(c.name) + ": " + r).c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.mapped, l.lastArgs.c_str(), c.name);
  }
  for (const char* gone : {"files.search", "skill.get", "memory.update", "memory.pin", "memory.episodic", "memory.archive"}) {
    l.lastTool.clear();
    const std::string r = l.call(gone, "{}");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "not available on this device's engine") && has(r, "\"isError\":true"), r.c_str());
    TEST_ASSERT_FALSE_MESSAGE(has(r, "unknown"), gone);
    TEST_ASSERT_TRUE(l.lastTool.empty());
  }
  const std::string list = l.rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
  for (const char* n : {"\"files.append\"", "\"files.edit\"", "\"files.pdf\"", "\"files.fetch\""})
    TEST_ASSERT_TRUE_MESSAGE(has(list, n), n);
}

// E2-Z21 (G39, ruling 130 item 10, ruling 132 item 2): the six engine-1 LAN names the host answers: the reads on
// what engine 2 has (files.search with its project, skill.get, memory.episodic and memory.archive search and list
// with engine 1's arguments as sent), the changes (memory.update, memory.pin, an archive restore) as a note held
// for the owner naming the change; nothing reaches an engine-2 tool, and tools/list names each answered one.
static void test_the_six_engine1_lan_names_read_or_are_held_for_the_owner() {
  Lan l;
  std::vector<std::string> ran, held;
  McpLocal local;
  local.fileSearch = [&](const std::string& q, const std::string& project, bool& failed) {
    ran.push_back("files " + q + " in " + project);
    failed = false;
    return std::string("notes/tea.md  (score 3)");
  };
  local.skillGet = [&](const std::string& id, bool& failed) {
    ran.push_back("skill " + id);
    failed = id != "brew";
    return failed ? std::string("unknown skill id (call skill_list)") : std::string("# Brew\nsteep 3 min");
  };
  local.readMemory = [&](const std::string& name, const std::string& args, bool& failed) {
    ran.push_back(name + " " + args);
    failed = false;
    return std::string("read");
  };
  local.holdNote = [&](const std::string& key, const std::string& content, bool& failed) {
    held.push_back(key + "=" + content);
    failed = false;
    return std::string("held for the owner's approval");
  };
  auto call = [&](const std::string& name, const std::string& args) {
    return mcpWithAliases("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"" + name +
                              "\",\"arguments\":" + args + "}}",
                          [&l](const std::string& b) { return l.reg.handleRpc(b, l.who); }, local);
  };
  TEST_ASSERT_TRUE(has(call("files.search", R"({"query":"tea","project":"notes"})"), "notes/tea.md"));
  TEST_ASSERT_TRUE(has(call("skill.get", R"({"id":"brew"})"), "steep 3 min"));
  const std::string none = call("skill.get", R"({"id":"nope"})");
  TEST_ASSERT_TRUE_MESSAGE(has(none, "unknown skill id") && has(none, "\"isError\":true"), none.c_str());
  TEST_ASSERT_TRUE(has(call("memory.episodic", R"({"query":"tea","days":3})"), "read"));
  TEST_ASSERT_TRUE(has(call("memory.archive", R"({"action":"search","query":"tea"})"), "read"));
  TEST_ASSERT_TRUE(has(call("memory.archive", R"({"action":"list"})"), "read"));
  TEST_ASSERT_EQUAL(6, (int)ran.size());
  TEST_ASSERT_EQUAL_STRING("files tea in notes", ran[0].c_str());
  // E2-Z24 (review item 9): the earlier listing's query and days reach the handler as engine 1's text and since_hours.
  TEST_ASSERT_EQUAL_STRING(R"(memory.episodic {"text":"tea","since_hours":72})", ran[3].c_str());
  TEST_ASSERT_EQUAL_STRING(R"(memory.archive {"action":"list"})", ran[5].c_str());
  TEST_ASSERT_TRUE(has(call("memory.update", R"({"id":"m7","content":"tea is green"})"), "held for the owner"));
  TEST_ASSERT_TRUE(has(call("memory.pin", R"({"id":"m7","action":"delete"})"), "held for the owner"));
  TEST_ASSERT_TRUE(has(call("memory.archive", R"({"action":"restore","id":"a3"})"), "held for the owner"));
  const std::string noId = call("memory.update", R"({"content":"x"})");
  TEST_ASSERT_TRUE_MESSAGE(has(noId, "\"isError\":true"), noId.c_str());
  TEST_ASSERT_EQUAL(3, (int)held.size());
  TEST_ASSERT_TRUE_MESSAGE(has(held[0], "Change memory m7 to: tea is green"), held[0].c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(held[1], "delete memory m7"), held[1].c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(held[2], "Restore archived memory a3"), held[2].c_str());
  TEST_ASSERT_EQUAL(6, (int)ran.size());   // a change never reads or runs anything
  TEST_ASSERT_TRUE(l.lastTool.empty());    // no engine-2 tool ran
  const std::string list = mcpWithAliases(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})",
                                          [&l](const std::string& b) { return l.reg.handleRpc(b, l.who); }, local);
  for (const char* n : {"\"files.search\"", "\"skill.get\"", "\"memory.episodic\"", "\"memory.archive\"",
                        "\"memory.update\"", "\"memory.pin\""})
    TEST_ASSERT_TRUE_MESSAGE(has(list, n), n);
  TEST_ASSERT_FALSE(has(list, "\"memory.search\""));   // its hook is not set here
}

// E2-Z24 (review item 9): memory.episodic is listed with engine 1's arguments, and a text-filtered call reaches the
// handler with them as sent (red before: the listing named query and days, which the handler never reads).
static void test_memory_episodic_is_listed_and_called_with_engine1s_arguments() {
  Lan l;
  std::string got;
  McpLocal local;
  local.readMemory = [&](const std::string& name, const std::string& args, bool& failed) {
    got = name + " " + args;
    failed = false;
    return std::string("1 row");
  };
  auto rpc = [&](const std::string& body) {
    return mcpWithAliases(body, [&l](const std::string& b) { return l.reg.handleRpc(b, l.who); }, local);
  };
  (void)rpc(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"memory.episodic","arguments":{"text":"dentist","since_hours":168}}})");
  TEST_ASSERT_EQUAL_STRING(R"(memory.episodic {"text":"dentist","since_hours":168})", got.c_str());
  const std::string list = rpc(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
  const size_t at = list.find("\"memory.episodic\"");
  TEST_ASSERT_TRUE(at != std::string::npos);
  const std::string row = list.substr(at, list.find("}}}", at) - at);
  TEST_ASSERT_TRUE_MESSAGE(has(row, "\"text\"") && has(row, "\"since_hours\"") && !has(row, "\"query\""), row.c_str());
}

// Lane E2-ASK1 (item 226): how long a tool call of a connected app may last. The LAN endpoint answers on the web task, which
// the 8 s watchdog watches, so no such call may run there: not under its own name, not in the spelling a model uses, not
// through `more`. The owner's own turn runs it, in a task that may wait and under no card lock (test_web_guard
// test_tool_server_calls_never_hold_the_card_lock). So the watchdog sets no limit on kCallTimeout.
static void test_no_tool_of_a_connected_app_runs_on_the_lan_endpoint() {
  Lan l;
  int ran = 0;
  mcp::ToolDef one, two;
  one.name = "find-mail";
  two.name = "send";
  for (mcp::ToolDef* t : {&one, &two}) t->inputSchemaJson = "{}";
  mcp::registerServerTools(l.reg, "mail", {one, two},
                           [&ran](const std::string&, const std::string&, ArduinoJson::JsonObjectConst, const Principal&) {
                             ran++;
                             return ToolResult::ok("called");
                           });
  registerMore(l.reg);
  for (const char* name : {"mcp.mail.find_mail", "mcp_mail_find_mail", "mcp.mail.send", "mcp_mail_send"}) {
    const std::string direct = l.call(name, "{}");
    TEST_ASSERT_FALSE_MESSAGE(has(direct, "called"), direct.c_str());
    const std::string through = l.call("more", std::string(R"({"name":")") + name + R"(","args":{}})");
    TEST_ASSERT_FALSE_MESSAGE(has(through, "called"), through.c_str());
  }
  TEST_ASSERT_EQUAL(0, ran);
  // By its registered name it is refused before the registry is asked: the web task's own rule.
  TEST_ASSERT_TRUE(nimbus::sys::toolWaitsOnNetwork("mcp.mail.find_mail"));
  // The owner writing now runs it, directly and through more: the refusals above are the endpoint's, not the tool's.
  l.who = principalForRole("1001", Role::Admin);
  TEST_ASSERT_TRUE(has(l.call("mcp.mail.send", "{}"), "called"));
  TEST_ASSERT_TRUE(has(l.call("more", R"({"name":"mcp.mail.send","args":{}})"), "called"));
  TEST_ASSERT_EQUAL(2, ran);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_engine1_file_names_reach_the_engine2_tools);
  RUN_TEST(test_tools_list_adds_the_aliases_of_listed_tools);
  RUN_TEST(test_the_lan_keeps_the_engine2_rows);
  RUN_TEST(test_the_two_steps_answer_as_the_one_call);
  RUN_TEST(test_memory_search_and_a_held_memory_write_on_the_lan);
  RUN_TEST(test_every_engine1_lan_name_maps_or_says_it_is_not_available);
  RUN_TEST(test_the_six_engine1_lan_names_read_or_are_held_for_the_owner);
  RUN_TEST(test_memory_episodic_is_listed_and_called_with_engine1s_arguments);
  RUN_TEST(test_no_tool_of_a_connected_app_runs_on_the_lan_endpoint);
  return UNITY_END();
}
