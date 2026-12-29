// Lane E2-LAT2: what a turn writes to the device's own flash, and when. The PRODUCT files (src/agent/store.cpp,
// spend_ceiling_store.cpp, truth_device.cpp, fs_atomic.cpp, fs_inplace.cpp), compiled whole on the host over a test directory
// (test/support/device_fakes), and one scripted turn driven through them as src/agent/orchestrator_plain.cpp turnFor
// drives them: the figures of a turn wait for its end, every limit reads RAM meanwhile, and each file is written once.
// The counts below are a budget: a change that makes a turn write more fails here.
#include <unity.h>

#include <ArduinoJson.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>   // getpid: one test directory per run

#include "../../src/agent/fs_atomic.cpp"

// fs_inplace.cpp's open, counted with the other changes ("i <path>": overwritten in place), and held to what makes the
// one commit safe on littlefs: neither O_TRUNC nor O_CREAT, which store an empty file at the open. Its write, sync and
// close as esp_littlefs answers them on a flash that takes nothing more: a write may fail, and then a sync would store
// the file as it is now (cut) while the close drops it; a close that still has content to store fails, and then keeps
// the descriptor.
namespace agent {
std::string inPlaceRoot() { return LittleFS.root; }
}  // namespace agent
int countedOpen(const char* path, int flags) {
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, flags & (O_TRUNC | O_CREAT), "the open stores an empty file");
  const int fd = ::open(path, flags);
  if (fd >= 0) LittleFS.changes.push_back("i " + std::string(path).substr(LittleFS.root.size()));
  return fd;
}
enum class Refuses { Nothing, Write, Sync };
static Refuses g_flash = Refuses::Nothing;
static bool g_unsynced = false;       // the open file has content no sync tried to store
static int g_keptDescriptors = 0, g_cutFilesStored = 0;
ssize_t fakeWrite(int fd, const void* data, size_t n) {
  g_unsynced = g_flash != Refuses::Write;   // a failed write marks the handle: the close drops it
  return g_flash == Refuses::Write ? -1 : ::write(fd, data, n);
}
int fakeSync(int) {
  g_cutFilesStored += g_flash == Refuses::Write;
  g_unsynced = false;
  return g_flash == Refuses::Sync ? -1 : 0;
}
int fakeClose(int fd) {
  (void)::close(fd);
  const bool fails = g_flash == Refuses::Sync && g_unsynced;
  g_keptDescriptors += fails;
  g_unsynced = false;
  return fails ? -1 : 0;
}
#define open countedOpen
#define write fakeWrite
#define fsync fakeSync
#define close fakeClose
#include "../../src/agent/fs_inplace.cpp"
#undef open
#undef write
#undef fsync
#undef close
#include "../../src/agent/spend_ceiling_store.cpp"
// store.cpp's days are the test's (the history's two files turn over at midnight).
static int64_t g_clockShift = 0;
static time_t shiftedTime(time_t*) { return ::time(nullptr) + (time_t)g_clockShift; }
#define time(x) shiftedTime(x)
#include "../../src/agent/store.cpp"
#undef time
#include "../../src/agent/truth_device.cpp"
#include "nimbus/orch/model_price_defaults.h"

// ---- the device's other modules, as these files call them -------------------------------------------------------

namespace fakes {
int requests = 0;
std::string body;
struct Wire : agent::HttpTransport {
  bool exec(const agent::HttpRequest&, agent::HttpResponse& out, std::string&) override {
    ++requests;
    out.status = 200;
    out.body = body;
    return true;
  }
} wire;
}  // namespace fakes

namespace solide {
const Board& board() {
  static const Board b{};
  return b;
}
namespace memory {
bool ok() { return true; }
bool has(const char* k) { return devfake::nvs().kv.count(k) != 0; }
int32_t getInt(const char* k, int32_t def) { return has(k) ? devfake::nvs().kv[k].i : def; }
bool getBool(const char* k, bool def) { return getInt(k, def ? 1 : 0) != 0; }
bool setInt(const char* k, int32_t v) { return devfake::nvs().putInt(k, v); }
bool setBool(const char* k, bool v) { return setInt(k, v ? 1 : 0); }
bool setString(const char* k, const String& v) { return devfake::nvs().putStr(k, v.std()); }
bool eraseKey(const char* k) { return devfake::nvs().kv.erase(k) != 0; }
}  // namespace memory
}  // namespace solide

namespace agent {
HttpTransport& deviceTransport() { return fakes::wire; }
namespace gate {
bool ownerReachable() { return false; }
void sendOwnerNotice(const char*, const String&) {}
}  // namespace gate
namespace degraded {
bool othersAnswer(const std::string&) { return true; }
}  // namespace degraded
namespace loops {
int count() { return 0; }
String loopsJson() { return String("[]"); }
}  // namespace loops
namespace memory {
bool g_erasing = false;
bool erasing() { return g_erasing; }
LoopLock::LoopLock(uint32_t) { held_ = true; }
LoopLock::~LoopLock() {}
}  // namespace memory
}  // namespace agent

namespace nimbus::sys {
String nvsReadStr(const char* key, const char* def) {
  return solide::memory::has(key) ? String(devfake::nvs().kv[key].s) : String(def);
}
bool notePersist(bool ok, const char*) { return ok; }
bool noteFilePersist(bool ok, const char*) { return ok; }
bool nvsAdmit(const char*, const char*, nimbus::store::NvsValKind, size_t, bool) { return true; }
bool nvsUsage(nimbus::store::NvsUsage&) { return false; }
void setNvsStarved(bool) {}
void noteNvsEvicted(uint32_t) {}
void raiseStorageNotice() {}
bool g_wiped = false;
bool heldStoreSkipped() { return g_wiped; }
size_t nvsAvailableEntries() { return 400; }
bool takeNvsEvictRequest() { return false; }
}  // namespace nimbus::sys
namespace nimbus::errlog {
void append(const std::string&, const char*) {}
}  // namespace nimbus::errlog
namespace otaupd {
bool imageValidAtBoot() { return true; }
}  // namespace otaupd

// ---- helpers -----------------------------------------------------------------------------------------------------

namespace {

using agent::store::TurnFigures;
using nimbus::orch::SpendHold;
using nimbus::orch::TokenUsage;
using nimbus::orch::TurnSpend;

constexpr const char* kLedger = "/data/usage_ledger.txt";
constexpr const char* kModels = "/data/usage_models.txt";
constexpr const char* kHist = "/data/usage_hist.txt";
constexpr const char* kToday = "/data/usage_today.txt";
constexpr const char* kCeiling = "/data/spend_ceiling.txt";
constexpr const char* kTruth = "/data/truth_state.json";

const char kCheckAnswer[] =
    R"({"model":"claude-haiku-5-5","content":[{"type":"text","text":"{\"claims_unbacked_action\": false}"}],"usage":{)"
    R"("input_tokens":498,"output_tokens":12}})";

TurnSpend sonnet(uint32_t in, uint32_t out) {
  TokenUsage u;
  u.promptTokens = in;
  u.completionTokens = out;
  u.responses = 1;
  TurnSpend s;
  s.add("anthropic", "claude-sonnet-5-5", u);
  return s;
}

std::string fileText(const char* path) {
  std::ifstream in(LittleFS.at(path), std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string sourceOf(const char* path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// How often each file was changed since `from` in the record (a write to a .tmp and its rename are one change of the
// target; an overwrite in place is one).
std::map<std::string, int> changedSince(size_t from) {
  std::map<std::string, int> n;
  for (size_t i = from; i < LittleFS.changes.size(); ++i) {
    const std::string& c = LittleFS.changes[i];
    const bool tmp = c.size() > 4 && c.compare(c.size() - 4, 4, ".tmp") == 0;
    if (!tmp) ++n[c.substr(2)];
  }
  return n;
}
int filesChanged(size_t from) {
  int n = 0;
  for (const auto& e : changedSince(from)) n += e.second;
  return n;
}

// The reply check's own request, as the turn sends it.
void replyCheck() {
  namespace truth = nimbus::orch::truth;
  truth::ProbeRequest r;
  TEST_ASSERT_TRUE(truth::buildRequest("anthropic", "ok 5", r));
  TEST_ASSERT_EQUAL((int)truth::Verdict::No, (int)agent::truthdev::plainProbe("anthropic")(r).verdict);
}

// A round of the running turn, billed (the engine's pendingSpend hook, orchestrator_plain.cpp).
void round(const TurnSpend& s) { agent::spend::addPending("anthropic", agent::store::priceSpendMicro(s)); }

// The month's count the limits file holds, as the next start reads it.
uint64_t fileMonthMicro() {
  nimbus::orch::SpendFileState f;
  TEST_ASSERT_TRUE(nimbus::orch::readSpendFileText(fileText(kCeiling), f.c, f.d, f.p, f.m));
  return f.c.spentMicro;
}
uint64_t fileProviderMicro(const char* provider) {
  nimbus::orch::SpendFileState f;
  TEST_ASSERT_TRUE(nimbus::orch::readSpendFileText(fileText(kCeiling), f.c, f.d, f.p, f.m));
  const int row = f.p.find(provider);
  return row >= 0 ? f.p.rows[row].spentMicro : 0;
}
uint64_t fileLedgerIn() {
  nimbus::orch::UsageLedger l;
  l.deserialize(fileText(kLedger));
  const auto* e = l.find("anthropic");
  return e ? e->totalIn : 0;
}

// A device that ran before: every file is there.
void usedDevice() {
  TEST_ASSERT_TRUE(agent::store::setAnthropicKey("sk-ant-test"));
  agent::store::recordProviderSpend(sonnet(1000, 100), "turn");
  nimbus::orch::truth::State s = *agent::truthdev::plainState();
  s.head("anthropic|claude-sonnet-5-5|e2", nimbus::orch::truth::Truth::Enforce).c.turns += 1;
  agent::truthdev::savePlainState(s);
  for (const char* f : {kLedger, kModels, kToday, kCeiling, kTruth}) TEST_ASSERT_TRUE_MESSAGE(LittleFS.exists(f), f);
}
// Every change since `from` is an overwrite in place: no .tmp, no rename, one commit a file.
void onlyInPlace(size_t from) {
  for (size_t i = from; i < LittleFS.changes.size(); ++i)
    TEST_ASSERT_EQUAL_INT_MESSAGE('i', LittleFS.changes[i][0], LittleFS.changes[i].c_str());
}

}  // namespace

void setUp() {
  fakes::requests = 0;
  fakes::body = kCheckAnswer;
}
void tearDown() {   // a failed assertion leaves its turn open (Unity jumps out)
  while (agent::spend::hold().open()) (void)agent::spend::hold().end();
  agent::spend::hold().written();
}

// ---- a short turn ------------------------------------------------------------------------------------------------

// The budget of a short turn: its round, its reply check and what is filed at its end change each of the five files
// once, and none of them before the turn is over (so never before the reply).
static void test_a_short_turn_writes_each_file_once_after_it() {
  const size_t from = LittleFS.changes.size();
  const uint64_t before = fileLedgerIn();
  {
    const TurnFigures figures;
    round(sonnet(4000, 6));
    replyCheck();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, filesChanged(from), "a file was written before the reply");
    // the reply goes out here; the turn is closed and filed
    agent::store::recordProviderSpend(sonnet(4000, 6), "turn");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, filesChanged(from), "a file was written before the turn was over");
  }
  nimbus::orch::truth::State s = *agent::truthdev::plainState();
  s.head("anthropic|claude-sonnet-5-5|e2", nimbus::orch::truth::Truth::Enforce).c.turns += 2;
  agent::truthdev::savePlainState(s);
  const std::map<std::string, int> n = changedSince(from);
  for (const char* f : {kLedger, kModels, kToday, kCeiling, kTruth}) {
    TEST_ASSERT_TRUE_MESSAGE(n.count(f), f);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, n.at(f), f);
  }
  onlyInPlace(from);
  TEST_ASSERT_EQUAL_size_t(5, n.size());
  TEST_ASSERT_EQUAL_INT(1, fakes::requests);
  // Both amounts are in the files: the turn's and the check's.
  TEST_ASSERT_EQUAL_UINT64(before + 4000 + 498, fileLedgerIn());
  TEST_ASSERT_TRUE(fileText(kModels).find("claude-haiku-5-5") != std::string::npos);
}

// The limits count a paid call the moment it is billed, whatever the files say: a check that reaches the daily cap
// stops the next paid call of the same turn.
static void test_the_limits_count_before_the_files() {
  agent::spend::install();
  const uint64_t day = agent::spend::testDaySpent();
  const std::string file = fileText(kCeiling);
  {
    const TurnFigures figures;
    TurnSpend one;
    TokenUsage u;
    u.promptTokens = 498;
    u.completionTokens = 12;
    u.responses = 1;
    one.add("anthropic", "claude-haiku-5-5", u);
    TEST_ASSERT_TRUE(agent::spend::setDayCapMicro(day + agent::store::priceSpendMicro(one)));
    const std::string withCap = fileText(kCeiling);
    TEST_ASSERT_FALSE(agent::spend::frozen());
    replyCheck();
    TEST_ASSERT_TRUE_MESSAGE(agent::spend::frozen(), "the cap waits for the file");
    TEST_ASSERT_FALSE(agent::truthdev::probeMaySend());
    TEST_ASSERT_EQUAL_STRING(withCap.c_str(), fileText(kCeiling).c_str());
  }
  TEST_ASSERT_TRUE(agent::spend::setDayCapMicro(0));
  TEST_ASSERT_FALSE(agent::spend::frozen());
}

// ---- a long turn -------------------------------------------------------------------------------------------------

// A turn of 40 paid rounds, cut after any of them: what the limits file counts is never more than kMaxUnsavedMicro
// (0.05 USD) plus the round in hand below what was billed, in the month and under the provider, and never above it.
// The turn's end files it once: the exact sum, no round twice. A side call (a photo described, a sub-agent) of the
// same turn is held to the same rule.
static void test_a_long_turn_never_runs_up_an_unwritten_bill() {
  for (const uint32_t in : {2000u, 6000u, 30000u}) {
    const uint64_t start = fileMonthMicro(), startProv = fileProviderMicro("anthropic");
    const uint64_t one = agent::store::priceSpendMicro(sonnet(in, 50));
    uint64_t billed = 0;
    TurnSpend all;
    {
      const TurnFigures figures;
      const size_t from = LittleFS.changes.size();
      for (int i = 0; i < 40; ++i) {
        const TurnSpend s = sonnet(in, 50);
        round(s);
        TokenUsage u;
        u.promptTokens = in;
        u.completionTokens = 50;
        u.responses = 1;
        all.add("anthropic", "claude-sonnet-5-5", u);
        billed += one;
        if (i % 8 == 7) {
          agent::store::recordSideSpend(s, "photo");
          billed += one;
        }
        const uint64_t inFile = fileMonthMicro() - start;
        TEST_ASSERT_TRUE_MESSAGE(inFile <= billed, "the file counts more than was billed");
        TEST_ASSERT_TRUE_MESSAGE(billed - inFile <= SpendHold::kMaxUnsavedMicro, "an unwritten bill over 0.05 USD");
        TEST_ASSERT_EQUAL_UINT64(inFile, fileProviderMicro("anthropic") - startProv);
      }
      // No more writes than the rule asks for: one of the limits file per 0.05 USD.
      const std::map<std::string, int> n = changedSince(from);
      const int writes = n.count(kCeiling) ? n.at(kCeiling) : 0;
      TEST_ASSERT_TRUE_MESSAGE((uint64_t)writes <= billed / SpendHold::kMaxUnsavedMicro, "written more often than owed");
      agent::store::recordProviderSpend(all, "turn");
    }
    const uint64_t sides = 5 * one;
    TEST_ASSERT_EQUAL_UINT64(agent::store::priceSpendMicro(all) + sides, fileMonthMicro() - start);
    TEST_ASSERT_EQUAL_UINT64(fileMonthMicro() - start, fileProviderMicro("anthropic") - startProv);
  }
}

// A device cut in the middle of such a turn, started again: the count goes on from the file, the ledger's own
// estimate below it, so the cap still stops it.
static void test_a_cut_long_turn_counts_after_the_restart() {
  const uint64_t start = fileMonthMicro();
  const uint64_t one = agent::store::priceSpendMicro(sonnet(30000, 50));
  agent::spend::hold().begin();   // a turn that never ends: the power goes
  uint64_t billed = 0;
  while (billed < 1000000) {      // a dollar
    round(sonnet(30000, 50));
    billed += one;
  }
  agent::spend::testRestart();
  (void)agent::spend::hold().end();
  agent::spend::hold().written();
  TEST_ASSERT_TRUE(agent::spend::limitMicro() > 0);   // loads the file
  TEST_ASSERT_TRUE(agent::spend::testDaySpent() >= billed - SpendHold::kMaxUnsavedMicro);
  TEST_ASSERT_TRUE(fileMonthMicro() - start >= billed - SpendHold::kMaxUnsavedMicro);
}

// ---- outside a turn, turns in turns, writes that fail ---------------------------------------------------------------

// With no turn running nothing waits: a sub-agent's result, a search from the web page, a compaction between turns.
static void test_outside_a_turn_every_record_is_written_at_once() {
  size_t from = LittleFS.changes.size();
  agent::store::recordSideSpend(sonnet(1000, 10), "spawn:anthropic");
  std::map<std::string, int> n = changedSince(from);
  for (const char* f : {kLedger, kModels, kToday, kCeiling}) TEST_ASSERT_EQUAL_INT_MESSAGE(1, n[f], f);
  from = LittleFS.changes.size();
  agent::store::recordProviderCall("tavily");
  n = changedSince(from);
  TEST_ASSERT_EQUAL_INT(1, n[kLedger]);
  TEST_ASSERT_EQUAL_INT(1, n[kToday]);
}

// E2-ABL1 (review 2, money 2): each billed search and picture is one call of who pays, and a picture's tokens are its
// provider's: both limits hold them. Inside a turn they are figures in memory like the turn's own: one write at its end.
static void test_searches_and_pictures_fill_both_limits_with_no_write_of_their_own() {
  using namespace nimbus::orch;
  agent::spend::install();
  AbilityRoute r;
  r.known = true;
  r.who = Who::OpenAI;
  r.model = "gpt-image-2.5-flare";
  TEST_ASSERT_TRUE(agent::store::setProviderBudget("openai", 5000, 3, 1));
  const size_t from = LittleFS.changes.size();
  {
    const TurnFigures figures;
    meterPicture(r, "medium", "{\"input_tokens\":100,\"output_tokens\":900}");
    meterCall("openai");
    TEST_ASSERT_FALSE(agent::store::providerOverBudget("openai"));
    meterCall("openai");
    TEST_ASSERT_TRUE_MESSAGE(agent::store::providerOverBudget("openai"), "three calls");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, filesChanged(from), "written while the turn runs");
    agent::store::recordProviderSpend(sonnet(1000, 10), "turn");
  }
  const std::map<std::string, int> n = changedSince(from);
  for (const char* f : {kLedger, kModels, kToday, kCeiling}) TEST_ASSERT_EQUAL_INT_MESSAGE(1, n.at(f), f);

  UsageLedger l;
  l.deserialize(fileText(kLedger));
  TEST_ASSERT_EQUAL(3, (int)l.find("openai")->calls);
  TEST_ASSERT_EQUAL(1000, (int)l.find("openai")->tokens);
  TEST_ASSERT_TRUE(agent::store::setProviderBudget("openai", 1500, 0, 1));
  TEST_ASSERT_FALSE(agent::store::providerOverBudget("openai"));
  meterPicture(r, "medium", "{\"input_tokens\":100,\"output_tokens\":900}");
  TEST_ASSERT_TRUE_MESSAGE(agent::store::providerOverBudget("openai"), "two pictures of 1,000 tokens");
  TEST_ASSERT_TRUE(agent::store::setProviderBudget("openai", 0, 0, 1));
}

// A chat turn inside a routine's run: written once, at the outer end; a turn that billed nothing writes nothing.
static void test_nested_turns_write_once_and_an_unpaid_turn_not_at_all() {
  size_t from = LittleFS.changes.size();
  {
    const TurnFigures routine;
    {
      const TurnFigures chat;
      agent::store::recordProviderSpend(sonnet(1000, 10), "turn");
    }
    TEST_ASSERT_EQUAL_INT(0, filesChanged(from));
    agent::store::recordProviderSpend(sonnet(500, 10), "routine");
  }
  const std::map<std::string, int> n = changedSince(from);
  for (const char* f : {kLedger, kModels, kToday, kCeiling}) TEST_ASSERT_EQUAL_INT_MESSAGE(1, n.at(f), f);
  from = LittleFS.changes.size();
  { const TurnFigures command; }
  TEST_ASSERT_EQUAL_INT(0, filesChanged(from));
}

// The write at the turn's end that fails is owed: the ledger's minute retry and the limits file's tick write it.
static void test_a_failed_write_at_the_end_is_retried() {
  const uint64_t ledger = fileLedgerIn(), month = fileMonthMicro();
  devfake::lfsMounted() = false;
  {
    const TurnFigures figures;
    agent::store::recordProviderSpend(sonnet(1000, 10), "turn");
  }
  devfake::lfsMounted() = true;
  TEST_ASSERT_EQUAL_UINT64(ledger, fileLedgerIn());
  devfake::nowMs() += 61000;
  agent::store::retryUsageLedger();
  agent::spend::tick();
  TEST_ASSERT_EQUAL_UINT64(ledger + 1000, fileLedgerIn());
  TEST_ASSERT_EQUAL_UINT64(month + agent::store::priceSpendMicro(sonnet(1000, 10)), fileMonthMicro());
}

// The device is restarted, powered off or falls asleep with a turn running: what the turn billed is written first (its
// own rounds in the limits, its finished side calls in every file). Nothing goes back onto a store that is being erased
// or was just wiped, and a task that keeps a lock holds the restart up for a second a lock at most, the watchdog fed.
static void test_a_planned_stop_writes_what_a_running_turn_owes() {
  const TurnFigures figures;
  const uint64_t ledger = fileLedgerIn(), month = fileMonthMicro();
  round(sonnet(3000, 20));
  agent::store::recordSideSpend(sonnet(200, 10), "photo");
  const uint64_t owed = agent::store::priceSpendMicro(sonnet(3000, 20)) + agent::store::priceSpendMicro(sonnet(200, 10));
  const size_t from = LittleFS.changes.size();
  for (bool* wall : {&agent::memory::g_erasing, &nimbus::sys::g_wiped}) {
    *wall = true;
    agent::store::writeFiguresBeforeStop();
    *wall = false;
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, filesChanged(from), "written onto a wiped store");
  for (std::mutex* busy : {&agent::store::g_ledgerMx, &agent::spend::g_mx}) {   // one lock kept by another task
    std::promise<void> held, done;
    std::thread other([&] {
      const std::lock_guard<std::mutex> lk(*busy);
      held.set_value();
      done.get_future().wait();
    });
    held.get_future().wait();
    const uint32_t t0 = millis();
    const int fed = devfake::wdtFeeds();
    agent::store::writeFiguresBeforeStop();
    const uint32_t waited = millis() - t0;
    done.set_value();
    other.join();
    TEST_ASSERT_TRUE_MESSAGE(waited >= 1000 && waited < 1500, "one lock's second");
    TEST_ASSERT_TRUE(devfake::wdtFeeds() - fed > 50);
  }
  agent::store::writeFiguresBeforeStop();
  TEST_ASSERT_EQUAL_UINT64(ledger + 200, fileLedgerIn());
  TEST_ASSERT_EQUAL_UINT64(month + owed, fileMonthMicro());
  const std::map<std::string, int> n = changedSince(from);
  for (const char* f : {kLedger, kModels, kToday, kCeiling}) TEST_ASSERT_TRUE_MESSAGE(n.count(f), f);
  agent::store::recordProviderSpend(sonnet(3000, 20), "turn");
}
// Where the device stops on purpose, it does that first: the one restart handler's step (before anything of it that
// needs the card) and both deep sleeps.
static void test_every_planned_stop_writes_the_figures_first() {
  const std::string call = "store::writeFiguresBeforeStop();";
  const std::string orch = sourceOf("src/agent/orchestrator_plain.cpp"), main = sourceOf("src/main.cpp");
  const size_t held = orch.find("void storeHeldBeforeRestart() {");
  TEST_ASSERT_TRUE(orch.find(call, held) < orch.find("return;", held));
  int sleeps = 0;
  for (size_t at = main.find("esp_deep_sleep_start();"); at != std::string::npos; at = main.find("esp_deep_sleep_start();", at + 1)) {
    const size_t fn = main.rfind("[[noreturn]] static void enter", at);
    TEST_ASSERT_TRUE(fn != std::string::npos && main.find(call, fn) < main.find("delay(4800)", fn));
    ++sleeps;
  }
  TEST_ASSERT_EQUAL_INT(2, sleeps);
}

// A flash that takes no more (every block and the directory's own block full): the overwrite is refused at its write or
// at its sync, never syncs after a failed write, and its descriptor comes back every time, or the file could not be
// deleted until a restart.
static void test_a_refused_overwrite_keeps_no_descriptor() {
  for (const Refuses at : {Refuses::Write, Refuses::Sync}) {
    g_flash = at;
    for (int i = 0; i < 20; ++i) TEST_ASSERT_FALSE(agent::overwriteFileWhole(kTruth, "{}", "test", false));
  }
  g_flash = Refuses::Nothing;
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_cutFilesStored, "a sync after a failed write");
  TEST_ASSERT_EQUAL_INT(0, g_keptDescriptors);
  TEST_ASSERT_TRUE(agent::overwriteFileWhole(kTruth, "{}", "test", false));
  TEST_ASSERT_EQUAL_STRING("{}", fileText(kTruth).c_str());
}

// ---- the usage history's two files -----------------------------------------------------------------------------------

std::vector<std::string> rowsOf(const nimbus::orch::UsageHistory& h) {
  std::vector<std::string> rows;
  std::stringstream ss(h.serialize());
  for (std::string row; std::getline(ss, row, ';');) rows.push_back(row);
  std::sort(rows.begin(), rows.end());
  return rows;
}
// A restart, as far as the history goes: the next turn reads its files again.
void forgetHistory() {
  agent::store::g_hist = nimbus::orch::UsageHistory();
  agent::store::g_histLoaded = false;
  agent::store::g_histClosed = 0;
}
// What the next start reads, the big file with the small one laid over it, is what RAM holds. (Rows older than the
// history's 60 days stay in the big file until its next write: the first record after a start drops them.)
void filesHoldTheHistory() {
  static uint32_t newest = 0;   // the newest day the history was ever pruned on
  newest = std::max(newest, (uint32_t)(shiftedTime(nullptr) / 86400));
  nimbus::orch::UsageHistory h;
  h.deserialize(fileText(kHist));
  h.overlayDays(fileText(kToday));
  h.prune(newest, 60);
  nimbus::orch::UsageHistory ram = agent::store::g_hist;
  ram.prune(newest, 60);
  const std::vector<std::string> want = rowsOf(ram), got = rowsOf(h);
  for (size_t i = 0; i < want.size() && i < got.size(); ++i) TEST_ASSERT_EQUAL_STRING(want[i].c_str(), got[i].c_str());
  TEST_ASSERT_EQUAL_size_t(want.size(), got.size());
}

// A full history (60 days of 12 rows, about 39 KB) costs a turn no more than an empty one: the small file alone, under
// 1.5 KB. The first turn of a new day writes the big one once.
static void test_a_full_history_costs_a_turn_nothing_more() {
  static const char* const kModelsOf12[] = {"claude-sonnet-5-5", "claude-haiku-5-5", "claude-opus-5-5", "claude-m4", "claude-m5",
                                            "claude-m6", "claude-m7", "claude-m8", "claude-m9", "claude-m10", "claude-m11", "claude-m12"};
  const int64_t shift = g_clockShift;
  for (int day = 60; day >= 0; --day) {
    g_clockShift = shift + 86400 * (61 - day);
    const TurnFigures figures;
    for (const char* m : kModelsOf12) {
      TokenUsage u;
      u.promptTokens = 1234567;
      u.completionTokens = 45678;
      u.responses = 1;
      TurnSpend s;
      s.add("anthropic", m, u);
      agent::store::recordSideSpend(s, "fill");
    }
  }
  TEST_ASSERT_TRUE(fileText(kHist).size() > 25000);
  size_t from = LittleFS.changes.size();
  {
    const TurnFigures figures;
    agent::store::recordProviderSpend(sonnet(4000, 6), "turn");
  }
  std::map<std::string, int> n = changedSince(from);
  TEST_ASSERT_EQUAL_INT(0, n[kHist]);
  TEST_ASSERT_EQUAL_INT(1, n[kToday]);
  TEST_ASSERT_TRUE_MESSAGE(fileText(kToday).size() < 1500, "the small file grew with the history");
  filesHoldTheHistory();
  g_clockShift += 86400;
  from = LittleFS.changes.size();
  for (int i = 0; i < 3; ++i) {
    const TurnFigures figures;
    agent::store::recordProviderSpend(sonnet(4000, 6), "turn");
  }
  n = changedSince(from);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, n[kHist], "the big file once a day");
  TEST_ASSERT_EQUAL_INT(3, n[kToday]);
  filesHoldTheHistory();
  // A restart on that day does not write it again; nor does the first turn after an update from a release that kept the
  // whole history in the big file.
  for (const bool update : {false, true}) {
    if (update) {
      std::ofstream(LittleFS.at(kHist), std::ios::binary | std::ios::trunc) << agent::store::g_hist.serialize();
      LittleFS.remove(kToday);
    }
    forgetHistory();
    from = LittleFS.changes.size();
    {
      const TurnFigures figures;
      agent::store::recordProviderSpend(sonnet(4000, 6), "turn");
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, changedSince(from)[kHist], update ? "after an update" : "after a restart");
    filesHoldTheHistory();
  }
}

// The tokens of each day.
std::map<uint32_t, uint64_t> dayTotals(const nimbus::orch::UsageHistory& h) {
  std::map<uint32_t, uint64_t> n;
  for (const auto& e : h.entries()) n[e.dayKey] += e.tokIn + e.tokOut + e.cacheR + e.cacheW;
  return n;
}
// The power went between the two files' writes (the big one new, the small one `small`): no day the history held
// before the turn (`before`) lost anything.
void aCutBetweenTheTwoLosesNothingOlder(const nimbus::orch::UsageHistory& before, const std::string& small) {
  nimbus::orch::UsageHistory h;
  h.deserialize(fileText(kHist));
  h.overlayDays(small);
  const std::map<uint32_t, uint64_t> got = dayTotals(h);
  for (const auto& day : dayTotals(before)) {
    if (day.first + 60 < agent::store::g_hist.newestDay()) continue;   // pruned
    const auto it = got.find(day.first);
    TEST_ASSERT_TRUE_MESSAGE(it != got.end() && it->second >= day.second, "a day lost rows to a cut between the files");
  }
}

// Whatever the days do (several turns a day, days left out, the clock set back a few days, a turn that crosses midnight,
// also one that crosses it a second time because the clock was set back meanwhile), whenever a write of the big file
// fails and whenever the device restarts, the two files together hold what RAM holds after every turn; and a cut
// between their two writes loses the running turn at most.
static void test_the_two_history_files_hold_what_ram_holds() {
  uint32_t r = 7;
  const auto next = [&r](uint32_t n) { return (r = r * 1103515245u + 12345u) / 65536u % n; };
  for (int turn = 0; turn < 400; ++turn) {
    const uint32_t what = next(20);
    if (what < 5) g_clockShift += 86400 * (1 + next(3));
    if (what == 5) g_clockShift -= 86400 * (1 + next(4));
    const bool crosses = what >= 6 && what < 9;   // a photo read or a search before midnight, the turn filed after it
    if (what == 8) g_clockShift -= 86400;         // ... a midnight that was already passed once
    const bool bigFails = next(4) == 0;
    const nimbus::orch::UsageHistory before = agent::store::histLocked();
    const std::string small = fileText(kToday);
    std::error_code ec;
    if (bigFails) std::filesystem::create_directories(LittleFS.at("/data/usage_hist.txt.tmp"), ec);   // its open fails
    {
      const TurnFigures figures;
      if (crosses) {
        agent::store::recordSideSpend(sonnet(100 + next(900), 10), "photo");
        agent::store::recordProviderCall("tavily");
        g_clockShift += 86400;
      }
      agent::store::recordProviderSpend(sonnet(1000 + next(9000), 10), "turn");
    }
    if (bigFails) std::filesystem::remove_all(LittleFS.at("/data/usage_hist.txt.tmp"), ec);
    filesHoldTheHistory();
    aCutBetweenTheTwoLosesNothingOlder(before, small);
    if (next(4) == 0) forgetHistory();
  }
}

// Back to a release that knows the big file alone, and forward again, the same day or later: of the day of the change
// the larger of the two counts stays (this release's, or that one's, which went on from the day's first turn), in RAM
// and, once a day has passed, in the big file.
static void test_a_release_that_knows_one_file_in_between_keeps_the_larger_count() {
  struct Case {
    bool laterDay;
    uint64_t there;   // what the earlier release counted on that day
  };
  for (const Case& c : {Case{false, 7000}, Case{true, 7000}, Case{false, 100}, Case{true, 100}}) {
    const bool laterDay = c.laterDay;
    g_clockShift += 3 * 86400;
    const auto turn = [](uint32_t in) {
      const TurnFigures figures;
      agent::store::recordProviderSpend(sonnet(in, 0), "turn");
    };
    turn(400);
    turn(600);
    const uint32_t day = agent::store::currentDayKey();
    nimbus::orch::UsageHistory old;   // the earlier release: reads the big file, counts on, writes it whole
    old.deserialize(fileText(kHist));
    const uint64_t itBegan = dayTotals(old)[day];
    nimbus::orch::TokenDelta d;
    d.in = c.there;
    old.record("anthropic", "", day, d, 0);
    d.in = 300;
    if (laterDay) old.record("anthropic", "", day + 1, d, 0);
    std::ofstream(LittleFS.at(kHist), std::ios::binary | std::ios::trunc) << old.serialize();
    g_clockShift += laterDay ? 86400 : 0;
    forgetHistory();
    turn(50);
    const std::map<uint32_t, uint64_t> now = dayTotals(agent::store::g_hist);
    TEST_ASSERT_EQUAL_UINT64(std::max<uint64_t>(itBegan + c.there, 1000) + (laterDay ? 0 : 50), now.at(day));
    if (laterDay) TEST_ASSERT_EQUAL_UINT64(350, now.at(day + 1));
    filesHoldTheHistory();
    g_clockShift += 86400;
    turn(50);
    nimbus::orch::UsageHistory big;
    big.deserialize(fileText(kHist));
    TEST_ASSERT_EQUAL_UINT64(now.at(day), dayTotals(big)[day]);
  }
}

// Every way a turn runs on the device (a message, a reminder or routine, the turn a crash cut, resumed at its chat's
// next start) opens the hold just before it and ends it before anything that may restart the device (the turn's
// deferred effects; the resumed turn's run inside its start, and the restart's own step writes what waits).
static void test_every_turn_of_the_device_holds_its_writes() {
  const std::string src = sourceOf("src/agent/orchestrator_plain.cpp");
  const std::string hold = "const store::TurnFigures figures;";
  for (const char* run : {"st = turnWithNotes(b, chatId, msg,", "out = scheduledev::fire(", "st = b->boot();"}) {
    const size_t at = src.find(run);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, run);
    const size_t h = src.rfind(hold, at);
    TEST_ASSERT_TRUE_MESSAGE(h != std::string::npos && src.find('}', h) > at, run);   // the same block
  }
  TEST_ASSERT_TRUE(src.find("st = turnWithNotes(b, chatId, msg,") < src.find("runDeferred(out.deferred, chatId);"));
}

// ---- E2-FIX651: a day costs what its requests cost when they were made ----------------------------------------------

// The micro-USD GET /api/usage/history serves for today, and today's "other models" rows.
uint64_t servedToday(int& folds) {
  size_t len = 0;
  char* buf = agent::store::usageHistoryJsonPs(len);
  JsonDocument d;
  const bool bad = (bool)deserializeJson(d, buf, len);
  free(buf);
  TEST_ASSERT_FALSE(bad);
  uint64_t c = 0;
  folds = 0;
  for (JsonObject b : d["days"].as<JsonArray>()) {
    if (b["d"] != d["today"]) continue;
    c += b["c"] | (uint64_t)0;
    folds += std::string(b["m"] | "") == "~other";
  }
  return c;
}
TurnSpend spendOf(const char* provider, const char* model, uint32_t in, uint32_t out, uint32_t cacheW1h = 0) {
  TokenUsage u;
  u.promptTokens = in;
  u.completionTokens = out;
  u.cacheWriteTokens = u.cacheWrite1hTokens = cacheW1h;
  u.responses = 1;
  TurnSpend s;
  s.add(provider, model, u);
  return s;
}
// Every model of the built-in price table, `rounds` times on one day, as a turn each. Returns what the limits counted.
uint64_t aDayOfEveryModel(int rounds) {
  uint64_t counted = 0;
  for (int turn = 0; turn < rounds; ++turn)
    for (const auto& p : nimbus::orch::kBuiltinPrices) {
      if (!strcmp(p.family, "*") || strstr(p.family, ":long") || !p.microIn) continue;
      const TurnFigures figures;
      const TurnSpend s = spendOf(p.slot, p.family, 20000, 300);
      counted += agent::store::priceSpendMicro(s);
      agent::store::recordProviderSpend(s, "turn");
    }
  return counted;
}

// What the Usage page is served for a day is what the limits counted for its requests, whatever the number of models
// that day, also after a restart.
static void test_f651_the_page_is_served_what_the_limits_counted() {
  g_clockShift += 5 * 86400;
  forgetHistory();
  const uint64_t counted = aDayOfEveryModel(3);
  int folds = 0;
  const uint64_t served = servedToday(folds);
  TEST_ASSERT_TRUE(folds > 0);
  TEST_ASSERT_EQUAL_UINT64(counted, served);
  forgetHistory();
  TEST_ASSERT_EQUAL_UINT64(counted, servedToday(folds));
  filesHoldTheHistory();
}

// A model with no known price: its day is served marked (h), and at the owner's price once that is set, after a restart
// too. What the limits count again follows, as it did in v6.5.0.
static void test_f651_a_price_set_later_ends_the_guess() {
  g_clockShift += 5 * 86400;
  forgetHistory();
  auto marks = [] {
    size_t len = 0;
    char* buf = agent::store::usageHistoryJsonPs(len);
    JsonDocument d;
    const bool bad = (bool)deserializeJson(d, buf, len);
    free(buf);
    TEST_ASSERT_FALSE(bad);
    int n = 0;
    for (JsonObject b : d["days"].as<JsonArray>()) n += b["d"] == d["today"] && b["h"] == 1;
    return n;
  };
  agent::store::recordProviderSpend(spendOf("custom", "my-model", 2000000, 50000), "turn");
  int folds = 0;
  const uint64_t guess = servedToday(folds);
  TEST_ASSERT_TRUE(guess > 225000);
  TEST_ASSERT_EQUAL(1, marks());
  forgetHistory();
  TEST_ASSERT_EQUAL_UINT64(guess, servedToday(folds));
  TEST_ASSERT_EQUAL(1, marks());
  nimbus::orch::ModelRate mine{};
  mine.microIn = 100000;
  mine.microOut = 500000;
  TEST_ASSERT_TRUE(agent::store::setModelRate("custom", "my-model", mine, false) == nimbus::orch::RateEdit::Ok);
  for (const bool restarted : {false, true}) {
    if (restarted) forgetHistory();
    TEST_ASSERT_EQUAL_UINT64(225000, servedToday(folds));
    TEST_ASSERT_EQUAL(0, marks());
    TEST_ASSERT_EQUAL_UINT64(225000, agent::store::todayMicro());
  }
}

// Another reset day than the 1st: the month is counted again from the history. A write to the 1-hour cache counts there
// at its own price (twice the input), as it did when it was made.
static void test_f651_the_month_counted_again_knows_the_one_hour_cache() {
  g_clockShift += 5 * 86400;
  forgetHistory();
  TEST_ASSERT_TRUE(agent::store::setProviderBudget("anthropic", 0, 0, 15, 0));
  const uint64_t before = agent::store::monthToDateMicro();
  const TurnSpend s = spendOf("anthropic", "claude-haiku-5-5", 0, 10, 1000000);
  const uint64_t counted = agent::store::priceSpendMicro(s);
  agent::store::recordProviderSpend(s, "turn");
  const uint64_t after = agent::store::monthToDateMicro();
  forgetHistory();
  const uint64_t restarted = agent::store::monthToDateMicro();
  TEST_ASSERT_TRUE(agent::store::setProviderBudget("anthropic", 0, 0, 1, 0));
  TEST_ASSERT_EQUAL_UINT64(200005, counted);
  TEST_ASSERT_EQUAL_UINT64(counted, after - before);
  TEST_ASSERT_EQUAL_UINT64(counted, restarted - before);
}

// The rows of the running month counted again as v6.5.0 did it: at today's prices, "other models" at the provider's
// highest, the 1-hour part of the cache writes not told apart.
uint64_t monthRowsAsBefore() {
  const auto& L = agent::store::g_ledger;
  const uint32_t today = agent::store::currentDayKey();
  uint64_t micro = 0;
  for (const auto& e : agent::store::histLocked().entries()) {
    if (e.dayKey != today) continue;
    nimbus::orch::TokenDelta d;
    d.in = e.tokIn;
    d.out = e.tokOut;
    d.cacheR = e.cacheR;
    d.cacheW = e.cacheW;
    micro += L.priceDeltaMicro(e.prov, e.model, d, e.calls);
  }
  return micro;
}
// The limits file is gone, or its first line is torn, after a day with more models than the history has rows for one: the
// day and the month are counted again from the history, never below what was counted, nor below what v6.5.0 counted
// again; and a daily cap that held still holds.
static void test_f651_a_lost_limits_file_lets_no_more_through() {
  for (const bool torn : {false, true}) {
    g_clockShift += 40 * 86400;   // a new month: nothing of the tests before counts in it
    forgetHistory();
    agent::spend::testSetClock((int64_t)shiftedTime(nullptr));
    agent::spend::testRestart();
    for (const auto& slot : nimbus::orch::kProviderSlots)   // another reset day: the month from the daily rows
      TEST_ASSERT_TRUE(agent::store::setProviderBudget(slot.slug, 0, 0, 15, 0));
    TEST_ASSERT_EQUAL_UINT64(0, agent::spend::testDaySpent());
    const uint64_t counted = aDayOfEveryModel(1);
    TEST_ASSERT_EQUAL_UINT64(counted, agent::spend::testDaySpent());
    const uint64_t month = fileMonthMicro();
    TEST_ASSERT_TRUE(agent::spend::setDayCapMicro(counted));
    TEST_ASSERT_TRUE(agent::spend::frozen());
    if (torn) {
      const std::string text = fileText(kCeiling);
      std::ofstream(LittleFS.at(kCeiling), std::ios::binary | std::ios::trunc) << "garbage" + text.substr(text.find(';'));
    } else {
      LittleFS.remove(kCeiling);
    }
    forgetHistory();
    agent::spend::testRestart();
    TEST_ASSERT_TRUE(agent::spend::testDaySpent() >= counted);
    TEST_ASSERT_TRUE(agent::spend::testDaySpent() >= monthRowsAsBefore());
    TEST_ASSERT_TRUE(fileMonthMicro() >= month);
    TEST_ASSERT_TRUE(fileMonthMicro() >= monthRowsAsBefore());
    if (!torn) TEST_ASSERT_TRUE(agent::spend::setDayCapMicro(counted));   // the cap went with the file: set again
    TEST_ASSERT_TRUE_MESSAGE(agent::spend::frozen(), torn ? "torn" : "gone");
    TEST_ASSERT_TRUE(agent::spend::setDayCapMicro(0));
    for (const auto& slot : nimbus::orch::kProviderSlots)
      TEST_ASSERT_TRUE(agent::store::setProviderBudget(slot.slug, 0, 0, 1, 0));
  }
}

// Lane E2-ASK1: the one reader every small store takes (fs_atomic.cpp): the file whole, byte for byte, or false and `out` as it was.
static void test_the_small_file_reader_gives_a_file_whole_or_leaves_out_as_it_was() {
  const char kPath[] = "/data/reader.txt";
  std::string bytes;
  for (int i = 0; i < 3000; ++i) bytes += char(i * 7);   // every byte value, line ends and zeros included
  for (const std::string& body : {std::string(), std::string("x"), std::string("one\ntwo\r\n"), bytes}) {
    std::ofstream(LittleFS.at(kPath), std::ios::binary) << body;
    std::string out = "before";
    TEST_ASSERT_TRUE(agent::readSmallFile(kPath, out) && out == body);
    TEST_ASSERT_TRUE(agent::readSmallFile(kPath) == body);
    TEST_ASSERT_TRUE(agent::readSmallFile(kPath, out, body.size()) && out == body);
    if (body.empty()) continue;
    out = "before";
    TEST_ASSERT_FALSE(agent::readSmallFile(kPath, out, body.size() - 1));   // larger than one of ours
    TEST_ASSERT_EQUAL_STRING("before", out.c_str());
  }
  LittleFS.failOpen.insert(kPath);
  std::string out = "before";
  TEST_ASSERT_FALSE(agent::readSmallFile(kPath, out));
  LittleFS.failOpen.clear();
  LittleFS.remove(kPath);
  TEST_ASSERT_FALSE(agent::readSmallFile(kPath, out));
  TEST_ASSERT_EQUAL_STRING("before", out.c_str());
  TEST_ASSERT_EQUAL_STRING("", agent::readSmallFile(kPath).c_str());
}

int main(int, char**) {
  const std::filesystem::path root = std::filesystem::temp_directory_path() / ("turnwrites-" + std::to_string(getpid()));
  std::filesystem::create_directories(root);
  LittleFS.root = root.string();
  LittleFS.mkdir("/data");
  agent::spend::testSetClock((int64_t)time(nullptr));
  UNITY_BEGIN();
  RUN_TEST(usedDevice);
  RUN_TEST(test_a_short_turn_writes_each_file_once_after_it);
  RUN_TEST(test_the_limits_count_before_the_files);
  RUN_TEST(test_a_long_turn_never_runs_up_an_unwritten_bill);
  RUN_TEST(test_outside_a_turn_every_record_is_written_at_once);
  RUN_TEST(test_nested_turns_write_once_and_an_unpaid_turn_not_at_all);
  RUN_TEST(test_a_failed_write_at_the_end_is_retried);
  RUN_TEST(test_a_cut_long_turn_counts_after_the_restart);
  RUN_TEST(test_a_planned_stop_writes_what_a_running_turn_owes);
  RUN_TEST(test_every_planned_stop_writes_the_figures_first);
  RUN_TEST(test_a_refused_overwrite_keeps_no_descriptor);
  RUN_TEST(test_the_small_file_reader_gives_a_file_whole_or_leaves_out_as_it_was);
  RUN_TEST(test_every_turn_of_the_device_holds_its_writes);
  RUN_TEST(test_a_full_history_costs_a_turn_nothing_more);
  RUN_TEST(test_the_two_history_files_hold_what_ram_holds);
  RUN_TEST(test_a_release_that_knows_one_file_in_between_keeps_the_larger_count);
  RUN_TEST(test_searches_and_pictures_fill_both_limits_with_no_write_of_their_own);
  RUN_TEST(test_f651_the_page_is_served_what_the_limits_counted);
  RUN_TEST(test_f651_a_price_set_later_ends_the_guess);
  RUN_TEST(test_f651_the_month_counted_again_knows_the_one_hour_cache);
  RUN_TEST(test_f651_a_lost_limits_file_lets_no_more_through);
  const int failed = UNITY_END();
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  return failed;
}
