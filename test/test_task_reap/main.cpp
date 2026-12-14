// test_task_reap - lane E2-M1 part 2: the book of ended worker tasks the main loop deletes (nimbus/task_reap.h).
// A worker never deletes itself (its clean-up overflowed IDLE0's stack: crash c1efeadf); it books itself and parks.
#include <unity.h>

#include "nimbus/task_reap.h"

using nimbus::sys::ReapBook;

static int h[ReapBook::kMax + 2];

void test_a_book_holds_its_bound_and_refuses_more() {
  ReapBook b;
  for (size_t i = 0; i < ReapBook::kMax; ++i) TEST_ASSERT_TRUE(b.add(&h[i]));
  TEST_ASSERT_FALSE(b.add(&h[ReapBook::kMax]));   // full: the worker waits and asks again, never deletes itself
  TEST_ASSERT_EQUAL(ReapBook::kMax, b.size());
}

void test_null_and_a_second_booking_are_refused() {
  ReapBook b;
  TEST_ASSERT_FALSE(b.add(nullptr));
  TEST_ASSERT_TRUE(b.add(&h[0]));
  TEST_ASSERT_FALSE(b.add(&h[0]));
  TEST_ASSERT_EQUAL(1, b.size());
}

void test_remove_keeps_the_others_in_order() {
  ReapBook b;
  for (int i = 0; i < 4; ++i) b.add(&h[i]);
  TEST_ASSERT_TRUE(b.remove(&h[1]));
  TEST_ASSERT_FALSE(b.remove(&h[1]));
  void* out[ReapBook::kMax];
  TEST_ASSERT_EQUAL(3, b.copy(out));
  TEST_ASSERT_EQUAL_PTR(&h[0], out[0]);
  TEST_ASSERT_EQUAL_PTR(&h[2], out[1]);
  TEST_ASSERT_EQUAL_PTR(&h[3], out[2]);
  TEST_ASSERT_TRUE(b.add(&h[1]));   // room again after a removal
}

void test_a_full_book_takes_a_task_again_once_one_is_reaped() {
  ReapBook b;
  for (size_t i = 0; i < ReapBook::kMax; ++i) b.add(&h[i]);
  TEST_ASSERT_TRUE(b.remove(&h[3]));
  TEST_ASSERT_TRUE(b.add(&h[ReapBook::kMax]));
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_book_holds_its_bound_and_refuses_more);
  RUN_TEST(test_null_and_a_second_booking_are_refused);
  RUN_TEST(test_remove_keeps_the_others_in_order);
  RUN_TEST(test_a_full_book_takes_a_task_again_once_one_is_reaped);
  return UNITY_END();
}
