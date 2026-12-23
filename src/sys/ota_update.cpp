#include "ota_update.h"

#include <LittleFS.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <nvs.h>

#include <atomic>
#include <memory>
#include <new>
#include <solide/memory.h>

#include "../agent/agent_config.h"
#include "psram_static.h"          // g_manifest in PSRAM (the static-DRAM gate recovery)
#include "net_util.h"              // tlsSetup (CA bundle / setInsecure) + tlsClose
#include "../agent/store.h"
#include "agent_log.h"             // alogf - poll-task hand-over + stack high-water lines
#include "heap_watch.h"            // activity tag: update check / install
#include "tls_arbiter.h"
#include "nimbus/ota/ota_headroom.h"   // dedicated task or poll task (host-tested)
#include "nimbus/ota/ota_logic.h"
#include "nimbus/ota/ota_channel.h"   // RB-OTA2: the fail-closed owner switch
#include "nimbus/orch/price_file.h"   // E2-PRC2: the signed price file
#ifndef NIMBUS_PRICE_FILE
#error "price_file.h defines NIMBUS_PRICE_FILE: an #if on it must never read an undefined name as 0"
#endif
#include "../agent/fs_atomic.h"       // E2-PRC2: the price file's atomic write
#include "nimbus/store/write_pacing.h"   // NoticeLatch - one update notice per version per boot
#include "ota_pubkey.h"
#include "usb_updater.h"          // nimbus::usbfw wire protocol + commit-order sequencer
#include "config_nvs.h"           // notePersist: every guard write is reported
#include "version.h"
#include "task_reaper.h"   // endThisTask: a worker ends without deleting itself (E2-M1)

// Device glue over the portable nimbus::ota core. IO + wiring only - every
// decision (versions, manifest validity, eligibility, rollback, idle window)
// is host-tested in lib/core. Structure mirrors the house patterns:
// provider_verify's on-demand self-deleting task, sfx_sync's streamed GET with
// a ByteSink + streaming SHA-256, and the loops_subsystem injected hooks.

namespace otaupd {

using nimbus::ota::State;

#ifndef NIMBUS_OTA_VARIANT
#define NIMBUS_OTA_VARIANT ""
#endif
#ifndef SOLIDE_BOARD
#define SOLIDE_BOARD solide_s3
#endif

// Hard-bind the OTA variant string to the compile-time board pinout. The variant
// is the ONLY thing an OTA manifest matches against, and the image is signed by
// bytes - nothing at runtime re-checks that a "cyd" image was built for the
// Freenove pinout. So enforce it here at build time: a *cyd* variant iff the
// board is freenove_s3. This makes it impossible to accidentally publish a
// solide_s3 image under a cyd slot (or vice-versa) and drive the wrong pin map
// onto an all-in-one PCB. Add a board->variant family to the table when boards grow.
namespace {
constexpr bool ota_streq(const char* a, const char* b) {
  return (*a == *b) && (*a == '\0' || ota_streq(a + 1, b + 1));
}
constexpr bool ota_contains(const char* hay, const char* needle) {
  for (const char* h = hay; *h; ++h) {
    const char* a = h; const char* b = needle;
    while (*a && *b && *a == *b) { ++a; ++b; }
    if (*b == '\0') return true;
  }
  return false;
}
#define NIMBUS_OTA_STR2(x) #x
#define NIMBUS_OTA_STR(x) NIMBUS_OTA_STR2(x)
constexpr bool kBoardIsFreenove = ota_streq(NIMBUS_OTA_STR(SOLIDE_BOARD), "freenove_s3");
constexpr bool kVariantIsCyd    = ota_contains(NIMBUS_OTA_VARIANT, "cyd");
static_assert(NIMBUS_OTA_VARIANT[0] == '\0' || (kBoardIsFreenove == kVariantIsCyd),
              "OTA variant does not match SOLIDE_BOARD: freenove_s3 must use a "
              "*cyd* variant and solide_s3 must not, or a wrong-pinout image "
              "could be delivered to a board.");
}  // namespace

// ---- module state -----------------------------------------------------------

static State  g_state = (NIMBUS_OTA_VARIANT[0] ? State::Idle : State::Unsupported);
static volatile int g_progressPct = -1;
static String g_latestVersion;
static String g_latestNotes;
static char   g_lastError[24] = {0};     // short reason for state Error (fixed buffer:
                                         // lastError() hands out a stable pointer that a
                                         // cross-task reader can hold without a use-after
                                         // -free - a String's c_str() could dangle if the
                                         // OTA task reassigned it mid-read)
static bool   g_wifiEverUp = false;
static bool   g_markedValid = false;     // RAM latch: guard resolved this boot
// Whether the LAST check's fetch actually reached the release server (any HTTP
// status back, incl. 404/5xx) vs. a transport failure (DNS/TLS/timeout). Lets
// checkResult() tell "unreachable" from "reached but bad manifest" so a polled
// /api/ota/check always resolves to a definitive result and never hangs.
static bool   g_lastCheckReached = false;
// Single-flight claim for the ONE check/install task. ATOMIC because requestCheck/
// requestInstall are reachable from TWO tasks in production - the main loop's tick()
// (daily check + hourly auto-install) and the AsyncTCP web task (/api/ota/*). A plain
// bool test-then-set let both win the race and both xTaskCreate an installer writing
// the same OTA partition (2-slot arbiter admits both) -> corrupt flash. compare_
// exchange makes the claim indivisible.
static std::atomic<bool> g_taskRunning{false};
// Whether the last Error came from an install (true) or a check (false): the person's
// status line says which (the copy pass of 15 Dec 2026, review copyc-5).
static bool g_errInstall = false;
static void setLastError(const char* e, bool install) {   // every call site says which (copyc2-6)
  snprintf(g_lastError, sizeof g_lastError, "%s", e ? e : "");
  g_errInstall = install;
}
// The last good parse (install uses it): 592 B of plain manifest text in PSRAM
// (psram_static.h), not internal DRAM - the release static-DRAM gate's recovery.
// Task context only (Telegram/web), never DMA, never read before main; only the
// 4-byte reference stays in .bss. The host guard test_psram_statics_host.py keeps
// it moved.
static nimbus::ota::ManifestInfo& g_manifest = ::nimbus::psramObject<nimbus::ota::ManifestInfo>();
static bool   g_haveManifest = false;
// E2-Z65: why the last check settled (found, no image for this type, no release published, error).
static nimbus::ota::CheckSettle g_settle = nimbus::ota::CheckSettle::Error;
// RB-OTA1: the last check found the release held for one of this device's heads
// (g_manifest.holdHeads). Blocks only the automatic install; every manual path
// (web page, /update, the menu, the console) installs as before.
static bool   g_held = false;
static bool   g_installAuto = false;      // the running install was started by tick()

static EventHook g_hook = nullptr;
static IdleProvider g_idleProvider = nullptr;

#ifdef NIMBUS_TEST
static String g_urlOverride;             // RAM-only (OTAURL console cmd)
static const char* kSimCrashKey = "otaSimCrash";
#endif

static const char* manifestUrl() {
#ifdef NIMBUS_TEST
  if (g_urlOverride.length()) return g_urlOverride.c_str();
#endif
  return OTA_MANIFEST_URL;
}

static void fireEvent(int ev, const char* a, const char* b) {
  if (g_hook) g_hook(ev, a ? a : "", b ? b : "");
}

// ---- boot guard (raw NVS - runs before solide::begin, see header) -----------

static const char* kNs = "solide";

static int32_t rawGetI32(nvs_handle_t h, const char* k, int32_t def) {
  int32_t v = def;
  if (nvs_get_i32(h, k, &v) != ESP_OK) return def;
  return v;
}
static bool rawGetStr(nvs_handle_t h, const char* k, char* buf, size_t cap) {
  size_t len = cap;
  if (nvs_get_str(h, k, buf, &len) != ESP_OK) { buf[0] = '\0'; return false; }
  return true;
}
// The guard's raw writes, each reported to the persist ledger (a full NVS refusing
// the guard is exactly what has to be visible). The guard keys are critical: they
// may spend the NVS reserve, so no admission check here.
static bool rawSetI32(nvs_handle_t h, const char* k, int32_t v) {
  return nimbus::sys::notePersist(nvs_set_i32(h, k, v) == ESP_OK, k);
}
static bool rawSetStr(nvs_handle_t h, const char* k, const char* v) {
  return nimbus::sys::notePersist(nvs_set_str(h, k, v) == ESP_OK, k);
}

static const char* runningLabel() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? p->label : "?";
}

// The device TYPE the typed (schema 2) manifest is matched against. Prefer the
// NVS otaType seeded by the flasher or written by the transition boot; fall back
// to the compile-time build tag so dev + HIL builds (test / test-cyd, which never
// get an otaType) keep resolving. A stored type from the wrong board family is
// refused (resolves to "") so a misseeded NVS can never pull a wrong-pinout image,
// the runtime twin of the compile-time board<->variant static_assert above.
// Resolved once and cached: NVS is stable for the life of a boot and the OTA path
// runs well after nvs init.
static bool nvsGetStr(const char* key, char* buf, size_t cap) {
  nvs_handle_t h;
  buf[0] = '\0';
  if (nvs_open(kNs, NVS_READONLY, &h) != ESP_OK) return false;
  size_t len = cap;
  bool ok = nvs_get_str(h, key, buf, &len) == ESP_OK;
  if (!ok) buf[0] = '\0';
  nvs_close(h);
  return ok;
}

static const char* otaVariant() {
  static char cached[24];
  static bool resolved = false;
  if (resolved) return cached;
  char t[24] = {0};
  nvsGetStr(AKEY_OTA_TYPE, t, sizeof t);
  char scr[8] = {0};
  nvsGetStr(AKEY_SCREEN_MODEL, scr, sizeof scr);
#ifndef NIMBUS_TEST
  constexpr bool kMayDerive = true;    // a product build derives its type at the transition boot
#else
  constexpr bool kMayDerive = false;   // a test image keeps its build tag (never OTA-delivered)
#endif
  // nimbus::ota::resolveDeviceType (host-tested): the stored type, else the transition derivation
  // (stored here once, so a classic starts matching "nimbus-tft"), else the build tag; a stored
  // type from the wrong family resolves to "" (no update). e-ink and an unseeded Freenove derive
  // "" and keep the build tag, which no typed manifest carries (no update, CUM-417).
  const nimbus::ota::TypeResolution r =
      nimbus::ota::resolveDeviceType(t, scr, kBoardIsFreenove, NIMBUS_OTA_VARIANT, kMayDerive);
  if (r.derived) {
    nvs_handle_t h;
    if (nvs_open(kNs, NVS_READWRITE, &h) == ESP_OK) {
      rawSetStr(h, AKEY_OTA_TYPE, r.type);
      nvs_commit(h);
      nvs_close(h);
    }
  }
  snprintf(cached, sizeof cached, "%s", r.type);
  resolved = true;
  return cached;
}

// True when this boot's image was already valid as it started (nothing pending, or a
// pre-flip abort that left the old image running): not an OTA trial boot. The moved
// stores retire their legacy NVS copies only then (nimbus/store/moved_store.h), so a
// rollback from a trial boot still finds the previous release's values.
static bool g_validAtBoot = false;
bool imageValidAtBoot() { return g_validAtBoot; }

bool rollbackNow() {
  if (g_validAtBoot) return false;   // not a trial boot: nothing to roll back to
  nvs_handle_t h;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return false;
  char prev[17] = {0};
  rawGetStr(h, AKEY_OTA_PREV, prev, sizeof prev);
  const esp_partition_t* p =
      prev[0] ? esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, prev) : nullptr;
  if (!p || esp_ota_set_boot_partition(p) != ESP_OK) {
    nvs_close(h);
    return false;
  }
  rawSetI32(h, AKEY_OTA_PENDING, 0);
  rawSetI32(h, AKEY_OTA_BOOTS, 0);
#ifdef NIMBUS_TEST
  rawSetI32(h, kSimCrashKey, 0);   // like the guard's rollback: the drill ends here
#endif
  rawSetStr(h, AKEY_OTA_LASTRES, "rollback " NIMBUS_FW_VERSION);
  nvs_commit(h);
  nvs_close(h);
  esp_restart();   // boots the previous, untouched image
  return true;
}

// Stores this boot's attempt count; true only when it landed and reads back.
static bool storeBootAttempt(nvs_handle_t h, int32_t boots) {
  return rawSetI32(h, AKEY_OTA_BOOTS, boots) && rawGetI32(h, AKEY_OTA_BOOTS, -1) == boots;
}

void bootGuard() {
  nvs_handle_t h;
  if (nvs_open(kNs, NVS_READWRITE, &h) != ESP_OK) return;  // no NVS: nothing to guard

  if (!rawGetI32(h, AKEY_OTA_PENDING, 0)) {
    g_markedValid = true;  // nothing pending - this boot needs no validation
    g_validAtBoot = true;
    // CUM-197: clear a stale "last result". If the record names a different
    // version than the one now running, the current image arrived by some path
    // other than the OTA that wrote it (e.g. a later dev/USB flash), so showing
    // "ok v4.2.0" on a v4.3.0 device is misleading. The next OTA writes a fresh,
    // accurate result. Only touched when there is nothing pending (rollback /
    // abort paths below record their own accurate outcome).
    char lr[40] = {0};
    rawGetStr(h, AKEY_OTA_LASTRES, lr, sizeof lr);
    bool clear = nimbus::ota::lastResultStale(lr, NIMBUS_FW_VERSION);
#ifndef NIMBUS_TEST
    // A production build has no sim seam, so any HIL simulation residue
    // ("sim-arm ...") a past test-console flash left in NVS is stale and would
    // otherwise show on the owner panel (CUM-264). Cleared only in a production
    // build: a test build leaves the seam in full control of the HIL suite, which
    // clears it on teardown (simClear). An active drill never reaches here anyway
    // (it carries a pending flag and takes the branch below).
    clear = clear || nimbus::ota::isSimResult(lr);
#endif
    if (clear) {
      rawSetStr(h, AKEY_OTA_LASTRES, "");
      nvs_commit(h);
    }
    nvs_close(h);
    return;
  }

  char prev[17] = {0};
  rawGetStr(h, AKEY_OTA_PREV, prev, sizeof prev);
  if (prev[0] && strcmp(prev, runningLabel()) == 0) {
    // Still on the OLD slot: power died between the NVS-pend write and the
    // otadata flip (or the flip failed). The update never happened - disarm.
    rawSetI32(h, AKEY_OTA_PENDING, 0);
    rawSetI32(h, AKEY_OTA_BOOTS, 0);
    rawSetStr(h, AKEY_OTA_LASTRES, "aborted-preflip");
#ifdef NIMBUS_TEST
    rawSetI32(h, kSimCrashKey, 0);
#endif
    nvs_commit(h);
    nvs_close(h);
    g_markedValid = true;
    g_validAtBoot = true;   // the old, validated image is still the one running
    return;
  }

  // Fresh image, unvalidated: burn one attempt BEFORE any risky bring-up. An attempt
  // that cannot be stored (a full NVS) counts as over budget: otherwise a crash-looping
  // image would never use up its attempts and never roll back.
  int32_t boots = rawGetI32(h, AKEY_OTA_BOOTS, 0) + 1;
  const bool countStored = storeBootAttempt(h, boots);
  nvs_commit(h);

  if (nimbus::ota::rollbackOnBoot(true, (uint8_t)boots, countStored)) {
    const esp_partition_t* p =
        prev[0] ? esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                           ESP_PARTITION_SUBTYPE_ANY, prev)
                : nullptr;
    rawSetI32(h, AKEY_OTA_PENDING, 0);
    rawSetI32(h, AKEY_OTA_BOOTS, 0);
#ifdef NIMBUS_TEST
    rawSetI32(h, kSimCrashKey, 0);
#endif
    if (p && esp_ota_set_boot_partition(p) == ESP_OK) {
      rawSetStr(h, AKEY_OTA_LASTRES, "rollback " NIMBUS_FW_VERSION);
      nvs_commit(h);
      nvs_close(h);
      esp_restart();  // boots the previous, untouched image
    }
    // Previous slot unfindable (label wiped?) - nothing to flip to; keep
    // running this image rather than reboot-looping.
    rawSetStr(h, AKEY_OTA_LASTRES, "rollback-lost");
    nvs_commit(h);
    nvs_close(h);
    g_markedValid = true;
    return;
  }

#ifdef NIMBUS_TEST
  if (rawGetI32(h, kSimCrashKey, 0)) {
    // Synthetic bad image for the HIL rollback drill: die before mark-valid.
    // The NEXT boot re-enters bootGuard and burns another attempt.
    nvs_close(h);
    abort();
  }
#endif
  nvs_close(h);
  // Pending, attempts remain: run normally; tick() marks valid once healthy.
}

// ---- HTTPS GET with cross-host redirect follow ------------------------------
// GitHub release-asset URLs 302 to objects.githubusercontent.com (sometimes via
// the versioned URL first), so unlike sfx_sync's fixed-host httpsGet this one
// parses full URLs and follows Location. HTTP/1.0 + Connection: close (no
// chunked encoding); each hop is a fresh TLS connection through tlsSetup().

using ByteSink = bool (*)(const uint8_t*, size_t, void*);

static bool before(uint32_t deadline) { return (int32_t)(millis() - deadline) < 0; }

struct UrlParts {
  String host;
  uint16_t port = 443;
  String path;
};

static bool splitUrl(const String& url, UrlParts& out) {
  if (!url.startsWith("https://")) return false;
  int hostStart = 8;
  int slash = url.indexOf('/', hostStart);
  String hostPort = (slash < 0) ? url.substring(hostStart) : url.substring(hostStart, slash);
  out.path = (slash < 0) ? "/" : url.substring(slash);
  int colon = hostPort.indexOf(':');
  if (colon >= 0) {
    out.host = hostPort.substring(0, colon);
    out.port = (uint16_t)hostPort.substring(colon + 1).toInt();
    if (!out.port) return false;
  } else {
    out.host = hostPort;
    out.port = 443;
  }
  return out.host.length() > 0;
}

// One GET; if the server answers 30x, *redirect gets the Location and the call
// returns -2. Returns the final HTTP code, 0 on transport error.
static int httpsGetOnce(const UrlParts& u, ByteSink sink, void* ctx,
                        uint32_t deadline, String* redirect) {
  WiFiClientSecure client;
  tlsSetup(client);
  client.setHandshakeTimeout(12);
  client.setConnectionTimeout(15000);  // F25: real socket bound (setTimeout inert)
  bool connected = false;
  for (int a = 0; a < 2 && !connected; a++) {
    if (connectHost(client, u.host.c_str(), u.port)) { connected = true; break; }
    tlsClose(client);
    if (a < 1) vTaskDelay(pdMS_TO_TICKS(400));
  }
  if (!connected) return 0;

  String req = String("GET ") + u.path + " HTTP/1.0\r\n" +
               "Host: " + u.host + "\r\n" +
               "User-Agent: nimbus-ota/" NIMBUS_FW_VERSION "\r\n" +
               "Connection: close\r\n\r\n";
  client.print(req);

  // Status line.
  int code = 0;
  String line;
  while (before(deadline)) {
    if (client.available()) {
      char c = client.read();
      if (c == '\n') break;
      if (c != '\r') line += c;
    } else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  int sp = line.indexOf(' ');
  if (sp > 0 && (int)line.length() >= sp + 4)
    code = line.substring(sp + 1, sp + 4).toInt();

  // Headers: Location for redirects (Content-Length informational only - the
  // manifest's size field is the authoritative byte count for the firmware).
  String location;
  line = "";
  bool headersDone = false;
  while (!headersDone && before(deadline)) {
    if (client.available()) {
      char c = client.read();
      if (c == '\n') {
        if (line.length() == 0) headersDone = true;
        else {
          String low = line; low.toLowerCase();
          if (low.startsWith("location:")) {
            location = line.substring(9);
            location.trim();
          }
        }
        line = "";
      } else if (c != '\r') line += c;
    } else if (!client.connected() && !client.available()) break;
    else delay(2);
  }
  if (!headersDone) { tlsClose(client); return 0; }

  if (code >= 300 && code < 400 && location.length()) {
    tlsClose(client);
    if (redirect) {
      if (location.startsWith("https://")) *redirect = location;
      else if (location.startsWith("/"))   *redirect = "https://" + u.host + location;
      else return 0;  // relative-path redirects don't occur here; refuse
    }
    return -2;
  }

  bool sinkOk = true;
  if (code == 200 && sink) {
    uint8_t buf[1024];
    while (before(deadline)) {
      int n = client.read(buf, sizeof(buf));
      nimbus::pollwatch::beat("update download");   // the staged check/install runs on tg_poll
      if (n > 0) {
        if (!sink(buf, (size_t)n, ctx)) { sinkOk = false; break; }
      } else if (!client.connected() && !client.available()) {
        break;  // clean EOF (Connection: close)
      } else {
        delay(2);
      }
    }
  }
  tlsClose(client);
  return sinkOk ? code : 0;
}

static int httpsGetUrl(const String& url, ByteSink sink, void* ctx,
                       uint32_t timeoutMs, int maxRedirects = 4) {
  const uint32_t deadline = millis() + timeoutMs;
  String cur = url;
  for (int hop = 0; hop <= maxRedirects; hop++) {
    UrlParts u;
    if (!splitUrl(cur, u)) return 0;
    String redirect;
    int code = httpsGetOnce(u, sink, ctx, deadline, &redirect);
    if (code == -2) { cur = redirect; continue; }
    return code;
  }
  return 0;  // redirect loop
}

// ---- task-spawn gates -------------------------------------------------------
// Non-claim, non-heap gates (variant/wifi). The busy check is the atomic
// g_taskRunning claim in requestCheck/requestInstall, done BEFORE these; the heap
// leg runs LAST (routeOtaJob below), after every other gate has passed, so nothing
// is handed to the Telegram poll task for a request that would be refused anyway.
static bool spawnGates(const char** why) {
  if (!NIMBUS_OTA_VARIANT[0]) { *why = "unsupported"; return false; }
  if (WiFi.status() != WL_CONNECTED) { *why = "no-wifi"; return false; }
  *why = "";
  return true;
}

// ---- heap leg: where the OTA work runs (nimbus/ota/ota_headroom.h) ----------
// Internal heap only (the ~266 KB pool): the OTA task's 16 KB stack must be ONE
// contiguous internal block, plus free room above the TLS/lwIP danger zone.
// mbedTLS's big buffers are PSRAM-routed (main.cpp), so these floors are the
// honest cost. A loaded device (Telegram poll + cloud link) can sit just under the
// block: Lumi read intLargest 16372 against the 16384 B stack. Then the job is
// handed to the Telegram poll task, which runs it inline between its own work on
// its own stack (onPollPending / runOnPoll below, wired by main.cpp): no task is
// created, paused or restarted for it.
static nimbus::ota::OnPollSlot g_onPoll;     // the job staged for the poll task
static bool (*g_orchModeProbe)() = nullptr;
static bool (*g_pollAliveProbe)() = nullptr;
static bool g_runOnPoll = false;             // the running job runs on the poll task
static uint32_t g_pollStackBefore = 0;       // its stack high-water before that run

void setPollProbe(bool (*orchMode)(), bool (*pollAlive)()) {
  g_orchModeProbe = orchMode;
  g_pollAliveProbe = pollAlive;
}

static uint32_t freeInternal() {
  return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
static uint32_t largestInternal() {
  return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

struct SpawnCtx {
  TaskFunction_t fn;
  const char*    name;
};

static nimbus::ota::HeadroomInput headroomSnapshot(void*) {
  nimbus::ota::HeadroomInput in;
  in.freeInternal    = freeInternal();
  in.largestInternal = largestInternal();
  in.orchMode        = g_orchModeProbe && g_orchModeProbe();
  in.pollAlive       = g_pollAliveProbe && g_pollAliveProbe();
  return in;
}

static bool spawnHook(void* ctx) {
  const SpawnCtx* c = (const SpawnCtx*)ctx;
  return xTaskCreate(c->fn, c->name, nimbus::ota::kOtaTaskStackBytes, nullptr, 1, nullptr) ==
         pdPASS;
}

// The heap leg: the dedicated task when it fits, else the poll task. The caller
// holds the g_taskRunning claim and releases it on any result but Spawned and
// OnPoll (the task, or the poll task's run, releases it when the job ends).
static nimbus::ota::Route routeOtaJob(TaskFunction_t fn, nimbus::ota::OtaJob job) {
  SpawnCtx ctx{fn, nimbus::ota::otaJobName(job)};
  nimbus::ota::RouteHooks h;
  h.ctx      = &ctx;
  h.snapshot = headroomSnapshot;
  h.spawn    = spawnHook;
  const nimbus::ota::Route r = nimbus::ota::routeOtaWork(h, g_onPoll, job);
  if (r == nimbus::ota::Route::OnPoll)
    agent::alogf("ota: %s handed to the Telegram poll task (free %u largest %u)", ctx.name,
                 (unsigned)freeInternal(), (unsigned)largestInternal());
  return r;
}

// The refusal reason a route maps to, or nullptr when the job now runs (its task or
// the poll task). `spawnFailedWhy` keeps each caller's existing token for a create
// that failed after a passing gate ("low-heap" for a check, "task" for an install).
static const char* routeRefusal(nimbus::ota::Route r, const char* spawnFailedWhy) {
  switch (r) {
    case nimbus::ota::Route::Spawned:
    case nimbus::ota::Route::OnPoll:      return nullptr;
    case nimbus::ota::Route::Busy:        return "busy";
    case nimbus::ota::Route::LowMemory:   return "low-heap";
    case nimbus::ota::Route::SpawnFailed: return spawnFailedWhy;
  }
  return "low-heap";
}

// Stack high-water of the running job, logged once as it ends: the evidence a
// future stack-size change is set from (CUM-556). On the poll task the mark is that
// task's lifetime low (its turns included), so the value before the run is logged
// beside it: a lower value after means this run went deepest.
static void logRunStack(const char* name) {
  // In bytes: the Xtensa port's StackType_t is uint8_t (see telegram.cpp's tg_poll
  // stack sampler), so the FreeRTOS "words" here are bytes.
  const unsigned minFree = (unsigned)uxTaskGetStackHighWaterMark(nullptr);
  if (g_runOnPoll)
    agent::alogf("ota: %s ran on the Telegram poll task, stack min free %u B (%u B before)",
                 name, minFree, (unsigned)g_pollStackBefore);
  else
    agent::alogf("ota: %s stack min free %u B of %u", name, minFree,
                 (unsigned)nimbus::ota::kOtaTaskStackBytes);
}

// ---- manifest fetch (shared by check + install) -----------------------------

struct PsBuf {
  char*  p = nullptr;
  size_t cap = 0;
  size_t len = 0;
};
static bool psSink(const uint8_t* d, size_t n, void* ctx) {
  PsBuf* b = (PsBuf*)ctx;
  if (b->len + n > b->cap) return false;  // oversized manifest - refuse
  memcpy(b->p + b->len, d, n);
  b->len += n;
  return true;
}

static const size_t kManifestCap = 8 * 1024;

static bool verifySignature(const nimbus::ota::ManifestInfo& m);  // fwd
#if NIMBUS_PRICE_FILE
static void pricesAfterCheck();                                    // fwd (E2-PRC2)
#endif  // NIMBUS_PRICE_FILE

// A ManifestInfo (about 1.1 KB) lives in PSRAM, never on the stack: a check can run
// inline on the Telegram poll task, whose margin is a few hundred bytes.
struct ManifestFree {
  void operator()(nimbus::ota::ManifestInfo* p) const {
    p->~ManifestInfo();
    heap_caps_free(p);
  }
};
using ManifestPtr = std::unique_ptr<nimbus::ota::ManifestInfo, ManifestFree>;
static ManifestPtr newManifest() {
  void* p = heap_caps_malloc(sizeof(nimbus::ota::ManifestInfo), MALLOC_CAP_SPIRAM);
  if (!p) p = heap_caps_malloc(sizeof(nimbus::ota::ManifestInfo), MALLOC_CAP_8BIT);
  return ManifestPtr(p ? new (p) nimbus::ota::ManifestInfo() : nullptr);
}

// Fetch + parse + AUTHENTICATE one manifest into out. Returns nullptr on success,
// else a static reason ("fetch"/"no-release"/"schema"/"variant"/"holdHeads"/
// "sig-fail"/...). *reached = any HTTP status came back.
static const char* fetchOne(const char* url, nimbus::ota::ManifestInfo& out, bool* reached) {
  // E2-Z65: no release type at all (a stored type of the wrong family): no image, settled, before any fetch.
  if (const char* refused = nimbus::ota::typeRefusal(otaVariant())) return refused;
  PsBuf b;
  b.p = (char*)heap_caps_malloc(kManifestCap, MALLOC_CAP_SPIRAM);
  if (!b.p) b.p = (char*)malloc(kManifestCap);
  if (!b.p) return "alloc";
  b.cap = kManifestCap;
  std::unique_ptr<char, decltype(&free)> guard(b.p, &free);

  const int code = httpsGetUrl(url, psSink, &b, 30000);
  *reached = (code > 0);   // any HTTP status back == server reached
  // 404 = no release / no manifest asset published yet - NOT an error, just
  // "nothing to update" (the common state before the first release exists). A
  // real transport failure (0) or 5xx stays an error worth retrying/surfacing.
  if (code == 404) return "no-release";
  if (code != 200 || b.len == 0) return "fetch";

  const char* err = nullptr;
  if (!nimbus::ota::parseManifest(b.p, b.len, otaVariant(), out, &err))
    return err ? err : "schema";
  if (!verifySignature(out)) return "sig-fail";
  return nullptr;
}

// The channel file (/data/ota_channel.txt). Missing, unmounted, unreadable, too long
// or any text but "candidate": the stable channel.
static nimbus::ota::Channel readChannelFile() {
  if (!LittleFS.exists(nimbus::ota::kChannelPath)) return nimbus::ota::Channel::Stable;
  File f = LittleFS.open(nimbus::ota::kChannelPath, "r");
  if (!f) return nimbus::ota::Channel::Stable;
  char t[32];
  const size_t size = f.size();
  const size_t n = size <= sizeof t ? f.read((uint8_t*)t, sizeof t) : 0;
  f.close();
  return n == size ? nimbus::ota::parseChannel(t, n) : nimbus::ota::Channel::Stable;
}
static bool writeChannelFile(const char* text, size_t n) {
  File f = LittleFS.open(nimbus::ota::kChannelPath, "w");
  if (!f) return false;
  const bool ok = f.write((const uint8_t*)text, n) == n;
  f.close();
  return ok;
}
static bool removeChannelFile() {
  return !LittleFS.exists(nimbus::ota::kChannelPath) || LittleFS.remove(nimbus::ota::kChannelPath);
}
static const nimbus::ota::ChannelFile kChannelFile{&writeChannelFile, &removeChannelFile, &readChannelFile};
// RB-OTA2: set when a switch could not clear the file; the stable channel holds until
// the next successful set (nimbus/ota/ota_channel.h, fail closed).
static std::atomic<bool> g_stableLatch{false};
static nimbus::ota::Channel readChannel() {
  return nimbus::ota::channelInForce(kChannelFile, g_stableLatch.load());
}

// On the candidate channel: the candidate manifest beside the stable one, or a reason
// it is not used (logged; it never blocks the stable manifest).
static const char* fetchCandidate(nimbus::ota::ManifestInfo& out) {
  std::unique_ptr<char[]> url(new (std::nothrow) char[256]);
  if (!url) return "alloc";
  if (!nimbus::ota::candidateUrl(manifestUrl(), url.get(), 256)) return "url";
  bool reached = false;
  const char* err = fetchOne(url.get(), out, &reached);
  g_lastCheckReached = g_lastCheckReached || reached;
  return err;
}

// Fetch the stable manifest (and on the candidate channel the candidate one) and keep
// the one pickManifest chooses in g_manifest. Returns nullptr on success, else the
// stable manifest's reason. Caller holds the arbiter slot. The ECDSA check runs on
// each manifest HERE (over its signed version+variant+sha) so an unauthentic manifest
// can never drive "available"/the owner notification/auto-install - not just the
// final install (closes the spoofed-notification + downgrade-arming gap). The
// download's actual sha is separately checked against this signed sha at install.
static const char* fetchManifest() {
  ManifestPtr st = newManifest();
  if (!st) return "alloc";
  const char* err = fetchOne(manifestUrl(), *st, &g_lastCheckReached);

  ManifestPtr cand;
  const char* candErr = "stable channel";
  const bool onCandidate = readChannel() == nimbus::ota::Channel::Candidate;
  if (onCandidate) {
    cand = newManifest();
    candErr = cand ? fetchCandidate(*cand) : "alloc";
    if (candErr) agent::alogf("ota: candidate manifest not used (%s)", candErr);
  }
  const nimbus::ota::Pick pick = nimbus::ota::pickManifest(
      err == nullptr, st->version, candErr == nullptr, cand ? cand->version : "");
  const char* why = nullptr;
  if (pick == nimbus::ota::Pick::None) {   // E2-Z65: the candidate's network failure stays an error
    why = nimbus::ota::noPickReason(err, candErr, onCandidate);
  } else {
    g_manifest = (pick == nimbus::ota::Pick::Candidate) ? *cand : *st;
    g_haveManifest = true;
  }
#if NIMBUS_PRICE_FILE
  // E2-PRC2: the stable manifest's price entry, whatever the firmware verdict (prices ride it only).
  g_manifest.prices = st->prices;
#endif  // NIMBUS_PRICE_FILE
  return why;
}

// ---- head hold (RB-OTA1) ----------------------------------------------------
// The heads this device may answer a turn with: the resolved head, then every
// provider holding a key (a superset of the failover order, the priority list and
// the router fallback), each with the model it runs. True, with the first held
// (host, model), when g_manifest holds any of them. An unresolved head is held.
// The line this image runs (lane E2-FLIP): a hold that guards against moving onto it does not apply.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static constexpr char kRunningLine[] = "e2";
#else
static constexpr char kRunningLine[] = "e1";
#endif
static bool heldNow(String& host, String& model) {
  if (!g_manifest.holdCount || !nimbus::ota::holdApplies(g_manifest, kRunningLine)) return false;
  static const char* const kHosts[] = {"anthropic", "openai", "mistral", "zai", "cumulo", "custom"};
  host = agent::store::resolvedOrchHost();
  model = host.length() ? agent::store::orchModel(host) : String();
  if (nimbus::ota::headHeld(g_manifest, host.c_str(), model.c_str())) return true;
  for (const char* h : kHosts) {
    if (!agent::store::providerHasKey(h)) continue;
    host = h;
    model = agent::store::orchModel(host);
    if (nimbus::ota::headHeld(g_manifest, host.c_str(), model.c_str())) return true;
  }
  host = model = String();
  return false;
}

// One owner line for a held release (nimbus::ota::holdNotice), on the heap.
static void fireHeld(const String& host, const String& model) {
  std::unique_ptr<char[]> line(new (std::nothrow) char[384]);
  if (!line) return;
  if (nimbus::ota::holdNotice(line.get(), 384, g_manifest.version, host.c_str(), model.c_str(),
                              agent::store::otaAutoUpdate()))
    fireEvent(EvHeld, g_manifest.version, line.get());
  else   // never lose the version's one notice (the latch is already claimed)
    fireEvent(EvAvailable, g_manifest.version, g_manifest.notes);
}

// One owner line for a release that can't install over Wi-Fi on this version.
static void fireBlocked() {
  std::unique_ptr<char[]> line(new (std::nothrow) char[384]);
  if (!line) return;
  if (nimbus::ota::minVersionNotice(line.get(), 384, g_manifest.version))
    fireEvent(EvBlocked, g_manifest.version, line.get());
}

// ---- check task -------------------------------------------------------------

static void finishCheck() {
  using nimbus::ota::Eligibility;
  Eligibility e = nimbus::ota::eligibility(NIMBUS_FW_VERSION, g_manifest);
  g_latestVersion = g_manifest.version;
  g_latestNotes = g_manifest.notes;
  g_held = false;
  if (e == Eligibility::Newer || e == Eligibility::BlockedMinVersion) {
    g_state = State::Available;
    String heldHost, heldModel;
    g_held = heldNow(heldHost, heldModel);
    if (g_held)
      agent::alogf("ota: %s held for %s %s: no automatic install", g_manifest.version,
                   heldHost.length() ? heldHost.c_str() : "?",
                   heldModel.length() ? heldModel.c_str() : "?");
    // Owner notify (Telegram in Orch mode), once per version: the stored marker, and a
    // per-boot latch so a marker write the settings storage refused cannot re-send the
    // notice at every check (write_pacing.h).
    static nimbus::store::NoticeLatch s_notified;
    const std::string latest(g_latestVersion.c_str());
    if (s_notified.claim(latest, std::string(agent::store::otaNotifiedVersion().c_str()))) {
      (void)agent::store::setOtaNotifiedVersion(g_latestVersion);   // the latch covers a refusal
      // A release this version can't install over Wi-Fi (its minimum version is above this one)
      // says so: both ways to install would be refused (third read, copyc3-1). A held release
      // sends its one hold line in place of the "available" notice.
      if (e == Eligibility::BlockedMinVersion) fireBlocked();
      else if (g_held) fireHeld(heldHost, heldModel);
      else fireEvent(EvAvailable, g_manifest.version, g_manifest.notes);
    }
  } else {
    g_state = State::UpToDate;
  }
}

// The check itself. Runs on the dedicated otacheck task or inline on the Telegram
// poll task (runOnPoll); the caller releases the claim when it returns.
static void checkRun() {
  nimbus::heapwatch::Scope updating(nimbus::heapwatch::kOta);
  g_state = State::Checking;
  g_lastCheckReached = false;   // set true iff fetchManifest reaches the server
  g_held = false;               // finishCheck sets it again for a held release
  const char* err = "arbiter";
  if (agent::arbiter::acquireWork(10000)) {
    err = fetchManifest();
#if NIMBUS_PRICE_FILE
    pricesAfterCheck();   // E2-PRC2: inside the same work slot; a price problem never changes the check's verdict
#endif  // NIMBUS_PRICE_FILE
    agent::arbiter::releaseWork();
  }
  g_settle = nimbus::ota::settleOf(err);
  if (g_settle == nimbus::ota::CheckSettle::NoRelease || g_settle == nimbus::ota::CheckSettle::NoImage) {
    // no-release: nothing published yet. variant: this device TYPE has no image
    // in the typed manifest (untyped/e-ink, or a family with no build). Both mean
    // "no update for this device" - a settled state, never a scary Error. E2-Z65: what an
    // earlier check saw (a candidate's version) is cleared, so the seen release always
    // describes this check.
    g_latestVersion = String();
    g_latestNotes = String();
    g_haveManifest = false;
    g_state = State::UpToDate;
  } else if (err) {
    setLastError(err, /*install=*/false);
    g_state = State::Error;
  } else {
    finishCheck();
  }
}

static void checkTask(void*) {
  checkRun();
  logRunStack("otacheck");
  g_taskRunning = false;
  nimbus::sysreap::endThisTask();   // E2-M1: the loop deletes it, never IDLE0 (crash c1efeadf)
}

bool requestCheck(const char** whyOut) {
  const char* why = "";
  bool expected = false;
  if (!g_taskRunning.compare_exchange_strong(expected, true)) {
    if (whyOut) *whyOut = "busy";   // an OTA task is already running (single-flight)
    return false;
  }
  if (!spawnGates(&why)) {          // "unsupported" / "no-wifi"
    g_taskRunning = false;
    if (whyOut) *whyOut = why;
    return false;
  }
  if (!nimbus::ota::canCheck(g_state)) {   // a check/install is mid-flight
    g_taskRunning = false;
    if (whyOut) *whyOut = "in-progress";
    return false;
  }
  // Reflect the check the instant it is accepted, BEFORE the task is scheduled,
  // so a client that polls /api/state right after the 202 can never read the
  // PREVIOUS settled result (up-to-date / available) as this check's verdict
  // (CUM-249). checkTask re-affirms Checking when it runs; both are idempotent.
  const State prevState = g_state;
  g_state = State::Checking;
  const char* refused =
      routeRefusal(routeOtaJob(checkTask, nimbus::ota::OtaJob::Check), "low-heap");
  if (refused) {
    g_state = prevState;   // nothing will run - do not strand a Checking state
    g_taskRunning = false;
    if (whyOut) *whyOut = refused;
    return false;
  }
  if (whyOut) *whyOut = "";
  return true;
}

// ---- install task -----------------------------------------------------------

struct DlCtx {
  mbedtls_sha256_context sha;
  size_t bytes = 0;
  size_t total = 0;
  bool   writeFail = false;
};

static bool dlSink(const uint8_t* d, size_t n, void* ctx) {
  DlCtx* c = (DlCtx*)ctx;
  if (Update.write((uint8_t*)d, n) != n) { c->writeFail = true; return false; }
  mbedtls_sha256_update(&c->sha, d, n);
  c->bytes += n;
  if (c->total) {
    int pct = (int)((uint64_t)c->bytes * 100 / c->total);
    g_progressPct = pct > 100 ? 100 : pct;
  }
  return true;
}

// Verify the ECDSA signature over the canonical message against the trust
// anchors (include/ota_pubkey.h). mbedTLS's allocations ride the PSRAM-backed
// allocator main.cpp installs.
// The one ECDSA check (firmware manifest and price file): `sig` over `msg` against any anchor.
// Its mbedtls result: 0 when an anchor verifies; else, when any anchor's check could not run (no memory, a key
// that would not load: nimbus::orch::sigVerdictOf), that code, so a caller can tell it from a signature that
// does not verify (E2-PRC2, review finding 2).
static int verifyRc(const char* msg, size_t n, const uint8_t* sig, size_t sigLen) {
  uint8_t hash[32];
  mbedtls_sha256((const unsigned char*)msg, n, hash, 0);
  int worst = MBEDTLS_ERR_ECP_VERIFY_FAILED;
  for (int i = 0; i < kOtaPubKeyCount; i++) {
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int rc = mbedtls_pk_parse_public_key(&pk, (const uint8_t*)kOtaPubKeys[i],
                                         strlen(kOtaPubKeys[i]) + 1);
    if (rc == 0)
      rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, sigLen);
    mbedtls_pk_free(&pk);
    if (rc == 0) return 0;
    if (nimbus::orch::sigVerdictOf(rc) == nimbus::orch::SigVerdict::Unavailable) worst = rc;
  }
  return worst;
}
static_assert(MBEDTLS_ERR_ECP_VERIFY_FAILED == nimbus::orch::kMbedEcpVerifyFailed, "price_file.h's mbedtls codes");
static_assert(MBEDTLS_ERR_ECP_SIG_LEN_MISMATCH == nimbus::orch::kMbedEcpSigLenMismatch, "price_file.h's mbedtls codes");
static_assert(MBEDTLS_ERR_PK_SIG_LEN_MISMATCH == nimbus::orch::kMbedPkSigLenMismatch, "price_file.h's mbedtls codes");
static_assert(MBEDTLS_ERR_ECP_BAD_INPUT_DATA == nimbus::orch::kMbedEcpBadInput, "price_file.h's mbedtls codes");

static bool verifySignature(const nimbus::ota::ManifestInfo& m) {
  char msg[192];
  size_t n = nimbus::ota::buildSigMessage(msg, sizeof msg, m.version,
                                          otaVariant(), m.v.shaHex);
  return n && verifyRc(msg, n, m.v.sig, m.v.sigLen) == 0;
}

#if NIMBUS_PRICE_FILE
// ---- the price file (lane E2-PRC2, nimbus/orch/price_file.h) -------------------
// The stable manifest names the file; it is fetched beside it only when its date is newer than the file held,
// at most once per date per day, inside the check's work slot (no task of its own). One acceptance path
// (acceptStoredPrices: sha256, signature, document, date) for a fetched file and for the stored one at load, so
// a file corrupted or changed on flash never becomes a price. Accepted: written atomically to /data/prices.txt,
// then put in force (two PSRAM buffers: a reader never sees the one being filled). Any failure keeps the last
// good file and says why on the status line.
using nimbus::orch::PriceFile;
static PriceFile* g_prices[2] = {nullptr, nullptr};
static nimbus::orch::PriceTry g_priceTry;
static const char* g_priceRefusal = nullptr;   // a static reason, for the status line
static constexpr size_t kPriceStoredCap = nimbus::orch::kPriceStoredCap;

static void priceSha256(const uint8_t* d, size_t n, uint8_t out[32]) { mbedtls_sha256(d, n, out, 0); }

// One PSRAM block for a load or a fetch: the stored form, then the URL and the sink (never on the frame: a check
// may run on the poll task, across a handshake).
struct PriceBlock {
  char  blob[kPriceStoredCap];
  char  url[256];
  PsBuf b;
};
using PriceBlockPtr = std::unique_ptr<PriceBlock, decltype(&heap_caps_free)>;
static PriceBlockPtr priceBlock() {
  return PriceBlockPtr((PriceBlock*)nimbus::psramOrInternalCalloc(sizeof(PriceBlock)), &heap_caps_free);
}
static nimbus::orch::SigVerdict priceVerify(const char* msg, size_t n, const char* sigB64) {
  uint8_t sig[nimbus::ota::kMaxSigLen];
  const size_t len = nimbus::ota::decodeB64(sigB64, sig, sizeof sig);
  return len < 8 ? nimbus::orch::SigVerdict::Bad : nimbus::orch::sigVerdictOf(verifyRc(msg, n, sig, len));
}

// Accept the stored form in `blob` into the buffer not in force; on success it is written (when `store`) and
// put in force. nullptr, or the reason (also kept for the status line and logged).
// `announced` (the fetch path): the manifest's date; the document's own date must equal it and be newer than the file
// held (nimbus::orch::fetchedDateProblem), and the accepted file is written. nullptr: the stored file at load.
static const char* acceptPrices(const char* blob, size_t len, const char* announced) {
  const PriceFile* active = nimbus::orch::activePriceFile();
  const int i = (active && active == g_prices[0]) ? 1 : 0;
  if (!g_prices[i]) {
    void* mem = nimbus::psramOrInternalCalloc(sizeof(PriceFile));
    g_prices[i] = mem ? new (mem) PriceFile() : nullptr;
  }
  static const nimbus::orch::PriceCrypto kCrypto{&priceSha256, &priceVerify};
  const char* err = g_prices[i] ? nimbus::orch::acceptStoredPrices(blob, len, kCrypto, *g_prices[i])
                                : nimbus::orch::kPriceCheckUnavailable;
  if (!err && announced) err = nimbus::orch::fetchedDateProblem(g_prices[i]->date, active ? active->date : "", announced);
  if (!err && announced && !agent::writeFileAtomic(nimbus::orch::kPriceFilePath, blob, len, "prices"))
    err = "flash-write";
  g_priceRefusal = err;
  if (!err) nimbus::orch::setActivePriceFile(g_prices[i]);
  agent::alogf("prices: file %s (%s)", err ? "refused" : "in force", err ? err : g_prices[i]->date);
  return err;
}

// The stored file, checked again in full before it prices anything: at the poll task's start (readStoredPrices), else at
// an update check (the check's own task or the poll task, inside its work slot; never the main loop, never a turn).
// nimbus::orch::priceLoadVerdict decides: only a content failure after a complete read deletes it; a file that would not
// open or read, no memory, or a signature check that could not run keep it, and the next check tries again (the built-in
// rows meanwhile). True when the state is known (no file, or the file in force, or a bad one deleted): only then may a check fetch.
static bool loadStoredPrices() {
  using nimbus::orch::PriceLoad;
  if (!LittleFS.exists(nimbus::orch::kPriceFilePath)) return true;   // no file (a fresh device): no open error
  File f = LittleFS.open(nimbus::orch::kPriceFilePath, "r");
  PriceBlockPtr x = priceBlock();
  const bool opened = f && x;
  const size_t size = opened ? f.size() : 0;
  const size_t got = (opened && size <= kPriceStoredCap) ? f.read((uint8_t*)x->blob, size) : 0;
  if (f) f.close();
  const bool complete = opened && size <= kPriceStoredCap && got == size;
  const char* err = complete ? acceptPrices(x->blob, size, nullptr) : nullptr;
  const PriceLoad v = nimbus::orch::priceLoadVerdict(opened, size, complete ? got : size + 1, err);
  if (v == PriceLoad::InForce) return true;
  if (v == PriceLoad::Delete) {
    g_priceRefusal = err ? err : "stored";
    LittleFS.remove(nimbus::orch::kPriceFilePath);
    return true;
  }
  if (!err) g_priceRefusal = nimbus::orch::kPriceUnreadable;
  return false;
}

// After a check (its work slot held): fetch the file the stable manifest announced, beside the manifest, when
// it is newer than the file held and was not tried today, into the stored form (signed message, signature,
// document) and accept it. Any failure keeps the file in force.
// Fetch the announced file beside the manifest into the stored form and accept it (the fetch's date rule included).
static void fetchPrices(const nimbus::ota::PricesRef& ref) {
  PriceBlockPtr x = priceBlock();
  PsBuf* b = x ? &x->b : nullptr;
  if (b) {
    b->p = x->blob;
    b->len = nimbus::orch::storedPricesHeader(b->p, kPriceStoredCap, ref.sig);
    b->cap = b->len + ref.size;   // the announced size: a longer body is refused while it streams
  }
  const bool ok = b && b->len &&
                  nimbus::ota::siblingUrl(manifestUrl(), nimbus::orch::kPriceFileName, x->url, sizeof x->url) &&
                  httpsGetUrl(x->url, psSink, b, 30000) == 200;
  if (ok) acceptPrices(b->p, b->len, ref.date);
  else g_priceRefusal = "fetch";
  logRunStack("prices");   // the fetch's stack low-water mark (BOARD STEPS: the poll task's floor)
}

static void pricesAfterCheck() {
  // Until a file is in force, every check reads the stored one again (a state not known is never latched); a stored
  // file that cannot be read three checks in a row may be replaced by a verified, announced one (it heals).
  static uint8_t s_loadFails = 0;
  if (!agent::flashMounted()) return;
  const bool known = nimbus::orch::activePriceFile() || loadStoredPrices();
  if (known) nimbus::orch::setPricesKnown();
  s_loadFails = known ? 0 : (uint8_t)(s_loadFails < 255 ? s_loadFails + 1 : 255);
  const nimbus::ota::PricesRef& ref = g_manifest.prices;
  const PriceFile* held = nimbus::orch::activePriceFile();
  const uint32_t now = millis();
  if (ref.err) g_priceRefusal = ref.err;   // a dropped manifest entry: the status line says why
  if (!nimbus::orch::pricesMayFetch(known, s_loadFails) || !ref.present ||
      !nimbus::orch::priceFetchDue(ref.date, held ? held->date : "", g_priceTry, now))
    return;
  memcpy(g_priceTry.date, ref.date, sizeof g_priceTry.date);
  g_priceTry.atMs = now;
  fetchPrices(ref);
}

void readStoredPrices() {
  bool idle = false;   // the claim every check and install takes: one reader of the file at a time
  if (nimbus::orch::activePriceFile() || !agent::flashMounted() || !g_taskRunning.compare_exchange_strong(idle, true)) return;
  if (loadStoredPrices()) nimbus::orch::setPricesKnown();
  g_taskRunning = false;
}

String pricesStatus() {
  std::unique_ptr<char[]> line(new (std::nothrow) char[640]);
  if (!line) return String();
  return nimbus::orch::priceStatusLine(line.get(), 640, nimbus::orch::activePriceFile(), g_priceRefusal)
             ? String(line.get())
             : String();
}
#endif  // NIMBUS_PRICE_FILE

static bool g_installDry = false;
static bool g_installForce = false;

// The store side of the arm-before-flip sequencer (nimbus::usbfw::commitInstall),
// shared by the cloud and the USB installs. Every setter reports whether it landed and
// readGuard reads the three guard keys back, so an install on a full NVS refuses with
// storage_full instead of flipping to an image that could not roll back.
static nimbus::usbfw::CommitHooks storeCommitHooks(bool withNotes) {
  nimbus::usbfw::CommitHooks h;
  h.setPrevSlot   = [](void*, const char* v) { return agent::store::setOtaPrevSlot(v); };
  h.setBootCount  = [](void*, int v) { return agent::store::setOtaBootCount(v); };
  h.setPending    = [](void*, int v) { return agent::store::setOtaPending(v); };
  h.setLastResult = [](void*, const char* v) { return agent::store::setOtaLastResult(v); };
  if (withNotes)
    h.setPendingNotes = [](void*, const char* v) { return agent::store::setOtaPendingNotes(v); };
  h.readGuard = [](void*, char* prev, size_t cap, int* boots, int* pend) {
    snprintf(prev, cap, "%s", agent::store::otaPrevSlot().c_str());
    *boots = agent::store::otaBootCount();
    *pend = agent::store::otaPending();
  };
  h.endFlip = [](void*) -> bool { return Update.end(); };
  return h;
}

static void failInstall(const char* why) {
  if (Update.isRunning()) Update.abort();
  g_progressPct = -1;
  setLastError(why, /*install=*/true);
  g_state = State::Error;
  (void)agent::store::setOtaLastResult(String(why) + " " +
                                 (g_haveManifest ? g_manifest.version : "?"));
  // A test run's failure names itself ("dry"), so the owner's timeline gets no "didn't install" row
  // for an install nobody started (review copyc2-7).
  fireEvent(EvInstallFail, why, g_installDry ? "dry" : (g_haveManifest ? g_manifest.version : ""));
}

// Arms the guard, reads it back and flips, through the shared sequencer. Returns
// nullptr once the image is flipped, else the failure to report: storage_full when the
// guard did not read back, "commit" when the flip failed (either way the guard is
// disarmed and the old image keeps running).
static const char* commitAndFlip() {
  // The release notes ride ACROSS the reboot this install causes - the RAM copy
  // (g_latestNotes) dies with it, and post-update is exactly when the owner (and the
  // model) ask "what changed?". Consumed + cleared at EvValidated.
  const String result = String("installing ") + g_manifest.version;
  const String notes = String(g_manifest.version) + "|" + g_manifest.notes;
  const nimbus::usbfw::CommitResult cr = nimbus::usbfw::commitInstall(
      storeCommitHooks(true), runningLabel(), result.c_str(), notes.c_str());
  if (cr == nimbus::usbfw::CommitResult::Flipped) return nullptr;
  return cr == nimbus::usbfw::CommitResult::StorageFull ? nimbus::ota::kStorageFullRefusal
                                                        : "commit";
}

// The automatic install's hold re-check on the re-fetched manifest: true (the release
// shown, the state back to Available) when a head is held now.
static bool autoInstallHeld() {
  String heldHost, heldModel;
  if (!heldNow(heldHost, heldModel)) return false;
  g_held = true;
  g_latestVersion = g_manifest.version;   // the re-fetched release is the one shown
  g_latestNotes = g_manifest.notes;
  g_state = State::Available;
  agent::alogf("ota: automatic install of %s held for %s %s", g_manifest.version,
               heldHost.length() ? heldHost.c_str() : "?",
               heldModel.length() ? heldModel.c_str() : "?");
  return true;
}

// The install itself. Runs on the dedicated otainstall task or inline on the
// Telegram poll task (runOnPoll); the caller releases the claim when it returns. A
// committed install never returns: it restarts the device holding the claim.
static void installRun() {
  nimbus::heapwatch::Scope updating(nimbus::heapwatch::kOta);
  // An automatic install announces its start only once the hold re-check passed, so a
  // held one leaves no start without an end on the timeline.
  if (!g_installAuto) fireEvent(EvInstallStart, g_installDry ? "dry" : "real", "");
  g_state = State::Checking;

  const char* err = "arbiter";
  if (!agent::arbiter::acquireWork(10000)) {
    failInstall("arbiter");
    return;
  }

  // Freshness: re-fetch the manifest so a just-published release supersedes a
  // stale Available state, then stream the binary into the inactive slot.
  err = fetchManifest();
  if (err) {
    agent::arbiter::releaseWork();
    failInstall(err);
    return;
  }

  // Re-assert eligibility on the RE-FETCHED manifest for non-force installs.
  // Without this a MITM could swap the just-approved release for an authentically
  // -signed OLDER one between check and install (both pass sha+sig) to force a
  // downgrade - the "auto == strictly newer" guarantee must hold on the manifest
  // we actually install, not the one the check saw. force (authenticated web UI)
  // still allows an explicit downgrade.
  if (!g_installForce &&
      !nimbus::ota::autoEligible(
          nimbus::ota::eligibility(NIMBUS_FW_VERSION, g_manifest))) {
    agent::arbiter::releaseWork();
    failInstall("not-newer");
    return;
  }
  // The automatic install re-checks the hold on the RE-FETCHED manifest and the heads
  // as they are now: a hold published, or a head switched, since the check stops it
  // here. Nothing is written; the current image keeps running and stays Available.
  if (g_installAuto) {
    if (autoInstallHeld()) {
      agent::arbiter::releaseWork();
      return;
    }
    fireEvent(EvInstallStart, "real", "");
  }

  g_state = State::Downloading;
  g_progressPct = 0;

  DlCtx ctx;
  ctx.total = g_manifest.v.size;
  mbedtls_sha256_init(&ctx.sha);
  mbedtls_sha256_starts(&ctx.sha, 0);

  bool ok = Update.begin(g_manifest.v.size, U_FLASH);
  int code = 0;
  if (ok) {
    // ~3 MB at WiFi pace: allow up to 8 minutes before declaring a stall.
    code = httpsGetUrl(String(g_manifest.v.url), dlSink, &ctx, 480000);
  }
  agent::arbiter::releaseWork();

  uint8_t digest[32];
  mbedtls_sha256_finish(&ctx.sha, digest);
  mbedtls_sha256_free(&ctx.sha);

  // A missing slot, a flash fault, a short (truncated) or overlong body, or a sha
  // mismatch each fail here, before the flip: the current image keeps running.
  g_state = State::Verifying;
  nimbus::ota::DownloadOutcome dl;
  dl.slotOpened  = ok;
  dl.writeFailed = ctx.writeFail;
  dl.httpCode    = code;
  dl.bytes       = (uint32_t)ctx.bytes;
  dl.expected    = g_manifest.v.size;
  dl.shaMatches  = memcmp(digest, g_manifest.v.sha256, 32) == 0;
  if (const char* why = nimbus::ota::downloadVerdict(dl)) {
    failInstall(why);
    return;
  }
  if (!verifySignature(g_manifest)) {
    failInstall("sig-fail");
    return;
  }

  if (g_installDry) {
    Update.abort();
    g_progressPct = -1;
    (void)agent::store::setOtaLastResult(String("dryrun ok ") + g_manifest.version);
    g_state = State::Available;  // verified - still installable for real
    return;
  }

  // COMMIT ORDER (do not reorder - the rollback guard depends on it), through the
  // shared sequencer (nimbus::usbfw::commitInstall, host-tested):
  // 1. arm the NVS guard while still running the OLD image, and read it back;
  // 2. Update.end(true) validates the image header and flips otadata;
  // 3. restart. Power loss after (1) but before (2) is the "aborted-preflip"
  // path bootGuard disarms; after (2) the guard is already armed. A guard that did
  // not read back (a full NVS) never flips: storage_full, still on the old image.
  if (const char* why = commitAndFlip()) {
    failInstall(why);   // aborts the open Update; the old image keeps running
    return;
  }

  g_state = State::ReadyToReboot;
  g_progressPct = 100;
  logRunStack("otainstall");   // the last chance: the restart below never returns
  fireEvent(EvRebooting, g_manifest.version, "");
  // Give the main loop time to paint the e-ink "restarting" frame (~2.2 s panel).
  vTaskDelay(pdMS_TO_TICKS(3500));
  esp_restart();
}

static void installTask(void*) {
  installRun();   // returns only when the install failed or a dry run finished
  logRunStack("otainstall");
  g_taskRunning = false;
  nimbus::sysreap::endThisTask();   // E2-M1: the loop deletes it, never IDLE0 (crash c1efeadf)
}

// The battery gate alone (lane E2-REP4: the way back's forced install applies it too).
static const char* powerRefusal() {
  nimbus::ota::IdleSnapshot snap;
  if (!g_idleProvider || !g_idleProvider(snap)) return nullptr;
  nimbus::ota::InstallGateInput gi;
  gi.battMonEnabled  = snap.battMonEnabled;
  gi.onExternalPower = snap.onExternalPower;
  gi.battPct         = snap.battPct;
  gi.healthPct       = snap.healthPct;
  const nimbus::ota::InstallGate g = nimbus::ota::installGate(gi);
  return g != nimbus::ota::InstallGate::Allowed ? nimbus::ota::installGateStr(g) : nullptr;  // need-power
}

// The refusals force skips: not strictly newer (or below minVersion), and the battery
// gate (manual path): an interrupted write on a dying pack can brick a slot. force
// bypasses it - that is the "Install anyway, I am charging" escape hatch the UI
// offers, since the board has no VBUS sense. The health ESTIMATE never blocks
// (healthAdvisory() only adds a note to the answer). nullptr = no refusal.
static const char* unforcedRefusal(bool force) {
  if (force) return nullptr;
  if (g_haveManifest) {
    using nimbus::ota::Eligibility;
    const Eligibility e = nimbus::ota::eligibility(NIMBUS_FW_VERSION, g_manifest);
    if (e != Eligibility::Newer)
      return (e == Eligibility::BlockedMinVersion) ? "min-version" : "not-newer";
  }
  return powerRefusal();
}

bool installNeedsPower() { return powerRefusal() != nullptr; }

static bool requestInstallImpl(bool dryRun, bool force, bool autoPath, const char** whyOut) {
  // Atomic single-flight claim FIRST, so a web-UI install and the main-loop
  // auto-install can't both pass the gates and both write the OTA slot. Release
  // it on every refusal path below.
  bool expected = false;
  if (!g_taskRunning.compare_exchange_strong(expected, true)) {
    if (whyOut) *whyOut = "busy";
    return false;
  }
  auto refuse = [&](const char* w) { if (whyOut) *whyOut = w; g_taskRunning = false; return false; };
  const char* why;
  if (!spawnGates(&why)) return refuse(why);   // "unsupported" / "no-wifi"
  if (!nimbus::ota::canInstall(g_state)) {
    // force allows Same/Older/minVersion-blocked installs, but only from a
    // settled state with a manifest already seen (check first).
    if (!(force && g_haveManifest &&
          (g_state == State::UpToDate || g_state == State::Available)))
      return refuse("not-available");
  }
  if (const char* why = unforcedRefusal(force)) return refuse(why);
  // The automatic path never starts a held release (installRun re-checks it).
  if (autoPath && g_held) return refuse("held");
  g_installDry = dryRun;
  g_installForce = force;
  g_installAuto = autoPath;
  // The heap leg last: nothing is handed to the poll task for an install refused
  // above. The install shows as under way BEFORE it is handed over (the run
  // re-affirms it), so the page offers no second Install while a staged one waits,
  // and no write here can land after a fast-failing run has already settled it.
  const State prevState = g_state;
  g_state = State::Checking;
  const char* refused =
      routeRefusal(routeOtaJob(installTask, nimbus::ota::OtaJob::Install), "task");
  if (refused) {
    g_state = prevState;   // nothing will run - do not strand a Checking state
    return refuse(refused);
  }
  if (whyOut) *whyOut = "";
  return true;
}

bool requestInstall(bool dryRun, bool force, const char** whyOut) {
  return requestInstallImpl(dryRun, force, /*autoPath=*/false, whyOut);
}

// ---- the job staged for the Telegram poll task ------------------------------
// A check or install whose own task did not fit runs here, inline on the poll task.
// The poll loop calls runOnPoll at its loop top (telegram.cpp pollTask, through
// telegram::setStagedWork), where every turn, job dispatch and reply send of the
// previous cycle has returned. So it never runs inside a turn or a helper dispatch,
// and the poll task holds no TLS work slot then: every acquireWork it can reach is
// released before that function returns. The run's own acquireWork(10000) therefore
// waits only on OTHER tasks, exactly as the dedicated task's did, and can never wait
// on itself.

bool onPollPending() { return g_onPoll.pending(); }
nimbus::ota::OtaJob pollJob() { return g_onPoll.job(); }

// A job staged for a poll task that is gone can never run (only the factory reset
// joins that task, and a reset whose erase fails keeps the device up without it).
// Drop it, in the same order a run ends (slot, then claim), so its claim does not
// refuse every later request, USB updates included. Main loop (tick) only; a job
// the poll task already took is never dropped.
static void dropStrandedJob() {
  if (!g_onPoll.pending() || (g_pollAliveProbe && g_pollAliveProbe())) return;
  const nimbus::ota::OtaJob job = g_onPoll.cancel();
  if (job == nimbus::ota::OtaJob::None) return;
  setLastError("cancelled", job == nimbus::ota::OtaJob::Install);
  g_state = State::Error;
  g_taskRunning = false;
  agent::alogf("ota: %s dropped: the Telegram poll task is gone", nimbus::ota::otaJobName(job));
}

void runOnPoll() {
  const uint32_t before = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
  nimbus::ota::runStaged(g_onPoll, g_taskRunning, [before](nimbus::ota::OtaJob job) {
    const char* name = nimbus::ota::otaJobName(job);
    agent::alogf("ota: %s runs on the Telegram poll task (free %u largest %u)", name,
                 (unsigned)freeInternal(), (unsigned)largestInternal());
    g_runOnPoll = true;
    g_pollStackBefore = before;
    if (job == nimbus::ota::OtaJob::Install) installRun();
    else checkRun();
    logRunStack(name);
    g_runOnPoll = false;
  });
}

// ---- local (USB serial) firmware write --------------------------------------
// Reuses the cloud engine's single-flight guard + Update writer + rollback
// commit order; skips ONLY the HTTPS fetch + ECDSA verify (the cable is the trust
// boundary). Driven synchronously from the main-loop pump in usb_updater.cpp, so
// there is no task here and no second concurrent OTA slot writer (the atomic
// g_taskRunning claim keeps a background check from racing it).

static bool   g_localActive = false;
static mbedtls_sha256_context g_localSha;
static size_t g_localExpected = 0;
static size_t g_localWritten  = 0;
static uint32_t g_localConfirmUntil = 0;     // millis deadline of an armed confirm window
static const uint32_t kConfirmWindowMs = 60 * 1000;

static State localSettledState() {
  return NIMBUS_OTA_VARIANT[0] ? State::Idle : State::Unsupported;
}

void localArmConfirm() { g_localConfirmUntil = millis() + kConfirmWindowMs; }

bool localBegin(size_t size, const char** whyOut) {
  auto refuse = [&](const char* w) { if (whyOut) *whyOut = w; return false; };
  // Pre-claim refusals (order + reasons are host-tested): zero size; never reopen
  // the slot once an install is committed and a reboot is armed (defense in depth
  // atop the guard held through the reboot window); and the optional confirm gate
  // (default OFF; when ON an on-device gesture must have armed a window first).
  const char* pre = nimbus::usbfw::localBeginPrecheck(
      size == 0, g_state == State::ReadyToReboot,
      nimbus::usbfw::confirmGateBlocks(agent::store::usbUpdateConfirm(), millis(),
                                       g_localConfirmUntil));
  if (pre) return refuse(pre);
  // The SAME atomic single-flight claim the cloud check/install use: a USB push
  // and a background check can never both drive the OTA slot.
  bool expected = false;
  if (!g_taskRunning.compare_exchange_strong(expected, true))
    return refuse("busy");
  if (!Update.begin(size, U_FLASH)) {
    g_taskRunning = false;
    setLastError("slot", /*install=*/true);
    return refuse("slot");
  }
  mbedtls_sha256_init(&g_localSha);
  mbedtls_sha256_starts(&g_localSha, 0);
  g_localExpected = size;
  g_localWritten = 0;
  g_localActive = true;
  g_localConfirmUntil = 0;      // consume the confirm window
  g_progressPct = 0;
  g_state = State::Downloading;
  fireEvent(EvInstallStart, "usb", "");
  if (whyOut) *whyOut = "";
  return true;
}

bool localWrite(const uint8_t* d, size_t n) {
  if (!g_localActive) return false;
  if (n == 0) return true;
  if (g_localWritten + n > g_localExpected) { localAbort(); return false; }
  if (Update.write((uint8_t*)d, n) != n) {
    setLastError("flash-write", /*install=*/true);
    localAbort();
    return false;
  }
  mbedtls_sha256_update(&g_localSha, d, n);
  g_localWritten += n;
  if (g_localExpected) {
    int pct = (int)((uint64_t)g_localWritten * 100 / g_localExpected);
    g_progressPct = pct > 100 ? 100 : pct;
  }
  return true;
}

void localAbort() {
  if (!g_localActive) return;
  mbedtls_sha256_free(&g_localSha);
  if (Update.isRunning()) Update.abort();
  g_localActive = false;
  g_progressPct = -1;
  g_localExpected = g_localWritten = 0;
  g_taskRunning = false;
  if (g_state == State::Downloading || g_state == State::Verifying)
    g_state = localSettledState();
}

bool localFinish(const char* sha256hex, const char** whyOut) {
  if (!g_localActive) { if (whyOut) *whyOut = "inactive"; return false; }

  // From here the sha context is finished/owned locally; cleanup must NOT re-enter
  // localAbort (which would double-free it), so fail() does its own teardown.
  bool shaFreed = false;
  auto fail = [&](const char* w) -> bool {
    if (!shaFreed) { mbedtls_sha256_free(&g_localSha); shaFreed = true; }
    if (Update.isRunning()) Update.abort();
    g_localActive = false;
    g_progressPct = -1;
    g_localExpected = g_localWritten = 0;
    g_taskRunning = false;
    g_state = State::Error;
    setLastError(w, /*install=*/true);
    (void)agent::store::setOtaLastResult(String(w) + " usb");
    fireEvent(EvInstallFail, w, "usb");
    if (whyOut) *whyOut = w;
    return false;
  };

  if (g_localWritten != g_localExpected) return fail("short");

  g_state = State::Verifying;
  uint8_t digest[32];
  mbedtls_sha256_finish(&g_localSha, digest);
  mbedtls_sha256_free(&g_localSha);
  shaFreed = true;

  uint8_t want[32];
  if (!nimbus::usbfw::hexToBytes(sha256hex, want, 32)) return fail("badsha");
  if (memcmp(digest, want, 32) != 0) return fail("sha-fail");

  // Clear any stale "ver|notes" a prior cloud install left pending: the USB path
  // carries no manifest notes, so the post-reboot "what changed" must not show a
  // wrong version.
  (void)agent::store::setOtaPendingNotes("");

  // Commit via the portable arm-before-flip sequencer (host-tested); no notes on the
  // local path (handled above). A guard that did not read back refuses storage_full.
  const nimbus::usbfw::CommitResult cr = nimbus::usbfw::commitInstall(
      storeCommitHooks(false), runningLabel(), "installing usb", nullptr);
  if (cr == nimbus::usbfw::CommitResult::StorageFull)
    return fail(nimbus::ota::kStorageFullRefusal);   // tears the open slot down

  g_localActive = false;
  if (cr != nimbus::usbfw::CommitResult::Flipped) {
    g_taskRunning = false;   // release only on failure; keep running the old image
    g_progressPct = -1;
    g_state = State::Error;
    setLastError("commit", /*install=*/true);
    (void)agent::store::setOtaLastResult("commit usb");
    fireEvent(EvInstallFail, "commit", "usb");
    if (whyOut) *whyOut = "commit";
    return false;
  }
  // SUCCESS: hold the single-flight guard through the deferred pump() reboot, so a
  // second START cannot reopen the OTA slot and erase the just-armed rollback image
  // in the ~1.5 s window before restart (the cloud installTask likewise holds it
  // through esp_restart). bootGuard/the reboot releases it implicitly.
  g_state = State::ReadyToReboot;
  g_progressPct = 100;
  fireEvent(EvRebooting, "usb", "");
  if (whyOut) *whyOut = "";
  return true;
}

bool localActive() { return g_localActive; }

// ---- mark-valid + scheduling ------------------------------------------------

// The latch is set only once the pending flag's clear LANDED: a clear a full NVS
// refused would leave the image pending, and the next boot would count an attempt
// against a validated image. tick() retries until it lands (the persist ledger logs
// the key once a minute).
static void markValid() {
  using namespace agent;
  if (!store::setOtaPending(0) || store::otaPending() != 0) return;
  (void)store::setOtaBootCount(0);
  (void)store::setOtaLastResult(String("ok ") + NIMBUS_FW_VERSION);
  g_markedValid = true;
  fireEvent(EvValidated, NIMBUS_FW_VERSION, "");
}

static const uint32_t kFirstCheckMs = 2 * 60 * 1000;      // settle first
static const uint32_t kCheckEveryMs = 24 * 60 * 60 * 1000;  // daily
static const uint32_t kAutoEveryMs = 60 * 60 * 1000;      // idle-window retry

void tick() {
  static uint32_t lastMs = 0;
  uint32_t now = millis();
  if (now - lastMs < 1000) return;  // ~1 Hz
  lastMs = now;

  if (WiFi.status() == WL_CONNECTED) g_wifiEverUp = true;
  dropStrandedJob();

  // The !installing() guard is load-bearing for the USB path: a local install
  // arms a FRESH pending flag for the NEXT image and stays "installing" through the
  // deferred-reboot window. Without this guard, mark-valid for the CURRENT (old)
  // image could fire in that window and clear the just-armed pending flag, so a
  // crash-looping new image would never roll back. (Cloud installs reboot from
  // their own task and never re-enter tick() between arm and restart, but the guard
  // is correct for both.) The decision is a host-tested pure predicate.
  if (nimbus::usbfw::markValidAllowed(g_markedValid, installing(),
                                      agent::store::otaPending(),
                                      nimbus::ota::bootHealthy(now / 1000, g_wifiEverUp))) {
    markValid();
  }
  // The NVS reserve's eviction pass rides this main-loop tick (no task of its own;
  // never inside a web route), beside the mark-valid step whose result decides when
  // the legacy NVS copies of the moved stores may go.
  agent::store::nvsMaintain(now);

#ifndef NIMBUS_TEST
  // Background check cadence: first at ~2 min, then daily. Silent on failure
  // (next cadence retries); requestCheck's gates keep it cheap.
  //
  // Test builds never poll or auto-install on their own: their trust anchor
  // includes the COMMITTED test keypair (test/ota_test_key.pem), so anyone can
  // sign a manifest a test build accepts. Explicit console drills (OTACHECK /
  // OTAAPPLY / OTASIM, plus OTAURL to point at a bench server) still work -
  // an operator at the console is the authorization.
  static uint32_t nextCheckMs = kFirstCheckMs;
  if (NIMBUS_OTA_VARIANT[0] && now >= nextCheckMs) {
    nextCheckMs = now + kCheckEveryMs;
    if (nimbus::ota::canCheck(g_state)) requestCheck();
  }

  // Auto-install (owner opt-in): hourly, only in a genuinely idle window.
  static uint32_t nextAutoMs = kAutoEveryMs;
  if (agent::store::otaAutoUpdate() && g_state == State::Available &&
      now >= nextAutoMs) {
    nextAutoMs = now + kAutoEveryMs;
    nimbus::ota::IdleSnapshot snap;
    if (g_idleProvider && g_idleProvider(snap) &&
        nimbus::ota::autoInstallAllowed(snap) && g_haveManifest &&
        nimbus::ota::autoMayInstall(
            nimbus::ota::eligibility(NIMBUS_FW_VERSION, g_manifest), g_held)) {
      requestInstallImpl(false, false, /*autoPath=*/true, nullptr);
    }
  }
#endif  // NIMBUS_TEST
}

// ---- accessors / hooks ------------------------------------------------------

void setEventHook(EventHook h) { g_hook = h; }
void setIdleProvider(IdleProvider p) { g_idleProvider = p; }

bool healthAdvisory() {
  nimbus::ota::IdleSnapshot snap;
  if (!g_idleProvider || !g_idleProvider(snap)) return false;
  nimbus::ota::InstallGateInput gi;
  gi.battMonEnabled  = snap.battMonEnabled;
  gi.onExternalPower = snap.onExternalPower;
  gi.battPct         = snap.battPct;
  gi.healthPct       = snap.healthPct;
  return nimbus::ota::healthAdvisory(gi);
}

bool installing() {
  return g_state == State::Downloading || g_state == State::Verifying ||
         g_state == State::ReadyToReboot;
}

const char* statusStr() { return nimbus::ota::stateStr(g_state); }
const char* checkResultStr() {
  return nimbus::ota::checkResultStr(
      nimbus::ota::checkResult(g_state, g_lastCheckReached));
}
const char* lastError() { return g_lastError; }
bool lastErrorWasInstall() { return g_errInstall; }
int progressPct() { return g_progressPct; }
String latestSeen() { return g_latestVersion; }
const char* releaseType() { return otaVariant(); }
nimbus::ota::CheckSettle lastSettle() { return g_settle; }
String latestNotes() { return g_latestNotes; }
String lastResult() {
  String r = agent::store::otaLastResult();
#ifndef NIMBUS_TEST
  // Belt-and-suspenders for the owner panel: a production build has no sim seam,
  // so any "sim-*" residue is a stale test artifact. bootGuard clears it from NVS
  // on the next restart; this hides it immediately, before that restart (CUM-264).
  if (nimbus::ota::isSimResult(r.c_str())) return String();
#endif
  return r;
}
const char* runningSlot() { return runningLabel(); }  // "app0"/"app1" - flip observability
bool held() { return g_held; }
nimbus::ota::Channel channel() { return readChannel(); }

bool setChannel(nimbus::ota::Channel c) {
  bool latch = g_stableLatch.load();
  const bool ok = nimbus::ota::applyChannel(kChannelFile, c, latch);
  g_stableLatch.store(latch);
  return ok && readChannel() == c;   // what the next check will read
}

const nimbus::ota::ChannelOps& channelOps() {
  static const nimbus::ota::ChannelOps ops{&setChannel, &channel};
  return ops;
}

// ---- HIL seams --------------------------------------------------------------

#ifdef NIMBUS_TEST
void simArm(const String& prevLabel) {
  (void)agent::store::setOtaPending(1);
  (void)agent::store::setOtaBootCount(0);
  (void)agent::store::setOtaPrevSlot(prevLabel);
  (void)agent::store::setOtaLastResult(String(nimbus::ota::kSimResultPrefix) + "arm " + prevLabel);
  g_markedValid = false;  // let tick() exercise the real mark-valid path
}
void simCrash(bool on) {
  nimbus::sys::notePersist(solide::memory::setInt(kSimCrashKey, on ? 1 : 0), kSimCrashKey);
}
void simClear() {
  (void)agent::store::setOtaPending(0);
  (void)agent::store::setOtaBootCount(0);
  (void)agent::store::setOtaPrevSlot("");
  nimbus::sys::notePersist(solide::memory::setInt(kSimCrashKey, 0), kSimCrashKey);
  // Leave the NVS clean on teardown: the "sim-arm ..." residue is a HIL artifact
  // that a later production reflash would otherwise show to an owner (CUM-264).
  (void)agent::store::setOtaLastResult("");
}
void setManifestUrl(const String& url) { g_urlOverride = url; }
#endif

}  // namespace otaupd
