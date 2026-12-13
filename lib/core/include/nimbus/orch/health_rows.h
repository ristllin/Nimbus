#pragma once
#include <cstddef>
#include <cstdint>
#include <ArduinoJson.h>

#include <string>
#include <vector>

#include "nimbus/orch/provider_park.h"
#include "nimbus/sd_recovery.h"   // E2-B4: the card lines of the microSD row

#include <cstdio>

// health_rows - two Health rows the device could not show before (19 Oct triage):
// on 19 Oct /api/health read 9 ok and 1 degraded while the settings store had 0 B
// free and 266 failed writes and two providers were refusing for billing. The only
// storage row keyed on the profile-seed deferral, and the provider fault row was a
// test mask. The Providers row reads the one per-provider park. Pure and host-tested (test/test_health_rows); src/agent/health.cpp
// feeds the device's numbers, and system.health (the head's self-check) reads the
// same report.
namespace nimbus {
namespace orch {

struct HealthRow {
  std::string key, label, state, detail;   // state: "ok" | "degraded" | "absent" | "unknown"
};

// The settings store (NVS) as the reserve guard sees it.
struct SettingsStorageInputs {
  size_t freeEntries = 0;      // entries free right now
  size_t reserveEntries = 0;   // the reserve critical writes keep
  uint32_t failsSinceBoot = 0; // writes that did not land since start
  std::string lastFailKey;     // the last of them ("" when none)
  bool starved = false;        // the reserve could not be restored
};

// The Settings storage row: degraded when free entries are under the reserve, a
// save failed since start, or the reserve is starved, with
// "N saves failed since start, last <key>, M entries free". False (no row) on a
// healthy store, so a healthy device shows nothing new.
bool settingsStorageRow(const SettingsStorageInputs& in, HealthRow& out);

// The Providers row (the one per-provider park, nimbus/orch/provider_park.h): every
// provider the park holds closed (out of credit, a refused key, or paused), each in
// the park's own words with when it is checked again. Degraded while any is closed;
// ok ("every provider open") when every provider is open to every seam, so a
// provider that answers again clears it.
HealthRow providersRow(ProviderPark& park, uint32_t nowMs);

// The rows as text lines ("<label> | <state> | <detail>"), for the golden.
// The same park as GET /api/orch "parks": one object per closed provider, in the park's
// own words, with the reason and the next check: {provider, kind, status, why,
// recheckInS}. Reads only (never starts a re-check).
void parksJson(ProviderPark& park, uint32_t nowMs, JsonArray out);

std::string healthRowsText(const std::vector<HealthRow>& rows);

// E2-B4 (ruling 187): the microSD row by card state (src/agent/health.cpp feeds it). A card not mounted at start is
// "degraded" with the not-answering line, never "absent": the device cannot tell an empty slot from a fitted card
// that does not answer (nimbus/sd_recovery.h).
struct SdCardInputs {
  bool usable = true;       // the card latch is open (nimbus/sys/card_latch.h)
  bool held = false;        // the latch closed before memory opened: held until a power cycle
  bool mounted = false;     // the card mounted
  bool recoveryOn = false;  // it works only through the card recovery (an SPI-card board)
  double sizeGb = 0;        // its size when mounted
};
inline HealthRow sdCardRow(const SdCardInputs& in) {
  HealthRow r{"sd_card", "microSD card", "degraded", ""};
  if (!in.usable)
    r.detail = in.held ? "not answering (memory runs on flash; unplug the power and any battery, wait a few seconds, "
                         "plug it in again: Power off alone is not enough)"
                       : "not answering (checked again within a minute)";
  else if (in.mounted && in.recoveryOn)
    r.detail = sdRecoveryOnHealthLine();
  else if (in.mounted) {
    char b[24];
    snprintf(b, sizeof b, "%.1f GB", in.sizeGb);
    r.state = "ok";
    r.detail = b;
  } else
    r.detail = sdNotAnsweringHealthLine();
  return r;
}

// E2-B4: the audio rows name what the board has, from its own definition (solide::Board::audioKind): one ES8311
// codec on the Freenove board, an I2S microphone and a MAX98357A amplifier on the Solide board.
inline const char* audioRowLabel(bool codec, bool mic) {
  if (codec) return mic ? "Microphone (ES8311 codec)" : "Speaker (ES8311 codec)";
  return mic ? "Microphone (I\xc2\xb2S)" : "Speaker (MAX98357A)";
}

}  // namespace orch
}  // namespace nimbus
