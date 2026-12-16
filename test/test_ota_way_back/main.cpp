// Lane E2-P-REL: the way back (nimbus/ota/way_back.h). An engine-2 device (v5.9.x) installs a
// release of the earlier engine (v5.2.x) only when the owner asks twice (/update back, then
// /update back yes) after a fresh check of the stable manifest; never a same or newer release,
// never on a stale or failed check.
#include <unity.h>

#include <cstring>
#include <string>

#include "nimbus/ota/way_back.h"

using namespace nimbus::ota;

static BackAsk settled(const char* latest, bool confirm) {
  BackAsk a;
  a.confirm = confirm;
  a.checkedOnStable = true;
  a.state = "up-to-date";
  a.running = "v5.9.0";
  a.latest = latest;
  return a;
}

void test_the_owner_walks_back_to_an_engine1_release() {
  BackAsk a = settled("v5.1.2", false);   // the stale verdict of an earlier check
  a.checkedOnStable = false;
  a.state = "up-to-date";
  TEST_ASSERT_EQUAL_INT(int(BackStep::StartCheck), int(backStep(a)));   // first ask: switch and check
  a.checkedOnStable = true;
  a.state = "checking";
  TEST_ASSERT_EQUAL_INT(int(BackStep::Waiting), int(backStep(a)));
  a = settled("v5.2.1", false);
  TEST_ASSERT_EQUAL_INT(int(BackStep::Offer), int(backStep(a)));        // older: offered, not installed
  a.confirm = true;
  TEST_ASSERT_EQUAL_INT(int(BackStep::Install), int(backStep(a)));      // confirmed: forced install
}

void test_never_a_same_newer_or_unreadable_release() {
  for (const char* latest : {"v5.9.0", "v5.9.0-rc2", "v5.9.1", "v6.0.0", "garbage"}) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(int(BackStep::NothingOlder), int(backStep(settled(latest, true))), latest);
    TEST_ASSERT_EQUAL_INT_MESSAGE(int(BackStep::NothingOlder), int(backStep(settled(latest, false))), latest);
  }
}

// Lane E2-Z65 (board session thirteen, Part A4): a settled check with no stable version means the manifest has no
// image for this device's release type (or no release exists). It is never "(none found) is not older than this
// firmware": the line names the type and the way that does work (USB, the web flasher, which also sets the type).
void test_e2z65_no_image_for_this_type_says_so_and_names_the_usb_way() {
  for (bool confirm : {false, true}) {
    BackAsk a = settled("", confirm);
    a.type = "esp32s3";
    TEST_ASSERT_EQUAL_INT(int(BackStep::NoImage), int(backStep(a)));
  }
  // E2-COPYC (the copy pass of 15 Dec 2026): the type is a slug, so it stays out of the line. Lane E2-FLIP: after the
  // flip the web flasher installs the latest version (no way BACK), so the line says only what is true, with its
  // support reference; the cable steps are on the support row (U05).
  const std::string line = backLine(BackStep::NoImage, "", "v5.9.0", "test");
  TEST_ASSERT_EQUAL_STRING("This device can't go back over Wi-Fi. (ref U05)", line.c_str());
  TEST_ASSERT_TRUE(line.find("flash") == std::string::npos);
  TEST_ASSERT_TRUE(line.find("(ref U05)") != std::string::npos);
  TEST_ASSERT_TRUE(line.find("test") == std::string::npos);
  TEST_ASSERT_TRUE(line.find("none found") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING(line.c_str(), backLine(BackStep::NoImage, "", "v5.9.0", "").c_str());
}

// Round two, claims 1 and 3: a version an earlier check left (here a candidate's) never stands for the stable release.
// The glue clears it when a check settles with no image; the step reads why the check settled, so even a stale
// version gives the no-image answer, never "(v5.9.1) is not older than this firmware".
void test_e2z65_r2_a_stale_candidate_version_never_reads_as_the_stable_release() {
  BackAsk a = settled("v5.9.1", false);
  a.type = "nimbus-tft";
  a.settle = CheckSettle::NoImage;
  TEST_ASSERT_EQUAL_INT(int(BackStep::NoImage), int(backStep(a)));
  a = settled("v5.1.2", true);   // older than this firmware, but not the stable release: never offered or installed
  a.settle = CheckSettle::NoImage;
  TEST_ASSERT_EQUAL_INT(int(BackStep::NoImage), int(backStep(a)));
}

// Round two, claim 2: no stable release published (HTTP 404, a fork, between releases) is told apart from no image for
// this type, and its line says that, not that the type has no image.
void test_e2z65_r2_no_stable_release_is_its_own_answer() {
  BackAsk a = settled("", false);
  a.type = "nimbus-tft";
  a.settle = CheckSettle::NoRelease;
  TEST_ASSERT_EQUAL_INT(int(BackStep::NoRelease), int(backStep(a)));
  const std::string line = backLine(BackStep::NoRelease, "", "v5.9.0", "nimbus-tft");
  TEST_ASSERT_TRUE_MESSAGE(line.find("no earlier version") != std::string::npos, line.c_str());
  TEST_ASSERT_TRUE(line.find("USB") == std::string::npos);   // not the no-image answer
  TEST_ASSERT_TRUE(line.find("nimbus-tft") == std::string::npos);
  TEST_ASSERT_TRUE(line.find("none found") == std::string::npos);
}

// Round two, claim 5: a build with no release type at all (a stored type of the wrong family resolves to "") settles
// as no image before any fetch, so the owner reads the no-image line (the cable, ref U05), not an
// endless "Couldn't check the stable release".
void test_e2z65_r2_no_type_at_all_settles_as_no_image_and_says_not_set() {
  TEST_ASSERT_EQUAL_STRING("variant", typeRefusal(""));
  TEST_ASSERT_EQUAL_STRING("variant", typeRefusal(nullptr));
  TEST_ASSERT_NULL(typeRefusal("nimbus-tft"));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::NoImage), int(settleOf("variant")));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::NoRelease), int(settleOf("no-release")));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::Found), int(settleOf(nullptr)));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::Error), int(settleOf("schema")));
  BackAsk a = settled("", false);
  a.type = "";
  a.settle = settleOf(typeRefusal(""));
  TEST_ASSERT_EQUAL_INT(int(BackStep::NoImage), int(backStep(a)));
  TEST_ASSERT_TRUE(backLine(backStep(a), "", "v5.9.0", a.type).find("(ref U05)") != std::string::npos);
}

// Closing check: on the candidate channel, a stable "no image" next to a candidate fetch that failed on the network
// is an error (retried, the seen version kept, otaNoImage not set), never a settled "no image" that would tell the
// owner to reinstall while an image for this type is published on the channel.
void test_e2z65_r3_a_candidate_network_failure_stays_an_error() {
  for (const char* netErr : {"fetch", "alloc", "url"})
    TEST_ASSERT_EQUAL_INT_MESSAGE(int(CheckSettle::Error), int(settleOf(noPickReason("variant", netErr, true))), netErr);
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::NoRelease), int(settleOf(noPickReason("variant", "no-release", true))));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::NoImage), int(settleOf(noPickReason("variant", "variant", true))));
  TEST_ASSERT_EQUAL_INT(int(CheckSettle::NoImage), int(settleOf(noPickReason("variant", "stable channel", false))));
  TEST_ASSERT_EQUAL_STRING("fetch", noPickReason("fetch", "variant", true));   // a stable error stays one
}

void test_no_install_without_a_fresh_settled_check() {
  for (const char* st : {"idle", "checking", "error", "downloading"}) {
    BackAsk a = settled("v5.2.1", true);
    a.state = st;
    TEST_ASSERT_TRUE_MESSAGE(backStep(a) != BackStep::Install, st);
  }
  BackAsk stale = settled("v5.2.1", true);
  stale.checkedOnStable = false;   // the verdict may be the candidate manifest's
  TEST_ASSERT_EQUAL_INT(int(BackStep::StartCheck), int(backStep(stale)));
  BackAsk busy = settled("v5.2.1", true);
  busy.installing = true;
  TEST_ASSERT_EQUAL_INT(int(BackStep::Busy), int(backStep(busy)));
  BackAsk none = settled("v5.2.1", true);
  none.state = "unsupported";
  TEST_ASSERT_EQUAL_INT(int(BackStep::Unsupported), int(backStep(none)));
}

// Lane E2-REP4: the forced install of the way back applies the battery gate a normal install applies:
// low and not on power, it is not started and the owner is told to connect power.
void test_the_way_back_checks_the_battery_like_a_normal_install() {
  for (int pct : {10, 39, 40, 90})
    for (bool power : {false, true}) {
      InstallGateInput gi;
      gi.battPct = pct;
      gi.onExternalPower = power;
      BackAsk a = settled("v5.2.1", true);
      a.needPower = installGate(gi) == InstallGate::NeedPower;
      const BackStep want = (pct < kManualBattFloorPct && !power) ? BackStep::NeedPower : BackStep::Install;
      TEST_ASSERT_EQUAL_INT(int(want), int(backStep(a)));
    }
  BackAsk offer = settled("v5.2.1", false);
  offer.needPower = true;
  TEST_ASSERT_EQUAL_INT(int(BackStep::Offer), int(backStep(offer)));   // only the install itself waits
  TEST_ASSERT_TRUE(backLine(BackStep::NeedPower, "v5.2.1", "v5.9.0").find("Plug the device in") != std::string::npos);
}

void test_every_line_is_plain_and_names_the_versions() {
  for (int s = int(BackStep::Busy); s <= int(BackStep::NoRelease); ++s) {
    const std::string line = backLine(BackStep(s), "v5.2.1", "v5.9.0");
    TEST_ASSERT_FALSE(line.empty());
    TEST_ASSERT_TRUE(line.find('"') == std::string::npos);
    TEST_ASSERT_TRUE(line.find("\xE2\x80\x94") == std::string::npos);   // no em dash
  }
  TEST_ASSERT_TRUE(backLine(BackStep::Offer, "v5.2.1", "v5.9.0").find("v5.2.1") != std::string::npos);
  TEST_ASSERT_TRUE(backLine(BackStep::Offer, "v5.2.1", "v5.9.0").find("/update back yes") != std::string::npos);
  TEST_ASSERT_TRUE(backLine(BackStep::Install, "v5.2.1", "v5.9.0").find("stay") != std::string::npos);
}

// Lane E2-FLIP: on v6.0.0 nothing older exists over Wi-Fi, and the web flasher installs the latest version (v6.0.0
// itself), so the line sends the person nowhere that does not work; the cable way back is on support's row (U08).
void test_nothing_older_names_the_cable_way() {
  const std::string line = backLine(BackStep::NothingOlder, "v6.0.0", "v6.0.0");
  TEST_ASSERT_EQUAL_STRING("There's no earlier version to go back to over Wi-Fi (you're on v6.0.0). (ref U08)",
                           line.c_str());
  TEST_ASSERT_TRUE(line.find("flash") == std::string::npos);   // the web flasher is no way back from the latest
}

// Lane E2-Z3 (G75): the way back keeps files, rules and the conversation, and says that the notes saved on
// engine 2 stay on the device but the older release does not use them (it never reads /data/notes).
void test_the_way_back_says_what_the_older_release_does_not_use() {
  for (BackStep s : {BackStep::Offer, BackStep::Install}) {
    const std::string line = backLine(s, "v5.2.1", "v5.9.0");
    TEST_ASSERT_TRUE(line.find("Your files, rules and conversations stay.") != std::string::npos);
    TEST_ASSERT_TRUE(line.find("Files, notes and") == std::string::npos);
  }
  // E2-COPYC: the offer says it in the person's words: what was learned on this version is not used, and kept.
  const std::string offer = backLine(BackStep::Offer, "v5.2.1", "v5.9.0");
  TEST_ASSERT_TRUE(offer.find("won't use what it learned since v5.9.0") != std::string::npos);
  TEST_ASSERT_TRUE(offer.find("nothing is deleted") != std::string::npos);
}

// Item 15 of the copy pass: "/update back yes" that could not start says the cause's own step in words that fit
// going back, never the raw code; only an unknown cause carries (ref U03).
void test_the_way_back_refusal_names_its_cause_not_the_code() {
  for (const char* c : {"need-power", "no-wifi", "unsupported", "busy", "low-heap", "not-available", "task", ""}) {
    const std::string l = backRefusalLine(c);
    TEST_ASSERT_FALSE(l.empty());
    if (*c) TEST_ASSERT_TRUE_MESSAGE(l.find(std::string("(") + c + ")") == std::string::npos, c);
    const bool unknown = !*c || !strcmp(c, "task");
    TEST_ASSERT_EQUAL_MESSAGE(unknown, l.find("(ref U03)") != std::string::npos, c);
  }
  TEST_ASSERT_TRUE(backRefusalLine("need-power").find("/update back yes") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("This device can't go back over Wi-Fi. (ref U05)", backRefusalLine("unsupported").c_str());
  TEST_ASSERT_EQUAL_STRING("This device can't go back over Wi-Fi. (ref U05)",
                           backCheckRefusalLine("unsupported").c_str());
  TEST_ASSERT_EQUAL_STRING(checkRefusalCopy("no-wifi"), backCheckRefusalLine("no-wifi").c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_owner_walks_back_to_an_engine1_release);
  RUN_TEST(test_never_a_same_newer_or_unreadable_release);
  RUN_TEST(test_no_install_without_a_fresh_settled_check);
  RUN_TEST(test_e2z65_no_image_for_this_type_says_so_and_names_the_usb_way);
  RUN_TEST(test_e2z65_r2_a_stale_candidate_version_never_reads_as_the_stable_release);
  RUN_TEST(test_e2z65_r2_no_stable_release_is_its_own_answer);
  RUN_TEST(test_e2z65_r2_no_type_at_all_settles_as_no_image_and_says_not_set);
  RUN_TEST(test_e2z65_r3_a_candidate_network_failure_stays_an_error);
  RUN_TEST(test_the_way_back_checks_the_battery_like_a_normal_install);
  RUN_TEST(test_every_line_is_plain_and_names_the_versions);
  RUN_TEST(test_the_way_back_says_what_the_older_release_does_not_use);
  RUN_TEST(test_the_way_back_refusal_names_its_cause_not_the_code);
  RUN_TEST(test_nothing_older_names_the_cable_way);
  return UNITY_END();
}
