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
#include <utility>
#include <vector>

#include <unistd.h>   // getpid: one test directory per run

#include "../../src/agent/spend_ceiling_store.cpp"

// ---- the device's other modules, as this store calls them ------------------------------------------------------

namespace fakes {
uint64_t todayMicro = 0;   // the usage ledger's estimate of today
uint64_t monthMicro = 0;   // ... of this month
bool history = false;
bool writeFails = false;
}  // namespace fakes

namespace agent {
namespace store {
String customBase() { return String(); }
String customKey() { return String(); }
String resolvedOrchHost() { return String(); }
String orchModel(const String&) { return String(); }
String telegramToken() { return String("token"); }
uint64_t priceSpendMicro(const nimbus::orch::TurnSpend&) { return 0; }
void recordSideSpend(const nimbus::orch::TurnSpend&, const char*) {}
size_t priceSpendParts(const nimbus::orch::TurnSpend&, agent::spend::Part*, size_t) { return 0; }
void providerCapRules(std::vector<nimbus::orch::CapRule>&) {}
void providerPeriodSeeds(std::vector<std::pair<std::string, uint64_t>>&) {}
uint64_t todayMicro() { return fakes::todayMicro; }
bool usageHasHistory() { return fakes::history; }
uint64_t monthToDateMicro() { return fakes::monthMicro; }
}  // namespace store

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
  fakes::writeFails = false;
  testSetClock(kDay1);
  testRestart();
}

void tearDown() {
  std::error_code ec;
  std::filesystem::remove_all(LittleFS.root, ec);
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

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_figures_survive_a_restart);
  RUN_TEST(test_the_daily_cap_stops_tells_once_and_lifts_at_midnight);
  RUN_TEST(test_a_torn_main_line_recounts_today_and_keeps_the_cap);
  RUN_TEST(test_an_unopenable_file_is_kept_and_the_owners_figure_applies);
  RUN_TEST(test_spend_with_no_clock_counts_once_on_the_day_the_clock_reads);
  RUN_TEST(test_spend_with_no_clock_is_not_carried_into_the_next_day);
  RUN_TEST(test_a_damaged_day_tail_recounts_today);
  RUN_TEST(test_an_unchanged_owner_figure_wins_at_the_reopen);
  RUN_TEST(test_the_clock_wait_record_is_written_while_unread);
  RUN_TEST(test_a_failed_setter_keeps_an_owed_retry);
  RUN_TEST(test_the_reopen_cadence_holds_for_good);
  return UNITY_END();
}
