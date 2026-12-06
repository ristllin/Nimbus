// Lane E2-Z57: the card recovery of SPI-card boards (nimbus/sys/card_recovery.h) on the card latch
// (nimbus/sys/card_latch.h), with a fake clock and a fake card that behaves like the bench's no-name card: after a
// write it accepted, every read fails (1,500 ms: the driver's three waits) until it is initialized again.
#include <unity.h>

#include <cstdint>

#include "nimbus/sys/card_latch.h"
#include "nimbus/sys/card_recovery.h"

namespace card = nimbus::card;

static uint32_t g_now = 0;
static uint32_t fakeNow() { return g_now; }
static void fakeSleep(uint32_t ms) { g_now += ms; }

// The card: answers (or not), wedges after a write (or not), the hand init ready again (or not).
struct FakeCard {
  card::WedgeSeam wedge;
  bool gone = false;
  bool initWorks = true;
  bool writeFails = false;
  bool retryFails = false;   // the card goes silent again: every read fails while the hand init still passes
  uint32_t initMs = 3;   // a hand init's time (455: at its bounds, the watchdog sums)
  int reads = 0, writes = 0, inits = 0;
  bool read() {
    reads++;
    if (gone || retryFails || wedge.readFails()) {
      g_now += 1500;
      return false;
    }
    g_now += 2;
    return true;
  }
  bool write() {
    writes++;
    g_now += 3;
    if (gone || writeFails) return false;
    wedge.afterWrite(true);
    return true;
  }
  bool init() {
    inits++;
    g_now += initMs;
    if (!initWorks || gone) return false;
    wedge.handInit();
    return true;
  }
};

static FakeCard g_card;
static card::Recovery g_rec;
static bool g_initAllowed = true;   // the driver's card type is SD or SDHC (false: MMC, or the driver released it)

void setUp() {
  card::resetForTest();
  g_now = 1000;
  g_card = FakeCard();
  g_rec = card::Recovery();
  g_initAllowed = true;
}
void tearDown() {}

// The device wrap's two data calls, as src/sys/card_latch_wrap.cpp runs them through the latch's gate.
static bool readCall() {
  bool result = false;
  auto op = [&] {
    result = card::readThrough(g_rec, [] { return g_card.read(); }, [] { return g_card.init(); }, card::usable(),
                               g_initAllowed);
    return result;
  };
  const bool ran = card::gate([](void* c) { return (*static_cast<decltype(op)*>(c))(); }, &op, fakeNow, fakeSleep);
  return ran && result;
}
static bool writeCall() {
  bool result = false;
  auto op = [&] {
    result = card::writeThrough(g_rec, [] { return g_card.write(); }, [] { return g_card.init(); },
                               g_initAllowed);
    return result;
  };
  const bool ran = card::gate([](void* c) { return (*static_cast<decltype(op)*>(c))(); }, &op, fakeNow, fakeSleep);
  return ran && result;
}

// A boot as the bench saw it: reads, the durable log's first write, then reads of the FAT and the folder.
static void bootPattern() {
  for (int i = 0; i < 8; i++) TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(writeCall());
}

// The wedged card: the first read after the write fails, the hand init and the retry pass, recovery is on, every
// later write is followed by an init. Round five: the turn-on read is noted with its real time, one slow failure, and
// the latch stays OPEN (the next quick calls reset the count; the window holds one failure): the board's boots.
void test_a_wedged_card_is_recovered_once_and_then_after_every_write() {
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());             // failed, init, retried: passes
  // Over 1,000 ms (the failed try): one slow failure, the latch open.
  TEST_ASSERT_EQUAL_UINT8(1, card::snapshot().fails());
  TEST_ASSERT_TRUE(card::usable());
  TEST_ASSERT_TRUE(g_rec.on());
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.retries());
  TEST_ASSERT_TRUE(g_rec.noticeDue());
  for (int i = 0; i < 20; i++) {
    TEST_ASSERT_TRUE(writeCall());
    TEST_ASSERT_TRUE(readCall());
    TEST_ASSERT_TRUE(readCall());
  }
  TEST_ASSERT_EQUAL_UINT32(1 + 20, g_rec.inits());   // the retry's and one per write since
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.retries());
  TEST_ASSERT_TRUE(card::usable());
  TEST_ASSERT_EQUAL_UINT32(0, card::closures());
  TEST_ASSERT_EQUAL_UINT8(0, card::snapshot().fails());
}

// Without recovery the same card closes the latch after three slow reads (what the bench saw).
void test_without_recovery_the_wedged_card_closes_the_latch() {
  g_card.wedge.set(true);
  for (int i = 0; i < 8; i++) TEST_ASSERT_TRUE(readCall());
  bool r = false;
  auto plainRead = [&] {
    auto op = [&] { r = g_card.read(); return r; };
    card::gate([](void* c) { return (*static_cast<decltype(op)*>(c))(); }, &op, fakeNow, fakeSleep);
  };
  TEST_ASSERT_TRUE(writeCall());
  for (int i = 0; i < 3; i++) plainRead();
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_EQUAL_UINT32(1, card::closures());
}

// A healthy card never meets the trigger: no init, no retry, however many writes and reads.
void test_a_healthy_card_never_sees_a_hand_init() {
  for (int i = 0; i < 200; i++) {
    TEST_ASSERT_TRUE(writeCall());
    TEST_ASSERT_TRUE(readCall());
  }
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.inits());
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.retries());
  TEST_ASSERT_EQUAL_INT(0, g_card.inits);
  TEST_ASSERT_FALSE(g_rec.on());
  TEST_ASSERT_FALSE(g_rec.noticeDue());
}

// A card that is simply gone: its reads fail with no write before them, nothing is tried, the latch closes.
void test_a_gone_card_is_not_recovered_and_the_latch_closes() {
  for (int i = 0; i < 4; i++) TEST_ASSERT_TRUE(readCall());
  g_card.gone = true;
  for (int i = 0; i < 3; i++) TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_EQUAL_INT(0, g_card.inits);
  TEST_ASSERT_FALSE(card::usable());
}

// A read failure that does not follow a write (an OK read between) takes no recovery.
void test_a_read_failure_that_does_not_follow_a_write_takes_no_recovery() {
  for (int i = 0; i < 4; i++) TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(writeCall());
  card::Recovery& r = g_rec;
  r.readOk();   // an OK read came between the write and the failure
  TEST_ASSERT_FALSE(r.readFailed(true));
  TEST_ASSERT_EQUAL_UINT32(0, r.retries());
  // And a failed write is no trigger either.
  r.afterWrite(false);
  TEST_ASSERT_FALSE(r.readFailed(true));
}

// The latch closed: no recovery attempt (the trigger asks for an open latch).
void test_no_recovery_while_the_latch_is_closed() {
  card::Recovery r;
  r.afterWrite(true);
  TEST_ASSERT_FALSE(r.readFailed(false));
}

// The hand init fails, or the retry fails: nothing differs from before; the latch counts the failure.
void test_a_failed_init_or_retry_leaves_recovery_off_and_the_failure_counted() {
  g_card.wedge.set(true);
  g_card.initWorks = false;
  bootPattern();
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_FALSE(g_rec.on());
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.retries());
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.initFails());
  TEST_ASSERT_EQUAL_UINT8(1, card::snapshot().fails());
  // The init passes and the retry fails (the card silent again at once): one retry, no failed init, the read path
  // disarmed, recovery not on, one latch failure.
  setUp();
  g_card.wedge.set(true);
  bootPattern();
  g_card.retryFails = true;
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.retries());
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.initFails());
  TEST_ASSERT_EQUAL_INT(1, g_card.inits);
  TEST_ASSERT_TRUE(g_rec.disarmed());
  TEST_ASSERT_FALSE(g_rec.on());
  TEST_ASSERT_EQUAL_UINT8(1, card::snapshot().fails());

  // The same with recovery ON before it: the init after the next OK write still runs, the next failed reads get no
  // attempt and close the latch (the turn-on, the failed retry and the next read: three slow failures inside 10 s).
  setUp();
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());    // the turn-on (init 1)
  TEST_ASSERT_TRUE(g_rec.on());
  TEST_ASSERT_TRUE(writeCall());   // init 2
  g_card.retryFails = true;
  TEST_ASSERT_FALSE(readCall());   // fails, init 3 passes, the retry fails: disarmed
  TEST_ASSERT_EQUAL_INT(3, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(2, g_rec.retries());
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.initFails());
  TEST_ASSERT_TRUE(g_rec.disarmed());
  TEST_ASSERT_TRUE(g_rec.on());
  TEST_ASSERT_TRUE(writeCall());   // init 4: an ON recovery keeps its init after an OK write
  TEST_ASSERT_EQUAL_INT(4, g_card.inits);
  TEST_ASSERT_FALSE(readCall());   // no attempt
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_EQUAL_INT(4, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(2, g_rec.retries());
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_EQUAL_UINT32(1, card::closures());
}

// The notice is owed once, the first time recovery turns on, and never again that boot.
void test_the_notice_is_owed_once() {
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(g_rec.noticeDue());
  g_rec.noticeTaken();
  for (int i = 0; i < 5; i++) {
    TEST_ASSERT_TRUE(writeCall());
    TEST_ASSERT_TRUE(readCall());
  }
  TEST_ASSERT_FALSE(g_rec.noticeDue());
}

// Round two: recovery is on, the init after a write fails (the card stays wedged): the next read takes the hand init
// and one retry again, recovers, and owes no second notice.
void test_recovery_on_a_failed_post_write_init_is_recovered_by_the_next_read_without_a_second_notice() {
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(g_rec.on());
  g_rec.noticeTaken();
  g_card.initWorks = false;
  TEST_ASSERT_TRUE(writeCall());   // the write lands, its init fails: the card is wedged again
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.initFails());
  g_card.initWorks = true;
  TEST_ASSERT_TRUE(readCall());    // failed, init, retried: passes
  TEST_ASSERT_EQUAL_UINT32(2, g_rec.retries());
  TEST_ASSERT_EQUAL_UINT32(3, g_rec.inits());   // the first retry's, the failed one after the write, this retry's
  TEST_ASSERT_EQUAL_INT(3, g_card.inits);
  TEST_ASSERT_FALSE(g_rec.noticeDue());
  // Round five: every recovered read is noted with its real time (over 1,000 ms: a slow call), the turn-on read
  // included, so the latch's rules bound repeats. The quick write between reset the consecutive count, so one here.
  TEST_ASSERT_EQUAL_UINT8(1, card::snapshot().fails());
  TEST_ASSERT_TRUE(writeCall());   // and the init after each write goes on
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_EQUAL_INT(4, g_card.inits);
}

// Round two: a failed attempt (the init or the retry fails) disarms recovery for the rest of the boot: the next write
// and the next failed read cost no init; the latch counts the failures as before the lane.
void test_a_failed_attempt_disarms_recovery_for_the_boot() {
  g_card.wedge.set(true);
  g_card.initWorks = false;
  bootPattern();
  TEST_ASSERT_FALSE(readCall());   // failed, init failed: disarmed
  TEST_ASSERT_EQUAL_INT(1, g_card.inits);
  g_card.initWorks = true;
  g_card.wedge.handInit();
  TEST_ASSERT_TRUE(writeCall());
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_EQUAL_INT(1, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(1, g_rec.retries());
  TEST_ASSERT_EQUAL_UINT8(1, card::snapshot().fails());   // the write's success reset the count, as before the lane
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_FALSE(readCall());
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_EQUAL_INT(1, g_card.inits);

  // Round three: recovery on, then a read's init fails: disarmed for the read path only. The init after every write
  // that returned OK goes on (an ON recovery keeps the card alive); a later failed read gets no retry.
  setUp();
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(g_rec.on());
  g_card.initWorks = false;
  TEST_ASSERT_TRUE(writeCall());   // post-write init fails (counted, not disarming)
  TEST_ASSERT_FALSE(readCall());   // the read's init fails: disarmed
  TEST_ASSERT_EQUAL_INT(3, g_card.inits);
  TEST_ASSERT_TRUE(g_rec.disarmed());
  g_card.initWorks = true;
  TEST_ASSERT_TRUE(writeCall());   // the init after the write still runs and the card answers again
  TEST_ASSERT_EQUAL_INT(4, g_card.inits);
  TEST_ASSERT_TRUE(readCall());
  g_card.initWorks = false;
  TEST_ASSERT_TRUE(writeCall());   // its init fails: the card stays wedged
  TEST_ASSERT_EQUAL_INT(5, g_card.inits);
  TEST_ASSERT_FALSE(readCall());   // no retry while disarmed
  TEST_ASSERT_EQUAL_INT(5, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(2, g_rec.retries());
}

// Round three: an init after a write fails, then a write FAILS (the card left idle answers R1 01): the init is still
// owed, so the next read that fails takes the hand init and one retry.
void test_an_owed_init_survives_a_failed_write() {
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(g_rec.on());
  g_card.initWorks = false;
  TEST_ASSERT_TRUE(writeCall());   // its init fails: owed
  g_card.initWorks = true;
  g_card.writeFails = true;
  TEST_ASSERT_FALSE(writeCall());  // a failed write: no init after it, the owed one is kept
  TEST_ASSERT_EQUAL_INT(2, g_card.inits);
  g_card.writeFails = false;
  TEST_ASSERT_TRUE(readCall());    // failed, init, retried: passes
  TEST_ASSERT_EQUAL_INT(3, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(2, g_rec.retries());
  TEST_ASSERT_FALSE(g_rec.disarmed());
}

// Round two: the driver's card type is MMC (or the driver released the card): no hand init at all.
void test_an_mmc_card_never_sees_a_hand_init() {
  g_initAllowed = false;
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_FALSE(readCall());
  for (int i = 0; i < 3; i++) writeCall();
  TEST_ASSERT_EQUAL_INT(0, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.inits());
  TEST_ASSERT_EQUAL_UINT32(0, g_rec.retries());
  TEST_ASSERT_FALSE(g_rec.on());
}

// Round four: every recovered read is noted with its real time. The turn-on read, then two cycles of an init after a
// write that fails and a read recovered by the init and retry: three slow failures inside 10 s, the latch closes at
// the third. With every hand init at its bounds (455 ms) the whole pass stays under the 8 s task watchdog.
void test_the_turn_on_read_and_two_recovered_cycles_close_the_latch_under_the_watchdog() {
  g_card.wedge.set(true);
  bootPattern();
  g_card.initMs = 455;
  const uint32_t t0 = g_now;
  TEST_ASSERT_TRUE(readCall());   // the turn-on: 1,500 + 455 + 2
  TEST_ASSERT_TRUE(g_rec.on());
  TEST_ASSERT_TRUE(card::usable());
  for (int i = 0; i < 2; i++) {
    g_card.initWorks = false;
    TEST_ASSERT_TRUE(writeCall());   // 3 + 455, the init fails: the card stays wedged
    g_card.initWorks = true;
    const bool ok = readCall();      // 1,500 + 455 + 2: recovered, a slow failure
    TEST_ASSERT_TRUE(ok);
  }
  TEST_ASSERT_FALSE(card::usable());
  TEST_ASSERT_EQUAL_UINT32(1, card::closures());
  TEST_ASSERT_EQUAL_UINT32(1957 + 2 * (458 + 1957), g_now - t0);   // 6,787 ms
  TEST_ASSERT_TRUE(g_now - t0 < 8000);
}

// Round six: recovery is on, then the driver no longer knows the card as SD or SDHC (MMC, or released by SD.end()):
// no init after an OK write.
void test_recovery_on_no_init_after_a_write_once_the_card_type_is_not_allowed() {
  g_card.wedge.set(true);
  bootPattern();
  TEST_ASSERT_TRUE(readCall());
  TEST_ASSERT_TRUE(g_rec.on());
  const int cardInits = g_card.inits;
  const uint32_t inits = g_rec.inits(), initFails = g_rec.initFails();
  g_initAllowed = false;
  for (int i = 0; i < 3; i++) TEST_ASSERT_TRUE(writeCall());
  TEST_ASSERT_EQUAL_INT(cardInits, g_card.inits);
  TEST_ASSERT_EQUAL_UINT32(inits, g_rec.inits());
  TEST_ASSERT_EQUAL_UINT32(initFails, g_rec.initFails());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_wedged_card_is_recovered_once_and_then_after_every_write);
  RUN_TEST(test_without_recovery_the_wedged_card_closes_the_latch);
  RUN_TEST(test_a_healthy_card_never_sees_a_hand_init);
  RUN_TEST(test_a_gone_card_is_not_recovered_and_the_latch_closes);
  RUN_TEST(test_a_read_failure_that_does_not_follow_a_write_takes_no_recovery);
  RUN_TEST(test_no_recovery_while_the_latch_is_closed);
  RUN_TEST(test_a_failed_init_or_retry_leaves_recovery_off_and_the_failure_counted);
  RUN_TEST(test_the_notice_is_owed_once);
  RUN_TEST(test_recovery_on_a_failed_post_write_init_is_recovered_by_the_next_read_without_a_second_notice);
  RUN_TEST(test_a_failed_attempt_disarms_recovery_for_the_boot);
  RUN_TEST(test_an_mmc_card_never_sees_a_hand_init);
  RUN_TEST(test_an_owed_init_survives_a_failed_write);
  RUN_TEST(test_the_turn_on_read_and_two_recovered_cycles_close_the_latch_under_the_watchdog);
  RUN_TEST(test_recovery_on_no_init_after_a_write_once_the_card_type_is_not_allowed);
  return UNITY_END();
}
