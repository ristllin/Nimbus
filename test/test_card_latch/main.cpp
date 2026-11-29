// The memory-card fault latch (nimbus/sys/card_latch.h, lane E2-Z10): a card that stops
// answering can never block a loop pass past the watchdog or setup past its bound, a
// closed latch is probed at most once a minute, and what the stores hold while it is
// closed is written once it answers again. A fake clock and a fake card drive it: each
// failing call costs the 1.5 s the SD driver spent on the bench (three 500 ms tries).
#include <unity.h>

#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/orch/episodic_log.h"
#include "nimbus/sys/card_latch.h"

using nimbus::card::CardLatch;
namespace card = nimbus::card;

void setUp() { card::resetForTest(); }
void tearDown() {}

// ---- a fake clock and a fake card ------------------------------------------------
static uint32_t g_now = 0;
static uint32_t fakeNow() { return g_now; }
static void fakeSleep(uint32_t ms) { g_now += ms; }

struct FakeCard {
  bool answers = true;
  uint32_t failMs = 1500;   // the bench: every call failed after about 1.5 s
  uint32_t okMs = 2;
  int busCalls = 0;
};
static FakeCard g_card;

static bool cardOp(void*) {
  g_card.busCalls++;
  g_now += g_card.answers ? g_card.okMs : g_card.failMs;
  return g_card.answers;
}
// One card call as the wraps make it: true when it reached the card and succeeded.
static bool cardCall() {
  bool ok = false;
  struct Ctx { bool* ok; } c{&ok};
  const bool ran = card::gate(
      [](void* p) {
        const bool r = cardOp(nullptr);
        *static_cast<Ctx*>(p)->ok = r;
        return r;
      },
      &c, fakeNow, fakeSleep);
  return ran && ok;
}

static void freshCard() {
  g_now = 1000;
  g_card = FakeCard();
  TEST_ASSERT_TRUE(cardCall());   // the card answered at mount
}

// ---- the latch ---------------------------------------------------------------
static void test_closes_after_three_failures_then_refuses_without_the_bus() {
  freshCard();
  g_card.answers = false;
  TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_TRUE(card::usable());
  TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_EQUAL_UINT32(1, card::closures());
  const int bus = g_card.busCalls;
  const uint32_t t = g_now;
  for (int i = 0; i < 500; i++) TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_EQUAL_INT(bus, g_card.busCalls);   // nothing touched the card
  TEST_ASSERT_EQUAL_UINT32(t, g_now);            // and nothing waited
}

static void test_a_success_resets_the_count_and_a_slow_success_counts_as_failed() {
  freshCard();
  g_card.answers = false;
  cardCall();
  cardCall();
  g_card.answers = true;
  TEST_ASSERT_TRUE(cardCall());
  g_card.answers = false;
  cardCall();
  cardCall();
  TEST_ASSERT_TRUE(card::usable());   // never three in a row
  g_card.answers = true;
  g_card.okMs = CardLatch::kSlowMs + 1;   // answers, but past the bound: timed out
  cardCall();
  TEST_ASSERT_FALSE(card::usable());
}

static void test_a_card_that_never_answered_is_absent_not_faulted() {
  g_now = 0;
  g_card = FakeCard();
  g_card.answers = false;
  for (int i = 0; i < 10; i++) cardCall();
  TEST_ASSERT_TRUE(card::usable());   // the absent-card paths handle it; a rescan still works
  TEST_ASSERT_EQUAL_UINT32(0, card::closures());
}

// ---- the probe ---------------------------------------------------------------
static void test_probe_at_most_once_a_minute_and_one_failure_ends_it() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  const uint32_t closedAt = g_now;
  TEST_ASSERT_FALSE(card::probeDue(closedAt + CardLatch::kProbeEveryMs - 1));
  TEST_ASSERT_FALSE(card::beginProbe(closedAt + 30000));
  g_now = closedAt + CardLatch::kProbeEveryMs;
  TEST_ASSERT_TRUE(card::beginProbe(g_now));
  TEST_ASSERT_FALSE(card::usable());   // probing is not usable
  const int bus = g_card.busCalls;
  const uint32_t t0 = g_now;
  // The remount makes many calls: the first failure ends the probe, the rest fail at once.
  for (int i = 0; i < 20; i++) cardCall();
  TEST_ASSERT_EQUAL_INT(bus + 1, g_card.busCalls);
  TEST_ASSERT_EQUAL_UINT32(t0 + 1500, g_now);
  card::endProbe(false, g_now);
  TEST_ASSERT_FALSE(card::probeDue(g_now + CardLatch::kProbeEveryMs - 1));
  TEST_ASSERT_TRUE(card::probeDue(g_now + CardLatch::kProbeEveryMs));
}

static void test_a_probe_that_answers_opens_the_latch() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  g_now += CardLatch::kProbeEveryMs;
  g_card.answers = true;
  TEST_ASSERT_TRUE(card::beginProbe(g_now));
  TEST_ASSERT_TRUE(cardCall());
  TEST_ASSERT_TRUE(cardCall());
  card::endProbe(true, g_now);
  TEST_ASSERT_TRUE(card::usable());
  TEST_ASSERT_TRUE(cardCall());
}

static void test_held_until_restart_never_probes() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  card::holdUntilRestart();
  for (uint32_t t = g_now; t < g_now + 3600u * 1000u; t += 7000) TEST_ASSERT_FALSE(card::probeDue(t));
  TEST_ASSERT_EQUAL_STRING("held", card::stateName());
}

// ---- the time bounds (the bench incident: every call 1.5 s, 120 calls in setup) ----
static void test_time_bounds_setup_and_loop_pass() {
  freshCard();
  g_card.answers = false;
  const uint32_t setupStart = g_now;
  for (int i = 0; i < 120; i++) cardCall();   // setup's card calls (was 180 s)
  const uint32_t setupMs = g_now - setupStart;
  TEST_ASSERT_TRUE_MESSAGE(setupMs <= 10000, "setup spent more than 10 s on a dead card");
  TEST_ASSERT_EQUAL_UINT32(3 * 1500, setupMs);
  // Every later loop pass: captures, the log, the probe write - none waits.
  for (int pass = 0; pass < 100; pass++) {
    const uint32_t p0 = g_now;
    for (int i = 0; i < 8; i++) cardCall();
    TEST_ASSERT_TRUE_MESSAGE(g_now - p0 < 2000, "a loop pass blocked on the card");
  }
}

// The watchdog class: a card that fails from the first call of a pass costs that pass at
// most kFailsToClose calls (4.5 s), under the 8 s task watchdog, however many calls it makes.
static void test_worst_loop_pass_under_the_watchdog() {
  freshCard();
  g_card.answers = false;
  const uint32_t p0 = g_now;
  for (int i = 0; i < 200; i++) cardCall();
  TEST_ASSERT_TRUE(g_now - p0 < 8000);
  TEST_ASSERT_EQUAL_UINT32(CardLatch::kFailsToClose * 1500u, g_now - p0);
}

// ---- the fault seam ------------------------------------------------------------
static void test_inject_fail_and_stall() {
  freshCard();
  card::setInject(card::Inject::Fail);
  const uint32_t t0 = g_now;
  for (int i = 0; i < 3; i++) TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_EQUAL_UINT32(t0, g_now);   // fail at once
  TEST_ASSERT_EQUAL_INT(1, g_card.busCalls);   // the card itself was never asked
  TEST_ASSERT_FALSE(card::usable());

  card::resetForTest();
  freshCard();
  card::setInject(card::Inject::Stall);
  const uint32_t t1 = g_now;
  for (int i = 0; i < 50; i++) TEST_ASSERT_FALSE(cardCall());
  TEST_ASSERT_EQUAL_UINT32(3 * card::kStallMs, g_now - t1);   // three stalls, then the latch
  TEST_ASSERT_FALSE(card::usable());
}

// ---- held rows are written once the card answers again ---------------------------
// The history log over a card whose appends pass the latch: rows captured while the card
// is gone cost no time, stay held in order, and land on the card after the probe opens it.
struct LatchedFs : nimbus::orch::EpiFs {
  std::vector<std::pair<std::string, std::string>> files;
  std::string* find(const std::string& p) {
    for (auto& f : files)
      if (f.first == p) return &f.second;
    return nullptr;
  }
  long append(const std::string& path, const std::string& bytes) override {
    if (!cardCall()) return -1;
    std::string* f = find(path);
    if (!f) { files.push_back({path, ""}); f = &files.back().second; }
    const long off = (long)f->size();
    *f += bytes;
    return off;
  }
  std::string readAll(const std::string& path) const override {
    for (const auto& f : files)
      if (f.first == path) return f.second;
    return "";
  }
  std::string readRange(const std::string& path, long off, long len) const override {
    const std::string a = readAll(path);
    if (off < 0 || (size_t)off >= a.size()) return "";
    return a.substr((size_t)off, (size_t)len);
  }
  long size(const std::string& path) const override { return (long)readAll(path).size(); }
  std::vector<std::string> list(const std::string&) const override { return {}; }
  bool remove(const std::string&) override { return true; }
  bool exists(const std::string& path) const override { return !readAll(path).empty(); }
};

static void test_held_rows_written_after_the_card_answers() {
  freshCard();
  LatchedFs fs;
  nimbus::orch::AppendLogEpisodicStore log(fs, "/mem/epi");
  g_card.answers = false;
  const uint32_t t0 = g_now;
  for (int i = 0; i < 40; i++) {
    nimbus::orch::EpisodicMessage m;
    m.id = "m" + std::to_string(1000 + i);
    m.sessionId = "s";
    m.tsHours = 490000;
    m.role = "user";
    m.text = "row " + std::to_string(i);
    log.addMessage(m);
  }
  TEST_ASSERT_TRUE_MESSAGE(g_now - t0 <= 3 * 1500u, "captures blocked on the card");
  TEST_ASSERT_EQUAL_INT(40, log.heldCount());
  TEST_ASSERT_EQUAL_INT(0, log.heldDropped());
  // The card answers again: the probe (the memory system's remount) opens the latch.
  g_card.answers = true;
  g_now += CardLatch::kProbeEveryMs;
  TEST_ASSERT_TRUE(card::beginProbe(g_now));
  TEST_ASSERT_TRUE(cardCall());
  card::endProbe(true, g_now);
  int written = 0;
  while (log.heldCount() > 0) {
    const int n = log.flushHeld(32);
    TEST_ASSERT_TRUE(n > 0);
    written += n;
  }
  TEST_ASSERT_EQUAL_INT(40, written);
  const std::string day = fs.files.empty() ? "" : fs.files.front().second;
  TEST_ASSERT_TRUE(day.find("row 0") != std::string::npos);
  TEST_ASSERT_TRUE(day.find("row 39") != std::string::npos);
  TEST_ASSERT_TRUE(day.find("row 0") < day.find("row 39"));   // arrival order kept
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_closes_after_three_failures_then_refuses_without_the_bus);
  RUN_TEST(test_a_success_resets_the_count_and_a_slow_success_counts_as_failed);
  RUN_TEST(test_a_card_that_never_answered_is_absent_not_faulted);
  RUN_TEST(test_probe_at_most_once_a_minute_and_one_failure_ends_it);
  RUN_TEST(test_a_probe_that_answers_opens_the_latch);
  RUN_TEST(test_held_until_restart_never_probes);
  RUN_TEST(test_time_bounds_setup_and_loop_pass);
  RUN_TEST(test_worst_loop_pass_under_the_watchdog);
  RUN_TEST(test_inject_fail_and_stall);
  RUN_TEST(test_held_rows_written_after_the_card_answers);
  return UNITY_END();
}
