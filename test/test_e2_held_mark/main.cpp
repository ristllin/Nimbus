// The restart line's mark (plain/held_mark.h; lanes E2-Z34, E2-Z40, E2-Z58). Board session eleven: the line went out
// during the same boot, on every poll pass. Board session twelve (run ASH-43): a restart lost a held turn and the line
// did not come. The rule: the mark the last run left is taken at engine start and told once; this boot's own marks
// are never told in this boot; no random boot id decides anything.
#include <unity.h>

#include <cstring>
#include <string>

#include "nimbus/harness/plain/held_mark.h"

namespace plain = agent::plain;

void setUp() {}
void tearDown() {}

// One boot as the device runs it: the last run's mark taken at engine start.
struct Boot {
  plain::HeldMark& rtc;
  plain::HeldMark last;
  explicit Boot(plain::HeldMark& r) : rtc(r), last(plain::takeAtBoot(r)) {}
  // One poll pass or a message's start: the line when one is due, then the mark is done.
  int pass() {
    if (plain::heldLostDue(last).empty()) return 0;
    plain::heldLostTold(rtc, last);
    return 1;
  }
};

static void test_a_mark_this_boot_set_is_never_told_on_any_pass() {
  plain::HeldMark rtc;
  std::memset(&rtc, 0, sizeof rtc);
  Boot b(rtc);
  plain::markHeld(rtc, "1001", true);   // 7 items held for the card (board boot 46)
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(0, lines);
  plain::markHeld(rtc, "1001", false);   // stored: the mark goes
  TEST_ASSERT_TRUE(rtc.magic != plain::kHeldMagic);
  Boot next(rtc);   // a restart after the store: nothing was lost, no line
  TEST_ASSERT_EQUAL(0, next.pass());
}

static void test_a_mark_the_previous_run_left_is_told_once() {
  plain::HeldMark rtc;
  std::memset(&rtc, 0, sizeof rtc);
  plain::markHeld(rtc, "1001", true);   // a restart came before the card took them
  Boot b(rtc);
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(1, lines);
  plain::markHeld(rtc, "1001", true);   // this boot holds items again: its own mark, never told in this boot
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(1, lines);
  Boot next(rtc);   // the next boot tells that one, once
  int more = 0;
  for (int i = 0; i < 50; ++i) more += next.pass();
  TEST_ASSERT_EQUAL(1, more);
}

// E2-Z40: the last run's mark is not lost to this boot's first turns, held or stored, before it is told.
static void test_the_previous_runs_mark_survives_this_boots_first_turns_until_told() {
  plain::HeldMark rtc;
  std::memset(&rtc, 0, sizeof rtc);
  plain::markHeld(rtc, "A", true);   // run 1: A's turn held, then a restart
  Boot b(rtc);
  plain::markHeld(rtc, "B", true);    // run 2, first drain: another chat's turn is held
  plain::markHeld(rtc, "A", false);   // and A's first turn stored fine
  TEST_ASSERT_EQUAL_STRING("A", plain::heldLostDue(b.last).c_str());
  TEST_ASSERT_EQUAL(1, b.pass());
  TEST_ASSERT_TRUE(rtc.magic == plain::kHeldMagic && std::string(rtc.chat) == "B");   // B's own mark stays
  Boot next(rtc);
  TEST_ASSERT_EQUAL_STRING("B", plain::heldLostDue(next.last).c_str());   // and B is told after the next restart
}

// The same chat held again in this boot before the last run's line went out: telling the old one keeps the new one.
static void test_the_same_chat_held_again_before_the_line_keeps_this_boots_mark() {
  plain::HeldMark rtc;
  std::memset(&rtc, 0, sizeof rtc);
  plain::markHeld(rtc, "A", true);
  Boot b(rtc);
  plain::markHeld(rtc, "A", true);   // boot 2 holds A again before its line went out
  TEST_ASSERT_EQUAL(1, b.pass());
  TEST_ASSERT_TRUE(rtc.magic == plain::kHeldMagic);   // this boot's mark stays for the next restart
  Boot next(rtc);
  TEST_ASSERT_EQUAL(1, next.pass());
}

// E2-Z58 (board twelve, run ASH-43): nothing depends on a random boot id. Two restarts in a row with a mark: each
// next boot tells the mark the run before it left, once, however the ids would have come out.
static void test_the_line_comes_after_a_restart_even_when_the_boot_id_repeats() {
  plain::HeldMark rtc;
  std::memset(&rtc, 0, sizeof rtc);
  plain::markHeld(rtc, "A", true);
  Boot b2(rtc);
  TEST_ASSERT_EQUAL_STRING("A", plain::heldLostDue(b2.last).c_str());
  // A restart before the line went out (a crash in boot 2 before its first message): boot 3 still tells A, once.
  Boot b3(rtc);
  TEST_ASSERT_EQUAL(1, b3.pass());
  TEST_ASSERT_EQUAL(0, b3.pass());
  Boot b4(rtc);
  TEST_ASSERT_EQUAL(0, b4.pass());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_line_comes_after_a_restart_even_when_the_boot_id_repeats);
  RUN_TEST(test_a_mark_this_boot_set_is_never_told_on_any_pass);
  RUN_TEST(test_a_mark_the_previous_run_left_is_told_once);
  RUN_TEST(test_the_previous_runs_mark_survives_this_boots_first_turns_until_told);
  RUN_TEST(test_the_same_chat_held_again_before_the_line_keeps_this_boots_mark);
  return UNITY_END();
}
