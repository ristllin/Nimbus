// Lane E2-FIX650, item 116: the notice that a provider reached its monthly limit says whether another one still answers. The PRODUCT's
// limits store and status module (src/agent/spend_ceiling_store.cpp, degraded_device.cpp), compiled whole on the host over the real
// provider park, against what the owner's next message meets: the head he picked, else a stand-in of his rules and order
// (chat_binding.h fallbackPicks, head_gate.h headHeld), and none while the limit for everything or today's is reached.
#define NIMBUS_ENGINE 2
#include <unity.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>   // getpid: one test directory per run

#include "../../src/agent/spend_ceiling_store.cpp"
#include "../../src/agent/degraded_device.cpp"
#include "nimbus/orch/connectors_wire.h"   // resolveHeadHost: store.cpp's head

// ---- the device's other modules, as these two call them ------------------------------------------------------------

namespace fakes {
std::set<std::string> keyed, overBudget;
std::string picked, order, rules;   // the head he picked, his order of providers, his own fall-back rules
std::vector<nimbus::orch::CapRule> caps;
bool ledgerAsked = false;
std::string head() {
  return nimbus::orch::resolveHeadHost(picked, order, [](const std::string& h) { return keyed.count(h) > 0; },
                                       keyed.count("cumulo") ? "cumulo" : keyed.count("zai") ? "zai" : "");
}
}  // namespace fakes

namespace agent {
namespace store {
bool providerHasKey(const String& p) { return fakes::keyed.count(p.c_str()) > 0; }
bool overBudgetNow(const String& p, bool& over, bool wait) {
  TEST_ASSERT_TRUE(wait);   // on the turn's task: the answer decides which service takes over
  over = fakes::overBudget.count(p.c_str()) > 0;
  return fakes::ledgerAsked = true;
}
String providerPriority() { return String(fakes::order.c_str()); }
String fallbackRulesJson() { return String(fakes::rules.c_str()); }
String resolvedOrchHost() { return String(fakes::head().c_str()); }
String orchModel(const String&) { return String("a-model"); }
String customBase() { return String(); }
String customKey() { return String(); }
String telegramToken() { return String("token"); }
uint64_t priceSpendMicro(const nimbus::orch::TurnSpend&) { return 0; }
size_t priceSpendParts(const nimbus::orch::TurnSpend&, agent::spend::Part*, size_t) { return 0; }
void recordSideSpend(const nimbus::orch::TurnSpend&, const char*) {}
void recordProviderCall(const String&) {}
void providerCapRules(std::vector<nimbus::orch::CapRule>& out) { out = fakes::caps; }
void providerPeriodSeeds(std::vector<std::pair<std::string, uint64_t>>&) {}
uint64_t todayMicro() { return 0; }
bool usageHasHistory() { return false; }
uint64_t monthToDateMicro() { return 0; }
void writeTurnFigures() {}
}  // namespace store
String storedKeyOf(const std::string& slug) { return String(("the key of " + slug).c_str()); }
namespace memory {
bool embedHealth(EmbedHealth&) { return false; }
bool flashFull() { return false; }
bool clockSynced() { return true; }
}  // namespace memory
namespace files {
bool storeFullActive() { return false; }
}  // namespace files
namespace telegram {
Health health() { return Health(); }
}  // namespace telegram
bool flashMounted() { return true; }
bool writeFileAtomic(const char* path, const std::string& blob, const char*, bool) {
  std::ofstream out(LittleFS.at(path), std::ios::binary | std::ios::trunc);
  out << blob;
  return true;
}
bool writeFileAtomic(const char*, const char*, size_t, const char*, bool) { return false; }
bool overwriteFileWhole(const char* path, const std::string& blob, const char* tag, bool log) {
  return writeFileAtomic(path, blob, tag, log);
}
// ... and its reader (fs_atomic.cpp): the file whole, or false and `out` as it was.
bool readSmallFile(fs::FS& fs, const char* path, std::string& out, size_t max) {
  if (!fs.exists(path)) return false;
  File f = fs.open(path, "r");
  if (!f || f.size() > max) return false;
  const String s = f.readString();
  out.assign(s.c_str(), s.length());
  return true;
}
bool readSmallFile(const char* path, std::string& out, size_t max) { return readSmallFile(LittleFS, path, out, max); }
std::string readSmallFile(const char* path) {
  std::string out;
  readSmallFile(path, out, SIZE_MAX);
  return out;
}
}  // namespace agent
namespace nimbus {
namespace sys {
bool notePersist(bool ok, const char*) { return ok; }
}  // namespace sys
namespace errlog {
void append(const std::string&, const char*) {}
}  // namespace errlog
}  // namespace nimbus

namespace {

using namespace agent::spend;
using namespace nimbus::orch;

constexpr uint64_t kUsd = 1000000;
constexpr const char* kSlugs[] = {"anthropic", "openai", "mistral", "zai", "custom", "cumulo", "tavily"};

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
std::string next(bool& freeze) {
  std::string text;
  const Owed o = nextNotice(NoticeChannel::Telegram, text);
  freeze = o.provider.kind == ProviderCaps::Owed::Freeze;
  if (!o.any()) return std::string();
  delivered(NoticeChannel::Telegram, o);
  return text;
}
void parkForCredit(const char* p, const std::string& key, ParkKind kind, int status, uint32_t agoMs) {
  providerPark().park(p, PaidSeam::Chat, parkKeyFingerprint(key), kind, status, (uint32_t)millis() - agoMs);
}

struct NoticeCase {
  const char* what;
  const char* limited;             // the provider whose monthly limit of 5 USD is reached now
  std::set<std::string> keyed;
  const char* picked;              // the head he picked
  const char* says;                // what the notice says of the others
  std::function<void()> before;    // what else holds
};

}  // namespace

void setUp() {
  static int n = 0;
  LittleFS.root = (std::filesystem::temp_directory_path() / ("nimbus_limit_notice_" + std::to_string((long)getpid()) + "_" + std::to_string(++n))).string();
  std::filesystem::create_directories(LittleFS.root + "/data");
  fakes::keyed.clear();
  fakes::overBudget.clear();
  fakes::caps.clear();
  fakes::rules.clear();
  fakes::order = "openai,anthropic,mistral";   // as shipped
  for (const char* s : kSlugs) {
    providerPark().resume(s, 255);
    providerPark().noteSuccess(s, PaidSeam::Chat);
  }
  providerPark().resume("*", 255);
  testSetClock(1797854400);   // 2026-12-21 12:00 UTC
  testRestart();
}
void tearDown() {
  std::error_code ec;
  std::filesystem::remove_all(LittleFS.root, ec);
}

static void test_fix650_116_the_notice_says_what_the_next_message_meets() {
  constexpr const char* kOthers = "The other AI services keep working.";
  constexpr const char* kNone = "No other provider can answer right now.";
  static constexpr char kToCumulo[] = R"({"version":1,"rules":[{"id":"mine","enabled":true,"match":{},"to":[{"provider":"cumulo"}]}]})";
  const NoticeCase cases[] = {
      {"another provider with a key, nothing against it", "anthropic", {"anthropic", "openai"}, "anthropic", kOthers, nullptr},
      {"today's limit is reached too", "anthropic", {"anthropic", "openai"}, "anthropic", kNone, [] { setDayCapMicro(5 * kUsd); }},
      {"the limit for everything is reached too", "anthropic", {"anthropic", "openai"}, "anthropic", kNone, [] { setLimitMicro(5 * kUsd); }},
      {"the other key is of a provider outside his order", "anthropic", {"anthropic", "cumulo"}, "anthropic", kNone, nullptr},
      {"... which his own rules name: at a limit the next message goes by his order alone", "anthropic", {"anthropic", "cumulo"}, "anthropic",
       kNone, [] { fakes::rules = kToCumulo; }},
      {"his head has no credit, and there his rules name Cumulo", "openai", {"openai", "anthropic", "cumulo"}, "anthropic", kOthers,
       [] { fakes::rules = kToCumulo; parkForCredit("anthropic", "the key of anthropic", ParkKind::Billing, 402, 0); }},
      {"he picked Cumulo, and OpenAI, his voice, is at its limit", "openai", {"openai", "cumulo"}, "cumulo", kOthers, nullptr},
      {"he picked Z.ai, the same", "openai", {"openai", "zai"}, "zai", kOthers, nullptr},
      {"the other one is over his token budget", "anthropic", {"anthropic", "openai"}, "anthropic", kNone, [] { fakes::overBudget = {"openai"}; }},
      {"the other one has no credit", "anthropic", {"anthropic", "openai"}, "anthropic", kNone,
       [] { parkForCredit("openai", "the key of openai", ParkKind::Billing, 402, 0); }},
      {"... since long, so the next message asks it again", "anthropic", {"anthropic", "openai"}, "anthropic", kOthers,
       [] { parkForCredit("openai", "the key of openai", ParkKind::Billing, 402, 40u * 60u * 1000u); }},
      {"the other one's key was refused, and he saved a new one", "anthropic", {"anthropic", "openai"}, "anthropic", kOthers,
       [] { parkForCredit("openai", "an older key", ParkKind::Auth, 401, 0); }},
      {"no other key at all", "anthropic", {"anthropic"}, "anthropic", kNone, nullptr},
  };
  std::string red;
  for (const NoticeCase& s : cases) {
    fakes::keyed = s.keyed;
    fakes::picked = s.picked;
    CapRule c;
    c.provider = s.limited;
    c.capMicro = 5 * kUsd;
    fakes::caps = {c};
    capsChanged();
    if (s.before) s.before();
    bool freeze = false;
    while (!next(freeze).empty()) {}   // the news of the limits he set
    const Part p{s.limited, 6 * kUsd};
    commit(&p, 1, false);
    std::string text;
    for (freeze = false; !freeze;) {
      text = next(freeze);
      TEST_ASSERT_FALSE_MESSAGE(text.empty(), s.what);
    }
    if (!has(text, s.says) || has(text, s.says == kOthers ? kNone : kOthers)) red += std::string("\n  ") + s.what + ": " + text;
    tearDown();
    setUp();
  }
  TEST_ASSERT_EQUAL_STRING("", red.c_str());
}

// The status card is read on the main loop: it never waits for the ledger, so it leaves the token budgets out as before.
static void test_fix650_116_the_card_never_asks_the_ledger() {
  fakes::keyed = {"anthropic", "openai"};
  fakes::picked = "anthropic";
  agent::degraded::begin();
  parkForCredit("anthropic", "the key of anthropic", ParkKind::Billing, 402, 0);
  fakes::ledgerAsked = false;
  (void)agent::degraded::tick(60000, true, true);
  TEST_ASSERT_FALSE(fakes::ledgerAsked);
}

int main(int, char**) {
  install();
  UNITY_BEGIN();
  RUN_TEST(test_fix650_116_the_notice_says_what_the_next_message_meets);
  RUN_TEST(test_fix650_116_the_card_never_asks_the_ledger);
  return UNITY_END();
}
