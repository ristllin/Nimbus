// What the device does around a memory-card outage (nimbus/sd_recovery.h): a remount only
// once memory is back and at most once a minute; the held writes flushed right after the
// recovery and then never more than once a minute (owed vectors once per recovery); and
// exactly one owner notice per outage that outlasts its grace, rate-limited across a card
// that keeps dropping.
#include <unity.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>

#include "nimbus/sd_recovery.h"

using nimbus::SdRecovery;

void setUp() {}
void tearDown() {}

static constexpr uint32_t kMin = 60u * 1000u;

// Never a remount while the card is healthy, or while memory is short, whatever the time.
static void test_no_remount_unless_lost_and_memory_ok() {
  SdRecovery r;
  for (uint32_t t = 0; t < 10 * kMin; t += 7000) {
    TEST_ASSERT_FALSE(r.remountDue(true, t));
    TEST_ASSERT_FALSE(r.remountDue(false, t));
  }
  r.onLost(1000);
  for (uint32_t t = 1000; t < 10 * kMin; t += 7000) TEST_ASSERT_FALSE(r.remountDue(false, t));
}

// The first remount waits a full interval after the loss (the probe promotes a card that
// answers again long before that); then at most one per interval.
static void test_remount_cadence() {
  SdRecovery r;
  r.onLost(5000);
  TEST_ASSERT_FALSE(r.remountDue(true, 5000));
  TEST_ASSERT_FALSE(r.remountDue(true, 5000 + kMin - 1));
  TEST_ASSERT_TRUE(r.remountDue(true, 5000 + kMin));
  int remounts = 0;
  for (uint32_t t = 5000 + kMin; t < 5000 + 11 * kMin; t += 1000) {
    if (r.remountDue(true, t)) {
      r.noteRemount(t);
      remounts++;
    }
  }
  TEST_ASSERT_EQUAL(10, remounts);   // one a minute over ten minutes: no thrash
  r.onRecovered();
  TEST_ASSERT_FALSE(r.remountDue(true, 5000 + 20 * kMin));
}

// millis() wraps after about 49 days: the elapsed-time rule still holds across it.
static void test_remount_across_millis_wrap() {
  SdRecovery r;
  const uint32_t lost = 0xFFFFFFFFu - 10000u;
  r.onLost(lost);
  TEST_ASSERT_FALSE(r.remountDue(true, lost + 30000u));   // wrapped, 30 s later
  TEST_ASSERT_TRUE(r.remountDue(true, lost + kMin));      // wrapped, a minute later
}

// No flush while lost or with nothing held; right after the recovery, step after step while
// each step makes progress; then a refusing card is retried at most once a minute.
static void test_flush_cadence() {
  SdRecovery r;
  TEST_ASSERT_FALSE(r.flushDue(false, false, 1000));
  r.onLost(1000);
  TEST_ASSERT_FALSE(r.flushDue(true, true, 1000 + 10 * kMin));   // lost: never
  r.onRecovered();
  const uint32_t t0 = 2000 + 10 * kMin;
  TEST_ASSERT_TRUE(r.flushDue(true, false, t0));                  // right away
  TEST_ASSERT_TRUE(r.flushAfterRecovery());
  r.noteFlush(t0, true);                                          // progress, more held
  TEST_ASSERT_TRUE(r.flushDue(true, false, t0 + 10));             // the next step follows at once
  r.noteFlush(t0 + 10, false);                                    // the card refused the rest
  TEST_ASSERT_FALSE(r.flushAfterRecovery());
  int steps = 0;
  for (uint32_t t = t0 + 10; t <= t0 + 10 + 10 * kMin; t += 500) {
    if (r.flushDue(true, true, t)) {
      r.noteFlush(t, false);
      steps++;
    }
  }
  TEST_ASSERT_EQUAL(10, steps);   // ten minutes of a refusing card: ten tries, no thrash
}

// Owed vectors alone make a flush due only right after a recovery, never on the timer: a
// card that refuses the blob costs one attempt per recovery.
static void test_owed_vectors_once_per_recovery() {
  SdRecovery r;
  for (uint32_t t = 0; t < 30 * kMin; t += 1000) TEST_ASSERT_FALSE(r.flushDue(false, true, t));
  r.onLost(30 * kMin);
  r.onRecovered();
  TEST_ASSERT_TRUE(r.flushDue(false, true, 31 * kMin));
  r.noteFlush(31 * kMin, false);
  for (uint32_t t = 31 * kMin; t < 60 * kMin; t += 1000) TEST_ASSERT_FALSE(r.flushDue(false, true, t));
}

// One notice per outage, only after the grace; a blip that heals in time says nothing.
static void test_one_notice_per_outage_after_the_grace() {
  SdRecovery r;
  TEST_ASSERT_FALSE(r.noticeDue(100000));   // healthy
  r.onLost(1000);
  TEST_ASSERT_FALSE(r.noticeDue(1000 + SdRecovery::kNoticeGraceMs - 1));
  TEST_ASSERT_TRUE(r.noticeDue(1000 + SdRecovery::kNoticeGraceMs));
  int told = 0;
  for (uint32_t t = 1000 + SdRecovery::kNoticeGraceMs; t < 1000 + 30 * kMin; t += 1000) {
    if (r.noticeDue(t)) {
      r.noteNoticeSent(t);
      told++;
    }
  }
  TEST_ASSERT_EQUAL(1, told);

  SdRecovery blip;
  blip.onLost(1000);
  blip.onRecovered();   // back within the grace
  for (uint32_t t = 1000; t < 10 * kMin; t += 1000) TEST_ASSERT_FALSE(blip.noticeDue(t));
}

// A card that keeps dropping is told about at most once per kNoticeEveryMs, and again
// after that for a fresh outage.
static void test_flapping_card_is_rate_limited() {
  SdRecovery r;
  uint32_t t = 1000;
  int told = 0;
  for (int outage = 0; outage < 20; outage++) {   // an outage every ten minutes
    r.onLost(t);
    for (uint32_t u = t; u < t + 5 * kMin; u += 1000) {
      if (r.noticeDue(u)) {
        r.noteNoticeSent(u);
        told++;
      }
    }
    r.onRecovered();
    t += 10 * kMin;
  }
  TEST_ASSERT_EQUAL(1, told);   // 200 minutes < 6 h: the first outage only
  r.onLost(1000 + SdRecovery::kNoticeEveryMs + 1000);
  TEST_ASSERT_TRUE(r.noticeDue(1000 + SdRecovery::kNoticeEveryMs + 1000 + SdRecovery::kNoticeGraceMs));
}

// The owner-facing words follow the copy rules: printable ASCII, no em dash, the device
// is "it" (never I/me/my), says what happened and what happens to new data.
// The review of 15 Dec 2026: the sender chooses its log line from the notice's kind, never from its words; each
// kind has its own words.
static void test_notice_kind_names_its_words() {
  using nimbus::SdNotice;
  TEST_ASSERT_EQUAL_STRING(nimbus::sdOutageNotice(), nimbus::sdNoticeText(SdNotice::Outage));
  TEST_ASSERT_EQUAL_STRING(nimbus::sdHeldUntilRestartNotice(), nimbus::sdNoticeText(SdNotice::HeldAtBoot));
  TEST_ASSERT_EQUAL_STRING(nimbus::sdHeldFromBootNoticeE2(), nimbus::sdNoticeText(SdNotice::HeldAtBootE2));
  TEST_ASSERT_EQUAL_STRING(nimbus::sdRecoveryOnNotice(), nimbus::sdNoticeText(SdNotice::RecoveryOn));
}

static void test_notice_copy() {
  const std::string s = nimbus::sdOutageNotice();
  for (unsigned char c : s) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20 && c < 0x7F, "non-ASCII in the notice");
  TEST_ASSERT_TRUE(s.find("memory card") != std::string::npos);
  TEST_ASSERT_TRUE(s.find("kept") != std::string::npos);   // what happens to new messages (copy pass)
  TEST_ASSERT_TRUE(s.find("(ref S07)") != std::string::npos);
  TEST_ASSERT_TRUE(s.find("not lost") != std::string::npos);
  TEST_ASSERT_TRUE(s.find("(turning it off from the menu isn't enough)") != std::string::npos);
  for (const char* w : {" I ", " me ", " my ", "I'm", "!"}) TEST_ASSERT_TRUE(s.find(w) == std::string::npos);
  TEST_ASSERT_TRUE(s.size() < 400);   // one Telegram message; the review of 15 Dec added the next step
}

// E2-Z57 (PC-0557): a card held from boot came back in two bench sessions only after the device was powered off
// and on; a restart, a reflash and the rescan did not bring it back (lanes/E2-Z57/PROGRESS.md). The owner's notice
// names unplugging the power, says the Power off setting (a deep sleep, the card stays powered) is not enough, and
// never says a restart alone brings the card back. Both engines' held notices.
static void test_e2z57_the_held_notice_names_the_power_cycle() {
  for (const char* n : {nimbus::sdHeldFromBootNoticeE2(), nimbus::sdHeldUntilRestartNotice()}) {
    const std::string s = n;
    // The copy pass of 15 Dec 2026: the power cycle is named as unplugging the power and the battery (a physical
    // cut, not a setting), then the card itself, then the support reference.
    TEST_ASSERT_TRUE_MESSAGE(s.find("Unplug the power and battery for a few seconds") != std::string::npos, n);
    // E2-Z57 (PC-0557): the product's Power off keeps the card powered, so the line says it is not enough
    // (review copyc-7).
    TEST_ASSERT_TRUE_MESSAGE(s.find("(turning it off from the menu isn't enough)") != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("Unplug") < s.find("take the card out"), n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("(ref S08)") != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("Turn Nimbus off") == std::string::npos, n);   // the round-one words
    TEST_ASSERT_TRUE_MESSAGE(s.find("then restart") == std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("until Nimbus restarts") == std::string::npos, n);
    for (unsigned char c : s) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20 && c < 0x7F, "non-ASCII in the notice");
    for (const char* w : {" I ", " me ", " my ", "I'm", "!"}) TEST_ASSERT_TRUE(s.find(w) == std::string::npos);
  }
}

// E2-Z57 (PC-0563, PC-0564): the card recovery's line and notice say it is acting up, that everything is still saved,
// and that the card should be replaced (the copy pass of 15 Dec 2026: no "recovery step"); plain ASCII.
static void test_e2z57_the_recovery_line_and_notice_are_true_and_plain() {
  for (const char* n : {nimbus::sdRecoveryOnNotice(), nimbus::sdRecoveryOnHealthLine()}) {
    const std::string s = n;
    TEST_ASSERT_TRUE_MESSAGE(s.find("acting up") != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("saved") != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("replace") != std::string::npos, n);
    for (unsigned char c : s) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20 && c < 0x7F, "non-ASCII");
    for (const char* w : {" I ", " me ", " my ", "I'm", "!"}) TEST_ASSERT_TRUE(s.find(w) == std::string::npos);
  }
  TEST_ASSERT_TRUE(std::string(nimbus::sdRecoveryOnNotice()).find("(ref S09)") != std::string::npos);
}

// E2-B4 (ruling 187): with no card mounted at start the driver tells the device only "did not mount", so it cannot
// tell an empty slot from a fitted card that set up and then could not be read (lane E2-B3, the Light bench board).
// Every line for that state says no card is answering, never that none is fitted, and gives both ways out in order:
// power off (the power and any battery, ten seconds), then reseat or replace.
static bool hasCi(const std::string& s, const char* w) {
  std::string a = s, b = w;
  for (auto& c : a) c = (char)tolower((unsigned char)c);
  for (auto& c : b) c = (char)tolower((unsigned char)c);
  return a.find(b) != std::string::npos;
}
static void plainAscii(const std::string& s) {
  for (unsigned char c : s) TEST_ASSERT_TRUE_MESSAGE(c >= 0x20 && c < 0x7F, "non-ASCII");
  for (const char* w : {" I ", " me ", " my ", "I'm", "!"}) TEST_ASSERT_TRUE_MESSAGE(s.find(w) == std::string::npos, s.c_str());
}
static void test_e2b4_no_line_claims_that_no_card_is_fitted() {
  for (const char* n : {nimbus::sdNotAnsweringHealthLine(), nimbus::sdNotAnsweringProbeHint(),
                        nimbus::sdFlashTierLineE2(), nimbus::sdMenuNotAnswering(), nimbus::sdNotAnsweringStoreLabel()}) {
    const std::string s = n;
    // Says no card answers, or (the person's line since the copy pass) that the device isn't using one.
    TEST_ASSERT_TRUE_MESSAGE(hasCi(s, "answer") || hasCi(s, "isn't using a memory card"), n);
    for (const char* bad : {"card is fitted, so", "No memory card is fitted", "not detected", "no sd card", "not seen",
                            "none", "absent", "fit one"})
      TEST_ASSERT_FALSE_MESSAGE(hasCi(s, bad), n);
    plainAscii(s);
  }
}
static void test_e2b4_the_ways_out_come_in_order() {
  for (const char* n : {nimbus::sdNotAnsweringHealthLine(), nimbus::sdNotAnsweringProbeHint(), nimbus::sdFlashTierLineE2()}) {
    const std::string s = n;
    std::string low = s;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    // The copy pass of 15 Dec 2026: "reseat" is not a person's word; the card's way out is to take it out and push
    // it back in, still after the power.
    const size_t unplug = low.find("unplug"), reseat = low.find("push it back in");
    TEST_ASSERT_TRUE_MESSAGE(unplug != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(reseat != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(unplug < reseat, n);
    TEST_ASSERT_TRUE_MESSAGE(hasCi(s, "ten seconds"), n);
    TEST_ASSERT_FALSE_MESSAGE(hasCi(s, "reseat"), n);
  }
  // Every line with the ways out names the battery too (both board families can carry a pack; with one fitted,
  // pulling USB cuts nothing). Ruling 191 item 1: no exemption for the card check's short hint.
  for (const char* n : {nimbus::sdNotAnsweringHealthLine(), nimbus::sdNotAnsweringProbeHint(), nimbus::sdFlashTierLineE2()})
    TEST_ASSERT_TRUE_MESSAGE(hasCi(n, "battery"), n);
  // Engine 2's line says what it means for the person, with its support reference (no byte size).
  const std::string f = nimbus::sdFlashTierLineE2();
  TEST_ASSERT_TRUE(f.find("remembers less") != std::string::npos);
  TEST_ASSERT_TRUE(f.find("(ref S10)") != std::string::npos);
  TEST_ASSERT_TRUE(f.find("KB") == std::string::npos);
  // Ruling 191 item 3: the Settings row's value column holds 20 characters at 320 px (6 px a character, scale 1, in
  // 144 - 22 px); a retry cannot reach a card that never mounted, so the value says only that it does not answer.
  TEST_ASSERT_TRUE(std::string(nimbus::sdMenuNotAnswering()).size() <= 20);
  TEST_ASSERT_EQUAL_STRING("not answering", nimbus::sdMenuNotAnswering());
  TEST_ASSERT_TRUE(std::string(nimbus::sdNotAnsweringProbeHint()).size() <= 120);   // the probe's 288 B reply
}

// Ruling 191 item 4: engine 2's other internal-memory lines and the short form a head or a page reads never presume
// that no card is fitted.
static void test_r191_the_other_lines_for_the_same_state() {
  for (const char* n : {nimbus::sdFlashTierFullLineE2(), nimbus::sdFlashTierClosedLineE2(), nimbus::sdFlashTierLineE2()}) {
    const std::string s = n;
    if (s.find("fitted") != std::string::npos) TEST_ASSERT_TRUE_MESSAGE(s.find("If a card is fitted") != std::string::npos, n);
    TEST_ASSERT_TRUE_MESSAGE(s.find("from the time it is fitted") == std::string::npos, n);
    plainAscii(s);
  }
  TEST_ASSERT_TRUE(std::string(nimbus::sdFlashTierFullLineE2()).find("keeps a summary of them") != std::string::npos);
  TEST_ASSERT_TRUE(std::string(nimbus::sdFlashTierClosedLineE2()).find("closed with /clear") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("no memory card is answering", nimbus::sdNoCardAnsweringShort());
  // Ruling 193 items 1 and 4: the Memory page's store label with no card mounted, and the archive import's line for a
  // storage erase that did not finish on a mounted card (not "no card").
  TEST_ASSERT_EQUAL_STRING("flash /data (no card answering)", nimbus::sdFlashStoreLabel());
  const std::string erase = nimbus::sdEraseUnfinishedShort();
  TEST_ASSERT_TRUE(erase.find("erase") != std::string::npos && erase.find("restart") != std::string::npos);
  TEST_ASSERT_TRUE(erase.find("card is answering") == std::string::npos);
  plainAscii(erase);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_no_remount_unless_lost_and_memory_ok);
  RUN_TEST(test_remount_cadence);
  RUN_TEST(test_remount_across_millis_wrap);
  RUN_TEST(test_flush_cadence);
  RUN_TEST(test_owed_vectors_once_per_recovery);
  RUN_TEST(test_one_notice_per_outage_after_the_grace);
  RUN_TEST(test_flapping_card_is_rate_limited);
  RUN_TEST(test_notice_kind_names_its_words);
  RUN_TEST(test_notice_copy);
  RUN_TEST(test_e2z57_the_held_notice_names_the_power_cycle);
  RUN_TEST(test_e2z57_the_recovery_line_and_notice_are_true_and_plain);
  RUN_TEST(test_e2b4_no_line_claims_that_no_card_is_fitted);
  RUN_TEST(test_e2b4_the_ways_out_come_in_order);
  RUN_TEST(test_r191_the_other_lines_for_the_same_state);
  return UNITY_END();
}
