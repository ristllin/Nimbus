// The restart line's mark (plain/held_mark.h; lanes E2-Z34, E2-Z40, E2-Z58). Board session eleven: the line went out
// during the same boot, on every poll pass. Board session twelve (run ASH-43): a restart lost a held turn and the line
// did not come. The rule: the mark the last run left is taken at engine start and told once; until then the slot
// keeps it; this boot's own marks are never told in this boot; no random boot id decides anything.
#include <unity.h>

#include <cstring>
#include <string>

#include "nimbus/harness/plain/held_mark.h"

namespace plain = agent::plain;

void setUp() {}
void tearDown() {}

static const plain::HeldMark kNone{};

// One boot as the device runs it: the last run's mark taken at engine start.
struct Boot {
  plain::HeldMark& rtc;
  plain::HeldMark last;
  explicit Boot(plain::HeldMark& r) : rtc(r), last(plain::takeAtBoot(r)) {}
  std::string resident;    // the resident binding's chat ("" none)
  bool residentHeld = false;
  void mark(const char* chat, bool held) {   // noteHeld
    if (resident == chat) residentHeld = held;
    plain::markHeld(rtc, last, chat, held);
  }
  // One poll pass or a message's start, as tellHeldLost: the line when one is due, then the mark is done and the
  // resident's held state is marked again (round 3: the slot is free now).
  int pass() {
    if (plain::heldLostDue(last).empty()) return 0;
    plain::heldLostTold(rtc, last);
    if (!resident.empty()) plain::markHeld(rtc, last, resident, residentHeld);
    return 1;
  }
};

static void zero(plain::HeldMark& m) { std::memset(&m, 0, sizeof m); }

static void test_a_mark_this_boot_set_is_never_told_on_any_pass() {
  plain::HeldMark rtc;
  zero(rtc);
  Boot b(rtc);
  b.mark("1001", true);   // 7 items held for the card (board boot 46)
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(0, lines);
  b.mark("1001", false);   // stored: the mark goes
  TEST_ASSERT_TRUE(rtc.magic != plain::kHeldMagic);
  Boot next(rtc);   // a restart after the store: nothing was lost, no line
  TEST_ASSERT_EQUAL(0, next.pass());
}

static void test_a_mark_the_previous_run_left_is_told_once() {
  plain::HeldMark rtc;
  zero(rtc);
  plain::markHeld(rtc, kNone, "1001", true);   // a restart came before the card took them
  Boot b(rtc);
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(1, lines);
  b.mark("1001", true);   // this boot holds items again: its own mark, never told in this boot
  for (int i = 0; i < 50; ++i) lines += b.pass();
  TEST_ASSERT_EQUAL(1, lines);
  Boot next(rtc);   // the next boot tells that one, once
  int more = 0;
  for (int i = 0; i < 50; ++i) more += next.pass();
  TEST_ASSERT_EQUAL(1, more);
}

// E2-Z40: the last run's mark is not lost to this boot's first turns, held or stored, before it is told; after the
// line, this boot's next mark goes to the slot.
static void test_the_previous_runs_mark_survives_this_boots_first_turns_until_told() {
  plain::HeldMark rtc;
  zero(rtc);
  plain::markHeld(rtc, kNone, "A", true);   // run 1: A's turn held, then a restart
  Boot b(rtc);
  b.resident = "B";
  b.mark("B", true);    // run 2, first drain: the resident chat B's turn is held (the slot keeps A untold)
  b.mark("A", false);   // and A's first turn stored fine
  TEST_ASSERT_EQUAL_STRING("A", plain::heldLostDue(b.last).c_str());
  TEST_ASSERT_EQUAL(1, b.pass());   // the line; B's held turns are marked again at once
  TEST_ASSERT_TRUE(rtc.magic == plain::kHeldMagic && std::string(rtc.chat) == "B");
  Boot next(rtc);
  TEST_ASSERT_EQUAL_STRING("B", plain::heldLostDue(next.last).c_str());
}

// E2-Z58 review C (claims 5 and 10): while the slot still holds the last run's untold mark, this boot's marks leave it
// alone (held or stored), so a line whose send failed is still there after another restart.
static void test_an_untold_mark_survives_this_boots_marks_and_another_restart() {
  plain::HeldMark rtc;
  zero(rtc);
  plain::markHeld(rtc, kNone, "A", true);   // run 1: A held, a restart
  Boot b2(rtc);
  b2.mark("B", true);    // run 2 holds B; the line for A could not be sent yet
  b2.mark("A", false);   // and A's first turn stored
  Boot b3(rtc);          // another restart before the line went out
  TEST_ASSERT_EQUAL_STRING("A", plain::heldLostDue(b3.last).c_str());
}

// E2-Z58 (board twelve, run ASH-43): nothing depends on a random boot id; a crash before the line went out tells it in
// the boot after, once.
static void test_the_line_comes_after_a_restart_even_when_the_boot_id_repeats() {
  plain::HeldMark rtc;
  zero(rtc);
  plain::markHeld(rtc, kNone, "A", true);
  Boot b2(rtc);
  TEST_ASSERT_EQUAL_STRING("A", plain::heldLostDue(b2.last).c_str());
  Boot b3(rtc);
  TEST_ASSERT_EQUAL(1, b3.pass());
  TEST_ASSERT_EQUAL(0, b3.pass());
  Boot b4(rtc);
  TEST_ASSERT_EQUAL(0, b4.pass());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_untold_mark_survives_this_boots_marks_and_another_restart);
  RUN_TEST(test_the_line_comes_after_a_restart_even_when_the_boot_id_repeats);
  RUN_TEST(test_a_mark_this_boot_set_is_never_told_on_any_pass);
  RUN_TEST(test_a_mark_the_previous_run_left_is_told_once);
  RUN_TEST(test_the_previous_runs_mark_survives_this_boots_first_turns_until_told);
  return UNITY_END();
}
