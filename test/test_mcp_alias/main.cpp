// Lane E2-Z7 (G39, ruling 130 item 10): engine 1's tool names on engine 2's LAN /mcp endpoint.
// A registry with engine 2's names and the access rows installed, called as the LAN principal through
// mcpWithAliases: an engine-1 name reaches its engine-2 tool with its arguments mapped, tools/list adds the
// aliases under the engine-2 tool's description, and the LAN keeps the engine-2 rows (no stop, no schedule).
#include <unity.h>

#include <string>

#include "nimbus/orch/action_rules.h"
#include "nimbus/orch/mcp_alias.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/vector_memory.h"   // kMcpNs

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
    for (const char* n : {"read_file", "list_files", "note", "skill_list", "agent_stop", "schedule"}) {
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

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_engine1_file_names_reach_the_engine2_tools);
  RUN_TEST(test_tools_list_adds_the_aliases_of_listed_tools);
  RUN_TEST(test_the_lan_keeps_the_engine2_rows);
  RUN_TEST(test_the_two_steps_answer_as_the_one_call);
  return UNITY_END();
}
