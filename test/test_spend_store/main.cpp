// Lane E2-SPD1 (third review): the PRODUCT spend store (src/agent/spend_ceiling_store.cpp), compiled whole on the
// host and driven against its file in a test directory. test/support/device_fakes stands in for the Arduino core and
// LittleFS (a real directory, with an open that can be made to fail); the store's own clock seam (testSetClock) and
// restart (testRestart: RAM gone, the file kept) are host-only. Every case drives the store's public calls and reads
// back what the device would: the gate (frozen), the figures, the notices, the state JSON and the file on disk.
#include <unity.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>   // getpid: one test directory per run

#include "../../src/agent/spend_ceiling_store.cpp"
#include "nimbus/orch/seam_meter.h"
#include "../../src/agent/truth_device.cpp"   // the reply check: a paid request beside the turn's own (E2-FIX611)
#include "nimbus/harness/vision_caption.h"   // captionModel
#include "nimbus/orch/usage_ledger.h"

// ---- the device's other modules, as this store calls them ------------------------------------------------------

namespace fakes {
uint64_t todayMicro = 0;   // the usage ledger's estimate of today
uint64_t monthMicro = 0;   // ... of this month
bool history = false;
std::vector<nimbus::orch::CapRule> caps;   // the owner's monthly limits per provider
bool othersAnswer = true;
int asked = 0;
bool writeFails = false;
// The reply check's request, and what the ledger was given: (tag, spend) in order.
bool answers = true;
int status = 200;
std::string body;
int requests = 0;
std::vector<std::pair<std::string, nimbus::orch::TurnSpend>> filed;
std::string calls;   // whose calls the ledger was told of, each with a blank
struct Wire : agent::HttpTransport {
  bool exec(const agent::HttpRequest&, agent::HttpResponse& out, std::string&) override {
    ++requests;
    out.status = status;
    out.body = body;
    return answers;
  }
} wire;
}  // namespace fakes

namespace agent {
namespace store {
String customBase() { return String(); }
String customKey() { return String(); }
String resolvedOrchHost() { return String(); }
String orchModel(const String&) { return String(); }
String telegramToken() { return String("token"); }
uint64_t priceSpendMicro(const nimbus::orch::TurnSpend&) { return 0; }
// store.cpp's: filed under its tag at the ledger's price, then counted by the limits (never the turn's end).
void recordSideSpend(const nimbus::orch::TurnSpend& spend, const char* tag) {
  if (spend.empty()) return;
  fakes::filed.push_back({tag, spend});
  const agent::spend::Part p{"anthropic", nimbus::orch::UsageLedger().priceTurnMicro(spend)};
  agent::spend::commit(&p, 1, false);
}
void recordProviderCall(const String& provider) { fakes::calls += std::string(" ") + provider.c_str(); }
void writeTurnFigures() {   // store.cpp's, without the usage files
  agent::spend::writeHeld();
  agent::spend::hold().written();
}
String anthropicKey() { return String("sk-ant-test"); }
bool hasAnthropicKey() { return true; }
bool providerOverBudget(const String&) { return false; }
size_t priceSpendParts(const nimbus::orch::TurnSpend&, agent::spend::Part*, size_t) { return 0; }
void providerCapRules(std::vector<nimbus::orch::CapRule>& out) { out = fakes::caps; }
void providerPeriodSeeds(std::vector<std::pair<std::string, uint64_t>>&) {}
uint64_t todayMicro() { return fakes::todayMicro; }
bool usageHasHistory() { return fakes::history; }
uint64_t monthToDateMicro() { return fakes::monthMicro; }
}  // namespace store

namespace degraded {
// degraded_device.cpp's: it reads the park and the keys, so the store must have let go of its own lock.
bool othersAnswer(const std::string& except) {
  ++fakes::asked;
  TEST_ASSERT_EQUAL_STRING("anthropic", except.c_str());
  bool free = false;
  std::thread([&free] {
    free = agent::spend::g_mx.try_lock();
    if (free) agent::spend::g_mx.unlock();
  }).join();
  TEST_ASSERT_TRUE_MESSAGE(free, "asked with the store's lock held");
  return fakes::othersAnswer;
}
}  // namespace degraded

HttpTransport& deviceTransport() { return fakes::wire; }
bool flashMounted() { return true; }
// fs_atomic's contract: a sibling .tmp renamed over the target, or false and the old file stays.
bool writeFileAtomic(const char* path, const std::string& blob, const char*, bool) {
  if (fakes::writeFails) return false;
  const std::string tmp = std::string(path) + ".tmp";
  {
    std::ofstream out(LittleFS.at(tmp.c_str()), std::ios::binary | std::ios::trunc);
    out << blob;
  }
  return LittleFS.rename(tmp.c_str(), path);
}
bool writeFileAtomic(const char*, const char*, size_t, const char*, bool) { return false; }
bool overwriteFileWhole(const char* path, const std::string& blob, const char* tag, bool log) {   // the same promise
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

// ---- helpers ---------------------------------------------------------------------------------------------------

namespace {

using namespace agent::spend;
using nimbus::orch::NoticeChannel;

constexpr uint64_t kUsd = 1000000;
constexpr int64_t kDay1 = 1797854400;   // 2026-12-21 12:00 UTC: noon, so any host time zone reads the same date
constexpr int64_t kDay2 = kDay1 + 86400;
constexpr const char* kFile = "/data/spend_ceiling.txt";

std::string fileText() {
  std::ifstream in(LittleFS.at(kFile), std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void writeFile(const std::string& text) {
  LittleFS.mkdir("/data");
  std::ofstream out(LittleFS.at(kFile), std::ios::binary | std::ios::trunc);
  out << text;
}

void spend(uint64_t micro) {
  const Part p{"anthropic", micro};
  commit(&p, 1, false);
}

bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// The notice owed on Telegram now (delivered when `deliver`).
Owed telegram(std::string& text, bool deliver = true) {
  const Owed o = nextNotice(NoticeChannel::Telegram, text);
  if (deliver && o.any()) delivered(NoticeChannel::Telegram, o);
  return o;
}

}  // namespace

void setUp() {
  static int n = 0;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("nimbus_spend_store_" + std::to_string((long)getpid()) + "_" +
                                                std::to_string(++n));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  LittleFS.root = dir.string();
  LittleFS.failOpen.clear();
  LittleFS.opens = 0;
  fakes::todayMicro = fakes::monthMicro = 0;
  fakes::history = false;
  fakes::caps.clear();
  fakes::othersAnswer = true;
  fakes::asked = 0;
  fakes::writeFails = false;
  fakes::answers = true;
  fakes::status = 200;
  fakes::requests = 0;
  fakes::filed.clear();
  fakes::calls.clear();
  testSetClock(kDay1);
  testRestart();
}

void tearDown() {
  std::error_code ec;
  std::filesystem::remove_all(LittleFS.root, ec);
}

// Lane E2-FIX650 (116): the notice that a provider's monthly limit is reached says what still answers; it is asked when that
// notice is owed, and never with the store's lock held.
static void test_fix650_116_the_limit_notice_says_whether_another_service_answers() {
  for (const bool others : {true, false}) {
    nimbus::orch::CapRule c;
    c.provider = "anthropic";
    c.capMicro = 5 * kUsd;
    fakes::caps = {c};
    capsChanged();
    std::string text;
    while (telegram(text).any()) {}   // what else is owed (the limits' own news, once)
    TEST_ASSERT_EQUAL(0, fakes::asked);
    spend(6 * kUsd);
    fakes::othersAnswer = others;
    const Owed o = telegram(text);
    TEST_ASSERT_TRUE(o.provider.kind == ProviderCaps::Owed::Freeze);
    TEST_ASSERT_EQUAL_MESSAGE(others, has(text, "The other AI services keep working."), text.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(!others, has(text, "No other provider can answer right now."), text.c_str());
    TEST_ASSERT_EQUAL(1, fakes::asked);
    tearDown();
    setUp();
  }
}

// The figures ride the spend file: set, restart, read back (and the file holds the ;f group).
static void test_figures_survive_a_restart() {
  TEST_ASSERT_TRUE(setDayCapMicro(5 * kUsd));
  TEST_ASSERT_TRUE(setMonthWarnMicro(12 * kUsd));
  TEST_ASSERT_TRUE_MESSAGE(has(fileText(), ";f|5000000|"), fileText().c_str());
  testRestart();
  const Figures f = figures();
  TEST_ASSERT_TRUE(f.loaded);
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, f.dayCap);
  TEST_ASSERT_EQUAL_UINT64(12 * kUsd, f.monthWarn);
}

// The daily cap stops paid calls at the count, its notice goes out once per channel (also across a restart), and the
// next local day lifts it.
static void test_the_daily_cap_stops_tells_once_and_lifts_at_midnight() {
  TEST_ASSERT_TRUE(setDayCapMicro(5 * kUsd));
  spend(4 * kUsd);
  TEST_ASSERT_FALSE(frozen());
  spend(2 * kUsd);
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_TRUE(has(stateJson(), "\"stop\":\"day\""));
  std::string text;
  TEST_ASSERT_TRUE(telegram(text).figure == nimbus::orch::FigureNotice::DayCap);
  TEST_ASSERT_FALSE(telegram(text).figure == nimbus::orch::FigureNotice::DayCap);
  testRestart();
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_FALSE(telegram(text).figure == nimbus::orch::FigureNotice::DayCap);   // told already, kept in the file
  testSetClock(kDay2);
  TEST_ASSERT_FALSE(frozen());
  TEST_ASSERT_EQUAL_UINT64(0, testDaySpent());
}

// A spend file whose main line is torn: the counts are recounted from the usage ledger, today's count included (a
// daily cap that stopped paid calls before the restart still does), and the cap notice the ;f group marked as told
// (under a day the torn line no longer names) is owed again.
static void test_a_torn_main_line_recounts_today_and_keeps_the_cap() {
  TEST_ASSERT_TRUE(setDayCapMicro(5 * kUsd));
  spend(6 * kUsd);
  std::string text;
  TEST_ASSERT_TRUE(telegram(text).figure == nimbus::orch::FigureNotice::DayCap);
  const std::string stored = fileText();
  const size_t f = stored.find(";f|");
  TEST_ASSERT_TRUE(f != std::string::npos);
  writeFile("garbage" + stored.substr(f));
  fakes::todayMicro = 6 * kUsd;
  fakes::monthMicro = 6 * kUsd;
  testRestart();
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_EQUAL_UINT64(6 * kUsd, testDaySpent());
  TEST_ASSERT_EQUAL_UINT64(5 * kUsd, figures().dayCap);
  TEST_ASSERT_TRUE(telegram(text).figure == nimbus::orch::FigureNotice::DayCap);
}

// A spend file that will not open: nothing is written over it, the owner is told once, a figure he sets applies at
// once (RAM) and wins when the file reads again; the file is asked again for good (each tick, then every tenth).
static void test_an_unopenable_file_is_kept_and_the_owners_figure_applies() {
  TEST_ASSERT_TRUE(setDayCapMicro(9 * kUsd));
  TEST_ASSERT_TRUE(setMonthWarnMicro(30 * kUsd));
  TEST_ASSERT_TRUE(setDailyWarnMicro(2 * kUsd));
  const std::string before = fileText();
  LittleFS.failOpen.insert(kFile);
  testRestart();
  TEST_ASSERT_TRUE(has(stateJson(), "\"figuresUnread\":true"));
  std::string text;
  TEST_ASSERT_TRUE(telegram(text).unread);
  TEST_ASSERT_FALSE(telegram(text).unread);   // once per channel
  // The owner lowers the cap meanwhile: applied now (the gate holds it), not a 507; the file is not written over.
  TEST_ASSERT_TRUE(setDayCapMicro(3 * kUsd));
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, figures().dayCap);
  spend(4 * kUsd);
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_TRUE(has(stateJson(), "\"saved\":false"));
  for (int i = 0; i < 70; ++i) tick();
  TEST_ASSERT_EQUAL_STRING(before.c_str(), fileText().c_str());
  // Past the first hour the file is still asked, every tenth tick: it reads again within ten.
  LittleFS.failOpen.clear();
  for (int i = 0; i < 10 && has(stateJson(), "figuresUnread"); ++i) tick();
  TEST_ASSERT_FALSE(has(stateJson(), "figuresUnread"));
  const Figures f = figures();
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, f.dayCap);       // his figure set meanwhile
  TEST_ASSERT_EQUAL_UINT64(30 * kUsd, f.monthWarn);   // the file's
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, f.dailyWarn);
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, dailyWarnMicro());   // the lock-free view the daily warning's check reads
  TEST_ASSERT_TRUE_MESSAGE(has(fileText(), ";f|3000000|"), fileText().c_str());   // saved once it read
}

// Spend made while the clock is unset is part of today's count, survives a restart before the clock is set, and
// counts toward the day the clock then reads; once that day is known it is owed to no later day.
static void test_spend_with_no_clock_counts_once_on_the_day_the_clock_reads() {
  spend(1 * kUsd);   // day 1, clock set
  testSetClock(0);
  spend(3 * kUsd);   // no clock
  testRestart();     // a restart before the clock is set
  TEST_ASSERT_EQUAL_UINT64(4 * kUsd, testDaySpent());
  testSetClock(kDay2);
  TEST_ASSERT_FALSE(frozen());
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, testDaySpent());   // the new day starts from the spend made with no clock
  testSetClock(kDay2 + 86400);
  frozen();
  TEST_ASSERT_EQUAL_UINT64(0, testDaySpent());
}

// The clock first reads the same day as the stored count (a restart in the middle of the day): the spend made with no
// clock is today's, and the next day starts from zero.
static void test_spend_with_no_clock_is_not_carried_into_the_next_day() {
  spend(1 * kUsd);
  testSetClock(0);
  spend(2 * kUsd);
  testSetClock(kDay1);
  frozen();
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, testDaySpent());
  testSetClock(kDay2);
  frozen();
  TEST_ASSERT_EQUAL_UINT64(0, testDaySpent());
  // The same for a clock that first reads a day before the stored one (the day is held, the count stays).
  spend(1 * kUsd);
  testSetClock(0);
  spend(2 * kUsd);
  testSetClock(kDay1);
  frozen();
  TEST_ASSERT_EQUAL_UINT64(3 * kUsd, testDaySpent());
  testSetClock(kDay2 + 86400);
  frozen();
  TEST_ASSERT_EQUAL_UINT64(0, testDaySpent());
}

// Lane E2-SML4 (review, money): the usage ledger files a bill before the limits count it. When the prices become known just then,
// the month's floor is taken after the bill is counted, never before: at 2 USD counted and a bill of 1 the month stands at 3, or
// at the ledger's figure when that is higher. Red before: the floor took the ledger's 3 with the bill in it, and the bill came on
// top (4), so a limit of 4 stopped paid replies a dollar early.
static void test_a_floor_never_counts_the_bill_of_the_moment_twice() {
  const auto stands = [](uint64_t micro) {   // what the month's count is: at that limit it stops, a micro-dollar above it does not
    return setLimitMicro(micro) && frozen() && setLimitMicro(micro + 1) && !frozen();
  };
  for (const uint64_t earlier : {0 * kUsd, 2 * kUsd}) {   // what the ledger knows beyond the count
    setUp();
    nimbus::orch::setActivePriceFile(nullptr);   // the stored file's state is not known yet
    TEST_ASSERT_TRUE(setLimitMicro(50 * kUsd));
    spend(2 * kUsd);
    fakes::monthMicro = earlier + 2 * kUsd;
    testRestart();
    TEST_ASSERT_FALSE(frozen());
    TEST_ASSERT_TRUE(stands(2 * kUsd));   // the floor waits
    TEST_ASSERT_TRUE(setLimitMicro(50 * kUsd));
    fakes::monthMicro += 1 * kUsd;        // store.cpp's order: the ledger files the bill first
    nimbus::orch::setPricesKnown();
    spend(1 * kUsd);
    TEST_ASSERT_TRUE_MESSAGE(stands(earlier + 3 * kUsd), stateJson().c_str());
  }
  nimbus::orch::setActivePriceFile(nullptr);
}

// A main line whose day tail is damaged (the ceiling's fields read) is a torn line: recounted, today's count from the
// ledger, so a daily cap's stop holds (never a day of zero under the cap).
static void test_a_damaged_day_tail_recounts_today() {
  TEST_ASSERT_TRUE(setDayCapMicro(5 * kUsd));
  spend(6 * kUsd);
  std::string stored = fileText();
  const size_t a = stored.find(';');
  const size_t b = stored.find(';', a + 1);
  std::string main = stored.substr(a + 1, b - a - 1);
  size_t at = 0;
  for (int i = 0; i < 11; ++i) at = main.find('|', at) + 1;   // the day's count: field 11
  main.replace(at, main.find('|', at) - at, "x");
  writeFile(stored.substr(0, a + 1) + main + stored.substr(b));
  fakes::todayMicro = 6 * kUsd;
  fakes::monthMicro = 6 * kUsd;
  testRestart();
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_EQUAL_UINT64(6 * kUsd, testDaySpent());
}

// While the file is unread, the owner's figure counts as his even when it equals the recount's (removing the cap that
// RAM does not have): the file's cap does not come back over it.
static void test_an_unchanged_owner_figure_wins_at_the_reopen() {
  TEST_ASSERT_TRUE(setDayCapMicro(9 * kUsd));
  LittleFS.failOpen.insert(kFile);
  testRestart();
  TEST_ASSERT_TRUE(setDayCapMicro(0));   // the recount has no cap: unchanged in RAM, his choice all the same
  LittleFS.failOpen.clear();
  tick();
  TEST_ASSERT_FALSE(has(stateJson(), "figuresUnread"));
  TEST_ASSERT_EQUAL_UINT64(0, figures().dayCap);
}

// While the file is unread and the clock is unset, the clock-wait record (its own file) is still written.
static void test_the_clock_wait_record_is_written_while_unread() {
  spend(1 * kUsd);
  fakes::history = true;
  LittleFS.failOpen.insert(kFile);
  testSetClock(0);
  testRestart();
  frozen();
  TEST_ASSERT_TRUE(LittleFS.exists("/data/spend_seed.txt"));
}

// A setter's write that fails is undone (507) but a retry owed for an earlier failed write stays owed.
static void test_a_failed_setter_keeps_an_owed_retry() {
  fakes::writeFails = true;
  spend(2 * kUsd);   // its write fails: owed
  TEST_ASSERT_FALSE(setLimitMicro(50 * kUsd));
  TEST_ASSERT_TRUE(has(stateJson(), "\"saved\":false"));
  TEST_ASSERT_FALSE(setDailyWarnMicro(3 * kUsd));
  TEST_ASSERT_TRUE(has(stateJson(), "\"saved\":false"));
  fakes::writeFails = false;
  tick();
  TEST_ASSERT_TRUE(has(stateJson(), "\"saved\":true"));
  testRestart();
  TEST_ASSERT_EQUAL_UINT64(2 * kUsd, testDaySpent());
}

// Past the first hour the file is asked every tenth tick, for good (no counter wraps back to every tick).
static void test_the_reopen_cadence_holds_for_good() {
  LittleFS.failOpen.insert(kFile);
  writeFile("x");
  testRestart();
  for (int i = 0; i < 300; ++i) tick();
  const int before = LittleFS.opens;
  for (int i = 0; i < 10; ++i) tick();
  TEST_ASSERT_LESS_OR_EQUAL_INT(5, LittleFS.opens - before);   // one read (five tries) in ten ticks
}

// ---- E2-FIX611: the reply check is a paid request, so it is counted ----------------------------------------------------
// An answer of the check's model with its usage: 1,000 in, 40 out, 8,000 read from the cache, 3,000 written to it, 2,000 of
// those for an hour.
const char kCheckAnswer[] =
    R"({"model":"claude-haiku-5-5","content":[{"type":"text","text":"{\"claims_unbacked_action\": false}"}],"usage":{)"
    R"("input_tokens":1000,"output_tokens":40,"cache_read_input_tokens":8000,"cache_creation_input_tokens":3000,)"
    R"("cache_creation":{"ephemeral_5m_input_tokens":1000,"ephemeral_1h_input_tokens":2000}}})";
agent::truthdev::truth::ProbeResult check() {
  namespace truth = nimbus::orch::truth;
  truth::ProbeRequest r;
  TEST_ASSERT_TRUE(truth::buildRequest("anthropic", "the reply", r));
  return agent::truthdev::plainProbe("anthropic")(r);
}

// One answered turn with its check: two amounts are filed, today's count holds both, and the cap counts both.
static void test_a_turn_and_its_check_are_both_counted() {
  install();   // the paid-call gate, as at boot
  fakes::body = kCheckAnswer;
  // At the model's own prices (micro-USD a million tokens), each class at its own.
  const nimbus::orch::BuiltinPrice* p = nimbus::orch::builtinModelPrice("anthropic", "claude-haiku-5-5");
  TEST_ASSERT_NOT_NULL(p);
  nimbus::orch::TurnSpend want;
  nimbus::orch::TokenUsage u;
  u.promptTokens = 1000;
  u.completionTokens = 40;
  u.cacheReadTokens = 8000;
  u.cacheWriteTokens = 3000;
  u.cacheWrite1hTokens = 2000;
  u.responses = 1;
  want.add("anthropic", "claude-haiku-5-5", u);
  const uint64_t cost = nimbus::orch::UsageLedger().priceTurnMicro(want);
  TEST_ASSERT_TRUE(cost > (1000ull * p->microIn + 40ull * p->microOut) / 1000000);   // the cache classes are in it
  const uint64_t turn = 2 * kUsd;
  TEST_ASSERT_TRUE(setDayCapMicro(turn + cost));

  addPending("anthropic", turn);   // the turn's own rounds, billed and not filed yet
  TEST_ASSERT_FALSE(frozen());
  TEST_ASSERT_EQUAL((int)nimbus::orch::truth::Verdict::No, (int)check().verdict);
  TEST_ASSERT_EQUAL_INT(1, fakes::requests);
  TEST_ASSERT_TRUE_MESSAGE(frozen(), "the check does not count toward the cap");   // with the turn in flight still counted
  const Part own{"anthropic", turn};
  commit(&own, 1, true);           // the turn ends and files its own amount, the check's not in it
  TEST_ASSERT_EQUAL_UINT64(turn + cost, testDaySpent());
  TEST_ASSERT_TRUE(frozen());
  TEST_ASSERT_EQUAL_size_t(1, fakes::filed.size());   // once, apart from the turn's
  TEST_ASSERT_EQUAL_STRING("check", fakes::filed[0].first.c_str());
  const nimbus::orch::SpendSlot& s = fakes::filed[0].second.slot[0];
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", s.model);
  TEST_ASSERT_EQUAL_UINT32(1000, s.in);
  TEST_ASSERT_EQUAL_UINT32(40, s.out);
  TEST_ASSERT_EQUAL_UINT32(8000, s.cacheR);
  TEST_ASSERT_EQUAL_UINT32(3000, s.cacheW);
  TEST_ASSERT_EQUAL_UINT32(2000, s.cacheW1h);
  // Past the cap the next check is not asked at all.
  TEST_ASSERT_EQUAL((int)nimbus::orch::truth::Verdict::Error, (int)check().verdict);
  TEST_ASSERT_EQUAL_INT(1, fakes::requests);
}

// Nothing is filed for a check that failed, that cannot be read, or that names no usage.
static void test_a_check_without_a_readable_answer_files_nothing() {
  struct Case { bool answers; int status; const char* body; };
  const Case cases[] = {{false, 0, ""},
                        {false, 200, kCheckAnswer},
                        {true, 529, kCheckAnswer},
                        {true, 200, "not json"},
                        {true, 200, ""},
                        {true, 200, R"({"content":[{"type":"text","text":"{\"claims_unbacked_action\": true}"}]})"},
                        {true, 200, R"({"content":[],"usage":null})"}};
  for (const Case& c : cases) {
    fakes::answers = c.answers;
    fakes::status = c.status;
    fakes::body = c.body;
    (void)check();
    TEST_ASSERT_EQUAL_size_t_MESSAGE(0, fakes::filed.size(), c.body);
    TEST_ASSERT_EQUAL_UINT64(0, testDaySpent());
  }
  // An answer whose text is not the check's form was paid all the same.
  fakes::answers = true;
  fakes::status = 200;
  fakes::body = R"({"content":[{"type":"text","text":"I think so"}],"usage":{"input_tokens":1000,"output_tokens":40}})";
  TEST_ASSERT_EQUAL((int)nimbus::orch::truth::Verdict::Malformed, (int)check().verdict);
  TEST_ASSERT_EQUAL_size_t(1, fakes::filed.size());
}

// A photo description through the router is priced as its upstream's own caption model: named bare it read as an OpenAI
// model with no row, at OpenAI's highest price (about 100 times Haiku's).
static void test_a_routed_caption_costs_what_its_upstream_charges() {
  nimbus::orch::TokenUsage u;
  u.promptTokens = 750;
  u.completionTokens = 250;
  u.responses = 1;
  const auto routed = [&u](const char* up, const std::string& model) {   // as the caption step reports it (vision_caption.h)
    return nimbus::orch::requestSpend("cumulo", (std::string(up) + "/" + model).c_str(), u);
  };
  for (const char* up : {"anthropic", "mistral", "openai"}) {
    const std::string bare = agent::vision::captionModel(up);
    const nimbus::orch::TurnSpend spent = routed(up, bare);
    const nimbus::orch::UsageLedger ledger;
    const uint64_t cost = ledger.priceTurnMicro(spent);
    TEST_ASSERT_TRUE(cost > 0);
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(ledger.priceTurnMicro(nimbus::orch::requestSpend(up, bare.c_str(), u)), cost, up);
    TEST_ASSERT_EQUAL_MESSAGE(0, std::string(spent.slot[0].model).find(std::string(up) + "/"), spent.slot[0].model);
  }
  const nimbus::orch::BuiltinPrice* haiku = nimbus::orch::builtinModelPrice("anthropic", "claude-haiku-5-5");
  TEST_ASSERT_EQUAL_UINT64((750ull * haiku->microIn + 250ull * haiku->microOut) / 1000000,
                           nimbus::orch::UsageLedger().priceTurnMicro(routed("anthropic", "claude-haiku-5-5")));
}

// A picture: its tokens are filed once in the ledger, under its own tag, it is one call of who pays, and the limits count
// its tokens and what its credits are more than those (E2-ABL1).
static void test_a_picture_is_filed_counted_and_a_call() {
  install();
  nimbus::orch::AbilityRoute r;
  r.known = r.charged = true;
  r.who = nimbus::orch::Who::Cumulo;
  r.upstream = "openai";
  r.model = "gpt-image-2.5-flare";
  r.credits = 2;
  nimbus::orch::meterPicture(r, "medium", R"({"input_tokens":1000,"output_tokens":440})");
  TEST_ASSERT_EQUAL_size_t(1, fakes::filed.size());
  TEST_ASSERT_EQUAL_STRING("image", fakes::filed[0].first.c_str());
  TEST_ASSERT_EQUAL_UINT32(1000, fakes::filed[0].second.slot[0].in);
  TEST_ASSERT_EQUAL_UINT32(440, fakes::filed[0].second.slot[0].out);
  TEST_ASSERT_EQUAL_STRING(" cumulo", fakes::calls.c_str());
  TEST_ASSERT_EQUAL_UINT64(20000, testDaySpent());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_fix650_116_the_limit_notice_says_whether_another_service_answers);
  RUN_TEST(test_figures_survive_a_restart);
  RUN_TEST(test_the_daily_cap_stops_tells_once_and_lifts_at_midnight);
  RUN_TEST(test_a_torn_main_line_recounts_today_and_keeps_the_cap);
  RUN_TEST(test_an_unopenable_file_is_kept_and_the_owners_figure_applies);
  RUN_TEST(test_spend_with_no_clock_counts_once_on_the_day_the_clock_reads);
  RUN_TEST(test_spend_with_no_clock_is_not_carried_into_the_next_day);
  RUN_TEST(test_a_floor_never_counts_the_bill_of_the_moment_twice);
  RUN_TEST(test_a_damaged_day_tail_recounts_today);
  RUN_TEST(test_an_unchanged_owner_figure_wins_at_the_reopen);
  RUN_TEST(test_the_clock_wait_record_is_written_while_unread);
  RUN_TEST(test_a_failed_setter_keeps_an_owed_retry);
  RUN_TEST(test_the_reopen_cadence_holds_for_good);
  RUN_TEST(test_a_turn_and_its_check_are_both_counted);
  RUN_TEST(test_a_check_without_a_readable_answer_files_nothing);
  RUN_TEST(test_a_routed_caption_costs_what_its_upstream_charges);
  RUN_TEST(test_a_picture_is_filed_counted_and_a_call);
  return UNITY_END();
}
