#include <unity.h>

// Pure storage-tier decision (CUM-405): no Arduino, so it is host-tested here while
// memory_subsystem.cpp feeds it the real device inputs. Relative include - the
// native env compiles only test/ (build_src_filter -<*>), so we pull the header
// straight from src/ rather than through a library include path.
#include "../../src/agent/storage_tier.h"

using agent::memory::TierInputs;
using agent::memory::TierDecision;
using agent::memory::decideStorageTier;
using agent::memory::durableEraseMustRefuse;
using agent::memory::factoryEraseMustRefuse;
using agent::memory::importWaitsForCard;

void setUp() {}
void tearDown() {}

static TierDecision decide(bool mounted, bool prevSeen, bool cardData) {
  TierInputs in;
  in.mountedSd = mounted;
  in.prevSdSeen = prevSeen;
  in.cardHoldsData = cardData;
  return decideStorageTier(in);
}

// haveSd always mirrors mountedSd; the banner never depends on it directly.
static void test_haveSd_mirrors_mount() {
  TEST_ASSERT_TRUE(decide(true, false, false).haveSd);
  TEST_ASSERT_FALSE(decide(false, true, true).haveSd);
}

// A mounted card NEVER raises the banner - the live store is right there, whatever
// the stale previous-boot flag or a residual probe says.
static void test_mounted_never_banners() {
  TEST_ASSERT_FALSE(decide(true, false, false).sdMissingWithData);
  TEST_ASSERT_FALSE(decide(true, true, false).sdMissingWithData);
  TEST_ASSERT_FALSE(decide(true, false, true).sdMissingWithData);
  TEST_ASSERT_FALSE(decide(true, true, true).sdMissingWithData);
}

// The CUM-405 core case: no card mounted this boot, but a card was present the
// previous boot -> loud banner (this is the flaky-cold-joint-on-a-reboot path).
static void test_prev_seen_banners() {
  TEST_ASSERT_TRUE(decide(false, true, false).sdMissingWithData);
}

// No card mounted, but a non-empty vector blob is still readable off the raw card
// -> loud banner even with no prior flag (e.g. first boot after a flash).
static void test_card_data_banners() {
  TEST_ASSERT_TRUE(decide(false, false, true).sdMissingWithData);
}

// Genuinely card-less (no mount, never seen a card, nothing readable) -> NO banner.
// This is the honest degraded-flash device; nagging it would be the regression.
static void test_truly_cardless_quiet() {
  TEST_ASSERT_FALSE(decide(false, false, false).sdMissingWithData);
}

// RULING 2026-09-14: the Lumi failure mode. An SDMMC board where the sdSeen NVS
// write DROPPED (full NVS, CUM-389) so prevSdSeen=false, but the read-only probe now
// works (routed through solide::storage, not the dead SPI SD global) and finds the
// card + a non-empty /mem/vectors.bin. The banner MUST still fire from the probe alone
// - it cannot depend on a write a full-NVS device cannot make.
static void test_sdmmc_failed_nvs_still_banners() {
  // mounted=false (card not adopted this boot), prevSdSeen=false (NVS write dropped),
  // cardHoldsData=true (working probe). Banner fires.
  TEST_ASSERT_TRUE(decide(false, false, true).sdMissingWithData);
}

// RULING 2026-09-14: the fresh-device guard. A brand-new device that never had a card
// and holds an empty store: probe finds nothing (false) and no prior flag. There must
// be NO false-positive banner nagging an honest card-less device.
static void test_fresh_device_no_false_banner() {
  TEST_ASSERT_FALSE(decide(false, false, false).sdMissingWithData);
}

// Test the invariant, not the instance (AGENTS.md §3): assert the exact rule across
// ALL 8 input combinations. A new evidence source or a flipped condition that breaks
// "banner == not mounted AND (prev seen OR card has data)" fails here.
static void test_full_truth_table() {
  for (int m = 0; m < 2; m++)
    for (int p = 0; p < 2; p++)
      for (int c = 0; c < 2; c++) {
        const bool expectBanner = (m == 0) && (p == 1 || c == 1);
        TierDecision d = decide(m, p, c);
        TEST_ASSERT_EQUAL_MESSAGE(m == 1, d.haveSd, "haveSd must mirror mountedSd");
        TEST_ASSERT_EQUAL_MESSAGE(expectBanner, d.sdMissingWithData,
                                  "banner == !mounted && (prevSeen || cardHoldsData)");
      }
}

// Factory-erase refusal truth table (2026-09-29 review): refuse whenever the
// memories could survive on a reseatable card the erase cannot reach - the
// CUM-405 banner state (card absent at boot, evidence of data) OR a store card
// demoted/pulled since boot. Full 8-case table so a new input cannot ship with
// only its happy path pinned.
static void test_factory_erase_refusal_truth_table() {
  for (int banner = 0; banner <= 1; banner++)
    for (int onSd = 0; onSd <= 1; onSd++)
      for (int alive = 0; alive <= 1; alive++) {
        const bool expect = banner == 1 || (onSd == 1 && alive == 0);
        TEST_ASSERT_EQUAL_MESSAGE(
            expect, factoryEraseMustRefuse(banner, onSd, alive),
            "refuse == sdMissingWithData || (storeOnSd && !storeSdAlive)");
      }
}

// Review of wave 2, item 6: Erase Storage on a boot where the card latch held the card before memory opened
// wiped flash and left the card's memories: it refuses then, as it does for a store card lost since boot.
static void test_durable_erase_refuses_when_the_card_was_held_at_boot() {
  for (int onSd = 0; onSd <= 1; onSd++)
    for (int alive = 0; alive <= 1; alive++)
      for (int held = 0; held <= 1; held++)
        TEST_ASSERT_EQUAL_MESSAGE(held == 1 || (onSd == 1 && alive == 0), durableEraseMustRefuse(onSd, alive, held),
                                  "refuse == (storeOnSd && !storeSdAlive) || cardFaultAtBoot");
}

// Lane E2-CARD1 (CUM-1037): a start on internal flash while a card that holds the memories is not reached waits with
// the import; so does a second such start, whose prevSdSeen the first one cleared (the record); a device that never
// had a card does not; a start with the card never waits. Two boots without the card, as the device runs them: the
// first sees the banner (prevSdSeen) and leaves the record; the second has no banner and still waits.
static void test_card1_the_import_waits_for_a_card_that_holds_the_memories() {
  for (int flash = 0; flash <= 1; flash++)
    for (int banner = 0; banner <= 1; banner++)
      for (int rec = 0; rec <= 1; rec++)
        TEST_ASSERT_EQUAL(flash == 1 && (banner == 1 || rec == 1), importWaitsForCard(flash, banner, rec));
  TierInputs first;
  first.prevSdSeen = true;
  const bool banner1 = decideStorageTier(first).sdMissingWithData;
  TEST_ASSERT_TRUE(importWaitsForCard(true, banner1, false));
  TierInputs second;   // prevSdSeen was written false by the first boot without the card
  const bool banner2 = decideStorageTier(second).sdMissingWithData;
  TEST_ASSERT_FALSE(banner2);
  TEST_ASSERT_TRUE(importWaitsForCard(true, banner2, /*recorded by the first=*/banner1));
  TEST_ASSERT_FALSE(importWaitsForCard(true, decideStorageTier(TierInputs{}).sdMissingWithData, false));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_factory_erase_refusal_truth_table);
  RUN_TEST(test_durable_erase_refuses_when_the_card_was_held_at_boot);
  RUN_TEST(test_haveSd_mirrors_mount);
  RUN_TEST(test_mounted_never_banners);
  RUN_TEST(test_prev_seen_banners);
  RUN_TEST(test_card_data_banners);
  RUN_TEST(test_truly_cardless_quiet);
  RUN_TEST(test_sdmmc_failed_nvs_still_banners);
  RUN_TEST(test_fresh_device_no_false_banner);
  RUN_TEST(test_full_truth_table);
  RUN_TEST(test_card1_the_import_waits_for_a_card_that_holds_the_memories);
  return UNITY_END();
}
