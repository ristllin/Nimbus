// A planned restart leaves the card idle (nimbus/sys/restart_quiesce.h, lane E2-Z58 after E2-Z57's findings): the
// card lock within the bound, then the durable log closed (RAM only from there), then the card unmounted; a lock that
// is never free does not hold the restart past the bound and nothing more touches the card; a held or closed card
// gets no call at all.
#include <unity.h>

#include <string>
#include <vector>

#include "nimbus/sys/restart_quiesce.h"

using nimbus::sys::CardQuiesce;

void setUp() {}
void tearDown() {}

struct FakeCard {
  bool mountedAtBoot = true;
  bool usable = true;
  bool probingUntilLocked = false;   // the latch probes (not usable) until the lock is had: the probe then ends
  bool lockFree = true;
  uint32_t clock = 0;
  std::vector<std::string> ops;
  nimbus::sys::CardQuiesceOps ops_() {
    nimbus::sys::CardQuiesceOps o;
    o.mountedAtBoot = [this] { return mountedAtBoot; };
    o.cardUsable = [this] { return usable; };
    o.tryLock = [this](uint32_t ms) {
      ops.push_back("lock");
      if (probingUntilLocked) usable = true;   // the probe held the lock and finished: the card answers again
      if (lockFree) return true;
      clock += ms;   // waited the whole bound
      return false;
    };
    o.closeFiles = [this] { ops.push_back("close"); };
    o.end = [this] { ops.push_back("end"); };
    return o;
  }
};

static void test_the_lock_then_the_files_then_the_unmount() {
  FakeCard c;
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(c.ops_()) == CardQuiesce::Done);
  TEST_ASSERT_EQUAL(3, (int)c.ops.size());
  TEST_ASSERT_EQUAL_STRING("lock", c.ops[0].c_str());
  TEST_ASSERT_EQUAL_STRING("close", c.ops[1].c_str());
  TEST_ASSERT_EQUAL_STRING("end", c.ops[2].c_str());
}

static void test_a_lock_never_free_ends_at_the_bound_and_touches_nothing_more() {
  FakeCard c;
  c.lockFree = false;
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(c.ops_()) == CardQuiesce::LockBusy);
  TEST_ASSERT_TRUE(c.clock <= nimbus::sys::kCardQuiesceMs);
  TEST_ASSERT_EQUAL(1, (int)c.ops.size());   // no close, no unmount: nothing more written to the card
}

static void test_a_card_that_does_not_answer_gets_no_call() {
  FakeCard c;
  c.usable = false;   // held from boot, or the latch closed
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(c.ops_()) == CardQuiesce::NoCard);
  TEST_ASSERT_EQUAL(1, (int)c.ops.size());   // the lock only: decided under it, no close, no unmount
  FakeCard none;
  none.mountedAtBoot = false;   // no card mounted at boot: nothing at all
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(none.ops_()) == CardQuiesce::NoCard);
  TEST_ASSERT_TRUE(none.ops.empty());
}

// E2-Z58 round 3 (claim 5): the latch probing is the moment the card is initialized again and written; the lock comes
// first, so the probe ends, and the card that answers under the lock is closed and unmounted.
static void test_a_probe_in_flight_is_waited_for_and_the_card_then_closed() {
  FakeCard c;
  c.usable = false;
  c.probingUntilLocked = true;
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(c.ops_()) == CardQuiesce::Done);
  TEST_ASSERT_EQUAL(3, (int)c.ops.size());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_lock_then_the_files_then_the_unmount);
  RUN_TEST(test_a_lock_never_free_ends_at_the_bound_and_touches_nothing_more);
  RUN_TEST(test_a_card_that_does_not_answer_gets_no_call);
  RUN_TEST(test_a_probe_in_flight_is_waited_for_and_the_card_then_closed);
  return UNITY_END();
}
