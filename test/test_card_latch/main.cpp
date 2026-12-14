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
  g_now += CardLatch::kWindowMs;   // past the window: only the consecutive count could close it
  g_card.answers = false;
  cardCall();
  cardCall();
  TEST_ASSERT_TRUE(card::usable());   // never three in a row, never three in the window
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

// Lane E2-F1 (ruling 216 item 5): a card that answered, then a rescan of an emptied slot: no card answered since the
// rescan, so Format card reads "no SD card", not "does not open"; this boot's answered() (failure counting) stays.
static void test_a_rescan_of_an_emptied_slot_forgets_the_card() {
  freshCard();
  TEST_ASSERT_TRUE(card::snapshot().answeredSinceRescan());
  card::rescanStarts();
  g_card.answers = false;   // the slot is empty now
  cardCall();
  TEST_ASSERT_FALSE(card::snapshot().answeredSinceRescan());
  TEST_ASSERT_TRUE(card::snapshot().answered());
  card::rescanStarts();
  g_card.answers = true;    // a card is put back and answers
  TEST_ASSERT_TRUE(cardCall());
  TEST_ASSERT_TRUE(card::snapshot().answeredSinceRescan());
}

// ---- the probe ---------------------------------------------------------------
static void test_probe_not_before_its_slot_and_one_failure_ends_it() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  const uint32_t closedAt = g_now;
  TEST_ASSERT_FALSE(card::probeDue(closedAt + 4999));
  TEST_ASSERT_FALSE(card::beginProbe(closedAt + 4000));
  g_now = closedAt + 5000;
  TEST_ASSERT_TRUE(card::beginProbe(g_now));
  TEST_ASSERT_FALSE(card::usable());   // probing is not usable
  const int bus = g_card.busCalls;
  const uint32_t t0 = g_now;
  // The remount makes many calls: the first failure ends the probe, the rest fail at once.
  for (int i = 0; i < 20; i++) cardCall();
  TEST_ASSERT_EQUAL_INT(bus + 1, g_card.busCalls);
  TEST_ASSERT_EQUAL_UINT32(t0 + 1500, g_now);
  card::endProbe(false, g_now);
  TEST_ASSERT_FALSE(card::probeDue(g_now + 9999));
  TEST_ASSERT_TRUE(card::probeDue(g_now + 10000));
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

// ---- failures mixed with successes (coordinator follow-up 1) ----------------------
// Six failures of 1.5 s with successes between them were 9 s in one pass: three failures
// inside kWindowMs close the latch whatever lies between them.
static void test_three_failures_in_the_window_close_even_with_successes_between() {
  freshCard();
  const uint32_t p0 = g_now;
  for (int i = 0; i < 6; i++) {
    g_card.answers = false;
    cardCall();
    g_card.answers = true;
    cardCall();
  }
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_TRUE_MESSAGE(g_now - p0 <= 3 * 1500u + 3 * 2u, "a mixed pass spent more than 4.5 s");
}

// Failures spread wider than the window, each followed by a success, are a card that
// works: the latch stays open (a slow day, not a dead card).
static void test_failures_spread_past_the_window_keep_it_open() {
  freshCard();
  for (int i = 0; i < 10; i++) {
    g_card.answers = false;
    cardCall();
    g_card.answers = true;
    cardCall();
    g_now += CardLatch::kWindowMs;   // the next failure is outside the window
  }
  TEST_ASSERT_TRUE(card::usable());
}

// ---- the probe backs off (coordinator follow-up 2) --------------------------------
// A card pulled and put back is found again within seconds: probes 5, 10, 20, 40 s apart,
// then once a minute for a card that stays dead.
static void test_probe_backs_off_5_10_20_40_then_60() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  const uint32_t gaps[] = {5000, 10000, 20000, 40000, 60000, 60000, 60000};
  for (uint32_t gap : gaps) {
    const uint32_t from = g_now;
    TEST_ASSERT_FALSE(card::probeDue(from + gap - 1));
    TEST_ASSERT_TRUE(card::probeDue(from + gap));
    g_now = from + gap;
    TEST_ASSERT_TRUE(card::beginProbe(g_now));
    cardCall();   // fails: closes again and costs one 1.5 s call
    card::endProbe(false, g_now);
  }
}

// A re-inserted card is back at the first probe, and the next outage starts the schedule
// again at 5 s.
static void test_reinserted_card_back_within_seconds_and_schedule_restarts() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  g_card.answers = true;
  g_now += 5000;
  TEST_ASSERT_TRUE(card::beginProbe(g_now));
  TEST_ASSERT_TRUE(cardCall());
  card::endProbe(true, g_now);
  TEST_ASSERT_TRUE(card::usable());
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  TEST_ASSERT_FALSE(card::probeDue(g_now + 4999));
  TEST_ASSERT_TRUE(card::probeDue(g_now + 5000));
}

// The Rescan SD button probes at once, whatever the schedule (never while held).
static void test_rescan_probes_at_once() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  TEST_ASSERT_FALSE(card::probeDue(g_now));
  TEST_ASSERT_TRUE(card::beginProbe(g_now, /*now=*/true));
  card::endProbe(false, g_now);
  card::holdUntilRestart();
  TEST_ASSERT_FALSE(card::beginProbe(g_now, /*now=*/true));
}

// Dead-card cost: each gap runs from the end of the last failed probe (1.5 s each), so the
// probes start about 5, 16.5 and 38 s after the latch closes (three 1.5 s calls in the first
// minute), the fourth about 80 s, then one a minute (one 1.5 s call a minute, steady state).
static void test_dead_card_cost_per_minute() {
  freshCard();
  g_card.answers = false;
  for (int i = 0; i < 3; i++) cardCall();
  const uint32_t closed = g_now;
  std::vector<uint32_t> at;
  for (uint32_t t = closed; t < closed + 10u * 60u * 1000u; t += 250) {
    if (!card::probeDue(t)) continue;
    g_now = t;
    card::beginProbe(t);
    cardCall();
    card::endProbe(false, g_now);
    at.push_back(t - closed);
    t = g_now;
  }
  TEST_ASSERT_TRUE(at.size() >= 6);
  TEST_ASSERT_EQUAL_UINT32(5000, at[0]);
  TEST_ASSERT_TRUE(at[1] >= 15000 && at[1] < 17000);
  TEST_ASSERT_TRUE(at[2] >= 35000 && at[2] < 40000);
  TEST_ASSERT_TRUE(at[3] >= 75000);   // the fourth falls outside the first minute
  for (size_t i = 5; i < at.size(); i++) TEST_ASSERT_TRUE(at[i] - at[i - 1] >= 60000);
}

// Lane E2-Z73 round 3: a card that is really gone still closes the latch (three failures), its epoch does not move
// while probes fail, and it moves once when a probe answers (the store then forgets its bad spans).
static void test_e2z73_r3_a_gone_card_still_closes_and_the_epoch_moves_only_on_a_reopen() {
  nimbus::card::CardLatch l;
  l.note(true, 5, 0);   // the card answered once
  for (uint32_t t = 1; t <= 3; ++t) l.note(false, 5, t * 100);
  TEST_ASSERT_FALSE(l.usable());
  TEST_ASSERT_EQUAL(0u, l.epoch());
  TEST_ASSERT_TRUE(l.beginProbe(10000));
  l.endProbe(false, 10001);   // still gone
  TEST_ASSERT_FALSE(l.usable());
  TEST_ASSERT_EQUAL(0u, l.epoch());
  TEST_ASSERT_TRUE(l.beginProbe(30000));
  l.endProbe(true, 30001);    // it answers
  TEST_ASSERT_TRUE(l.usable());
  TEST_ASSERT_EQUAL(1u, l.epoch());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_closes_after_three_failures_then_refuses_without_the_bus);
  RUN_TEST(test_a_success_resets_the_count_and_a_slow_success_counts_as_failed);
  RUN_TEST(test_a_card_that_never_answered_is_absent_not_faulted);
  RUN_TEST(test_a_rescan_of_an_emptied_slot_forgets_the_card);
  RUN_TEST(test_probe_not_before_its_slot_and_one_failure_ends_it);
  RUN_TEST(test_a_probe_that_answers_opens_the_latch);
  RUN_TEST(test_held_until_restart_never_probes);
  RUN_TEST(test_time_bounds_setup_and_loop_pass);
  RUN_TEST(test_worst_loop_pass_under_the_watchdog);
  RUN_TEST(test_inject_fail_and_stall);
  RUN_TEST(test_held_rows_written_after_the_card_answers);
  RUN_TEST(test_three_failures_in_the_window_close_even_with_successes_between);
  RUN_TEST(test_failures_spread_past_the_window_keep_it_open);
  RUN_TEST(test_probe_backs_off_5_10_20_40_then_60);
  RUN_TEST(test_reinserted_card_back_within_seconds_and_schedule_restarts);
  RUN_TEST(test_rescan_probes_at_once);
  RUN_TEST(test_dead_card_cost_per_minute);
  RUN_TEST(test_e2z73_r3_a_gone_card_still_closes_and_the_epoch_moves_only_on_a_reopen);
  return UNITY_END();
}
