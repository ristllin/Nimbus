// Format card's outcomes and words (nimbus/sys/card_format.h; lane E2-F1, ruling 207). A format that fails partway
// has altered the card (FatFs writes the partition table last): it is tried again, and every end but a refusal
// restarts the device; the words a person reads are true in every outcome.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "nimbus/sys/card_format.h"

using FR = solide::storage::FormatResult;
using nimbus::sys::CardFormatEnd;
using nimbus::sys::CardFormatRun;

void setUp() {}
void tearDown() {}

namespace {
// A driver that answers the scripted results in order (the last one repeats).
struct Driver {
  std::vector<FR> script;
  size_t calls = 0;
  size_t pauses = 0;
  CardFormatRun run(uint8_t tries = nimbus::sys::kCardFormatTries) {
    return nimbus::sys::runCardFormat(
        [this] {
          const FR r = script[calls < script.size() ? calls : script.size() - 1];
          ++calls;
          return r;
        },
        [this] { ++pauses; }, tries);
  }
};

const CardFormatEnd kAll[] = {CardFormatEnd::Formatted, CardFormatEnd::FormattedNoMount, CardFormatEnd::Failed,
                              CardFormatEnd::NoCard, CardFormatEnd::Busy};

bool has(const char* s, const char* needle) { return s && std::strstr(s, needle) != nullptr; }
}  // namespace

void test_a_first_try_that_works_is_formatted_once() {
  Driver d{{FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(1, r.tries);
  TEST_ASSERT_EQUAL(0, (int)d.pauses);
}

void test_failed_then_succeeded_is_formatted_on_the_second_try() {
  Driver d{{FR::MkfsFailed, FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(2, r.tries);
  TEST_ASSERT_EQUAL(1, (int)d.pauses);   // the card's busy time between tries
}

void test_failed_twice_then_succeeded_uses_the_third_try() {
  Driver d{{FR::MkfsFailed, FR::MkfsFailed, FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(3, r.tries);
}

void test_failing_every_time_stops_at_the_bound_and_is_failed() {
  Driver d{{FR::MkfsFailed}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(r.end));
  TEST_ASSERT_EQUAL(int(nimbus::sys::kCardFormatTries), r.tries);
  TEST_ASSERT_EQUAL(int(nimbus::sys::kCardFormatTries), (int)d.calls);
}

void test_failed_twice_with_two_tries_is_failed() {
  Driver d{{FR::MkfsFailed, FR::MkfsFailed, FR::Ok}};
  const CardFormatRun r = d.run(2);
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(r.end));
  TEST_ASSERT_EQUAL(2, r.tries);
}

void test_formatted_with_a_failed_mount_is_not_tried_again() {
  Driver d{{FR::RemountFailed, FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::FormattedNoMount), int(r.end));
  TEST_ASSERT_EQUAL(1, r.tries);
}

void test_no_card_at_the_first_try_is_a_refusal() {
  Driver d{{FR::NoCard}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::NoCard), int(r.end));
  TEST_ASSERT_EQUAL(1, r.tries);
}

void test_no_card_after_a_failed_try_is_failed_not_a_refusal() {
  Driver d{{FR::MkfsFailed, FR::NoCard}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(r.end));
  TEST_ASSERT_EQUAL(2, r.tries);
}

// The class rule: every end that wrote to the card restarts; only the two refusals do not write.
void test_every_end_that_wrote_restarts_and_only_refusals_keep_running() {
  for (CardFormatEnd e : kAll) {
    if (nimbus::sys::cardFormatWrote(e)) TEST_ASSERT_TRUE_MESSAGE(nimbus::sys::cardFormatRestarts(e), nimbus::sys::cardFormatSlug(e));
  }
  TEST_ASSERT_TRUE(nimbus::sys::cardFormatRestarts(CardFormatEnd::Failed));   // the bench's case (ruling 207)
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatRestarts(CardFormatEnd::NoCard));
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatWrote(CardFormatEnd::NoCard));
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatWrote(CardFormatEnd::Busy));
}

// Every end has a slug, a screen line and the screen's surface rules (printable ASCII, no "reboot").
void test_every_end_has_its_words() {
  for (CardFormatEnd e : kAll) {
    const char* slug = nimbus::sys::cardFormatSlug(e);
    const char* line = nimbus::sys::cardFormatScreenLine(e);
    TEST_ASSERT_TRUE(slug && *slug);
    TEST_ASSERT_TRUE_MESSAGE(line && *line, slug);
    for (const char* p = line; *p; ++p) TEST_ASSERT_TRUE_MESSAGE(*p >= 0x20 && *p < 0x7f, slug);
    TEST_ASSERT_FALSE_MESSAGE(has(line, "reboot") || has(line, "Reboot"), slug);
    TEST_ASSERT_EQUAL_MESSAGE(nimbus::sys::cardFormatRestarts(e), has(line, "Restarting."), slug);
  }
}

// The words are true: a failed format never says the data is as it was and names the next step; a refusal says
// nothing was erased or names the missing card.
void test_the_words_say_what_happened_and_the_next_step() {
  const char* failed = nimbus::sys::cardFormatScreenLine(CardFormatEnd::Failed);
  TEST_ASSERT_TRUE(has(failed, "Couldn't format"));
  TEST_ASSERT_TRUE(has(failed, "Format it again"));
  TEST_ASSERT_TRUE(has(failed, "computer"));
  TEST_ASSERT_FALSE(has(failed, "card error"));   // the old line, which implied nothing changed
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::Formatted), "formatted"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::FormattedNoMount), "did not open"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::NoCard), "no SD card"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::Busy), "Nothing was erased"));
}

void test_after_the_restart_a_failed_format_is_said_even_when_the_card_mounts() {
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, true));
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, false));
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::FormattedNoMount, false));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::FormattedNoMount, true));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Formatted, true));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Busy, true));
}

void test_the_record_survives_the_restart_and_a_power_cycle_reads_none() {
  CardFormatRun run;
  run.end = CardFormatEnd::Failed;
  run.tries = 3;
  const auto rec = nimbus::sys::cardFormatRecord(run, 4200);
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(nimbus::sys::cardFormatEndOf(rec)));
  TEST_ASSERT_EQUAL(3, rec.tries);
  TEST_ASSERT_EQUAL(4200, (int)rec.ms);
  TEST_ASSERT_EQUAL(0, rec.logged);
  auto noise = rec;
  noise.magic = 0x12345678u;   // RTC memory after a power cycle
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(nimbus::sys::cardFormatEndOf(noise)));
  noise = rec;
  noise.end = 200;   // a number this build does not know
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(nimbus::sys::cardFormatEndOf(noise)));
  for (CardFormatEnd e : kAll) {
    run.end = e;
    TEST_ASSERT_EQUAL(int(e), int(nimbus::sys::cardFormatEndOf(nimbus::sys::cardFormatRecord(run, 1))));
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_first_try_that_works_is_formatted_once);
  RUN_TEST(test_failed_then_succeeded_is_formatted_on_the_second_try);
  RUN_TEST(test_failed_twice_then_succeeded_uses_the_third_try);
  RUN_TEST(test_failing_every_time_stops_at_the_bound_and_is_failed);
  RUN_TEST(test_failed_twice_with_two_tries_is_failed);
  RUN_TEST(test_formatted_with_a_failed_mount_is_not_tried_again);
  RUN_TEST(test_no_card_at_the_first_try_is_a_refusal);
  RUN_TEST(test_no_card_after_a_failed_try_is_failed_not_a_refusal);
  RUN_TEST(test_every_end_that_wrote_restarts_and_only_refusals_keep_running);
  RUN_TEST(test_every_end_has_its_words);
  RUN_TEST(test_the_words_say_what_happened_and_the_next_step);
  RUN_TEST(test_after_the_restart_a_failed_format_is_said_even_when_the_card_mounts);
  RUN_TEST(test_the_record_survives_the_restart_and_a_power_cycle_reads_none);
  return UNITY_END();
}
