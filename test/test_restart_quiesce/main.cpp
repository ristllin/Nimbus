// A planned restart leaves the card idle and tears nothing down (nimbus/sys/restart_quiesce.h; lanes E2-Z58, E2-Z63).
// Board thirteen (R3-2): the sound task was inside FatFs reading the card with no card lock when the restart's card
// step unmounted the card, and the driver's entry was gone under it (a panic in a planned restart). The step now:
// the card lock (bounded); if had, the durable log closed; then, lock had or not, the card gate STOPPED (every later
// call refused at once, as a closed latch refuses) and the calls in flight awaited, all inside 3 s; no unmount.
#include <unity.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "nimbus/sys/card_latch.h"
#include "nimbus/sys/restart_quiesce.h"

using nimbus::sys::CardQuiesce;
namespace card = nimbus::card;

void setUp() { card::resetForTest(); }
void tearDown() {}

namespace {
uint32_t realNow() {
  using namespace std::chrono;
  return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
void realSleep(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// The step as the device wires it, around the real gate, with a fake lock and log.
struct Step {
  bool mountedAtBoot = true;
  bool lockFree = true;
  std::vector<std::string> ops;
  nimbus::sys::CardQuiesceOps ops_() {
    nimbus::sys::CardQuiesceOps o;
    o.mountedAtBoot = [this] { return mountedAtBoot; };
    o.cardUsable = [] { return card::usable(); };
    o.tryLock = [this](uint32_t ms) {
      ops.push_back("lock");
      if (lockFree) return true;
      realSleep(ms);   // waited its share of the bound
      return false;
    };
    o.closeFiles = [this] { ops.push_back("close"); };
    o.stopGate = [this] {
      ops.push_back("stop");
      card::stop();
    };
    o.waitIdle = [this](uint32_t ms) {
      ops.push_back("wait");
      return card::waitIdle(ms, realNow, realSleep);
    };
    o.now = realNow;
    return o;
  }
};

// A fake driver: each call takes `callMs`; `hang` keeps a call inside until it is cleared.
std::atomic<int> g_driverCalls{0};
std::atomic<int> g_callsAfterStep{0};
std::atomic<bool> g_stepDone{false};
std::atomic<bool> g_hang{false};
std::atomic<bool> g_released{false};   // the device's end(): never called now

bool driverRead(void*) {
  ++g_driverCalls;
  if (g_stepDone.load()) ++g_callsAfterStep;
  realSleep(5);
  while (g_hang.load()) realSleep(5);
  return true;
}

void answerOnce() {   // the card answered at mount
  TEST_ASSERT_TRUE(card::gate(driverRead, nullptr, realNow, realSleep));
}
}  // namespace

// A second task reads through the gate in a loop while the step runs: the call in flight ends before the step
// returns, no call reaches the driver after it, nothing is released.
static void test_a_reader_in_flight_ends_first_and_none_reaches_the_driver_after() {
  answerOnce();
  g_driverCalls = 0;
  g_callsAfterStep = 0;
  g_stepDone = false;
  std::atomic<bool> run{true};
  std::atomic<int> refused{0};
  std::thread reader([&] {
    while (run.load())
      if (!card::gate(driverRead, nullptr, realNow, realSleep)) ++refused;   // the error a caller sees
  });
  realSleep(30);
  Step s;
  const uint32_t t0 = realNow();
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(s.ops_()) == CardQuiesce::Done);
  g_stepDone = true;
  TEST_ASSERT_EQUAL_UINT32(0, card::inFlight());
  TEST_ASSERT_TRUE(realNow() - t0 < nimbus::sys::kCardQuiesceMs);
  realSleep(30);
  run = false;
  reader.join();
  TEST_ASSERT_EQUAL(0, g_callsAfterStep.load());
  TEST_ASSERT_TRUE(refused.load() > 0);
  TEST_ASSERT_TRUE(g_driverCalls.load() > 0);
  TEST_ASSERT_FALSE(g_released.load());
  TEST_ASSERT_TRUE(card::stopped() && !card::usable());
  TEST_ASSERT_EQUAL(4, (int)s.ops.size());   // lock, close, stop, wait: no unmount
  TEST_ASSERT_EQUAL_STRING("lock", s.ops[0].c_str());
  TEST_ASSERT_EQUAL_STRING("close", s.ops[1].c_str());
  TEST_ASSERT_EQUAL_STRING("stop", s.ops[2].c_str());
  TEST_ASSERT_EQUAL_STRING("wait", s.ops[3].c_str());
  // No probe reopens a stopped gate.
  TEST_ASSERT_FALSE(card::beginProbe(realNow() + 10u * 60u * 1000u, /*now=*/true));
}

// A call that never ends: the step still returns inside the bound (the restart goes ahead).
static void test_a_call_that_never_ends_does_not_hold_the_step_past_the_bound() {
  answerOnce();
  g_hang = true;
  std::thread stuck([] { (void)card::gate(driverRead, nullptr, realNow, realSleep); });
  realSleep(30);
  Step s;
  const uint32_t t0 = realNow();
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(s.ops_()) == CardQuiesce::InFlight);
  const uint32_t took = realNow() - t0;
  TEST_ASSERT_TRUE_MESSAGE(took <= nimbus::sys::kCardQuiesceMs + 200, "the step outlived its bound");
  g_hang = false;
  stuck.join();
}

// The lock busy: no log close, but the gate still stops and the calls in flight are awaited.
static void test_lock_busy_still_stops_the_gate_and_waits() {
  answerOnce();
  Step s;
  s.lockFree = false;
  const uint32_t t0 = realNow();
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(s.ops_(), 600) == CardQuiesce::LockBusy);
  TEST_ASSERT_TRUE(realNow() - t0 <= 600 + 200);
  TEST_ASSERT_EQUAL(3, (int)s.ops.size());   // lock, stop, wait
  TEST_ASSERT_EQUAL_STRING("stop", s.ops[1].c_str());
  TEST_ASSERT_TRUE(card::stopped());
  TEST_ASSERT_FALSE(card::gate(driverRead, nullptr, realNow, realSleep));
}

// No card at boot: nothing at all. A card not usable under the lock (held, closed): no log close, the gate stopped.
static void test_no_card_nothing_and_a_card_not_answering_only_stopped() {
  Step none;
  none.mountedAtBoot = false;
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(none.ops_()) == CardQuiesce::NoCard);
  TEST_ASSERT_TRUE(none.ops.empty());
  card::resetForTest();
  answerOnce();
  card::setInject(card::Inject::Fail);
  for (int i = 0; i < 3; ++i) (void)card::gate(driverRead, nullptr, realNow, realSleep);   // the latch closes
  card::setInject(card::Inject::Off);
  TEST_ASSERT_FALSE(card::usable());
  Step s;
  TEST_ASSERT_TRUE(nimbus::sys::quiesceCard(s.ops_()) == CardQuiesce::Done);
  for (const auto& op : s.ops) TEST_ASSERT_TRUE(op != "close");
  TEST_ASSERT_TRUE(card::stopped());
}

// Round two (claims 1, 3, 7): the lock holder keeps writing the card for longer than the bound (a media copy holds the
// lock for seconds). The lock wait leaves a reserve of the bound for the drain, so its call in flight still ends before
// the step returns: lock-busy, nothing in flight, no driver call after the stop. The total stays 3 s.
static void test_a_lock_holder_writing_past_the_bound_is_drained_inside_it() {
  answerOnce();
  g_callsAfterStep = 0;
  g_stepDone = false;
  std::atomic<bool> holderRuns{true};
  std::thread holder([&] {   // holds the card lock and loops gated card calls of about 20 ms
    const uint32_t t0 = realNow();
    while (holderRuns.load() && realNow() - t0 < 6000)
      (void)card::gate([](void*) { ++g_driverCalls; if (g_stepDone.load()) ++g_callsAfterStep; realSleep(20); return true; },
                       nullptr, realNow, realSleep);
  });
  realSleep(30);
  Step s;
  s.lockFree = false;   // the holder has the lock for the whole bound
  const uint32_t t0 = realNow();
  const CardQuiesce r = nimbus::sys::quiesceCard(s.ops_());
  g_stepDone = true;
  const uint32_t took = realNow() - t0;
  TEST_ASSERT_TRUE_MESSAGE(r == CardQuiesce::LockBusy, "the call in flight did not end inside the bound");
  TEST_ASSERT_EQUAL_UINT32(0, card::inFlight());
  TEST_ASSERT_TRUE(took <= nimbus::sys::kCardQuiesceMs + 200);
  realSleep(60);
  holderRuns = false;
  holder.join();
  TEST_ASSERT_EQUAL(0, g_callsAfterStep.load());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_reader_in_flight_ends_first_and_none_reaches_the_driver_after);
  RUN_TEST(test_a_call_that_never_ends_does_not_hold_the_step_past_the_bound);
  RUN_TEST(test_lock_busy_still_stops_the_gate_and_waits);
  RUN_TEST(test_a_lock_holder_writing_past_the_bound_is_drained_inside_it);
  RUN_TEST(test_no_card_nothing_and_a_card_not_answering_only_stopped);
  return UNITY_END();
}
