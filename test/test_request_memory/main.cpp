// test_request_memory - lane E2-M1 rounds 2 and 3 (finding E, C): the memory signal of one provider request is tied to
// the request: failed allocations of the requesting task or the network stack's tasks during it (counted by the
// device's allocation hook while the request is open), or internal free under the floor for the whole request.
// Another task's failure (not counted as tied), or free under the floor only at the end, is not memory.
#include <unity.h>

#include "nimbus/request_memory.h"

using namespace nimbus::heapwatch;

static RequestMemoryReading reading(uint32_t tied, uint32_t before, uint32_t after) {
  RequestMemoryReading m;
  m.failsBefore = 10;
  m.failsAfter = 25;   // the device-wide count moved: other tasks failed too; it decides nothing
  m.tied = tied;
  m.freeBefore = before;
  m.freeAfter = after;
  m.floor = 12000;
  return m;
}

void test_another_tasks_failure_is_not_this_requests() {
  TEST_ASSERT_FALSE(requestMemoryFailed(reading(0, 30000, 30000)));   // a real outage during a sound cue keeps its fail-over
  TEST_ASSERT_TRUE(requestMemoryFailed(reading(1, 30000, 30000)));    // one failure of this request is enough
}

void test_free_must_be_short_for_the_whole_request() {
  TEST_ASSERT_FALSE(requestMemoryFailed(reading(0, 30000, 6000)));   // short only at the end
  TEST_ASSERT_FALSE(requestMemoryFailed(reading(0, 6000, 30000)));   // short only at the start
  TEST_ASSERT_TRUE(requestMemoryFailed(reading(0, 6500, 6400)));     // the L71 squeeze
  TEST_ASSERT_FALSE(requestMemoryFailed(reading(0, 12000, 12000)));  // at the floor is not under it
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_another_tasks_failure_is_not_this_requests);
  RUN_TEST(test_free_must_be_short_for_the_whole_request);
  return UNITY_END();
}
