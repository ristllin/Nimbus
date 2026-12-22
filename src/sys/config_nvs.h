#pragma once
#include <Arduino.h>   // String - the deviceName accessors below

#include <solide/memory.h>

#include "nimbus/profile.h"
#include "nimbus/store/persist.h"   // PersistLedger + NvsUsage (CUM-479, host-tested)
#include "nimbus/store/nvs_diag.h"  // RecentFails + the failure log line (host-tested)
#include "sys/nvs_guard.h"          // the reserve: nvsAdmit before a write that grows NVS

// config_nvs - device persistence glue for the portable Config and the active
// operating Mode (plan §3.1 profiles, §3.6 mode_manager: "NVS-persisted,
// switchable via menu/web").
//
// This is the thin device edge: the versioned, host-tested serialization lives
// in nimbus/config_store (serialize/deserialize); here we only move it to and from
// the settings storage (NVS), which every board has and opens first at start-up: the
// Config as one text key, the Mode as an int. No memory card is needed (lane
// E2-FIX611: until v6.1.0 the Config was a file on an SPI card, so a board with
// another card slot, or with no card, lost every pinned value at a restart). With NVS
// closed, loads return false/leave defaults and saves return false.

namespace nimbus::sys {

// Operating mode (plan §3.6). Persisted as an int so it survives reboots.
enum class Mode : uint8_t { Notifier = 0, Orchestrator = 1 };

// Fill out from persisted config. Returns false (out untouched) when nothing is
// stored yet or the stored text is corrupt or of another version - the caller keeps
// its defaults. On an SPI-card board that holds nothing yet, the card copy an older
// release wrote is taken over; once the key exists, the card is never read again.
bool loadConfig(Config& out);

// Persist cfg: its overrides (savePins) and the battery-mode mirror (saveProfile).
// Returns false, reported through notePersist, when the overrides did not land.
bool saveConfig(const Config& cfg);

// Persist cfg's overrides alone, "none pinned" included. False, reported through
// notePersist, when they did not land: the stored ones are then as they were.
bool savePins(const Config& cfg);

// Whether the overrides in force are the stored ones: false after a save of them that
// was refused (a change on the display, the take-over of the card copy), until one
// lands. Any task.
bool pinsStored();

// The overrides' key (NVS str, configText's form) and its "none pinned". The factory
// reset writes that on the partition it just erased (main.cpp), so a card copy an older
// release wrote does not come back.
inline constexpr char kPinsKey[] = "nimbus_pins";
inline constexpr char kNoPins[] = "4e43020100";

// Load the persisted mode, or def when none is stored.
// True when NVS was unavailable or only opened on a retry. When this is set the
// device may be running on DEFAULTS rather than the owner's saved settings - which
// silently changed a board's operating mode in the field - so it is surfaced in
// STATUS / /api/state instead of being invisible.
bool nvsDegraded();

Mode loadMode(Mode def = Mode::Notifier);

// Persist the active mode. Returns false if the store is unavailable or the write
// did not land (a full NVS).
bool saveMode(Mode m);

// Persist the battery-mode (profile) mirror int on its own - the same value
// saveConfig() mirrors. POST /api/config writes it synchronously so a profile pick
// that cannot be stored answers 507 instead of a staged "ok" (CUM-479).
bool saveProfile(ProfileId p);

// BLE advertising enable (Notifier-mode nsn transport). Persisted so the user's
// choice survives reboot; defaults ON (the LED broker needs it). Runtime-applied
// with no reboot - see net::ble::setEnabled.
bool loadBleEnabled(bool def = true);
bool saveBleEnabled(bool enabled);

// Device identity (nimbus::identity, P2): the ONE user-visible name that drives
// the setup-AP SSID ("<name>-setup"), the mDNS hostname, the BLE advertised
// name, and the orchestrator's prompt identity. "" = not yet assigned (first
// boot auto-numbers against visible siblings - wifi_portal resolves + persists).
// Renames are reboot-to-apply (no live softAP/mDNS/BLE rename).
String deviceName();
// Sanitizes (identity::sanitizeName) and persists. An empty/unusable name
// CLEARS the stored value so the next boot re-runs auto-numbering. Returns the
// sanitized value (what was asked to be stored, "" when cleared); a write that did
// not land is reported through the persist ledger below, so a SaveScope sees it.
String saveDeviceName(const String& raw);

// The ONE string read of the device's NVS settings: an absent key is a normal
// state and returns `def` quietly. Preferences::getString() (under
// solide::memory::getString) logs "[E] ... nvs_get_str len fail: <key> NOT_FOUND"
// for every read of a key that was never written; on a factory-fresh device in
// setup mode (no Wi-Fi saved yet) that was one error line every 5 s from the
// Wi-Fi slot reads alone (lane L31). has() probes the value types silently, so an
// absent key never enters getString's error path. Values are unchanged; only the
// noise goes. test/test_nvs_quiet_reads fails on any other solide::memory string
// read in src/. The read itself is nvsReadStr (config_nvs.cpp): Preferences::getString
// copies the value through a stack array as long as the value (lane STACK).
String nvsReadStr(const char* key, const char* def);
inline String nvsGetStr(const char* key, const char* def = "") {
  return solide::memory::has(key) ? nvsReadStr(key, def) : String(def);
}

// ---- owner-config persistence honesty (CUM-479) -----------------------------
// The solide::memory (NVS) seam the portable write primitives in nimbus/store/
// persist.h run against. NvsKvRaw writes unconditionally: its caller has already
// asked the reserve (agent::store's helpers gate the whole write, including the
// erase-then-write step of writeShrinkSafe). NvsKv asks the reserve on every string
// write (nvs_guard.h), so a caller outside the store (the Wi-Fi list, the device
// name) cannot spend the entries kept for critical writes; never pair NvsKv with
// writeShrinkSafe, whose rewrite after its erase must not be refused.
struct NvsKvRaw {
  bool   setString(const char* k, const String& v) { return solide::memory::setString(k, v); }
  String getString(const char* k, const char* def) { return nvsGetStr(k, def); }
  bool   has(const char* k) { return solide::memory::has(k); }
  bool   erase(const char* k) { return solide::memory::eraseKey(k); }
};
struct NvsKv : NvsKvRaw {
  bool setString(const char* k, const String& v) {
    return nvsAdmit(kNvsNsSolide, k, nimbus::store::NvsValKind::Str, v.length()) &&
           NvsKvRaw::setString(k, v);
  }
};

// Every NVS write made through the store (agent::store setters) and the NVS saves
// above (mode, profile mirror, BLE, device name) reports its verdict here. A failure
// is recorded against the calling FreeRTOS task and in the recent-failure ring, it
// raises the once-per-boot owner notice, and it is logged ("nvs: write FAILED [<k>]
// ...", one line per failing key per minute). The verdict is returned unchanged so a
// setter can `return notePersist(ok, key);`.
bool notePersist(bool ok, const char* key);

// A FILE store's write (the usage ledger, the scratchpad, the per-model prices: flash
// files, not settings storage) reports here (prism row 22): a failure still makes a
// SaveScope answer 507 and is logged once a minute per key, but it is NOT a settings-
// storage failure: it never raises the "settings storage is full" notice and
// never lands in nvs.recentFails / nvs.fails. Returns the verdict unchanged.
bool noteFilePersist(bool ok, const char* key);

// A save route opens one of these BEFORE its first write and asks failed() before
// it answers: true when any NVS write this task made since construction did not land
// (including writes nested inside a setter). Routes then send the 507 storage_full
// reply instead of {"ok":true}. Web routes run one at a time on the AsyncTCP task, so
// the scope sees exactly its own request's writes.
class SaveScope {
 public:
  SaveScope();
  bool failed() const;   // an NVS write (notePersist) or a file write (noteFilePersist)

 private:
  uint32_t  since_;
  uint32_t  sinceFile_;
  uintptr_t task_;
};

// NVS partition usage (nvs_get_stats over the default partition, every namespace).
// Returns false (out zeroed) when the stats call fails.
bool nvsUsage(nimbus::store::NvsUsage& out);
// Writes that did not land since boot, and the most recent failing key ("" none).
uint32_t persistFailures();
String   lastPersistFailKey();
// The newest failed writes (key, sequence number, time), newest first, for /api/state
// nvs.recentFails. Returns how many entries were copied (at most `max`).
size_t recentPersistFails(nimbus::store::RecentFails::Entry* out, size_t max);
// The once-per-boot "settings storage is full" owner notice. Two triggers raise it
// (whichever comes first; OnceNotice dedups to one notice per boot, the delivery side
// dedups per episode): a failed write (notePersist) and the free-entry count dropping
// below the reserve (the store's eviction path, src/agent/store.cpp) - the reserve
// keeps owner settings saving, so without that trigger a full store would stay silent.
// The Telegram poll task takes it (true exactly once) and sends the notice.
void raiseStorageNotice();
bool takeStorageNotice();

}  // namespace nimbus::sys
