#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/attention.h"
#include "nimbus/power/power_monitor.h"
#include "nimbus/profile.h"

// screen_context - the display-agnostic context every screen is rendered from.
// The color panel renderer (tft_render) draws these structs directly; lib/core
// stays free of any board header so the render context remains host-testable.
//
// Layout conventions are the renderer's: a header strip (mode + posture +
// battery glyph when telemetry is valid) over a body region; JobDetail pages
// long text; Badge draws only a compact attention region.

namespace nimbus::render {

struct JobInfo {
  uint32_t key = 0;
  uint8_t  status = 0;    // solide::ring::Status
  uint8_t  progress = 0;  // 0-100
  uint8_t  accentHue = 255;
  std::string label;      // session title (nsn v2); may be empty (v1 has no labels)
  uint8_t  harness = 0;   // nsn v2 harness tag (nsn::kHarness*); 0 = unknown
};

struct ScreenCtx {
  // header
  std::string deviceName;              // this unit's identity (e.g. "Nimbus-2"), shown
                                       // top-left on every screen so multiple devices are
                                       // distinguishable at a glance. "" -> "Nimbus".
  const char* modeName = "notifier";   // "notifier" | "orchestrator"
  Posture     posture = Posture::Dark;
  const char* profileName = "balanced";
  power::Sample battery;               // valid=false hides the battery glyph
  // Battery analytics for the full-screen Battery view (drawBattery v2), from
  // nimbus::power::BatteryEstimate. -1 minutes = unknown (charging / no trend).
  int32_t     battMinutesToEmpty = -1;
  uint8_t     battHealthPct = 100;
  std::string battChargeState;         // "discharging"/"charging"/"full"/... ("" hides)
  bool networkDegraded = false;
  // Header radio status (top-right, left of the battery). 0 = off / not set up,
  // 1 = advertising / connecting (Wi-Fi saved but not connected), 2 = linked / up.
  // wifiState drives the header Wi-Fi glyph (CUM-455), which also shows a small
  // "AP" marker while apUp (below) holds and Wi-Fi is not connected. btState is
  // carried for callers but not drawn.
  uint8_t wifiState = 0;
  uint8_t btState = 0;
  // Header line 2 (owner R4): sound state, spelled out - sfxLevel 0-3
  // (mute/low/med/high, the ACTIVE mode's level) + master volume 0-100.
  uint8_t sfxLevel = 0;
  uint8_t sfxVolume = 0;
  // Header L1 SD state token (owner ask): "ok" mounted / "none" not detected /
  // "lost" was mounted then dropped. Capacity lives on the menu's SD row.
  std::string sdShort;

  // jobs (StatusIdle summary + JobDetail)
  std::vector<JobInfo> jobs;
  int  cursorJob = -1;                 // index into jobs for JobDetail
  int  detailPage = 0;                 // TextPager page for JobDetail

  // On-screen ring mirror for boards with no physical LED ring. Empty = none;
  // 45 entries = the composited ring frame (segments + cursor glow), drawn by the
  // notifier screen as a dot-ring instead of driving WS2812s. POD RGB so
  // lib/core stays free of any solide/ header and remains golden-testable.
  struct RingLed { uint8_t r = 0, g = 0, b = 0; };
  std::vector<RingLed> ringLeds;
  bool micHeld = false;   // hold-to-talk is being pressed -> draw the button pressed

  // Hold-to-talk status (CUM-456): the voice flow's line (nimbus::voice::Flow).
  // A non-empty voiceTitle draws it on the home screen in place of the idle legend -
  // inside the on-screen ring (ringless boards) or in the mic bar (ring boards) - so
  // the listening / processing / outcome state is on the same screen the owner is
  // holding. Empty by default, so every existing render stays byte-identical.
  std::string voiceTitle;              // "Listening" / "Transcribing" / "No network" ...
  std::string voiceDetail;             // "Release to send." / "You: <heard>" / the next step
  uint8_t voiceTone = 0;               // 0 accent (listening, processing), 1 alert, 2 calm
  bool micBusy = false;                // processing: the mic control draws inactive
  bool micPaused = false;              // with micBusy: paused until the person acts (the monthly spending limit)

  // SessionDetail (Orchestrator cursor focus). The Orchestrator itself is
  // ALWAYS focus index 0 (sessionIsRoot) - the head agent you're always talking to
  // - so this screen never shows "nothing"; sub-sessions are focus indices 1..N.
  bool sessionIsRoot = false;          // true = the Orchestrator (head), not a sub-session
  std::string sessionTitle;            // sub-session task/category (root: shown as "Nimbus")
  std::string sessionProvider;         // "openai" | "anthropic" | "mistral" (root: active host)
  std::string sessionState;            // "running" | "queued" | "done" | ... (root: "ready"/"listening")

  // ask / voice / badge
  std::string askText;                 // Ask screen body
  // Lane DEGRADE: the Ask card for long, structured text (the degraded details): its body
  // draws at the small size, so a page holds about four times the words, and the header
  // carries its own title instead of "Message". Both default off: every reply renders as before.
  bool askCompact = false;
  std::string askTitle;
  bool askClosable = true;             // false on a transient pre-reboot notice (mode
                                       // switch): the device restarts on its own, so no
                                       // Close button is drawn (nothing to close). Real
                                       // replies keep Close as their read/dismiss exit.
  attn::VoiceStage voice = attn::VoiceStage::None;
  bool badgeActive = false;            // Badge: something needs attention
  std::string badgeText;               // short, e.g. "INPUT?" / "APPROVE?"

  // First-run posture (CUM-259). True when this device has not finished setup
  // (Orchestrator, no Wi-Fi saved, not onboarded). StatusIdle then renders a
  // "Set up Wi-Fi" call-to-action with a tap back to Setup INSTEAD of the empty
  // session list, so a credless device can never sit on a screen that looks
  // onboarded with no way back. Default false keeps every provisioned render and
  // every golden fixture byte-identical.
  bool needsSetup = false;

  // Lane PROG: a turn is running right now. The home screen's empty state then
  // says "Working on it" instead of "Nothing running", so the panel never
  // claims idle while a long turn runs. The ring's working breathe stays the
  // live signal (per-turn repaints were rejected for flicker, 2026-07-16); this
  // only makes whatever render does happen honest. Default false keeps every
  // existing render and golden byte-identical.
  bool turnActive = false;

  // Lane DEGRADE: the home screen's degraded strip, one short text row per condition (at
  // most three: nimbus/orch/degraded.h degradedStripRows, the last may be "+N more"). Empty
  // means nothing runs degraded and draws nothing, so every render without it is
  // byte-identical. A tap on the strip is TapRegion::Action::Degraded (the reasons).
  std::vector<std::string> degradedRows;

  // setup info
  std::string apName, apPass, portalUrl;
  std::string fwVersion;  // firmware version string, shown small on the Setup screen
  bool apUp = false;      // the setup SoftAP is CURRENTLY up (reachable); torn down after
                          // STA joins. ConfigQr prefers the AP address while it holds
                          // (routable from a phone on the AP) and the LAN address once gone.
  bool staConnected = false;  // the station link is up (device is on the owner's LAN). With
                          // it false and apUp true the owner is locked out - the ConfigQr
                          // screen then shows how to JOIN the setup AP (SSID + current
                          // password + Wi-Fi-join QR) instead of a sign-in URL (CUM-200).
  std::string configUrl;  // encoded as the QR on the ConfigQr screen (LAN IP when joined)
  std::string setupUrl;   // encoded as the QR on SetupInfo - ALWAYS the SoftAP address
                          // (the scanning phone is on the setup AP; a LAN IP is
                          // unroutable from there - audit P1.2). "" -> configUrl.
  std::string netStatus;  // one-line live connectivity status under the ConfigQr QR
  std::string webToken;   // The SINGLE-USE, short-lived sign-in code to read and type by
                          // hand (CUM-295): the TokenDetail ("Show code") body, and the
                          // "Sign-in code" field of a join screen on a provisioned device
                          // (CUM-453, see joinScreenNeedsSigninCode). Not the durable
                          // token - the web gate exchanges this code for the token. Empty
                          // on a first-run join screen, where the setup network signs the
                          // owner in automatically.
  int signinSecsLeft = -1;  // TokenDetail countdown: whole seconds until webToken expires,
                          // rendered as mm:ss so staleness is honest (CUM-295). -1 hides it.
  bool showCodeAffordance = false;  // draw the tappable "Show code" button on the Sign-in
                          // QR. Set ONLY when ConfigQr is rendered as a MENU state, whose
                          // tap layer routes ShowCode -> TokenDetail. The repeated-401
                          // auto-surface renders ConfigQr with the menu closed, where the
                          // tap has nowhere to go, so it leaves this false (no dead button).

  // BLE secure pairing (Pairing screen). The 6-digit passkey the Mac must enter,
  // shown while a central is mid-pairing. On a production (silent-serial) unit
  // this screen is the ONLY place the code appears, so the bonded link can
  // actually be completed.
  std::string pairingCode;

  // Cloud (cumulo-nimbus) pairing. When non-empty, the Pairing screen renders the
  // cloud claim variant instead of the BLE passkey: the 8-char pairingCode plus a
  // scannable QR of this claim URL. Empty leaves the BLE passkey layout unchanged.
  std::string claimUrl;

  // menu
  std::vector<std::string> menuItems;
  int menuSelected = 0;
  std::string menuTitle;  // breadcrumb path band; empty = legacy titleless layout
  std::string menuHelp;   // param help pane at the bottom; empty = no pane
  bool menuAdjusting = false;  // the selected row's value is being edited -> drawMenu
                               // INVERTS that row (P2.2)

  // Software update status band (CUM-193). Non-empty updateLine draws a bottom
  // status band on the Software update screen so the check/install has visible
  // progress + a persistent result (the list rows alone never showed it). busy
  // draws an in-progress affordance: a determinate bar when updatePct >= 0
  // (install download), else an indeterminate "working" block whose position
  // comes from updateAnim (kept in ctx so a golden fixture can pin the phase).
  std::string updateLine;      // owner-facing status (from nimbus::ota::updateView)
  bool updateBusy = false;     // a check or install is running -> show progress
  int  updatePct = -1;         // 0..100 download progress, else -1 (indeterminate)
  uint8_t updateAnim = 0;      // indeterminate-bar animation phase (advances ~1 Hz)

  // touch calibration (TouchCal screen; CUM-189, F5). The device fills the current
  // target's pixel position and the step counter each frame; the renderer draws a
  // crosshair there plus a centered instruction. calTotal == 0 means no calibration
  // is in progress (the screen should not be drawn).
  int16_t calTargetX = 0, calTargetY = 0;
  int calStep = 0, calTotal = 0;
  std::string calMessage;   // centered instruction, e.g. "Tap each corner target"

  // self-test (SelfTest screen). Device fills rows from hw::runSelfTest(); the
  // portable renderer just lays them out. status: 0 PASS, 1 FAIL, 2 SKIP.
  struct SelfTestRow { std::string name; uint8_t status = 2; };
  std::vector<SelfTestRow> selfTest;
  std::string selfTestSummary;   // e.g. "8P/0F/3S"

  // Locked out (CUM-200): the station link is down while the named setup network
  // is up, so the Sign-in QR screen shows how to JOIN the setup network instead
  // of a sign-in URL to a LAN address the owner cannot reach.
  bool lockedOut() const { return apUp && !staConnected && !apName.empty(); }
};

// The header Wi-Fi glyph's small "AP" marker (CUM-455): the setup network is up
// while Wi-Fi is not connected - setup or recovery mode. One rule for the renderer
// and the device's header-repaint watcher.
inline bool wifiApMarker(uint8_t wifiState, bool apUp) { return apUp && wifiState < 2; }

// A JOIN screen shows how to join the setup network (name, password, Wi-Fi-join
// QR): SetupInfo always, and the Sign-in QR (ConfigQr) while locked out.
inline bool isJoinScreen(attn::ScreenId id, const ScreenCtx& c) {
  return id == attn::ScreenId::SetupInfo || (id == attn::ScreenId::ConfigQr && c.lockedOut());
}

// Does this screen need a hand-entry sign-in code in ctx.webToken (CUM-452/453)?
// Only a join screen of a PROVISIONED Orchestrator. Once Wi-Fi is set up, the
// setup network's page no longer signs the owner in on its own (the token handout
// is unprovisioned-only), so the owner who joins it needs a code the sign-in gate
// will redeem. A first-run device signs in automatically, and Notifier has no web
// surface on the radio.
inline bool joinScreenNeedsSigninCode(attn::ScreenId id, const ScreenCtx& c,
                                      bool provisioned) {
  if (!provisioned || !c.modeName || std::string(c.modeName) != "orchestrator") return false;
  return isJoinScreen(id, c);
}

}  // namespace nimbus::render
