#pragma once
#include <Arduino.h>      // String - used by the chatSend/chatPoll hooks below
#include <functional>

#include "nimbus/harness/web_chat.h"   // WebChatBook::View - the /api/chat turn hooks (CUM-482)
#include "nimbus/power/power_monitor.h"
#include "nimbus/power/battery_model.h"   // BatteryEstimate (analytics seam)
#include "nimbus/profile.h"

// webui - the Nimbus config web surface. Adapted from Nuage-Solide
// src/webui.{h,cpp} but gutted to a config-only page: dropped auth/login,
// WebSocket, chat/agent/provider/Telegram, and every debug/selftest endpoint.
// What remains is one config page plus the WiFi scan/save routes.
//
// The web layer is a thin device-side adapter over the already-host-tested
// portable core (nimbus::Config / nimbus::Selector). It does NOT own
// persistence: the caller supplies a `changed` callback that is invoked
// (on the main task, from webui::loop()) after any mutation so it can
// serializeConfig(...) -> NVS and re-resolve the selector.
//
// Threading: AsyncWebServer callbacks run in the AsyncTCP task (core 0), which
// is a DIFFERENT core from the Arduino main loop (core 1). The shared Config's
// override arrays are not atomic, so ALL mutations are STAGED from the handler
// and applied from webui::loop() on the main task - no /api/config write ever
// touches the Config on the AsyncTCP task. So the caller MUST pump webui::loop()
// from its main loop and treat `changed` as running there.
//
// The one remaining cross-task access is buildState() (GET /api/state) READING
// the Config on the AsyncTCP task while the settings menu WRITES it on the main
// task. That read/write pair is serialized by the config spinlock below, which
// the main-task menu glue must also take around its own Config writes.

class AsyncWebServerRequest;

namespace nimbus::net {

// Per-device web auth (prism security fix). A request must carry the device token
// (X-Nimbus-Token header, or a "t" FORM field) matching store::webAuthToken();
// constant-time compared. Shared by the /api/* handlers (webui) and the /mcp endpoint
// (web_memory).
//
// Three claims here were stale after CUM-45 and are corrected: a QUERY ?t= param is
// NOT accepted (a URL lands in history and syncs across machines); GETs do NOT stay
// open (every /api route including /api/health is gated - "no data before
// identification"); and the owner does NOT get the token from the Config QR, which
// carries a single-use ?c= sign-in code exchanged at POST /api/signin/exchange.
bool webAuthOk(::AsyncWebServerRequest* r);

// Everything the config page needs to read/write. Pointers are borrowed and
// must outlive the server; the callbacks are optional.
struct WebConfig {
  Config*         config   = nullptr;   // required: the sparse-override config
  Selector*       selector = nullptr;   // required: profile precedence
  power::Monitor* power    = nullptr;   // optional: battery header (null => hidden)
  // Battery analytics estimate (time-to-empty / health / rate), computed on the
  // main task; null => the extra battery fields are omitted from /api/state.
  std::function<power::BatteryEstimate()> batteryEstimate;
  // Owner-asserted "the pack is full right now" (POST /api/battcal): anchors 100%
  // to the current reading + persists it, correcting the S3 ADC's top-band under-
  // read. STAGED from the handler (AsyncTCP task) and invoked here on the MAIN task
  // in loopWeb() - the battery model + NVS save are main-task-owned, so a
  // synchronous web-task call would race the loop's per-tick model update. Null =>
  // the endpoint is a no-op.
  std::function<void()> calibrateBatteryFull;
  // Discard LEARNED battery analytics (rate EWMA + health baselines), keeping the
  // BATTCAL anchor - recovery from a drain campaign, whose learned state is in NVS.
  std::function<void()> resetBatteryLearning;
  // Re-arm the ADC + model after a battery HARDWARE config change (divider/capacity).
  std::function<void()> reconfigureBattery;
  // Debounced honest "the battery sense line is not detected" verdict, computed on
  // the main task (monitoring ON AND samples invalid across a debounce window AND
  // evidence a pack once worked - see battery_sense.h). Surfaced as
  // batt.senseMissing and in the health report so an open sense divider is
  // distinguishable from a genuinely desk-powered board, without false-alarming on
  // a solide board that never had a pack fitted. Null => reported false.
  std::function<bool()> batterySenseMissing;
  // Debounced resistive (XPT2046) touch liveness: true when the controller reads
  // the persistent stuck-high (all-4095) dead signature. Lets touch{} and the
  // health row tell the truth on a resistive board, where the driver's own Health
  // ladder (capacitive only) stays all-zero. Null / capacitive board => false.
  std::function<bool()> touchResistiveDegraded;
  // Honest display verdict: debounced "the panel controller is not answering"
  // (its id register reads the all-ones off-bus signature - the owner's black
  // glass). Lets the Display health row and /api/state report a dead/disconnected
  // panel as a fault instead of the boot begin() result's hardwired "up", and it
  // is independent of the register/pixel probe (off by default). Null => reported
  // false (a context that cannot read the controller claims no new fault).
  std::function<bool()> panelControllerDead;
  // Whether the panel's liveness can be self-checked on this board (CUM-423). False
  // on a shared-MISO solide board, where the render-independent RDDST poll is gated
  // off to keep touch alive: the panel binds but nothing feeds the liveness verdict,
  // so the Display health row must read "unverified", not "ok". Null => reported true
  // (a context that cannot tell assumes the usual self-checkable board).
  std::function<bool()> panelLivenessKnown;
  // Battery drain/storage (battery-measurement). setDrain = campaign (TEST); setStorage =
  // discharge-to-storage-SoC (production); drainState fills the /api/state batt fields.
  // bright: -1 = firmware default. ttlS: -1 = default host dead-man, 0 = DISARMED
  // (console/human - no refresher), >0 = host promises to refresh within ttlS.
  std::function<void(bool on, bool deep, int bright, int ttlS)> setDrain;
  std::function<void(int pct)>            setStorage;
  std::function<void(bool& drainA, bool& drainDeep, bool& storageA, uint16_t& restMv,
                     uint32_t& restAgeS)> drainState;
  // Thermal guard state (fried-panel fix): die temp + trip/abort surfacing so the
  // drain harness and the owner can SEE how hot it ran (nothing recorded it before).
  std::function<void(float& dieC, bool& tripped, uint8_t& trips, bool& aborted)> thermalState;
  std::function<uint8_t()> drainBright;   // battlab: the active per-run LED load
  // battlab host dead-man: seconds left before the device self-stops the load.
  // 0 = disarmed (no dead-man armed / not draining). Lets the host VERIFY the
  // safety net is actually armed instead of assuming it.
  std::function<uint32_t()> drainTtlLeftS;

  // Live stats the web layer can't derive itself. Provide real accessors when
  // the P4 mode manager lands; until then leave null (jobs=0, mode from NVS).
  std::function<int()>  activeJobs;     // Notifier segments / Orchestrator jobs
  std::function<int()>  currentMode;    // 0=notifier, 1=orchestrator
  // HAL subsystem health from solide::begin(), packed: bit0 display, bit1 leds,
  // bit2 storage, bit3 memory, bit4 input. Null => reported unknown (all-up).
  std::function<uint8_t()> halMask;

  // Apply a just-changed screen-rest delay live on the MAIN task (POST /api/config
  // saverMin). The NVS write happens in the handler; this re-arms the screensaver
  // timer and notes activity the same way the device menu does, so the change
  // takes effect without a restart. Staged from the AsyncTCP handler, fired here in
  // loopWeb(). Null => the setting still persists, it just waits for the next boot.
  std::function<void()>       applySaverMinutes;
  // Applied from webui::loop() after any /api/config mutation (main task):
  //   onChanged(cfg, sel) -> serializeConfig + persist blob + re-resolve.
  std::function<void()>       onChanged;
  // mode select persistence (e.g. solide::memory::setInt("mode", m)).
  std::function<void(int)>    onModeChanged;
  // Live ring preview (POST /api/preview): fired from loopWeb() on the main task
  // with the requested profile id and an optional status to demo (0..5 =
  // solide::ring::Status, -1 = default showcase); the device drives + auto-reverts
  // the ring without touching Config/Selector (a preview never persists).
  std::function<void(int,int)> onPreview;
  // Factory reset (POST /api/factory-reset, confirm-gated): sets a deferred flag so
  // the MAIN loop erases NVS + reboots (never on the AsyncTCP task). The device
  // IDENTITY (name) is preserved across the wipe; eraseSd=true additionally erases
  // the durable /mem store in the same flow. Null => no-op.
  std::function<void(bool /*eraseSd*/)> factoryReset;
  // SD reset (POST /api/sdreset, confirm-gated): erase the durable /mem store
  // (memories/history/files/blobs), keep config, reboot. Deferred flag like above.
  std::function<void()>       sdReset;
  // Full-card format (POST /api/sdformat, its OWN typed confirm): reformat the whole
  // card, not just /mem. Deferred flag; null or unsupported => the route reports it.
  std::function<void()>       sdFormat;
  // Power off (POST /api/poweroff, CUM-224): clean shutdown + ESP32-S3 deep sleep.
  // Deferred flag like the resets - the AsyncTCP task cannot sleep the chip inline
  // (mode rule); the main loop runs the shutdown. Also reports whether a touch can
  // wake this board, so the web can show the honest "tap to wake" vs "reconnect
  // power" interstitial.
  std::function<void()>       powerOff;
  std::function<bool()>       canWakeOnTouch;
  // Test image only (CUM-248 bench): the WAKE? facts over HTTP, so a sleep/wake cycle
  // can be proven over the LAN without a console reopen (which resets the S3 over USB).
  std::function<String()>     testWakeInfo;
  // Web chat (POST /api/chat): inject a message as an orchestrator turn (runs on the
  // poll task) and return its TURN ID (CUM-482) - "" when the device could not
  // accept the message (inbound queue full while a turn runs), so the route answers
  // 503 instead of pretending success. chatTurn(id) reports that one turn (queued /
  // running / answered with its reply / unknown) - a delivery that landed between
  // turns is never any turn's reply. chatActivity reports the
  // async-delivery counter (deliveries that belong to no turn: spawn acks,
  // synthesis reports, fallbacks) and the live background-work count, which the
  // chat's light history watcher polls. chatPoll() is the LEGACY single slot for
  // clients that send no turn id: returns + clears the last web reply.
  // A message and the files it brings ("project/name" lines, or none: nimbus/orch/chat_attach.h).
  std::function<String(const String& text, const String& files)> chatSend;
  // Why chatSend could not queue a message (ruling 202): busy, starting up, or not running. Null: busy.
  std::function<agent::ChatRefusal()>                           chatRefusal;
  std::function<agent::WebChatBook::View(const std::string& turn)> chatTurn;
  std::function<void(uint32_t& asyncSeq, int& busy)>            chatActivity;
  std::function<String()>                                       chatPoll;
  // TRUE while a web turn is actually running. GET /api/chat reports this as
  // `pending`; without it the route inferred pending from an empty reply, which
  // is also the normal resting state - so an observer saw "pending" forever
  // after a run finished. Null => the old inference (compat).
  std::function<bool()>              chatPending;
};

// A fresh, single-use, TTL-bounded sign-in code for the device-screen Sign-in QR
// (CUM-209). The QR carries this as `?c=<code>` so a scan signs the browser in with
// no typing. Callable from the MAIN task (the panel renderer): the code table is
// spinlock-guarded and the returned code is CACHED, re-minted only near expiry, so
// the QR image stays stable across panel repaints yet is always live when scanned.
String panelSigninCode();

// True when the cached panel sign-in code is due for a refresh. The main loop polls
// this while the on-screen Sign-in QR is showing and requests a repaint, so the QR
// is re-rendered with a fresh code before the displayed one expires (CUM-209): a QR
// left on the panel past its code's TTL would otherwise fail the scan silently.
bool panelCodeStale();

// Hand-entry "Show code" (TokenDetail) sign-in code (CUM-295). Distinct from the QR
// path: a person reads THIS code and types it, so it is minted with the longer
// display TTL (SigninCodes::DISPLAY_TTL_MS, 10 min) and only re-minted when it
// actually expires - never mid-read - so the characters hold still long enough to
// transcribe. Same shared code table, so /api/signin/exchange redeems it. All main
// task (the panel renderer); the table op is spinlock-guarded.
//
// showCodeRemint(): mint a fresh display code now (call on entry to the screen).
// showCode():       current display code, minting one if none/stale.
// showCodeSecsLeft(): whole seconds until it expires (0 once expired) - drives the
//                   on-screen mm:ss countdown.
// showCodeStale():  true once it has expired, been redeemed, or been evicted, so the
//                   loop can repaint (re-mint) and a dead code never sits on screen
//                   as if valid.
String   showCodeRemint();
String   showCode();
uint32_t showCodeSecsLeft();
bool     showCodeStale();

// Register routes and start the server on port 80. `wc` is copied; its borrowed
// pointers/callbacks must outlive the server.
void beginWeb(const WebConfig& wc);
// Test image only (CUM-248): late-bind the WAKE? facts producer after beginWeb (the
// console hooks are wired after the web server), so /api/state can carry `testWake`.
void webCallbacksTestWake(std::function<String()> fn);

// Pump deferred work: apply any staged profile/mode/override change on the main
// task and fire onChanged/onModeChanged. Call every main loop.
void loopWeb();

// Engine 2 (lane E2-SML2), main task: what the page or the assistant stored and staged onto the live settings now, for
// a save that comes before the next loopWeb (persistConfig: a sleep never reaches another one). The battery mode and the
// params are taken (loopWeb still applies them); true when a stored mode change waits: its stored value stands.
bool takeStaged();

// True (once) if a web change wants the LED ring re-composed immediately - e.g. the
// colour theme was switched. The main loop consumes this to refreshRing() so a web
// theme change shows on the device instantly instead of at the next ring event.
bool consumeRingRefresh();

// True (once) when a web action succeeded (WiFi creds saved / scan completed) and
// deserves a subtle LED confirmation blip (P3). The main loop consumes it and
// fires a short Pattern::Flash window - POSTURE-GATED there (never in Dark /
// lights-off / a model-painted ring).
bool consumeLedConfirm();

// First-run Wi-Fi handoff (TFT AP teardown). /savewifi arms a short grace
// period before the setup AP may be dropped; once the browser has received its
// token-bearing LAN URL, POST /api/wifi/handoff shortens that grace. Both are
// one-shot flags written by AsyncTCP and consumed by the main task.
bool consumeWifiJoinStarted();
bool consumeWifiHandoffReady();

// True while the setup network signs its peers in on its own (nothing saved in the
// Wi-Fi slot yet). When false, a join screen must show a sign-in code (CUM-453).
bool apSignsInAutomatically();

// True (once) after POST /api/wifi action=publishap was APPLIED on the main task
// (CUM-452): the main loop consumes it and puts the Setup screen on the panel.
bool consumeSetupInfoRequest();

// True (once) when repeated web-auth failures (3 x 401 inside 60 s) suggest the
// owner is on a token-less page - the main loop consumes it and shows the
// Config QR screen on the panel. Re-arms after 5 min (no refresh churn); any
// successfully authed request resets the failure counter.
bool consumeAuthQrRequest();

// Config spinlock. buildState() reads the shared Config on the AsyncTCP task
// concurrently with the settings menu writing it on the main task; both sides
// must hold this lock while touching the Config's override arrays. lockConfig()
// takes it; unlockConfig() releases. RAII helper below for scoped use.
void lockConfig();
void unlockConfig();

struct ConfigLockGuard {
  ConfigLockGuard() { lockConfig(); }
  ~ConfigLockGuard() { unlockConfig(); }
  ConfigLockGuard(const ConfigLockGuard&) = delete;
  ConfigLockGuard& operator=(const ConfigLockGuard&) = delete;
};

}  // namespace nimbus::net
