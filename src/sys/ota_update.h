#pragma once
#include <Arduino.h>

// OTA firmware update - device glue over the portable nimbus::ota core.
// Downloads a signed release from GitHub into the INACTIVE app slot, verifies
// SHA-256 + ECDSA (include/ota_pubkey.h) BEFORE the otadata flip, and reboots
// with the app-level rollback guard armed (NVS pend/boots/prev - the arduino
// sdkconfig has no bootloader rollback, so bootGuard() enforces "3 failed
// boots => flip back to the previous slot" itself).
//
// Lifecycle: setup() calls bootGuard() right after solide::begin() (NVS up,
// BEFORE any risky bring-up so a crash-loop anywhere later still burns an
// attempt); loop() calls tick() (internally rate-limited) which handles
// mark-valid, the daily check cadence, and the auto-install idle window.

#include "nimbus/ota/ota_headroom.h"   // OtaJob (portable, host-tested)
#include "nimbus/ota/ota_logic.h"      // IdleSnapshot (portable, host-tested)
#include "nimbus/ota/ota_channel.h"    // ChannelOps (RB-OTA2, host-tested)

namespace otaupd {

// Events fired from the OTA work (hook runs in the context of the task running it:
// the OTA task, or the Telegram poll task for a staged job - keep it cheap; main.cpp
// wires the Telegram notify here, loops-subsystem style).
enum Event : int {
  EvAvailable = 1,     // a="version", b="notes" - new release seen (once per version)
  EvInstallStart,      // a="dry"|"real"
  EvInstallFail,       // a=reason, b=version, "usb" or "dry" (a test run)
  EvRebooting,         // a=version - commit done, restart in ~3.5 s
  EvValidated,         // a=running version - post-update boot marked valid
  EvHeld,              // a="version", b=the one owner line (nimbus::ota::holdNotice) - a
                       // newer release the manifest's holdHeads holds for one of this
                       // device's heads; sent INSTEAD of EvAvailable, once per version
  EvBlocked,           // a="version", b=the one owner line (nimbus::ota::minVersionNotice): its minimum
                       // version is above this one, so it can't install over Wi-Fi; INSTEAD of the others
};
using EventHook = void (*)(int ev, const char* a, const char* b);
void setEventHook(EventHook h);

// Auto-install idle snapshot provider (main.cpp fills turn/voice/audio/battery
// state). Return false when the state is unknown - auto-install then defers.
using IdleProvider = bool (*)(nimbus::ota::IdleSnapshot&);
void setIdleProvider(IdleProvider p);

// Poll-task seam (main.cpp wires the Telegram poll task here). A check or install
// whose own task does not fit is staged here, single-flight, and the poll loop runs
// it between its own work (the rule: nimbus/ota/ota_headroom.h; where it runs and
// why it cannot deadlock: ota_update.cpp runOnPoll). Without the probes, in
// Notifier mode or with no poll task, a heap too small for the task refuses
// "low-heap", as before.
//   setPollProbe(orchMode, pollAlive): Orchestrator mode / the poll task exists.
//   onPollPending(): a job waits for the poll task (cheap, any task).
//   pollJob():       the job staged for or running on the poll task, or None.
//   runOnPoll():     poll task only: run the staged job, if any, to its end. The
//                    claim is released when it returns; a committed install
//                    restarts the device instead of returning.
void setPollProbe(bool (*orchMode)(), bool (*pollAlive)());
bool onPollPending();
nimbus::ota::OtaJob pollJob();
void runOnPoll();

// Rollback/validation guard - ms-scale, runs before the watchdog is armed.
void bootGuard();
// True when this boot's image was already valid when it started (set by bootGuard):
// not an OTA trial boot. Gates the erase of legacy NVS copies of moved stores.
bool imageValidAtBoot();

// An OTA trial image that cannot finish booting (the orchestrator boot task found no
// room, main.cpp): roll back to the previous image now instead of waiting for the
// guard to count the attempts out. Records "rollback <version>" like the guard and
// restarts; returns false (and changes nothing) when this image is not on trial or
// the previous slot is gone.
bool rollbackNow();

// Cheap periodic driver (mark-valid, scheduled checks, auto-install). Call
// every loop() pass; it self-limits to ~1 Hz.
void tick();

// Start the on-demand check (manifest fetch + compare) on its own task, or stage it
// for the poll task when that task does not fit (see above). False when refused;
// *whyOut (optional) gets the machine reason ("busy"/"unsupported"/"no-wifi"/
// "low-heap"/"in-progress") so the caller can name the real cause instead of
// blaming the network (CUM-197). Map it with nimbus::ota::checkRefusalCopy().
bool requestCheck(const char** whyOut = nullptr);

// Start the install on its own task, or stage it for the poll task when that task
// does not fit (see above). dryRun = download + verify only, never flips.
// force = allow Same/Older (explicit web-UI downgrade). False when refused;
// *whyOut (optional) gets a static reason string.
bool requestInstall(bool dryRun, bool force, const char** whyOut = nullptr);
// Lane E2-REP4: the battery gate a normal install applies refuses now (on battery below the floor).
bool installNeedsPower();

// ---- local (USB serial) firmware write --------------------------------------
// A third update path beside the signed cloud OTA above: the running firmware
// accepts a locally-built image over the USB serial cable (src/sys/usb_updater.*)
// and installs it through the SAME esp_ota engine, rollback guard, and deferred
// reboot. It claims the SAME single-flight guard (refuses "busy" while a cloud
// check/install holds it) and runs the EXACT arm-before-flip commit order.
// Compared to the cloud path it drops everything that only makes sense for a
// remotely-fetched, signed release: the HTTPS fetch + ECDSA signature verify, the
// version-eligibility check, and the battery/health install gate. It keeps the
// streamed-sha256 integrity check. The physical cable is the trust boundary, and
// the operator at the cable owns the power/version decision (matching esptool). It
// is NOT gated on the OTA variant: a locally-built image is exactly what a
// stranded device (an untyped unit with no cloud image) needs.
//
//   localBegin(size): claim the engine + open the inactive slot for a size-byte
//     image. Refuses via *whyOut ("busy"/"size"/"slot"/"confirm").
//   localWrite(d,n):  stream bytes to the slot (running sha256). False on overrun
//     or a flash-write fault (which also aborts the session).
//   localFinish(hex): verify the streamed sha256 against the host-declared hex,
//     run the commit order, flip, and arm the deferred reboot. Refuses via *whyOut
//     ("inactive"/"short"/"badsha"/"sha-fail"/"commit").
//   localAbort():     release the engine + guard, discard the spare slot.
//   localActive():    true between a successful begin and finish/abort.
bool localBegin(size_t size, const char** whyOut = nullptr);
bool localWrite(const uint8_t* d, size_t n);
bool localFinish(const char* sha256hex, const char** whyOut = nullptr);
void localAbort();
bool localActive();

// Confirm-gate arming. When the store's usbUpdateConfirm flag is ON, localBegin
// refuses with "confirm" until this arms a short window (an on-device gesture
// calls it). Default flag OFF = no prompt (cable == trust). No-op when OFF.
void localArmConfirm();

// True while the install task runs - main loop refuses voice capture / new
// turns and paints the ring progress arc from progressPct().
// True when an install would run on battery with a low health ESTIMATE. The estimate
// never blocks an install; the answer then carries nimbus::ota::kHealthAdvisoryNote.
bool healthAdvisory();
bool installing();

// One-word state for STATUS + /api/state ("idle"/"checking"/"available"/...).
const char* statusStr();
// Definitive outcome of the last completed check for /api/state + /api/ota/check
// pollers: "pending"/"up-to-date"/"new-version"/"unreachable"/"failed". Unlike
// statusStr() this never rests on a non-terminal "checking" once a check settles,
// and it distinguishes a transport failure ("unreachable") from a bad manifest.
const char* checkResultStr();
// Download progress 0..100, or -1 when no download is running.
int progressPct();
// Version of the newest release seen by the last successful check ("" = none),
// and its human notes line.
String latestSeen();
// The release type this build matches the typed manifest against ("nimbus-tft", "freenove-28", ...; the build tag
// "esp32s3" or "test" when none resolves; "" for a stored type of the wrong family). Lane E2-Z65.
const char* releaseType();
// Why the last check settled (Found, NoImage, NoRelease, Error; nimbus::ota::settleOf). Lane E2-Z65.
nimbus::ota::CheckSettle lastSettle();
String latestNotes();
// Last OTA outcome from NVS ("ok vX" / "rollback vX" / "sha-fail vX" / ...).
String lastResult();
// Short reason for state "error" ("fetch"/"sha-fail"/"sig-fail"/...).
const char* lastError();
// True when that Error came from an install (download, verify, write, the cable), false for a check.
bool lastErrorWasInstall();
// The running app slot label ("app0"/"app1") - proves an install flipped slots.
const char* runningSlot();

// RB-OTA1. held(): the last check found a newer release the manifest holds for one of
// this device's heads (the resolved head or any keyed provider): the automatic
// install skips it, every manual install still works. channel(): the update channel
// the next check uses, read now from /data/ota_channel.txt. setChannel(): write
// ("candidate") or remove (stable) that file; true when it reads back as `c`. It fails
// closed (RB-OTA2, nimbus/ota/ota_channel.h): on false the stable channel is in force,
// held in RAM for this boot when even the file could not be cleared. Callers: the
// owner's /ota command, the route /api/ota/channel, the OTACHAN console command.
bool held();
// E2-PRC2: the owner's price line (nimbus::orch::priceStatusLine): the built-in table's date, the price file in
// force, rows it held back, the last refusal. The update panel (/api/state "prices") and device.status read it.
String pricesStatus();   // engine 2 only (NIMBUS_PRICE_FILE)
// The stored price file, checked and in force before the first turn and the first page (lanes E2-SML3, E2-SML4): on the poll
// task, once, before it waits for Wi-Fi. A check that runs already reads it itself. Engine 2 only.
void readStoredPrices();
nimbus::ota::Channel channel();
bool setChannel(nimbus::ota::Channel c);
// setChannel and channel as the owner's switch takes them (nimbus::ota::channelCommandReply,
// nimbus::ota::channelRoute).
const nimbus::ota::ChannelOps& channelOps();

#ifdef NIMBUS_TEST
// HIL seams. simArm(prevLabel): arm the pend/boots/prev guard as if an update
// to the CURRENT image had just flipped from <prevLabel>. simCrash(on): make
// every boot abort() early while the guard is pending - a synthetic bad image;
// bootGuard clears it when the rollback fires. simClear(): drop all sim state.
// setManifestUrl(""): RAM-only manifest URL override (OTAURL console cmd).
void simArm(const String& prevLabel);
void simCrash(bool on);
void simClear();
void setManifestUrl(const String& url);
#endif

}  // namespace otaupd
