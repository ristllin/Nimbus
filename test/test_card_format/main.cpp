// Format card's outcomes, the record's once-only reading and the words (nimbus/sys/card_format.h; lane E2-F1,
// rulings 207 and 208). A format that fails partway may have altered the card (FatFs writes the partition table
// last): it is tried again, only tries the card's gate admitted count, every end but a refusal restarts the device, the
// record is an event of the first boot after, and the words are true in every outcome.
#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "nimbus/sys/card_format.h"

using FR = solide::storage::FormatResult;
using nimbus::sys::CardFormatEnd;
using nimbus::sys::CardFormatRun;
using nimbus::sys::CardNow;

void setUp() {}
void tearDown() {}

namespace {
// A driver that answers the scripted results in order (the last one repeats), behind a gate that admits try i when
// gate[i] (missing entries admit).
struct Driver {
  std::vector<FR> script;
  std::vector<bool> gate;
  size_t calls = 0;
  std::vector<uint8_t> asked;
  CardFormatRun run(uint8_t tries = nimbus::sys::kCardFormatTries) {
    return nimbus::sys::runCardFormat(
        [this] {
          const FR r = script[calls < script.size() ? calls : script.size() - 1];
          ++calls;
          return r;
        },
        [this](uint8_t i) {
          asked.push_back(i);
          return i >= gate.size() || gate[i];
        },
        tries);
  }
};

const CardFormatEnd kAll[] = {CardFormatEnd::Formatted, CardFormatEnd::FormattedNoMount, CardFormatEnd::Failed,
                              CardFormatEnd::NoCard,    CardFormatEnd::Busy,             CardFormatEnd::NotAnswering,
                              CardFormatEnd::DoesNotOpen, CardFormatEnd::NotStarted};

bool has(const char* s, const char* needle) { return s && std::strstr(s, needle) != nullptr; }
bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }
}  // namespace

void test_a_first_try_that_works_is_formatted_once() {
  Driver d{{FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(1, r.tries);
  TEST_ASSERT_EQUAL(1, (int)d.asked.size());
}

void test_failed_then_succeeded_is_formatted_on_the_second_try() {
  Driver d{{FR::MkfsFailed, FR::Ok}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(2, r.tries);
  TEST_ASSERT_EQUAL(1, (int)d.asked[1]);   // the retry was readied (the gap and the gate's probe)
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

// Ruling 208 F: the latch closed inside try 1 and the probe could not open it: try 2 is never made (it would be
// refused at the gate) and only the try that started counts.
void test_a_retry_the_gate_refuses_is_not_made_and_not_counted() {
  Driver d{{FR::MkfsFailed}, {true, false}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(r.end));
  TEST_ASSERT_EQUAL(1, r.tries);
  TEST_ASSERT_EQUAL(1, (int)d.calls);
}

void test_a_gate_reopened_by_the_probe_makes_the_retry_real() {
  Driver d{{FR::MkfsFailed, FR::Ok}, {true, true}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Formatted), int(r.end));
  TEST_ASSERT_EQUAL(2, r.tries);
}

void test_a_gate_closed_before_the_first_try_is_a_refusal_untouched() {
  Driver d{{FR::Ok}, {false}};
  const CardFormatRun r = d.run();
  TEST_ASSERT_EQUAL(int(CardFormatEnd::NotAnswering), int(r.end));
  TEST_ASSERT_EQUAL(0, r.tries);
  TEST_ASSERT_EQUAL(0, (int)d.calls);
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

// The refusals before anything: no card answers; a card answers but does not open; the gate is closed.
void test_the_refusal_before_anything_names_the_card_as_it_is() {
  TEST_ASSERT_EQUAL(int(CardFormatEnd::NoCard), int(nimbus::sys::cardFormatRefusal(CardNow{false, false, false})));
  TEST_ASSERT_EQUAL(int(CardFormatEnd::DoesNotOpen), int(nimbus::sys::cardFormatRefusal(CardNow{false, true, true})));
  TEST_ASSERT_EQUAL(int(CardFormatEnd::NotAnswering), int(nimbus::sys::cardFormatRefusal(CardNow{true, false, true})));
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(nimbus::sys::cardFormatRefusal(CardNow{true, true, true})));
}

// The class rule: every end that tried restarts; a refusal writes nothing and keeps the device running.
void test_every_end_that_wrote_restarts_and_only_refusals_keep_running() {
  for (CardFormatEnd e : kAll) {
    const char* slug = nimbus::sys::cardFormatSlug(e);
    if (nimbus::sys::cardFormatWrote(e)) TEST_ASSERT_TRUE_MESSAGE(nimbus::sys::cardFormatRestarts(e), slug);
    TEST_ASSERT_EQUAL_MESSAGE(!nimbus::sys::cardFormatRefused(e), nimbus::sys::cardFormatRestarts(e), slug);
    if (nimbus::sys::cardFormatRefused(e)) TEST_ASSERT_FALSE_MESSAGE(nimbus::sys::cardFormatWrote(e), slug);
  }
  TEST_ASSERT_TRUE(nimbus::sys::cardFormatRestarts(CardFormatEnd::Failed));   // the bench's case (ruling 207)
  TEST_ASSERT_TRUE(nimbus::sys::cardFormatRestarts(CardFormatEnd::Busy));     // the poll task was stopped
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatWrote(CardFormatEnd::Busy));
}

// Ruling 214 B: the glue passes every run's end through cardFormatEndAfterStop (src/main.cpp runCardFormatNow,
// pinned by test_loop_guard), so "only refusals keep running" holds of the glue: whatever runCardFormat returns
// (every driver result, every gate pattern), the end after the stop restarts the device, and a refusal from inside
// the run becomes NotStarted (nothing written).
void test_inside_the_run_every_end_restarts() {
  // The driver's own refusal on try 1 (NoCard: it no longer has the card mounted) is NotStarted with no try.
  {
    Driver d{{FR::NoCard}};
    const CardFormatRun r = nimbus::sys::cardFormatRunAfterStop(d.run());
    TEST_ASSERT_EQUAL(int(CardFormatEnd::NotStarted), int(r.end));
    TEST_ASSERT_EQUAL(0, r.tries);
  }
  const FR results[] = {FR::Ok, FR::RemountFailed, FR::NoCard, FR::MkfsFailed};
  for (FR first : results)
    for (FR second : results)
      for (int gates = 0; gates < 8; ++gates) {
        Driver d{{first, second}, {bool(gates & 1), bool(gates & 2), bool(gates & 4)}};
        const CardFormatRun rawRun = d.run();
        const CardFormatRun after = nimbus::sys::cardFormatRunAfterStop(rawRun);
        const CardFormatEnd raw = rawRun.end;
        const CardFormatEnd e = after.end;
        TEST_ASSERT_TRUE_MESSAGE(nimbus::sys::cardFormatRestarts(e), nimbus::sys::cardFormatSlug(e));
        TEST_ASSERT_FALSE(nimbus::sys::cardFormatRefused(e));
        if (nimbus::sys::cardFormatRefused(raw)) {
          TEST_ASSERT_EQUAL(int(CardFormatEnd::NotStarted), int(e));
          TEST_ASSERT_FALSE(nimbus::sys::cardFormatWrote(e));
          TEST_ASSERT_EQUAL(0, after.tries);   // ruling 216 item 2: the record and the log say no try started
          nimbus::sys::CardFormatEvent ev;
          ev.end = e;
          ev.tries = after.tries;
          TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatLogLine(ev, true), "card format: not-started; nothing was written"));
        } else {
          TEST_ASSERT_EQUAL(int(raw), int(e));
          TEST_ASSERT_EQUAL(rawRun.tries, after.tries);
        }
      }
  TEST_ASSERT_EQUAL(int(CardFormatEnd::NotStarted),
                    int(nimbus::sys::cardFormatEndAfterStop(CardFormatEnd::NotAnswering)));
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Busy), int(nimbus::sys::cardFormatEndAfterStop(CardFormatEnd::Busy)));
}

// Ruling 216 item 1: the format lowers only the barrier it raised itself, and only when nothing was written. A
// barrier a failed factory reset or Erase Storage left up stays up for every end (the restart stores nothing).
void test_the_format_lowers_only_its_own_barrier() {
  for (CardFormatEnd e : kAll) {
    const char* slug = nimbus::sys::cardFormatSlug(e);
    TEST_ASSERT_FALSE_MESSAGE(nimbus::sys::cardFormatLowersBarrier(false, e), slug);
    TEST_ASSERT_EQUAL_MESSAGE(!nimbus::sys::cardFormatWrote(e), nimbus::sys::cardFormatLowersBarrier(true, e), slug);
  }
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
    for (bool m : {true, false}) {
      const char* note = nimbus::sys::cardFormatNote(e, m);
      TEST_ASSERT_TRUE_MESSAGE(note && *note, slug);
      TEST_ASSERT_FALSE_MESSAGE(has(note, "Restarting."), slug);   // read after the restart
    }
  }
}

// Ruling 208 A and B: what is known, no more. A failed format never says the data is gone (a try can fail before its
// first write); the line before the restart names no place (it cannot know whether the card will open); "here" only
// for a card that mounted; a refusal says nothing was erased or names the missing card.
void test_the_words_say_what_is_known_and_the_next_step() {
  for (CardFormatEnd e : kAll) {
    TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatScreenLine(e), "gone"));
    TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatScreenLine(e), "here"));
  }
  const char* failed = nimbus::sys::cardFormatScreenLine(CardFormatEnd::Failed);
  TEST_ASSERT_TRUE(has(failed, "did not finish"));
  TEST_ASSERT_TRUE(has(failed, "may have changed"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, true), "web page or on a computer"));
  TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, true), "here"));
  TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, false), "here"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, false), "on a computer"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::Busy), "Nothing was erased"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::NotAnswering), "Nothing was erased"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::NotStarted), "Nothing was erased. Restarting."));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatNote(CardFormatEnd::NotStarted, true), "Nothing was erased. Try again."));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatNote(CardFormatEnd::Failed, true), "may have changed"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::DoesNotOpen), "on a computer"));
  TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::DoesNotOpen), "no SD card"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatScreenLine(CardFormatEnd::NoCard), "no SD card found"));
  // The page's note: "here" only for a mounted card; never "gone"; a card that does not open needs a computer.
  for (CardFormatEnd e : kAll) {
    TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatNote(e, false), "here"));
    TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatNote(e, true), "gone"));
    TEST_ASSERT_FALSE(has(nimbus::sys::cardFormatNote(e, false), "gone"));
  }
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatNote(CardFormatEnd::Failed, true), "here or on a computer"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatNote(CardFormatEnd::Failed, false), "on a computer"));
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatNote(CardFormatEnd::Formatted, false), "does not open"));
  TEST_ASSERT_TRUE(nimbus::sys::cardFormatNoteCritical(CardFormatEnd::Failed, true));
  TEST_ASSERT_TRUE(nimbus::sys::cardFormatNoteCritical(CardFormatEnd::Formatted, false));
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatNoteCritical(CardFormatEnd::Formatted, true));
  TEST_ASSERT_FALSE(nimbus::sys::cardFormatNoteCritical(CardFormatEnd::NoCard, false));
  TEST_ASSERT_TRUE(has(nimbus::sys::kCardFormatProgressLine, "few minutes"));
}

void test_after_the_restart_the_line_follows_whether_the_card_opens() {
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, true));
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Failed, false));
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::FormattedNoMount, false));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::FormattedNoMount, true));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Formatted, true));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Busy, true));
  // Formatted but not mounting at boot has a display line too (ruling 214 F).
  TEST_ASSERT_NOT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::Formatted, false));
  TEST_ASSERT_NULL(nimbus::sys::cardFormatBootLine(CardFormatEnd::NotStarted, true));
  // The display has no format control: a line that names a next step on the device names its web page.
  for (CardFormatEnd e : kAll)
    for (bool m : {true, false}) {
      const char* b = nimbus::sys::cardFormatBootLine(e, m);
      if (b) TEST_ASSERT_TRUE(has(b, "web page") || has(b, "on a computer"));
    }
}

// Ruling 208 D: the record is read once, at the first boot after, and cleared; a power cycle reads none.
void test_the_record_is_an_event_of_the_first_boot_after_only() {
  CardFormatRun run;
  run.end = CardFormatEnd::Failed;
  run.tries = 3;
  auto rtc = nimbus::sys::cardFormatRecord(run, 4200);
  const auto ev = nimbus::sys::takeCardFormatRecord(rtc);
  TEST_ASSERT_EQUAL(int(CardFormatEnd::Failed), int(ev.end));
  TEST_ASSERT_EQUAL(3, ev.tries);
  TEST_ASSERT_EQUAL(4200, (int)ev.ms);
  const auto again = nimbus::sys::takeCardFormatRecord(rtc);   // the next boot
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(again.end));
  auto noise = nimbus::sys::cardFormatRecord(run, 1);
  noise.magic = 0x12345678u;   // RTC memory after a power cycle
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(nimbus::sys::takeCardFormatRecord(noise).end));
  noise = nimbus::sys::cardFormatRecord(run, 1);
  noise.end = 200;   // a number this build does not know
  TEST_ASSERT_EQUAL(int(CardFormatEnd::None), int(nimbus::sys::takeCardFormatRecord(noise).end));
  for (CardFormatEnd e : kAll) {
    run.end = e;
    auto r = nimbus::sys::cardFormatRecord(run, 1);
    TEST_ASSERT_EQUAL(int(e), int(nimbus::sys::takeCardFormatRecord(r).end));
  }
}

// The durable log's line: the tries started (the gate admitted them) and whether it mounted; a refusal wrote nothing.
void test_the_log_line_counts_the_tries_started() {
  nimbus::sys::CardFormatEvent ev;
  ev.end = CardFormatEnd::Failed;
  ev.tries = 1;
  ev.ms = 900;
  const std::string a = nimbus::sys::cardFormatLogLine(ev, false);
  TEST_ASSERT_TRUE(has(a, "card format: failed; 1 try started in 900 ms; card not mounted"));
  ev.tries = 3;
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatLogLine(ev, true), "3 tries started"));
  const std::string r = nimbus::sys::cardFormatLogLine(nimbus::sys::cardFormatRefusalEvent(CardFormatEnd::DoesNotOpen), true);
  TEST_ASSERT_TRUE(has(r, "card format: does-not-open; nothing was written"));
  ev.end = CardFormatEnd::Busy;
  ev.tries = 0;
  TEST_ASSERT_TRUE(has(nimbus::sys::cardFormatLogLine(ev, true), "card format: busy; nothing was written"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_first_try_that_works_is_formatted_once);
  RUN_TEST(test_failed_then_succeeded_is_formatted_on_the_second_try);
  RUN_TEST(test_failed_twice_then_succeeded_uses_the_third_try);
  RUN_TEST(test_failing_every_time_stops_at_the_bound_and_is_failed);
  RUN_TEST(test_a_retry_the_gate_refuses_is_not_made_and_not_counted);
  RUN_TEST(test_a_gate_reopened_by_the_probe_makes_the_retry_real);
  RUN_TEST(test_a_gate_closed_before_the_first_try_is_a_refusal_untouched);
  RUN_TEST(test_formatted_with_a_failed_mount_is_not_tried_again);
  RUN_TEST(test_no_card_at_the_first_try_is_a_refusal);
  RUN_TEST(test_no_card_after_a_failed_try_is_failed_not_a_refusal);
  RUN_TEST(test_the_refusal_before_anything_names_the_card_as_it_is);
  RUN_TEST(test_every_end_that_wrote_restarts_and_only_refusals_keep_running);
  RUN_TEST(test_every_end_has_its_words);
  RUN_TEST(test_the_words_say_what_is_known_and_the_next_step);
  RUN_TEST(test_after_the_restart_the_line_follows_whether_the_card_opens);
  RUN_TEST(test_the_record_is_an_event_of_the_first_boot_after_only);
  RUN_TEST(test_the_log_line_counts_the_tries_started);
  RUN_TEST(test_inside_the_run_every_end_restarts);
  RUN_TEST(test_the_format_lowers_only_its_own_barrier);
  return UNITY_END();
}
