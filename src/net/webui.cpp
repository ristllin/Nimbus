// webui - see webui.h. Adapted from Nuage-Solide src/webui.cpp. Originally
// gutted to a config-only surface; the Orchestrator control surface (provider
// keys + verify gating + routing + memory panel) was re-added 2026-07 (plan
// ROUND 3 Part A), ported from Nuage's SETTINGS_HTML + /verify + /status.
//
// Orchestrator config threading: unlike the Config overrides (staged, because
// nimbus::Config is not thread-safe), the orchestrator settings are NVS-backed
// (agent::store) and NVS is internally mutexed - so the /api/orch handler
// reads/writes the store directly on the AsyncTCP task, exactly as Nuage's
// webui did. Live orchestrator state (model memory, jobs) crosses tasks only
// through the crash-safe accessors in agent/orchestrator.h.
//
// SECURITY: API keys and the Telegram token are WRITE-ONLY on this surface -
// /api/orch reports presence booleans, never echoes a secret. Every /api route
// (GET and POST) is gated on the per-device web token (webAuthOk); the only
// pre-auth surfaces are the static shell "/", "/logo.svg", and (unprovisioned
// only) the AP token handout + first-run /savewifi.
#include "webui.h"

#include <algorithm>   // std::min (heapMin vs the low-water mark)
#include "nimbus/orch/chat_attach.h"   // E2-IN1: the files of a chat message, its longest text
#include "nimbus/orch/e2_settings_rows.h"   // engine 2's settings rows (E2-Z16: shared with nimbusd)
#include "nimbus/orch/health_rows.h"   // parksJson: the park in /api/orch
#include "nimbus/orch/connectors_wire.h"   // /api/test/connwire grid seam
#include "../sys/lat_trace.h"              // E2-LAT1: /api/test/lat
#include "nimbus/orch/mcp_alias.h"        // E2-Z17 G64: /api/test/astool reads engine 1's names on engine 2

#include "version.h"  // NIMBUS_FW_VERSION/BUILD -> /api/state fw/build
#include "wifi_portal.h"
#include "nimbus/wifi/copy.h"   // captive-portal probe table + landing page (CUM-260)
#include "wifi_link.h"    // /api/wifi reorder - re-seed the failover policy after a change
#include "wifi_store.h"   // /api/wifi - the known-networks list (the stored password
                          // is read here ONLY to hand it back to the radio, never out)
#include "nimbus_config.h"

#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <Esp.h>
#include <esp_random.h>     // esp_random() - one-time sign-in code entropy (CUM-45)
#include <esp_heap_caps.h>  // heap_caps breakdown for /api/state mem{} (docs/memory-model.md)
#include <LittleFS.h>              // fs free/used for the memory panel
#include <solide/storage.h>        // SD card free/total (orch data store)
#include <solide/memory.h>
#include <solide/audio.h>          // mic/speaker diagnostics (VU meter, beep, loopback)
#include <math.h>                  // sqrtf/sinf for the audio diagnostics
#include "nimbus/fault.h"
#include "nimbus/param_stage.h"   // the params staged for the main task, stored first (E2-FIX611)
#include "nimbus/signin_codes.h"   // CUM-45: one-time sign-in codes (token out of URLs)
#include "nimbus/qr.h"             // CUM-51: server-rendered QR for the pairing card
#include "nimbus/docs_pack.h"      // CUM-62: global search over the embedded docs pack
#include "nimbus/orch/budget.h"    // headContextBudget - "auto (currently N)" effective caps
#include "nimbus/orch/compact.h"   // modelCtxTokens (window table)
#include "nimbus/orch/request_budget.h"   // sendFloorCounts - the mem block's floor pair
#include "nimbus/power/bright_cap.h"          // resilience: simulated mic/speaker faults
#include "nimbus/power/power_monitor.h"       // battery chemistry + custom curve parse (config)
#include "nimbus/power/power_policy.h"        // battSettingsLive - CUM-15 class predicate for batt.settingsLive
#include "nimbus_board_power.h"               // explicit per-board battMon default (CUM-202)
#include "nimbus_board_batt.h"                 // effective battery divider selection (CUM-370)
#include "nimbus_board_flip.h"                // explicit per-board display-flip base (CUM-189)
#include "nimbus/orch/danger_zone.h"          // CUM-15 confirm phrases (one source of truth)
#include "nimbus/orch/provider_caps.h"        // spendStop, dayStopLine (E2-SPD1)
#include "nimbus/orch/provider_slots.h"       // CUM-213: canonical provider registry (one source)
#include "nimbus/orch/model_key.h"            // usageModelKey - the mrate field's key
#include "nimbus/orch/model_ledger.h"         // parseModelRateField, editableHas
#include "nimbus/orch/caps.h"                  // kMemDirectiveMax - owner-directive byte cap
#include "nimbus/orch/directive.h"             // kOwnerDirectiveDefault - shipped default (single source)

#include "../agent/agent_config.h"
#include "../agent/memory_subsystem.h"
#include "../sys/web_task.h"            // setWebTask once the server runs (web_guard.h)
#include "../sys/agent_log.h"           // alog
#include "../sys/config_nvs.h"          // device identity (devName, P2)
#include "../sys/nvs_inventory.h"       // GET /api/nvs/stats - key names + entry counts
#include "../hw/tft_out.h"                     // /api/screenshot - the bytes on the glass
#include <solide/display_tft.h>                 // ...and the panel geometry it advertises
#include <solide/board.h>                       // board identity + panel-fixed capability
#include "nimbus/touch_cal.h"                 // tchCal validation (shared with the console)
#include "solide/touch.h"                     // live-apply a new calibration + touch::health()
#include "nimbus/orch/key_owner.h"   // lane E2-Z74: the key tail and owner facts on /api/orch
#include "nimbus/net/soak_state.h"            // CUM-257: uptime + soak counters onto /api/state
#include "../sys/ota_update.h"          // /api/ota/* + /api/state ota fields
#include "../sys/poll_watch.h"          // /api/state tgPoll liveness fields (lane TGSTALL)
#include "../sys/heap_watch.h"          // /api/state mem: low-water, alloc failures
#include "web_admission.h"              // big responses trickle or answer busy (internal SRAM)
#include "../sys/crash_report.h"        // /api/state boot object (reset reason, crash summary)
#include "../sys/card_format_state.h"   // E2-F1: /api/state files.format, the last Format card
#include "nimbus/sys/card_latch.h"       // E2-F1: the card gate's state for a format's refusal
#if defined(NIMBUS_TEST)
#include <WiFi.h>                         // E2-F1: /api/state mac (test images only)
#endif
#include "../agent/health.h"            // /api/health - device self-diagnosis (P5)
#include "../agent/fs_atomic.h"         // flashMounted - /api/state fsMounted
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: the dream turn and the old skill store (tools/engine/guard_files.txt)
#include "../agent/dream_subsystem.h"   // the last night - /api/state dream
#endif
#include "../agent/degraded_device.h"   // lane DEGRADE: /api/state degraded
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "web_engine2.h"               // lane E2-P-SURF: the turn inspector, the turn log
#endif
#include "../agent/spend_ceiling_store.h"   // lane DEF: the monthly spend ceiling (state + setting)
#include "nimbus/orch/budget_command.h"      // lane BUD: runsWhilePaused (the paused web chat)
#include "../agent/budget_command.h"         // lane BUD: the /budget changes the Usage page lists
#include "../agent/telegram.h"          // /api/telegram - allowlist + approval (P8)
#include "nimbus/net/tg_people_json.h"  // its answer (E2-SML2)
#include "ble_notifier.h"               // /api/health - BLE status (Notifier mode)
#include "nimbus/theme.h"
#include "nimbus/status_style.h"  // /api/themes roles[] - the legend single source               // /api/themes - palette source of truth
#include "../sfx/sound_fx.h"
#include "../sfx/sfx_sync.h"
#include "../hw/selftest.h"        // /api/selftest - device health-check engine
#include "../agent/orchestrator.h"
#include "../agent/loops_subsystem.h"   // /api/loops -> Local Loops
#include "../agent/adapters/tts_voices.h"
#include "../agent/model_refresh.h"   // R5: the dropdown refresh and fetchedAt
#include "../agent/provider_verify.h"
#include "../agent/model_pick.h"         // CUM-530: the model save rule (host-tested)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "../agent/settings_apply.h"     // E2-SET1: the settings table's one writer
#endif
#include "../agent/store.h"
#include "../sys/ps_json.h"                // PsramJsonAllocator - keep /api/models off internal heap
#include "nimbus/orch/model_catalog.h"    // role tokens for the catalog response
#include "nimbus/orch/fallback_rules.h"   // device fallback rule engine (GET/POST /api/fallbacks)
#include "nimbus/saver.h"                 // clampSaverMinutes (POST /api/config saverMin)
#include "relay_client.h"                // cloud tunnel status + control
#include "cloud_mint.h"                  // CUM-397: user-triggered device-key mint
#include "nimbus/cloud/device_key.h"     // CUM-397: capacity validation (one source of truth)
#include "nimbus/orch/key_shape.h"       // CUM-514: posted key/token shape check
#include "nimbus/orch/key_home.h"        // QW5: a key posted into another provider's slot
#include "nimbus/orch/posix_tz.h"        // QW5: a timezone rule the device cannot read is refused
#include "nimbus/orch/day_start.h"       // RB-REC5: the day start setting
#include "nimbus/orch/moderation.h"      // modSwitchRefused: a check needs a Mistral key
#include "../agent/connectors.h"           // /api/connectors - known catalog + host
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "../agent/asks_device.h"           // /api/state - how many things wait for his answer
#endif
#include "../agent/app_log_store.h"             // /api/connectors - what a server says of its tools (E2-ASK1)
#include "../agent/connector_discovery_dev.h"   // /api/connectors - the discovered registry (E2-C1)
#include "web_memory.h"
#include "web_page.h"                    // GET /, /app.js and /logo.svg
#include "web_files.h"                   // E1: /api/files* artifact-store routes
#include "web_skills.h"                  // the Skills page routes (both engines since lane E2-P-SKILL)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "nimbus/harness/plain/chat_commands.h"   // E2-FIX14: kNoAssistantMemoryLine
#endif
#include "web_prefs.h"   // lane J: the standing-rules routes                  // P2: /api/skills* dynamic-skill CRUD
#include "errlog_routes.h"               // CUM-401: /api/errlog via the deferred-route registry
#include "../agent/files_subsystem.h"      // E1: files::storageTruth for /api/state
#include "../sys/card_recovery_spi.h"       // E2-Z57: the card recovery's counters for /api/state

using nimbus::Param;
using nimbus::ProfileId;

namespace nimbus::net {

static AsyncWebServer s_server(80);
static bool s_noRoute = false;   // the request at hand ended in the catch-all (the web task only)
static WebConfig      s_wc;

// Is `id` on the Telegram allowlist RIGHT NOW? Reads NVS rather than
// telegram::isAllowed(), which serves the poll task's cached g_allowlist and so
// lags a just-added chat by up to a ~50 s long-poll. Both callers need the fresh
// answer to stay fail-closed: promoting an id the UI already shows allow-listed,
// and refusing to delete a tenant row whose absence would silently re-grant
// access.
static bool onFreshAllowlist(const String& id) {
  const String al = agent::store::telegramAllowlist();
  for (int s = 0; s < (int)al.length();) {
    int e = al.indexOf(',', s); if (e < 0) e = al.length();
    String t = al.substring(s, e); t.trim();
    if (t.length() && t == id) return true;
    s = e + 1;
  }
  return false;
}

// Repeated 401s -> show the Config QR on the panel (P3). Bumped by webAuthOk on
// the AsyncTCP task (single aligned writes); the QR re-show guard is main-task
// state inside consumeAuthQrRequest().
static volatile uint8_t  s_authFails       = 0;
static volatile uint32_t s_authFirstFailMs = 0;

// ===================== N1 UI endpoints (web app revamp) =====================
// Owned by lane N1 (CUM-45 and the web-app revamp). One-time sign-in codes keep
// the durable access token out of every URL: a Sign-in QR / cross-origin link /
// Wi-Fi-handoff link carries a short single-use code, and the page exchanges it
// once for the token over POST /api/signin/exchange. The HTTP endpoints run on the
// AsyncTCP task, but the device-screen Sign-in QR (CUM-209) mints from the MAIN
// task, so the table is guarded by a short spinlock - the same cross-task pattern
// as the config lock. The critical sections only wrap the O(CAP) table op, never
// the RNG / String work.
static nimbus::SigninCodes s_signinCodes;
static portMUX_TYPE s_signinMux = portMUX_INITIALIZER_UNLOCKED;

// Mint a fresh single-use code (12 hex chars from the hardware RNG) and register
// it. Returns the code by value. Safe to call from either task (spinlock-guarded).
static String mintSigninCode() {
  char buf[13];
  snprintf(buf, sizeof buf, "%08x%04x",
           (unsigned)esp_random(), (unsigned)(esp_random() & 0xFFFF));
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_signinMux);
  s_signinCodes.mint(buf, now);
  portEXIT_CRITICAL(&s_signinMux);
  return String(buf);
}

// Redeem a code once (spinlock-guarded, callable from the AsyncTCP handler).
static bool redeemSigninCode(const char* code) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_signinMux);
  const bool ok = s_signinCodes.redeem(code, now);
  portEXIT_CRITICAL(&s_signinMux);
  return ok;
}

// CUM-209: the device-screen Sign-in QR must carry a real single-use ?c= code so a
// scan signs the browser in with no typing (the QR used to encode a bare URL, so the
// landing page still asked for the code by hand). Rendered on the MAIN task, off the
// same code table the /api/signin/exchange handler redeems from - hence the spinlock
// in mintSigninCode() above. The code is CACHED and re-minted only when it nears
// expiry: the ConfigQr screen repaints on every knob event, and a code that changed
// every frame would produce a QR image that never settles long enough to scan. A
// cached code held for half its TTL keeps the QR image stable while still handing out
// a code with >= ~1 min of life on every scan. These two fields are touched only here
// (main task), so they need no lock of their own.
static String   s_panelCode;
static uint32_t s_panelCodeMintedMs = 0;
// Re-mint the panel code once it has spent 3/4 of its TTL, so a code handed to a
// scan always has >= 1/4 TTL (~30 s) of life left, while the QR image only changes
// ~once a TTL-window (not per frame). panelCodeStale() lets the main loop trigger a
// repaint on this cadence so a code never expires on a QR left on the screen.
static constexpr uint32_t kPanelCodeRefreshMs = nimbus::SigninCodes::DEFAULT_TTL_MS * 3 / 4;

static bool panelCodeExpiredBy(uint32_t now) {
  return s_panelCode.length() == 0 ||
         (uint32_t)(now - s_panelCodeMintedMs) >= kPanelCodeRefreshMs;
}

String panelSigninCode() {
  const uint32_t now = millis();
  if (panelCodeExpiredBy(now)) {
    s_panelCode = mintSigninCode();
    s_panelCodeMintedMs = now;
  }
  return s_panelCode;
}

// True when the cached panel code is due for a refresh - the main loop polls this
// while the Sign-in QR is on screen and requests a repaint so the displayed QR is
// re-minted before its code expires (CUM-209). Read-only: it never mints, so the
// repaint (which calls panelSigninCode()) is what actually rotates the code.
bool panelCodeStale() { return panelCodeExpiredBy(millis()); }

// CUM-295: the hand-entry "Show code" (TokenDetail) path. A person reading this code
// off the screen and typing it into another machine routinely needs more than the
// 2-minute scan window, so the DISPLAYED code is minted with the long display TTL
// and only re-minted once it stops working - expired, redeemed, or evicted (CUM-453) -
// never mid-read while it still redeems. It is a distinct
// slot in the SAME table the QR uses, so /api/signin/exchange redeems it unchanged.
// These fields are touched only from the main task (the panel renderer), so they
// need no lock of their own; only the table op takes the spinlock (in mintShowCode).
static String                    s_showCode;      // the code bytes shown on screen
static nimbus::SigninDisplayCode  s_showDisp;      // its expiry (host-tested lifecycle)

static String mintShowCode() {
  char buf[13];
  snprintf(buf, sizeof buf, "%08x%04x",
           (unsigned)esp_random(), (unsigned)(esp_random() & 0xFFFF));
  const uint32_t now = millis();
  portENTER_CRITICAL(&s_signinMux);
  s_signinCodes.mint(buf, now, nimbus::SigninCodes::DISPLAY_TTL_MS);
  portEXIT_CRITICAL(&s_signinMux);
  s_showCode = String(buf);
  s_showDisp.set(now, nimbus::SigninCodes::DISPLAY_TTL_MS);
  return s_showCode;
}

String showCodeRemint() { return mintShowCode(); }

// True once the shown code has expired (or none minted yet), so the loop repaints and
// showCode() re-mints - a dead code never sits on screen as if valid. "Dead" also
// covers a code the table no longer honors before its own expiry: already redeemed
// (the owner just signed in with it) or evicted (CUM-453), so the glass never keeps
// showing a code the sign-in gate will reject.
bool showCodeStale() {
  const uint32_t now = millis();
  if (s_showCode.length() == 0 || s_showDisp.expired(now)) return true;
  portENTER_CRITICAL(&s_signinMux);
  const bool live = s_signinCodes.isRedeemable(s_showCode.c_str(), now);
  portEXIT_CRITICAL(&s_signinMux);
  return !live;
}

String showCode() {
  if (showCodeStale()) return mintShowCode();
  return s_showCode;
}

uint32_t showCodeSecsLeft() { return s_showDisp.secsLeft(millis()); }
// ================== end N1 UI endpoints (file-scope state) ==================

// Per-device web auth (prism): a request must carry the device token (X-Nimbus-Token
// header, or a "t" FORM field), constant-time compared vs store::webAuthToken().
// Closes the unauthenticated config/CSRF surface - a cross-site form can't know the
// per-device token, so this doubles as CSRF defence.
//
// This header used to say "or ?t= param" and "the owner obtains it via the Config QR".
// Both were left behind by CUM-45 and both are wrong, which is worth spelling out
// because they contradicted the function body four lines below and cost real time:
// a QUERY ?t= is no longer accepted at all (see the body), and the Config QR carries
// a single-use ?c= sign-in code, never the durable token. The durable token reaches a
// caller by exactly ONE route, POST /api/signin/exchange, and is otherwise never
// emitted over the LAN. Anyone who needs it holds a code and exchanges it.
bool webAuthOk(::AsyncWebServerRequest* r) {
  String want = agent::store::webAuthToken();
  String got;
  // CUM-45: authenticate on the X-Nimbus-Token header (the fetch shim sends it on
  // every request) or a form field, NEVER a ?t= query param. A URL query lands in
  // browser/history/log records and syncs across machines; dropping it makes any
  // leaked deep link inert on every API route. New sign-ins arrive as a one-time
  // ?c= code exchanged over POST /api/signin/exchange, never the durable token.
  if (r->hasHeader("X-Nimbus-Token"))    got = r->getHeader("X-Nimbus-Token")->value();
  else if (r->hasParam("t", true))       got = r->getParam("t", true)->value();    // form
  bool ok = !(got.length() == 0 || got.length() != want.length());
  if (ok) {
    uint8_t diff = 0;                     // constant-time compare (no early-out on mismatch)
    for (size_t i = 0; i < want.length(); i++) diff |= (uint8_t)(got[i] ^ want[i]);
    ok = (diff == 0);
  }
  // 401->QR breadcrumbs (P3): a burst of failures usually means the owner is on
  // a token-less page - count them in a 60 s window; any authed request resets.
  if (ok) {
    s_authFails = 0;
  } else {
    const uint32_t now = millis();
    if (s_authFails == 0 || now - s_authFirstFailMs > 60000UL) {
      s_authFails = 1;
      s_authFirstFailMs = now;
    } else if (s_authFails < 255) {
      s_authFails = uint8_t(s_authFails + 1);
    }
  }
  return ok;
}

// True while the setup network signs its peers in on its own: nothing is saved in
// the Wi-Fi slot yet, so an AP peer is handed the token (the "/" and catch-all
// redirects) and /savewifi takes first credentials without one. Once Wi-Fi is saved
// it is not, and a join screen must carry a sign-in code instead (CUM-453). One rule
// for all of them so the handout and the on-screen code can never disagree.
bool apSignsInAutomatically() {
  return nimbus::sys::nvsGetStr(NIMBUS_KEY_STA_SSID).length() == 0;
}

// Reject an unauthenticated state-changing request with 401. Returns true if it blocked.
static bool authBlocked(::AsyncWebServerRequest* r) {
  if (webAuthOk(r)) return false;
  r->send(401, "application/json",
          "{\"error\":\"Signed-in link required. Scan the Sign-in QR; first-time setup signs in automatically.\"}");
  return true;
}

// The ONE success reply of an owner-config save route (CUM-479). `save` is opened
// before the route's first write; if ANY NVS write this request made did not land
// (a full partition), the owner gets HTTP 507 {"error":"storage_full","message":...}
// and the page toasts that sentence, never a {"ok":true} that reads as "Saved" over
// a dropped change. test_nvs_full pins every covered route to this helper.
static void sendSaved(::AsyncWebServerRequest* r, const nimbus::sys::SaveScope& save,
                      const String& okBody = "{\"ok\":true}", int okStatus = 200) {
  const nimbus::store::SaveReply rep =
      nimbus::store::saveReply(!save.failed(), okStatus, std::string(okBody.c_str()));
  r->send(rep.status, "application/json", rep.body.c_str());
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SML2 H: the answer to a change of who may use the device: 400 with a sentence when it was refused, 507 when a
// save failed, else ok, with what the page tells the person (`note`).
static void sendPeople(::AsyncWebServerRequest* r, const nimbus::sys::SaveScope& save, bool ok, const std::string& words) {
  JsonDocument d;
  if (ok) d["ok"] = true;
  if (words.length()) d[ok ? "note" : "error"] = words;
  String body;
  serializeJson(d, body);
  if (ok || save.failed()) return sendSaved(r, save, body);
  nimbus::net::admission::sendBody(r, 400, "application/json", body);
}
static void changePeople(::AsyncWebServerRequest* r, nimbus::orch::people::Act act, const String& id,
                         nimbus::orch::Role role = nimbus::orch::Role::User) {
  nimbus::sys::SaveScope save;
  std::string words;
  const bool ok = agent::orchestrator::changePeople(act, std::string(id.c_str()), role, words);
  sendPeople(r, save, ok, words);
}
#endif

// ---- curated override params (plan §5) -------------------------------------
// The subset the config page exposes as inputs; the rest stay profile-driven.
// `kind` drives the input widget on the client ("num" | "bool" | "posture").
struct ParamMeta { Param param; const char* kind; };
static constexpr ParamMeta kParams[] = {
  { Param::Posture,          "posture" },   // ring level (Dark/Calm/Full)
  { Param::RingBrightness,   "num"     },
  { Param::AttnHoldMs,       "num"     },   // how long a needs-you CTA holds (ms)
  { Param::CoalesceMs,    "num"     },
  { Param::DwellMs,          "num"     },
  { Param::TelemetryPeriodS, "num"     },
  { Param::TgLowBattPing,    "bool"    },   // Orchestrator low-battery Telegram alert
                                            // (now wired: lowBatteryPing gates on it)
};
static constexpr int kParamMetaCount = sizeof(kParams) / sizeof(kParams[0]);

// Deferred-apply staging. The /api/config handler runs on the AsyncTCP task
// (core 0); the Config it mutates is read by the main loop (core 1) with no
// atomicity on has_/val_. So EVERY mutation - profile, mode AND single-param
// overrides - is staged here from the handler and applied in loopWeb() on the
// main task, so the Config is only ever written from one task. This also gives
// a clean write-then-apply order (stage -> loopWeb writes -> onChanged reads).
// Each is STORED before it is staged, so the answer says whether it was saved.
static portMUX_TYPE s_cfgMux = portMUX_INITIALIZER_UNLOCKED;

static volatile bool    s_dirty     = false;  // any mutation -> fire onChanged
static volatile bool    s_ringRefresh = false; // theme (or other ring-affecting) change -> refreshRing
static volatile bool    s_ledConfirm  = false; // web action succeeded -> LED blip (P3)
// TFT first-run handoff: saving credentials must not let the main loop tear the
// setup AP down before the browser learns the exact, token-bearing LAN URL.
// AsyncTCP only sets these aligned one-shot flags; loop() consumes them.
static volatile bool    s_wifiJoinStarted = false;
static volatile bool    s_wifiHandoffReady = false;
static volatile bool    s_haveProf  = false;
static volatile int     s_pendProf  = 0;
static volatile bool    s_haveMode  = false;
static volatile int     s_pendMode  = 0;
// POST /api/onboard/restart - non-destructive restart staged to loopWeb() (the
// main task); ESP.restart() inline on the AsyncTCP task is unsafe (mode rule).
static volatile bool    s_onbRestartPending = false;
static volatile bool    s_restartPending = false;  // POST /api/restart - deferred plain restart (CUM-270)
// POST /api/preview staging - same single-writer-on-apply pattern as profile/
// mode above, just fired through onPreview instead of mutating Config/Selector
// (a preview never persists and never touches g_cfg).
static volatile bool    s_havePreview = false;
static volatile int     s_pendPreview = 0;
static volatile int     s_pendPreviewStatus = -1;
// POST /api/battcal staging - owner asserts a full pack. The battery model + its
// NVS save are main-task-owned, so the anchor is applied in loopWeb() (main task),
// never from the AsyncTCP handler.
static volatile bool    s_battCalPending = false;
static volatile bool    s_battResetPending = false;  // POST /api/battreset -> main task
static volatile bool    s_battHwPending = false;     // battery hardware (divider/capacity) -> main task
static volatile bool    s_saverPending  = false;     // screen-rest delay changed -> re-arm timer on main task
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static volatile bool    s_flipPending   = false;     // E2-SET1: the stored display flip -> applied on the main task
#endif
// Battery drain/storage staging (battery-measurement) - same main-task-apply pattern.
static volatile bool    s_storagePending = false;
static volatile int     s_storagePct     = 0;
// POST /api/wifi publishap|resume staging. Both re-point the radio AND (when the
// AP has to be re-asserted) restart the captive DNS server, which the main task
// pumps every loop in process() - so they are applied in loopWeb(), never from
// the AsyncTCP handler. One slot, so clicking both in quick succession lands the
// LAST intent rather than an arbitrary interleaving. 0 = none, 1 = publish, 2 = resume.
static volatile int8_t  s_wifiLinkAction = 0;
// When it was queued. The apply waits kWifiLinkFlushMs so the HTTP reply leaves
// before a publish drops the station link it travels on (CUM-452): applied at once,
// the reply died with the link and the page showed a fetch error, not the next step.
static volatile uint32_t s_wifiLinkAtMs = 0;
static constexpr uint32_t kWifiLinkFlushMs = 500;
// CUM-452: set when a publish is APPLIED (the radio really switched), so loop()
// puts the Setup screen up. Main-task only: written in loopWeb(), read by
// consumeSetupInfoRequest(), both on the main task.
static bool             s_setupInfoReq = false;
#ifdef NIMBUS_TEST
static volatile bool    s_drainPending = false, s_drainOn = false, s_drainDeep = false;
static volatile int     s_drainBright  = -1;   // battlab: per-run LED load; -1 = firmware default
static volatile int     s_drainTtl     = -1;   // battlab host dead-man seconds; -1 = default, 0 = off
#endif

// The param overrides the page and the assistant changed, stored (stagePins) and
// waiting for loopWeb() on the main task. Under the config lock.
static nimbus::ParamStage s_stage;

// ---- config lock (see webui.h) ---------------------------------------------
void lockConfig()   { portENTER_CRITICAL(&s_cfgMux); }
void unlockConfig() { portEXIT_CRITICAL(&s_cfgMux); }

// ---- helpers ----------------------------------------------------------------
// nvs.recentFails: the newest failed NVS writes, newest first, each with its number
// since boot (n) and age, so a reader can count which keys fail and how often.
static void addRecentFails(JsonObject nvs) {
  nimbus::store::RecentFails::Entry rf[nimbus::store::RecentFails::kRing];
  const size_t nrf = sys::recentPersistFails(rf, nimbus::store::RecentFails::kRing);
  JsonArray rfa = nvs["recentFails"].to<JsonArray>();
  const uint32_t nowMs = millis();
  for (size_t i = 0; i < nrf; ++i) {
    JsonObject e = rfa.add<JsonObject>();
    e["key"]  = (const char*)rf[i].key;   // copied by ArduinoJson (not a literal)
    e["n"]    = rf[i].seq;
    e["ageS"] = (uint32_t)(nowMs - rf[i].ms) / 1000;
  }
}

// The Telegram getUpdates offset cursor and backoff (telegram::pollStatus). RAM is the
// offset's truth while the device runs; tgOffsetSaved is false while its stored copy
// (only read at the next start) is behind, for example on a full NVS.
static void addTgPollState(JsonDocument& d) {
  const agent::telegram::PollStatus ps = agent::telegram::pollStatus();
  d["tgOffsetSaved"] = ps.offsetSaved;
  JsonObject tp = d["tgPoll"].to<JsonObject>();
  tp["offsetWrites"]     = ps.offsetWrites;
  tp["offsetWriteFails"] = ps.offsetWriteFails;
  tp["staleDrops"]       = ps.staleDrops;
  tp["backoffMs"]        = ps.backoffMs;
  tp["fails"]            = agent::telegram::consecutiveFails();
  // Lane TGSTALL: the poll task's liveness. silentS counts since its last beat (a
  // healthy task stays under a few seconds, a turn's slowest step under 120 s); the
  // device restarts itself at 300 s. stallStreak: guard restarts in a row before this boot.
  tp["silentS"]          = nimbus::pollwatch::silentS();
  tp["step"]             = nimbus::pollwatch::lastStep();
  tp["stallStreak"]      = nimbus::pollwatch::streakAtBoot();
}

// The NVS reserve and the moved stores: writes the reserve refused and keys the
// main-loop pass evicted since boot, whether the device is starved (owner settings
// still save, background saves do not), and whether the usage ledger file holds all
// recorded spend (false while a failed write is being retried).
static void addReserveState(JsonDocument& d) {
  const sys::NvsGuardStats g = sys::nvsGuardStats();
  JsonObject r = d["nvsReserve"].to<JsonObject>();
  r["entries"] = (uint32_t)nimbus::store::kNvsReserveEntries;
  r["refused"] = g.refused;
  r["evicted"] = g.evicted;
  r["starved"] = g.starved;
  d["usageSaved"] = agent::store::usageLedgerSaved();
}

// The card's figures for /api/state (storeSD/Total/Free and files{}), read under the
// card lock. The page polls this route every few seconds, so it never waits for a
// turn's tool (nimbus/sys/web_guard.h): while the lock is busy it serves the last
// figures it read, which change slowly, and says so (cardBusy).
struct CardFacts {
  bool sd = false;
  uint64_t totalMB = 0;
  uint64_t freeMB = 0;
  agent::files::StorageTruth truth;
};

static CardFacts readCardFacts(bool& busy) {
  static CardFacts s_last;          // the AsyncTCP task only
  static bool s_haveLast = false;
  // A filler's short try: the page polls this route every few seconds and the last
  // figures serve it, so the answer never pays the full web wait (bench, 26 Oct: a
  // busy answer then took 640-960 ms against a 1 s bar, the route itself 450-770 ms).
  agent::memory::WebLock card(nimbus::sys::kWebFillerWaitMs);
  busy = !card;
  if (busy) {
    if (s_haveLast) return s_last;
    CardFacts f;                    // nothing read yet this boot: the lock-free flags only
    f.sd = solide::storage::available();
    f.truth.present = agent::files::available();
    return f;
  }
  CardFacts f;
  f.sd = solide::storage::available();
  if (f.sd) {
    f.totalMB = solide::storage::cardSizeMB();
    f.freeMB = solide::storage::freeMB();
  }
  f.truth = agent::files::storageTruth();   // re-enters the held lock
  s_last = f;
  s_haveLast = true;
  return f;
}

// The spend limits' state and setup line for the web pages. Both accessors come back
// empty while a commit writes the spend file (web_task.h webTake): the last answers
// serve (the AsyncTCP task only), and a busy state skips the second try.
struct SpendFacts {
  std::string state;
  std::string setup;
};

static const SpendFacts& readSpendFacts() {
  static SpendFacts s_last;
  std::string state = agent::spend::stateJson();
  if (state.empty()) return s_last;
  s_last.state = std::move(state);
  std::string setup = agent::spend::setupText();
  if (!setup.empty()) s_last.setup = std::move(setup);
  return s_last;
}

// A polled page's body, whole or empty (an empty body answers busy, web_admission.h).
// ArduinoJson grows the String piece by piece (its writer first empties the string, so a
// reserve beforehand is lost) and a failed growth drops text mid-document.
static void serializeWhole(const JsonDocument& d, String& out) {
  const size_t n = measureJson(d);
  serializeJson(d, out);
  if (out.length() != n) out = String();
}

// The internal flash figures for /api/state. LittleFS counts its used blocks by walking
// the whole file area (480-500 ms on the bench, 27 Oct: nine tenths of this route) under
// its own lock, which a writer on another task holds for a whole write. They change
// slowly, so they are measured at most once a minute, and only once no turn has run for
// a while (a turn writes flash, at its end too: a walk then took 1.7-2 s on the bench);
// the last figures serve every other poll.
struct FlashFacts {
  uint32_t total = 0;
  uint32_t used = 0;
};

static FlashFacts readFlashFacts(bool fsUp) {
  static FlashFacts s_last;         // the AsyncTCP task only
  static uint32_t s_atMs = 0;
  static uint32_t s_turnSeenMs = 0;
  static uint32_t s_turns = 0;
  static bool s_haveLast = false;
  if (!fsUp) return FlashFacts{};
  const uint32_t now = millis();
  const uint32_t turns = agent::orchestrator::turnCount();
  if (agent::orchestrator::turnInFlight() || turns != s_turns) s_turnSeenMs = now;
  s_turns = turns;
  const bool stale = now - s_atMs >= nimbus::sys::kWebFlashFactsMaxAgeMs;
  const bool quiet = now - s_turnSeenMs >= nimbus::sys::kWebFlashFactsQuietMs;
  // The first figures wait only for no turn in flight (zeros until then); each call
  // below walks the file area, and the total never changes while it is mounted.
  if (s_haveLast ? (stale && quiet) : !agent::orchestrator::turnInFlight()) {
    if (s_last.total == 0) s_last.total = (uint32_t)LittleFS.totalBytes();
    s_last.used = (uint32_t)LittleFS.usedBytes();
    s_atMs = now;
    s_haveLast = true;
  }
  return s_last;
}

static void buildState(String& out) {
  JsonDocument d;
  const int mode = s_wc.currentMode ? s_wc.currentMode()
                                    : (int)solide::memory::getInt("mode", 0);
  d["fw"]    = NIMBUS_FW_VERSION;
  d["build"] = NIMBUS_FW_BUILD;
  d["mode"] = mode;
  d["jobs"] = s_wc.activeJobs ? s_wc.activeJobs() : 0;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  d["asks"] = agent::asksdev::waiting();
#endif
  // Memory picture. heap = free INTERNAL RAM right now (this is what turns/TLS draw
  // on and why it fluctuates); heapTotal = size of that internal pool; heapMin = the
  // lowest it has ever dropped to (headroom check). PSRAM is the 8 MB external pool
  // (TLS is routed here). fs = LittleFS flash (vectors, voice clips, config blob).
  d["heap"]       = (uint32_t)ESP.getFreeHeap();
  d["heapTotal"]  = (uint32_t)ESP.getHeapSize();
  // The all-time minimum, never above the low-water ladder's mark: inside a transport
  // exchange the heap reports its local-minimum monitor window instead.
  d["heapMin"]    = std::min((uint32_t)ESP.getMinFreeHeap(), nimbus::heapwatch::lowWater());
  d["psramFree"]  = (uint32_t)ESP.getFreePsram();
  d["psramTotal"] = (uint32_t)ESP.getPsramSize();
  // Per-capability breakdown so future agents MEASURE the internal-vs-PSRAM split
  // instead of conflating (docs/memory-model.md). intFree/intLargest = the scarce
  // internal pool + its largest contiguous block (what a TLS handshake needs);
  // dmaFree = DMA-capable internal (WiFi/I2S/SPI); spiLargest = PSRAM contiguous.
  JsonObject mem = d["mem"].to<JsonObject>();
  mem["intFree"]    = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  mem["intLargest"] = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  mem["dmaFree"]    = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DMA);
  mem["spiFree"]    = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  mem["spiLargest"] = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  // Internal-SRAM evidence: the low-water mark with what was running when it was set,
  // failed allocations since boot, the resting largest block, more stack marks.
  nimbus::heapwatch::stateInto(mem);
  // Worst free stack the tg_poll task (which runs the whole turn + tool loop) has
  // ever had, in bytes. This is the headroom over a canary overflow - the recurring
  // crash(panic). Watch it: if it approaches 0 the stack needs raising.
  mem["pollStackMin"] = (uint32_t)agent::telegram::pollStackMinFree();
  {   // rounds since boot, and those sent at the v5.1.1 send floor (candidate 4, F6)
    const nimbus::orch::SendFloorCounts fc = nimbus::orch::sendFloorCounts();
    mem["floorRounds"] = fc.floorRounds;
    mem["rounds"]      = fc.rounds;
  }
  // The AsyncTCP service task's current free stack (this handler runs ON it, so
  // its own high-water is the relevant number). Confirms the halved 8 KB has room.
  if (TaskHandle_t at = xTaskGetHandle("async_tcp"))
    mem["asyncStackMin"] = (uint32_t)uxTaskGetStackHighWaterMark(at);  // bytes (uint8_t StackType_t)
  {
    int rsm = nimbus::relay::stackMinFree();
    if (rsm >= 0) mem["relayStackMin"] = rsm;  // cloud relay task (Orchestrator only)
  }
  // Audio task high-water (CUM-222): the sfx task runs the sfx_sync TLS tick + MP3
  // reply decode; the music task streams SD MP3s. Both drive the internal-SRAM floor,
  // so surface their worst-ever free stack to confirm the reduced sfx stack (12 KB,
  // scratch moved to PSRAM) and the 8 KB music stack keep headroom under load.
  if (TaskHandle_t st = xTaskGetHandle("sfx"))
    mem["sfxStackMin"] = (uint32_t)uxTaskGetStackHighWaterMark(st);    // bytes (uint8_t StackType_t)
  if (TaskHandle_t mt = xTaskGetHandle("music"))
    mem["musicStackMin"] = (uint32_t)uxTaskGetStackHighWaterMark(mt);  // bytes; music is Orchestrator-only
  // Cloud tunnel (cumulo-nimbus) status. Present in both modes; reports disabled in
  // Notifier (the relay task only spawns in Orchestrator).
  nimbus::relay::statusInto(d["cloud"].to<JsonObject>());
  // CUM-397: whether this device already holds a Cumulo spend key, so the Cloud
  // access card can hide the mint affordance once a key exists (/api/state carries
  // no providers object; the key presence lives here next to the pairing state).
  d["cloud"]["hasCumuloKey"] = agent::store::hasCumuloKey();
  // Data store for orchestrator vectors/episodic: the SD card (16 GB+) when mounted,
  // else internal LittleFS flash. Reported as doubles (bytes) - a 16 GB card overflows
  // uint32 - with a label so the UI shows the right device + adaptive units.
  // No LittleFS walk while a storage erase runs: a full factory reset unmounts the
  // internal file area (scrubInternalFs) under this polled request otherwise.
  const bool fsUp = !agent::memory::erasing();
  const FlashFacts flash = readFlashFacts(fsUp);
  const uint32_t fsTotal = flash.total;
  const uint32_t fsUsed  = flash.used;
  d["fsTotal"]    = fsTotal;   // internal flash (firmware/config)
  d["fsUsed"]     = fsUsed;
  // Whether that file area is mounted at all (settings, routines and the dream state
  // live there): a bench run reads it before and after a DREAM drill.
  d["fsMounted"]  = fsUp && agent::flashMounted();
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  {
    const agent::dream::Status ds = agent::dream::status();   // the last night this boot
    JsonObject dj = d["dream"].to<JsonObject>();
    dj["known"] = ds.known;
    if (ds.known) {
      // const char* (copied): a const char[N] member would be kept by address as if
      // it were a literal, and ds is gone before the document is serialized.
      dj["last"] = ds.last;
      dj["cause"] = (const char*)ds.cause;
      dj["stateSaved"] = ds.stateSaved;
      dj["stateWhy"] = (const char*)ds.stateWhy;
    }
  }
#endif
  bool cardBusy = false;
  const CardFacts card = readCardFacts(cardBusy);
  d["cardBusy"]   = cardBusy;   // true: the card figures below are the last ones read
  const bool sd = card.sd;
  d["storeSD"]    = sd;
  d["storeLabel"] = sd ? "SD card" : "internal flash";
  d["storeTotal"] = sd ? (double)card.totalMB * 1048576.0 : (double)fsTotal;
  d["storeFree"]  = sd ? (double)card.freeMB * 1048576.0 : (double)(fsTotal - fsUsed);
  // Named-unit twins (owner: storeFree/Total read ambiguously vs sdprobe's MB
  // fields). The unnamed originals stay in BYTES for the page's sz() formatter.
  if (sd) {
    d["storeTotalMB"] = (uint32_t)card.totalMB;
    d["storeFreeMB"]  = (uint32_t)card.freeMB;
  }
  // NVS (the 20 KB settings partition, every namespace) in BYTES, CUM-479: used/free/
  // total from nvs_get_stats (free excludes the page NVS holds back for garbage
  // collection), `low` below the 4 KB owner-config headroom, plus the writes that did
  // not land since boot and the last failing key - the "why did my save 507" evidence.
  // recentFails (addRecentFails) and the Telegram offset state (addTgPollState) follow.
  {
    nimbus::store::NvsUsage u;
    JsonObject nvs = d["nvs"].to<JsonObject>();
    nvs["ok"]       = sys::nvsUsage(u);
    nvs["used"]     = u.usedBytes;
    nvs["free"]     = u.freeBytes;
    nvs["total"]    = u.totalBytes;
    nvs["low"]      = u.low;
    nvs["fails"]    = sys::persistFailures();
    nvs["lastFail"] = sys::lastPersistFailKey();
    addRecentFails(nvs);
  }
  addTgPollState(d);
  addReserveState(d);

  // HAL health (solide::begin per-subsystem) - which peripherals came up at boot.
  // Null accessor => reported all-up (can't tell). Lets STATUS/dashboards flag a
  // dead display/leds/storage/input without a camera.
  const uint8_t hm = s_wc.halMask ? s_wc.halMask() : 0x1F;
  JsonObject hal = d["hal"].to<JsonObject>();
  hal["display"] = (hm & 1) != 0;  hal["leds"] = (hm & 2) != 0;  hal["storage"] = (hm & 4) != 0;
  hal["memory"]  = (hm & 8) != 0;  hal["input"] = (hm & 16) != 0;
  // Memory-tier degradation (cheap accessors, no engine lock): the EFFECTIVE SD
  // state (physical mount AND not fault-injected) + the LittleFS-full pause flag.
  // memSd can read false while storeSD reads true - that is a simulated SD loss.
  d["memSd"]        = agent::memory::haveSd();
  d["memFlashFull"] = agent::memory::flashFull();
  d["sdLost"]       = agent::memory::sdLost();   // demoted mid-run (card was present at boot)
  // The episodic index covers every row on the card (false while it is still being
  // indexed after a restart, or when it stopped at its cap). Lock-free flag read.
  d["epiIndexComplete"] = agent::memory::episodicIndexComplete();
  // Injected resilience faults (nimbus::fault). Always 0 in production (only the
  // NIMBUS_TEST console / POST /api/fault can set them); surfaced so the HIL suite
  // can confirm an injection took and the degraded path is the one under test.
  const uint16_t fmask = nimbus::fault::mask();
  JsonObject fj = d["faults"].to<JsonObject>();
  for (uint8_t i = 0; i < nimbus::fault::COUNT; i++)
    fj[nimbus::fault::name(nimbus::fault::Cap(i))] = (fmask & (1u << i)) != 0;
  // The claim check's counters (replies sent back, replies given a line) stay at 0:
  // the check is gone (RB-Q1b, v5.2.0), and the bench and storm legs still read the keys.
  d["claimsCorrected"] = 0;
  d["claimsTailed"]    = 0;
  // Trace/media sidecar writes that failed since boot (L19-24): a failure leaves
  // the row with its clipped text only, so the count is what surfaces the loss.
  d["blobWriteFails"]  = agent::memory::blobWriteFails();

  // CUM-257: soak-observability fields (uptimeMs, ringBackstopFires, touch health)
  // in one place so the LAN-driven soak legs (CUM-243 ring backstop, CUM-248 touch
  // liveness) can read them over HTTP without a serial open that would reset the
  // board mid-run. Shape + monotonicity are host-tested via the helper directly.
  nimbus::net::soakStateInto(d.as<JsonObject>(), (uint32_t)millis(),
                             agent::orchestrator::ringBackstopFires(),
                             solide::touch::health());
  // solide::touch::health() only tracks the capacitive (FT6336U) ladder, so on a
  // resistive (XPT2046) board it stays all-zero and touch{} would read healthy even
  // when the controller is dead (MISO stuck high). Fold the nimbus-side resistive
  // liveness verdict in here so the wire tells the truth on both panels.
  if (s_wc.touchResistiveDegraded && s_wc.touchResistiveDegraded()) {
    JsonObject th = d["touch"];
    th["degraded"]      = true;
    th["resistiveDead"] = true;   // the stuck-high (all-4095) dead signature
  }

  power::Sample b = s_wc.power ? s_wc.power->sample() : power::Sample{};
  JsonObject batt = d["batt"].to<JsonObject>();
  batt["valid"]       = b.valid;
  batt["millivolts"]  = b.millivolts;   // pack mV (the analytics/history feed)
  // Raw computed pack mV, latched by the monitor BEFORE its plausibility gate. An
  // open sense line reads ~0 here while a real pack reads ~7000, so the two can be
  // told apart remotely even when both collapse `valid` to false. 0 on a monitor
  // with no voltage sense (NullMonitor). Diagnostics only, never a policy input.
  if (s_wc.power) batt["rawPackMv"] = s_wc.power->lastRawPackMv();
  // Honest sense-line telemetry: true when monitoring is ON but the reading has
  // been invalid across a debounce window (an open sense divider), which the
  // safety policy otherwise shows as desk-powered. Always present (false when
  // healthy / off) so a poller can rely on the field.
  batt["senseMissing"] = s_wc.batterySenseMissing ? s_wc.batterySenseMissing() : false;
  // Charge state, corrected SoC and charge flags all come from the BatteryModel:
  // it owns the time series, so it infers charging/full/discharging from the
  // voltage trend and calibrates the ADC's under-read top band. The raw driver
  // percent/onExternalPower are NOT authoritative on a board with no VBUS pin.
  if (s_wc.batteryEstimate) {
    const power::BatteryEstimate e = s_wc.batteryEstimate();
    batt["percent"]     = e.percent;
    // mvTrue: pack mV with the SAME top-band correction as `percent`, so the two
    // agree about one pack. `millivolts` above stays RAW on purpose - the Battery
    // Lab stores raw and applies its own per-device, multimeter-referenced
    // correction; pre-correcting the wire would double-correct it there.
    if (e.millivoltsTrue) batt["mvTrue"] = e.millivoltsTrue;
    batt["health"]      = e.healthPct;
    batt["segments"]    = e.segments;
    batt["chargeState"] = power::chargeStateStr(e.chargeState);
    batt["onExtPower"]  = e.onExternalPower;
    batt["charging"]    = e.chargeState == power::ChargeState::Charging;
    batt["full"]        = e.chargeState == power::ChargeState::Full;
    batt["calibrated"]  = e.calibrated;
    // Protection state (owner feature): the low-batt sleep threshold + the two
    // risk overrides, so every surface (web/AI/HIL) can see what is armed.
    batt["sleepMv"]   = agent::store::sleepMv();
    batt["wakeMv"]    = agent::store::wakeMv();
    batt["sleepOvr"]  = agent::store::sleepOvr();
    batt["brightOvr"] = agent::store::brightOvr();
    batt["brightCap"] = agent::store::brightOvr() ? 255 : nimbus::power::kBrightCap;
    // Battery hardware config (owner-set; boards differ). rtop/rbot are the divider
    // resistors, capMah the pack capacity - they drive voltage + estimations.
    batt["rtop"]   = agent::store::battRtop();
    batt["rbot"]   = agent::store::battRbot();
    batt["capMah"] = agent::store::battCapMah();
    batt["chem"]   = agent::store::battChem();     // "liion" | "lifepo4"
    batt["cells"]  = agent::store::battCellsOvr();  // 0 = board default
    batt["curve"]  = agent::store::battCurve();      // "" = chemistry default
    if (e.valid) {
      batt["minsToEmpty"] = e.minutesToEmpty;   // only while discharging
      batt["ratePctHr"]   = e.ratePctPerHr;
    }
    // Absolute capacity grounded in the externally-measured 3500 mAh nominal ×
    // runtime-referenced health (battery-measurement). 0 until health is learned.
    batt["capacityMah"] = int(e.healthPct) * agent::store::battCapMah() / 100;
  } else {
    batt["percent"]     = b.percent;
    batt["onExtPower"]  = b.onExternalPower;
    batt["charging"]    = b.charging;
  }
  // Drain/storage campaign state (battery-measurement). The host poller reads restingMv /
  // restingAgeS to log the calibration-grade resting curve; drainActive/deep confirm the
  // load is armed. Always present (false / 0 on a production build with no drain armed).
  if (s_wc.drainState) {
    bool da = false, dd = false, sa = false; uint16_t rmv = 0; uint32_t rage = 0;
    s_wc.drainState(da, dd, sa, rmv, rage);
    batt["drainActive"]   = da;
    batt["drainDeep"]     = dd;
    batt["storageActive"] = sa;
    batt["restingMv"]     = rmv;
    batt["restingAgeS"]   = rage;
  }
  // Thermal guard (fried-panel fix): die temperature + trip state - the campaign
  // harness logs dieTempC alongside every voltage sample now.
  if (s_wc.thermalState) {
    float dieC = 0; bool trip = false, abrt = false; uint8_t trips = 0;
    s_wc.thermalState(dieC, trip, trips, abrt);
    batt["dieTempC"]      = int(dieC * 10 + 0.5f) / 10.0;   // one decimal
    batt["thermalTrip"]   = trip;
    batt["thermalTrips"]  = trips;
    batt["thermalAbort"]  = abrt;
  }
  // battlab: the active per-run LED load + the divider the ADC actually applies,
  // so the host tool's resistor correction is self-describing
  // (mv_true = mv_reported * ratio_device / (dividerX100/100)).
  if (s_wc.drainBright) batt["drainBright"] = s_wc.drainBright();
  if (s_wc.drainTtlLeftS) batt["drainTtlLeftS"] = s_wc.drainTtlLeftS();
  // EFFECTIVE divider, not the raw NVS value: a fixed-divider board (all-in-one)
  // uses its onboard resistor value, so reporting the store default here would
  // mis-scale every voltage a host tool derives (CUM-370). Same selection the ADC
  // makes in main.cpp battDivX100().
  batt["dividerX100"] = nimbus::effectiveBattDivX100(agent::store::battDividerX100());
  // divFixed: the board carries a fixed onboard divider, so the rtop/rbot sense-
  // resistor inputs are a dead knob - the web tile hides them (CUM-370 / CUM-15).
  batt["divFixed"] = nimbus::boardHasFixedDivider();
  // ⚠ UNCONDITIONAL, unlike the protection knobs nested in `if (batteryEstimate)`
  // above: these are preferences, and a board with no pack fitted must still be
  // able to see and set them (the web UI hides the whole battery TELEMETRY section
  // when there is no valid reading).
  batt["lbRing"]  = agent::store::lowBattRing();
  batt["lbSaver"] = agent::store::lowBattSaver();
  // Battery monitoring on/off; default is board-derived (all-in-one boards, which
  // are fixed-panel boards, treat a battery as opt-in and default this OFF).
  const bool battMonOn = agent::store::battMon(nimbus::battMonDefaultForThisBoard());
  batt["battMon"] = battMonOn;
  // CUM-15 class (lying-knob): can lbRing/lbSaver act right now? Rationale at
  // power_policy.h battSettingsLive; the client only renders this verdict.
  batt["settingsLive"] = nimbus::power::battSettingsLive(battMonOn, b.valid);

  // E1 artifact store presence (SD /mem/files): the web UI's Files section +
  // the campaign harness read this.
  {
    const agent::files::StorageTruth& t = card.truth;
    JsonObject fl = d["files"].to<JsonObject>();
    fl["present"]     = t.present;
    fl["unsupported"] = t.unsupported;   // CUM-7: mounted card < 1 GB
    fl["count"]       = t.files;
    fl["bytes"]       = (unsigned long long)t.used;
    fl["quota"]       = (unsigned long long)t.quota;       // card - 512 MB reserve
    fl["cardFree"]    = (unsigned long long)t.cardFree;    // free-on-card
    // CUM-15 v2: advertise full-card format only when the firmware has the primitive
    // wired AND a card is mounted. Once the driver gained format() the hook is always
    // set, so a bare (bool)s_wc.sdFormat is always true and the control would show on a
    // device with no card - a knob that can only fail (CUM-290 lying-knob). cardTotal
    // is the mounted card's capacity (the driver reads 0 when no card is mounted, a
    // card that answers but does not open included), and the driver formats only a
    // mounted card, so the control shows exactly when it can act (E2-F1).
    fl["canFormat"]   = nimbus::orch::offerFormatCard((bool)s_wc.sdFormat, t.cardTotal > 0);
    // E2-F1: what a Format card did, on the first boot after it only (or a refusal, until the next restart), for
    // the page's note in the device's words, chosen by whether the card is mounted now. Absent otherwise.
    const nimbus::sys::CardFormatEvent fmt = nimbus::sys::cardFormatEvent();
    if (fmt.end != nimbus::sys::CardFormatEnd::None) {
      const bool mounted  = solide::storage::available();
      fl["format"]        = nimbus::sys::cardFormatSlug(fmt.end);
      fl["formatTries"]   = fmt.tries;
      fl["formatMounted"] = mounted;
      fl["formatNote"]    = nimbus::sys::cardFormatNote(fmt.end, mounted);   // the page shows the device's words
      fl["formatCrit"]    = nimbus::sys::cardFormatNoteCritical(fmt.end, mounted);
    }
  }

  bool sta = staConnected();
  d["sta"]   = sta;
  // Ruling 743: a page left open on the setup network holds the search for the home Wi-Fi back, so the page says when it goes on.
  if (!sta) d["wifiLooks"] = knownCount() > 0 && !nimbus::net::link::paused();
#if defined(NIMBUS_TEST)
  // E2-F1: test images only: the chip's MAC, so a destructive hardware leg can prove the HTTP target is the board
  // on its serial line (tests/hil/test_card_format.py) before it sends anything that erases.
  d["mac"] = WiFi.macAddress();
#endif
  // First-run gate: the web UI shows the setup wizard overlay while this is true
  // (cleared when the wizard finishes, or by an NVS-wipe factory reset).
  d["needsOnboarding"] = !agent::store::onboarded();
  // Lane DEF: the monthly spend ceiling (the paused banner, the wizard's defaults line).
  {
    const SpendFacts& sp = readSpendFacts();
    JsonDocument cd;
    if (!sp.state.empty() && deserializeJson(cd, sp.state) == DeserializationError::Ok)
      d["spend"] = cd.as<JsonObject>();
    d["setupDefaults"] = sp.setup;
  }
  // Lane DEGRADE: what the device runs degraded on, the same set its screen shows (count 0
  // and no items when nothing is). Always present, so a poller never meets an absent key.
  agent::degraded::into(d["degraded"].to<JsonObject>());
  if (s_wc.testWakeInfo) d["testWake"] = s_wc.testWakeInfo();   // test image only (CUM-248)
  // Onboarding summary truth (CUM-233): at least one provider verified - the SAME
  // gate /api/onboard/complete enforces. Lets the wizard's Done step derive its
  // summary from live server state instead of page-load-local flags that reset
  // across the setup-AP -> LAN handoff (which made it claim "Wi-Fi: not connected"
  // while the browser was talking to the device over that very Wi-Fi).
  {
    // CUM-246: any registry provider verified - enumerate the canonical registry, never
    // a hand-listed subset (the SAME gate /api/onboard/complete enforces).
    bool provVerified = nimbus::orch::anySlotWhere(
        [](const char* p) { return agent::store::verifyResult(p) == 1; });
    d["provVerified"] = provVerified;
  }
  d["staIp"] = sta ? staIp() : "";
  d["apIp"]  = apIp();
  d["mdns"]  = mdnsName();
  // Device identity (P2): the user-visible name + the live setup-AP SSID it
  // derives ("<name>-setup"). Renames apply on the next reboot.
  d["devName"] = sys::deviceName();
  // Device clock + timezone, for the UI badge/banner and browser-side "ago"/
  // "in" math (memory rows, routine next-runs). `local` is rendered HERE via
  // localtime_r - the browser must never parse a POSIX TZ string. Predicate is
  // the STRICT one (memory::clockSynced, >=2020): it implies the loops gate, so
  // the UI can never claim "synced" while dreaming would still be blocked.
  {
    JsonObject ck = d["clock"].to<JsonObject>();
    const time_t now = time(nullptr);
    ck["synced"] = agent::memory::clockSynced();
    ck["epoch"]  = (uint64_t)now;
    ck["tz"]     = agent::store::deviceTz();
    {
      char ds[6];
      nimbus::orch::day::formatStart(agent::store::dayStartMin(), ds);
      ck["day_starts"] = ds;   // RB-REC5: the setting as it applies (absent or invalid = 04:00)
    }
    struct tm lt;
    localtime_r(&now, &lt);
    char buf[20];
    snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d",
             lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    ck["local"] = buf;
  }
  // Which display panel this device is running (hardware identity, applied at
  // boot) - lets the dashboard and the HIL suites tell the two configs apart.
  d["scrModel"] = agent::store::screenModel();
  // The driver actually BOUND at boot. Differs from scrModel (the stored
  // preference) after a display change that hasn't been restarted into yet - the
  // onboarding wizard reads this to know a restart is still pending.
  {
    int b = agent::store::bootScreenIsTft();
    if (b >= 0) d["scrBoot"] = b ? "tft" : "eink";
  }
  // Board pinout identity (compile-time) + whether the panel is fixed. An
  // all-in-one board is fixed-panel (board().epd.sck < 0), so its scrModel cannot
  // change - the UI locks the selector and the setter rejects a switch.
#ifndef SOLIDE_BOARD
#define SOLIDE_BOARD solide_s3
#endif
#define NIMBUS_BSTR2(x) #x
#define NIMBUS_BSTR(x) NIMBUS_BSTR2(x)
  d["board"] = NIMBUS_BSTR(SOLIDE_BOARD);
  d["scrFixed"] = (solide::board().epd.sck < 0);
  // Capacitive touch reports pixel coordinates, so the resistive min/max
  // calibration is meaningless - the UI hides that field on such a board.
  d["touchCap"] = (solide::board().touchKind == solide::TouchKind::CapacitiveI2c);
  // Whether the board has a physical LED ring. A ringless board hides the ring-only
  // param cards and the ring simulator in the web UI (CUM-187); the ring params are
  // also omitted from d["params"] below, so the same predicate drives both surfaces.
  d["hasRing"] = solide::board().hasRing;
  // Idle minutes before the screen rests. Surfaced because it is an owner
  // setting the web UI edits, yet it was not readable back from any endpoint -
  // so its default (5 minutes, because a backlight is the
  // largest continuous draw) could not be confirmed on a device.
  d["saverMin"] = agent::store::saverMin();
  // Panel watchdog counters, on HTTP because reading them over the console
  // RESETS this board (DTR/RTS drive EN) and so destroys the very fault being
  // measured. A white screen could not be diagnosed live without this.
  //   panelResponding - the LIVE controller readback (the driver's RDDST-based
  //               healthy() read), always meaningful and independent of the probe
  //               below. false = not answering (RDDST no longer mirrors the mode we
  //               wrote); this is what catches the owner's black glass, and did not
  //               exist before. RDDID is not used: it reads 0x000000 on a healthy
  //               Freenove panel and would report a working panel as dead.
  //   panelMeasured - whether the register/pixel probe actually measured content
  //               this poll. When false, panelOk/panelPixOk are null (not measured)
  //               rather than a fabricated true, so "not measured" can never render
  //               as "healthy" here, in a poller, or in a fleet agent's telemetry.
  //   panelOk   - do the panel's registers still hold what we wrote? (measured)
  //   panelHeal - times the registers were found wrong and re-asserted
  //   panelPaint- unconditional watchdog repaints (covers the pixel-loss mode
  //               that no register reveals)
  if (agent::store::screenIsTft()) {
    // Honest display verdict. The old code emitted a literal `true` for panelOk /
    // panelPixOk whenever the probe was OFF (the shipped default), so these read
    // "ok" with ZERO live measurement even while the controller was entirely off
    // the bus - the lie behind the owner's black glass.
    const bool panelDead  = s_wc.panelControllerDead && s_wc.panelControllerDead();
    const bool panelProbe = nimbus::hw::tft::probeEnabled();
    // On a shared-MISO solide board the render-independent liveness poll is gated off
    // to protect touch (CUM-392), so the controller verdict is never maintained:
    // report panelResponding as null (not measured), never a fabricated true - the
    // same honesty as the null panelPixOk below (CUM-423). A confirmed-dead controller
    // still reads false; a self-checkable board that is answering reads true.
    const bool livenessKnown = !nimbus::hw::tft::panelReadbackGated();
    if (panelDead)           d["panelResponding"] = false;
    else if (!livenessKnown) d["panelResponding"] = nullptr;
    else                     d["panelResponding"] = true;
    d["panelMeasured"]   = panelProbe;
    if (panelDead) {
      // A confirmed not-answering controller is a fault every consumer must see,
      // even one that reads only the old booleans.
      d["panelOk"]    = false;
      d["panelPixOk"] = false;
    } else if (panelProbe) {
      d["panelOk"]    = nimbus::hw::tft::panelConfigOk();
      d["panelPixOk"] = nimbus::hw::tft::panelContentOk(4);
    } else {
      d["panelOk"]    = nullptr;   // not measured - never a fabricated true
      d["panelPixOk"] = nullptr;
    }
    d["panelHeal"]  = nimbus::hw::tft::healCount();
    d["panelPaint"] = nimbus::hw::tft::repaintCount();
    // The backlight is the difference between "black screen" and "white screen":
    // 0 means the panel is intentionally resting, non-zero means it is lit and
    // any blankness is the panel's own doing. Without this the two look the same
    // from here.
    d["panelBacklight"] = nimbus::hw::tft::backlight();
    // ⚠ backlight is the REQUESTED level; this says whether it is driveable at
    // all. A dark panel reporting backlight=100 with panelBlOk=false means the
    // light was never actually driven.
    d["panelBlOk"] = solide::display_tft::backlightAttached();
    // Content, not configuration: does the panel still hold the pixels we sent?
    // ⚠ Only probe when explicitly enabled - /api/state must not be able to
    // provoke the fault just by being polled. panelPixOk is emitted above with
    // panelOk (real bool when measured, null when the probe is off).
    d["panelProbe"]   = nimbus::hw::tft::probeEnabled();
    d["panelPixLost"] = nimbus::hw::tft::contentLostCount();
    // ⚠ The two that separate "we asked" from "it happened". repaintCount only
    // counts watchdog TRIGGERS; renderAndPush then drops the push if the driver
    // is still busy. A render task that died or wedged leaves busy=true forever,
    // so every push is silently dropped while the framebuffer, the registers and
    // the backlight all look perfect - which is exactly what a blank panel with
    // healthy diagnostics looks like.
    d["panelTask"] = solide::display_tft::taskAlive();
    d["panelBusy"] = solide::display_tft::busy();
  }
  d["tchCal"]   = agent::store::touchCal();
  d["apSsid"]  = apSsid();
  d["rssi"]  = sta ? rssi() : 0;

  const ProfileId user = s_wc.selector ? s_wc.selector->user() : ProfileId::Balanced;
  const ProfileId eff  = s_wc.selector ? s_wc.selector->resolve() : user;
  d["profile"]              = (int)user;
  d["effectiveProfile"]     = (int)eff;
  d["effectiveProfileName"] = nimbus::profileName(eff);

  // Snapshot every Config-derived value under the lock so the menu (main task)
  // can't tear a has_/val_ pair mid-read. Keep the critical section tiny - no
  // JSON/heap work inside it - then serialize from the snapshot below.
  int32_t posture = 0;
  int32_t pv[kParamMetaCount] = {};
  bool    pOv[kParamMetaCount] = {};
  if (s_wc.config) {
    lockConfig();
    posture = s_wc.config->effective(Param::Posture);
    for (int i = 0; i < kParamMetaCount; i++) {
      pv[i]  = s_wc.config->effective(kParams[i].param);
      pOv[i] = s_wc.config->hasOverride(kParams[i].param);
    }
    unlockConfig();
  }
  d["posture"] = posture;

  JsonArray arr = d["params"].to<JsonArray>();
  const bool hasRing = solide::board().hasRing;
  for (int i = 0; i < kParamMetaCount; i++) {
    Param p = kParams[i].param;
    // Ring-only params are hidden on a ringless board (CUM-187), from the same
    // isRingParam() predicate the device menu uses, so the two surfaces cannot drift.
    if (!hasRing && nimbus::isRingParam(p)) continue;
    nimbus::ParamMeta pm = nimbus::paramMeta(p);
    JsonObject o = arr.add<JsonObject>();
    o["key"]        = (int)p;
    o["name"]       = nimbus::paramName(p);
    o["label"]      = nimbus::paramLabel(p);        // human title
    o["desc"]       = nimbus::paramDescription(p);  // plain-English help
    o["kind"]       = kParams[i].kind;
    o["value"]      = pv[i];
    o["def"]        = nimbus::presetValue(user, p);
    o["overridden"] = pOv[i];
    o["min"]        = pm.min;                        // allowed range for the UI
    o["max"]        = pm.max;
    o["step"]       = pm.step;
  }
  // OTA firmware update (device-level, both modes) - the Device-tab panel and
  // the HIL suite read these; progress rides the 3 s /api/state poll.
  d["ota"]      = otaupd::statusStr();     // idle/checking/available/downloading/...
  d["otaResult"]= otaupd::checkResultStr(); // definitive check outcome: pending/
                                            // up-to-date/new-version/unreachable/failed
  d["otaPct"]   = otaupd::progressPct();   // -1 unless downloading
  d["otaLatest"]= otaupd::latestSeen();    // newest release seen ("" = none)
  d["otaNotes"] = otaupd::latestNotes();
  // E2-Z65: the last check settled with no image for this device's release type (the page says so, with the type).
  d["otaNoImage"] = otaupd::lastSettle() == nimbus::ota::CheckSettle::NoImage;
  d["otaType"]  = otaupd::releaseType();
  d["otaErr"]   = otaupd::lastError();
  d["otaErrInstall"] = otaupd::lastErrorWasInstall();   // the page's line: a failed install (U07) or check (U04)
  d["lastOta"]  = otaupd::lastResult();    // persisted outcome (ok/rollback/...)
  d["autoUpd"]  = agent::store::otaAutoUpdate();
  d["usbCfm"]   = agent::store::usbUpdateConfirm();  // require an on-device confirm before a USB update (CUM-391)
  d["otaSlot"]  = otaupd::runningSlot();    // running app slot (app0/app1) - install flip proof
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  d["prices"]   = otaupd::pricesStatus();   // E2-PRC2: the price file's line (update panel)
#endif
  // This boot (crash forensics): boot number, reset reason + raw ROM code, the clock the
  // RTC kept, and the core dump's summary when one is stored (crash: null otherwise).
  nimbus::crash::fillBootState(d["boot"].to<JsonObject>());
  {
    // E2-Z57: the card recovery (SPI-card boards): built in, the driver's bus known, on this boot, its counters.
    const nimbus::cardrec::Counters c = nimbus::cardrec::counters();
    JsonObject cr = d["cardRecovery"].to<JsonObject>();
    cr["built"] = c.built;
    cr["bus"] = c.bus;
    cr["on"] = c.on;
    cr["inits"] = c.inits;
    cr["retries"] = c.retries;
    cr["initFails"] = c.initFails;
  }
  serializeWhole(d, out);
}

// Store the overrides with `act` on every param in `params` (ParamStage bits), then stage
// it for the main task. Any task (the page's AsyncTCP task, the assistant's turn). False:
// the save did not land, so nothing changes, and the route's SaveScope answers 507.
static bool stagePins(uint16_t params, nimbus::Staged act, int32_t v) {
  return s_wc.config && s_stage.stage<ConfigLockGuard>(*s_wc.config, params, act, v, [](Config& next) {
    if (s_wc.selector) next.setProfile(s_wc.selector->user());   // the owner's pick, as persistConfig stores it
    return sys::savePins(next);
  });
}
// Every param the page shows ("Revert to defaults").
static constexpr uint16_t pageParams() {
  uint16_t bits = 0;
  for (const ParamMeta& m : kParams) bits |= nimbus::ParamStage::maskOf(m.param);
  return bits;
}
static constexpr uint16_t kPageParams = pageParams();

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stages params through the settings table
// Store and stage a single-param override / clear (runs on the AsyncTCP task). Returns
// true if the field matched a curated param (so the handler can mark it dirty); whether
// it was stored is the SaveScope's answer.
static bool applyParam(const String& name, const String& value) {
  if (!s_wc.config) return false;
  const bool on = value == "1" || value == "true";
  // Revert-to-defaults (owner 2026-07-18): a Clear on EVERY curated param, in one save.
  // The active battery mode then runs on its pure reference preset.
  if (name == "revert_overrides" && on) {
    (void)stagePins(kPageParams, nimbus::Staged::Clear, 0);
    return true;
  }
  for (const ParamMeta& m : kParams) {
    const String n((int)m.param);
    const bool set = name == String("p_") + n;
    if (!set && !(on && name == String("clr_") + n)) continue;
    (void)stagePins(nimbus::ParamStage::maskOf(m.param), set ? nimbus::Staged::Set : nimbus::Staged::Clear,
                    (int32_t)value.toInt());
    return true;
  }
  return false;
}
#endif

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// ---- lane E2-SET1: the settings table on the owner's page -------------------------------------------------------
namespace os = nimbus::orch::settings;

// The page's words for a value the table does not read (owner-facing; the e2 settings keep their own sentences).
static String webFault(const os::Row& r, const std::string& key, os::Fault f) {
  if (key == nimbus::orch::tx::kSettingCacheMin) return nimbus::orch::tx::kCacheMinRefused;
  if (r.kind == os::Kind::Bool) return "Choose on or off.";
  if (f == os::Fault::Range) {
    int32_t lo = 0, hi = 0;
    os::rangeOf(r, key, lo, hi);
    return "Enter a number from " + String(lo) + " to " + String(hi) + ".";
  }
  if (r.check == os::Check::DevName) return "Use letters, digits, spaces, - or _ (up to 24).";
  // The sentences the page's own checks gave before (QW5, RB-REC5).
  if (r.check == os::Check::Tz)
    return "That timezone rule is not one the device can read. Pick a suggestion from the list, or use this computer's "
           "timezone.";
  if (r.check == os::Check::DayStart) return nimbus::orch::day::kStartError;
  if (r.check == os::Check::Clock) return "Enter a time from 00:00 to 23:59, such as 08:00.";
  return "That value can't be used for this setting. Check it and try again.";
}

// One POSTed field as the table reads it (a field that is no row the page stores this way: nullptr). The spending
// figures and a provider's budget keep their own fields (E2-SPD1's parse; the budget's composite field). The page
// posts a row by its own key: the assistant's older names for a row (posture, ledBrightness, cacheMin...) are no field
// of the page, so they are ignored as any unknown field is.
static const os::Row* tableField(const AsyncWebParameter* prm, std::string& key, String& text, os::Value& v,
                                 os::Fault& fault) {
  if (!prm->isPost()) return nullptr;
  key = prm->name().c_str();
  const os::Row* row = os::find(key);
  if (!row || row->id == os::Id::SpendFigure || row->id == os::Id::ProviderLimit) return nullptr;
  if (!(row->flags & os::kPrefix) && std::strcmp(key.c_str(), row->key)) return nullptr;
  text = prm->value();
  text.trim();
  fault = os::fromText(*row, key, text.c_str(), v);
  return row;
}

// A settings-table field the save refused: 400 with the sentence to show.
static void sendFieldError(AsyncWebServerRequest* r, const String& err) {
  JsonDocument e;
  e["error"] = err;
  String out;
  serializeJson(e, out);
  nimbus::net::admission::sendBody(r, 400, "application/json", out);
}

// Every POSTed field that is a row the page stores through the table: all read first (one that does not read refuses
// the save, nothing stored), then each stored by the one writer. True when a field was a row.
static bool tableFields(AsyncWebServerRequest* r, bool& touched, String& err) {
  std::string key;
  String text;
  os::Value v;
  os::Fault fault = os::Fault::None;
  bool any = false;
  for (size_t i = 0; i < r->params(); i++) {   // every field read first: one that does not read stores nothing
    const os::Row* row = tableField(r->getParam(i), key, text, v, fault);
    if (row && fault != os::Fault::None) { err = webFault(*row, key, fault); return true; }
    any = any || row;
  }
  for (size_t i = 0; any && i < r->params(); i++) {
    const os::Row* row = tableField(r->getParam(i), key, text, v, fault);
    if (!row) continue;
    std::string e;
    if (os::write(*row, key, v, agent::settings::deviceWriter(), e) == os::Outcome::NotSaved && !e.empty())
      err = e.c_str();   // the setter's own refusal (a model or a provider it cannot take); a full store answers 507
    touched = true;
  }
  return any;
}
#endif

// ---- orchestrator control surface (plan ROUND 3 Part A) ----------------------

// Is this model pick allowed for the provider + role? THE check orch_model and spawns
// ask too (store::modelSelectable, lane F): the model store, else the cold-start list,
// plus the role defaults (lane DEF). On a refusal `err` names the allowed values,
// the role's default first (CUM-530).
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
static bool modelPickAllowed(const nimbus::orch::ProviderSlot& slot, bool orchRole,
                             const String& v, String& err) {
  if (!v.length()) return true;   // back to the provider default
  using nimbus::orch::PickRole;
  std::string text;
  if (agent::model_pick::allowed(slot.slug, v.c_str(), orchRole ? PickRole::Head : PickRole::Sub,
                                 agent::store::modelSources(slot.slug, text)))
    return true;
  agent::model_pick::PickLists l;
  l.choices = nimbus::orch::effectiveModelChoices(
      slot.slug, std::string(agent::store::modelChoices(slot.slug).c_str()));
  l.defaultModel = agent::store::roleDefaultModel(
                       slot.slug, orchRole ? nimbus::orch::DefaultRole::Head : nimbus::orch::DefaultRole::Sub)
                       .c_str();
  l.router = !strcmp(slot.slug, "cumulo");
  err = agent::model_pick::rejectMessage(slot.label, l).c_str();
  return false;
}

#endif
// A provider token is "known" for routing if it is a canonical slot OR the free-form
// custom endpoint (which has its own UI + verify path, so it is not in the registry).
static bool isKnownProvider(const String& p) {
  return nimbus::orch::isProviderSlug(p.c_str()) || p == "custom";
}

// Stream a store-built PSRAM JSON body (usage history, usage models) chunked and free
// it through the shared_ptr once the response is done - never copied into an
// internal-heap String. raw == nullptr (allocation failed) answers 500 oom.
static void sendPsJson(AsyncWebServerRequest* r, char* raw, size_t len) {
  if (!raw) { r->send(500, "application/json", "{\"error\":\"oom\"}"); return; }
  std::shared_ptr<char> body(raw, free);
  AsyncWebServerResponse* res = r->beginChunkedResponse(
      "application/json",
      [body, len](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
        if (index >= len) return 0;   // complete
        size_t take = len - index;
        if (take > maxLen) take = maxLen;
        memcpy(buf, body.get() + index, take);
        return take;
      });
  res->addHeader("Cache-Control", "no-store");
  r->send(res);
}

// POST /api/orch field "mrate" (per-model prices, 2026-10):
// "prov:microIn:microOut:model", the model last so an id holding ':' or '/' survives; field
// "mrate2" (lane E2-PRC1) "prov:microIn:microOut:microCacheR:microCacheW5m:microCacheW1h:model"
// also sets the cache prices (0 = the model's own or its provider's stated share). "mrate" keeps a
// row's stored cache prices; a price that is all zero (0:0 on "mrate") clears the row. An owner cache
// price is charged whenever it is set, also with the input and output left to the estimate.
// The provider must be a known LLM provider (Tavily has no models) and the model one
// the Prices table shows (store::editableModels: the choice list, the head and
// sub-agent models, models with spend or a price), so a stray value can never seed
// an arbitrary row. All zero clears the row. A refusal names the fix (400); a store
// failure is a 507 through the route's SaveScope (setModelRate reports "lfs_mrates").
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
static void applyModelRateField(const String& v, bool withCache, String& err) {
  static const char* kPick = "Pick a model from the list";
  nimbus::orch::ModelRateField f;
  const std::string text(v.c_str(), v.length());
  const bool parsed = nimbus::orch::parseModelRateField(text, f, withCache);
  if (!parsed ||
      !isKnownProvider(String(f.prov.c_str()))) {
    err = kPick;
    return;
  }
  const String prov(f.prov.c_str());
  const std::string editable = agent::store::editableModels(prov);
  char key[nimbus::orch::kModelKeyCap];
  nimbus::orch::usageModelKey(f.prov.c_str(), f.model.c_str(), "", key);
  const char* pick = nimbus::orch::editableHas(editable, f.model.c_str()) ? f.model.c_str()
                     : nimbus::orch::editableHas(editable, key)           ? key
                                                                          : nullptr;
  if (!pick) {
    err = kPick;
    return;
  }
  nimbus::orch::ModelRate price;
  price.microIn = f.microIn;
  price.microOut = f.microOut;
  price.microCacheR = f.microCacheR;
  price.microCacheW5m = f.microCacheW5m;
  price.microCacheW1h = f.microCacheW1h;
  switch (agent::store::setModelRate(prov, pick, price, !withCache)) {
    case nimbus::orch::RateEdit::Full:    err = "Price list full (32 models) - clear one first"; break;
    case nimbus::orch::RateEdit::Invalid: err = kPick; break;
    default: break;   // Ok, or WriteFailed: the SaveScope answers 507
  }
}

#endif
// True when the provider's API key is set (leaf map over the per-provider store
// accessors; defined below, forward-declared for the registry-driven emitter).
static bool providerKeyed(const char* p);

// Lane E2-Z74: the stored key of a provider slot, read only to derive what the owner's
// Models page may see of it (its last four characters, and whose it is when the provider
// said so this boot: nimbus/orch/key_owner.h). Never sent, logged or kept.
static String providerKeyOf(const char* p) {
  if (!strcmp(p, "openai")) return agent::store::openaiKey();
  if (!strcmp(p, "anthropic")) return agent::store::anthropicKey();
  if (!strcmp(p, "mistral")) return agent::store::mistralKey();
  if (!strcmp(p, "zai")) return agent::store::zaiKey();
  if (!strcmp(p, "cumulo")) return agent::store::cumuloKey();
  return String();
}
static void keyFactsOf(JsonObject o, const char* provider, const String& key) {
  nimbus::orch::keyowner::keyFacts(o, provider, std::string(key.c_str(), key.length()));
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-C2 section D: Mistral names its key's organization and workspace only on its own endpoint (read by
  // the discovery sweep, kept with the key's registry); the page shows them as text, bounded at 64 B each.
  std::string org, ws;
  bool ok = false;
  if (provider && std::strcmp(provider, "mistral") == 0 && agent::discovery::keyNames(org, ws, ok)) {
    if (!org.empty()) o["keyOrg"] = org;
    if (!ws.empty()) o["keyWs"] = ws;
  }
  if (ok) o["keyOk"] = true;   // lane E2-Z79: "key accepted, models not checked" until a Verify result
#endif
}

// Sanitize a comma-separated priority list: keep only known provider tokens,
// drop duplicates/whitespace. Returns "" if nothing valid survives (caller
// then ignores the field rather than persisting an empty routing list).
static String sanitizePriority(const String& in) {
  String out;
  int start = 0;
  while (start < (int)in.length()) {
    int comma = in.indexOf(',', start);
    if (comma < 0) comma = in.length();
    String tok = in.substring(start, comma);
    tok.trim(); tok.toLowerCase();
    if (isKnownProvider(tok) && (out.indexOf(tok) < 0)) {
      if (out.length()) out += ",";
      out += tok;
    }
    start = comma + 1;
  }
  return out;
}

static void buildOrchState(String& out) {
  JsonDocument d;
  const int mode = s_wc.currentMode ? s_wc.currentMode()
                                    : (int)solide::memory::getInt("mode", 0);
  d["running"]  = (mode == 1);
  nimbus::orch::parksJson(nimbus::orch::providerPark(), (uint32_t)millis(), d["parks"].to<JsonArray>());
  d["hasTg"]    = agent::store::telegramToken().length() > 0;
  // CUM-308: a token verified once (getMe) can be revoked later while the poll
  // loop keeps 401ing. authRejected() is the live debounced verdict; when it trips
  // it OVERRIDES the stale cached verify result to 0 (rejected) so this surface and
  // the Health row never disagree, and tgAuthFail carries the same signal explicitly.
  const bool tgAuthFail = agent::telegram::authRejected();
  d["tgVerify"] = tgAuthFail ? (int8_t)0 : agent::store::verifyResult("telegram");   // 1 ok / 0 rejected / -1 unknown
  d["tgAuthFail"] = tgAuthFail;                            // live poll auth failure (revoked token)
  d["tgVts"]    = agent::store::verifyTs("telegram");       // 0 => never verified
  d["tgVfyReason"] = agent::provider_verify::reason("telegram");   // QW5: why a check could not finish
  d["tgBot"]    = agent::store::tgBotName();                // @username from getMe ("" = unknown)
  d["tgAllow"]  = agent::store::telegramAllowlist();
  d["orchHost"] = agent::store::orchHost();
  d["orchHostEff"] = agent::store::resolvedOrchHost();   // E2-Z74: the head a turn runs on (marks the key in use)
  d["provPrio"] = agent::store::providerPriority();
  d["subPrio"]  = agent::store::subPriority();
  d["orchLoop"] = agent::store::orchToolLoop();
  d["midFail"]  = agent::store::midTurnFailover();
  d["codeSbx"]  = agent::store::codeSandbox();
  // How a PDF reaches the owner now (the one pdfRoute rule): the Code sandbox
  // status line (the PdfRoute slugs in connectors_wire.h).
  d["pdfRoute"] = agent::connectors::pdfRouteSlug();
  d["orchTrace"] = agent::store::orchTrace();   // glass-box trace capture (A4)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-P-SURF: the settings engine 2 does not read; the page hides each and says so in one line
  // ([control id, the line, how many label and hint rows above it go too]). E2-PAR1 (review par-rules-1): a
  // negative count keeps the control and puts the line under it: a setting engine 2 reads for less than engine 1.
  d["engine"] = 2;
  {
    JsonArray inert = d["inert"].to<JsonArray>();
    auto add = [&](const char* id, const char* line, int up) {
      JsonArray a = inert.add<JsonArray>();
      a.add(id); a.add(line); a.add(up);
    };
    // Fail-over, both fallback orders, the connectors and the sandbox switch (OpenAI head) act on the new
    // engine since E2-P-FO and E2-P-CONN2, so none is hidden.
    // The copy pass of 15 Dec 2026: a hidden control needs no line (the empty line, as compactEff); a kept one
    // says what it does for the person.
    add("orchTrace", "", 0);
    // E2-Z8 G12 (ruling 130 item 5): engine 1's loop and compaction controls, each naming what replaces it.
    add("orchLoop", "", 0);
    add("loopDeadline", "How long each routine may run, in seconds (at least 180).", -1);
    add("compactKB", "", 2);
    add("compactEff", "", 0);
    // Leftover a (E2-Z8, G83): the Memory page's earlier-engine panels engine 2 does not use; the earlier
    // memories themselves stay listed (search scope memories reads them, memory.edit changes them).
    add("scratchview", "The assistant's notes are now under Standing rules in the Library.", 2);
    add("cfg_rc", "", 1);
  }
  {
    // E2-Z8 G12: engine 2's own settings ([field, label, min, max, value]; the page draws one input each).
    namespace tx = nimbus::orch::tx;
    const tx::EngineSettings e = agent::store::e2Settings();
    nimbus::orch::e2SettingRows(d["e2"].to<JsonArray>(), e, true, true);   // the photo row (E2-PHO1) and the daily check's switch
  }
#endif
  d["ttsOn"]    = agent::store::ttsEnabled();   // "Voice replies" toggle (P2.5)
  d["tgLive"]   = agent::telegram::enabled();   // poll task actually running with a
                                                // token (false + hasTg => reboot needed)
  d["loopRounds"]   = agent::store::orchLoopRounds();
  d["loopRescap"]   = agent::store::orchLoopResultCap();   // 0 = auto (derived per turn)
  d["loopTotcap"]   = agent::store::orchLoopTotalCap();    // 0 = auto
  // Local Loops governor cap overrides (0 = no override, using the caps.h default).
  d["loopMaxCnt"]   = agent::store::loopCapMaxCount();
  d["loopMinIvl"]   = agent::store::loopCapMinIntervalS();
  d["loopFires"]    = agent::store::loopCapFiresPerDay();
  d["loopTokens"]   = agent::store::loopCapTokensPerDay();
  d["loopDevTok"]   = agent::store::loopCapDevTokensPerDay();
  d["loopDevFir"]   = agent::store::loopCapDevFiresWindow();
  {
    // Effective derived caps so the UI can render "auto (currently N)" - same
    // derivation the engine applies at turn time (budget.h anchor invariant).
    nimbus::orch::BudgetOverrides bov;
    bov.toolResultCap = agent::store::orchLoopResultCap();
    bov.toolTotalCap = agent::store::orchLoopTotalCap();
    const String h = agent::store::resolvedOrchHost();
    const auto b = nimbus::orch::headContextBudget(h.c_str(), agent::store::orchModel(h).c_str(),
                                                   agent::store::orchToolLoop(), bov);
    d["loopRescapEff"] = (int)b.toolResultBytes;
    d["loopTotcapEff"] = (int)b.toolTotalBytes;
    d["ctxTokens"] = b.ctxTokens;
    // Lane F: the automatic summary's trigger in effect (48, the default, follows the model
    // and the form its turn goes out in: the same budget).
    d["compactEffKB"] = (unsigned)(nimbus::orch::foldTriggerBytes(b, agent::store::compactAtKB()) / 1024u);
  }
  d["compactKB"]    = agent::store::compactAtKB();
  d["tlsSlots"]     = agent::store::tlsSlots();
  d["tlsVerify"]    = agent::store::tlsVerify();   // validate provider certs (default ON)
  d["capProbe"]     = agent::store::capProbe();     // capability validation mode (W3b): 0 off / 1 passive / 2 active
  d["fetchPol"]     = agent::store::fetchPolicy();  // W18 URL downloads: 0 off / 1 approve / 2 scan / 3 yolo
  d["modInbound"]   = agent::store::modInbound();   // CUM-69 moderation gates (non-admin only; paid per item)
  d["modOutbound"]  = agent::store::modOutbound();
  d["modInjection"] = agent::store::modInjection();
  d["capProbeH"]    = agent::store::capProbeHours(); // active re-verify interval (hours)
  d["loopDeadline"] = agent::store::orchLoopDeadlineS();
  // Token usage (Phase-0 TokenUsage seam) - real billed in/out tokens, last turn +
  // running session total. Honest counts only; no fabricated cost (needs a price table).
  {
    auto su = agent::orchestrator::sessionUsage();
    auto lu = agent::orchestrator::lastTurnUsage();
    JsonObject u = d["usage"].to<JsonObject>();
    u["turns"]   = agent::orchestrator::turnCount();
    u["sessIn"]  = su.promptTokens;
    u["sessOut"] = su.completionTokens;
    u["lastIn"]  = lu.promptTokens;
    u["lastOut"] = lu.completionTokens;
    // Per-provider monthly ledger (owner: budget per provider). The store hands back
    // a JSON array string (built under its own mutex); parse-and-copy it into the doc
    // so the Usage pane can render count-vs-budget bars per provider.
    {
      String pj = agent::store::providerUsageJson();
      JsonDocument pd;
      if (deserializeJson(pd, pj) == DeserializationError::Ok && pd.is<JsonArray>())
        u["byProvider"] = pd.as<JsonArray>();   // deep-copied into d
    }
    // Lane DEF: the monthly spend ceiling across all providers (the Usage meter).
    // Lane BUD: plus the limit changes made with /budget ("changes", newest first).
    {
      const SpendFacts& sp = readSpendFacts();
      JsonDocument cd;
      if (!sp.state.empty() && deserializeJson(cd, sp.state) == DeserializationError::Ok) {
        JsonDocument ch;
        if (deserializeJson(ch, agent::budget::changesJson()) == DeserializationError::Ok)
          cd["changes"] = ch.as<JsonArray>();
        u["ceiling"] = cd.as<JsonObject>();
      }
    }
  }
  d["sfxLvlN"]  = agent::store::sfxLevelNotif();
  d["sfxLvlO"]  = agent::store::sfxLevelOrch();
  d["sfxTheme"] = agent::store::sfxTheme();
  d["sfxVol"]   = agent::store::sfxVolume();
  d["sfxTier"]  = ::sfx::tierStr();
  d["sfxSync"]  = sfxsync::statusStr();
  d["sttProv"]  = agent::store::sttProvider();
  d["ttsProv"]  = agent::store::ttsProvider();
  d["ttsVoice"] = agent::store::ttsVoice();
  d["theme"]    = agent::store::theme();
  d["scrModel"] = agent::store::screenModel();
  d["scrFlip"]  = agent::store::tftFlip();   // display mounted 180 deg (TFT only)
  d["directive"]= agent::store::sysPrompt();
  // Shipped default + cap, so the web UI and setup wizard pre-fill and bound the
  // Directive box from the SAME source the prompt injector uses (never duplicated).
  d["directiveDefault"] = nimbus::orch::kOwnerDirectiveDefault;
  d["directiveMax"] = nimbus::orch::kMemDirectiveMax;
  d["verifyPending"] = agent::provider_verify::pending();

  JsonObject cust = d["cust"].to<JsonObject>();
  cust["base"]   = agent::store::customBase();
  cust["conv"]   = agent::store::customConv();
  cust["model"]  = agent::store::customModel();
  cust["hasKey"] = agent::store::customKey().length() > 0;
  keyFactsOf(cust, nullptr, agent::store::customKey());   // E2-Z74: its last four characters only

  // The provider ROWS the Models UI renders come from this object. Derived from the
  // canonical registry (nimbus::orch::kProviderSlots) so every provider - present and
  // future - is emitted here with the SAME verify/vts fields the UI unlocks on, in one
  // canonical order (recommended flagship first). CUM-213 closed the split where
  // cumulo/zai were emitted by hand beside a three-provider table: a provider missed
  // from one of those hand-lists showed its settings ungated, which is the exact bug.
  // label/keyField/recommended are emitted too so the front end inherits them for a
  // new provider instead of carrying its own hardcoded maps.
  JsonObject provs = d["providers"].to<JsonObject>();
  for (const auto& slot : nimbus::orch::kProviderSlots) {
    JsonObject o = provs[slot.slug].to<JsonObject>();
    o["label"]       = slot.label;
    o["keyField"]    = slot.keyField;
    o["recommended"] = slot.recommended;
    o["hasKey"]      = providerKeyed(slot.slug);
    keyFactsOf(o, slot.slug, providerKeyOf(slot.slug));   // E2-Z74: keyTail, keyOrg, keyWs
    o["verify"]      = agent::store::verifyResult(slot.slug);
    o["vts"]         = agent::store::verifyTs(slot.slug);
    o["vfyReason"]   = agent::provider_verify::reason(slot.slug);  // CUM-77 x1 §4 badge (L1 contract)
    // CUM-447: the measured largest free internal block and the gate it must clear,
    // so a low-memory deferral's pill hover names the real number instead of guessing.
    o["vfyMax8"]     = agent::provider_verify::deferMax8(slot.slug);
    o["vfyFloor"]    = agent::provider_verify::deferFloor();
    o["orchModel"]   = agent::store::orchModel(slot.slug);
    o["subModel"]    = agent::store::subModel(slot.slug);
    // Lane ALIAS: the chosen model under its current name. A provider that renamed a
    // model to an alias of a live row keeps the owner's pick; the settings show the
    // row that names it (canonicalModelFor), falling back to the pick itself when no
    // row holds it (a truly gone model) or no list is stored yet.
    {
      std::string mtext;
      agent::store::modelSources(slot.slug, mtext);
      const std::string om = std::string(agent::store::orchModel(slot.slug).c_str());
      const std::string sm = std::string(agent::store::subModel(slot.slug).c_str());
      std::string on = om.empty() ? std::string() : nimbus::orch::canonicalModelFor(slot.slug, mtext, om);
      std::string sn = sm.empty() ? std::string() : nimbus::orch::canonicalModelFor(slot.slug, mtext, sm);
      o["orchModelName"] = on.empty() ? om : on;
      o["subModelName"]  = sn.empty() ? sm : sn;
    }
    // Live-harvested list first (the verify pass reads /v1/models), static fallback
    // second. cumulo/zai carry a small compiled default so a model is selectable
    // before the first harvest; the harvested list wins once it lands.
    // CUM-530: THE derivation, so a Cumulo list an older build stored drops the
    // selectors no upstream runs here exactly as on the prompt and the save.
    o["choices"] = nimbus::orch::effectiveModelChoices(
        slot.slug, std::string(agent::store::modelChoices(slot.slug).c_str()));
  }

  d["hasTav"]    = agent::store::hasTavilyKey();   // web-search tool configured
  {
    const String tk = agent::store::tavilyKey();
    const std::string tail = nimbus::orch::keyowner::keyTail(std::string(tk.c_str(), tk.length()));
    if (!tail.empty()) d["tavTail"] = tail;   // E2-Z74: the web-search key's last four characters
  }
  d["tavVerify"] = agent::store::verifyResult("tavily");   // 1 ok / 0 rejected / -1 unknown
  d["tavVts"]    = agent::store::verifyTs("tavily");

  // Live orchestrator state via the cross-task-safe accessors (both are inert
  // empties in Notifier mode - see orchestrator.h).
  d["mem"]  = agent::orchestrator::memorySnapshot();
  d["jobs"] = serialized(agent::orchestrator::sessionsJson());

  serializeWhole(d, out);
}

// GET /api/models - the capability-aware catalog (contract on CUM-26). Reads each
// provider's model store (/data/models_<slug>.txt, lane F) and frames it with
// keyed/verified/probe and honest freshness: fetchedAt is the calendar time of the
// fetch (0 when the clock was unset, or for a list merged from an older build), and
// stale is true until a dated fetch is younger than the probe interval. Unusable
// models are omitted unless ?all=1 ("a model your key cannot use never appears"), and
// a model's chat roles are listed only while the one check accepts it. Each row says
// its price or priceSrc "unknown". Built in PSRAM; the store is scanned one row at a
// time (no row list held).
static bool providerKeyed(const char* p) {
  if (!strcmp(p, "openai")) return agent::store::hasOpenaiKey();
  if (!strcmp(p, "anthropic")) return agent::store::hasAnthropicKey();
  if (!strcmp(p, "mistral")) return agent::store::hasMistralKey();
  if (!strcmp(p, "zai")) return agent::store::hasZaiKey();
  if (!strcmp(p, "cumulo")) return agent::store::hasCumuloKey();
  return false;
}
// One provider's stored rows into `marr`. The "<n> more not shown" count (the store's
// bound, plus rows left out here) rides the last row shown, as the picker reads it.
static void addStoredRows(const char* p, const std::string& text, JsonObject o, bool includeUnusable,
                          uint32_t now) {
  nimbus::orch::ModelStoreMeta meta;
  const bool have = nimbus::orch::parseModelStoreHeader(text, meta);
  o["fetchedAt"] = meta.fetchedAt;
  o["refreshedAt"] = meta.fetchedAt;
  o["listSrc"] = have ? meta.src.c_str() : "none";
  o["total"] = meta.total;
  o["incomplete"] = meta.cut;
  JsonArray marr = o["models"].to<JsonArray>();
  if (!have) return;
  uint32_t hidden = 0;
  nimbus::orch::forEachStoreRow(p, text, [&](const nimbus::orch::ModelInfo& m) {
    if (!includeUnusable && !m.usable) { ++hidden; return true; }
    nimbus::orch::modelRowToJson(p, m, marr.add<JsonObject>(), now);
    return true;
  });
  const uint32_t more = meta.more + hidden;
  if (more && marr.size()) marr[marr.size() - 1]["more"] = more;
}
static void buildModelsCatalog(String& out, const String& only, bool includeUnusable) {
  JsonDocument d(&agent::PsramJsonAllocator::instance());
  const uint32_t now = nimbus::orch::calendarNowOrZero(time(nullptr));   // 0 until the clock is set
  const uint32_t ttl = (uint32_t)agent::store::capProbeHours() * 3600u;
  d["generatedAt"] = now;
  d["ttlSec"] = ttl;
  int rc = 0;
  const char* const* rt = nimbus::orch::roleTokens(rc);
  JsonArray roles = d["roles"].to<JsonArray>();
  for (int i = 0; i < rc; i++) roles.add(rt[i]);

  JsonObject provs = d["providers"].to<JsonObject>();
  // CUM-246: one row per canonical registry slot - no separate provider array to drift.
  for (const auto& slot : nimbus::orch::kProviderSlots) {
    const char* p = slot.slug;
    if (only.length() && only != p) continue;
    JsonObject o = provs[p].to<JsonObject>();
    o["keyed"] = providerKeyed(p);
    o["verified"] = agent::store::verifyResult(p);
    o["vfyReason"] = agent::provider_verify::reason(p);  // CUM-77 x1 §4 badge (L1 contract)
    o["vfyMax8"] = agent::provider_verify::deferMax8(p);   // CUM-447: deferral number + gate
    o["vfyFloor"] = agent::provider_verify::deferFloor();
    o["probe"] = agent::store::capProbe();
    const std::string text = agent::store::modelStoreText(p);
    addStoredRows(p, text, o, includeUnusable, now);
    const uint32_t at = o["fetchedAt"] | 0u;
    o["stale"] = !(now && at && now >= at && now - at <= ttl);
    // R5: a refresh is queued or running for this list (the dropdown polls until
    // fetchedAt moves, then says "Updated <time>").
    o["refreshPending"] = agent::model_refresh::pending(p);
  }
  serializeJson(d, out);
}

// GET /api/fallbacks - the active fallback rule set (contract on CUM-41; shared v1
// schema with the cloud). Serves the stored set if present, else the shipped
// size-class defaults built from providerPriority. The device-local envelope
// (source/syncedAt/embeddingsCrossProvider) rides outside the shared rule schema.
static void buildFallbacks(String& out) {
  JsonDocument d(&agent::PsramJsonAllocator::instance());
  const uint32_t sync = agent::store::fallbackSyncTs();
  const String stored = agent::store::fallbackRulesJson();
  nimbus::orch::FallbackRuleSet rs;
  const char* source;
  if (stored.length()) {
    nimbus::orch::parseFallbackRules(std::string(stored.c_str()), rs);
    source = sync ? "cloud" : "local";
  } else {
    std::vector<std::string> prio;
    String csv = agent::store::providerPriority();
    int start = 0;
    while (start < (int)csv.length()) {
      int comma = csv.indexOf(',', start);
      if (comma < 0) comma = csv.length();
      String p = csv.substring(start, comma);
      p.trim();
      if (p.length()) prio.push_back(std::string(p.c_str()));
      start = comma + 1;
    }
    rs = nimbus::orch::defaultRuleSet(prio);
    source = "default";
  }
  JsonObject root = d.to<JsonObject>();
  nimbus::orch::fallbackRulesToJson(rs, root);  // version + rules
  root["source"] = source;
  root["syncedAt"] = sync;
  root["embeddingsCrossProvider"] = false;  // hard invariant: embeddings never cross-provider
  serializeJson(d, out);
}

// Why POST /api/verify could not start a check (QW5), for the page to say so: another
// check running, a reply in flight (the check is queued to run right after it), or a
// low-memory deferral (recorded, retried by the device). Called right after a refusal.
static const char* verifyBusyWhy(const String& p) {
  if (agent::provider_verify::pending()) return "busy";
  if (agent::orchestrator::turnInFlight()) return "turn";
  if (agent::provider_verify::reason(p) == "low-memory") return "low-memory";
  return "busy";
}

// The /api/orch fields that change a key long-term memory can embed with.
static bool isEmbedKeyField(const String& n) {
  static const char* const kFields[] = {"oaiKey", "mistKey", "cumuloKey",
                                        "clr_oaiKey", "clr_mistKey", "clr_cumuloKey"};
  for (const char* f : kFields)
    if (n == f) return true;
  return false;
}

// Apply one POSTed orchestrator field. Key writes invalidate that provider's
// verify cache (result -1, ts 0 = "never verified") so a swapped key can't ride
// a stale "verified" badge. Returns true if the field was recognized.
// CUM-479: a key that did not store (a full NVS - the route's SaveScope answers 507)
// triggers none of its side effects: no verify reset or verify run against the OLD
// key, no live token swap the device would lose on the next boot. A clear is an
// erase, so clr_* lands even on a full partition (the storage-full remedy).
static bool applyOrchField(const String& n, const String& v, bool& cfgDirty, String& err) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // E2-SET1: the fields that are settings-table rows (the POST route reads them all first: tableFields).
  if (os::find(n.c_str()) && n != "budget" && nimbus::orch::spendFigureOf(n.c_str()) < 0) return true;
#endif
  // provider keys (set on non-empty; explicit clr_* to clear)
  if (n == "oaiKey")  { if (v.length() && agent::store::setOpenaiKey(v))    agent::store::setVerify("openai", -1, 0);    return true; }
  if (n == "antKey")  { if (v.length() && agent::store::setAnthropicKey(v)) agent::store::setVerify("anthropic", -1, 0); return true; }
  if (n == "mistKey") { if (v.length() && agent::store::setMistralKey(v))   { agent::store::setVerify("mistral", -1, 0); agent::connectors::resetMistralConnectorsProbe(); }   return true; }
  if (n == "clr_oaiKey")  { agent::store::setOpenaiKey("");    agent::store::setVerify("openai", -1, 0);    return true; }
  if (n == "clr_antKey")  { agent::store::setAnthropicKey(""); agent::store::setVerify("anthropic", -1, 0); return true; }
  if (n == "clr_mistKey") { agent::store::setMistralKey("");   agent::store::setVerify("mistral", -1, 0);   agent::connectors::resetMistralConnectorsProbe();   return true; }
  // Tavily web-search key (enables the web.search tool at the next boot/registration)
  if (n == "tavKey")     {
    if (v.length() && agent::store::setTavilyKey(v)) {
      // Verify-on-save like every other capability (owner: "unverified? verified but
      // no confirmation?"): one minimal real /search proves the key does work.
      agent::store::setVerify("tavily", -1, 0);
      agent::provider_verify::request("tavily");
    }
    return true;
  }
  if (n == "clr_tavKey") { agent::store::setTavilyKey(""); agent::store::setVerify("tavily", -1, 0); return true; }

  // custom endpoint
  if (n == "custBase")  { agent::store::setCustomBase(v);  return true; }
  if (n == "custKey")   { if (v.length()) agent::store::setCustomKey(v); return true; }
  if (n == "clr_custKey") { agent::store::setCustomKey(""); return true; }
  if (n == "custConv")  {
    if (v == "openai" || v == "mistral" || v == "anthropic") agent::store::setCustomConv(v);
    return true;
  }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  if (n == "custModel") { agent::store::setCustomModel(v); return true; }
#endif
  // Z.ai (GLM) + Cumulo router credentials. A key write invalidates the verify
  // cache and enqueues a verify (which probes/harvests + builds the catalog).
  if (n == "zaiKey")    { if (v.length() && agent::store::setZaiKey(v)) { agent::store::setZaiBase("");
                                            agent::store::setVerify("zai", -1, 0);
                                            agent::provider_verify::request("zai"); } return true; }
  if (n == "clr_zaiKey"){ agent::store::setZaiKey(""); agent::store::setVerify("zai", -1, 0); return true; }
  if (n == "cumuloBase"){ agent::store::setCumuloBase(v); return true; }
  if (n == "cumuloKey") { if (v.length() && agent::store::setCumuloKey(v)) {
                                            agent::store::setVerify("cumulo", -1, 0);
                                            agent::provider_verify::request("cumulo"); } return true; }
  if (n == "clr_cumuloKey") { agent::store::setCumuloKey(""); agent::store::setVerify("cumulo", -1, 0); return true; }

  // Per-provider budget (owner: "limit budget per provider"). Composite value
  // "provider:tokenLimit:callLimit:resetDay[:centsLimit]" - one field, correlated
  // knobs (W16 added the optional $ ceiling in cents). 0 limit = unlimited; resetDay
  // 1..28. Provider allowlisted to the known set so a stray value can't seed an
  // arbitrary NVS ledger entry.
  if (n == "budget") {
    int c1 = v.indexOf(':');
    if (c1 <= 0) return true;
    String prov = v.substring(0, c1);
    int c2 = v.indexOf(':', c1 + 1);
    int c3 = (c2 > 0) ? v.indexOf(':', c2 + 1) : -1;
    if (c2 <= 0 || c3 <= 0) return true;
    if (!(isKnownProvider(prov) || prov == "tavily" || prov == "custom")) return true;
    uint64_t tl = strtoull(v.substring(c1 + 1, c2).c_str(), nullptr, 10);
    uint32_t cl = (uint32_t)strtoul(v.substring(c2 + 1, c3).c_str(), nullptr, 10);
    // W16: optional 5th field - the $ ceiling in CENTS ("prov:tok:call:rd:cents").
    int c4 = v.indexOf(':', c3 + 1);
    String rdStr = (c4 > 0) ? v.substring(c3 + 1, c4) : v.substring(c3 + 1);
    int rd = rdStr.toInt();
    if (rd < 1) rd = 1; if (rd > 28) rd = 28;
    uint64_t cents = (c4 > 0) ? strtoull(v.substring(c4 + 1).c_str(), nullptr, 10) : 0;
    agent::store::setProviderBudget(prov, tl, cl, (uint8_t)rd, cents);
    return true;
  }
  // The provider FALLBACK prices: "provider:centsPerMIn:centsPerMOut:centsPerKCalls"
  // (same composite pattern as budget; 0 = unset). Since per-model prices (2026-10)
  // they price every model of the provider with no price of its own (the Prices
  // table's "Any other <provider> model" row). They feed the $ estimate, so they arm
  // the $ ceiling too: enforcement inputs, not display-only.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  if (n == "rates") {
    int c1 = v.indexOf(':');
    if (c1 <= 0) return true;
    String prov = v.substring(0, c1);
    int c2 = v.indexOf(':', c1 + 1);
    int c3 = (c2 > 0) ? v.indexOf(':', c2 + 1) : -1;
    if (c2 <= 0 || c3 <= 0) return true;
    if (!(isKnownProvider(prov) || prov == "tavily" || prov == "custom")) return true;
    uint32_t ri = (uint32_t)strtoul(v.substring(c1 + 1, c2).c_str(), nullptr, 10);
    uint32_t ro = (uint32_t)strtoul(v.substring(c2 + 1, c3).c_str(), nullptr, 10);
    uint32_t rc = (uint32_t)strtoul(v.substring(c3 + 1).c_str(), nullptr, 10);
    // E2-PRC1 (re-check 3): a model's own price stops at UINT32_MAX micro-USD per 1M; a provider's in and out (cents
    // per 1M tokens) and its call price (cents per 1K calls) each stop at the same figure in cents.
    static constexpr uint32_t kMaxCentsPerM = UINT32_MAX / 10000;
    if (ri > kMaxCentsPerM || ro > kMaxCentsPerM || rc > kMaxCentsPerM) { err = "Price too high - check the figure"; return true; }
    agent::store::setProviderRates(prov, ri, ro, rc);
    return true;
  }
  // One model's price (per-model prices, 2026-10): "prov:microIn:microOut:model".
  if (n == "mrate") { applyModelRateField(v, false, err); return true; }
  if (n == "mrate2") { applyModelRateField(v, true, err); return true; }   // E2-PRC1: with the cache prices

#endif
  // Conversation reset (benchmark isolation + owner "start fresh"): drops the
  // provider-side history chain so the next turn starts clean. State-only - no
  // TLS, safe on the AsyncTCP task.
  if (n == "convReset")     { agent::orchestrator::requestConvReset(); return true; }  // staged on tg_poll (prism B)
  if (n == "clearConv")     { if (v == "1") agent::orchestrator::requestConvClear(); return true; }  // /clear: drop conversation + active task, keep memory/files

  // routing (HUMAN-only surface - this handler is exactly that)
  if (n == "orchHost") {
    if (!v.length() || isKnownProvider(v)) agent::store::setOrchHost(v);
    return true;
  }
  if (n == "provPrio") {
    String s = sanitizePriority(v);
    if (s.length()) agent::store::setProviderPriority(s);
    return true;
  }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  // mistral/openai/cumulo do on-device voice, and only if a key is configured -
  // reject an unconfigured provider rather than store a voice setting that can
  // never run (the onboarding UI also gates this, this is the backstop). cumulo
  // is the metered router (CUM-376/CUM-439): its key is hasCumuloKey(), which
  // store::providerHasKey does not cover, so it is checked explicitly here.
  auto voiceProviderKeyed = [](const String& p) -> bool {
    if (p == "cumulo") return agent::store::hasCumuloKey();
    return (p == "mistral" || p == "openai") && agent::store::providerHasKey(p);
  };
  if (n == "sttProv") {
    if (voiceProviderKeyed(v)) agent::store::setSttProvider(v);
    return true;
  }
  if (n == "ttsProv") {
    if (voiceProviderKeyed(v)) agent::store::setTtsProvider(v);
    return true;
  }
  if (n == "ttsVoice") {   // free-form voice id/slug; validated against the provider on use
    if (v.length() <= 40) agent::store::setTtsVoice(v);
    return true;
  }
  if (n == "theme") {      // LED colour theme (resolver clamps unknown -> default)
    if (v.length() <= 16) { agent::store::setTheme(v); s_ringRefresh = true; }
    return true;
  }
  if (n == "subPrio") {
    String s = sanitizePriority(v);
    if (s.length()) agent::store::setSubPriority(s);
    return true;
  }

  // Per-provider model picks. One loop over the canonical registry (CUM-213):
  // cumulo/zai are first-class heads (CUM-242), so they validate exactly like the
  // BYOK providers. Lane F: a pick is accepted by the one model check (the store, a
  // probed alias, the cold-start list, the role defaults, or the value already stored,
  // so re-saving a card never fails on a pick a later list dropped); a refused pick is
  // a 400 naming the allowed values - it used to answer 200 ok and change nothing.
  for (const auto& slot : nimbus::orch::kProviderSlots) {
    const char* p = slot.slug;
    const bool isOrch = (n == String("orchM_") + p);
    const bool isSub  = (n == String("subM_")  + p);
    if (!isOrch && !isSub) continue;
    if (!modelPickAllowed(slot, isOrch, v, err)) return true;
    if (isOrch) agent::store::setOrchModel(p, v);
    else        agent::store::setSubModel(p, v);
    return true;
  }

#endif
  // directive + memory + telegram + tts
  if (n == "sysPrompt") { agent::store::setSysPrompt(v); cfgDirty = true; return true; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // E2-FIX14: engine 2 keeps no assistant memory to erase; the page says so instead of "Saved".
  if (n == "clearMem")  { if (v == "1") err = agent::plain::kNoAssistantMemoryLine; return true; }
#else
  if (n == "clearMem")  { if (v == "1") agent::orchestrator::requestMemoryClear(); return true; }
#endif
  if (n == "tgToken")   {
    if (v.length() && agent::store::setTelegramToken(v)) {
      // Verify-on-save (owner: "first run a tiny verification"): reset the verdict and
      // enqueue a getMe check on the arbited verify task. The UI polls the verdict.
      agent::store::setVerify("telegram", -1, 0);
      agent::provider_verify::request("telegram");
      // Take the new token LIVE (owner 2026-07-16: after replacing the token the poll
      // task kept fighting the OLD bot with 409s - it latched the token at boot). The
      // stored getUpdates offset belongs to the old bot, so reset it in NVS too (covers
      // Notifier mode, where no poll task is running to drain the staged swap).
      agent::store::setTelegramOffset(0);
      agent::telegram::applyToken(v);
    }
    return true;
  }
  if (n == "clr_tgToken") {
    agent::store::setTelegramToken("");
    agent::store::setVerify("telegram", -1, 0);
    agent::store::setTelegramOffset(0);
    agent::telegram::applyToken("");   // stop polling the old bot immediately
    return true;
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (n == "tgAllow") {   // E2-SML2: a whole new list, and who is the owner on it
    std::string words;
    const bool ok = agent::orchestrator::changePeople(nimbus::orch::people::Act::Replace, std::string(v.c_str()),
                                                      nimbus::orch::Role::User, words);
    if (!ok) err = words.c_str();   // refused: 400 with the reason
    return ok;
  }
#endif
  if (n == "tgAllow")   { agent::store::setTelegramAllowlist(v);
                          // Hot-reload (P2.6): the poll task re-reads at its loop top -
                          // an id added here works IMMEDIATELY (used to need a reboot,
                          // unlike /api/telegram/add which always reloaded).
                          agent::telegram::reloadAllowlist(); return true; }
  // Head multi-turn tool-use loop (P6: default ON, the turn path). HUMAN-only surface -
  // the model's config action can't reach these (not whitelisted benign keys).
  if (n == "orchLoop")     { agent::store::setOrchToolLoop(v == "1" || v == "true"); return true; }
  if (n == "codeSbx")      { agent::store::setCodeSandbox(v == "1" || v == "true"); return true; }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  if (n == "midFail")      { agent::store::setMidTurnFailover(v == "1" || v == "true"); return true; }
  if (n == "orchTrace")    { agent::store::setOrchTrace(v == "1" || v == "true"); return true; }
  if (n == "ttsOn")        { agent::store::setTtsEnabled(v == "1" || v == "true"); return true; }
  if (n == "loopRounds")   { agent::store::setOrchLoopRounds(v.toInt()); return true; }
  // Engine 2's own settings (e2_*, E2-Z8 G12, E2-CCH1, E2-PHO1, E2-DRM1) are settings-table rows (tableFields).
#endif
  // Lane DEF: the monthly spend ceiling in cents (1 to 100,000 USD; under 1 USD is
  // refused, over the top is held there), or "off" (lane DEF2: the owner's provider limits
  // alone apply). A write that did not land reports to the persist ledger, so the route
  // answers 507.
  if (n == "spendCeil") {
    if (v == "off") { agent::spend::setLimitMicro(0); return true; }
    const uint64_t micro = nimbus::orch::parseCeilingCents(std::string(v.c_str()));
    if (micro == 0) { err = nimbus::orch::kCeilingFieldRefusal; return true; }
    agent::spend::setLimitMicro(micro);
    return true;
  }
  // Lane DEF2: the owner's daily spend warning in cents (every provider together); 0 = the
  // default per-provider rule.
  if (n == "dailyWarn") {
    if (v == "0") { agent::spend::setDailyWarnMicro(0); return true; }
    const uint64_t micro = nimbus::orch::parseCeilingCents(std::string(v.c_str()), 10000ULL);   // from 1 cent
    if (micro == 0) { err = "daily warning must be a whole number of cents (0 for the default)"; return true; }
    agent::spend::setDailyWarnMicro(micro);
    return true;
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-SPD1: the daily cap (1 to 100,000 USD in cents, 0 = no cap) and the monthly warning (from 1 cent,
  // 0 = the built-in 80 percent warning), the same setters device.control writes.
  if (n == "dailyCap" || n == "monthWarn") {
    const bool cap = n == "dailyCap";
    uint64_t micro = 0;
    if (!nimbus::orch::parseFigureCents(cap, std::string(v.c_str()), micro)) {
      err = "Enter whole cents (a cap from 100), or 0.";
      return true;
    }
    (void)(cap ? agent::spend::setDayCapMicro(micro) : agent::spend::setMonthWarnMicro(micro));   // device.control's setters
    return true;
  }
#endif
  if (n == "loopRescap")   { agent::store::setOrchLoopResultCap(v.toInt()); return true; }  // per-tool-result byte cap (dialable for stress)
  if (n == "loopTotcap")   { agent::store::setOrchLoopTotalCap(v.toInt()); return true; }   // cumulative tool-output byte budget
  // Local Loops governor caps (routines) - owner may only TIGHTEN; reloadCaps() applies live.
  if (n == "loopMaxCnt")   { agent::store::setLoopCapMaxCount(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "loopMinIvl")   { agent::store::setLoopCapMinIntervalS(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "loopFires")    { agent::store::setLoopCapFiresPerDay(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "loopTokens")   { agent::store::setLoopCapTokensPerDay(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "loopDevTok")   { agent::store::setLoopCapDevTokensPerDay(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "loopDevFir")   { agent::store::setLoopCapDevFiresWindow(v.toInt()); agent::loops::reloadCaps(); return true; }
  if (n == "compactKB")    { agent::store::setCompactAtKB((uint16_t)v.toInt()); return true; }
  if (n == "tlsSlots")     { agent::store::setTlsSlots(v.toInt()); return true; }   // latched at boot (arbiter::begin)
  if (n == "tlsVerify")    { agent::store::setTlsVerify(v == "1" || v == "true"); return true; }   // live: next TLS connect honours it
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  if (n == "capProbe")     { agent::store::setCapProbe(v.toInt()); return true; }   // W3b: 0 off / 1 passive / 2 active
#endif
  if (n == "fetchPol")     { agent::store::setFetchPolicy(v.toInt()); return true; } // W18: 0 off/1 approve/2 scan/3 yolo
  // CUM-69 gates (non-admin). A write the settings store refuses is already recorded for the
  // route's SaveScope, which answers 507; the verdict is read here so it is never dropped.
  if (n == "modInbound" || n == "modOutbound" || n == "modInjection") {
    const bool on = v == "1" || v == "true";
    if (n != "modInjection" &&
        nimbus::orch::modSwitchRefused(on, n == "modInbound" ? agent::store::modInbound() : agent::store::modOutbound(),
                                       agent::store::mistralKey().length() > 0)) {
      err = nimbus::orch::kModNeedsMistralKey;
      return true;
    }
    const bool ok = n == "modInbound"  ? agent::store::setModInbound(on)
                  : n == "modOutbound" ? agent::store::setModOutbound(on)
                                       : agent::store::setModInjection(on);
    if (!ok) err = "That setting could not be saved. Try again.";
    return true;
  }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
  if (n == "capProbeH")    { agent::store::setCapProbeHours(v.toInt()); return true; }   // active re-verify interval (hours)
  if (n == "loopDeadline") { agent::store::setOrchLoopDeadlineS(v.toInt()); return true; }
  // Sound cues: per-mode sound levels + shared sound theme (clamped/validated).
  // constrain BEFORE the uint8_t cast - a raw (uint8_t)"260" wraps to 4 then clamps
  // to 3, and "256" wraps to 0 (silence), both reporting success on garbage input.
  if (n == "sfxLvlN")   { agent::store::setSfxLevelNotif((uint8_t)constrain(v.toInt(), 0, 3)); ::sfx::refreshConfig(); return true; }
  if (n == "sfxLvlO")   { agent::store::setSfxLevelOrch((uint8_t)constrain(v.toInt(), 0, 3));  ::sfx::refreshConfig(); return true; }
  if (n == "sfxVol")    { agent::store::setSfxVolume((uint8_t)constrain(v.toInt(), 0, 100));   ::sfx::refreshConfig(); return true; }
  if (n == "sfxTheme")  {
    if (v == "pulse") {
      agent::store::setSfxTheme(v);
      ::sfx::refreshConfig();
    }
    return true;
  }
#endif
  if (n == "tchCal")    {
    // Touch calibration, measured per unit (see nimbus/touch_cal.h). Validated
    // with the SAME parser the console uses so the two surfaces cannot drift,
    // and applied live - recalibrating should not need a restart.
    // CUM-479: apply live only what was stored - a 507 must not leave the panel on a
    // mapping the next boot forgets.
    if (v.length() == 0) {
      if (!agent::store::setTouchCal("")) return true;   // the route's SaveScope answers 507
      // Restore the per-board-model DEFAULT LIVE (CUM-189): the SAME orientation a
      // fresh board of this model boots with, not the generic driver default, so
      // clearing a mis-calibration returns to a known-good starting point for THIS
      // board. Sourced from the one boardDefaultCal() the boot path also reads, so
      // "clear" and "fresh boot" can never drift. Persisting alone left the live
      // mapping through the discarded calibration until a restart while the page
      // said "Saved" - and this is the recovery path an owner reaches for right
      // after mis-calibrating.
      const bool cap = solide::board().touchKind == solide::TouchKind::CapacitiveI2c;
      const nimbus::touch::Cal d = nimbus::touch::boardDefaultCal(
          cap ? nimbus::touch::TouchKind::Capacitive : nimbus::touch::TouchKind::Resistive);
      solide::touch::Calibration sc;   // driver-measured min/max; board-model flags
      sc.swapXY = d.swapXY;
      sc.invertX = d.invertX;
      sc.invertY = d.invertY;
      solide::touch::setCalibration(sc);
      return true;
    }
    nimbus::touch::Cal c;
    // ⚠ Return FALSE on a bad value. Returning true made the endpoint answer
    // {"ok":true} and the page toast "Saved" for a calibration the device had
    // just rejected - telling the owner a change happened that did not.
    if (!nimbus::touch::parseCal(std::string(v.c_str()), c)) return false;
    if (!agent::store::setTouchCal(v)) return true;      // the route's SaveScope answers 507
    solide::touch::Calibration sc;
    sc.minX = c.minX; sc.maxX = c.maxX;
    sc.minY = c.minY; sc.maxY = c.maxY;
    sc.swapXY = c.swapXY; sc.invertX = c.invertX; sc.invertY = c.invertY;
    solide::touch::setCalibration(sc);
    return true;
  }
  if (n == "scrModel")  {
    // Which panel is fitted. Persist only - the display and input drivers are
    // bound once at boot, so this deliberately has NO live side effect; the UI
    // tells the owner to restart. Reject unknown slugs (returning true for a
    // value we dropped would report a change that never happened).
    // A fixed-panel board (board().epd.sck < 0) can only be "tft"; reject a switch
    // to eink rather than brick the display until the next reflash.
    if (solide::board().epd.sck < 0 && v != "tft") return false;
    if (v != "eink" && v != "tft") return false;
    agent::store::setScreenModel(v);
    return true;
  }
  return false;
}

// ---- routes -----------------------------------------------------------------
void webCallbacksTestWake(std::function<String()> fn) { s_wc.testWakeInfo = std::move(fn); }

void beginWeb(const WebConfig& wc) {
  s_wc = wc;

  // Bring up the orchestrator memory subsystem (loads persisted vectors +
  // scratchpad, binds the embedder, registers memory.* tools) and, inside it, the
  // LittleFS mount. main.cpp starts the web server in Orchestrator mode only, so
  // flash storage (and every /data file) is mounted in that mode only.
  agent::memory::begin();

  s_server.on("/", HTTP_GET, [](AsyncWebServerRequest* r) {
    // On the password-gated setup AP, land the browser authenticated even when it
    // navigates STRAIGHT to the AP IP (not via the captive-portal probe that
    // onNotFound handles) - otherwise a fresh device shows the identify gate with
    // no token to paste, and the onboarding wizard is unreachable. Mirror the
    // onNotFound rule exactly: AP-only (never leak the token to a STA/LAN peer),
    // and always the device's OWN token (never reflect a client-supplied ?t=).
    // Hand out the token on the AP ONLY while UNPROVISIONED (parity with the
    // /savewifi bootstrap exception): first-run setup stays one-tap, but once WiFi
    // is saved, an AP peer knowing the shipped password no longer gets full control
    // for free - it hits the identify gate like any LAN peer. (webAuthToken() is
    // stable, so this only changes WHEN the token is auto-supplied, not its value.)
    const bool onAp = r->client() && isApInterface(r->client()->localIP());
    const bool provisioned = !apSignsInAutomatically();
    if (onAp && !provisioned && !(r->hasParam("t"))) {
      r->redirect(String("/?t=") + agent::store::webAuthToken().c_str());
      return;
    }
    sendConfigPage(r);
  });
  // CUM-565: the page script, a second response (web_page.cpp). Ungated like
  // the page: the browser loads it with a plain script tag, which carries no token.
  s_server.on("/app.js", HTTP_GET, [](AsyncWebServerRequest* r) { sendPageScript(r); });

  // The dotted-ring mark (generated PROGMEM SVG - tools/logo/gen_logo.py).
  // Deliberately UNGATED like "/": it is the page favicon and the identify
  // gate's logo, both needed before a token exists; a logo is not sensitive.
  // Cacheable - it only changes with a firmware flash.
  // CUM-718: the mintkey routes are registered BEFORE /api/cloud. The server matches
  // a route as "equal, or a prefix plus '/'" in registration order, so /api/cloud
  // registered first answered every /api/cloud/mintkey request (test_web_routes).
  // CUM-397: mint a Cumulo Nimbus spend key for THIS device. This is the ONLY code
  // path that mints; it fires solely from the user's Save click on the Cloud access
  // card (owner ruling 2026-09-14: nothing mints under the hood - not on pairing,
  // not on boot, not when the key is empty). POST validates the capacity and
  // enqueues the mint (the blocking TLS call runs on cloud_mint's own worker, never
  // this AsyncTCP task); the page polls GET for the honest outcome.
  s_server.on("/api/cloud/mintkey", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    // Strict "whole number of credits >= 1": every character a digit, no
    // truncation of "1.9" or "12abc" into an accepted value.
    const String v = r->hasParam("capacity", true)
                         ? r->getParam("capacity", true)->value()
                         : String();
    char* end = nullptr;
    const long capacity = v.length() ? strtol(v.c_str(), &end, 10) : 0;
    if (!v.length() || !end || *end != '\0' ||
        !nimbus::cloud::validMintCapacity(capacity)) {
      r->send(400, "application/json",
              "{\"error\":\"capacity_required\",\"message\":\"Enter a capacity of at "
              "least 1 credit.\"}");
      return;
    }
    if (!agent::store::cloudPaired()) {
      r->send(409, "application/json",
              "{\"error\":\"not_paired\",\"message\":\"This device is not paired with "
              "the cloud. Pair it first.\"}");
      return;
    }
    if (agent::cloud_mint::pending()) {
      // Never silently drop a second Save's capacity behind an in-flight mint.
      r->send(409, "application/json",
              "{\"error\":\"mint_in_progress\",\"message\":\"A key is already being "
              "minted. Wait for it to finish.\"}");
      return;
    }
    // The ONLY mint call site, and it declares its trigger: the user's Save.
    if (!agent::cloud_mint::request(nimbus::cloud::MintTrigger::UserSave, capacity)) {
      r->send(503, "application/json",
              "{\"error\":\"busy\",\"message\":\"Device is busy. Try again.\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true,\"pending\":true}");
  });
  s_server.on("/api/cloud/mintkey", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::cloud_mint::Status st = agent::cloud_mint::status();
    // Kick the cumulo verify exactly once when a mint first reports Done, from HERE
    // (the AsyncTCP task, like the manual paste path) rather than the mint worker,
    // so two TLS task stacks never coexist. Re-armed while the next mint is pending.
    static bool verifyKicked = false;
    if (st.state == agent::cloud_mint::State::Pending) verifyKicked = false;
    if (st.state == agent::cloud_mint::State::Done && st.ok && !verifyKicked) {
      // Latch only on a successful enqueue: request() returns false while the
      // verify slot is busy, so the next poll retries instead of losing the verify.
      verifyKicked = agent::provider_verify::request("cumulo");
    }
    const char* state =
        st.state == agent::cloud_mint::State::Pending ? "pending"
        : st.state == agent::cloud_mint::State::Done  ? "done"
        : st.state == agent::cloud_mint::State::Error ? "error"
                                                      : "idle";
    JsonDocument d;
    d["state"]    = state;
    d["ok"]       = st.ok;
    d["capacity"] = st.capacity;
    if (st.max) d["max"] = st.max;
    if (st.label.length()) d["label"] = st.label;
    d["message"] = st.message;
    String out;
    serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out);
  });

  // --- Cloud tunnel (cumulo-nimbus) --------------------------------------------
  // GET returns the status object; POST performs an action (optin/optout/pair/unpair).
  // Token-gated like every other state-changing endpoint.
  s_server.on("/api/cloud", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    JsonDocument d;
    nimbus::relay::statusInto(d.to<JsonObject>());
    String out;
    serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out);
  });
  s_server.on("/api/cloud", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String action = r->hasParam("action", true) ? r->getParam("action", true)->value() : "";
    if (action == "optin") {
      nimbus::relay::requestOptIn(true);
    } else if (action == "optout") {
      nimbus::relay::requestUnpair();
      nimbus::relay::requestOptIn(false);
    } else if (action == "pair") {
      nimbus::relay::requestOptIn(true);
      nimbus::relay::requestPair();
    } else if (action == "unpair") {
      nimbus::relay::requestUnpair();
    } else {
      r->send(400, "application/json", "{\"error\":\"bad_action\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true}");
  });

  s_server.on("/logo.svg", HTTP_GET, [](AsyncWebServerRequest* r) { sendLogo(r); });

  s_server.on("/api/state", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    String s; buildState(s);
    net::admission::sendJson(r, std::move(s));  // never the basic response (web_admission.h)
  });

  // What fills the settings storage (NVS): every key in every namespace with its type,
  // size and entry count, plus the partition totals in entries. Names and sizes only,
  // never a value (nvs_inventory reads sizes with a NULL buffer). Owner sign-in only.
  s_server.on("/api/nvs/stats", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    JsonDocument d(&agent::PsramJsonAllocator::instance());
    sys::NvsEntryTotals t;
    d["ok"] = sys::nvsEntryTotals(t);
    JsonObject part = d["entries"].to<JsonObject>();
    part["used"] = t.used;
    part["free"] = t.free;
    part["total"] = t.total;
    part["namespaces"] = t.namespaces;
    JsonArray keys = d["keys"].to<JsonArray>();
    bool truncated = false;
    const size_t listed = sys::nvsForEachKey(
        [&](const sys::NvsItem& it) {
          JsonObject k = keys.add<JsonObject>();
          k["ns"] = it.ns;   // copied: the iterator's buffers are reused
          k["key"] = it.key;
          k["type"] = nimbus::store::nvsKindName(it.kind);
          k["bytes"] = it.bytes;
          k["entries"] = it.entries;
        },
        nimbus::store::kNvsListMaxKeys, &truncated);
    d["count"] = (uint32_t)listed;
    d["truncated"] = truncated;
    String out;
    serializeJson(d, out);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", out);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // Token-gated "how to connect to this device" bundle. Returns the setup-AP
  // PASSWORD and the auth TOKEN, which are deliberately kept OFF the open
  // /api/state (the token is the auth secret; the AP password lets you join the
  // setup network). Only a caller that already holds the token (scanned the QR)
  // can read them - an unauthenticated GET gets 401, and the page then shows a
  // "scan the QR" hint instead. The open state fields (name/ssid/mdns) stay on
  // /api/state; this endpoint completes the picture for an authenticated owner.
  s_server.on("/api/connect", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const bool sta = staConnected();
    const String tok  = agent::store::webAuthToken();
    const String host = sta && staIp().length() ? staIp() : apIp();
    JsonDocument d;
    d["name"]   = sys::deviceName();
    d["apSsid"] = apSsid();
    d["apPass"] = nimbus::net::apPass();
    d["mdns"]   = mdnsName();
    d["ip"]     = sta ? staIp() : "";
    d["apIp"]   = apIp();
    d["token"]  = tok;
    // Cross-origin one-click sign-in without the durable token in a URL (CUM-45):
    // each address gets its OWN one-time ?c= code (the browser stores the token per
    // ORIGIN, so http://<ip> and http://<name>.local each need to sign in once).
    // The page exchanges the code for the token over POST and strips the URL; a
    // copy of the link in synced history is inert once used or after the TTL.
    d["url"]    = String("http://") + host + "/?c=" + mintSigninCode();
    if (sta) d["mdnsUrl"] = String("http://") + mdnsName() + "/?c=" + mintSigninCode();
    // Bluetooth (Notifier link): the ring/panel are painted over a bonded BLE link in
    // Notifier mode. macOS hides the central's identity for a custom peripheral, so we
    // can show the bond COUNT + this device's BLE address (for targeting), not "who".
    d["bleOn"]    = net::ble::enabled();
    d["bleConn"]  = net::ble::connected();
    d["bleBonds"] = net::ble::numBonds();
    d["bleMac"]   = net::ble::macAddress();
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // ---- One-time sign-in code exchange (CUM-45, N1 UI endpoint) --------------
  // PRE-AUTH by design: the caller does not have the token yet - that is the
  // whole point. It presents a single-use, short-lived code (from a Sign-in QR,
  // a cross-origin link, or the Wi-Fi handoff) and receives the durable token in
  // the response body, which the page stores client-side and sends as a header
  // thereafter. A wrong/expired/reused code returns 401 and reveals nothing. The
  // code table is single-use, so a leaked link cannot be replayed.
  s_server.on("/api/signin/exchange", HTTP_POST, [](AsyncWebServerRequest* r) {
    String code = r->hasParam("code", true) ? r->getParam("code", true)->value() : "";
    if (code.length() == 0 || !redeemSigninCode(code.c_str())) {
      r->send(401, "application/json", "{\"error\":\"invalid or expired code\"}");
      return;
    }
    JsonDocument d;
    d["token"] = agent::store::webAuthToken();
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // ---- Mint a fresh one-time sign-in code (CUM-45, N1 UI endpoint) ----------
  // Token-gated: only an already-signed-in caller can mint a code, which it uses
  // to render a Sign-in QR or hand off a cross-origin link. Contract for other
  // lanes that render the device-screen QR: fetch a code here (or mint one via
  // the same table) and encode "http://<host>/?c=<code>", never "?t=<token>".
  s_server.on("/api/signin/code", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const bool sta = staConnected();
    const String host = sta && staIp().length() ? staIp() : apIp();
    // ONE code, reused for the raw code and both link forms - a caller uses
    // exactly one of them, and minting three would needlessly churn the table.
    const String code = mintSigninCode();
    JsonDocument d;
    d["code"] = code;
    d["url"]  = String("http://") + host + "/?c=" + code;
    if (sta) d["mdnsUrl"] = String("http://") + mdnsName() + "/?c=" + code;
    d["ttlMs"] = (uint32_t)nimbus::SigninCodes::DEFAULT_TTL_MS;
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // ---- Server-rendered QR (CUM-51, N1 UI endpoint) -------------------------
  // Renders GET /api/qr?data=<text> as a crisp, high-contrast SVG using the same
  // byte-locked encoder the device screens use (nimbus::qr), so the pairing card
  // can show a QR without shipping a JS encoder or reaching any external service.
  // Token-gated. The text is capped by the encoder (v6-M, ~107 bytes); over-long
  // or empty input returns 400.
  s_server.on("/api/qr", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String data = r->hasParam("data") ? r->getParam("data")->value() : "";
    nimbus::qr::QrCode qr;
    if (data.length() == 0 || !nimbus::qr::encode(std::string(data.c_str()), qr)) {
      r->send(400, "text/plain", "qr: empty or too long");
      return;
    }
    const int quiet = 4, total = qr.size + 2 * quiet;
    String svg;
    svg.reserve(1024 + qr.size * qr.size * 6);
    svg += "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 ";
    svg += total; svg += " "; svg += total;
    svg += "\" shape-rendering=\"crispEdges\" role=\"img\" aria-label=\"QR code\">";
    svg += "<rect width=\"100%\" height=\"100%\" fill=\"#fff\"/>";
    svg += "<path fill=\"#000\" d=\"";
    for (int y = 0; y < qr.size; y++) {
      for (int x = 0; x < qr.size; x++) {
        if (qr.module(x, y)) {
          svg += "M"; svg += (x + quiet); svg += " "; svg += (y + quiet); svg += "h1v1h-1z";
        }
      }
    }
    svg += "\"/></svg>";
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "image/svg+xml", svg);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // ---- Global search: embedded docs pack (CUM-62, N1 UI endpoint) ----------
  // GET /api/docs/search?q=<query> returns the top matching doc sections from the
  // firmware-embedded docs pack (title + id + a query-centered snippet), so the
  // web app's global search can cover the device's own documentation. Reuses the
  // byte-locked nimbus::docs::search the Orchestrator model uses. Token-gated.
  static constexpr size_t kDocsSearchHits = 6;   // what the page shows (ui_js.h runSearch)
  s_server.on("/api/docs/search", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String q = r->hasParam("q") ? r->getParam("q")->value() : "";
    JsonDocument d;
    JsonArray arr = d["results"].to<JsonArray>();
    if (q.length() >= 2) {
      nimbus::docs::DocHit hits[kDocsSearchHits];
      size_t n = nimbus::docs::search(std::string(q.c_str()), hits, kDocsSearchHits);
      if (n == nimbus::docs::kUnread) { net::admission::sendBusy(r, /*html=*/false); return; }
      for (size_t i = 0; i < n; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["id"] = hits[i].section->id;
        o["title"] = hits[i].section->title;
        o["snippet"] = hits[i].snippet;
      }
    }
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // The onboarding page calls this only AFTER it has learned the STA IP and
  // constructed the token-bearing LAN URL. Main-loop code then gives the HTTP
  // response a few seconds to leave before dropping a TFT board's setup AP.
  // Without this handshake, GOT_IP could cut off /api/state mid-response and
  // strand the owner at a token gate on the new browser origin.
  s_server.on("/api/wifi/handoff", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!staConnected() || !staIp().length()) {
      r->send(409, "application/json", "{\"error\":\"wifi not connected\"}");
      return;
    }
    s_wifiHandoffReady = true;
    JsonDocument d;
    d["ok"] = true;
    d["ip"] = staIp();
    d["dropInMs"] = 4000;
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // Forget all BLE bonds (Connectivity "Forget paired devices"): every bonded central
  // must re-pair on its next connect. Token-gated; the BLE side is main-task-safe.
  s_server.on("/api/ble/forget", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    net::ble::forgetBonds();
    r->send(200, "application/json", "{\"ok\":true}");
  });

  // --- Local Loops (token-gated like every route) --------------------------
  // GET: the loop table (status; no secrets). POST: STAGE a mutation ({action:
  // create|approve|pause|resume|delete}) drained on tg_poll - loop records are
  // single-writer there, so the AsyncTCP task only ever stages.
  s_server.on("/api/loops", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    const bool queued = agent::loops::webMutationsWaiting();   // asked before the list is read (E2-FIX650)
#endif
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", agent::loops::loopsJson());
    res->addHeader("Cache-Control", "no-store");
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (queued) res->addHeader("X-Nimbus-Queued", "1");   // a list has no room for it: a change waits for the running turn
#endif
    r->send(res);
  });
  s_server.on("/api/loops", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    auto p = [&](const char* k) -> String {
      return r->hasParam(k, true) ? r->getParam(k, true)->value() : String();
    };
    const String action = p("action");
    if (action.length() == 0) { r->send(400, "application/json", "{\"error\":\"action required\"}"); return; }
    JsonDocument d;
    d["action"] = action.c_str();
    if (p("id").length()) d["id"] = p("id").c_str();
    if (action == "create") {
      d["name"]   = p("name").c_str();
      d["prompt"] = p("prompt").c_str();
      d["chatId"] = p("chatId").c_str();
      JsonDocument sd;   // schedule arrives as a JSON string param
      if (deserializeJson(sd, p("schedule")) == DeserializationError::Ok) d["schedule"] = sd;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2   // E2-SAY1: the page hears why, before the create is staged
      const std::string no = agent::loops::createRefusal(p("prompt"), sd.as<JsonObjectConst>());
      if (!no.empty()) {
        nimbus::net::admission::sendBody(r, 400, "application/json", (R"({"error":")" + no + "\"}").c_str());   // it holds no quote
        return;
      }
#endif
    }
    String out; serializeJson(d, out);
    agent::loops::stageWebMutation(out);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2   // E2-FIX5: staged, applied by tg_poll's next tick
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
#else
    r->send(200, "application/json", "{\"ok\":true}");
#endif
  });

  // --- Wake-ups (CUM-27; the Once-loop view, contract shared with lane N1) ---
  // GET: the wake-up list + arm state + approval mode. POST: STAGE an owner
  // control action (single-writer on tg_poll like /api/loops). The web surface is
  // token-gated, and the token holder is the device owner (admin) - the same
  // authority the wakeup.set tool checks via manageTenants - so arming/approving
  // here is already admin-gated. Actions:
  //   action=mode&value=ask|auto     - set "Wake-ups: ask me first"
  //   action=quiet_end&value=HH:MM   - set when quiet hours end (self-wakeups fire then)
  //   action=approve&id=<id>         - approve a pending wake-up (the single card)
  //   action=cancel&id=<id>          - cancel a wake-up
  s_server.on("/api/wakeups", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json",
                                                   agent::loops::wakeupsJson());
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  s_server.on("/api/wakeups", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    auto p = [&](const char* k) -> String {
      return r->hasParam(k, true) ? r->getParam(k, true)->value() : String();
    };
    const String action = p("action");
    JsonDocument d;
    if (action == "mode") {
      const String v = p("value");
      if (v != "ask" && v != "auto") {
        r->send(400, "application/json", "{\"error\":\"value must be ask or auto\"}");
        return;
      }
      d["action"] = "wakeup_mode";
      d["value"]  = v.c_str();
    } else if (action == "quiet_end") {
      const String v = p("value");
      int h = -1, m = -1;
      if (sscanf(v.c_str(), "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) {
        r->send(400, "application/json", "{\"error\":\"value must be HH:MM (00:00-23:59)\"}");
        return;
      }
      d["action"] = "quiet_end";
      d["value"]  = v.c_str();
    } else if (action == "approve" || action == "cancel") {
      if (p("id").length() == 0) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
      d["action"] = (action == "approve") ? "approve" : "delete";
      d["id"]     = p("id").c_str();
    } else {
      r->send(400, "application/json", "{\"error\":\"action must be mode, quiet_end, approve, or cancel\"}");
      return;
    }
    String out; serializeJson(d, out);
    agent::loops::stageWebMutation(out);
    r->send(200, "application/json", "{\"ok\":true}");
  });

  // Form-encoded apply. profile/mode AND p_<param>/clr_<param> overrides are all
  // staged here and applied in loopWeb() on the main task (the Config is never
  // written from this AsyncTCP task). Any mutation marks the config dirty so
  // loopWeb() fires onChanged() to persist after draining the staged edits.
  s_server.on("/api/config", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 checks both through the settings table
    // QW5: a timezone rule the C library cannot parse would be read as UTC while the
    // page said "Saved": refuse it with the sentence to show, before anything is stored.
    if (r->hasParam("devTz", true)) {
      String tz = r->getParam("devTz", true)->value();
      tz.trim();
      const std::string err = nimbus::orch::posixTzError(std::string(tz.c_str()));
      if (!err.empty()) {
        JsonDocument e; e["error"] = err; String out; serializeJson(e, out);
        nimbus::net::admission::sendBody(r, 400, "application/json", out);
        return;
      }
    }
    // RB-REC5: the day start is "HH:MM" (00:00 to 23:59) or blank (04:00); anything else is
    // refused with the sentence to show, before anything is stored.
    if (r->hasParam(nimbus::orch::day::kSettingKey, true)) {
      String ds = r->getParam(nimbus::orch::day::kSettingKey, true)->value();
      ds.trim();
      uint16_t m = 0;
      if (ds.length() && nimbus::orch::day::parseStart(ds.c_str(), m)) {
        JsonDocument e; e["error"] = nimbus::orch::day::kStartError; String out; serializeJson(e, out);
        nimbus::net::admission::sendBody(r, 400, "application/json", out);
        return;
      }
    }
#endif
    nimbus::sys::SaveScope save;   // CUM-479: every NVS write below answers through sendSaved
    bool touched = false;
    String battWarn;   // set when a battery param is clamped, surfaced as a toast

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // Lane E2-SET1: every field that is a row of the settings table, read by the table and stored by the one writer
    // the assistant uses too (src/agent/settings_apply.cpp); a value that does not read refuses the whole save.
    {
      String fieldErr;
      if (tableFields(r, touched, fieldErr) && fieldErr.length()) return sendFieldError(r, fieldErr);
    }
#endif
    // Profile + mode APPLY on the main task (loopWeb), but their NVS ints are written
    // HERE first, synchronously, so a pick that cannot be stored answers 507 instead of
    // a staged "ok" - and is then NOT staged: a mode switch that cannot persist would
    // reboot straight back into the old mode. The main task re-writes the same values
    // (a no-op write) when it persists the config.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: engine 2 stores these through the settings table
    if (r->hasParam("profile", true)) {
      int p = r->getParam("profile", true)->value().toInt();
      if (p >= 0 && p < nimbus::kProfileCount) {
        if (sys::saveProfile((ProfileId)p)) { s_pendProf = p; s_haveProf = true; }
        touched = true;
      }
    }
#endif
    if (r->hasParam("mode", true)) {
      int m = r->getParam("mode", true)->value().toInt();
      if (m == 0 || m == 1) {
        if (sys::saveMode(m == 1 ? sys::Mode::Orchestrator : sys::Mode::Notifier)) {
          s_pendMode = m; s_haveMode = true;
        }
        touched = true;
      }
    }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: the settings table
    // Device identity (P2): sanitize + persist directly (NVS is internally
    // mutexed - same pattern as the /api/orch store writes). Reboot-to-apply:
    // the AP SSID / mDNS / BLE name re-derive on the next boot. An empty value
    // clears the name so the next boot re-runs first-boot auto-numbering.
    if (r->hasParam("devName", true)) {
      sys::saveDeviceName(r->getParam("devName", true)->value());
      touched = true;
    }
    // Timezone (POSIX string, e.g. "GMT0BST,M3.5.0/1,M10.5.0/2"; blank = UTC).
    // NVS write here (internally mutexed, devName pattern) - but the APPLY is
    // staged to tg_poll: loop records are single-writer there, and setenv/tzset
    // must not race that task's civil-time math. Write-then-stage ordering
    // guarantees the drain reads the new value.
    if (r->hasParam("devTz", true)) {
      String tz = r->getParam("devTz", true)->value();
      tz.trim();   // checked above (posixTzError): a valid rule fits the 48-byte setting
      // Only apply on a REAL change: a no-op re-save (the field is pre-filled,
      // so a reflexive Save is one click) would otherwise rebase every
      // wall-clock loop and erase a due-but-not-yet-fired one (prism).
      // A write that did not land stages nothing (CUM-479): a tzapply over the
      // unchanged zone is exactly the no-op rebase this guard exists to avoid.
      if (tz != agent::store::deviceTz()) {
        if (agent::store::setDeviceTz(tz)) agent::loops::stageWebMutation("{\"action\":\"tzapply\"}");
        touched = true;
      }
    }
    // RB-REC5: the day start, checked above; the next turn reads it.
    if (r->hasParam(nimbus::orch::day::kSettingKey, true)) {
      String ds = r->getParam(nimbus::orch::day::kSettingKey, true)->value();
      ds.trim();
      (void)agent::store::setDayStarts(ds);   // SaveScope answers a write that did not land
      touched = true;
    }
    // "Sync now" - re-kick SNTP (rate-limited in the drain). No immediate ack
    // is possible (sync is async); the UI watches clock.synced on the poll.
    if (r->hasParam("clockSync", true)) {
      agent::loops::stageWebMutation("{\"action\":\"sntp\"}");
      touched = true;
    }
#endif
    // Battery/LED protection knobs (owner feature 2026-07-17). NVS-mutexed direct
    // writes, live-applied by the main loop within one tick (cap) / one telemetry
    // tick (sleep threshold). The overrides carry REAL risk - the UI explains it -
    // and are deliberately settable by both the human here and the AI (config
    // action, whose schema requires informing the owner).
    if (r->hasParam("sleepMv", true)) {
      agent::store::setSleepMv(uint16_t(r->getParam("sleepMv", true)->value().toInt()));
      touched = true;
    }
    if (r->hasParam("wakeMv", true)) {
      agent::store::setWakeMv(uint16_t(r->getParam("wakeMv", true)->value().toInt()));
      touched = true;
    }
    // Battery HARDWARE (divider resistors + pack capacity). Applied live on the
    // main task via g_battHwReconfig. ⚠ a divider change re-scales every mV, so the
    // BATTCAL anchor goes stale - the UI tells the owner to re-Calibrate.
    bool battHw = false;
    if (r->hasParam("battRtop", true)) {
      agent::store::setBattRtop(uint32_t(strtoul(r->getParam("battRtop", true)->value().c_str(), nullptr, 10)));
      battHw = true;
    }
    if (r->hasParam("battRbot", true)) {
      agent::store::setBattRbot(uint32_t(strtoul(r->getParam("battRbot", true)->value().c_str(), nullptr, 10)));
      battHw = true;
    }
    if (r->hasParam("battCapMah", true)) {
      agent::store::setBattCapMah(uint16_t(r->getParam("battCapMah", true)->value().toInt()));
      battHw = true;
    }
    if (r->hasParam("battChem", true)) {
      agent::store::setBattChem(r->getParam("battChem", true)->value());   // "liion"|"lifepo4"
      battHw = true;
    }
    if (r->hasParam("battCells", true)) {
      // Clamp the override to what the board physically supports: a 1S board told
      // it is 2S makes battCellsEff 2 and the ADC plausibility gate then rejects a
      // real 1S pack as an implausible 2S one (CUM-371). setBattCells re-clamps as
      // defense in depth (the AI config path shares it); we clamp here too so the
      // owner sees a toast when their choice could not be honored.
      const int reqCells = r->getParam("battCells", true)->value().toInt();
      const uint8_t okCells = nimbus::power::clampBattCellsOverride(reqCells, solide::board().batt.cells);
      agent::store::setBattCells(okCells);   // 1/2, 0=board
      if (reqCells > 0 && okCells != uint8_t(reqCells))
        battWarn = "Kept " + String(int(solide::board().batt.cells)) + "S (board limit)";
      battHw = true;
    }
    if (r->hasParam("battCurve", true)) {
      // Store only a valid custom curve (or "" to clear); a bad string never lands.
      String cv = r->getParam("battCurve", true)->value();
      nimbus::power::LiIonCurvePoint pts[nimbus::power::kMaxCurvePoints];
      if (cv.length() == 0 || nimbus::power::parseCurveCsv(cv.c_str(), pts, nimbus::power::kMaxCurvePoints) >= 2)
        agent::store::setBattCurve(cv);
      battHw = true;
    }
    if (battHw) { s_battHwPending = true; touched = true; }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: the settings table
    if (r->hasParam("sleepOvr", true)) {
      agent::store::setSleepOvr(r->getParam("sleepOvr", true)->value().toInt() != 0);
      touched = true;
    }
    if (r->hasParam("brightOvr", true)) {
      agent::store::setBrightOvr(r->getParam("brightOvr", true)->value().toInt() != 0);
      touched = true;
    }
    if (r->hasParam("scrFlip", true)) {
      // Display mounted 180 deg round (TFT only). setFlip re-arms MADCTL with no
      // reset, so it applies live; forceRepaint makes the next frame land even
      // when the composed pixels are unchanged. Persisted for the next boot too.
      const bool on = r->getParam("scrFlip", true)->value().toInt() != 0;
      // Applied live only once stored (CUM-479): a 507 leaves the screen as it was.
      if (agent::store::setTftFlip(on) && agent::store::screenModel() == "tft") {
        solide::display_tft::setFlip(nimbus::effectiveTftFlip(on));
        hw::tft::forceRepaint();
      }
      touched = true;
    }
    // Screen-rest delay in minutes (0 = never rests / always on). The remote setter
    // an owner needs when the touch panel is dead and they cannot reach the device
    // menu. Parsed signed then clamped 0..1440 (a negative must fold to 0, not wrap
    // to the ceiling), persisted here, and applied live on the main task via
    // s_saverPending so it takes effect without a restart - the same re-arm the
    // device menu does.
    if (r->hasParam("saverMin", true)) {
      const int mins = nimbus::clampSaverMinutes(
          r->getParam("saverMin", true)->value().toInt());
      agent::store::setSaverMin(uint16_t(mins));
      s_saverPending = true;
      touched = true;
    }
    // Low-battery light (default OFF). s_ringRefresh is REQUIRED: compose() only
    // re-runs on some other trigger otherwise, so the toggle would appear to do
    // nothing until an unrelated event repainted the ring.
    if (r->hasParam("lbRing", true)) {
      agent::store::setLowBattRing(r->getParam("lbRing", true)->value().toInt() != 0);
      s_ringRefresh = true;
      touched = true;
    }
    // Low battery switches the battery mode (default ON - shipped behaviour).
    // No s_ringRefresh needed: the power tick re-syncs and re-resolves the profile
    // level-triggered within 2 s, which repaints on its own.
    if (r->hasParam("lbSaver", true)) {
      agent::store::setLowBattSaver(r->getParam("lbSaver", true)->value().toInt() != 0);
      touched = true;
    }
#endif
    // Battery monitoring on/off. Applied at boot (the ADC is brought up in setup),
    // so a change takes effect after restart - the UI says so.
    if (r->hasParam("battMon", true)) {
      agent::store::setBattMon(r->getParam("battMon", true)->value().toInt() != 0);
      touched = true;
    }
    // OTA auto-install knob (device-level, both modes). Handled HERE on /api/config
    // (not applyOrchField) because the web Firmware panel POSTs it here and OTA is
    // not orchestrator-gated. Default OFF; the idle-window gate still applies.
    if (r->hasParam("autoUpd", true)) {
      agent::store::setOtaAutoUpdate(r->getParam("autoUpd", true)->value().toInt() != 0);
      touched = true;
    }
    // Confirm USB updates (CUM-391): require an on-device "Allow USB update" tap
    // before a USB-cable push is accepted. Device-level, both modes; default OFF.
    if (r->hasParam("usbCfm", true)) {
      agent::store::setUsbUpdateConfirm(r->getParam("usbCfm", true)->value().toInt() != 0);
      touched = true;
    }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2   // E2-SET1: the settings table
    // Every remaining param is a p_<n>/clr_<n> override field.
    const size_t np = r->params();
    for (size_t i = 0; i < np; i++) {
      const AsyncWebParameter* prm = r->getParam(i);
      if (!prm->isPost()) continue;
      if (applyParam(prm->name(), prm->value())) touched = true;
    }

#endif
    if (touched) s_dirty = true;
    if (battWarn.length()) {
      String body = "{\"ok\":true,\"warn\":\"";
      body += battWarn;
      body += "\"}";
      sendSaved(r, save, body);
    } else {
      sendSaved(r, save);
    }
  });

  // ---- orchestrator control surface (ROUND 3 Part A) ----
  s_server.on("/api/orch", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    String s; buildOrchState(s);
    net::admission::sendJson(r, std::move(s));  // never the basic response (web_admission.h)
  });
  // GET /api/models[?provider=<slug>][&all=1] - the capability catalog (CUM-26).
  s_server.on("/api/models", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String only = r->hasParam("provider") ? r->getParam("provider")->value() : String();
    const bool all = r->hasParam("all") && r->getParam("all")->value() == "1";
    String s; buildModelsCatalog(s, only, all);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  // POST /api/models/refresh {provider} - R5: the model dropdown asks for a fresh
  // list. It joins the one refresh queue (at most one per provider per hour, run
  // between turns on the verify task) and answers at once with what happened and
  // the cached list's fetchedAt: queued / pending (the UI polls GET /api/models
  // until fetchedAt moves) or recent (the cached list stands). 400 for an unknown
  // provider, 409 for one with no key.
  s_server.on("/api/models/refresh", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String p = r->hasParam("provider", true) ? r->getParam("provider", true)->value() : String();
    if (!nimbus::orch::isProviderSlug(p.c_str())) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"unknown provider\"}");
      return;
    }
    const nimbus::orch::RefreshAsk a = agent::model_refresh::request(p.c_str(), "web");
    if (a == nimbus::orch::RefreshAsk::NoKey) {
      r->send(409, "application/json", "{\"ok\":false,\"error\":\"no key\"}");
      return;
    }
    char body[160];
    snprintf(body, sizeof(body), "{\"ok\":true,\"provider\":\"%s\",\"refresh\":\"%s\",\"fetchedAt\":%lu}",
             p.c_str(), nimbus::orch::refreshAskToken(a),
             (unsigned long)agent::model_refresh::fetchedAt(p.c_str()));
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", body);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  // GET /api/fallbacks - the active fallback rule set (CUM-41).
  s_server.on("/api/fallbacks", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String s; buildFallbacks(s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  // POST /api/fallbacks {rules=<v1 JSON>} - replace the local rule set (admin edit).
  s_server.on("/api/fallbacks", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String body = r->hasParam("rules", true) ? r->getParam("rules", true)->value() : String();
    nimbus::orch::FallbackRuleSet rs;
    if (!body.length() || nimbus::orch::parseFallbackRules(std::string(body.c_str()), rs) == 0) {
      r->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid or empty rule set\"}");
      return;
    }
    nimbus::sys::SaveScope save;
    (void)agent::store::setFallbackRulesJson(body);   // verdicts: the scope answers 507
    (void)agent::store::setFallbackSyncTs(0);   // a local edit is authoritative until the next cloud sync
    sendSaved(r, save);
  });
  // Daily per-provider usage buckets for the Usage-pane graphs (owner: spend over
  // time + estimated price). Raw counts only - the $ math happens client-side from
  // the editable rates, so the stored data stays honest. The payload can reach tens
  // of KB at the bucket cap, so it is built in PSRAM and STREAMED chunked (review
  // HIGH: an internal String + AsyncBasicResponse copy would spike internal heap by
  // 2x payload - the near-OOM class v2.5.1 eliminated). The shared_ptr rides the
  // filler closure, so the buffer frees when the response is destroyed on EVERY
  // path (complete or client-aborted), never leaking.
  // Last-turn introspection (owner ask 2026-07-16): the exact system prompt, the
  // exact per-turn input block, and the raw model output of the most recent turn,
  // as ONE plain-text page - open it in a browser tab / curl it to see the raw
  // conversation the model actually received. Contains memories + the directive,
  // so it is token-gated like every other data surface. PSRAM + chunked (the blob
  // can be tens of KB - same rule as the usage history below).
  s_server.on("/api/lastturn", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    return nimbus::net::e2web::lastTurn(r);   // engine 2: the request rendered again from the stored turn
#endif
    size_t len = 0;
    char* raw = agent::orchestrator::lastTurnDebugPs(len);
    if (!raw) { r->send(404, "text/plain", "no turn has run yet"); return; }
    std::shared_ptr<char> body(raw, free);
    AsyncWebServerResponse* res = r->beginChunkedResponse(
        "text/plain; charset=utf-8",
        [body, len](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
          if (index >= len) return 0;
          size_t take = len - index;
          if (take > maxLen) take = maxLen;
          memcpy(buf, body.get() + index, take);
          return take;
        });
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("X-Content-Type-Options", "nosniff");   // untrusted model/tool text, match /api/mem/blob
    r->send(res);
  });
  // Glass Box P3: one PAST turn's full anatomy (/api/lastturn is a single RAM
  // slot the next turn overwrites). The path is built server-side from a
  // validated turn id - never from client text. The 404 body names WHY, so the
  // chat can be honest instead of showing a blank panel.
  s_server.on("/api/trace", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    return nimbus::net::e2web::trace(r);   // engine 2: the turn log of the stored turn
#endif
    agent::memory::WebLock card;   // the trace file is on the card: tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    if (!r->hasParam("turn")) { r->send(400, "text/plain", "turn required"); return; }
    const String turn = r->getParam("turn")->value();
    size_t len = 0;
    char* raw = agent::memory::readTraceFilePs(turn, len);
    if (!raw) {
      if (!agent::store::orchTrace())
        r->send(404, "text/plain",
                "off: activity recording is off, so this turn wasn't captured");
      else if (!agent::memory::traceActive())
        r->send(404, "text/plain",
                "nosd: no SD card, so turn details can't be stored");
      else
        r->send(404, "text/plain",
                "evicted: this turn's details were removed to save space");
      return;
    }
    std::shared_ptr<char> body(raw, free);
    AsyncWebServerResponse* res = r->beginChunkedResponse(
        "text/plain; charset=utf-8",
        [body, len](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
          if (index >= len) return 0;
          size_t take = len - index;
          if (take > maxLen) take = maxLen;
          memcpy(buf, body.get() + index, take);
          return take;
        });
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("X-Content-Type-Options", "nosniff");   // untrusted model/tool text, match /api/mem/blob
    r->send(res);
  });
  s_server.on("/api/usage/history", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    size_t len = 0;
    char* raw = agent::store::usageHistoryJsonPs(len);
    sendPsJson(r, raw, len);
  });
  // Per-model spend and prices (2026-10): the Usage pane's By model list and the
  // Prices table read the server-resolved prices here (a day's cost: the history above).
  s_server.on("/api/usage/models", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    size_t len = 0;
    char* raw = agent::store::usageModelsJsonPs(len);
    sendPsJson(r, raw, len);
  });

  s_server.on("/api/orch", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    // The owner directive is user text entering the system prompt: enforce the
    // byte cap HERE with an honest error, rather than silently truncating what
    // the owner typed (the store setter clamps too, as defense-in-depth).
    if (r->hasParam("sysPrompt", true) &&
        r->getParam("sysPrompt", true)->value().length() >
            (unsigned)nimbus::orch::kMemDirectiveMax) {
      r->send(400, "application/json",
              "{\"error\":\"These instructions are too long. Keep them under 1500 characters.\"}");
      return;
    }
    // CUM-514: a key or token is sent raw inside a request header or path, so one
    // with a CR/LF (it would add header lines), another control byte, a space inside
    // it or an impossible length is refused here, before anything is stored.
    for (size_t i = 0; i < r->params(); i++) {
      const AsyncWebParameter* prm = r->getParam(i);
      const nimbus::orch::KeyShape* ks =
          prm->isPost() ? nimbus::orch::keyShapeFor(prm->name().c_str()) : nullptr;
      if (!ks) continue;
      const String& v = prm->value();
      const std::string posted(v.c_str(), v.length());
      std::string err = nimbus::orch::keyShapeError(*ks, posted);
      // QW5: a key whose published prefix names another provider (an Anthropic key in
      // the Cumulo slot) is refused with where it goes, never stored and then blamed.
      if (err.empty()) err = nimbus::orch::misplacedKeyError(prm->name().c_str(), posted);
      if (!err.empty()) {
        JsonDocument e; e["error"] = err; String out; serializeJson(e, out);
        nimbus::net::admission::sendBody(r, 400, "application/json", out);
        return;
      }
    }
    // CUM-479: the scope covers every NVS write any field below makes, including the
    // ones nested inside a setter (verify reset, telegram offset, the usage ledger).
    nimbus::sys::SaveScope save;
    bool touched = false, cfgDirty = false, embedKeys = false;
    String fieldErr;   // CUM-530: a refused value (model pick) names what is allowed
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-SET1: the settings-table rows, read first, then stored. A row that does not read refuses the whole save before
    // anything is stored (touched is set only by a write), the other fields of the request included.
    if (tableFields(r, touched, fieldErr) && fieldErr.length() && !touched) return sendFieldError(r, fieldErr);
#endif
    const size_t np = r->params();
    for (size_t i = 0; i < np; i++) {
      const AsyncWebParameter* prm = r->getParam(i);
      if (!prm->isPost()) continue;
      if (applyOrchField(prm->name(), prm->value(), cfgDirty, fieldErr)) touched = true;
      embedKeys = embedKeys || isEmbedKeyField(prm->name());
    }
    // Ruling 746: a key may pin who answers (store.cpp keyWrite); what the same request picks itself counts, wherever it stood in it.
    if (r->hasParam("orchHost", true)) applyOrchField("orchHost", r->getParam("orchHost", true)->value(), cfgDirty, fieldErr);
    // QW5: memory embeds with whichever keyed provider can (embed_pick.h); a saved or
    // cleared OpenAI, Mistral or Cumulo key re-decides it now, so the Memory page and
    // the wizard show the truth right after the save.
    if (embedKeys) agent::memory::noteProviderKeysChanged();
    // A directive edit is consumed by the orchestrator at its next turn-task
    // drain; a token or allowlist change applies live (applyToken, reloadAllowlist).
    if (cfgDirty) agent::orchestrator::noteConfigChanged();
    // A refused model pick answers 400 with the allowed values - unless storage
    // is full, whose 507 (sendSaved) is the more urgent truth.
    if (fieldErr.length() && !save.failed()) {
      JsonDocument e;
      e["error"] = fieldErr;
      String body;
      serializeJson(e, body);
      nimbus::net::admission::sendBody(r, 400, "application/json", body);
      return;
    }
    if (!touched) {
      r->send(400, "application/json", "{\"error\":\"no known field\"}");
      return;
    }
    sendSaved(r, save);
  });

  // Stage a live ring preview: profile=<0..kProfileCount-1>. Applied + reverted
  // on the main task (main.cpp startPreview()); never touches Config, but it
  // CHANGES device behavior (drives the ring) - token-gated like every mutation.
  s_server.on("/api/preview", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!r->hasParam("profile", true)) {
      r->send(400, "application/json", "{\"error\":\"profile required\"}");
      return;
    }
    int p = r->getParam("profile", true)->value().toInt();
    if (p < 0 || p >= nimbus::kProfileCount) {
      r->send(400, "application/json", "{\"error\":\"bad profile\"}");
      return;
    }
    // Optional status to demo (0..5 = solide::ring::Status); absent/-1 => the
    // default two-arc showcase. Lets the ring simulator's status picker drive the
    // on-device demo, not just the theme.
    int st = r->hasParam("status", true)
                 ? r->getParam("status", true)->value().toInt() : -1;
    s_pendPreview = p;
    s_pendPreviewStatus = st;
    s_havePreview = true;
    r->send(200, "application/json", "{\"ok\":true}");
  });

  // ---- MCP OAuth 2.1 sign-in (CUM-256) -------------------------------------
  // CUM-718: registered BEFORE the /api/connectors handlers below, which would
  // otherwise answer every /api/connectors/oauth/* request (the server matches a
  // route as "equal, or a prefix plus '/'" in registration order; test_web_routes).
  // Arm an OAuth acquisition flow for a device-dialed MCP connector. Token-gated.
  // The redirect base is the exact address the owner reached the device by, so
  // the dynamically-registered redirect_uri matches on the callback. The main-loop
  // pump advances the flow; the client polls /api/connectors/oauth/status.
  s_server.on("/api/connectors/oauth/start", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String name = r->hasParam("name", true) ? r->getParam("name", true)->value() : "";
    String redirectBase = String("http://") + r->host();
    String err = agent::connectors::mcp::oauth::begin(name, redirectBase);
    if (err.length()) {
      JsonDocument e; e["error"] = err; String out; serializeJson(e, out);
      nimbus::net::admission::sendBody(r, 400, "application/json", out);
      return;
    }
    r->send(200, "application/json", "{\"ok\":true}");
  });
  s_server.on("/api/connectors/oauth/status", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    AsyncWebServerResponse* res =
        nimbus::net::admission::bodyResponse(r, 200, "application/json", agent::connectors::mcp::oauth::statusJson());
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  s_server.on("/api/connectors/oauth/cancel", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::connectors::mcp::oauth::cancel();
    r->send(200, "application/json", "{\"ok\":true}");
  });
  // The Connectors pane's Refresh and a card's Check Now: a discovery sweep of what the Mistral
  // key reaches (lane E2-C1; no full Verify). Registered before /api/connectors (CUM-718).
  s_server.on("/api/connectors/check", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (!agent::discovery::requestSweep()) {
      r->send(409, "application/json",
              "{\"error\":\"no_key\",\"message\":\"Add your Mistral key first.\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
#else   // engine 1: the CUM-537 check alone, unchanged
    if (!agent::store::hasMistralKey()) {
      r->send(409, "application/json",
              "{\"error\":\"no_key\",\"message\":\"Add your Mistral key first.\"}");
      return;
    }
    agent::provider_verify::queueWorkspaceProbeIfStale(0);   // only when something is unconfirmed
    nimbus::net::admission::sendBody(r, 200, "application/json",
            agent::provider_verify::workspaceProbePending() ? "{\"ok\":true,\"queued\":true}"
                                                            : "{\"ok\":true,\"queued\":false}");
#endif
  });

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-C2 (rulings 152 item 2, 153 item 1): the owner's switch for Mistral connector answers going to a model
  // of another provider (on=1|0), and the Check of one found account (connector, cred). Owner only; both are
  // applied by the next discovery pass (the pump), never on this task. Registered before /api/connectors.
  s_server.on("/api/connectors/share", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!agent::store::hasMistralKey()) {
      r->send(409, "application/json", "{\"error\":\"no_key\",\"message\":\"Add your Mistral key first.\"}");
      return;
    }
    const bool on = r->hasParam("on", true) && r->getParam("on", true)->value() == "1";
    agent::discovery::setShareOtherHeads(on);
    nimbus::net::admission::sendBody(r, 200, "application/json", on ? "{\"ok\":true,\"share\":true}" : "{\"ok\":true,\"share\":false}");
  });
  s_server.on("/api/connectors/account", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const String conn = r->hasParam("connector", true) ? r->getParam("connector", true)->value() : String();
    const String cred = r->hasParam("cred", true) ? r->getParam("cred", true)->value() : String();
    if (!agent::discovery::requestCheck(std::string(conn.c_str()), std::string(cred.c_str()))) {
      r->send(404, "application/json", "{\"error\":\"no_account\",\"message\":\"That account is not in the list. Refresh and try again.\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
  });
#endif

  // ---- connectors (Phase C) - OWNER-ONLY registry of per-provider external
  // tools (MCP servers / OpenAI first-party connectors / Mistral built-ins).
  // GET returns a SANITIZED view (secrets never echoed - tok/oauth become
  // has-flags); POST replaces the whole blob (form param `blob`, token-gated).
  // The model cannot touch this: `connector` is a protected config key.
  s_server.on("/api/connectors", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    JsonDocument in;
    JsonDocument out;
    // CUM-537: a workspace probe queued by a save (or boot) is still running, so an
    // unchecked Studio connector reads "checking", and the page re-polls until done.
    bool wsChecking = agent::provider_verify::workspaceProbePending();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    wsChecking = wsChecking || agent::discovery::waiting();   // lane E2-FBK1: asked for, not begun yet
#endif
    out["wsChecking"] = wsChecking;
    // configured[]: the owner's blob, SANITIZED (secrets -> has-flags).
    JsonArray arr = out["configured"].to<JsonArray>();
    if (!deserializeJson(in, agent::store::connectorsJson())) {
      for (JsonObjectConst c : in.as<JsonArrayConst>()) {
        JsonObject o = arr.add<JsonObject>();
        const nimbus::orch::ConnectorInfo ci = nimbus::orch::connectorCard(c, o);
        // Derived credential state (same rule the model catalog + wire attach use), so
        // the badge shows a Mistral Studio connector as "connect it in Mistral" until
        // the owner has authenticated it there. -1 n/a, 1 ok, 0 sign-in failed, 2 missing.
        o["auth"]      = agent::connectors::connectorAuthState(ci);
        o["ws"]        = agent::connectors::studioCardState(ci, wsChecking);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
        o["byHand"]    = true;   // lane E2-C1: typed by the owner, beside the discovered list
#else
        o.remove("dev"); o.remove("appr");   // the earlier engine's page is not told of them, as before
#endif
      }
    }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // Lane E2-C1: what the Mistral key was found to reach (the registry; no secret, no tag).
    // Not behind a heap threshold: one small string from the published copy. Engine 2 only:
    // without it the page hides the section.
    out["discovered"]["mistral"] = serialized(agent::discovery::json());   // copied into the doc
    out["says"] = agent::applog::says();   // lane E2-ASK1: what each approved server says of its tools
#endif
    // known[]: the Tier-1 + built-ins catalog (descriptions/links) so the UI can
    // offer not-yet-configured connectors and join metadata onto configured ones.
    JsonDocument known;
    if (!deserializeJson(known, agent::connectors::knownCatalog())) out["known"] = known;
    // Provider state so the client can badge availability (own-turn vs sub-agent).
    JsonObject keyed = out["keyed"].to<JsonObject>();
    keyed["openai"]    = agent::store::hasOpenaiKey();
    keyed["anthropic"] = agent::store::hasAnthropicKey();
    keyed["mistral"]   = agent::store::hasMistralKey();
    const String host = agent::store::resolvedOrchHost();   // who answers now, as on a Virtual Nimbus (rig.h hostBadge)
    out["host"] = host;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    out["headNow"] = host;   // lane E2-C2: the head a turn runs on now (the switch's line)
#endif
    // Lane CONN: a head model that refuses Mistral's built-in connectors
    // (mistral-large-4-0) can never run them on its own turns, so the page must
    // badge every Mistral connector "via sessions", never "live on your turns".
    out["hostRefuses"] =
        host == "mistral" &&
        nimbus::orch::modelRefusesBuiltinConnectors(
            std::string(agent::store::orchModel("mistral").c_str()));
    // 22 Oct honesty: why the last automatic workspace check missed, when the next
    // slow re-check runs, and how many tools ride a Mistral request.
    agent::connectors::webStatusInto(out.as<JsonObject>());
    String s; serializeJson(out, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  s_server.on("/api/connectors", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    nimbus::sys::SaveScope save;   // CUM-479: a connector that did not store answers 507
    // Three modes, all token-gated:
    //   blob=<array>    whole-blob replace (for a script; the page's raw box sends `patch` since ruling 747)
    //   del=<name>      remove one connector by name (nth=<n>, from 0: of several with that name)
    //   patch=<object>  upsert by name, one or a list of them - secrets (tok/oauth) are
    //                   PRESERVED from the stored entry when the patch omits them,
    //                   so a card edit never has to round-trip a secret.
    auto param = [&](const char* n) -> String {
      return r->hasParam(n, true) ? r->getParam(n, true)->value() : String();
    };
    // CUM-255: reject a misconfigured entry at SAVE time with a clear message
    // (the attach guard already keeps a bad entry off the provider heads, so this
    // is UX, not the safety boundary). Validates the FINAL serialized set.
    auto configError = [](const String& serialized) -> std::string {
      std::vector<nimbus::orch::ConnectorInfo> cs;
      nimbus::orch::parseConnectorsJson(serialized.c_str(), cs, nimbus::orch::kEveryConnector);
      return nimbus::orch::connectorSetError(cs);
    };
    // CUM-514: a connector token rides "Authorization: Bearer <tok>" raw, so a
    // token posted in this request with a control byte or a space is refused.
    auto tokError = [](JsonObjectConst c) -> std::string {
      return nimbus::orch::connectorTokenError(c["name"] | "", std::string(c["tok"] | ""));
    };
    auto send400 = [r](const std::string& msg) {
      JsonDocument e; e["error"] = msg; String out; serializeJson(e, out);
      nimbus::net::admission::sendBody(r, 400, "application/json", out);
    };
    String blob = param("blob");
    if (blob.length()) {
      JsonDocument d;
      if (blob.length() > 3500 || deserializeJson(d, blob) || !d.is<JsonArray>()) {
        r->send(400, "application/json", "{\"error\":\"blob must be a JSON array (<=3500B)\"}");
        return;
      }
      for (JsonObjectConst c : d.as<JsonArrayConst>()) {
        const std::string te = tokError(c);
        if (!te.empty()) { send400(te); return; }
      }
      std::string cfgErr = configError(blob);
      if (!cfgErr.empty()) {
        JsonDocument e; e["error"] = cfgErr; String out; serializeJson(e, out);
        nimbus::net::admission::sendBody(r, 400, "application/json", out);
        return;
      }
      // connectors pin at conversation creation: reset it only once the set stored
      if (agent::store::setConnectorsJson(blob)) {
        agent::store::setOrchConvId("");
        // CUM-537: a stored set with an enabled Studio connector the workspace
        // answer does not list yet queues the workspace probe a Mistral verify
        // runs, so a connector connected in Mistral reads usable with no re-verify.
        agent::provider_verify::queueWorkspaceProbeIfStale(0);
      }
      sendSaved(r, save);
      return;
    }

    // Load the current blob (default to []), then del/upsert into it.
    JsonDocument cur;
    if (deserializeJson(cur, agent::store::connectorsJson()) || !cur.is<JsonArray>())
      cur.to<JsonArray>();
    JsonArray arr = cur.as<JsonArray>();

    String del = param("del");
    if (del.length()) {
      nimbus::orch::removeConnector(arr, del.c_str(), param("nth").toInt());
    } else {
      JsonDocument pd;
      std::string bad;
      if (!nimbus::orch::connectorPatches(param("patch").c_str(), pd, bad)) { send400(bad); return; }
      for (JsonObjectConst one : pd.as<JsonArrayConst>()) {
        const std::string te = tokError(one);
        if (!te.empty()) { send400(te); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
        nimbus::orch::patchConnector(arr, one);   // another address drops the approval, the token and the sign-in (v6.6.0)
#else
        JsonObject dst = nimbus::orch::connectorForPatch(arr, one);   // its secrets stay, or append
        if (dst.isNull()) dst = arr.add<JsonObject>();
        // Copy patch fields; tok/oauth only overwrite when explicitly provided.
        for (JsonPairConst kv : one) {
          if ((!strcmp(kv.key().c_str(), "tok") || !strcmp(kv.key().c_str(), "oauth")) &&
              (kv.value().isNull() || (kv.value().is<const char*>() && !kv.value().as<const char*>()[0])))
            continue;                          // blank secret -> keep the stored one
          dst[kv.key()] = kv.value();
        }
#endif
      }
    }

    String outBlob; serializeJson(cur, outBlob);
    if (!del.length()) {   // a removal only shrinks the set: never refuse it
      std::string cfgErr = configError(outBlob);
      if (!cfgErr.empty()) {
        JsonDocument e; e["error"] = cfgErr; String out; serializeJson(e, out);
        nimbus::net::admission::sendBody(r, 400, "application/json", out);
        return;
      }
    }
    if (outBlob.length() > 3500) {
      r->send(400, "application/json", "{\"error\":\"connector set too large (<=3500B)\"}");
      return;
    }
    // Mistral pins connectors at conversation creation, so a changed connector set
    // is otherwise ignored until the conversation resets. Drop the stored convId so
    // the next turn starts a fresh conversation with the new set - only once the set
    // actually stored (a 507 leaves the old set, and its conversation, in force).
    if (agent::store::setConnectorsJson(outBlob)) {
      agent::store::setOrchConvId("");
      agent::provider_verify::queueWorkspaceProbeIfStale(0);   // CUM-537 (see the blob path)
    }
    sendSaved(r, save);
  });

  // The device's own short redirect: the owner's verify URL / web QR points here, and
  // it 302s the owner's browser on to the provider's consent page. NOT token-gated
  // (the owner opens it fresh on a phone), so it instead requires the per-flow launch
  // key `k` the device minted at the authenticated flow start and revealed only to the
  // owner (CUM-274). A keyless / wrong-key caller - any unauthenticated LAN peer - gets
  // sent to the home page and never sees the state-bearing authorize URL.
  s_server.on("/oauth/go", HTTP_GET, [](AsyncWebServerRequest* r) {
    String key = r->hasParam("k") ? r->getParam("k")->value() : "";
    String url = agent::connectors::mcp::oauth::authorizeUrl(key);
    if (url.length() == 0) { r->redirect("/"); return; }
    r->redirect(url);
  });
  // The provider redirects the browser back here with ?code=&state=. NOT token-
  // gated (it carries no device token). The state is validated against the active
  // flow before the code is used. Shows a plain next-step page.
  s_server.on("/oauth/cb", HTTP_GET, [](AsyncWebServerRequest* r) {
    String code = r->hasParam("code") ? r->getParam("code")->value() : "";
    String state = r->hasParam("state") ? r->getParam("state")->value() : "";
    String providerErr = r->hasParam("error") ? r->getParam("error")->value() : "";
    String body;
    if (providerErr.length()) {
      body = "<h2>Sign-in was declined</h2><p>You can close this tab and try again from the device.</p>";
    } else {
      String err;
      if (agent::connectors::mcp::oauth::callback(state, code, err))
        body = "<h2>Almost done</h2><p>The device is finishing sign-in. You can close this tab and return to it.</p>";
      else
        body = "<h2>Could not complete sign-in</h2><p>" + err + "</p>";
    }
    AsyncWebServerResponse* res = r->beginResponse(
        200, "text/html",
        "<!doctype html><meta name=viewport content=\"width=device-width,initial-scale=1\">"
        "<body style=\"font-family:system-ui;max-width:32rem;margin:3rem auto;padding:0 1rem\">" +
            body + "</body>");
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  s_server.on("/api/verify", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String p = r->hasParam("provider", true) ? r->getParam("provider", true)->value() : "";
    // cumulo + zai were missing here, so the web UI's Verify button 400'd for them
    // and a provider stuck low-memory-"deferred" had no manual way back (CUM-451).
    // They are already in kRetryProv and provider_verify handles them, so accept them.
    if (p != "openai" && p != "anthropic" && p != "mistral" && p != "cumulo" &&
        p != "zai" && p != "telegram" && p != "tavily" && p != "custom") {   // custom: E2-R8a
      r->send(400, "application/json", "{\"error\":\"unknown provider\"}");
      return;
    }
    if (!agent::provider_verify::request(p)) {
      // QW5: say WHY, so the page can show the real cause instead of spinning. A turn
      // in flight queues the check to run after it (provider_verify startTask); low
      // memory records the deferral and retries on its own; otherwise another check
      // is running and the page retries in a moment.
      nimbus::net::admission::sendBody(r, 409, "application/json",
              String("{\"error\":\"verify busy, retry\",\"why\":\"") + verifyBusyWhy(p) + "\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true}");
  });

  // Finish first-run onboarding. Token-gated. Refuses unless BOTH hard gates are
  // met - WiFi joined AND >=1 verified LLM provider - so the wizard can't be
  // dismissed before the device is actually usable. Everything else the wizard
  // walks through (mode, Telegram, voice, device name) is skippable and needs no
  // gate here. Sets the plain-NVS 'onboarded' flag; buildState() then reports
  // needsOnboarding:false and the overlay never shows again.
  s_server.on("/api/onboard/complete", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!staConnected()) {
      r->send(409, "application/json", "{\"error\":\"wifi not connected\"}");
      return;
    }
    // Any provider in the catalog counts - the original three-name list predated
    // zai/cumulo and silently blocked the RECOMMENDED Cumulo Nimbus path from ever
    // finishing onboarding (W0-a finding, 2026-08-30). CUM-246: enumerate the canonical
    // registry (anySlotWhere) so no future slot can be left out of this gate.
    bool anyVerified = nimbus::orch::anySlotWhere(
        [](const char* p) { return agent::store::verifyResult(p) == 1; });
    if (!anyVerified) {
      r->send(409, "application/json", "{\"error\":\"no verified provider\"}");
      return;
    }
    // CUM-479: a finish that cannot be stored answers 507, so the wizard stays open
    // (it would otherwise reappear on the next boot after telling the owner "done").
    nimbus::sys::SaveScope save;
    agent::store::setOnboarded(true);
    // Tell the wizard whether a restart is still needed: the chosen panel type
    // (stored) vs the driver actually bound at boot. Deciding it here (not from a
    // possibly-stale client /api/state snapshot) is robust to the TFT Wi-Fi
    // handoff, which reloads the wizard and would otherwise lose the choice.
    int boot = agent::store::bootScreenIsTft();
    bool restart = boot >= 0 && (agent::store::screenIsTft() != (boot == 1));
    sendSaved(r, save,
              String("{\"ok\":true,\"restart\":") + (restart ? "true" : "false") + "}");
  });

  // Restart to apply the wizard's display choice (scrModel binds its display +
  // input drivers ONCE at boot, so a changed panel type needs a restart - the
  // wizard offers it right after /api/onboard/complete). Token-gated and
  // non-destructive: nothing is erased, saved settings are untouched.
  s_server.on("/api/onboard/restart", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    r->send(202, "application/json", "{\"ok\":true,\"rebooting\":true}");
    s_onbRestartPending = true;
  });

  // Rotate the web/MCP auth token (owner-triggered from the UI). Authenticated with the
  // CURRENT token; returns the NEW one so the calling browser keeps its session. Every
  // OTHER browser is logged out and must re-scan the Config QR (Connectivity).
  s_server.on("/api/token/regen", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    // CUM-479: a rotation that cannot be stored answers 507 and hands back NO token,
    // so the calling browser keeps the one the device still accepts (handing it the
    // unsaved new token would sign this browser out).
    nimbus::sys::SaveScope save;
    String t = agent::store::regenWebAuthToken();
    sendSaved(r, save, String("{\"ok\":true,\"token\":\"") + t + "\"}");
  });

  // Web chat: POST a message -> runs one orchestrator turn on the poll task; GET polls
  // for the reply. Orchestrator-mode only (Notifier has no turn engine). Token-gated.
  // W18: the URL-download queue - list + owner approve/deny (the web counterpart
  // of Telegram /fetch). Token-gated; mutations are mutex-safe from this task.
  s_server.on("/api/fetchq", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    nimbus::net::admission::sendBody(r, 200, "application/json", String(agent::files::fetchQueueJson().c_str()));
  });
  s_server.on("/api/fetchq", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    uint32_t id = r->hasParam("id", true)
                      ? (uint32_t)r->getParam("id", true)->value().toInt() : 0;
    String op = r->hasParam("op", true) ? r->getParam("op", true)->value() : "";
    bool ok = false;
    if (op == "approve") ok = agent::files::fetchApprove(id);
    else if (op == "deny") ok = agent::files::fetchDeny(id);
    r->send(ok ? 200 : 400, "application/json",
            ok ? "{\"ok\":true}" : "{\"error\":\"no pending request with that id\"}");
  });

  s_server.on("/api/chat", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const int mode = s_wc.currentMode ? s_wc.currentMode() : (int)solide::memory::getInt("mode", 0);
    if (mode != 1) {
      r->send(409, "application/json",
              "{\"error\":\"Chat needs Orchestrator mode, where the assistant runs. The device is in Notifier mode, "
              "which only shows alerts. Choose Orchestrator at the top of the page (the device restarts).\"}");
      return;
    }
    String text = r->hasParam("text", true) ? r->getParam("text", true)->value() : "";
    text.trim();
    String files;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (r->hasParam("att", true)) files = r->getParam("att", true)->value();
    if (nimbus::orch::chatAttachments(files.c_str()).empty()) files = "";   // lane E2-IN1: what Attach stored first
#endif
    if (text.length() == 0 && files.length() == 0) { r->send(400, "application/json", "{\"error\":\"empty message\"}"); return; }
    if (text.length() > nimbus::orch::kWebChatTextMax) {   // refused whole, never cut; the page keeps the words
      nimbus::net::admission::sendBody(r, 413, "application/json",
              String((std::string("{\"error\":\"") + nimbus::orch::webChatTooLong(text.length()) + "\"}").c_str()));
      return;
    }
    // Lane DEF: at the monthly spend ceiling no turn can run; say so at once instead of
    // a message that waits for a reply that never comes (the chat's one notice already
    // explains it; this is the send's answer, not a chat message). Lane BUD: the spending
    // commands, /model and /help never call a model, so they still go through (the pause
    // notice ends with the /budget command that lifts it, and /usage says what is paused).
    if (nimbus::orch::spendFrozen() && !nimbus::orch::runsWhilePaused(std::string(text.c_str()))) {
      // Any other message cancels a waiting /budget change, even one the pause answers here.
      agent::budget::noteMessage("web", nimbus::orch::parseCommand(std::string(text.c_str())));
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      // Lane E2-SPD1: the rule that stops paid calls now, by the gate's own decision.
      if (nimbus::orch::spendStop() == nimbus::orch::SpendStop::Day) {
        r->send(409, "application/json", "{\"error\":\"" NIMBUS_DAY_STOP_LINE "\",\"code\":\"spend_ceiling\"}");
        return;
      }
#endif
      r->send(409, "application/json",
              "{\"error\":\"Not answered: this month's spending limit is reached. Raise it under Spending.\","
              "\"code\":\"spend_ceiling\"}");
      return;
    }
    if (!s_wc.chatSend) {
      r->send(501, "application/json", "{\"error\":\"Chat can't start on this device right now. Restart the device, then try again. (ref W01)\"}");
      return;
    }
    const String turn = s_wc.chatSend(text, files);
    if (!turn.length()) {   // ruling 202: why, from the device's own state (busy, starting up, not running)
      nimbus::net::admission::sendBody(r, 503, "application/json",
              String(agent::chatRefusedJson(s_wc.chatRefusal ? s_wc.chatRefusal() : agent::ChatRefusal::Busy).c_str()));
      return;
    }
    // CUM-482: the client polls GET /api/chat?turn=<turn> for THIS message's reply.
    nimbus::net::admission::sendBody(r, 200, "application/json", String(agent::chatPostJson(turn.c_str()).c_str()));
  });
  // GET /api/chat?turn=<id>: THAT turn's reply (idempotent); ?watch=1: activity
  // only; no id: the LEGACY single slot. The whole decision is the portable
  // agent::chatGetJson (host-tested in test_harness_webchat); this only adapts
  // the request and the main.cpp hooks.
  s_server.on("/api/chat", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::ChatGetRequest rq;
    rq.hasTurn = r->hasParam("turn");
    if (rq.hasTurn) rq.turn = r->getParam("turn")->value().c_str();
    rq.watch = r->hasParam("watch");
    agent::ChatGetDeps deps;
    deps.view = s_wc.chatTurn;
    if (s_wc.chatPoll) deps.legacyPoll = [] { return std::string(s_wc.chatPoll().c_str()); };
    deps.legacyPending = s_wc.chatPending;
    deps.activity = s_wc.chatActivity;
    nimbus::net::admission::sendBody(r, 200, "application/json", String(agent::chatGetJson(rq, deps).c_str()));
  });

  // Factory reset: wipe ALL config (Wi-Fi, keys, allowlist, BLE bonds, memory config,
  // token) and reboot to first-boot. Token-gated AND requires an explicit confirm phrase
  // so a stray/replayed POST can't brick the device. The actual erase is deferred to the
  // main loop via the hook (NVS erase on the AsyncTCP task is unsafe).
  s_server.on("/api/factory-reset", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String confirm = r->hasParam("confirm", true) ? r->getParam("confirm", true)->value() : "";
    if (!nimbus::orch::confirmOk(nimbus::orch::kConfirmFactoryReset, confirm.c_str())) {
      r->send(400, "application/json", "{\"error\":\"confirm phrase required\"}");
      return;
    }
    if (!s_wc.factoryReset) { r->send(501, "application/json", "{\"error\":\"unsupported\"}"); return; }
    // CUM-15: optional combined SD erase in the same flow. Identity is always kept.
    const bool eraseSd = r->hasParam("eraseSd", true) && r->getParam("eraseSd", true)->value() == "1";
    // Honest pre-check (2026-09-29 review): the deferred erase REFUSES when a
    // card with memories is unreachable, but this handler replies before the
    // deferred work runs and the browser then paints its terminal "everything
    // has been erased" page on ok:true. Refuse HERE instead, before promising
    // anything. The deferred refusal stays as the backstop for a card pulled
    // between this check and the drain.
    if (eraseSd && agent::memory::factoryEraseWouldRefuse()) {
      r->send(409, "application/json",
              "{\"error\":\"storage not available - reseat the SD card and try again\"}");
      return;
    }
    r->send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
    s_wc.factoryReset(eraseSd);   // sets the deferred flag; main loop erases NVS + reboots
  });

  // SD reset: erase the durable data store (/mem - vector memories, conversation
  // history, saved files, media blobs) but KEEP config (Wi-Fi, keys, token). Same
  // confirm-phrase + deferred-to-main-loop pattern as factory reset (the recursive
  // SD delete + reboot must not run on the AsyncTCP task).
  s_server.on("/api/sdreset", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String confirm = r->hasParam("confirm", true) ? r->getParam("confirm", true)->value() : "";
    if (!nimbus::orch::confirmOk(nimbus::orch::kConfirmEraseStorage, confirm.c_str())) {
      r->send(400, "application/json", "{\"error\":\"confirm phrase required\"}");
      return;
    }
    if (!s_wc.sdReset) { r->send(501, "application/json", "{\"error\":\"unsupported\"}"); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-Z17 (B2): the erase runs later on the main loop and refuses while the card that holds the store is not
    // answering; say so now, never "rebooting" for an erase that will not run.
    if (agent::memory::eraseWouldRefuse()) {
      r->send(409, "application/json",
              "{\"error\":\"The memory card is not answering, so Erase Storage cannot run and nothing was erased. "
              "Reseat or replace the card, restart, then try again.\"}");
      return;
    }
#endif
    r->send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
    s_wc.sdReset();
  });

  // Full-card format (CUM-15): its OWN typed confirm ("FORMAT CARD"), separate from
  // Erase Storage, because it wipes the WHOLE card, not just /mem. Deferred to the
  // main loop. When the board-support driver has no low-level format primitive yet,
  // the hook is null and the route says so honestly (a contract to the driver lane).
  s_server.on("/api/sdformat", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String confirm = r->hasParam("confirm", true) ? r->getParam("confirm", true)->value() : "";
    if (!nimbus::orch::confirmOk(nimbus::orch::kConfirmFormatCard, confirm.c_str())) {
      r->send(400, "application/json", "{\"error\":\"confirm phrase required\"}");
      return;
    }
    if (!s_wc.sdFormat) {
      r->send(501, "application/json",
              "{\"error\":\"full-card format needs a firmware update\"}");
      return;
    }
    // E2-F1: a card that cannot be formatted is refused here, before anything is queued (no card answers; a card
    // answers but does not open; the card's gate is closed), with the reason, so the answer below is true for every
    // request that is queued: the main loop's runCardFormatNow refuses the same way if the card changed meanwhile.
    nimbus::sys::CardNow card;
    card.mounted = solide::storage::available();
    card.gateAdmits = nimbus::card::usable();
    card.answered = nimbus::card::snapshot().answeredSinceRescan();
    const nimbus::sys::CardFormatEnd refusal = nimbus::sys::cardFormatRefusal(card);
    if (refusal != nimbus::sys::CardFormatEnd::None) {
      nimbus::sys::noteCardFormatRefusal(refusal);   // the page's note and the durable log's line, as the toast says
      JsonDocument e;
      e["error"] = nimbus::sys::cardFormatScreenLine(refusal);
      e["refused"] = nimbus::sys::cardFormatSlug(refusal);
      String body;
      serializeJson(e, body);
      nimbus::net::admission::sendBody(r, 409, "application/json", body);
      return;
    }
    r->send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
    s_wc.sdFormat();
  });

  // Power off (CUM-224): clean shutdown + ESP32-S3 deep sleep. Token-gated. The
  // actual sleep is deferred to the main loop (the AsyncTCP task cannot sleep the
  // chip inline - mode rule). The reply says the device is going to sleep and
  // whether a screen touch can wake it, so the web shows the honest interstitial
  // ("tap the screen to wake" vs "reconnect power") instead of a bare offline error.
  s_server.on("/api/poweroff", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (!s_wc.powerOff) { r->send(501, "application/json", "{\"error\":\"unsupported\"}"); return; }
    const bool tapWakes = s_wc.canWakeOnTouch ? s_wc.canWakeOnTouch() : false;
    nimbus::net::admission::sendBody(r, 200, "application/json",
            tapWakes ? "{\"ok\":true,\"sleeping\":true,\"tapWakes\":true}"
                     : "{\"ok\":true,\"sleeping\":true,\"tapWakes\":false}");
    s_wc.powerOff();   // sets the deferred flag; main loop runs the shutdown + sleep
  });

  // POST /api/restart (CUM-270): a plain, non-destructive restart from the web app
  // - the Home quick action and the "Takes effect after restart" hints (battery
  // monitor and siblings). Token-gated exactly like /api/poweroff. The restart is
  // DEFERRED to loopWeb() on the main task; calling ESP.restart() inline on this
  // AsyncTCP task is unsafe (the concurrency/mode rule). The 202 reaches the
  // browser first, so the web app shows its "reconnects in about a minute"
  // interstitial and polls /api/state until the device answers. Nothing is erased.
  s_server.on("/api/restart", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    r->send(202, "application/json", "{\"ok\":true,\"restarting\":true}");
    s_restartPending = true;
  });

  // TTS voice catalog for the picker: OpenAI static; Mistral live from its
  // /v1/audio/voices (fetched + cached on a background task, never blocks here).
  s_server.on("/api/voices", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    String prov = r->hasParam("provider") ? r->getParam("provider")->value() : String("mistral");
    AsyncWebServerResponse* res =
      nimbus::net::admission::bodyResponse(r, 200, "application/json", agent::ttsvoices::voicesJson(prov));
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // ---- Telegram access management (P8): chips + first-message approval + public
  // mode. Reads are open (no secrets); mutations are token-gated. Applied LIVE by
  // the poll task (reloadAllowlist) - no reboot for allowlist/public changes.
  // Effective owner check (web-task side; mirrors telegram::isOwner from NVS). An
  // owner is an allow-listed id that is in `owners` - or, if `owners` is empty, the
  // FIRST allow-list entry (so an un-configured device keeps a single working owner).
  static auto tgIsOwner = [](const String& id, const String& allow, const String& owners) -> bool {
    bool inAllow = false; String firstId; int idx = 0, s = 0;
    while (s < (int)allow.length()) {
      int e = allow.indexOf(',', s); if (e < 0) e = allow.length();
      String t = allow.substring(s, e); t.trim();
      if (t.length()) { if (idx == 0) firstId = t; if (t == id) inAllow = true; idx++; }
      s = e + 1;
    }
    if (!inAllow) return false;
    String ow = owners; ow.trim();
    if (ow.length() == 0) return firstId == id;
    s = 0;
    while (s < (int)ow.length()) {
      int e = ow.indexOf(',', s); if (e < 0) e = ow.length();
      String t = ow.substring(s, e); t.trim();
      if (t == id) return true;
      s = e + 1;
    }
    return false;
  };
  s_server.on("/api/telegram", HTTP_GET, [](AsyncWebServerRequest* r) {
    // Token-gated GET (unlike open status GETs): the pending list carries inbound
    // message PREVIEWS from third parties - owner-only management data (prism).
    if (authBlocked(r)) return;
    // Current allowlist as chips {id,name} + pending approvals + public flag. A name is stored text: escaped (peopleJson).
    String al = agent::store::telegramAllowlist();
    String names = agent::store::telegramNames();   // "id:name,..."
    String owners = agent::store::telegramOwners();
    String out = "{\"public\":";
    out += agent::store::telegramPublic() ? "true" : "false";
    out += ",\"hasToken\":";
    out += agent::store::telegramToken().length() ? "true" : "false";
    out += ",\"allow\":";
    out += nimbus::net::peopleJson(std::string(al.c_str()), std::string(names.c_str()), [&](const std::string& id) {
             return tgIsOwner(String(id.c_str()), al, owners);
           }).c_str();
    out += ",\"pending\":" + agent::telegram::pendingJson();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    out += ",\"ownerFix\":\"" + String(agent::orchestrator::ownerToFix().c_str()) + "\"";   // the page's offer
    out += ",\"ownerNow\":\"" + agent::orchestrator::firstAllowedChat() + "\"";   // who gets the owner's messages today
#endif
    out += "}";
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", out);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  s_server.on("/api/telegram/add", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    String nm = r->hasParam("name", true) ? r->getParam("name", true)->value() : "";
    id.trim();
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
    nimbus::sys::SaveScope save;
    std::string words;
    const bool ok = agent::telegram::approvePending(id, nm, words);   // approve == add (idempotent) + reload
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    sendPeople(r, save, ok, words);
#else
    (void)ok;
    sendSaved(r, save);
#endif
  });
  s_server.on("/api/telegram/remove", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    id.trim();
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    return changePeople(r, nimbus::orch::people::Act::Remove, id);   // E2-SML2
#endif
    nimbus::sys::SaveScope save;
    // Rebuild the allowlist without `id`.
    String al = agent::store::telegramAllowlist(), out;
    int s = 0;
    while (s < (int)al.length()) {
      int e = al.indexOf(',', s); if (e < 0) e = al.length();
      String t = al.substring(s, e); t.trim();
      if (t.length() && t != id) out += (out.length() ? "," : "") + t;
      s = e + 1;
    }
    // Keep owners ⊆ allowlist: prune `id` from tgOwners too, so a removed-then-
    // re-added chat comes back as a plain member (not a silently-resurrected owner).
    // Only rewrite when an EXPLICIT owners list exists - an empty list is the
    // first-entry default and must stay empty. Owners FIRST, then the allowlist, and
    // the role row only once both landed: on a full NVS a removal that stops halfway
    // leaves the chat a plain member (507), never an owner that is not allow-listed.
    bool landed = true;
    String ow = agent::store::telegramOwners(); ow.trim();
    if (ow.length()) {
      String ownOut; int os = 0;
      while (os < (int)ow.length()) {
        int e = ow.indexOf(',', os); if (e < 0) e = ow.length();
        String t = ow.substring(os, e); t.trim();
        if (t.length() && t != id) ownOut += (ownOut.length() ? "," : "") + t;
        os = e + 1;
      }
      if (ownOut != ow) landed = agent::store::setTelegramOwners(ownOut);
    }
    landed = landed && agent::store::setTelegramAllowlist(out);
    agent::telegram::reloadAllowlist();
    if (!landed) { sendSaved(r, save); return; }   // 507: the role row stays
    // Drop the RBAC row too. Safe in THIS order only: they are already off the
    // allowlist, so roleOfChat's "allow-listed => User" fallback cannot re-grant
    // access to a chat with no row. Leaving the row would slowly fill a bounded
    // table with people who can no longer talk to the device.
    // If the row cannot go (they are the last admin), say so - silently leaving
    // an Admin row behind means re-adding that chat later silently restores
    // admin rights nobody granted. Falling back to an explicit `unknown` row
    // keeps them denied either way.
    std::string terr;
    if (!agent::orchestrator::tenantRemove(std::string(id.c_str()), terr)) {
      std::string rerr;
      agent::orchestrator::tenantSetRole(std::string(id.c_str()),
                                         nimbus::orch::Role::Unknown, rerr);
      JsonDocument e;
      e["ok"] = true;
      e["note"] = terr.empty() ? "access revoked" : terr;
      String o; serializeJson(e, o);
      sendSaved(r, save, o);
      return;
    }
    sendSaved(r, save);
  });
  s_server.on("/api/telegram/rename", HTTP_POST, [](AsyncWebServerRequest* r) {
    // Rename an allowlisted chat's display name (owner ask: label who sent what in
    // the unified chat). Display-only sidecar - no allowlist/reload side effects.
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    String nm = r->hasParam("name", true) ? r->getParam("name", true)->value() : "";
    id.trim();
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
    // Only an allow-listed chat has a name to keep: a rename of any other id would let
    // the sidecar grow without bound (the way a bench device was once filled).
    if (!onFreshAllowlist(id)) { r->send(400, "application/json", "{\"error\":\"not allow-listed\"}"); return; }
    nm = nimbus::store::telegramDisplayName(std::string(nm.c_str())).c_str();   // as approvePending
    nimbus::sys::SaveScope save;
    (void)agent::store::replaceTelegramName(id, nm);   // the scope answers 507
    sendSaved(r, save);
  });
  // Set an allow-listed chat's ROLE: owner (may change settings / install OTA) vs
  // member (conversational turns only). Rebuilds the owners list from the current
  // effective set (materializing the "first entry" default so promoting a 2nd owner
  // never silently demotes the 1st). Refuses to leave zero owners.
  // v3.7.0 RBAC: roles + per-tenant quotas. Writes go to the SAME TenantStore the
  // conversational tenant.* tools use (staged onto tg_poll, the single writer),
  // so the web and the assistant can never disagree about who may do what.
  s_server.on("/api/tenant", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    JsonDocument d;
    JsonArray arr = d["tenants"].to<JsonArray>();
    size_t admins = 0;
    for (const auto& t : agent::orchestrator::tenantSnapshot(&admins)) {
      const auto q = nimbus::orch::effectiveQuota(t.role, t.quota);
      JsonObject o = arr.add<JsonObject>();
      o["id"]      = t.chatId;
      o["role"]    = nimbus::orch::roleName(t.role);
      o["vectors"] = q.maxVectors;
      o["bytes"]   = q.maxBytes;
      o["ttl"]     = q.maxTtlHours;
      o["pins"]    = q.maxPins;
    }
    d["admins"] = (unsigned)admins;
    String out; serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out);
  });
  s_server.on("/api/tenant", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    auto pv = [&](const char* k) {
      return r->hasParam(k, true) ? r->getParam(k, true)->value() : String();
    };
    String id = pv("id"); id.trim();
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
    const std::string sid(id.c_str());
    std::string err;
    // Remove the row entirely, freeing a slot (the table is bounded, so a device
    // that only ever revokes would fill with ghosts). What the person stored is
    // left alone - see tenantRemove.
    //
    // ⚠ Removing a row is NOT the same as revoking. roleOfChat falls back to
    // "allow-listed ⇒ User" for a chat with no row, so deleting the row of
    // someone still on the Telegram allowlist would silently RESTORE their
    // access. Revoke = an explicit `unknown` row; remove = only once they are
    // off the allowlist too.
    nimbus::sys::SaveScope save;
    if (pv("remove") == "1") {
      if (onFreshAllowlist(id)) {
        r->send(409, "application/json",
                "{\"error\":\"still on the Telegram allowlist - remove them there first, "
                "or set their role to unknown to revoke access\"}");
        return;
      }
      if (!agent::orchestrator::tenantRemove(sid, err)) {
        JsonDocument e; e["error"] = err; String o; serializeJson(e, o);
        r->send(err == "no such tenant" ? 404 : 409, "application/json", o); return;
      }
      sendSaved(r, save);
      return;
    }
    String roleS = pv("role"), done = "{\"ok\":true}";
    if (roleS.length()) {
      nimbus::orch::Role role;
      if (!nimbus::orch::roleFromName(std::string(roleS.c_str()), role)) {
        r->send(400, "application/json", "{\"error\":\"bad role\"}"); return;
      }
      // No pre-seeding: setRole upserts, so without this an admin (or a stolen
      // token) could plant role=admin on an id that has never been approved, and
      // the normal approval flow would later hand it admin rights nobody granted.
      // Revoking (unknown) is always allowed - it only ever removes access.
      if (role != nimbus::orch::Role::Unknown && !onFreshAllowlist(id)) {
        r->send(409, "application/json",
                "{\"error\":\"that chat isn't allow-listed yet - approve them first\"}");
        return;
      }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      // E2-SML2: the owner's chat keeps the admin role, or the ownership moves with it.
      const bool ok = agent::orchestrator::changePeople(nimbus::orch::people::Act::SetRole, sid, role, err);
      if (!ok || save.failed()) return sendPeople(r, save, ok, err);
      if (err.length()) { JsonDocument e; e["ok"] = true; e["note"] = err; done = ""; serializeJson(e, done); }
#else
      if (!agent::orchestrator::tenantSetRole(sid, role, err)) {
        JsonDocument e; e["error"] = err; String o; serializeJson(e, o);
        nimbus::net::admission::sendBody(r, 409, "application/json", o); return;   // e.g. the last admin
      }
#endif
    }
    if (pv("vectors").length() || pv("bytes").length() ||
        pv("ttl").length() || pv("pins").length()) {
      nimbus::orch::Quota q;
      agent::orchestrator::tenantQuotaOf(sid, q);   // start from what is set today
      // toInt() is SIGNED: "ttl=-1" would store 0xFFFFFFFF, and clampTtl reads
      // that back as -1 == "never expires" - the most restrictive input becoming
      // the most permissive setting. Refuse rather than wrap.
      auto num = [&](const char* k, long& out) -> bool {
        const String v = pv(k);
        if (!v.length()) return false;
        const long n = v.toInt();
        if (n < 0 || n > 2147483647L) { out = -1; return true; }
        out = n; return true;
      };
      long n = 0;
      bool bad = false;
      if (num("vectors", n)) { if (n < 0) bad = true; else q.maxVectors  = (uint32_t)n; }
      if (num("bytes", n))   { if (n < 0) bad = true; else q.maxBytes    = (uint32_t)n; }
      if (num("ttl", n))     { if (n < 0) bad = true; else q.maxTtlHours = (uint32_t)n; }
      if (num("pins", n))    { if (n < 0 || n > 65535) bad = true; else q.maxPins = (uint16_t)n; }
      if (bad) {
        r->send(400, "application/json",
                "{\"error\":\"limits must be 0 or more (0 restores the default for their role)\"}");
        return;
      }
      if (!agent::orchestrator::tenantSetQuota(sid, q, err)) {
        JsonDocument e; e["error"] = err; String o; serializeJson(e, o);
        nimbus::net::admission::sendBody(r, 404, "application/json", o); return;
      }
    }
    sendSaved(r, save, done);
  });

  s_server.on("/api/telegram/role", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    bool owner = r->hasParam("owner", true) && r->getParam("owner", true)->value() == "1";
    id.trim();
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
    String al = agent::store::telegramAllowlist();
    if (owner && !onFreshAllowlist(id)) { r->send(400, "application/json", "{\"error\":\"not allow-listed\"}"); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-SML2: the owner is an admin, and a chat that is not the owner's any more is a member.
    return changePeople(r, owner ? nimbus::orch::people::Act::SetOwner : nimbus::orch::people::Act::SetRole, id);
#endif
    String owners = agent::store::telegramOwners(); owners.trim();
    // Materialize the current effective owner set into a comma list `cur`.
    String cur;
    if (owners.length() == 0) { int e = al.indexOf(','); String f = (e < 0) ? al : al.substring(0, e); f.trim(); cur = f; }
    else cur = owners;
    // Rebuild without id, then add if owner.
    String out; int s2 = 0;
    while (s2 < (int)cur.length()) {
      int e = cur.indexOf(',', s2); if (e < 0) e = cur.length();
      String t = cur.substring(s2, e); t.trim();
      if (t.length() && t != id) out += (out.length() ? "," : "") + t;
      s2 = e + 1;
    }
    if (owner) out += (out.length() ? "," : "") + id;
    if (out.length() == 0) { r->send(409, "application/json", "{\"error\":\"at least one owner required\"}"); return; }
    nimbus::sys::SaveScope save;
    (void)agent::store::setTelegramOwners(out);   // the scope answers 507
    agent::telegram::reloadAllowlist();   // re-reads owners on the poll task
    sendSaved(r, save);
  });
  s_server.on("/api/telegram/approve", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    String nm = r->hasParam("name", true) ? r->getParam("name", true)->value() : "";
    if (!id.length()) { r->send(400, "application/json", "{\"error\":\"id required\"}"); return; }
    nimbus::sys::SaveScope save;
    std::string words;
    const bool ok = agent::telegram::approvePending(id, nm, words);   // the scope answers 507
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    sendPeople(r, save, ok, words);
#else
    (void)ok;
    sendSaved(r, save);
#endif
  });
  s_server.on("/api/telegram/deny", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String id = r->hasParam("id", true) ? r->getParam("id", true)->value() : "";
    agent::telegram::denyPending(id);
    r->send(200, "application/json", "{\"ok\":true}");
  });
  s_server.on("/api/telegram/public", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    bool on = r->hasParam("on", true) && (r->getParam("on", true)->value().toInt() != 0);
    nimbus::sys::SaveScope save;
    (void)agent::store::setTelegramPublic(on);   // turning it off is an erase: always lands
    agent::telegram::reloadAllowlist();
    sendSaved(r, save, String("{\"public\":") + (on ? "true" : "false") + "}");
  });

  // Device health (P5): the Home-tab panel. Passive snapshot; the caller (this
  // net layer) supplies the BLE/WiFi/battery bits the aggregator can't see.
  s_server.on("/api/health", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    agent::memory::WebLock card;   // the report reads the memory store: the card, tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    agent::health::Env env;
    env.wifiKnown = true;
    env.wifiUp = staConnected();
    env.wifiRssi = env.wifiUp ? rssi() : 0;
    const int mode = s_wc.currentMode ? s_wc.currentMode() : (int)solide::memory::getInt("mode", 0);
    if (mode == 0) {   // BLE only runs in Notifier mode
      env.bleAvail = true;
      env.bleOn = net::ble::enabled();
      env.bleConnected = net::ble::connected();
    }
    power::Sample b = s_wc.power ? s_wc.power->sample() : power::Sample{};
    env.battValid = b.valid; env.battPct = b.percent; env.battExt = b.onExternalPower;
    // Honest hardware faults the HAL begin-result cannot see: an open battery sense
    // divider (monitoring on but readings persistently invalid) and a dead resistive
    // touch controller (stuck-high signature) - both debounced on the main task.
    if (s_wc.batterySenseMissing) env.battSenseMissing = s_wc.batterySenseMissing();
    if (s_wc.touchResistiveDegraded) env.touchDegraded = s_wc.touchResistiveDegraded();
    if (s_wc.panelControllerDead) env.panelNotResponding = s_wc.panelControllerDead();
    if (s_wc.panelLivenessKnown) env.panelLivenessKnown = s_wc.panelLivenessKnown();
    AsyncWebServerResponse* res =
      nimbus::net::admission::bodyResponse(r, 200, "application/json", agent::health::reportJson(env).c_str());
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // LED theme palettes, served from the SINGLE source of truth (nimbus::theme,
  // P4) so the page never duplicates the RGB values. [{name,colors:[[r,g,b],...]}]
  s_server.on("/api/themes", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    JsonDocument d;
    // {themes:[{name,colors}], roles:[{status,role,alert,anim,desc}]} - the roles
    // block comes straight from nimbus::statusStyle so the web legend can NEVER
    // drift from the device's status->style table (it used to be a hand-copied
    // JS array). role -1 = the theme's alert hue (error).
    JsonArray arr = d["themes"].to<JsonArray>();
    {
      struct Row { const char* label; solide::ring::Status st; const char* desc; };
      static const Row rows[] = {
        {"Running",     solide::ring::Status::Running,          "model / tool working"},
        {"Needs input", solide::ring::Status::WaitingInput,     "waiting on YOU"},
        {"Approval",    solide::ring::Status::AwaitingApproval, "decision / permission gate"},
        {"Done",        solide::ring::Status::Done,             "finished, settling"},
        {"Error",       solide::ring::Status::Error,            "errored (theme alert hue - red family is RESERVED for this)"},
      };
      auto animName = [](solide::ring::Anim a) -> const char* {
        switch (a) {
          case solide::ring::Anim::Comet:   return "comet";
          case solide::ring::Anim::Breathe: return "breathe";
          case solide::ring::Anim::Blink:   return "blink";
          case solide::ring::Anim::Fade:    return "fade";
          case solide::ring::Anim::Off:     return "off";
          default:                          return "solid";
        }
      };
      JsonArray roles = d["roles"].to<JsonArray>();
      for (const Row& row : rows) {
        const nimbus::StatusStyle ss = nimbus::statusStyle(row.st);
        JsonObject o = roles.add<JsonObject>();
        o["status"] = row.label;
        o["role"]   = ss.alert ? -1 : ss.roleIdx;
        o["anim"]   = animName(ss.anim);
        o["desc"]   = row.desc;
      }
    }
    std::string list = nimbus::themeList();
    size_t start = 0;
    while (start <= list.size()) {
      size_t comma = list.find(',', start);
      std::string name = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
      if (!name.empty()) {
        JsonObject o = arr.add<JsonObject>();
        o["name"] = name;
        JsonArray cs = o["colors"].to<JsonArray>();
        nimbus::ThemeColor pal[nimbus::kThemeMaxColors];
        int n = nimbus::themePalette(name, pal, nimbus::kThemeMaxColors);
        for (int i = 0; i < n; i++) {
          JsonArray c = cs.add<JsonArray>();
          c.add(pal[i].r); c.add(pal[i].g); c.add(pal[i].b);
        }
      }
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "max-age=3600");   // palettes are build-constant
    r->send(res);
  });

  // ---- Audio diagnostics (Device tab: mic VU meter + speaker + acoustic loopback).
  // All POST (so the auth token rides automatically) + token-gated: they actuate the
  // mic/speaker, so a LAN peer shouldn't be able to sample the room or blare the amp.
  // Each records/plays SYNCHRONOUSLY on the AsyncTCP task - bounded to a few hundred
  // ms, which only delays other web requests (no WDT, no crash); fine for a diagnostic
  // the owner starts/stops by hand. Buffers are static: the async server runs handlers
  // one at a time, so there is no re-entrancy, and this keeps them off the small task
  // stack and out of the scarce internal heap.
  s_server.on("/api/audio/mic", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (nimbus::fault::active(nimbus::fault::MIC)) {            // resilience: simulated dead mic
      r->send(200, "application/json", "{\"ok\":false,\"faulted\":true,\"rms\":0,\"peak\":0,\"samples\":0}");
      return;
    }
    // PSRAM per use (a 3.8 KB static internal buffer forever, for a meter, is
    // exactly the class of allocation that starved TLS - see the beep note).
    int16_t* buf = (int16_t*)heap_caps_malloc(1920 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!buf) { r->send(200, "application/json", "{\"ok\":false}"); return; }
    size_t n = solide::audio::recordToBuffer(buf, 1920, 120, nullptr);
    double sq = 0; int peak = 0;
    for (size_t i = 0; i < n; i++) { int v = buf[i]; sq += (double)v * v; int a = v < 0 ? -v : v; if (a > peak) peak = a; }
    int rms = n ? (int)sqrt(sq / (double)n) : 0;
    free(buf);
    agent::health::recordMicSample(n > 0, millis());   // feed the health verdict
    JsonDocument d;
    d["ok"] = n > 0; d["rms"] = rms; d["peak"] = peak; d["samples"] = (uint32_t)n;
    String s; serializeJson(d, s);
    nimbus::net::admission::sendBody(r, 200, "application/json", s);
  });
  s_server.on("/api/audio/beep", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (nimbus::fault::active(nimbus::fault::SPEAKER)) {        // resilience: simulated dead amp
      r->send(200, "application/json", "{\"ok\":false,\"faulted\":true}");
      return;
    }
    // PSRAM, allocated per use: a static internal buffer here cost 9.6 KB of
    // the ~25 KB resting internal heap FOREVER for a diagnostics beep (measured
    // live 2026-07-11 - it starved TLS handshakes). playPcm copies into DMA
    // buffers, so a PSRAM source is fine.
    int16_t* tone = (int16_t*)heap_caps_malloc(4800 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!tone) { r->send(200, "application/json", "{\"ok\":false}"); return; }
    for (int i = 0; i < 4800; i++)
      tone[i] = (int16_t)(18000.0 * sinf(2.0 * M_PI * 880.0 * i / 16000.0));
    bool ok = solide::audio::playPcm(tone, 4800, 16000);   // 300 ms @ 16 kHz, 880 Hz
    free(tone);
    agent::health::recordBeep(ok, millis());               // feed the health verdict
    JsonDocument d; d["ok"] = ok;
    String s; serializeJson(d, s);
    nimbus::net::admission::sendBody(r, 200, "application/json", s);
  });

  // SFX test-play: queue a sound clip by event slug on the sfx task
  // (non-blocking, unlike the diagnostic beep). Bypasses the level gate - a
  // test affordance; the speaker fault + voice mute still apply.
  s_server.on("/api/audio/sfx", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String slug;
    if (const AsyncWebParameter* p = r->getParam("slug", true)) slug = p->value();
    String lowMemory;
    const bool ok = ::sfx::play(slug.c_str(), &lowMemory);
    if (ok && lowMemory.length()) {   // told now, not queued to fail silently
      JsonDocument d;
      d["ok"] = false;
      d["error"] = lowMemory;
      String s;
      serializeJson(d, s);
      nimbus::net::admission::sendBody(r, 503, "application/json", s);
      return;
    }
    r->send(ok ? 200 : 400, "application/json",
            ok ? "{\"ok\":true}" : "{\"error\":\"unknown slug\"}");
  });
  // ---- self-test / health check ---------------------------------------------
  // GET = the silent set (safe, unauthenticated read like /api/state).
  // A SCREENSHOT of the colour panel: the exact bytes currently on the glass
  // (the dirty-gate snapshot, not a re-render), so it cannot disagree with what
  // the owner sees. Renders with `python3 tools/tftpreview.py render`.
  //
  // This exists because every other check of this UI is indirect - host goldens
  // prove the RASTERISER agrees with itself, and RENDER? only names the screen.
  // Neither can catch a panel showing the wrong thing.
  s_server.on("/api/screenshot", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (!webAuthOk(r)) { r->send(401, "text/plain", "Unauthorized. Scan the Config QR to sign in."); return; }
    const uint8_t* fb = nimbus::hw::tft::lastFrame();
    if (!fb) {
      r->send(404, "text/plain",
              "No colour frame yet. Nothing has been drawn.");
      return;
    }
    const size_t len = nimbus::hw::tft::lastFrameBytes();
    AsyncWebServerResponse* res = r->beginChunkedResponse(
        "application/octet-stream",
        [fb, len](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
          if (index >= len) return 0;
          size_t take = len - index;
          if (take > maxLen) take = maxLen;
          memcpy(buf, fb + index, take);
          return take;
        });
    {
      char hdr[32];
      snprintf(hdr, sizeof hdr, "rgb565-be %dx%d",
               int(solide::display_tft::kW), int(solide::display_tft::kH));
      res->addHeader("X-Nimbus-Frame", hdr);
    }
    r->send(res);
  });

  s_server.on("/api/selftest", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    auto items = nimbus::hw::runNow(false);
    AsyncWebServerResponse* res =
        nimbus::net::admission::bodyResponse(r, 200, "application/json", nimbus::hw::selfTestJson(items));
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  // POST full = also the AUDIBLE tests (token-gated + silent/owner gated).
  s_server.on("/api/ota/check", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const char* why = "";
    const bool ok = otaupd::requestCheck(&why);
    // The check runs OFF this AsyncTCP task (requestCheck spawns the self-deleting
    // checkTask, or on a loaded device hands the check to the Telegram poll task;
    // the manifest fetch + verify never block here), so the accept is immediate
    // and cannot outlive the tunnel/origin budget - the browser sees this
    // 202, never a raw upstream 5xx while the device quietly finishes the check
    // (CUM-441). The verdict is not in this body; the client polls /api/state for
    // the settled otaResult. "state":"checking" makes the accept self-describing.
    // A 409 is a LOCAL refusal, never a network fault: return the real reason and
    // an honest one-line message the UI can show as-is (CUM-197).
    String body = ok ? String("{\"ok\":true,\"state\":\"checking\"}")
                     : String("{\"ok\":false,\"err\":\"") + why + "\",\"msg\":\"" +
                       // The page has room for the whole cable way (the 48-character line is the screen's).
                       (strcmp(why, "unsupported") ? nimbus::ota::checkRefusalCopy(why)
                                                   : nimbus::ota::installRefusalCopy(why, /*chat=*/false, false)) +
                       "\"}";
    r->send(ok ? 202 : 409, "application/json", body);
  });
  s_server.on("/api/ota/apply", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const bool dry   = r->hasParam("dry", true)   && r->getParam("dry", true)->value() == "1";
    const bool force = r->hasParam("force", true) && r->getParam("force", true)->value() == "1";
    const char* why = "";
    const bool ok = otaupd::requestInstall(dry, force, &why);
    // The battery health estimate never blocks an install; when it reads low on
    // battery the accept carries a plain note instead (nimbus::ota::kHealthAdvisoryNote).
    // The person's line for the refusal, chosen by its code (installRefusalCopy); err stays the machine code.
    String body = !ok ? String("{\"ok\":false,\"err\":\"") + why + "\",\"msg\":\"" +
                            nimbus::ota::installRefusalCopy(why, /*chat=*/false, agent::store::otaAutoUpdate() && !otaupd::held()) +
                            "\"}"
                : otaupd::healthAdvisory()
                    ? String("{\"ok\":true,\"note\":\"") + nimbus::ota::kHealthAdvisoryNote + "\"}"
                    : String("{\"ok\":true}");
    r->send(ok ? 202 : 409, "application/json", body);
  });
  s_server.on("/api/selftest/full", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const bool allowed = !::sfx::isSilent() && agent::store::allowHwTests();
    auto items = nimbus::hw::runNow(allowed);
    String body = nimbus::hw::selfTestJson(items);
    if (!allowed)   // strip the trailing "}" and note why audible was skipped
      body = body.substring(0, body.length() - 1) +
             ",\"audibleSkipped\":\"device silent or owner-disabled\"}";
    nimbus::net::admission::sendBody(r, 200, "application/json", body);
  });

  // Owner asserts the pack is full NOW -> anchor 100% to the current reading and
  // persist it (corrects the S3 ADC top-band under-read where a true 8.4 V pack
  // reads ~7.9 V -> ~76 %; see docs/hardware.md). Token-gated + STAGED: the battery
  // model is main-task-owned, so loopWeb() applies it on the next tick - the page
  // re-fetches /api/state to see batt.calibrated=true + percent=100. This is the
  // production-reachable equivalent of the TEST-only BATTCAL console command.
  s_server.on("/api/battcal", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    s_battCalPending = true;
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
  });

  // POST /api/battreset - discard LEARNED battery analytics (discharge-rate EWMA +
  // the as-new health baselines), keeping the BATTCAL anchor. The recovery path after
  // a drain campaign taught the model a synthetic ~1.5 A load: that state persists to
  // NVS, so re-flashing the exclusion fix does NOT by itself heal an already-poisoned
  // device (live: Board 2 projected ~4-6 h from a FULL pack after the curve run).
  // Staged + applied on the main task, which owns the battery model.
  s_server.on("/api/battreset", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    s_battResetPending = true;
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
  });

  // POST /api/storage - discharge to a storage SoC (pct=<40-95>, default 70) then hold;
  // pct=0 cancels. Production feature (prep a full pack for long-term shelf storage).
  // Staged + applied on the main task (owns the LEDs + battery model).
  s_server.on("/api/storage", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const int pct = r->hasParam("pct", true) ? r->getParam("pct", true)->value().toInt() : 70;
    // ⚠ VALIDATE HERE, not only on the main task. This used to answer
    // {"ok":true,"queued":true} unconditionally while storageSet() later refused an
    // out-of-range pct on the main task and threw the reason away - so a host was told
    // "armed" by a device that had refused, and (battlab, live) instantly concluded the
    // storage target was already reached. Same range as storageSet(): 0 = cancel,
    // 40-95 = a real storage target (parking a li-ion below 40 % damages it).
    if (pct != 0 && (pct < 40 || pct > 95)) {
      r->send(400, "application/json",
              "{\"ok\":false,\"error\":\"pct must be 0 (cancel) or 40-95 - storage mode "
              "prepares a pack for shelf storage; to discharge lower use a drain run\"}");
      return;
    }
    s_storagePct = pct;
    s_storagePending = true;
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
  });

  s_server.on("/api/audio/loopback", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    if (nimbus::fault::active(nimbus::fault::MIC) || nimbus::fault::active(nimbus::fault::SPEAKER)) {
      r->send(200, "application/json", "{\"ok\":false,\"faulted\":true,\"tonePresent\":false}");
      return;
    }
    solide::audio::LbDiag diag{};
    bool tone = solide::audio::loopbackSelfTest(1000, nullptr, nullptr, &diag);
    agent::health::recordLoopback(tone, millis());   // P5: freshens the passive mic/speaker verdict
    JsonDocument d;
    d["ok"] = true; d["tonePresent"] = tone;
    d["toneMag"] = diag.toneMag; d["ctrlMag"] = diag.ctrlMag;
    d["rms"] = diag.rms; d["peak"] = diag.peak;
    d["dcMean"] = diag.dcMean; d["samples"] = diag.samples;
    String s; serializeJson(d, s);
    nimbus::net::admission::sendBody(r, 200, "application/json", s);
  });

#ifdef NIMBUS_TEST
  // Resilience fault injection (TEST builds ONLY - never compiled into production).
  // POST cap=<sd|memory|mic|speaker|led|screen|all> & on=<0|1> marks a capability
  // simulated-absent so its degraded path runs on demand, no hardware unplugged.
  // Token-gated (it changes device behavior). The HIL suite drives this over the LAN
  // (reliable), the FAULT console command drives the same registry over serial.
  // v3.6.0 fold + max-memory HIL seams over the LAN (same rationale as /api/fault:
  // serial CDC opens reset the board and wedge the host driver - HTTP is the
  // reliable transport). All TEST-only + token-gated.
  // Address a turn to ANY chat id (the multi-principal suites): /api/chat is
  // hardcoded to "web", and the privacy assertions need several distinct
  // principals. Rides the same inbound queue as every other injected message,
  // and reports a full queue rather than dropping (D3).
#if defined(NIMBUS_LAT_TRACE)
  // Lane E2-LAT1: the turn profile's rows (sys/lat_trace.h), as they lie in memory; the console's LAT off comes first.
  s_server.on("/api/test/lat", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    const bool files = r->hasParam("what") && r->getParam("what")->value() == "files";
    size_t n = 0;
    const uint8_t* rows = nimbus::lat::rows(files, n);
    if (!rows || !n) { r->send(404, "text/plain", "no rows"); return; }
    r->send(r->beginResponse("application/octet-stream", n, [rows, n](uint8_t* b, size_t max, size_t at) -> size_t {
      const size_t k = at >= n ? 0 : (n - at < max ? n - at : max);
      memcpy(b, rows + at, k);
      return k;
    }));
  });
#endif
  s_server.on("/api/test/inject", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String chat = r->hasParam("chat", true) ? r->getParam("chat", true)->value() : "";
    String text = r->hasParam("text", true) ? r->getParam("text", true)->value() : "";
    chat.trim(); text.trim();
    if (!chat.length() || !text.length()) {
      r->send(400, "application/json", "{\"error\":\"need chat + text\"}"); return;
    }
    if (!agent::telegram::injectMessage(chat, text)) {
      r->send(503, "application/json", "{\"error\":\"inbound queue full\"}"); return;
    }
    r->send(202, "application/json", "{\"ok\":true}");
  });
  // Non-destructive restart: persistence + migration proofs need a reboot, and
  // the only other route is a serial open - which resets the board anyway AND
  // wedges the host CDC driver. Deferred one tick so the response is sent.
  // Grid-validation seam (owner ask 2026-08-07, after the server_label 400):
  // return the EXACT connector tool JSON the firmware's attach builders produce,
  // per provider, over the FULL known catalog - so a host-side grid can validate
  // every (provider x connector) shape against the real provider APIs without a
  // parallel Python re-implementation that could drift from this code.
  s_server.on("/api/test/connwire", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String prov = r->hasParam("prov") ? r->getParam("prov")->value() : "";
    if (prov != "openai" && prov != "mistral" && prov != "anthropic") {
      r->send(400, "application/json", "{\"error\":\"prov: openai|mistral|anthropic\"}");
      return;
    }
    // Synthesize an all-enabled ConnectorInfo list from the known catalog,
    // targeting `prov` where the catalog says it can attach. MCP URLs are not
    // part of the catalog (owner-configured), so known public defaults ride
    // here purely for shape validation.
    int n = 0;
    const nimbus::orch::KnownConnector* k = nimbus::orch::knownConnectors(n);
    std::vector<nimbus::orch::ConnectorInfo> cs;
    for (int i = 0; i < n; i++) {
      if (String(k[i].providers).indexOf(prov) < 0) continue;
      nimbus::orch::ConnectorInfo c;
      c.name = k[i].id;
      c.prov = prov.c_str();
      c.kind = k[i].kind;
      c.connectorId = k[i].connectorId;
      c.type = k[i].id;
      if (String(k[i].kind) == "mcp") {
        c.url = !strcmp(k[i].id, "github") ? "https://api.githubcopilot.com/mcp/"
              : !strcmp(k[i].id, "notion") ? "https://mcp.notion.com/mcp"
              : !strcmp(k[i].id, "linear") ? "https://mcp.linear.app/mcp"
                                           : "https://example.invalid/mcp";
      }
      c.enabled = true;
      cs.push_back(std::move(c));
    }
    JsonDocument d;
    if (prov == "openai")        nimbus::orch::attachOpenAIWire(d, cs, nullptr);
    else if (prov == "mistral")  nimbus::orch::attachMistralWire(d, cs);
    else                         nimbus::orch::attachAnthropicWire(d, cs, nullptr);
    String out; serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out.length() ? out : "{}");
  });
  s_server.on("/api/test/reboot", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    r->send(202, "application/json", "{\"ok\":true,\"rebooting\":true}");
    agent::orchestrator::stageTestReboot();
  });
  s_server.on("/api/test/memfill", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::memory::WebLock card;   // the fill writes the card: tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    String kind = r->hasParam("kind", true) ? r->getParam("kind", true)->value() : "";
    int n     = r->hasParam("n", true) ? r->getParam("n", true)->value().toInt() : 0;
    int bytes = r->hasParam("bytes", true) ? r->getParam("bytes", true)->value().toInt() : 64;
    String text = r->hasParam("text", true) ? r->getParam("text", true)->value() : "";
    int added = -1;
    if (kind == "epi")      added = agent::memory::testFillEpisodic(n, bytes,
                                        text.length() ? text.c_str() : nullptr);
    else if (kind == "vec") added = agent::memory::testFillVectors(n);
    else if (kind == "epiday") {   // dated rows + sidecars: the field-shaped bench corpus
      const long day = r->hasParam("day", true) ? r->getParam("day", true)->value().toInt() : 0;
      const int blobEvery = r->hasParam("blob", true) ? r->getParam("blob", true)->value().toInt() : 0;
      added = agent::memory::testSeedEpisodicDay(day > 0 ? (uint32_t)day : 0, n, bytes, blobEvery);
    }
    if (added < 0) { r->send(400, "application/json", "{\"error\":\"kind: epi|vec|epiday\"}"); return; }
    nimbus::net::admission::sendBody(r, 200, "application/json", String("{\"added\":") + added + "}");
  });
  // A retention pass now (bench B2): queued for the main loop, which runs it
  // through the turn gate; the outcome is in the log.
  s_server.on("/api/test/epiprune", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::memory::requestRetentionPass();
    r->send(202, "application/json", "{\"ok\":true,\"queued\":true}");
  });
  s_server.on("/api/test/compact", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String chat = r->hasParam("chat", true) ? r->getParam("chat", true)->value() : "";
    if (!chat.length()) { r->send(400, "application/json", "{\"error\":\"need chat\"}"); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // G64 (E2-Z8): engine 2's staged /compact (FoldSlot): 202 only when it was staged; 409 says why not.
    if (!agent::orchestrator::stageManualFold(chat.c_str())) {
      r->send(409, "application/json", "{\"ok\":false,\"error\":\"not staged: one waits already\"}");
      return;
    }
#else
    agent::orchestrator::stageManualFold(chat.c_str());
#endif
    r->send(202, "application/json", "{\"ok\":true}");
  });
  // Act as a given chat against the real tool surface. The point of this seam is
  // that it does NOT re-implement the principal - it calls the same
  // principalForRole(chat, roleOfChat(chat)) the turn path builds, so a test that
  // proves chat B cannot read chat A's memory here proves the production rail,
  // not a parallel one. Without it the only way to exercise a second tenant is a
  // real LLM turn per assertion (slow, and it spends the owner's credits).
  s_server.on("/api/test/astool", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::memory::WebLock card;   // the dispatch runs under the card lock: tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    String chat = r->hasParam("chat", true) ? r->getParam("chat", true)->value() : "";
    String body = r->hasParam("body", true) ? r->getParam("body", true)->value() : "";
    if (!chat.length() || !body.length()) {
      r->send(400, "application/json", "{\"error\":\"need chat + body\"}"); return;
    }
    const std::string id(chat.c_str());
    nimbus::orch::Quota q;
    agent::orchestrator::tenantQuotaOf(id, q);
    const nimbus::orch::Principal who =
        nimbus::orch::principalForRole(id, agent::orchestrator::roleOfChat(chat), q);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-Z17 (G64): engine 1's tool names as the LAN /mcp reads them (the alias layer), so a leg that names
    // files.read or memory.write reaches the engine-2 tool or hears that the name is not on this engine.
    bool listing = false;
    std::string resp;
    if (!nimbus::orch::mcpLocalAnswer(std::string(body.c_str()), nimbus::orch::McpLocal{}, resp)) {
      const std::string req = nimbus::orch::mcpAliasRequest(std::string(body.c_str()), listing);
      resp = nimbus::orch::mcpAliasResponse(agent::memory::handleMcp(req, who), listing);
    }
#else
    std::string resp = agent::memory::handleMcp(std::string(body.c_str()), who);
#endif
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", resp.c_str());
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });
  // Seed one entry into the recent-results ring UNDER `chat`'s owning namespace,
  // so the spill→results.get→scoping round-trip is testable without waiting for a
  // real deep turn to overflow. TEST-only: it writes device state a production
  // build has no path to. Returns the assigned tag; the HIL suite then fetches it
  // back with results.get AS the same chat (present) and AS a foreign chat (the
  // prism CRITICAL namespace-scoping check - a miss).
  s_server.on("/api/test/resultput", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-Z17 (G64): engine 2 keeps a tool's whole result in its transcript (view r<q>), not in the results ring.
    r->send(501, "application/json", "{\"error\":\"engine 1 only: engine 2 keeps results in the transcript (view)\"}");
    return;
#endif
    String chat = r->hasParam("chat", true) ? r->getParam("chat", true)->value() : "";
    String text = r->hasParam("text", true) ? r->getParam("text", true)->value() : "";
    if (!chat.length() || !text.length()) {
      r->send(400, "application/json", "{\"error\":\"need chat + text\"}"); return;
    }
    String kind = r->hasParam("kind", true) ? r->getParam("kind", true)->value() : "tool";
    String name = r->hasParam("name", true) ? r->getParam("name", true)->value() : "seed";
    const std::string id(chat.c_str());
    nimbus::orch::Quota q;
    agent::orchestrator::tenantQuotaOf(id, q);
    const nimbus::orch::Principal who =
        nimbus::orch::principalForRole(id, agent::orchestrator::roleOfChat(chat), q);
    std::string tag = agent::orchestrator::resultsPut(
        kind.c_str(), std::string(name.c_str()), std::string(text.c_str()),
        std::string(), who.ns);
    JsonDocument d;
    d["tag"] = tag.c_str();
    d["ns"] = who.ns.c_str();
    String out; serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out);
  });
  // The bullets that WOULD be injected into `chat`'s prompt, via the same
  // memory::recall(text, k, who) the turn's ComposeInputs hook calls. This is
  // the last line of defence for the privacy suite: every tool-layer gate can
  // be correct and the device still leak if the assembled context pulls rows in
  // on a path that skips the tool layer. Asserting on the recall output tests
  // the bytes that actually reach the model.
  s_server.on("/api/test/recall", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // E2-Z17 (G64): engine 2 puts no memory recall into a prompt (its turn-open recall reads the transcript).
    r->send(501, "application/json", "{\"error\":\"engine 1 only: engine 2 injects no memory recall\"}");
    return;
#endif
    agent::memory::WebLock card;   // recall reads the memory store: tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    String chat = r->hasParam("chat", true) ? r->getParam("chat", true)->value() : "";
    String q    = r->hasParam("q", true) ? r->getParam("q", true)->value() : "";
    if (!chat.length() || !q.length()) {
      r->send(400, "application/json", "{\"error\":\"need chat + q\"}"); return;
    }
    const std::string id(chat.c_str());
    nimbus::orch::Quota quota;
    agent::orchestrator::tenantQuotaOf(id, quota);
    const nimbus::orch::Principal who =
        nimbus::orch::principalForRole(id, agent::orchestrator::roleOfChat(chat), quota);
    JsonDocument d;
    JsonArray arr = d["bullets"].to<JsonArray>();
    for (const auto& b : agent::memory::recall(q, 0, who)) arr.add(b);
    String out; serializeJson(d, out);
    nimbus::net::admission::sendBody(r, 200, "application/json", out);
  });
  s_server.on("/api/test/ctx", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    String chat = r->hasParam("chat") ? r->getParam("chat")->value() : "";
    nimbus::net::admission::sendBody(r, 200, "text/plain",
            agent::orchestrator::foldStatusText(chat.length() ? chat.c_str() : nullptr));
  });

  s_server.on("/api/fault", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    agent::memory::WebLock card;   // applyConfig takes the card lock: tried (web_guard.h)
    if (!card) return admission::sendCardBusy(r);
    String cap = r->hasParam("cap", true) ? r->getParam("cap", true)->value() : "";
    const bool on = r->hasParam("on", true) ? (r->getParam("on", true)->value().toInt() != 0) : true;
    if (cap == "all" || cap == "clear") {
      nimbus::fault::clearAll();
      agent::memory::applyConfig();                               // restore full tier cap
    } else {
      nimbus::fault::Cap c;
      if (!nimbus::fault::parse(cap.c_str(), c)) {
        r->send(400, "application/json", "{\"error\":\"unknown capability\"}");
        return;
      }
      nimbus::fault::set(c, on);
      if (c == nimbus::fault::SD) agent::memory::applyConfig();   // re-apply degraded cap live
    }
    JsonDocument d;
    const uint16_t m = nimbus::fault::mask();
    JsonObject fj = d["faults"].to<JsonObject>();
    for (uint8_t i = 0; i < nimbus::fault::COUNT; i++)
      fj[nimbus::fault::name(nimbus::fault::Cap(i))] = (m & (1u << i)) != 0;
    String s; serializeJson(d, s);
    nimbus::net::admission::sendBody(r, 200, "application/json", s);
  });

  // POST /api/drain - battery drain campaign (on=<0|1>, deep=<0|1>). TEST ONLY: it pins
  // the ring to ~2 A and (deep) suppresses the clean shutdown to run the pack to cutoff,
  // so it must never exist in production. Staged + applied on the main task.
  s_server.on("/api/drain", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    s_drainOn   = r->hasParam("on",   true) && r->getParam("on",   true)->value().toInt() != 0;
    s_drainDeep = r->hasParam("deep", true) && r->getParam("deep", true)->value().toInt() != 0;
    // battlab: optional per-run LED load (clamped device-side to the thermal-safe
    // ceiling in drainSet); -1 = use the firmware default (kDrainBright).
    s_drainBright = r->hasParam("bright", true)
                        ? int(r->getParam("bright", true)->value().toInt()) : -1;
    // battlab HOST DEAD-MAN: seconds the device will hold the load without a
    // refresh. -1 = firmware default, 0 = disarmed. ⚠ a keepalive MUST re-send
    // on=1 (an omitted `on` parses as 0 = drain OFF).
    s_drainTtl = r->hasParam("ttl", true)
                     ? int(r->getParam("ttl", true)->value().toInt()) : -1;
    s_drainPending = true;
    r->send(200, "application/json", "{\"ok\":true,\"queued\":true}");
  });
#endif

  // --- Known Wi-Fi networks -------------------------------------------------
  // The device remembers up to nimbus::wifi::kMaxKnownNetworks networks, so moving
  // it between home / office / a hotspot no longer destroys the credentials that
  // got it online last time. This is the web surface over that list.
  //
  // A PASSWORD IS NEVER RETURNED - not by GET, not in an error, not masked. The
  // store keeps them; `connect` looks one up and hands it straight back to the
  // radio, which is the whole point of remembering a network.
  //
  // GET  /api/wifi[?scan=1]
  //   {"max":5,"count":2,"networks":[{ssid,open,auto,current}],
  //    "sta":true,"staIp":"…","apUp":true,"apSsid":"…","apIp":"…",
  //    "scan":{"scanning":true} | {"scanning":false,"networks":[{ssid,rssi,enc}]}}
  //   `scan` appears only with ?scan=1: scanJson() STARTS a scan when none is
  //   running and CONSUMES a finished one, so a plain list refresh must not call it.
  s_server.on("/api/wifi", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    JsonDocument d;
    JsonDocument kd;
    if (deserializeJson(kd, knownNetworksJson()) == DeserializationError::Ok) {
      d["max"]      = kd["max"];
      d["networks"] = kd["networks"];
    }
    d["count"] = knownCount();
    const bool sta = staConnected();
    d["sta"]   = sta;
    d["staIp"] = sta ? staIp() : String("");
    // The setup network, so the page can say where to find the device when the
    // station is down. apIp() reads 0.0.0.0 while the AP is not up.
    const String aip = apIp();
    d["apUp"]   = aip.length() > 0 && aip != "0.0.0.0";
    d["apSsid"] = apSsid();
    d["apIp"]   = aip;
    if (r->hasParam("scan")) {
      JsonDocument sd;
      if (deserializeJson(sd, scanJson()) == DeserializationError::Ok) d["scan"] = sd;
    }
    String s; serializeJson(d, s);
    AsyncWebServerResponse* res = nimbus::net::admission::bodyResponse(r, 200, "application/json", s);
    res->addHeader("Cache-Control", "no-store");
    r->send(res);
  });

  // POST /api/wifi - one form-encoded `action` per request:
  //   add       ssid + pass  remember it, then join it
  //   connect   ssid         join a remembered network with its STORED password
  //   forget    ssid         drop it (and its password)
  //   reorder   ssid + index move it to a 0-based priority slot (optional user order)
  //   publishap              stop joining and bring the setup network up
  //   resume                 resume joining
  //   scan                   start a radio scan (read the result with ?scan=1)
  // Answers {"ok":true,…} or a 4xx whose "error" is the sentence the page shows.
  s_server.on("/api/wifi", HTTP_POST, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;
    auto p = [&](const char* k) -> String {
      return r->hasParam(k, true) ? r->getParam(k, true)->value() : String();
    };
    auto fail = [&](int code, const String& msg) {
      JsonDocument e;
      e["error"] = msg;
      String o; serializeJson(e, o);
      nimbus::net::admission::sendBody(r, code, "application/json", o);
    };
    // CUM-479: a list change that did not store answers 507 through sendSaved.
    nimbus::sys::SaveScope save;
    auto ok = [&](JsonDocument& d) {
      d["ok"] = true;
      String o; serializeJson(d, o);
      sendSaved(r, save, o);
    };
    String action = p("action"); action.trim();
    // NEITHER ssid NOR pass is trimmed. The store compares SSIDs exactly (802.11
    // names are octet strings), so trimming here would forget or fail to rejoin a
    // network whose name really does carry a space - and a passphrase may contain
    // any character at all.
    const String ssid = p("ssid");
    const String pass = p("pass");

    if (action == "add") {
      if (!ssid.length()) { fail(400, "Enter a network name."); return; }
      // Honest at capacity. The store would evict the least recently joined entry
      // to make room; losing a network the owner still needs, silently, is worse
      // than refusing. Replacing a network already on the list is always allowed.
      if (wifistore::indexOf(ssid) < 0 && knownCount() >= nimbus::wifi::kMaxKnownNetworks) {
        fail(409, String("This device already remembers ") + nimbus::wifi::kMaxKnownNetworks +
                      " networks. Forget one, then add this network.");
        return;
      }
      String evicted;
      if (!addNetwork(ssid, pass, &evicted)) {
        fail(400, "That network name can't be saved. Use 1 to 32 characters.");
        return;
      }
      // ⚠ SAVE, don't switch - when the device is already online.
      //
      // This used to call saveAndConnect() unconditionally, which does
      // `WiFi.disconnect(); WiFi.begin(new)`. So "remember this network" actually
      // meant "leave the network you are on and join this one instead" - and the
      // whole point of saving a second network is that you are usually NOT near it
      // yet. Adding a hotspot as a backup from your home Wi-Fi therefore dropped
      // the device onto a network that was not there, and nothing brought it back:
      // setAutoReconnect does not undo an explicit disconnect, and the policy
      // engine that would try the next candidate (step 8) is not landed. Caught on
      // hardware - the board came back `sta=0 ip=0.0.0.0 reason=201 NO_AP_FOUND`
      // and needed a cable.
      //
      // When the device is OFFLINE, joining immediately is still right: that is
      // first-time provisioning through the setup AP, and there is no connection
      // to protect. `connect` remains the explicit "switch to this one now".
      // Join immediately ONLY for genuine first-time provisioning: the request
      // arrived over the setup AP, or nothing is stored yet.
      //
      // Gating on staConnected() is too fragile - a link drops for a second all
      // the time, and a request landing in that window took the "offline" branch
      // and joined the brand-new network, which is the exact stranding this
      // guard exists to prevent. Board 3 fell through it. Which interface the
      // request arrived on is a fact about the caller, not a race.
      const bool onAp = r->client() && isApInterface(r->client()->localIP());
      const bool joinNow = onAp || !provisioned();
      if (joinNow) saveAndConnect(ssid, pass);
      s_ledConfirm = true;   // creds accepted -> LED confirm blip (P3)
      JsonDocument d;
      if (joinNow) d["joining"] = ssid; else d["saved"] = ssid;
      d["count"]   = knownCount();
      if (evicted.length()) d["evicted"] = evicted;
      ok(d);
      return;
    }

    if (action == "connect") {
      if (!ssid.length()) { fail(400, "Select a network first."); return; }
      const int at = wifistore::indexOf(ssid);
      nimbus::wifi::KnownNet n;
      if (at < 0 || !wifistore::getAt(at, n)) {
        fail(404, "That network isn't saved. Add it with its password first.");
        return;
      }
      saveAndConnect(ssid, String(n.pass.c_str()));   // stored password -> radio, never out
      s_ledConfirm = true;
      // The network is already saved; the join promotes it to the head of the list,
      // a priority hint whose write is best effort. The join itself has happened, so
      // a full NVS must not answer "couldn't save" here: re-open the scope (CUM-479).
      save = nimbus::sys::SaveScope();
      JsonDocument d;
      d["joining"] = ssid;
      ok(d);
      return;
    }

    if (action == "forget") {
      if (!ssid.length()) { fail(400, "Select a network first."); return; }
      if (!forgetNetwork(ssid)) {
        fail(404, "That network isn't saved. Refresh the list.");
        return;
      }
      JsonDocument d;
      d["count"] = knownCount();
      ok(d);
      return;
    }

    if (action == "reorder") {
      // Optional user priority (CUM-207): move a saved network to a new 0-based slot.
      // A priority HINT that breaks equal-signal ties, not a hard pin - a later join
      // still promotes the network that worked to the head.
      if (!ssid.length()) { fail(400, "Select a network first."); return; }
      if (!r->hasParam("index", true)) { fail(400, "Give a position for the network."); return; }
      // Validate the index is a non-negative integer STRING. toInt() silently maps any
      // non-numeric value ("", "abc", "1x") to 0, which would move the network to the head
      // on a malformed request instead of rejecting it (F4).
      const String idxStr = r->getParam("index", true)->value();
      bool numeric = idxStr.length() > 0;
      for (size_t i = 0; numeric && i < idxStr.length(); i++)
        if (idxStr[i] < '0' || idxStr[i] > '9') numeric = false;
      if (!numeric) { fail(400, "Give a position for the network."); return; }
      const int idx = (int)idxStr.toInt();
      if (wifistore::indexOf(ssid) < 0) {
        fail(404, "That network isn't saved. Refresh the list.");
        return;
      }
      wifistore::reorder(ssid, idx);   // a no-op (already there) is still a success
      nimbus::net::link::markKnownDirty();
      JsonDocument d;
      d["count"] = knownCount();
      ok(d);
      return;
    }

    if (action == "publishap" || action == "resume") {
      // Applied on the main task. The slot is written here (AsyncTCP task) and
      // read-then-cleared in loopWeb() (main task), so both sides take the config
      // spinlock: an unlocked read-then-clear could drop a request landing between them.
      portENTER_CRITICAL(&s_cfgMux);
      s_wifiLinkAction = (action == "publishap") ? 1 : 2;
      s_wifiLinkAtMs = millis();
      portEXIT_CRITICAL(&s_cfgMux);
      JsonDocument d;
      d["queued"] = true;
      d["apSsid"] = apSsid();
      // Which interface the request arrived on (CUM-452): a page open over the LAN
      // loses the device when joining stops, a page on the setup network does not,
      // so the button states the next step for the case the owner is actually in.
      d["onAp"] = r->client() && isApInterface(r->client()->localIP());
      ok(d);
      return;
    }

    if (action == "scan") {
      JsonDocument d;
      JsonDocument sd;
      if (deserializeJson(sd, scanJson()) == DeserializationError::Ok) d["scan"] = sd;
      ok(d);
      return;
    }

    fail(400, "That action isn't supported.");
  });

  s_server.on("/scan", HTTP_GET, [](AsyncWebServerRequest* r) {
    if (authBlocked(r)) return;  // strict gate: NO data before identification (owner R2)
    String j = scanJson();
    // A completed scan ({"scanning":false,...}) happens exactly once per scan
    // cycle (scanDelete follows) -> one subtle LED confirm blip (P3).
    if (j.indexOf("\"scanning\":false") >= 0) s_ledConfirm = true;
    nimbus::net::admission::sendBody(r, 200, "application/json", j);
  });

  s_server.on("/savewifi", HTTP_POST, [](AsyncWebServerRequest* r) {
    // Bootstrap exception: first-time provisioning (no STA saved yet) is allowed WITHOUT
    // the token - it is protected by the setup-AP password and the owner has no token
    // path before joining. Once provisioned, repointing WiFi needs the token so a LAN
    // attacker can't move the device onto a hostile network.
    const bool provisioned = !apSignsInAutomatically();
    if (provisioned && authBlocked(r)) return;
    String ssid = r->hasParam("ssid", true) ? r->getParam("ssid", true)->value() : "";
    String pass = r->hasParam("pass", true) ? r->getParam("pass", true)->value() : "";
    if (!ssid.length()) { r->send(400, "application/json", "{\"error\":\"ssid required\"}"); return; }
    // Arm BEFORE WiFi.begin(): a fast association must still leave enough time
    // for the browser to receive the exact LAN IP + carry its auth token across
    // origins. A fixed-panel board ignores the flag because its setup AP remains available.
    s_wifiJoinStarted = true;
    nimbus::sys::SaveScope save;   // CUM-479: the wizard is told when the network did not store
    saveAndConnect(ssid, pass);
    s_ledConfirm = true;   // creds accepted -> LED confirm blip (P3)
    sendSaved(r, save);
  });

  // Orchestrator memory dashboard + LAN MCP endpoint (Part B Ph3/Ph4). Kept in
  // its own module (src/net/web_memory) so this shell stays thin.
  registerMemoryRoutes(s_server);

  // E1 artifact store: /api/files (list) /upload /dl /rm - token-gated, SD-backed.
  registerFileRoutes(s_server);

  // Dynamic skills (roadmap P2): /api/skills/list /get /save /delete - token-
  // gated owner CRUD over the SD capsules (the model can read, never write).
  registerSkillRoutes(s_server);
  registerPrefsRoutes(s_server);   // lane J: the standing rules

  // CUM-401: bind /api/errlog (and any future self-registered route) from the
  // deferred-route registry, so lanes that must not touch this file still ship a route.
  nimbus::net::drainDeferredWebRoutes(s_server);

  // Captive-portal catch-all: unknown paths land on the config page.
  s_server.onNotFound([](AsyncWebServerRequest* r) {
    s_noRoute = true;
    // Captive-portal catch-all. Redirect to the config page WITH the token so the OS
    // mini-browser (which hits probe URLs like /generate_204, not /?t=) lands
    // AUTHENTICATED - else its first POST 401s and the owner has to paste the token by
    // hand. But ONLY on the password-gated SoftAP interface: the server listens on
    // 0.0.0.0, so this catch-all also answers on the joined STA/LAN, where echoing the
    // device token to any curl'ing peer would defeat the whole per-device token gate
    // (prism HIGH). On STA/LAN we redirect to bare "/" with no token. And we NEVER
    // reflect the client's own ?t= param - always the device's own token - so a
    // CRLF-laden query value can't split the Location header (prism response-splitting).
    // AP token handout is UNPROVISIONED-only (see the "/" handler): a provisioned
    // device with the shipped AP password no longer leaks its full-control token to
    // anyone in RF range - provisioned AP peers land on the token-less identify gate.
    const bool onAp = r->client() && isApInterface(r->client()->localIP());
    const bool provisioned = !apSignsInAutomatically();
    if (onAp && !provisioned) {
      const String openUrl = String("/?t=") + agent::store::webAuthToken().c_str();
      // Known OS captive-detection probe (CUM-260): a bare redirect is not reliably
      // shown, and even when it is, the OS mini-browser often cannot run the full
      // setup app - so serve a static, JavaScript-free landing page (200) that forces
      // the pop AND states the next step + the manual address every time. Other
      // not-found paths keep the authenticated redirect so deep links still land in.
      if (nimbus::wifi::isCaptiveProbePath(std::string(r->url().c_str()))) {
        const std::string html = nimbus::wifi::captiveLandingHtml(
            std::string(apSsid().c_str()), std::string(openUrl.c_str()),
            std::string(apIp().c_str()));
        nimbus::net::admission::sendBody(r, 200, "text/html", String(html.c_str()));
        return;
      }
      r->redirect(openUrl);
    } else {
      r->redirect("/");
    }
  });

  // Every request handler runs inside one network allowance (web_task.h): the exchanges
  // a handler starts share it, however many it chains.
  // And a request of the page keeps the search for Wi-Fi off the radio for a while (lane
  // E2-NET1), one that a phone sends by itself does not. `r` may be gone after next().
  s_server.addMiddleware([](AsyncWebServerRequest* r, ArMiddlewareNext next) {
    const bool page = nimbus::wifi::isPageRequest(r->url().c_str(), r->host().c_str(),
                                                  apIp().c_str(), mdnsName().c_str());
    s_noRoute = false;
    nimbus::sys::openWebRequest();
    next();
    nimbus::sys::closeWebRequest();
    if (page && !s_noRoute) nimbus::net::link::notePageRequest();
  });
  s_server.begin();
  // The AsyncTCP task exists from the first begin(): record it, so the card lock and
  // the TLS arbiter know a web request when they see one (nimbus/sys/web_guard.h).
  nimbus::sys::setWebTask(xTaskGetHandle("async_tcp"));
  if (!nimbus::sys::webTask()) agent::alog("web: the AsyncTCP task was not found - web guard off");
}

bool consumeRingRefresh() {
  if (!s_ringRefresh) return false;
  s_ringRefresh = false;
  return true;
}

bool consumeLedConfirm() {
  if (!s_ledConfirm) return false;
  s_ledConfirm = false;
  return true;
}

bool consumeWifiJoinStarted() {
  if (!s_wifiJoinStarted) return false;
  s_wifiJoinStarted = false;
  return true;
}

bool consumeWifiHandoffReady() {
  if (!s_wifiHandoffReady) return false;
  s_wifiHandoffReady = false;
  return true;
}

bool consumeSetupInfoRequest() {
  if (!s_setupInfoReq) return false;
  s_setupInfoReq = false;
  return true;
}

bool consumeAuthQrRequest() {
  // Main-task only (like every consume*). 3 fails inside the rolling 60 s
  // window trip the QR; a 5-min re-show guard stops refresh churn if a
  // token-less script keeps hammering the API.
  static uint32_t s_qrShownMs = 0;   // main-task local - no volatile needed
  if (s_authFails < 3) return false;
  const uint32_t now = millis();
  s_authFails = 0;
  if (s_qrShownMs != 0 && now - s_qrShownMs < 300000UL) return false;
  s_qrShownMs = now;
  return true;
}

void loopWeb() {
  // Apply staged profile/mode switches on the main task (they may re-init ring
  // hardware), then fire the persistence callbacks once.
  // E2-SET1: the stagers (the page's task, the assistant's) write the pair under the config lock; a stage landing between
  // this check and the read below is applied now (the value is read after the flag) or on the next pass.
  if (s_haveProf) {
    s_haveProf = false;
    if (s_wc.selector) s_wc.selector->setUser((ProfileId)s_pendProf);
    // CUM-395: the battery mode is a behavior profile, so selecting it also seeds the
    // screen-rest and sound-level defaults for any key the owner has NOT set (an
    // explicit owner value always wins and is left untouched). Ring brightness and
    // effects already follow the profile through the Config presets. Re-arm the saver
    // timer and refresh sound so a freshly seeded default applies without a restart.
    agent::store::applyProfileDefaults((ProfileId)s_pendProf);
    if (s_wc.applySaverMinutes) s_wc.applySaverMinutes();
    ::sfx::refreshConfig();
  }
  if (s_haveMode) {
    s_haveMode = false;
    if (s_wc.onModeChanged) s_wc.onModeChanged(s_pendMode);
  }
  if (s_havePreview) {
    s_havePreview = false;
    if (s_wc.onPreview) s_wc.onPreview(s_pendPreview, s_pendPreviewStatus);
  }
  if (s_battCalPending) {
    s_battCalPending = false;
    if (s_wc.calibrateBatteryFull) s_wc.calibrateBatteryFull();
  }
  if (s_battResetPending) {
    s_battResetPending = false;
    if (s_wc.resetBatteryLearning) s_wc.resetBatteryLearning();
  }
  if (s_battHwPending) {
    s_battHwPending = false;
    if (s_wc.reconfigureBattery) s_wc.reconfigureBattery();
  }
  if (s_saverPending) {
    s_saverPending = false;
    if (s_wc.applySaverMinutes) s_wc.applySaverMinutes();
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (s_flipPending) {   // E2-SET1: the stored flip, applied on this task (the page's and the assistant's)
    s_flipPending = false;
    if (agent::store::screenModel() == "tft") {
      solide::display_tft::setFlip(nimbus::effectiveTftFlip(agent::store::tftFlip()));
      hw::tft::forceRepaint();
    }
  }
#endif
  if (s_storagePending) {
    s_storagePending = false;
    if (s_wc.setStorage) s_wc.setStorage(s_storagePct);
  }
  // POST /api/wifi publishap|resume - they re-point the radio and can restart the
  // captive DNS server that process() pumps from this same task, so they run here.
  if (s_wifiLinkAction) {
    int8_t act = 0;
    portENTER_CRITICAL(&s_cfgMux);
    if (uint32_t(millis() - s_wifiLinkAtMs) >= kWifiLinkFlushMs) {   // reply flushed
      act = s_wifiLinkAction;
      s_wifiLinkAction = 0;
    }
    portEXIT_CRITICAL(&s_cfgMux);
    if (act == 1) {
      publishSetupNetwork();
      // CUM-452: the only feedback used to be a web toast on a page that goes
      // unreachable a second later. Confirm on the ring and put the Setup screen
      // (network, password, join QR, sign-in code) on the panel.
      s_ledConfirm = true;
      s_setupInfoReq = true;
    } else if (act == 2) {
      cancelSetupHold();
    }
  }
#ifdef NIMBUS_TEST
  if (s_drainPending) {
    s_drainPending = false;
    if (s_wc.setDrain) s_wc.setDrain(s_drainOn, s_drainDeep, s_drainBright, s_drainTtl);
  }
#endif

  // Drain staged param overrides onto the Config on THIS (main) task, under the
  // lock so buildState() on the AsyncTCP task can't observe a torn has_/val_ pair
  // and a value staged meanwhile is never lost. This must run before onChanged()
  // so applyConfig() (which re-reads the Config) sees the new values in the same
  // loopWeb() pass - the stale-read window the old inline path had is gone.
  if (s_wc.config) s_stage.drain<ConfigLockGuard>(*s_wc.config);

  if (s_dirty) {
    s_dirty = false;
    if (s_wc.onChanged) s_wc.onChanged();
  }

  // Deferred restart (POST /api/onboard/restart, or POST /api/restart from the web
  // app): a short grace lets the 202 response reach the browser before the device
  // goes down. Both flags share this one main-task restart point so neither ever
  // calls ESP.restart() from its AsyncTCP handler (the concurrency/mode rule).
  if (s_onbRestartPending || s_restartPending) {
    static uint32_t s_restartAtMs = 0;   // main-task local
    if (s_restartAtMs == 0) s_restartAtMs = millis() + 750;
    else if ((int32_t)(millis() - s_restartAtMs) >= 0) ESP.restart();
  }
}

}  // namespace nimbus::net

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// ---- lane E2-SET1: the main task's settings (src/agent/settings_apply.h) -----------------------------------------
namespace nimbus::net {
// A stored or staged setting's live effect on the main task (loopWeb), from any task.
static bool stageMainSetting(os::Id id, const std::string& key, int32_t v) {
  switch (id) {
    case os::Id::Profile:
      if (!sys::saveProfile((ProfileId)v)) return false;
      lockConfig();   // the page's task and the assistant's both stage it; loopWeb takes it under the same lock
      s_pendProf = v;
      s_haveProf = true;
      unlockConfig();
      break;
    case os::Id::Param:   // p_<n>, clr_<n>: the table names only the params the page shows (kParams)
    case os::Id::ParamClear:
    case os::Id::RevertOverrides: {
      const uint16_t which = id == os::Id::RevertOverrides
                                 ? kPageParams
                                 : ParamStage::maskOf(Param(std::atoi(key.c_str() + (id == os::Id::Param ? 2 : 4))));
      if (!stagePins(which, id == os::Id::Param ? Staged::Set : Staged::Clear, v)) return false;
      break;
    }
    case os::Id::ClockSync:  agent::loops::stageWebMutation("{\"action\":\"sntp\"}"); return true;
    case os::Id::ScrFlip:    s_flipPending = true; return true;
    case os::Id::SaverMin:   s_saverPending = true; return true;
    case os::Id::LbRing:
    case os::Id::Theme:      s_ringRefresh = true; return true;
    default:                 return false;
  }
  s_dirty = true;   // applied by the main task's onChanged
  return true;
}

// The value of a main-task setting: the battery mode the owner chose; a param's override (os::paramValue: none when
// not pinned), or with `inForce` its effective value.
// Both as the next loopWeb drain leaves them: a value staged earlier (in the same action, or a page post before the
// drain) is the one a later write compares with.
static bool mainSettingValue(os::Id id, const std::string& key, int32_t& out, bool inForce) {
  if (id == os::Id::Profile && s_wc.selector) {
    lockConfig();
    out = os::profileValue(s_haveProf, s_pendProf, (int32_t)s_wc.selector->user());
    unlockConfig();
    return true;
  }
  if (id != os::Id::Param || !s_wc.config) return false;
  if (!inForce && !sys::pinsStored()) return false;   // in force and not stored: a write is tried, never "unchanged"
  const int param = std::atoi(key.c_str() + 2);   // a p_<n> row's: always a param
  ConfigLockGuard lk;
  return os::paramValue(*s_wc.config, param, s_stage.act(Param(param)), s_stage.value(Param(param)), inForce, out);
}
bool takeStaged() {
  lockConfig();
  if (s_haveProf && s_wc.selector) s_wc.selector->setUser((ProfileId)s_pendProf);
  unlockConfig();
  if (s_wc.config) s_stage.drain<ConfigLockGuard>(*s_wc.config);
  return s_haveMode;
}
}  // namespace nimbus::net

namespace agent {
namespace settings {
bool stageMain(nimbus::orch::settings::Id id, const std::string& key, int32_t v) {
  return nimbus::net::stageMainSetting(id, key, v);
}
bool mainValue(nimbus::orch::settings::Id id, const std::string& key, int32_t& out, bool inForce) {
  return nimbus::net::mainSettingValue(id, key, out, inForce);
}
}  // namespace settings
}  // namespace agent
#endif
