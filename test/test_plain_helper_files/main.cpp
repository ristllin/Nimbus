// test_plain_helper_files (lane E2-SUB1): what a helper (a sub-agent of engine 2) is given, over the real JobEngine and the
// real agent_start tool. A start looks up every file it names before anything is queued or paid; one that cannot go starts
// nothing and the answer says which and why; the answer to a start says what the helper got.
#include <unity.h>

#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../support/fake_fabric.h"
#include "nimbus/harness/jobs.h"
#include "nimbus/harness/plain/agents.h"
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/journal.h"
#include "nimbus/orch/tool_registry.h"

namespace plain = agent::plain;
namespace orch = nimbus::orch;

namespace {

constexpr char kChat[] = "1001";

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// Bytes that begin as a picture, a PDF or a sound do, `n` in all.
std::string bytesOf(const std::string& head, size_t n) {
  std::string s = head;
  for (size_t i = s.size(); i < n; ++i) s += (char)(uint8_t)(i * 37 + (i >> 8) * 11);
  return s;
}
std::string jpegOf(size_t n) { return bytesOf(std::string("\xFF\xD8\xFF\xE0\0\x10JFIF\0", 11), n); }
std::string binaryOf(size_t n) { return bytesOf(std::string("\x7F" "ELF\2\1\1\0", 8), n); }

struct FakeStore : orch::JournalStore {
  std::map<int, std::string> slots;
  std::string get(int slot) override { return slots.count(slot) ? slots[slot] : std::string(); }
  bool put(int slot, const std::string& v) override { return slots[slot] = v, true; }
  bool remove(int slot) override { return slots.erase(slot), true; }
  void clearNs() override { slots.clear(); }
};

// One device: its card ("project/name" -> bytes), the job engine and the agent tools, one chat.
struct Rig {
  uint32_t ms = 1000;
  std::map<std::string, std::string> card;
  std::map<std::string, std::string> skills;
  std::string context;                  // what Deps::chatContext renders
  std::vector<std::string> delivered;   // the device's own lines to the person
  harness_test::FakeAdapter adapter;
  FakeStore store;
  orch::Journal journal;
  agent::HeavyFabric fabric;
  orch::ToolRegistry reg;
  std::unique_ptr<agent::JobEngine> jobs;

  Rig() {
    adapter.backend = "anthropic";
    adapter.pollScript = {agent::JobState::Running};
    fabric.registerAdapter(&adapter);
    journal.begin(&store);
    agent::JobEngine::Deps j;
    j.platform.nowMs = [this] { return ms; };
    j.platform.freeHeap = [] { return 200000u; };
    j.fabric = &fabric;
    j.journal = &journal;
    j.deliver = [this](const std::string&, const std::string& t) { delivered.push_back(t); };
    j.subPriority = [] { return std::string("anthropic"); };
    j.providerHasKey = [](const std::string& p) { return p == "anthropic"; };
    j.subModel = [](const std::string&) { return std::string("claude-haiku-5-5"); };
    j.modelIsValid = [](const std::string&, const std::string& m) { return m == "claude-haiku-5-5"; };
    j.chatContext = [this](const std::string&) { return context; };
    j.resolveSkill = [this](const std::string& id) { return skills.count(id) ? skills[id] : std::string(); };
    j.readDoc = [this](const std::string&, const std::string& prj, const std::string& name) {
      const size_t n = name.size();
      if (n < 3 || name.substr(n - 3) != ".md") return std::string();
      return card.count(prj + "/" + name) ? card[prj + "/" + name] : std::string();
    };
    j.helperFiles.find = [this](const std::string&, plain::HelperFile& f) {
      const auto it = card.find(f.name);
      if (it == card.end()) return false;
      return f.path = f.name, f.size = it->second.size(), true;
    };
    j.helperFiles.read = [this](const plain::HelperFile& f, size_t at, uint8_t* to, size_t want) {
      const auto it = card.find(f.path);
      return it != card.end() && it->second.size() == f.size && at + want <= f.size && it->second.copy((char*)to, want, at) == want;
    };
    j.reportTurns = true;
    j.reportProject = plain::kAgentsProject;
    jobs.reset(new agent::JobEngine(std::move(j)));
    plain::AgentsDeps a;
    a.jobs = jobs.get();
    a.chat = [] { return std::string(kChat); };
    a.dispatchNow = [this] { (void)jobs->dispatchQueued(); };
    TEST_ASSERT_TRUE(plain::registerAgentTools(reg, a).ok());
  }

  orch::ToolResult start(const std::string& name, const std::string& task, const std::vector<std::string>& files,
                         const std::string& skill = std::string()) {
    ArduinoJson::JsonDocument a;
    a["name"] = name;
    a["task"] = task;
    for (const std::string& f : files) a["files"].add(f);
    if (!skill.empty()) a["skill"] = skill;
    ms += 5000;   // the gap between two starts
    return reg.dispatch("agent_start", a.as<ArduinoJson::JsonObjectConst>(), orch::principalForRole(kChat, orch::Role::Admin));
  }
  void pumps(int n) {
    for (int i = 0; i < n; ++i) ms += 5000, (void)jobs->pumpToReport();
  }
  std::string sent(size_t i) const { return i < adapter.dispatched.size() ? adapter.dispatched[i].instruction : std::string(); }
};

// Nothing started, nothing waits, and no brief holds the old note.
void nothingStarted(Rig& r, const orch::ToolResult& a, const std::string& what) {
  TEST_ASSERT_FALSE_MESSAGE(a.success, (what + ": " + a.output).c_str());
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.adapter.dispatched.size(), what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(0, r.jobs->pendingCount(), what.c_str());
}

}  // namespace

// Red before: "started id=job0000", and the helper read "[ATTACHED chat-1/photo-1.jpg: not found or unreadable]", paid.
static void test_a_file_that_cannot_go_starts_nothing_and_the_answer_says_which_and_why() {
  struct Case { const char* name; std::string bytes; std::vector<std::string> says; };
  const std::vector<Case> cases = {
      {"house/none.md", "", {"house/none.md", "no such file"}},
      {"house/tool.bin", binaryOf(5000), {"house/tool.bin", "5000 bytes", "cannot go to a helper"}},
      {"house/empty.md", "", {"house/empty.md", "empty"}},
      {"house/long.md", std::string(300 * 1024, 'a'), {"house/long.md", "307200 bytes", "room for 24576 bytes"}},
  };
  for (const Case& c : cases) {
    Rig r;
    if (!has(c.name, "none")) r.card[c.name] = c.bytes;
    r.card["house/plan.md"] = "the plan";
    const orch::ToolResult a = r.start("look", "read it", {"house/plan.md", c.name});
    nothingStarted(r, a, c.name);
    for (const std::string& s : c.says) TEST_ASSERT_TRUE_MESSAGE(has(a.error, s), (s + " | " + a.error).c_str());
    TEST_ASSERT_FALSE_MESSAGE(has(a.error, "plan.md"), a.error.c_str());   // that one could go
    TEST_ASSERT_EQUAL(0, (int)r.delivered.size());                          // the assistant deals with it, no line to the person
  }
}

static void test_the_answer_to_a_start_says_what_the_helper_got() {
  Rig r;
  r.card["house/plan.md"] = "the plan";
  r.skills["surveyor"] = "Measure twice.";
  r.context = "[CONTEXT]\nuser: hello\n";
  const orch::ToolResult a = r.start("look", "read it", {"house/plan.md"}, "surveyor");
  TEST_ASSERT_TRUE_MESSAGE(a.success, a.error.c_str());
  for (const char* s : {"started id=job0000", "house/plan.md", "text, 8 bytes", "skill surveyor", "the chat's last messages"})
    TEST_ASSERT_TRUE_MESSAGE(has(a.output, s), (std::string(s) + " | " + a.output).c_str());
  for (const char* s : {"read it", "the plan", "Measure twice.", "user: hello"}) TEST_ASSERT_TRUE_MESSAGE(has(r.sent(0), s), s);
  r.context.clear();
  const orch::ToolResult b = r.start("bare", "count to three", {});
  TEST_ASSERT_TRUE(b.success);
  for (const char* s : {"plan.md", "skill", "messages"}) TEST_ASSERT_FALSE_MESSAGE(has(b.output, s), b.output.c_str());
  const orch::ToolResult c = r.start("lost", "read it", {}, "sailor");   // no skill is saved under that name
  TEST_ASSERT_TRUE_MESSAGE(c.success && has(c.output, "no saved skill sailor"), c.output.c_str());
  TEST_ASSERT_FALSE(has(r.start("web", "look it up", {}, "web_search").output, "skill"));   // a provider's own tool
  // A start nobody is writing gives no files (ruling 76): it runs, and says so.
  r.jobs->cancel("job0000");
  r.jobs->setSpawnOrigin(agent::JobEngine::SpawnOrigin{true, false, false, r.jobs->beginRun()});
  r.context = "[CONTEXT]\nuser: hello\n";
  const orch::ToolResult d = r.start("night", "read it", {"house/plan.md"});
  TEST_ASSERT_TRUE_MESSAGE(d.success && has(d.output, plain::texts::tool_results::kAgentNoFiles), d.output.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(d.output, "plan.md") || has(d.output, "messages"), d.output.c_str());
}

static void test_more_files_than_a_start_takes_and_names_that_are_no_path() {
  Rig r;
  std::vector<std::string> names;
  for (int i = 0; i < 40; ++i) r.card["house/f" + std::to_string(i) + ".md"] = "text", names.push_back("house/f" + std::to_string(i) + ".md");
  const orch::ToolResult many = r.start("look", "read them", names);
  nothingStarted(r, many, "40 files");
  TEST_ASSERT_TRUE_MESSAGE(has(many.error, "40 files") && has(many.error, std::to_string(plain::kAgentMaxFiles)), many.error.c_str());
  for (const char* n : {"plan.md", "../secret.md", "/house/f1.md", "house/", "a/b/c.md"}) {
    const orch::ToolResult a = r.start("look", "read it", {n});
    nothingStarted(r, a, n);
    TEST_ASSERT_TRUE_MESSAGE(has(a.error, n) && has(a.error, "no such file"), a.error.c_str());
  }
}

// Red before: 4,095 bytes of the task and 4,096 of the skill, and no word of it.
static void test_the_task_and_the_skill_go_whole_or_not_at_all() {
  Rig r;
  const std::string task = "Begin. " + std::string(32000, 't') + " TASK-END", skill = "Rules. " + std::string(8000, 's') + " SKILL-END";
  r.skills["surveyor"] = skill;
  r.card["house/plan.md"] = "PLAN " + std::string(12000, 'p') + " PLAN-END";
  const orch::ToolResult a = r.start("look", task, {"house/plan.md"}, "surveyor");
  TEST_ASSERT_TRUE_MESSAGE(a.success, a.error.c_str());
  TEST_ASSERT_TRUE(has(r.sent(0), task));
  TEST_ASSERT_TRUE(has(r.sent(0), skill));
  TEST_ASSERT_TRUE(has(r.sent(0), r.card["house/plan.md"]));
  Rig over;
  const orch::ToolResult b = over.start("look", std::string(40000, 't'), {});
  nothingStarted(over, b, "a task of 40,000 bytes");
  TEST_ASSERT_TRUE_MESSAGE(has(b.error, "40000 bytes") && has(b.error, "32768"), b.error.c_str());
}

// A file that left while the start waited for a free place ends that start unpaid; the person is told, as of any refused start.
static void test_a_file_that_left_while_the_start_waited_ends_it_unpaid() {
  Rig r;
  r.card["house/plan.md"] = "the plan";
  for (const char* n : {"a", "b", "c", "d"}) TEST_ASSERT_TRUE(r.start(n, "look", {}).success);
  const orch::ToolResult q = r.start("e", "read the plan", {"house/plan.md"});
  TEST_ASSERT_TRUE_MESSAGE(q.success && has(q.output, plain::texts::tool_results::kAgentQueued), q.output.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(q.output, "house/plan.md"), q.output.c_str());
  r.card.erase("house/plan.md");
  TEST_ASSERT_TRUE(r.jobs->cancel("job0000"));
  r.pumps(4);
  TEST_ASSERT_EQUAL(0, r.jobs->pendingCount());
  TEST_ASSERT_EQUAL(4, (int)r.adapter.dispatched.size());   // the four before it, nothing paid for 'e'
  bool told = false;
  for (const std::string& t : r.delivered) told = told || (has(t, "house/plan.md") && has(t, "no such file"));
  TEST_ASSERT_TRUE(told);
  TEST_ASSERT_TRUE(has(r.jobs->takeSpawnNotes(kChat), "house/plan.md"));
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_file_that_cannot_go_starts_nothing_and_the_answer_says_which_and_why);
  RUN_TEST(test_the_answer_to_a_start_says_what_the_helper_got);
  RUN_TEST(test_more_files_than_a_start_takes_and_names_that_are_no_path);
  RUN_TEST(test_the_task_and_the_skill_go_whole_or_not_at_all);
  RUN_TEST(test_a_file_that_left_while_the_start_waited_ends_it_unpaid);
  return UNITY_END();
}
