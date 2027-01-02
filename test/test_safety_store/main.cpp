// Lane E2-FIX650 (115): what the loaded safety log keeps. The PRODUCT file (src/agent/safety_activity_store.cpp), compiled
// whole over a test directory (test/support/device_fakes). A host has one memory, a board has two: there a block of
// 128 B or less goes into the small internal one (nimbus/heap_watch.h kSmallAllocInternalLimit) unless a PsramFirstScope is
// open. So every block made here remembers whether it was small and made outside a scope, and what is still held after a
// call is what a board keeps in internal memory for good.
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <new>
#include <sstream>
#include <string>

#include <unistd.h>   // getpid: one test directory per run

#include <Arduino.h>

// The report's worker runs at once, on the caller: it ends by leaving its function.
struct WorkerEnds {};
#define pdPASS 1
static int xTaskCreate(void (*fn)(void*), const char*, uint32_t, void* arg, int, void*) {
  try { fn(arg); } catch (const WorkerEnds&) {}
  return pdPASS;
}

#include "../../src/agent/fs_atomic.cpp"   // readSmallFile
#include "../../src/agent/safety_activity_store.cpp"

#include "nimbus/harness/turn_memory.h"
#include "nimbus/heap_watch.h"

// ---- the blocks a board would keep in internal memory --------------------------------------------------------------

namespace kept {
constexpr size_t kHead = 16;
struct Head { size_t size; size_t internal; };
bool counting = false;
size_t blocks = 0, bytes = 0;
void* take(size_t n) {
  Head* h = (Head*)std::malloc(kHead + n);
  if (!h) throw std::bad_alloc();
  h->size = n;
  h->internal = counting && n <= nimbus::heapwatch::kSmallAllocInternalLimit && agent::PsramFirstScope::depth() == 0;
  blocks += h->internal;
  bytes += h->internal * n;
  return (char*)h + kHead;
}
void give(void* p) {
  if (!p) return;
  Head* h = (Head*)((char*)p - kHead);
  blocks -= h->internal;
  bytes -= h->internal * h->size;
  std::free(h);
}
}  // namespace kept
void* operator new(size_t n) { return kept::take(n); }
void* operator new[](size_t n) { return kept::take(n); }
void operator delete(void* p) noexcept { kept::give(p); }
void operator delete[](void* p) noexcept { kept::give(p); }
void operator delete(void* p, size_t) noexcept { kept::give(p); }
void operator delete[](void* p, size_t) noexcept { kept::give(p); }

// ---- the device's other modules, as the store calls them -----------------------------------------------------------

namespace fakes {
bool key = true;
int posts = 0;
struct Wire : agent::HttpTransport {
  bool exec(const agent::HttpRequest&, agent::HttpResponse& out, std::string&) override {
    ++posts;
    out.status = 202;
    return true;
  }
} wire;
}  // namespace fakes

namespace agent {
HttpTransport& deviceTransport() { return fakes::wire; }
namespace memory {
void lock() {}
void unlock() {}
bool erasing() { return false; }
}  // namespace memory
namespace store {
String cloudDeviceId() { return String("device-1"); }
String cumuloBase() { return String("https://router.example.test"); }
String cumuloKey() { return String("k"); }
bool hasCumuloKey() { return fakes::key; }
}  // namespace store
}  // namespace agent
namespace nimbus::heapwatch {
void enter(Tag) {}
void leave(Tag) {}
SpawnVerdict spawnGate(uint32_t, const char*) { return SpawnVerdict::Ok; }
}  // namespace nimbus::heapwatch
namespace nimbus::errlog {
void append(const std::string&, const char*) {}
::fs::FS& activeFs() { return LittleFS; }
bool onSdTier() { return true; }
}  // namespace nimbus::errlog
namespace nimbus::sysreap {
[[noreturn]] void endThisTask() { throw WorkerEnds{}; }
}  // namespace nimbus::sysreap

// ---- helpers -------------------------------------------------------------------------------------------------------

namespace {

namespace safety = agent::safety;
using nimbus::orch::AllowRule;
using nimbus::orch::SafetyEntry;

std::string ofLength(const std::string& start, size_t n) {
  std::string s = start;
  while (s.size() < n) s += (char)('a' + s.size() % 26);
  return s;
}

// Entry `i` as the new engine's rail writes it (orchestrator_plain.cpp noteRail), or with every text as long as a small
// block can hold: the log that costs the most.
SafetyEntry entry(int i, bool longest) {
  char id[16];
  std::snprintf(id, sizeof id, "s%08x", i + 1);
  SafetyEntry e;
  e.id = id;
  e.tsEpoch = 1766000000u + (uint32_t)i * 600;
  e.verdict = i % 2 ? SafetyVerdict::Suspected : SafetyVerdict::Blocked;
  const std::string n = std::to_string(i);
  e.channel = i % 3 ? "telegram" : "web";
  e.rule = longest ? ofLength("rule " + n, 127) : "outside-content-rail";
  e.sender = longest ? ofLength("sender " + n, 127) : "1000000001";
  e.source = longest ? ofLength("source " + n, 127)
                     : "Blocked by the safety check: the assistant wanted to change a note after reading a web page or forwarded message";
  e.excerpt = longest ? ofLength("excerpt " + n, 127) : ofLength("Change a note: {\"op\":\"set\",\"n\":" + n, i % 4 ? 90 : 300);
  e.status = i % 5 == 4 ? SafetyStatus::Dismissed : SafetyStatus::Active;
  return e;
}

void put(const char* path, const std::string& body) {
  std::filesystem::create_directories(LittleFS.at("/log"));
  std::ofstream(LittleFS.at(path), std::ios::binary | std::ios::trunc) << body;
}

// The store as after a restart, over a card with `n` entries and `rules` allow rules.
void restart(int n, int rules = 0, bool longest = false) {
  kept::counting = false;
  safety::g_loaded = false;
  safety::g_log = nimbus::orch::SafetyActivityLog();
  safety::g_allow = nimbus::orch::SafetyAllowlist();
  safety::g_reportHaveLast = false;
  safety::g_reportLastMsg = std::string();
  std::string log, allow;
  for (int i = n; i-- > 0;) log += nimbus::orch::encodeSafetyLine(entry(i, longest)) + "\n";
  for (int i = 0; i < rules; ++i) {
    AllowRule r;
    r.id = "a" + std::to_string(i + 1);
    r.scope = i % 2 ? nimbus::orch::AllowScope::Pattern : nimbus::orch::AllowScope::Sender;
    r.value = ofLength("value " + std::to_string(i), 127);
    r.source = "inbound";
    r.tsEpoch = 1766000000u + (uint32_t)i;
    allow += nimbus::orch::encodeAllowLine(r) + "\n";
  }
  put("/log/safety.jsonl", log);
  put("/log/safety_allow.jsonl", allow);
  kept::blocks = kept::bytes = 0;
  kept::counting = true;
}

void keepsNothing(const char* what) {
  const size_t blocks = kept::blocks, bytes = kept::bytes;   // before the line below makes blocks of its own
  const std::string held = std::string(what) + ": keeps " + std::to_string(blocks) + " small blocks, " + std::to_string(bytes) + " B, outside the large memory";
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)blocks, held.c_str());
}

uint64_t hashOf(const std::string& s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
  return h;
}

}  // namespace

void setUp() { fakes::key = true; }
void tearDown() { kept::counting = false; }

// Whatever asks first loads the log, and each of them loads it into the large memory.
static void test_fix650_115_the_loaded_log_keeps_no_internal_memory() {
  std::string msg;
  const struct { const char* what; std::function<void()> call; } k[] = {
      {"the page's list", [] { (void)safety::listJson(true); }},
      {"the console", [] { (void)safety::consoleSummary(); }},
      {"a gate's question", [] { (void)safety::allowed("moderation", "1", "inbound", "x"); }},
      {"the start", [] { safety::begin(); }},
      {"a dismiss", [] { (void)safety::dismiss("s00000001"); }},
      {"an approve", [&] { (void)safety::approve("sffffffff", AllowScope::Sender, msg); }},
      {"a revoke", [] { (void)safety::revokeAllow("a99"); }},
      {"a report", [&] { (void)safety::requestReport("sffffffff", msg); }},
      {"a verdict", [] { (void)safety::record(SafetyVerdict::Blocked, "moderation", "telegram", "1", "inbound", "x"); }},
  };
  for (const auto& c : k) {
    restart(15, 3);
    c.call();
    TEST_ASSERT_TRUE(safety::g_loaded);
    TEST_ASSERT_GREATER_OR_EQUAL(15, safety::g_log.size());
    keepsNothing(c.what);
  }
}

// The largest log and the longest allowed list: 64 entries and 64 rules, every text as long as a small block takes.
static void test_fix650_115_the_largest_log_keeps_none_either() {
  restart(64, 64, /*longest=*/true);
  (void)safety::listJson(true);
  TEST_ASSERT_EQUAL(64, safety::g_log.size());
  TEST_ASSERT_EQUAL(64, safety::g_allow.size());
  keepsNothing("64 entries and 64 rules");
}

// What changes the log or the allowed list after the load goes the same way: a new entry, the same one again, an approval
// (its rule), a dismiss, a revoke, the outcome of a report.
static void test_fix650_115_a_change_keeps_no_internal_memory() {
  restart(3);
  (void)safety::listJson(true);
  std::string msg;
  const std::string sender = ofLength("guest ", 60), text = ofLength("a message a guest sent, ", 100);
  kept::blocks = kept::bytes = 0;   // the test's own two texts are not the log's
  for (int i = 0; i < 80; ++i)   // over the ring's 64: the oldest go
    TEST_ASSERT_TRUE(safety::record(SafetyVerdict::Blocked, "a-rule-with-a-long-name", "telegram", sender, "inbound", text + std::to_string(i)));
  TEST_ASSERT_EQUAL(64, safety::g_log.size());
  keepsNothing("80 verdicts");
  TEST_ASSERT_FALSE(safety::record(SafetyVerdict::Blocked, "a-rule-with-a-long-name", "telegram", sender, "inbound", text + "79"));
  keepsNothing("the same verdict again");
  const std::string newest = safety::g_log.entries().front().id;
  TEST_ASSERT_EQUAL((int)safety::ApproveResult::Ok, (int)safety::approve(newest, AllowScope::Pattern, msg));
  TEST_ASSERT_EQUAL(1, safety::g_allow.size());
  TEST_ASSERT_TRUE(safety::allowed("a-rule-with-a-long-name", sender, "inbound", text + "79"));
  TEST_ASSERT_FALSE(safety::allowed("a-rule-with-a-long-name", sender, "inbound", text + "78"));
  keepsNothing("an approval");
  TEST_ASSERT_TRUE(safety::dismiss(safety::g_log.entries().back().id));
  keepsNothing("a dismiss");
  TEST_ASSERT_EQUAL((int)safety::ReportRequest::Started, (int)safety::requestReport(newest, msg));
  TEST_ASSERT_TRUE(safety::g_reportHaveLast);
  TEST_ASSERT_EQUAL_STRING(newest.c_str(), safety::g_reportLastId.c_str());
  msg = std::string();   // the caller's own copy of the answer
  keepsNothing("a report and its outcome");
  TEST_ASSERT_EQUAL((int)safety::RevokeResult::Ok, (int)safety::revokeAllow(safety::g_allow.rules().front().id));
  TEST_ASSERT_FALSE(safety::allowed("a-rule-with-a-long-name", sender, "inbound", text + "79"));
  keepsNothing("a revoke");
}

// GET /api/safety, byte for byte as v6.4.1 answered it: an empty log, 15 entries, the full one.
static void test_fix650_115_the_list_is_byte_for_byte_as_before() {
  std::string got;
  for (const auto& c : {std::pair<int, int>{0, 0}, {15, 3}, {64, 64}}) {
    restart(c.first, c.second, c.first == 64);
    const std::string body = safety::listJson(c.first != 0);
    got += std::to_string(c.first) + " entries: " + std::to_string(body.size()) + " B, " + std::to_string(hashOf(body)) + "\n";
  }
  TEST_ASSERT_EQUAL_STRING(
      "0 entries: 133 B, 7988270204455389943\n15 entries: 7203 B, 16411468601709346736\n64 entries: 53455 B, 8873422978034203393\n",
      got.c_str());
}

// A call the rails refused (orchestrator_plain.cpp noteRail): Approve says that it would change nothing, stores no rule, and an
// entry of before this lane, its two texts the wrong way round, is answered the same. A rule such an Approve once stored
// stands for nothing: the next refused call is an entry.
static void test_fix650_approving_a_rails_entry_changes_nothing_and_says_so() {
  restart(2, 0);   // entry(): as v6.4.1 stored them
  std::string msg;
  const auto refused = [] {
    const SafetyEntry e = nimbus::orch::railEntry(false, "change a note", "telegram", "1000000001", R"({"op":"set"})");
    return safety::record(e.verdict, e.rule, e.channel, e.sender, e.source, e.excerpt);
  };
  TEST_ASSERT_TRUE(refused());
  TEST_ASSERT_EQUAL(3, safety::g_log.size());
  for (const std::string id : {safety::g_log.entries()[0].id, safety::g_log.entries()[1].id})
    for (const AllowScope scope : {AllowScope::Sender, AllowScope::ContentClass, AllowScope::Pattern}) {
      msg.clear();
      TEST_ASSERT_EQUAL((int)safety::ApproveResult::Rejected, (int)safety::approve(id, scope, msg));
      TEST_ASSERT_EQUAL_STRING(nimbus::orch::kRailApprovalLine, msg.c_str());
    }
  TEST_ASSERT_EQUAL(0, safety::g_allow.size());
  std::string outId;
  TEST_ASSERT_TRUE(safety::g_allow.add(AllowScope::Sender, "1000000001", entry(0, false).source, 1, outId));   // of such an Approve
  TEST_ASSERT_TRUE(safety::dismiss(safety::g_log.entries()[0].id));   // else the same call again is the same entry
  TEST_ASSERT_TRUE(refused());
  TEST_ASSERT_EQUAL(4, safety::g_log.size());
}

int main() {
  LittleFS.root = std::filesystem::temp_directory_path().string() + "/nimbus-safety-" + std::to_string(::getpid());
  UNITY_BEGIN();
  RUN_TEST(test_fix650_115_the_loaded_log_keeps_no_internal_memory);
  RUN_TEST(test_fix650_115_the_largest_log_keeps_none_either);
  RUN_TEST(test_fix650_115_a_change_keeps_no_internal_memory);
  RUN_TEST(test_fix650_115_the_list_is_byte_for_byte_as_before);
  RUN_TEST(test_fix650_approving_a_rails_entry_changes_nothing_and_says_so);
  std::error_code ec;
  std::filesystem::remove_all(LittleFS.root, ec);
  return UNITY_END();
}
