// test_request_memory - lane E2-M1 round 2 (finding E): the memory signal of one provider request is tied to the
// request: failed allocations of the requesting task or the network stack's tasks during it, or internal free under
// the floor for the whole request. Another task's failure, or free under the floor only at the end, is not memory.
#include <unity.h>

#include <cstring>

#include "nimbus/request_memory.h"

using namespace nimbus::heapwatch;

static FailRing ringWith(const char* const* tasks, uint32_t n) {
  FailRing r{};
  for (uint32_t i = 0; i < n; ++i) ringPush(r, FailSample{i, 64, 0x800, 6000, 3000}, tasks[i]);
  return r;
}

void test_the_requesting_task_and_the_network_stack_count() {
  const char* tasks[] = {"sfx", "tg_poll", "tiT", "wifi", "music"};
  const FailRing r = ringWith(tasks, 5);
  TEST_ASSERT_EQUAL_UINT32(3, tiedFails(r, 0, 5, "tg_poll"));
  TEST_ASSERT_EQUAL_UINT32(2, tiedFails(r, 2, 5, "tg_poll"));   // only the ones written during the request
  TEST_ASSERT_EQUAL_UINT32(0, tiedFails(r, 5, 5, "tg_poll"));
}

void test_another_tasks_failure_is_not_this_requests() {
  const char* tasks[] = {"sfx", "music", "async_t"};
  const FailRing r = ringWith(tasks, 3);
  RequestMemoryReading m;
  m.failsBefore = 0;
  m.failsAfter = 3;
  m.tied = tiedFails(r, 0, 3, "tg_poll");
  m.freeBefore = 30000;
  m.freeAfter = 30000;
  m.floor = 12000;
  TEST_ASSERT_EQUAL_UINT32(0, m.tied);
  TEST_ASSERT_FALSE(requestMemoryFailed(m));   // a real outage during a sound cue keeps its fail-over
  m.tied = 1;
  TEST_ASSERT_TRUE(requestMemoryFailed(m));
}

void test_free_must_be_short_for_the_whole_request() {
  RequestMemoryReading m;
  m.floor = 12000;
  m.freeBefore = 30000;
  m.freeAfter = 6000;   // short only at the end: not this request's memory on its own
  TEST_ASSERT_FALSE(requestMemoryFailed(m));
  m.freeBefore = 6500;  // short from the start and still short: the L71 squeeze
  TEST_ASSERT_TRUE(requestMemoryFailed(m));
  m.freeAfter = 12000;  // back at the floor when it returned
  TEST_ASSERT_FALSE(requestMemoryFailed(m));
}

void test_a_burst_longer_than_the_ring_reads_its_newest_records() {
  const char* tasks[] = {"tg_poll", "sfx", "sfx", "sfx", "sfx", "sfx", "sfx", "sfx", "sfx", "sfx"};
  const FailRing r = ringWith(tasks, 10);   // the first (tg_poll) was overwritten
  TEST_ASSERT_EQUAL_UINT32(0, tiedFails(r, 0, 10, "tg_poll"));
  TEST_ASSERT_EQUAL_UINT32(8, tiedFails(r, 0, 10, "sfx"));
}

void test_a_task_name_is_compared_as_the_ring_keeps_it() {
  const char* tasks[] = {"async_tcp"};   // kept as 7 characters
  const FailRing r = ringWith(tasks, 1);
  TEST_ASSERT_EQUAL_UINT32(1, tiedFails(r, 0, 1, "async_tcp"));
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_requesting_task_and_the_network_stack_count);
  RUN_TEST(test_another_tasks_failure_is_not_this_requests);
  RUN_TEST(test_free_must_be_short_for_the_whole_request);
  RUN_TEST(test_a_burst_longer_than_the_ring_reads_its_newest_records);
  RUN_TEST(test_a_task_name_is_compared_as_the_ring_keeps_it);
  return UNITY_END();
}
