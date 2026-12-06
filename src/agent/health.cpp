#include "health.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Esp.h>
#include <solide/board.h>        // board().hasRing - name the LED row truthfully (CUM-514)
#include <solide/storage.h>

#include "memory_subsystem.h"
#include "telegram.h"
#include "store.h"                    // profileSeedDeferredNvsFull() - NVS-full hint (CUM-408)
#include "provider_verify.h"          // anyDeferredStuck() - low-memory verify hint (CUM-447)
#include "../sys/errlog_fs.h"         // durableSkipped()/durableBytes() - durable log row (CUM-407/409)
#include "hw/hal_status.h"
#include "fs_atomic.h"                // flashMounted() - internal storage row
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: the dream turn (tools/engine/guard_files.txt)
#include "dream_subsystem.h"          // status() - did the last night save its state
#endif
#include "nimbus/fault.h"
#include "nimbus/sys/card_latch.h"     // E2-Z10: the card fault latch (not answering)
#include "nimbus/orch/provider_park.h"  // the one per-provider park - the Providers row (L19-8)
#include "nimbus/orch/health_rows.h"     // the Settings storage and Providers rows (portable)
#include "nimbus/store/nvs_reserve.h"    // kNvsReserveEntries
#include "../sys/config_nvs.h"           // persistFailures / lastPersistFailKey
#include "../sys/nvs_guard.h"            // nvsAvailableEntries / nvsGuardStats
#include "../sys/card_recovery_spi.h"     // E2-Z57: the card recovery's state
#include "nimbus/sd_recovery.h"           // E2-Z57: sdRecoveryOnHealthLine (PC-0563)

namespace agent::health {

namespace {
// Last acoustic-loopback verdict (set by the /api/audio/loopback handler). 0 =
// never run. Single aligned writes -> no lock needed across tasks.
volatile bool     s_lbTone = false;
volatile uint32_t s_lbWhenMs = 0;

const char* kOk = "ok", *kDegraded = "degraded", *kAbsent = "absent", *kUnknown = "unknown";

struct Row { String key; String label; const char* state; String detail; };

// The Providers row (L19-8): every provider the one park holds closed - out of
// credit, a refused key, or paused - with when it is checked again. Degraded while
// any is closed; ok when every provider is open to every seam. The words come from
// the portable builder (nimbus/orch/health_rows.h, host-tested).
Row providersRow() {
  const nimbus::orch::HealthRow r = nimbus::orch::providersRow(nimbus::orch::providerPark(), (uint32_t)millis());
  return {"providers", "Providers", r.state == "ok" ? kOk : kDegraded, r.detail.c_str()};
}

// Per-capability evidence from the SINGLE tests too (owner 2026-07-16: pressing
// "Mic test"/"Speaker test" left the rows Unknown forever - only the loopback fed
// the verdict). The loopback stays the STRONGEST evidence (acoustic proof of both
// ends); a mic sample proves the mic path returns real data; a beep proves the TX
// path drove the amp (acoustically unverified - the wording says so).
bool     s_micOk = false;   uint32_t s_micWhenMs = 0;
bool     s_beepOk = false;  uint32_t s_beepWhenMs = 0;

// A capability the firmware can't confirm without an active probe (mic/speaker):
// present per the build; verdict from the freshest evidence, else "verify".
Row audioRow(const char* key, const char* label, bool faulted, bool isMic) {
  if (faulted) return {key, label, kAbsent, "fault-injected (test)"};
  const bool     haveSingle = isMic ? (s_micWhenMs != 0) : (s_beepWhenMs != 0);
  const bool     singleOk   = isMic ? s_micOk : s_beepOk;
  const uint32_t singleMs   = isMic ? s_micWhenMs : s_beepWhenMs;
  // Freshest evidence wins so a new single test updates a stale loopback verdict.
  if (s_lbWhenMs != 0 && (!haveSingle || (int32_t)(s_lbWhenMs - singleMs) >= 0)) {
    const uint32_t ageS = (millis() - s_lbWhenMs) / 1000;
    String d = String("last loopback ") + (s_lbTone ? "PASSED" : "FAILED") + " " + ageS + "s ago";
    return {key, label, s_lbTone ? kOk : kDegraded, d};
  }
  if (haveSingle) {
    const uint32_t ageS = (millis() - singleMs) / 1000;
    String d = isMic
        ? (String(singleOk ? "mic sampled OK " : "mic returned NO samples ") + ageS + "s ago")
        : (String(singleOk ? "beep driven OK " : "beep FAILED ") + ageS +
           "s ago" + (singleOk ? " (acoustically unverified - run loopback)" : ""));
    return {key, label, singleOk ? kOk : kDegraded, d};
  }
  return {key, label, kUnknown, "wired; run the loopback test to verify"};
}

// Internal storage (LittleFS): settings, routines, the member table and the nightly
// dream state live here. Not mounted means none of them can be saved; the dream's own
// timeline row says the same ("state not saved (storage not mounted)").
Row flashRow() {
  const char* key = "flash";
  const char* label = "Internal storage";
  if (!agent::flashMounted())
    return {key, label, kDegraded,
            "not mounted: settings, routines and nightly memory upkeep cannot be saved"};
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  const agent::dream::Status ds = agent::dream::status();
  if (ds.known && !ds.stateSaved)
    return {key, label, kDegraded,
            String("mounted; the last nightly upkeep could not save its state (") + ds.stateWhy + ")"};
#endif
  return {key, label, kOk, "mounted"};
}
}  // namespace

namespace {
// Settings storage (19 Oct triage): degraded when free entries are under the
// reserve, a save failed since start, or the reserve is starved (the portable rule,
// nimbus/orch/health_rows.h). The older profile-seed deferral (CUM-408) rides the
// same row.
int addStoreRow(Row* rows, int n, int cap) {
  nimbus::orch::SettingsStorageInputs in;
  in.freeEntries = nimbus::sys::nvsAvailableEntries();
  in.reserveEntries = nimbus::store::kNvsReserveEntries;
  in.failsSinceBoot = nimbus::sys::persistFailures();
  in.lastFailKey = nimbus::sys::lastPersistFailKey().c_str();
  in.starved = nimbus::sys::nvsGuardStats().starved;
  nimbus::orch::HealthRow hr;
  const bool seedDeferred = agent::store::profileSeedDeferredNvsFull();
  if (nimbus::orch::settingsStorageRow(in, hr)) {
    if (seedDeferred) hr.detail += " Profile defaults are waiting for space.";
    if (n < cap) rows[n++] = {"nvs", "Settings storage", kDegraded, hr.detail.c_str()};
  } else if (seedDeferred && n < cap) {
    rows[n++] = {"nvs", "Settings storage", kDegraded,
                 "NVS full: profile defaults deferred, free space to apply them"};
  }
  return n;
}
}  // namespace

void recordLoopback(bool tonePresent, uint32_t whenMs) {
  s_lbTone = tonePresent;
  s_lbWhenMs = whenMs ? whenMs : 1;   // never 0 (0 means "never run")
}

void recordMicSample(bool ok, uint32_t whenMs) {
  s_micOk = ok;
  s_micWhenMs = whenMs ? whenMs : 1;
}

void recordBeep(bool ok, uint32_t whenMs) {
  s_beepOk = ok;
  s_beepWhenMs = whenMs ? whenMs : 1;
}

std::string reportJson(const Env& env) {
  using nimbus::fault::active;
  using nimbus::fault::Cap;
  const nimbus::hw::HalHealth& hal = nimbus::hw::halHealth();

  Row rows[20];   // the fixed rows plus the Settings storage row
  int n = 0;

  // LED ring + color panel: HAL begin-result AND not fault-injected. CUM-514: a
  // ringless board (the Freenove all-in-one) has one status LED, and calling it an
  // "LED ring" contradicted the board identity the head now states.
  rows[n++] = {"led", solide::board().hasRing ? "LED ring" : "Status LED",
               active(Cap::LED) ? kAbsent : (hal.leds ? kOk : kDegraded),
               active(Cap::LED) ? "fault-injected (test)" : (hal.leds ? "up" : "init failed")};
  // Display: "up" from a begin() that succeeded at boot is not proof the
  // controller is still on the SPI bus. env.panelNotResponding is the debounced
  // live verdict (the driver's RDDST-based healthy() read stops matching the mode
  // we wrote) - the honest signal that replaces the hardwired "up" that shipped on
  // the owner's nimbus-light, whose black glass read "ok" with zero live measurement.
  // On a shared-MISO solide board that verdict cannot be maintained (the poll is
  // gated to keep touch alive), so env.panelLivenessKnown is false and the row reads
  // "unverified" (kUnknown), never "ok" - the same honesty as a null panelPixOk: a
  // signal that is not measured must never render as a healthy pass (CUM-423).
  const char* screenState =
      active(Cap::SCREEN) ? kAbsent
      : !hal.display      ? kDegraded
      : env.panelNotResponding ? kDegraded
      : !env.panelLivenessKnown ? kUnknown
                                : kOk;
  const char* screenDetail =
      active(Cap::SCREEN) ? "fault-injected (test)"
      : !hal.display      ? "init failed"
      : env.panelNotResponding ? "display not responding"
      : !env.panelLivenessKnown
          ? "bound; cannot self-check on this board, look at the screen"
          : "up";
  rows[n++] = {"screen", "Display (color touch)", screenState, screenDetail};
  // Touch: "up" from a begin() that succeeded at boot is not proof the controller
  // is still alive. On a resistive board a dead controller (MISO stuck high) reads
  // as degraded via env.touchDegraded even though hal.touch was true at boot - the
  // honest signal that used to be a hardwired "ok" (FIX 4).
  rows[n++] = {"touch", "Touch panel",
               !hal.touch ? kDegraded : (env.touchDegraded ? kDegraded : kOk),
               !hal.touch ? "touch init failed"
                          : (env.touchDegraded ? "touch not responding" : "touch up")};

  // Audio (active-probe capabilities).
  rows[n++] = audioRow("mic", "Microphone (I²S)", active(Cap::MIC), /*isMic=*/true);
  rows[n++] = audioRow("speaker", "Speaker (MAX98357A)", active(Cap::SPEAKER), /*isMic=*/false);

  // Storage: the SD reader/card + the memory tier it backs.
  {
    const bool mounted = solide::storage::available();
    // E2-Z10: a card that answered this boot and then stopped is not answering, never
    // "ok" (still mounted) or "absent" (a failed remount unmounts it). PC-0446.
    if (!nimbus::card::usable())
      rows[n++] = {"sd_card", "microSD card", kDegraded,
                   nimbus::card::heldUntilRestart()
                       // E2-Z57 (PC-0556): only a power cycle brought such a card back on the bench; the product's
                       // Power off is a deep sleep that keeps the card powered.
                       ? String("not answering (memory runs on flash; unplug the power and the battery, if fitted, "
                                "wait a few seconds and plug it in again: Power off alone is not enough)")
                       : String("not answering (checked again within a minute)")};
    else if (mounted && nimbus::cardrec::on())   // E2-Z57 (PC-0563): it works because the card recovery runs
      rows[n++] = {"sd_card", "microSD card", kDegraded, String(nimbus::sdRecoveryOnHealthLine())};
    else
      rows[n++] = {"sd_card", "microSD card",
                   mounted ? kOk : kAbsent,
                   mounted ? (String((double)solide::storage::cardSizeMB() / 1024.0, 1) + " GB")
                           : String("not detected (memory runs degraded on flash)")};
  }
  {
    agent::memory::Stats ms = agent::memory::stats();
    const char* st = active(Cap::MEMORY) ? kAbsent
                     : (ms.flashFull ? kDegraded : (hal.memory ? kOk : kDegraded));
    String d = String(ms.vectorCount) + "/" + ms.maxVectors + " vectors, " +
               (ms.sdPresent ? "SD /mem" : "flash /data") + (ms.flashFull ? ", FLASH FULL" : "");
    // CUM-447: a provider key verify skipped for low working memory and still stuck
    // past the retry window - one honest line so the owner knows it is memory, not the
    // key, and that it clears on its own when memory frees up.
    if (agent::provider_verify::anyDeferredStuck())
      d += ", provider key check waiting on free memory";
    rows[n++] = {"memory", "Memory subsystem", st, d};
  }
  rows[n++] = flashRow();

  // PSRAM (the 8 MB pool TLS + the VDB working set live in).
  {
    const uint32_t ps = ESP.getFreePsram();
    rows[n++] = {"psram", "PSRAM",
                 ps > 0 ? kOk : kAbsent,
                 ps > 0 ? (String(ps / 1024) + " KB free of " + (ESP.getPsramSize() / 1024) + " KB")
                        : String("absent")};
  }

  // WiFi / BLE / battery / telegram - the caller-supplied env bits.
  if (env.wifiKnown)
    rows[n++] = {"wifi", "Wi-Fi", env.wifiUp ? kOk : kDegraded,
                 env.wifiUp ? (String("connected ") + env.wifiRssi + " dBm") : String("down")};
  if (env.bleAvail)
    rows[n++] = {"ble", "Bluetooth LE",
                 env.bleConnected ? kOk : (env.bleOn ? kDegraded : kAbsent),
                 env.bleConnected ? "linked" : (env.bleOn ? "advertising" : "off")};
  // Battery: a valid gauge shows percent. An INVALID reading has two honest cases
  // the old row conflated as "desk-powered": monitoring off (genuinely no pack) is
  // absent, and monitoring ON with a persistently invalid reading is degraded ONLY
  // when a pack is known to have once worked (FIX 3, evidence-gated: v4.4.8
  // shipped the gate-less version and false-alarmed on solide boards used
  // desk-powered with no pack, where monitoring defaults ON and the floating
  // sense pin reads invalid forever). battSenseMissing is the debounced
  // (monitoring-on AND invalid AND everSawValid) verdict from battery_sense.h,
  // so a desk board - monitoring off OR no pack history - stays absent.
  rows[n++] = {"battery", "Battery",
               env.battValid ? kOk : (env.battSenseMissing ? kDegraded : kAbsent),
               // Percent only - no "(ext power)" claim: that flag is a voltage-trend
               // inference with no charge-detect hardware behind it, and the model
               // was repeating it to the owner as fact (2026-07-16).
               env.battValid ? (String(env.battPct) + "%")
                             : (env.battSenseMissing ? String("battery sense not detected")
                                                     : String("no gauge (desk-powered)"))};
  // Telegram: "configured" from a token that verified ONCE (getMe) is not proof
  // the token still works. authRejected() is the debounced live verdict - repeated
  // poll auth failures (401/403) after the token was revoked - and it reads
  // degraded here with the fix-it copy, matching /api/orch (tgAuthFail / tgVerify=0)
  // so the two never disagree (CUM-308, the same honest-status class as the panel
  // and touch rows above).
  {
    const bool tgOn = agent::telegram::enabled();
    const bool tgRejected = tgOn && agent::telegram::authRejected();
    rows[n++] = {"telegram", "Telegram",
                 !tgOn ? kAbsent : (tgRejected ? kDegraded : kOk),
                 !tgOn ? "no token/allowlist"
                       : (tgRejected ? "Telegram token rejected - set a new bot token"
                                     : "configured")};
  }

  rows[n++] = providersRow();

  // Durable error log (CUM-407/CUM-409): surface the flash-wear byte count and any
  // lines the durable log dropped under card-lock contention. Degraded only when lines
  // were dropped (a best-effort limitation, never a silent loss - the count is also
  // recorded in the log itself), never a hard fault.
  {
    const uint32_t dropped = nimbus::errlog::durableSkipped();
    String d = String((unsigned)(nimbus::errlog::durableBytes() / 1024)) + " KB written this boot";
    if (dropped) d += String(", ") + dropped + " line(s) dropped under contention";
    rows[n++] = {"log", "Durable log", dropped ? kDegraded : kOk, d};
  }
  n = addStoreRow(rows, n, sizeof(rows) / sizeof(rows[0]));

  JsonDocument d;
  JsonArray arr = d["components"].to<JsonArray>();
  int ok = 0, deg = 0, abs_ = 0;
  for (int i = 0; i < n; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["key"] = rows[i].key;
    o["label"] = rows[i].label;
    o["state"] = rows[i].state;
    o["detail"] = rows[i].detail;
    if (rows[i].state == kOk) ok++;
    else if (rows[i].state == kDegraded) deg++;
    else if (rows[i].state == kAbsent) abs_++;
  }
  d["ok"] = ok;
  d["degraded"] = deg;
  d["absent"] = abs_;
  std::string out;
  serializeJson(d, out);
  return out;
}

}  // namespace agent::health
