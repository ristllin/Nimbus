// The restart line's mark (plain/held_mark.h, lane E2-Z34 item 2). Board session eleven: the device told the
// person "The device restarted before the card stored the last exchange" during the same boot, on every poll
// pass, with no restart. A mark this boot set is never told; a mark the previous run left is told once.
#include <unity.h>

#include <cstring>
#include <string>

#include "nimbus/harness/plain/held_mark.h"

namespace plain = agent::plain;

void setUp() {}
void tearDown() {}

// One poll pass as the device runs it: the line when one is due, then the mark is done.
static int pass(plain::HeldMark& m, uint32_t boot, bool& told) {
  const std::string chat = plain::heldLostDue(m, boot, told);
  if (chat.empty()) return 0;
  told = true;
  plain::heldLostTold(m, boot);
  return 1;
}

static void test_a_mark_this_boot_set_is_never_told_on_any_pass() {
  plain::HeldMark m;
  std::memset(&m, 0, sizeof m);
  bool told = false;
  plain::markHeld(m, 46, "1001", true);   // 7 items held for the card (board boot 46)
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += pass(m, 46, told);
  TEST_ASSERT_EQUAL(0, lines);
  plain::markHeld(m, 46, "1001", false);   // stored: the mark goes
  TEST_ASSERT_TRUE(m.magic != plain::kHeldMagic);
}

static void test_a_mark_the_previous_run_left_is_told_once() {
  plain::HeldMark m;
  std::memset(&m, 0, sizeof m);
  plain::markHeld(m, 45, "1001", true);   // a restart came before the card took them
  bool told = false;
  int lines = 0;
  for (int i = 0; i < 50; ++i) lines += pass(m, 46, told);
  TEST_ASSERT_EQUAL(1, lines);
  // This boot holds items again: its own mark is set and still never told in this boot.
  plain::markHeld(m, 46, "1001", true);
  for (int i = 0; i < 50; ++i) lines += pass(m, 46, told);
  TEST_ASSERT_EQUAL(1, lines);
  // The next boot tells that one, once.
  bool told2 = false;
  int next = 0;
  for (int i = 0; i < 50; ++i) next += pass(m, 47, told2);
  TEST_ASSERT_EQUAL(1, next);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_mark_this_boot_set_is_never_told_on_any_pass);
  RUN_TEST(test_a_mark_the_previous_run_left_is_told_once);
  return UNITY_END();
}
