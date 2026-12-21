#pragma once
// test_console - serial command console + boot beacon + render-state emit +
// WiFi-reason surfacing for the HIL harness (the HIL test spec). Compiled ONLY under
// -DNIMBUS_TEST; in every production build (esp32s3/notifierdbg) this header is
// a set of no-op inline stubs and test_console.cpp is an empty translation unit,
// so the module is byte-for-byte invisible to production behavior.
//
// Design (the HIL test spec, build-spec §1):
//   - Callers in main.cpp invoke tc::* unconditionally; the calls vaporize when
//     NIMBUS_TEST is undefined, so main.cpp needs no #ifdef fence around each
//     hook site (keeps it a clean layer, not tangled into the NIMBUS_NOTIFIER_DEBUG
//     prints, which stay exactly as-is and independent).
//   - The module never reaches into main.cpp globals: main.cpp hands it a Hooks
//     bundle at begin(), so the render/router state stays owned by main.cpp.
//   - Serial carries console commands ONLY, in every mode (BLE is the sole nsn
//     frame transport - see AGENTS.md): pumpOrch() is the one console pump,
//     used regardless of g_orchMode.
//
// This is orthogonal to NIMBUS_NOTIFIER_DEBUG: [env:test] enables BOTH (live
// orch-hang tracing still works), but the two never share a code path.

#include <Arduino.h>
#include <functional>
#include <string>

#include "nimbus/display/panel_controller.h"  // Scrok tri-state for the STATUS scrok field

namespace nimbus::tc {

// State accessors the console needs from main.cpp, supplied once at begin() so
// the module stays decoupled from the render/router globals. Providers that read
// job/config state should take net::ConfigLockGuard themselves.
struct Hooks {
  // --- STATUS / RENDER? sources ---
  std::function<int()>     mode;       // 0=notifier, 1=orchestrator (g_orchMode)
  std::function<bool()>    wifiStaUp;  // net::staConnected()
  std::function<String()>  wifiIp;     // net::staIp()
  std::function<int()>     rssi;       // net::rssi()
  std::function<uint8_t()> curScreen;  // last screen id pushed to the panel
  std::function<uint8_t()> posture;    // g_cfg.posture()
  // Which display driver ACTUALLY bound at boot (g_screenIsTft), not the stored
  // preference. The two differ whenever the fail-soft path trips, and that is
  // exactly the case a test must be able to see - a board that silently fell
  // back to a legacy value looks identical to a working one if STATUS echoes the setting.
  std::function<bool()>    screenIsTft;
  // scrok - is the colour panel confirmed up and answering RIGHT NOW (CUM-388/423).
  // The machine-readable form of the health "screen" row, tri-state: Yes only when
  // the panel bound at boot, is not fault-injected absent, the debounced liveness
  // verdict is not "not responding", AND liveness is knowable on this board. A
  // wrong-variant flash binds the panel blindly but the controller never answers, so
  // this reads No (scrok=0); a shared-MISO solide board cannot self-check liveness at
  // all, so it reads Unknown (scrok=unknown), never a false Yes. tools/setup_device.py
  // and HIL read this instead of trusting "the board is online".
  std::function<nimbus::display::Scrok()> panelResponding;
  // Feed ONE byte of a synthetic nsn frame through the same decoder/mapper/
  // router path a real BLE frame takes. Backs NSNFEED: it lets the notifier UI
  // (session cards, status colours) be driven with no broker and no BLE - which
  // matters because macOS BLE permissions block host-side bleak entirely, so
  // the card design could otherwise only ever be seen in its EMPTY state.
  std::function<void(uint8_t byte)> nsnFeedByte;
  // TFTFLIP - apply the landscape 180-degree flip live (MADCTL only). Set on a
  // color panel; the command persists the NVS value and restarts.
  std::function<void(bool)> tftFlip;
  // PROFILE <0|1|2> - set the battery mode from the console so HIL can assert
  // mode-dependent behaviour (backlight, ring) without the network. Routed
  // through the SAME selector path the menu and web use; never a second writer.
  std::function<bool(int)> setProfile;
  // PANELPROBE <0|1> - the panel watchdog's register probe, togglable live.
  // (The RING/RADIO/TOUCHPOLL bisect toggles are gone - white-screen solved.)
  std::function<bool(bool)> panelProbe;
  // PROBES <0|1|?> - master A/B for the shared-MISO touch regression (CUM-392).
  // mode 1 forces every v4.5.0-added poller ON (panel liveness read, content
  // probe, FIX-4 poll) to REPRODUCE dead touch on one image; 0 forces them OFF for
  // the fixed baseline; 2 only reports. Returns a one-line status the orchestrator
  // A/Bs on (sharedMiso / panelReadsGated / probe / fix4).
  std::function<String(int mode)> probes;
  // BUSLOAD <0|1|?> - force a full repaint every loop so TOUCHDIAG? can measure
  // the touch link under worst-case shared-bus traffic (CUM-392). Returns on|off.
  std::function<String(int mode)> busLoad;
  // Jobs currently in the attention router. The ONLY unambiguous read of
  // whether a fed frame landed: bright=/seg= in RENDER? are posture-scaled, so
  // on a pack-less board (forced passive posture) they stay flat whether the
  // frame was rejected or merely suppressed.
  std::function<int()> jobCount;
  // Fill the four ring-summary out-params from the last composed ring::Plan
  // (read under net::ConfigLockGuard by the provider).
  std::function<void(int& segCount, bool& single, bool& dark, uint8_t& bright)>
      ringSummary;

  // --- actions ---
  std::function<void(const String& text)>                 turn;    // TURN
  std::function<bool(const String& ssid, const String& pass)> wifi;  // WIFI
  std::function<void()>                                   reboot;  // REBOOT
  std::function<void()>                                   factoryReset;  // FACTRESET (HIL)
  // CALGATE / CALGATE skip - the first-run touch-calibration GATE (CUM-245). op 0 reports
  // the live gate state; op 1 drives the DELIBERATE SKIP the same way an on-glass long hold
  // does (run the SkipHold recognizer to threshold, then persist the board default and open
  // the gate). Needed because serviceCalGate reads the RAW panel, not the injectable TAP
  // buffer, so the skip is otherwise undriveable from the console. The four-corner SOLVE
  // stays a finger-on-glass leg. Returns "active=<0|1> kind=<res|cap> stored=<0|1>".
  std::function<String(int op)>                           calGate;  // CALGATE?/skip/clear (HIL)
  std::function<void()>                                   hang;    // HANG (spin)
  // MODE <0|1>: persist the operating mode and restart so it takes effect (mode
  // is resolved once at boot). Lets HIL tests drive Notifier-path assertions on
  // a device that booted in Orchestrator mode, and vice versa.
  std::function<void(int mode)>                           setMode;
  // BLE radio state for the `BLE?` diagnostic: enabled = advertising-enabled
  // (net::ble::enabled()), connected = a central is linked. Lets the harness
  // assert the Connectivity > Bluetooth toggle actually starts/stops the radio.
  std::function<void(int& enabled, int& connected)>       bleState;
  // Secure-pairing diagnostics (bt-secure-pairing). `BLEMAC?` prints the device
  // BLE address - needed because both boards advertise "Nimbus", so a BLE client
  // targets the spare by ADDRESS. `BONDS?` prints the bonded-central count +
  // whether a pairing is mid-flight; `FORGETBONDS` wipes all bonds. Let the
  // harness verify bonding persists across reboot + the Forget path re-triggers
  // pairing, without a screen.
  std::function<String()>                                 bleMac;
  std::function<String()>                                 askText;   // E2-F1: ASK? - the Ask screen's text now
  std::function<void(int& bonds, int& pairing)>           bleBonds;
  std::function<void()>                                   bleForget;
  // solide::leds::currentState().rawFrame for the `RAWFRAME?` diagnostic: true
  // while the Active-posture Animator (src/hw/ring_out.cpp) owns the physical
  // ring via showFrame(). Proves the raw-frame path actually engages/releases
  // on posture transitions - the mechanically-verifiable half of P-E; the
  // Animator's frame CONTENT (does the motion look right) needs eyes on the
  // device, this only proves the wiring runs.
  std::function<bool()>                                   rawFrameActive;

  // BATTCAL - owner asserts the pack is full; anchor 100% to the current reading
  // (S3 ADC under-reads a full 2S pack) and persist. Returns a short status line.
  std::function<String()>                                 battCal;
  // BATTRESET: discard learned battery analytics (rate EWMA + health baselines),
  // KEEPING the BATTCAL anchor. Recovers a model poisoned by a drain campaign -
  // the learned state persists to NVS, so a reflash alone does NOT heal it.
  std::function<String()>                                 battReset;
  // SLEEP: enter the low-battery deep sleep NOW (test-only) - verifies the panel
  // sleep screen + timer/charger wake mechanics without draining a pack.
  // ⚠ USB serial dies with the chip; the 5-min charger-sniff timer wakes it.
  std::function<void()>                                   sleepNow;
  // Power off (CUM-224). powerOffInfo() reports the wake decision WITHOUT sleeping
  // ("tapWakes=<0|1> pin=<gpio>") so HIL can assert the per-variant wake wiring on
  // any board; powerOffNow() runs the real clean-shutdown + deep-sleep path (the
  // panel goes dark, USB serial dies - a tap wakes a touch-wake board, a
  // power-cycle wakes the rest).
  std::function<String()>                                 powerOffInfo;
  std::function<void()>                                   powerOffNow;
  // CUM-248 sleep/wake soak seams (test-only).
  //  - powerOffTimed(secs): run the real clean-shutdown + deep-sleep path but ALSO
  //    arm a timer wake for `secs`, so a scripted soak wakes the board unattended
  //    (the bench has no finger and no touch-INT jig). Backs `POWEROFF <secs>`.
  //  - wakePlanInfo(): the wake-ARMING plan the power-off path will apply (tapWakes,
  //    pin, level, touch controller per board kind, the test timer, canWakeOnTouch),
  //    so the soak asserts a coherent arm EVERY cycle. Backs `SLEEP?`.
  //  - wakeInfo(): this-boot wake facts (reset reason, wake cause, was-power-off),
  //    captured at boot, so the soak proves a fresh deep-sleep wake. Backs `WAKE?`.
  std::function<void(int secs)>                           powerOffTimed;
  std::function<String()>                                 wakePlanInfo;
  std::function<String()>                                 wakeInfo;
  // CUM-309 button-feedback bench seam (test-only): fire the REAL menu-action
  // feedback (sound + ring swell + toast) for a named MenuAction index + Outcome
  // index, so a HIL leg can prove confirm-on-success and flag-on-failure over serial.
  // Backs `ACTFB <action> <outcome>`; FEEDBACK? reports the resulting cue.
  std::function<void(int action, int outcome)>            menuActionFeedback;
  // Battery drain/storage (battery-measurement). DRAIN is a TEST characterization tool;
  // STORAGE is the production discharge-to-storage-SoC feature (also reachable here).
  std::function<String(bool on, bool deep)>               drain;    // DRAIN on|off [deep]
  std::function<String(int pct)>                          storage;  // STORAGE <pct>|off
  std::function<void(bool& active, bool& deep, uint16_t& restMv)> drainState;  // STATUS
  // MENU?: dump the live settings-menu view (title/selection/rows/help) on one
  // line so HIL can assert menu WORDING and structure over serial - RENDER?
  // only proves WHICH screen shows, goldens only run on the host.
  std::function<String()>                                menuView;
  // DREAM: fire the reserved nightly upkeep NOW (test-only) - the real path (the
  // pending-memory drain, then maintenance; no model call) so HIL can verify it
  // without waiting for 03:30. Returns a short summary line.
  std::function<String()>                                dreamNow;
  // CACHETIPS DRILL <n> <gapS> (engine 2, lane E2-DRM1): n synthetic person turns of the owner chat gapS apart through
  // the product recorder, then one daily check on tg_poll ("tips: daily check ... sent=<0|1>" follows).
  std::function<String(int, int)>                        cacheTipsDrill;
  // v3.6.0 fold seams (plan §1f): CTX? one-line fold state (arg = chat, default
  // last-active); COMPACT <chat> stages a manual fold (async - poll CTX?);
  // MEMFILL <epi|vec> <n> [bytes] bulk-fills a store, chunked ≤200 rows/call.
  std::function<String(const String& chat)>              ctxInfo;
  std::function<String(const String& chat)>              compactNow;
  std::function<String(const String& kind, int n, int bytes)> memFill;
  // EPIQ [before] [--full] <text> - one COLD episodic query (deep history), timed.
  // Runs here rather than on the web task so the measurement is of the card, not of
  // AsyncTCP, and so a HIL check of the cold path has a non-web route. `full`
  // prints each row whole instead of its 48-byte preview (bench row checks).
  std::function<String(const String& before, const String& text, bool full)> epiQuery;
  // VOICE? (CUM-456 bench seam): the hold-to-talk flow state + the release timings
  // the on-device check asserts - release -> first repaint and release -> the
  // speech-to-text call (0 = never started, the offline fast-fail).
  std::function<String()> voiceState;

  // ---- program-2026-10-18 hook points (lane N lands these; a consuming lane
  //      fills each in its OWN files, so the verb reports "not wired" until then).
  // TGINJECT <json>: feed a complete raw getUpdates page through the normal
  // receive path, so a wave gate drives the full inbound Telegram path (text,
  // command, photo with the real PhotoSize array, album with media_group_id,
  // voice, document, video, sticker, location, edited message, a reply from
  // another chat) with no phone. Lane R (the Telegram archive, at the receive
  // boundary; lane D extends it for albums) wires this to a function that runs the raw body through
  // parsePageBody -> handleUpdate -> the batcher -> dispatch and commits the
  // offset, deduplicating a repeated update_id by id. Returns a one-line summary
  // the HIL leg asserts on (parsed count, per-type counts, turns dispatched).
  // Until it is wired, TGINJECT still runs text and command updates through the
  // public inject queue and reports the rest, so the leg is never a silent pass.
  std::function<String(const String& rawPage)> tgInjectRaw;
  // AUDIOINJECT <path>: run the hold-to-talk release path on a recorded clip
  // already on the card (put there with FSPUT), so the online voice leg (owner
  // ask OA-030) runs without the physical mic. TTS stays off. Wired by lane N in
  // main.cpp (audioInjectTurn: the clip's samples replace the mic capture in
  // /voice.pcm, then the real afterRelease() path runs). Returns the outcome line.
  std::function<String(const String& path)> audioInject;
  // FAULT embed_fail <on|off>: an embedding-only outage (the head still answers)
  // so the memory-write queue and its honest "stored/queued/refused" reply run on
  // demand. Lane P wires it to make ONLY the embedder fail (FAULT provider already
  // covers "every LLM host unreachable"). Returns a short status line.
  std::function<String(bool on)> embedFail;
  // FAULT scratch_fail <on|off>: the scratchpad's flash file write fails, so the
  // notes are kept until restart only and every surface says so, whatever the NVS
  // state (the scratchpad moved out of NVS in v4.5.14). Off retries the save.
  std::function<String(bool on)> scratchFail;
  // PANIC ... arm=turn: arm a panic to fire INSIDE the next turn, deep on the
  // tg_poll task at the transport write (the worst-case dump the 64 KB coredump
  // partition must hold, study T7/B4). Lane O1 wires it. The immediate PANIC
  // forms run inline on the console task and need no hook.
  std::function<String(const String& kind)> panicArmTurn;
  // BATTFLAP <n> [stepMv]: lane C2's bench seam for the battery-model save pacing
  // (BATTMODEL-CHURN). Moves the full-charge anchor <n> times around its value
  // (alternately +7 and -6 mV per cell, or +/- stepMv), each move through the paced
  // telemetry save, then restores the model. Returns the saves made and the settings
  // storage's free entries before and after.
  std::function<String(int moves, int stepMv)> battFlap;
};

#if defined(NIMBUS_TEST)

// Capture the hooks. Call once from setup().
void begin(const Hooks& h);

// Emit the one-shot boot beacon "READY mode=<n> ip=<..>" + flush. Call as the
// last line of setup(). This is the fixed boot_ok / orch_boot_ok target (F11/F14).
void ready();

// Console pump (Serial otherwise idle): read Serial and dispatch complete
// command lines. Call once per loop, in either mode - BLE is the sole nsn
// frame transport now, so Serial never carries frame data to tee out.
void pumpOrch();

// The BOOT pump: setup()-time calls (the BOOT_STAGE marks, the orchestrator boot
// join) that answer PING - and only PING - before the hooks below are wired and
// loop() takes over as the sole reader. The bench reattaches the console at any
// point of a boot (unit A's port-open itself resets the chip, so a reopen after
// a restart lands seconds into a fresh boot); without this pump a healthy board
// stays PING-silent for the whole setup() and a probe deadline reads it as
// dead. Other lines are discarded: nothing else is serviceable mid-boot, and
// before this pump nothing read them at all.
void pumpBoot();

// Emit one machine-readable render summary on each render (screen/posture/ring
// summary). Same schema as the RENDER? reply so L3 tests can poll OR consume the
// push stream deterministically (F2/F4). Always on under NIMBUS_TEST.
void onRender(uint8_t screenId, uint8_t posture, int segCount, bool single,
              bool dark, uint8_t bright);

// Drain one screensaver console command. `SAVER` queues -1 (force the saver
// screen NOW - HIL/demo); `SAVER <min>` queues the new threshold (persisted +
// applied by the main loop; 0 disables). Returns false when nothing is queued.
bool popSaverCmd(int& minsOut);

// Surface a WiFi disconnect reason: prints "WIFI_DISCONNECTED reason=<n>" and
// arms the panel error badge (F9). Called from a WiFi.onEvent handler.
void onWifiReason(int reason);

// Print "WIFI_GOT_IP <ip>" on a successful STA association (F8). Called from the
// same WiFi.onEvent handler.
void onWifiGotIp(const String& ip);

// True while a panel error badge is armed (main.cpp paints ScreenId::StatusIdle with
// the reason). F9.
bool errorBadgePending(int& reasonOut);
void clearErrorBadge();

}  // namespace nimbus::tc

namespace nimbus::tc {

// AUDIOINJECT keeps text-to-speech OFF for the injected voice turn: while muted,
// main.cpp's speak sink drops the reply instead of synthesizing it (the device
// speaker path is held off by the SPEAKER fault). Cleared by `AUDIOINJECT off`,
// `FAULT clear` or a restart.
bool ttsMuted();
void setTtsMuted(bool on);

// E2-Z63: FAULT sd on boot keeps a word in RTC memory; main.cpp reads it after the card mounted and before memory
// opens, and the boot then runs with the card held (the flash tier, the card present). FAULT sd off and FAULT clear
// end it. Test images only.
bool sdHeldAtBoot();

#else  // !NIMBUS_TEST - production: every symbol is a no-op inline, so callers
       // stay unguarded and the calls optimize away to nothing.

inline void begin(const Hooks&) {}
inline void ready() {}
inline void pumpOrch() {}
inline void pumpBoot() {}
inline void onRender(uint8_t, uint8_t, int, bool, bool, uint8_t) {}
inline bool popSaverCmd(int&) { return false; }
inline void onWifiReason(int) {}
inline void onWifiGotIp(const String&) {}
inline bool errorBadgePending(int&) { return false; }
inline void clearErrorBadge() {}
inline bool ttsMuted() { return false; }
inline void setTtsMuted(bool) {}
inline bool sdHeldAtBoot() { return false; }

#endif  // NIMBUS_TEST

}  // namespace nimbus::tc
