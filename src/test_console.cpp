// test_console - implementation. The ENTIRE body is gated on NIMBUS_TEST; in a
// production build (esp32s3/notifierdbg) this compiles to an empty translation
// unit (zero symbols, zero code, zero behavior change). The header's inline
// no-op stubs cover the API on that side, so main.cpp's tc::* calls vaporize.
//
// See test_console.h for the design rationale (single Serial reader, command-
// only in every mode, orthogonality to NIMBUS_NOTIFIER_DEBUG).
#include "test_console.h"
#include "sys/config_nvs.h"    // STATUS nvsdeg= - NVS running on defaults?
#include "net/relay_client.h"  // CLOUD? / CLOUDPAIR / CLOUDOFF / CLOUDLOOP
#include "net/wifi_portal.h"   // WIFIKNOWN? - saved-network list
#include "net/wifi_store.h"    // WIFIRENAME - re-key a network, keeping its password
#include "hw/tft_out.h"        // TFTHEALTH? - panel watchdog counter
#include "hw/ring_out.h"       // RINGANIM - select the working-ring animation variant
#include "hw/touch_input.h"    // TAP/TAPUP - synthetic taps (the ENC seam's counterpart)
#include "solide/touch.h"
#include "solide/board.h"         // TOUCHDIAG? - XPT2046 chip-select + touch bus (CUM-392)
#include "solide/display_tft.h"   // TFTID? - shared-MISO readback diagnostic       // TOUCH? - raw XPT2046 state for calibration
#include "nimbus_board_touch_bus.h"  // TOUCHDIAG?/PROBES - shared-MISO hazard predicate (CUM-392)
#include <SPI.h>                  // TOUCHDIAG? - replicate the readRaw transaction path
#include "nimbus/touch_cal.h"   // TCAL - shared parser with the web field
#include <WiFi.h>              // WIFISCAN - what the radio can see

#include "agent/orchestrator.h"  // PROMPT? - dump the last composed World system prompt
#include "agent/telegram.h"      // TGSEND - media-send smoke test
#include "nimbus/net/test_route.h"   // HOSTVIA - a provider host by way of the bench's own server
#include "sys/tls_resume.h"          // TLSRESUME - TLS dials that go on from the last session
#include "sys/poll_watch.h"       // TGSTALL? - the poll task's liveness guard (lane TGSTALL)
#include "agent/voice_reply.h"   // VOICETEXT - force the text of the next Telegram voice reply
#include "agent/store.h"
#include "agent/safety_activity_store.h"  // SAFETY? - activity log + allowlist summary (CUM-215)
#include "nimbus_board_flip.h"    // per-board display-flip base (CUM-189)
#include "version.h"
#include <mbedtls/base64.h>
#include "agent/tg_archive.h"         // TGARCDROP: drops the L19 leg's synthetic archive chat
#include "nimbus/tg_archive.h"
#include "agent/item_bytes.h"   // captureMediaFile takes a path as one
#include "agent/memory_subsystem.h"    // STATUS - storage tier + vector stats
#include "sys/agent_log.h"           // alogf - MEDIATEST result to /api/log
#include "agent/adapters/audio_tts.h"  // SPKSAY - TTS + speaker test
#include "agent/adapters/audio_stt.h"  // MICREC - mic + STT test
#include "nimbus/fault.h"              // FAULT - resilience capability injection
#include "nimbus/sys/card_latch.h"     // FAULT sd stall, CARD? - the card fault latch (E2-Z10)
#include "sfx/sound_fx.h"              // SFX - play a sound clip by slug
#include "sfx/music.h"                 // PLAY - music player drill (CUM-40); SPKSAY MP3 play
#include "nimbus/tts_catalog.h"        // SPKSAY - provider -> speaker format routing
#include "nimbus/orch/media.h"         // validMusicName
#include <esp_heap_caps.h>            // HEAPINFO? - per-capability heap picture (CUM-448)
#include "sys/loop_watch.h"           // LOOPGUARD? - loop pass timing (loop_guard.h)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>             // TASKS? - task stack high-water map (CUM-448)
#include "sfx/sfx_sync.h"              // sfxsync - sync status in STATUS
#include "nimbus/power/power_monitor.h" // BATTPIN? - the held-fraction verdict (lane E2-Z69)
#include "nimbus/power/power_policy.h" // SLEEPMV range/default derived per cell count (CUM-372)
#include "nimbus/action_feedback.h"   // FEEDBACK? - outcome->cue mapping for ACTFB (CUM-309)
#include <LittleFS.h>
#include <esp_task_wdt.h>
#include <driver/gpio.h>              // BATTPIN? - the battery pin with each pull (lane E2-Z69)
#include <driver/rtc_io.h>
#include <soc/io_mux_reg.h>
#include <soc/rtc_io_reg.h>
#include <solide/audio.h>
#include <solide/leds.h>               // LEDSTATE - physical ring-layer diagnostic

#if defined(NIMBUS_TEST)

#include <esp_system.h>
#include <sys/time.h>                  // settimeofday - REBOOT cold (CUM-504)
#include <time.h>                      // TZCHK - setenv(TZ)/tzset/localtime_r
#include <atomic>                      // CLOCK - the held skew
#include <esp_sntp.h>                  // CLOCK - the SNTP sync callback that holds the skew
#include "nimbus/clock_skew.h"         // CLOCK - parse, cap, next local HH:MM (host-tested)
#include <nvs.h>                       // NVSFILL - raw scratch-namespace writes (bypass the reserve)
#include "sys/card_recovery_spi.h"   // E2-Z57: FAULT sd wedge, CARD? recovery counters
#include "sys/card_diag.h"           // E2-Z57: CARDRING?, CARDRAW, CARDFS?, CARDINIT, CARDSPIRESET, RTCCLEAR
#include "nimbus/tg_updates.h"         // TGINJECT - parse a raw getUpdates page (host-tested)
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: HISTV2, TOOLS?, AIDREAD (tools/engine/guard_files.txt)
#include "nimbus/harness/turn_inbox.h"  // HISTV2 - the turn-structured history switch
#endif
#include "nimbus/harness/output_caps.h"  // CAPTEST - the first-attempt cap (test builds)
#include "nimbus/harness/providers.h"    // PROVFAULT, BUDGET - the canned answer, the budget pin (test builds)
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
#include "nimbus/harness/compose.h"      // TOOLS? - loopToolHidden / loopToolName, as the head advertises
#endif
#include "agent/spend_ceiling_store.h"   // SPENDSET - seed the monthly spend ceiling's count
#include <solide/selftest.h>
#include "hw/selftest.h"               // SELFTEST - firmware health-check engine
#include "sys/ota_update.h"            // OTA? / OTACHECK / OTAAPPLY / OTASIM / OTAURL
#include <esp_ota_ops.h>               // running-partition label for OTA?
#include <SD.h>                        // FSPUT/FSTAT - File type
#include <solide/storage.h>            // activeFs(): the mounted card (SD_MMC on Freenove)
#include <mbedtls/sha256.h>            // FSPUT/FSTAT - hash the on-card bytes as we write/read
#include "nimbus/util/b64_decode.h"    // portable streaming base64 decoder (host-tested)
#include "sys/heap_watch.h"           // ALLOCBT? (lane E2-Z22)
#include "nimbus/test_ballast.h"       // FAULT sram_ballast - multi-block ballast (host-tested)
#include "agent/adapters/image_vision.h"  // VISIONCHECK - one caption request through the park (L19-8)
#include "agent/model_refresh.h"   // MODELS? / MODELS passive - the model list refresh (R5)
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/provider_park.h"   // PARK? / PARK clear - the one per-provider park (L19-8)
#include "agent/transport_tls.h"          // LINKX - the device's one provider transport (lane RB-M2)
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
#include "nimbus/orch/file_aids_e1.h"     // AIDREAD: the query, as files.read reads it
#endif
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "agent/migrate_device.h"        // TXASIDE - a chat's engine-2 transcript set aside (E2-MIG bench)
#include "agent/tx_store_device.h"       // E2STATE? - the flash tier's figures (E2-Z17 B4)
#endif
#include "agent/files_subsystem.h"       // CARDTIME replace - the file store's whole-file replace; CUTARM
#include "nimbus/orch/psram_alloc.h"     // ALLOCREFUSE - the working allocator hooks
#include "sys/link_time.h"               // LINKX phase marks, LOGMS serial stamps (lane RB-M2)
#include "sys/lat_trace.h"               // LAT: where a turn's time goes (lane E2-LAT1)
#include <ArduinoJson.h>

// Lane RB-M2's timing state (declared in sys/link_time.h): test builds only, and every name
// carries the linkTime marker the release ELF gate refuses.
namespace nimbus::linkTime {
LinkTimePhases linkTimeLast;
volatile bool linkTimeArmed = false;
volatile bool linkTimeLogMs = false;
}  // namespace nimbus::linkTime

namespace nimbus::tc {
namespace {

// E2-Z63: FAULT sd on boot (RTC memory keeps it across a restart, a power cut does not).
constexpr uint32_t kSdHeldBootMagic = 0x53444842u;   // "SDHB"
RTC_NOINIT_ATTR uint32_t s_sdHeldBoot;
void setSdHeldAtBoot(bool on) { s_sdHeldBoot = on ? kSdHeldBootMagic : 0; }

Hooks    s_h;                 // captured by begin()
String   s_line;             // command-line accumulator (also the frame-tee prefix buffer)
bool     s_badge = false;     // F9 error badge armed

// ALLOCREFUSE (lane RB-REC7 bench): the device's PSRAM working hooks (main.cpp installs the same pair at boot),
// and a refusing one in front of them that says no to the s_refuseAt-th block of at least s_refuseMin bytes.
volatile long s_refuseAt = -1, s_refuseSeen = 0, s_refused = 0;
volatile size_t s_refuseMin = 1024;
void* psramWorkingAlloc(size_t n) {
  void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  return p ? p : heap_caps_malloc(n, MALLOC_CAP_8BIT);
}
void psramWorkingFree(void* p) { heap_caps_free(p); }
void* refusingWorkingAlloc(size_t n) {
  if (s_refuseAt > 0 && n >= s_refuseMin && ++s_refuseSeen == s_refuseAt) {
    s_refuseAt = -1;
    s_refused = s_refused + 1;
    return nullptr;
  }
  return psramWorkingAlloc(n);
}
int      s_badgeReason = 0;   // last WiFi disconnect reason

// Bytes per command line; the rest of a longer line is dropped until the newline, so
// the command sees a cut line. Test builds only (this whole file is NIMBUS_TEST): it
// holds a realistic injected getUpdates page in one TGINJECT line (the 4-message burst
// legs send about 820 B, the local media inject about 2 KB), where 512 cut the burst
// page and its leg waited out a turn that could not come. The debug builds' TURN/IP
// mini-console in main.cpp keeps its own 512, and the production image has no serial
// console. tests/hil/device.py CONSOLE_LINE_CAP mirrors this value (host-tested).
constexpr size_t kLineCap = 4096;
constexpr int    kByteBudget = 256;  // bytes drained per pump call (loop stays responsive)

// One-slot screensaver command mailbox (single-producer/single-consumer, both on
// the main task): -1 = force the saver screen now, >=0 = new threshold minutes.
int  s_saverCmd = 0;
bool s_saverPending = false;

void reply(const String& s) {
  Serial.println(s);
  Serial.flush();
}

// ---- CUM-309: last button-feedback cue, recorded by ACTFB, read by FEEDBACK? ----
// The pure outcome->cue mapping lives (host-tested) in lib/core (nimbus::action);
// ACTFB fires the REAL device seam (main.cpp emitMenuActionFeedback) AND records the
// mapped cue here so FEEDBACK? can report the tone id + ring swell + toast that a
// button press would produce, with no camera or ears on the bench.
bool     s_fbSeen    = false;   // has any ACTFB fired this boot?
int      s_fbAction  = -1;      // MenuAction index
int      s_fbOutcome = -1;      // Outcome index (0=Ok,1=Ack,2=Failed)
const char* s_fbSfx  = "-";     // mapped tone slug (agent_done/agent_spawn/error)
const char* s_fbRing = "-";     // mapped ring swell: success|ack|failure
const char* s_fbToast = "-";    // action's on-screen line for this outcome (or -)

// Record the cue for a fired (action,outcome). Uses the same pure mapping the device
// seam uses, so FEEDBACK? reports exactly what the seam emitted.
void recordActionFeedback(int action, int outcome) {
  using namespace nimbus::action;
  s_fbSeen = true;
  s_fbAction = action;
  s_fbOutcome = outcome;
  const Cues cues = cuesFor(Outcome(uint8_t(outcome)));
  const char* slug = nimbus::sfx::slug(cues.sfx);
  s_fbSfx = slug ? slug : "-";
  switch (cues.ring) {
    case RingCue::Success: s_fbRing = "success"; break;
    case RingCue::Ack:     s_fbRing = "ack";     break;
    case RingCue::Failure: s_fbRing = "failure"; break;
    default:               s_fbRing = "-";       break;
  }
  const char* line = lineFor(copyFor(MenuAction(uint8_t(action))), Outcome(uint8_t(outcome)));
  s_fbToast = (line && line[0]) ? line : "-";
}

// Fill the four ring-summary fields via the hook (guarded - provider takes the
// config lock itself). Defaults are a dark, idle ring.
void ringSummary(int& seg, bool& single, bool& dark, uint8_t& bright) {
  seg = 0; single = false; dark = true; bright = 0;
  if (s_h.ringSummary) s_h.ringSummary(seg, single, dark, bright);
}

// ---- FSPUT / FSTAT (test build only) --------------------------------------
// Stream a file to an ABSOLUTE SD path from the host. Loads a bench fixture (e.g.
// a /music/ MP3) that has no other software write path - the file API only writes
// /mem/files, and the music player only reads /music. The host sends base64 in
// ACK-paced chunks; the device decodes straight to SD and hashes as it writes, so
// the reported size+sha256 verify the bytes actually on the card. FSTAT re-reads
// the card independently. Driver: tools/fsput_stream.py.
File   s_fsFile;
bool   s_fsActive = false;
size_t s_fsTarget = 0, s_fsWritten = 0, s_fsAckNext = 0;
mbedtls_sha256_context s_fsSha;
nimbus::b64::StreamDecoder s_fsDec;
uint8_t s_fsBuf[512];
size_t  s_fsBufN = 0;
constexpr size_t kFsAckStep = 4096;   // ACK cadence; host paces on it to bound RX in-flight

void fsHex(const uint8_t* d, size_t n, char* out) {
  static const char* H = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) { out[i * 2] = H[d[i] >> 4]; out[i * 2 + 1] = H[d[i] & 0xF]; }
  out[n * 2] = 0;
}

void fsFlush() {
  if (s_fsBufN) {
    s_fsFile.write(s_fsBuf, s_fsBufN);
    mbedtls_sha256_update(&s_fsSha, s_fsBuf, s_fsBufN);
    s_fsBufN = 0;
  }
}

void fsputFinish() {
  fsFlush();
  s_fsFile.flush();
  s_fsFile.close();
  uint8_t dig[32];
  mbedtls_sha256_finish(&s_fsSha, dig);
  mbedtls_sha256_free(&s_fsSha);
  char hex[65];
  fsHex(dig, 32, hex);
  Serial.printf("FSPUT DONE bytes=%u sha256=%s\n", (unsigned)s_fsWritten, hex);
  Serial.flush();
  s_fsActive = false;
}

void fsputBegin(String rest) {
  rest.trim();
  // "FSPUT <len> <path>" - length first so the path may contain spaces.
  int sp = rest.indexOf(' ');
  if (sp <= 0) { reply("FSPUT ERR usage FSPUT <len> <path>"); return; }
  size_t len = (size_t)rest.substring(0, sp).toInt();
  String path = rest.substring(sp + 1); path.trim();
  if (len == 0 || path.length() == 0) { reply("FSPUT ERR bad args"); return; }
  int slash = path.lastIndexOf('/');   // ensure the parent dir exists (e.g. /music)
  if (slash > 0) { String dir = path.substring(0, slash); solide::storage::activeFs().mkdir(dir.c_str()); }
  solide::storage::activeFs().remove(path.c_str());  // truncate: FILE_WRITE appends on ESP32, so start clean
  s_fsFile = solide::storage::activeFs().open(path.c_str(), FILE_WRITE);
  if (!s_fsFile) { reply("FSPUT ERR open"); return; }
  mbedtls_sha256_init(&s_fsSha);
  mbedtls_sha256_starts(&s_fsSha, 0);
  s_fsDec.reset();
  s_fsTarget = len; s_fsWritten = 0; s_fsAckNext = kFsAckStep; s_fsBufN = 0;
  s_fsActive = true;
  Serial.printf("FSPUT READY %u\n", (unsigned)len);
  Serial.flush();
}

void fsputPump() {
  int budget = 16384;  // bounded per call so the loop watchdog is never starved
  while (Serial.available() > 0 && s_fsWritten < s_fsTarget && budget-- > 0) {
    char c = (char)Serial.read();
    s_fsDec.feed(c, [&](uint8_t b) {
      if (s_fsWritten >= s_fsTarget) return;
      s_fsBuf[s_fsBufN++] = b; s_fsWritten++;
      if (s_fsBufN == sizeof(s_fsBuf)) fsFlush();
      if (s_fsWritten >= s_fsAckNext) {
        fsFlush();
        Serial.printf("FSACK %u\n", (unsigned)s_fsWritten);
        Serial.flush();
        s_fsAckNext += kFsAckStep;
      }
    });
  }
  if (s_fsWritten >= s_fsTarget) fsputFinish();
}

// Lane E2-Z73: the earlier engine's day-streams as the card gives them back. EPISCAN [name]: each file of
// /mem/episodic (or one) read in 4 KB windows, every window that fails printed with its span and time, then the
// file's readable bytes and whole lines; EPIDUMP <name> <off> <len>: those bytes in base64 (3 KB a line) so the host
// can rebuild the readable parts. Test builds only; the watchdog is fed between windows (this runs on the loop).
// No static buffer: one heap window per call.
// The output of the long scans goes to /z73walk.txt (EPIOUT prints it): lines printed while a long loop op ran were
// lost on this bench's console.
void epiAddf(std::string& o, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  const int n = vsnprintf(nullptr, 0, fmt, ap);
  va_end(ap);
  if (n > 0) {
    const size_t at = o.size();
    o.resize(at + size_t(n) + 1);
    vsnprintf(&o[at], size_t(n) + 1, fmt, ap2);
    o.resize(at + size_t(n));
  }
  va_end(ap2);
}
void epiSave(const char* what, const std::string& out) {
  {
    agent::memory::LoopLock lk(5000);   // the loop's timed take (test_loop_guard)
    File f = lk ? agent::memory::dataFs().open("/z73walk.txt", FILE_WRITE) : File();
    if (f) { f.write((const uint8_t*)out.data(), out.size()); f.close(); }
  }
  Serial.printf("%s saved %u B\n", what, unsigned(out.size()));
}
void epiScanFile(fs::FS& fs, const String& name, std::string& out) {
  File f = fs.open((String("/mem/episodic/") + name).c_str(), FILE_READ);
  if (!f) { Serial.printf("EPISCAN %s open failed\n", name.c_str()); return; }
  const size_t size = f.size();
  f.close();
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[4096]);
  if (!buf) { Serial.println("EPISCAN no memory"); return; }
  size_t good = 0, bad = 0, lines = 0;
  for (size_t off = 0; off < size; off += 4096) {
    esp_task_wdt_reset();
    const size_t want = std::min<size_t>(4096, size - off);
    const uint32_t t0 = millis();
    int n = -1;
    {
      agent::memory::LoopLock lk(5000);
      File g = lk ? fs.open((String("/mem/episodic/") + name).c_str(), FILE_READ) : File();
      if (g && g.seek(off)) n = g.read(buf.get(), want);
      if (g) g.close();
    }
    if (n != int(want)) {
      bad += want;
      epiAddf(out, "EPISCAN %s bad=%u-%u got=%d ms=%lu\n", name.c_str(), unsigned(off), unsigned(off + want), n,
                    (unsigned long)(millis() - t0));
      continue;
    }
    good += want;
    for (size_t i = 0; i < want; i++) lines += buf[i] == '\n';
    if ((off / 4096) % 64 == 0) epiAddf(out, "EPISCAN %s at=%u\n", name.c_str(), unsigned(off));
  }
  epiAddf(out, "EPISCAN %s size=%u readable=%u unreadable=%u lines=%u\n", name.c_str(), unsigned(size),
                unsigned(good), unsigned(bad), unsigned(lines));
}
void epiScan(String arg) {
  arg.trim();
  fs::FS& fs = agent::memory::dataFs();
  if (arg.length()) { std::string out; epiScanFile(fs, arg, out); return epiSave("EPISCAN", out); }
  std::string out;
  File d = fs.open("/mem/episodic");
  if (!d || !d.isDirectory()) { Serial.println("EPISCAN no folder"); return; }
  for (File e = d.openNextFile(); e; e = d.openNextFile()) {   // the listing only; EPISCAN <name> scans one
    esp_task_wdt_reset();
    epiAddf(out, "EPISCAN file %s size=%u dir=%d\n", e.name(), unsigned(e.size()), int(e.isDirectory()));
    e.close();
  }
  d.close();
  epiAddf(out, "EPISCAN end\n");
  epiSave("EPISCAN", out);
}
// EPIWALK <session> [cursor]: the earlier engine's rows walked forward as the search's row source asks for them
// (cold, after a cursor, 40 a page): per page the rows, the first and last id, the next cursor, newerExists,
// cursorStale and the unreadable span the store named. Test builds only; the lock is held per page only.
void epiWalk(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  const std::string sid = (sp < 0 ? arg : arg.substring(0, sp)).c_str();
  std::string cursor = sp < 0 ? "m00000000" : arg.substring(sp + 1).c_str();
  std::string out;   // written to /z73walk.txt at the end (EPIOUT prints it): the console stays quiet meanwhile
  char line[400];
  const uint32_t start = millis();
  for (int page = 0; page < 400; ++page) {
    esp_task_wdt_reset();
    nimbus::orch::MsgQuery q;
    q.sessionId = sid;
    q.coldScan = true;
    q.after = cursor;
    q.limit = 40;
    nimbus::orch::EpiQueryInfo info;
    std::vector<nimbus::orch::EpisodicMessage> rows;
    const uint32_t t0 = millis();
    {
      agent::memory::LoopLock lk(5000);
      if (lk) rows = agent::memory::episodic().query(q, &info);
    }
    snprintf(line, sizeof line,
             "EPIWALK p=%d after=%s rows=%u first=%s last=%s next=%s newer=%d stale=%d unreadable=%s ms=%lu\n", page,
             cursor.c_str(), unsigned(rows.size()), rows.empty() ? "-" : rows.front().id.c_str(),
             rows.empty() ? "-" : rows.back().id.c_str(), info.nextAfter.c_str(), int(info.newerExists),
             int(info.cursorStale), info.unreadable.empty() ? "-" : info.unreadable.c_str(),
             (unsigned long)(millis() - t0));
    out += line;
    if (!info.newerExists) break;
    const std::string next = info.nextAfter.empty() ? (rows.empty() ? std::string() : rows.back().id) : info.nextAfter;
    if (next.empty() || next == cursor) break;
    cursor = next;
    vTaskDelay(1);
  }
  snprintf(line, sizeof line, "EPIWALK end ms=%lu\n", (unsigned long)(millis() - start));
  out += line;
  {
    agent::memory::LoopLock lk(5000);   // the loop's timed take (test_loop_guard)
    File f = lk ? agent::memory::dataFs().open("/z73walk.txt", FILE_WRITE) : File();
    if (f) { f.write((const uint8_t*)out.data(), out.size()); f.close(); }
  }
  Serial.printf("EPIWALK saved %u B\n", unsigned(out.size()));
}

// EPIOUT: the last EPIWALK's lines (test builds only).
void epiOut() {
  std::string text;
  {
    agent::memory::LoopLock lk(5000);
    File f = lk ? agent::memory::dataFs().open("/z73walk.txt", FILE_READ) : File();
    if (f) { while (f.available()) text += char(f.read()); f.close(); }
  }
  Serial.print(text.c_str());
  Serial.println("EPIOUT end");
}

void epiDump(String arg) {
  arg.trim();
  const int a = arg.indexOf(' '), b = arg.indexOf(' ', a + 1);
  if (a < 0 || b < 0) { Serial.println("EPIDUMP usage: EPIDUMP <name> <off> <len>"); return; }
  const String name = arg.substring(0, a);
  size_t off = strtoul(arg.substring(a + 1, b).c_str(), nullptr, 0);
  const size_t end = off + strtoul(arg.substring(b + 1).c_str(), nullptr, 0);
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[3072]);
  std::unique_ptr<unsigned char[]> b64(new (std::nothrow) unsigned char[4200]);
  if (!buf || !b64) { Serial.println("EPIDUMP no memory"); return; }
  fs::FS& fs = agent::memory::dataFs();
  std::string out;
  for (; off < end; off += 3072) {
    esp_task_wdt_reset();
    const size_t want = std::min<size_t>(3072, end - off);
    int n = -1;
    {
      agent::memory::LoopLock lk(5000);
      File g = lk ? fs.open((String("/mem/episodic/") + name).c_str(), FILE_READ) : File();
      if (g && g.seek(off)) n = g.read(buf.get(), want);
      if (g) g.close();
    }
    if (n <= 0) { epiAddf(out, "EPIDUMP %u fail\n", unsigned(off)); continue; }
    size_t olen = 0;
    mbedtls_base64_encode(b64.get(), 4200, &olen, buf.get(), size_t(n));
    epiAddf(out, "EPIDUMP %u %.*s\n", unsigned(off), int(olen), (const char*)b64.get());
  }
  epiAddf(out, "EPIDUMP end\n");
  epiSave("EPIDUMP", out);
}

void fstat(String path) {
  path.trim();
  File f = solide::storage::activeFs().open(path.c_str(), FILE_READ);
  if (!f) { reply("FSTAT ERR open"); return; }
  mbedtls_sha256_context s;
  mbedtls_sha256_init(&s);
  mbedtls_sha256_starts(&s, 0);
  uint8_t buf[512];
  size_t total = 0;
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) { mbedtls_sha256_update(&s, buf, (size_t)n); total += (size_t)n; }
  f.close();
  uint8_t dig[32];
  mbedtls_sha256_finish(&s, dig);
  mbedtls_sha256_free(&s);
  char hex[65];
  fsHex(dig, 32, hex);
  Serial.printf("FSTAT %s bytes=%u sha256=%s\n", path.c_str(), (unsigned)total, hex);
  Serial.flush();
}

// ---- program-2026-10-18 fault/crash/clock seams ---------------------------
// Internal-SRAM ballast (FAULT sram_ballast <bytes>): internal memory held until
// released, so the real turn/loop/drain heap gates fire at a chosen free level
// without touching hardware (study T6). Not a fault cap - just RAM the test pins
// down. Held as several blocks (nimbus/test_ballast.h): one block can never exceed
// the fragmented heap's largest free block (about 22 KB of about 47 KB free on
// unit A), which never reaches the 12 KB gates. Never below kBallastKeepFree.
nimbus::Ballast s_sramBallast;
constexpr size_t kBallastKeepFree = 4096;   // the console can still answer
constexpr uint32_t kBallastCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
volatile uint32_t s_stackSink = 0;   // keeps overflowStack's writes observable
bool s_ttsMuted = false;             // AUDIOINJECT: no text-to-speech for the injected turn
nimbus::BallastHeap internalHeap() {
  nimbus::BallastHeap h;
  h.alloc = [](size_t n, void*) { return heap_caps_malloc(n, kBallastCaps); };
  h.release = [](void* p, void*) { heap_caps_free(p); };
  h.largest = [](void*) { return heap_caps_get_largest_free_block(kBallastCaps); };
  h.freeNow = [](void*) { return heap_caps_get_free_size(kBallastCaps); };
  return h;
}
void faultSramBallast(size_t bytes) {
  s_sramBallast.fill(bytes, kBallastKeepFree, internalHeap());
  Serial.printf("FAULT sram_ballast=%u held=%u intFree=%u intLargest=%u chunks=%d\n",
                (unsigned)bytes, (unsigned)s_sramBallast.held(),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), s_sramBallast.chunks());
  Serial.flush();
}

// Unbounded recursion with a live per-frame buffer: grows the task stack until it
// crosses the FreeRTOS canary, the "Stack canary watchpoint triggered" reset the
// study names. `volatile` + the sink keep the compiler from eliding the frames or
// turning the tail call into a loop. Marked no-inline/no-optimize for the same reason.
__attribute__((noinline, optimize("O0"))) void overflowStack(uint32_t depth) {
  volatile uint8_t frame[256];
  for (size_t i = 0; i < sizeof(frame); i++) frame[i] = (uint8_t)(depth + i);
  s_stackSink += frame[depth % sizeof(frame)];
  overflowStack(depth + 1);
}

// PANIC <abort|nullptr|canary|twdt|oom>: crash the device the chosen way so the
// boot-time crash forensics (lane O1) is exercised per kind. These run on the
// console/loop task; the tg_poll-deep variant is PANIC ... arm=turn (a hook O1
// wires). The union of the two studies' verb sets (verdict 2).
void panicNow(const String& kind) {
  Serial.printf("PANIC %s - crashing now\n", kind.c_str());
  Serial.flush();
  delay(30);   // let the line reach the host before the device dies
  if (kind == "abort") {
    abort();
  } else if (kind == "nullptr") {
    volatile int* p = nullptr;
    *p = 1;                                  // LoadProhibited/StoreProhibited
  } else if (kind == "canary") {
    overflowStack(0);                        // unbounded recursion -> FreeRTOS stack-canary reset
  } else if (kind == "twdt") {
    esp_task_wdt_add(nullptr);
    for (;;) {}                              // starve the task watchdog -> TASK_WDT reset
  } else if (kind == "oom") {
    for (;;) { void* q = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL); if (!q) break; }
    volatile int* p = nullptr; *p = 1;       // after internal heap is gone, an alloc-fail site aborts
  } else {
    Serial.println("PANIC: kind must be abort|nullptr|canary|twdt|oom");
    Serial.flush();
    return;
  }
  esp_restart();   // defensive: never reached
}

// NVSFILL <entries>: write <entries> small keys to a SCRATCH nvs namespace with
// the raw IDF API, bypassing the app's config path and its reserve (critique
// E1), so the NVS-full class (the Telegram replay loop, the usage-ledger loss)
// reproduces in seconds. NVSFILL 0 erases the scratch namespace. Reports the
// partition's free entries before and after.
void nvsFill(int entries) {
  nimbus::store::NvsUsage before;
  nimbus::sys::nvsUsage(before);
  nvs_handle_t h;
  esp_err_t e = nvs_open("nfill_scratch", NVS_READWRITE, &h);
  if (e != ESP_OK) { Serial.printf("NVSFILL ERR open %d\n", (int)e); Serial.flush(); return; }
  if (entries <= 0) {
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
    nimbus::store::NvsUsage after;
    nimbus::sys::nvsUsage(after);
    Serial.printf("NVSFILL cleared freeEntries %u->%u\n",
                  (unsigned)before.freeBytes, (unsigned)after.freeBytes);
    Serial.flush();
    return;
  }
  int wrote = 0;
  for (int i = 0; i < entries; i++) {
    char key[16];
    snprintf(key, sizeof(key), "k%d", i);
    if (nvs_set_u32(h, key, (uint32_t)i) != ESP_OK) break;   // partition full
    wrote++;
  }
  esp_err_t ce = nvs_commit(h);
  nvs_close(h);
  nimbus::store::NvsUsage after;
  nimbus::sys::nvsUsage(after);
  Serial.printf("NVSFILL wrote=%d commit=%d freeEntries %u->%u full=%d\n",
                wrote, (int)ce, (unsigned)before.freeBytes, (unsigned)after.freeBytes,
                int(wrote < entries));
  Serial.flush();
}

// TGINJECT <json>: feed a raw getUpdates page through the receive path. The full
// path (media, albums, the offset commit) is the telegram.cpp owner's hook; until
// that is wired, parse the page here (the host-tested parser) and run text and
// command updates through the public inject queue, reporting the per-type shape
// so the leg is never a silent pass.
// TGARCDROP <chat>: that chat's Telegram archive folder removed (lane E2-Z78: the L19 whole-listing leg seeds a
// synthetic chat with one big day and drops it with this verb after, failed or not). removeTree reads each folder
// under one card-lock take (seconds for a day of a few hundred entries: web pages answer busy and a turn waits
// meanwhile), then removes the files one lock take each; the loop leaves the watchdog for the drop and is put back
// on every path. Test images only; the archive keeps everything otherwise.
void tgArcDrop(String chat) {
  chat.trim();
  const std::string c(chat.c_str());
  if (!nimbus::tgarc::isTelegramChat(c)) { reply("TGARCDROP ERR bad chat"); return; }
  esp_task_wdt_delete(nullptr);   // one remove per file: seconds for a big day (as CARDTIME)
  const bool ok = agent::tgarchive::cardFs().removeTree(nimbus::tgarc::chatDirPath(c));
  esp_task_wdt_add(nullptr);
  reply(String("TGARCDROP ") + c.c_str() + (ok ? " removed" : " failed"));
}

void tgInject(const String& json) {
  if (s_h.tgInjectRaw) { reply(s_h.tgInjectRaw(json)); return; }
  std::vector<nimbus::tg::Update> ups;
  bool ok = false, trunc = false;
  if (!nimbus::tg::parseUpdates(json.c_str(), json.length(), ups, ok, trunc) || !ok) {
    Serial.printf("TGINJECT parse FAILED ok=%d trunc=%d\n", int(ok), int(trunc));
    Serial.flush();
    return;
  }
  int text = 0, media = 0, injected = 0;
  using Kind = nimbus::tg::Attachment::Kind;
  for (const auto& u : ups) {
    if (u.attachment.kind != Kind::None) { media++; continue; }
    if (u.text.size()) {
      text++;
      if (agent::telegram::injectMessage(String(u.chatId.c_str()), String(u.text.c_str()))) injected++;
    }
  }
  Serial.printf("TGINJECT parsed=%u text=%d media=%d injected=%d trunc=%d "
                "(media/albums need the telegram receive hook - lane R)\n",
                (unsigned)ups.size(), text, media, injected, int(trunc));
  Serial.flush();
}

// BUDGET <bytes> | BUDGET 0: pin every wire's request body budget (lane W, v5.1.2), so a
// HIL or bench leg calibrated to a figure (A07/A08, test_l78: BUDGET 85000) keeps it
// whatever the head's own budget is; 0 gives every request its own budget back.
void budgetTest(String arg) {
  arg.trim();
  const long n = arg.toInt();
  if (arg == "0") {
    agent::providers::setTestBudgetOverride(0);
    reply("BUDGET off");
    return;
  }
  if (n < 1000 || n > 4000000) { reply("BUDGET usage: BUDGET <bytes 1000..4000000> | BUDGET 0"); return; }
  agent::providers::setTestBudgetOverride((uint32_t)n);
  reply(String("BUDGET ") + n);
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
// AIDREAD <project> <name> <column> <from> <to> <sum>: files.read's CSV form run the way the tool
// runs it (files::tableReadNow: the scan takes the card lock per 4 KB read, never across it);
// prints the reply's tail line and the longest hold of one read (RB-REC4's bench row: under
// 150 ms during a filtered read of a 300 KB year file).
void aidReadCmd(const String& args) {
  char project[33], name[65], column[33], from[24], to[24], sum[65];
  if (sscanf(args.c_str(), "%32s %64s %32s %23s %23s %64s", project, name, column, from, to, sum) != 6) {
    reply("AIDREAD usage: AIDREAD <project> <name> <column> <from> <to> <sum>");
    return;
  }
  JsonDocument d;
  d["column"] = column;
  d["from"] = from;
  d["to"] = to;
  d["sum"] = sum;
  nimbus::orch::aids::CsvQuery q;
  std::string out;
  if (!nimbus::orch::aids::e1::queryArgs(d.as<JsonObjectConst>(), 0, q, out)) {
    reply(String("AIDREAD ms=0 ok=0 ") + out.c_str());
    return;
  }
  const uint32_t t0 = millis();
  const bool ok = agent::files::tableReadNow(project, name, q, out);
  const uint32_t ms = millis() - t0;
  uint32_t reads = 0, longestUs = 0;
  agent::files::lastScanStats(reads, longestUs);
  const size_t at = out.rfind("\nrows ");
  Serial.printf("AIDREAD ms=%lu ok=%d reads=%u longest_hold_us=%u reply_bytes=%u\n", (unsigned long)ms, ok ? 1 : 0,
                (unsigned)reads, (unsigned)longestUs, (unsigned)out.size());
  Serial.printf("AIDREAD tail %s\n", at == std::string::npos ? out.substr(0, 200).c_str() : out.substr(at + 1, 240).c_str());
}

// TOOLS?: the tool manifest an owner turn's head gets (the registry's specs for an admin
// chat, minus the tools the loop never advertises, under their wire names), one JSON
// object per line between TOOLS BEGIN and TOOLS END, chunked for the shared serial.
// tools/gen_tool_manifest_fixture.py turns a capture into the host suites' fixture.
void toolsManifest() {
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("serial", nimbus::orch::Role::Admin);
  const std::vector<nimbus::orch::ToolRegistry::Spec> specs = agent::memory::registry().toolSpecsFor(owner);
  size_t n = 0, bytes = 0;
  for (const auto& sp : specs)
    if (!agent::loopToolHidden(sp.name)) {
      ++n;
      bytes += sp.name.size() + sp.description.size() + sp.schemaJson.size();
    }
  Serial.printf("TOOLS BEGIN n=%u bytes=%u\n", (unsigned)n, (unsigned)bytes);
  Serial.flush();
  for (const auto& sp : specs) {
    if (agent::loopToolHidden(sp.name)) continue;
    JsonDocument d;
    d["name"] = agent::loopToolName(sp.name);
    d["description"] = sp.description;
    d["schema"] = sp.schemaJson;
    std::string line;
    serializeJson(d, line);
    for (size_t i = 0; i < line.size(); i += 256) {
      Serial.write((const uint8_t*)line.data() + i, std::min<size_t>(256, line.size() - i));
      Serial.flush();
      delay(5);
    }
    Serial.print("\n");
  }
  Serial.print("TOOLS END\n");
  Serial.flush();
}
#endif

// CAPTEST <tokens> | CAPTEST 0: cap the first attempt of every provider request, so a
// live turn is cut on demand and the retry-with-headroom path runs; 0 ends the cap.
void capTest(String arg) {
  arg.trim();
  if (arg == "0") {
    agent::providers::setTestFirstAttemptCap(0);
    reply("CAPTEST off");
    return;
  }
  const long n = arg.toInt();
  if (n <= 0) { reply("CAPTEST usage: CAPTEST <tokens> | CAPTEST 0"); return; }
  agent::providers::setTestFirstAttemptCap((uint32_t)n);
  reply(String("CAPTEST ") + n);
}

// PROVFAULT <api-host> <status> <json body> | PROVFAULT off: answer a provider
// host with a canned HTTP status + body (lane K hook: typed errors - credit
// balance, overload, rate limit) instead of the network, until cleared.
void provFault(String arg) {
  arg.trim();
  if (arg == "off") {
    agent::providers::clearTestStatusOverride();
    reply("PROVFAULT off");
    return;
  }
  const int a = arg.indexOf(' ');
  const int b = a < 0 ? -1 : arg.indexOf(' ', a + 1);
  if (a <= 0 || b < 0) { reply("PROVFAULT usage: PROVFAULT <api-host> <status> <json body> | off"); return; }
  const String host = arg.substring(0, a);
  const int status = arg.substring(a + 1, b).toInt();
  const String body = arg.substring(b + 1);
  if (status < 100 || status > 599) { reply("PROVFAULT status must be 100..599"); return; }
  agent::providers::setTestStatusOverride(std::string(host.c_str()), status, std::string(body.c_str()));
  Serial.printf("PROVFAULT %s %d armed (%u B body)\n", host.c_str(), status, (unsigned)body.length());
  Serial.flush();
}

// HOSTVIA <host> <address>:<port> | HOSTVIA off | HOSTVIA ? (lane E2-LAN1): every TLS dial to that host goes to the
// bench's own server on the local network (nimbus/net/test_route.h), which holds the provider key. RAM only.
void hostVia(String arg) {
  namespace tr = nimbus::net::testroute;
  arg.trim();
  if (arg != "?") nimbus::tlsresume::forget();   // no TLS session goes from the bench's server to the real one, or back
  if (arg == "off") tr::clear();
  else if (arg.length() && arg != "?" && !tr::set(std::string(arg.c_str()))) {
    reply("HOSTVIA usage: HOSTVIA <host> <private address>:<port> | off | ?");
    return;
  }
  String said;
  if (const auto* all = tr::inForce().load())
    for (const tr::Route& r : *all)
      said += (said.length() ? ", " : "") + String(r.host.c_str()) + " by " + r.addr.c_str() + ":" + String((unsigned)r.port);
  Serial.printf("HOSTVIA %s\n", said.length() ? said.c_str() : "off");
  Serial.flush();
}

// UNSENT <api-host> | UNSENT off (L19-14): every request to that API host fails as
// "not sent" - its first write left 0 bytes - with nothing sent, so the Unsent class
// (at most one resend once the largest block recovers, no host switch, one honest
// reply) runs on demand. PROVFAULT off clears it too (it is the same override).
void unsentTest(String arg) {
  arg.trim();
  if (arg == "off") {
    agent::providers::clearTestStatusOverride();
    reply("UNSENT off");
    return;
  }
  if (!arg.length() || arg.indexOf(' ') >= 0) { reply("UNSENT usage: UNSENT <api-host> | off"); return; }
  agent::providers::setTestStatusOverride(std::string(arg.c_str()), agent::providers::kTestUnsentStatus, "");
  reply(String("UNSENT ") + arg + " armed");
}

// VISIONCHECK <path on the card> (L19-8): one photo caption through the real
// caption step (its provider walk and the one per-provider park), so a bench leg sees
// which provider it asked, or why it asked none, without a Telegram photo. The
// request may take seconds on the console's loop task, so the watchdog lets go of
// the loop for that one call (as SPKSAY and MICREC do).
void visionCheck(String path) {
  path.trim();
  esp_task_wdt_delete(nullptr);
  const String d = agent::vision::describeImage(path.c_str(), "image/jpeg", &solide::storage::activeFs(), "");
  esp_task_wdt_add(nullptr);
  Serial.printf("VISIONCHECK described=%u why=%s\n", (unsigned)d.length(), agent::vision::failWords().c_str());
  Serial.flush();
}

// IMGMODE native|caption|upload|inline | IMGMODE? (lane E, R1): RAM-only switches for
// the bench legs. native/caption: photos go to the head as images, or every photo
// through the caption step (the PROVFAULT legs need the captioner on the path);
// upload/inline: an Anthropic head uploads each photo once (the Files API) or
// re-sends it inline every round (the heap trace compares both). IMGMODE? also
// reports the photo record queue and the uploads waiting for deletion.
void imgMode(String arg) {
  arg.trim();
  if (arg == "native") agent::vision::setNative(true);
  else if (arg == "caption") agent::vision::setNative(false);
  else if (arg == "upload") agent::vision::setUploadOnce(true);
  else if (arg == "inline") agent::vision::setUploadOnce(false);
  else if (arg.length() && arg != "?") { reply("IMGMODE usage: IMGMODE native|caption|upload|inline|?"); return; }
  Serial.printf("IMGMODE native=%d upload=%d head=%d records=%u deletes=%u lastErr=%s\n",
                agent::vision::native() ? 1 : 0, agent::vision::uploadOnce() ? 1 : 0,
                agent::vision::nativeHead() ? 1 : 0, (unsigned)agent::vision::recordQueue().size(),
                (unsigned)agent::providers::pendingUploadDeletes(), agent::vision::lastErrJson().c_str());
  Serial.flush();
}

// PARK? | PARK clear (L19-8): list the one per-provider park (one line per provider:
// kind, HTTP status, closed seams, seconds to the re-check, pause causes), or end every
// park and latch and save the file without them (pauses stay), so a bench leg leaves
// no closed provider behind for the next one.
// HEAPWALK? (lane E2-Z22): the internal heap's used blocks by size, how many hold a file path (by content:
// "/mem", "/data", "/log", "/littlefs", "/sd", never any other content, which may be a key), up to ten sample
// paths, and the twelve largest used blocks. The walker runs with the heap locked: it only fills static tables.
namespace heapwalk {
constexpr int kBuckets = 12;   // <=16, 32, 64, 128, 256, 512, 1K, 2K, 4K, 8K, 16K, more
struct Tally { uint32_t n[kBuckets] = {0}, bytes[kBuckets] = {0}; uint32_t pathN = 0, pathBytes = 0;
               uint32_t usedN = 0, usedBytes = 0, freeN = 0, freeBytes = 0;
               char sample[10][48] = {{0}}; uint32_t sampleSize[10] = {0}; int samples = 0;
               uint32_t bigSize[12] = {0}; uintptr_t bigPtr[12] = {0}; bool bigPath[12] = {false};
               char text[48][64] = {{0}}; uint32_t textSize[48] = {0}; int texts = 0; uint32_t textN = 0; };
Tally* s_t = nullptr;   // PSRAM, taken at the first walk (no internal .bss for a test verb)
int bucketOf(size_t n) { int b = 0; size_t lim = 16; while (b < kBuckets - 1 && n > lim) { ++b; lim <<= 1; } return b; }
const char* pathIn(const uint8_t* p, size_t n) {
  static const char* kRoots[] = {"/mem/", "/data", "/log/", "/littlefs", "/sd/"};
  const size_t lim = n < 64 ? n : 64;
  for (size_t i = 0; i + 4 < lim; ++i) {
    if (p[i] != '/') continue;
    for (const char* r : kRoots) {
      const size_t rl = strlen(r);
      if (i + rl <= lim && memcmp(p + i, r, rl) == 0) return reinterpret_cast<const char*>(p + i);
    }
  }
  return nullptr;
}
// A small block that reads as text (24 or more printable bytes in a row from its start, after an optional
// 4 B length): counted, and up to 48 kept with every run of 16 or more letters or digits replaced by "#",
// so no key or token can be printed.
size_t printableRun(const uint8_t* p, size_t n, size_t start) {
  size_t run = 0;
  while (start + run < n && p[start + run] >= 0x20 && p[start + run] < 0x7f) ++run;
  return run;
}
bool wordChar(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }
// Copies `run` bytes into `out` (63 B), every run of 16 or more word characters cut to one "#".
void redactInto(char* out, const uint8_t* p, size_t run) {
  int o = 0, word = 0;
  for (size_t i = 0; i < run && o < 62; ++i) {
    const char c = (char)p[i];
    word = wordChar(c) ? word + 1 : 0;
    if (word == 16) { o -= 15; out[o++] = '#'; continue; }
    if (word < 16) out[o++] = c;
  }
  out[o] = 0;
}
void noteText(Tally& t, const uint8_t* p, size_t n) {
  for (size_t start : {(size_t)0, (size_t)4, (size_t)8}) {
    const size_t run = printableRun(p, n, start);
    if (run < 24) continue;
    t.textN++;
    if (t.texts < 48) {
      redactInto(t.text[t.texts], p + start, run);
      t.textSize[t.texts++] = (uint32_t)n;
    }
    return;
  }
}
bool walkCb(walker_heap_into_t, walker_block_info_t b, void*) {
  Tally& t = *s_t;
  if (!b.used) { t.freeN++; t.freeBytes += b.size; return true; }
  t.usedN++; t.usedBytes += b.size;
  const int k = bucketOf(b.size);
  t.n[k]++; t.bytes[k] += b.size;
  const char* path = pathIn(static_cast<const uint8_t*>(b.ptr), b.size);
  if (path) {
    t.pathN++; t.pathBytes += b.size;
    if (t.samples < 10) {
      int j = 0;
      const char* end = static_cast<const char*>(b.ptr) + b.size;
      for (; j < 47 && path + j < end && path[j] >= 0x20 && path[j] < 0x7f; ++j) t.sample[t.samples][j] = path[j];
      t.sample[t.samples][j] = 0;
      t.sampleSize[t.samples++] = b.size;
    }
  }
  if (!path && b.size >= 24 && b.size <= 128) noteText(t, static_cast<const uint8_t*>(b.ptr), b.size);
  for (int i = 0; i < 12; ++i) {
    if (b.size > t.bigSize[i]) {
      for (int m = 11; m > i; --m) { t.bigSize[m] = t.bigSize[m - 1]; t.bigPtr[m] = t.bigPtr[m - 1]; t.bigPath[m] = t.bigPath[m - 1]; }
      t.bigSize[i] = b.size; t.bigPtr[i] = (uintptr_t)b.ptr; t.bigPath[i] = path != nullptr;
      break;
    }
  }
  return true;
}
void run() {
  if (!s_t) s_t = static_cast<Tally*>(heap_caps_malloc(sizeof(Tally), MALLOC_CAP_SPIRAM));
  if (!s_t) { Serial.printf("HEAPWALK? no PSRAM\n"); return; }
  *s_t = Tally();
  heap_caps_walk(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, walkCb, nullptr);
  const Tally& t = *s_t;
  Serial.printf("HEAPWALK used=%u/%uB free=%u/%uB pathBlocks=%u/%uB\n", (unsigned)t.usedN, (unsigned)t.usedBytes,
                (unsigned)t.freeN, (unsigned)t.freeBytes, (unsigned)t.pathN, (unsigned)t.pathBytes);
  Serial.printf("HEAPWALK buckets(n:bytes) ");
  size_t lim = 16;
  for (int k = 0; k < kBuckets; ++k, lim <<= 1) Serial.printf("<=%u:%u:%u ", (unsigned)lim, (unsigned)t.n[k], (unsigned)t.bytes[k]);
  Serial.printf("\n");
  for (int i = 0; i < t.samples; ++i) Serial.printf("HEAPWALK path %u B %s\n", (unsigned)t.sampleSize[i], t.sample[i]);
  Serial.printf("HEAPWALK textBlocks=%u (<=128 B)\n", (unsigned)t.textN);
  for (int i = 0; i < t.texts; ++i) Serial.printf("HEAPWALK text %u B %s\n", (unsigned)t.textSize[i], t.text[i]);
  for (int i = 0; i < 12 && t.bigSize[i]; ++i)
    Serial.printf("HEAPWALK big %u B at 0x%08x%s\n", (unsigned)t.bigSize[i], (unsigned)t.bigPtr[i], t.bigPath[i] ? " path" : "");
  Serial.printf("HEAPWALK? done\n");
  Serial.flush();
}
}  // namespace heapwalk

// BATTPIN? [n] [pin] (lane E2-Z69): the battery sense pin read n times (default 20) in each pull configuration, with
// the pad's pull bits read back while the pull is set: plain, the digital pull-down, the RTC pad's pull-down, both,
// both after a re-configuration of the ADC channel, the digital pull-up; min/avg/max mV each; then the firmware's
// held-fraction verdict (power::senseLineDivided). No static buffer.
void battPinRun(int pin, int n, const char* name, int mode) {
  const gpio_num_t g = gpio_num_t(pin);
  if (mode == 1 || mode == 3 || mode == 4) gpio_pulldown_en(g);
  if (mode == 2 || mode == 3 || mode == 4) rtc_gpio_pulldown_en(g);
  if (mode == 4) analogSetPinAttenuation(pin, ADC_11db);   // the core re-configures the channel
  if (mode == 5) gpio_pullup_en(g);
  delayMicroseconds(100);
  const uint32_t mux = REG_READ(IO_MUX_GPIO0_REG + 4 * pin);   // the S3's IO_MUX registers are 4 B apart
  uint32_t mn = 0xFFFFFFFF, mx = 0, acc = 0;
  for (int i = 0; i < n; i++) {
    const uint32_t v = analogReadMilliVolts(pin);
    acc += v;
    mn = v < mn ? v : mn;
    mx = v > mx ? v : mx;
  }
  gpio_pulldown_dis(g);
  rtc_gpio_pulldown_dis(g);
  gpio_pullup_dis(g);
  Serial.printf("BATTPIN %s n=%d min=%lu avg=%lu max=%lu iomux_pd=%d iomux_pu=%d\n", name, n, (unsigned long)mn,
                (unsigned long)(acc / n), (unsigned long)mx, int((mux & FUN_PD) != 0), int((mux & FUN_PU) != 0));
}

uint32_t battPinAvg(int pin, int n, bool pulledDown) {
  if (pulledDown) gpio_pulldown_en(gpio_num_t(pin));
  delayMicroseconds(100);
  uint32_t acc = 0;
  for (int i = 0; i < n; i++) acc += analogReadMilliVolts(pin);
  if (pulledDown) gpio_pulldown_dis(gpio_num_t(pin));
  return acc / uint32_t(n);
}

void battPinProbe(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  int n = arg.length() ? (sp < 0 ? arg : arg.substring(0, sp)).toInt() : 20;
  const int pin = sp > 0 ? arg.substring(sp + 1).toInt() : 4;
  n = n < 1 ? 1 : (n > 200 ? 200 : n);
  const uint32_t open = battPinAvg(pin, n, false), held = battPinAvg(pin, n, true);
  const uint32_t after = battPinAvg(pin, n, false);   // the open level after, as the probe brackets it
  const uint32_t rt = agent::store::battRtop(), rb = agent::store::battRbot();
  Serial.printf("BATTPIN verdict open=%lu held=%lu after=%lu permille=%lu min_permille=%lu divided=%d\n",
                (unsigned long)open, (unsigned long)held, (unsigned long)after,
                (unsigned long)(open ? held * 1000u / open : 0),
                (unsigned long)nimbus::power::heldFractionMinPermille(rt, rb),
                int(nimbus::power::senseLineDivided(open, held, after, rt, rb)));
  const char* const names[] = {"plain", "gpio_pd", "rtc_pd", "both_pd", "both_pd_reconfig", "gpio_pu"};
  for (int m = 0; m < 6; m++) battPinRun(pin, n, names[m], m);
  battPinRun(pin, n, "plain_after", 0);
  Serial.printf("BATTPIN? done pin=%d\n", pin);
  Serial.flush();
}

void parkTest(String arg) {
  arg.trim();
  const uint32_t now = (uint32_t)millis();
  if (arg == "clear") {
    nimbus::orch::providerPark().forgetParks(now);
    reply("PARK cleared");
    return;
  }
  nimbus::orch::ParkEntry e[nimbus::orch::ProviderPark::kMaxProviders];
  const size_t n = nimbus::orch::providerPark().snapshot(e, nimbus::orch::ProviderPark::kMaxProviders, now);
  for (size_t i = 0; i < n; i++)
    Serial.printf("PARK %s kind=%s status=%d seams=0x%02x recheckS=%u paused=%u\n", e[i].provider,
                  nimbus::orch::parkKindSlug(e[i].kind), e[i].httpStatus, (unsigned)e[i].seamMask,
                  (unsigned)(e[i].recheckInMs / 1000), (unsigned)nimbus::orch::providerPark().pausedBy(e[i].provider));
  Serial.printf("PARK? providers=%u\n", (unsigned)n);
}

// FLSTAT <path>: lane C2's bench seam for the stores that moved out of settings
// storage. Stats a file on the internal flash (LittleFS, never the card, which FSTAT
// reads when one is mounted): "FLSTAT <path> exists=<0|1> bytes=<n>".
void flashStat(String path) {
  path.trim();
  bool exists = LittleFS.exists(path.c_str());
  size_t bytes = 0;
  if (exists) {
    File f = LittleFS.open(path.c_str(), FILE_READ);
    exists = (bool)f;
    if (f) { bytes = f.size(); f.close(); }
  }
  Serial.printf("FLSTAT %s exists=%d bytes=%u\n", path.c_str(), int(exists), (unsigned)bytes);
  Serial.flush();
}

// BATTFLAP <n> [stepMv] (lane C2, BATTMODEL-CHURN): see Hooks::battFlap.
void battFlap(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  const int n = arg.toInt();
  const int step = sp > 0 ? arg.substring(sp + 1).toInt() : 0;
  if (n <= 0 || n > 1000) { reply("BATTFLAP usage: BATTFLAP <1..1000> [stepMv]"); return; }
  reply(s_h.battFlap ? s_h.battFlap(n, step) : String("ERR battflap unavailable"));
}

// SPENDSET's count seeds (prov, day, the overall count); false when it printed the usage.
static bool spendSeed(const String& arg) {
  if (arg.startsWith("prov ")) {
    String rest = arg.substring(5);
    rest.trim();
    const int sp = rest.indexOf(' ');
    const long long cents = sp > 0 ? atoll(rest.substring(sp + 1).c_str()) : -1;
    if (sp <= 0 || cents < 0) { reply("SPENDSET usage: SPENDSET prov <provider> <cents>"); return false; }
    agent::spend::testSetProviderSpent(rest.substring(0, sp).c_str(), (uint64_t)cents * 10000ULL);
    return true;
  }
  if (arg.startsWith("day ")) {
    const long long cents = atoll(arg.substring(4).c_str());
    if (cents < 0) { reply("SPENDSET usage: SPENDSET day <cents>"); return false; }
    agent::spend::testSetDaySpent((uint64_t)cents * 10000ULL);
    return true;
  }
  const long long cents = atoll(arg.c_str());
  if (cents < 0) { reply("SPENDSET usage: SPENDSET <cents> | limit <cents> | ?"); return false; }
  agent::spend::testSetSpent((uint64_t)cents * 10000ULL);
  return true;
}

// SPENDSET <cents> | SPENDSET limit <cents>|off | SPENDSET prov <provider> <cents> |
// SPENDSET day <cents> | SPENDSET file | SPENDSET?: the monthly spend limits' bench seam (lanes DEF,
// DEF2). <cents> seeds this month's overall count (a fresh episode when it lands at or
// over the ceiling); limit sets the ceiling as the owner would (off turns it off); prov
// seeds one provider's count; day seeds today's count; ? prints the state and the
// paid-call gate's consults and refusals per seam.
void spendSet(String arg) {
  arg.trim();
  if (arg == "file") {   // lane E2-SPD1: the spend file as stored (its ";f" group holds the owner's figures)
    Serial.printf("SPENDSET file %s\n", agent::spend::testFileText().c_str());
    Serial.flush();
    return;
  }
  if (arg == "limit off") {
    const bool ok = agent::spend::setLimitMicro(0);
    Serial.printf("SPENDSET limit off %s\n", ok ? "stored" : "NOT stored");
  } else if (arg.startsWith("limit ")) {
    String c = arg.substring(6);
    c.trim();
    const uint64_t micro = nimbus::orch::parseCeilingCents(std::string(c.c_str()));
    if (micro == 0) { reply("SPENDSET usage: SPENDSET limit <cents, 100 or more>"); return; }
    const bool ok = agent::spend::setLimitMicro(micro);
    Serial.printf("SPENDSET limit %s %s\n", c.c_str(), ok ? "stored" : "NOT stored");
  } else if (arg.length() && arg != "?" && !spendSeed(arg)) {
    return;
  }
  Serial.printf("SPENDSET %s\n", agent::spend::stateJson().c_str());
  String gate = "SPENDGATE";
  for (int i = 0; i < nimbus::orch::kSpendSeamCount; ++i) {
    const auto s = (nimbus::orch::SpendSeam)i;
    gate += String(" ") + nimbus::orch::spendSeamSlug(s) + "=" +
            nimbus::orch::paidGateConsults(s) + "/" + nimbus::orch::paidGateRefusals(s);
  }
  Serial.println(gate);
  Serial.flush();
}

// TZCHK <posix-tz> <epoch>: apply a POSIX TZ string (the same form the device's
// configTzTime sets) and print the local broken-down time for <epoch>, so a
// timezone leg (lane V) can assert the device's zone math - DST edges included -
// over serial without waiting for a routine to fire. Restores TZ afterward.
void tzCheck(const String& tz, long long epoch) {
  char saved[128] = {0};
  if (const char* cur = getenv("TZ")) strncpy(saved, cur, sizeof(saved) - 1);
  setenv("TZ", tz.c_str(), 1);
  tzset();
  time_t t = (time_t)epoch;
  struct tm lt, ut;
  localtime_r(&t, &lt);
  gmtime_r(&t, &ut);
  char buf[48];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &lt);
  // UTC offset without tm_gmtoff (absent in the ESP32 newlib): local - UTC of the
  // same instant, via mktime on a UTC-interpreted copy. tzset() above set TZ.
  const long offSec = (long)(mktime(&lt) - mktime(&ut));
  Serial.printf("TZCHK tz=%s epoch=%lld local=%s wday=%d isdst=%d off=%lds\n",
                tz.c_str(), epoch, buf, lt.tm_wday, lt.tm_isdst, offSec);
  Serial.flush();
  if (saved[0]) setenv("TZ", saved, 1); else unsetenv("TZ");
  tzset();
}

// CLOCK: skew the wall clock forward and hold it (nimbus/clock_skew.h has the forms), so a
// bench leg grades a cold start, an overnight compaction, the 04:00 rollover or a photo
// expiring with a real model and no waiting. Held: an SNTP resync lands the network time
// and clockSkewResync puts the skew back on top. Only the wall clock moves; millis()
// timers do not see the gap. Test builds only (this file); the release gate's ELF scan
// refuses a shipped image that links any clockSkew symbol (check_elf_symbols.py).
std::atomic<int32_t> s_clockSkew{0};   // held seconds, at most clockskew::kMaxSkewSec
bool s_clockSkewHooked = false;        // the SNTP callback is installed (once, on first use)

void clockSkewResync(struct timeval*) {
  const int32_t k = s_clockSkew.load();
  if (k <= 0) return;
  struct timeval now;
  gettimeofday(&now, nullptr);
  now.tv_sec += k;
  settimeofday(&now, nullptr);
}

void clockSkewShift(int64_t sec) {
  struct timeval now;
  gettimeofday(&now, nullptr);
  now.tv_sec += (time_t)sec;
  settimeofday(&now, nullptr);
}

void clockSkewReport() {
  const time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  char buf[24];
  strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &lt);
  Serial.printf("CLOCK skew=%ld epoch=%lld local=%s valid=%d\n", (long)s_clockSkew.load(), (long long)now, buf,
                int((int64_t)now >= nimbus::clockskew::kValidEpoch));
  Serial.flush();
}

// One forward step (CLOCK +N, CLOCK at HH:MM): refused on a clock that was never set, and
// past the held cap; nothing moves on a refusal.
void clockSkewForward(int64_t step) {
  namespace cs = nimbus::clockskew;
  int64_t held = 0;
  if ((int64_t)time(nullptr) < cs::kValidEpoch) { reply("CLOCK ERR the clock is not set yet (NTP or CLOCK <epoch>)"); return; }
  if (!cs::addSkew(s_clockSkew.load(), step, &held)) { reply("CLOCK ERR past the held cap of 3660 days"); return; }
  if (!s_clockSkewHooked) {
    sntp_set_time_sync_notification_cb(clockSkewResync);
    s_clockSkewHooked = true;
  }
  s_clockSkew.store((int32_t)held);
  clockSkewShift(step);
  clockSkewReport();
}

void clockSkewCmd(const String& arg) {
  namespace cs = nimbus::clockskew;
  const cs::Cmd c = cs::parse(arg.c_str());
  switch (c.op) {
    case cs::Op::Read: clockSkewReport(); return;
    case cs::Op::Forward: clockSkewForward(c.value); return;
    case cs::Op::At: {
      const time_t now = time(nullptr);
      const time_t at = cs::nextLocal(now, c.hour, c.minute);
      if (at <= now) { reply("CLOCK ERR cannot place that local time"); return; }
      clockSkewForward((int64_t)(at - now));
      return;
    }
    case cs::Op::Off:
      clockSkewShift(-(int64_t)s_clockSkew.exchange(0));
      clockSkewReport();
      return;
    case cs::Op::Set: {
      // The absolute form (HIL legs place the device with it): no skew is held after it.
      s_clockSkew.store(0);
      struct timeval tv = {(time_t)c.value, 0};
      settimeofday(&tv, nullptr);
      Serial.printf("CLOCK set epoch=%lld skew=0\n", (long long)c.value);
      Serial.flush();
      return;
    }
    default: reply("CLOCK usage: CLOCK? | CLOCK +<seconds> | CLOCK at HH:MM | CLOCK off | CLOCK <epoch>"); return;
  }
}

// WEBGUARD?: the web guard counters (nimbus/sys/web_guard.h). blocking= (a web request
// that waited for the card lock) and netUnderLock= (a network request started while
// holding it) must stay 0; busy= counts the degraded or 503 answers a held lock caused.
void webGuardStatus() {
  const agent::memory::WebGuardStats g = agent::memory::webGuardStats();
  char buf[224];
  snprintf(buf, sizeof buf,
           "WEBGUARD blocking=%u caller=0x%08x busy=%u netUnderLock=%u netCaller=0x%08x "
           "releases=%u webTask=%d watched=%d",
           (unsigned)g.webBlockingTakes, (unsigned)g.lastWebBlockingCaller, (unsigned)g.webBusy,
           (unsigned)g.netUnderLock, (unsigned)g.lastNetCaller, (unsigned)g.netLockReleases,
           g.webTaskKnown ? 1 : 0, g.webTaskWatched ? 1 : 0);
  reply(buf);
}

// TGGUARD?: the Telegram storm breakers since their RTC record was cleared (lane D):
// duplicates dropped, turns skipped at the hourly ceiling, pages acked unprocessed by
// the poison guard, crash resets counted against the page in flight, and whether a
// page is held for the rest of an album; whether the record has been read this boot
// and whether that boot found it intact. The bench storm legs read these.
void tgGuardStatus() {
  const agent::telegram::GuardStatus g = agent::telegram::guardStatus();
  Serial.printf("TGGUARD dups=%u ceiling=%u poison=%u tries=%u holding=%d booted=%d kept=%d\n",
                (unsigned)g.dupDrops, (unsigned)g.ceilingDrops, (unsigned)g.poisonAcks, (unsigned)g.tries,
                int(g.holding), int(g.booted), int(g.kept));
  Serial.flush();
}

// MODELS? | MODELS passive (lane H, R5): one line per provider slot with
// its model store header (fetch time, the firmware version that wrote it) and
// whether a refresh is queued or running, then the running version and build. "passive" runs
// the passive check now (weekly / after an update) instead of at boot + 10 min.
void modelsTest(const String& arg) {
  if (arg == "passive") {
    Serial.printf("MODELS passive queued=%d\n", agent::model_refresh::passiveCheckNow());
    Serial.flush();
    return;
  }
  for (const nimbus::orch::ProviderSlot& slot : nimbus::orch::kProviderSlots) {
    Serial.printf("MODELS %s fetchedAt=%lu fw=%s pending=%d\n", slot.slug,
                  (unsigned long)agent::model_refresh::fetchedAt(slot.slug),
                  agent::model_refresh::stampFw(slot.slug).c_str(), (int)agent::model_refresh::pending(slot.slug));
  }
  Serial.printf("MODELS? fw=%s build=%s\n", NIMBUS_FW_VERSION, NIMBUS_FW_BUILD);
  Serial.flush();
}

// ---- Lane RB-M2: bench link, card and log timing (LINKX, CARDTIME, LOGMS) ----------
// The rebuild PRD's latency model and storage gates read these figures from the bench
// (coverage/LINK-2026-11.md; the host side is tests/hil/test_link_budget.py and
// test_store_timing.py). Every exchange runs through the device's one provider transport
// (agent::deviceTransport(), the same TLS slot, 4 KB slices and pacing as a turn); its
// phase marks come from sys/link_time.h. The commands run on the console's loop task, so
// the watchdog lets go of the loop for the one call, as VISIONCHECK does.

constexpr const char* kLinkTimeHost = "api.anthropic.com";
constexpr const char* kLinkTimeModel = "claude-haiku-5-5";
constexpr uint32_t kLinkTimeReadWindowMs = 120000;   // Anthropic's read window (PRD section 7)
constexpr size_t kLinkTimeMaxBody = 512u * 1024u;
constexpr size_t kLinkTimeMaxPhotos = 4;
constexpr size_t kLinkTimeMaxPhotoBytes = 400u * 1024u;
constexpr const char* kLinkTimeDir = "/mem/rbm2";

// A filler that tokenizes like prose (about 4 B a token), never one repeated byte, and
// holds no character JSON would escape.
void linkTimeFiller(std::string& out, size_t n, uint32_t seed) {
  static const char* const kWords[] = {"the",     "owner",  "logged", "a",       "note",    "with",   "rice",
                                       "and",     "beans",  "at",     "noon",    "then",    "asked",  "for",
                                       "day",     "total",  "of",     "sugar",   "grams",   "walked", "morning",
                                       "coffee",  "label",  "photo",  "remind",  "garden",  "rain",   "kitchen",
                                       "tuesday", "budget", "file",   "notes",   "evening", "sleep",  "steps"};
  constexpr uint32_t kCount = sizeof(kWords) / sizeof(kWords[0]);
  uint32_t x = seed | 1u;
  out.reserve(out.size() + n + 16);
  const size_t end = out.size() + n;
  while (out.size() < end) {
    x = x * 1664525u + 1013904223u;
    out += kWords[(x >> 16) % kCount];
    out += ' ';
  }
  out.resize(end);
}

agent::HttpRequest linkTimeAntRequest(const char* method, const std::string& path) {
  agent::HttpRequest r;
  r.method = method;
  r.host = kLinkTimeHost;
  r.path = path;
  r.timeoutMs = kLinkTimeReadWindowMs;
  r.headers = {{"x-api-key", agent::deviceProviderDeps().key("anthropic")}, {"anthropic-version", "2023-06-01"}};
  return r;
}

size_t linkTimeBodyBytes(const agent::HttpRequest& r) {
  size_t n = r.body.size();
  for (const auto& sp : r.splices) n += sp.base64 ? ((sp.len + 2) / 3) * 4 : sp.len;
  return n;
}

// One exchange through the device transport; the answer's body lands in `resp`. The phase
// record is armed for this exchange only (sys/link_time.h); an exchange that never took the
// slot leaves it empty, so its phases print as -1, never another exchange's.
int linkTimeExchange(const agent::HttpRequest& req, std::string& resp, std::string& err) {
  agent::HttpResponse out;
  nimbus::linkTime::linkTimeLast = nimbus::linkTime::LinkTimePhases{};
  nimbus::linkTime::linkTimeArmed = true;
  esp_task_wdt_delete(nullptr);
  const bool ok = agent::deviceTransport().exec(req, out, err);
  esp_task_wdt_add(nullptr);
  nimbus::linkTime::linkTimeArmed = false;
  nimbus::linkTime::linkTimeLast.live = false;
  resp = out.body;
  return ok ? out.status : 0;
}

long linkTimeSpan(uint32_t from, uint32_t to) { return (from && to) ? (long)(to - from) : -1; }

// "LINKX <kind> code= body= conn= head= up= paced= wait= hdrs= read= total= err=": ms per
// phase of the exchange that just ran (-1 = the phase was not reached). wait is the
// provider's time from the last byte out to the status line.
void linkTimeReport(const char* kind, int code, size_t body, const std::string& err) {
  const nimbus::linkTime::LinkTimePhases& p = nimbus::linkTime::linkTimeLast;
  const uint32_t sent = p.body1 ? p.body1 : p.head;
  Serial.printf("LINKX %s code=%d body=%u conn=%ld head=%ld up=%ld paced=%u wait=%ld hdrs=%ld read=%ld total=%ld "
                "err=%s\n",
                kind, code, (unsigned)body, linkTimeSpan(p.start, p.conn), linkTimeSpan(p.conn, p.head),
                linkTimeSpan(p.body0, p.body1), (unsigned)p.paced, linkTimeSpan(sent, p.status),
                linkTimeSpan(p.status, p.hdrs), linkTimeSpan(p.hdrs, p.done), linkTimeSpan(p.start, p.done),
                err.empty() ? "-" : err.c_str());
  Serial.flush();
}

// The opening of a one-message request whose content follows; max_tokens 8 keeps the
// decode out of the figure.
std::string linkTimeMessagesHead() {
  return std::string("{\"model\":\"") + kLinkTimeModel + "\",\"max_tokens\":8,\"messages\":[{\"role\":\"user\",";
}

// LINKX pad <body bytes>: one text request of exactly that many body bytes.
void linkTimePad(size_t want, uint32_t seed) {
  agent::HttpRequest req = linkTimeAntRequest("POST", "/v1/messages");
  req.headers.push_back({"content-type", "application/json"});
  req.body = linkTimeMessagesHead() + "\"content\":\"Reply with the word ok. ";
  const std::string tail = "\"}]}";
  if (want > kLinkTimeMaxBody || want < req.body.size() + tail.size() + 16) {
    reply("LINKX ERR pad bytes out of range");
    return;
  }
  linkTimeFiller(req.body, want - req.body.size() - tail.size(), seed);
  req.body += tail;
  std::string resp, err;
  const int code = linkTimeExchange(req, resp, err);
  linkTimeReport("pad", code, linkTimeBodyBytes(req), code == 200 ? err : err + resp.substr(0, 120));
}

// A whole card file in PSRAM (photos for LINKX img and file); nullptr when it cannot be read.
uint8_t* linkTimeLoad(const String& path, size_t& len) {
  len = 0;
  agent::memory::LoopLock g(5000);
  if (!g) return nullptr;
  File f = agent::memory::dataFs().open(path.c_str(), FILE_READ);
  if (!f) return nullptr;
  const size_t n = f.size();
  uint8_t* buf = (n && n <= kLinkTimeMaxPhotoBytes) ? (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM) : nullptr;
  if (buf && f.read(buf, n) == n) len = n;
  f.close();
  if (!len && buf) { heap_caps_free(buf); buf = nullptr; }
  return buf;
}

struct LinkTimePhotos {
  uint8_t* bytes[kLinkTimeMaxPhotos] = {};
  size_t len[kLinkTimeMaxPhotos] = {};
  size_t n = 0;
  ~LinkTimePhotos() {
    for (size_t i = 0; i < n; i++) heap_caps_free(bytes[i]);
  }
  bool load(String paths) {
    paths.trim();
    while (paths.length() && n < kLinkTimeMaxPhotos) {
      int sp = paths.indexOf(' ');
      const String p = sp < 0 ? paths : paths.substring(0, sp);
      paths = sp < 0 ? String() : paths.substring(sp + 1);
      paths.trim();
      bytes[n] = linkTimeLoad(p, len[n]);
      if (!bytes[n]) return false;
      n++;
    }
    return n > 0;
  }
};

// LINKX img <pad bytes> <photo path>...: the inline photo request (each photo spliced
// as base64 at send time, as a turn's photos go) with a text block of pad bytes beside
// them: the album follow-up on a head with no file references.
void linkTimeImg(size_t pad, const String& paths, uint32_t seed) {
  LinkTimePhotos ph;
  if (pad > kLinkTimeMaxBody || !ph.load(paths)) {
    reply("LINKX ERR img: pad out of range or a photo could not be read (at most 4, 400 KB each)");
    return;
  }
  agent::HttpRequest req = linkTimeAntRequest("POST", "/v1/messages");
  req.headers.push_back({"content-type", "application/json"});
  req.body = linkTimeMessagesHead() + "\"content\":[";
  for (size_t i = 0; i < ph.n; i++) {
    req.body += "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"image/jpeg\",\"data\":\"";
    req.splices.push_back(agent::BodySplice{req.body.size(), ph.bytes[i], ph.len[i], true});
    req.body += "\"}},";
  }
  req.body += "{\"type\":\"text\",\"text\":\"Reply with the word ok. ";
  linkTimeFiller(req.body, pad, seed);
  req.body += "\"}]}]}";
  std::string resp, err;
  const int code = linkTimeExchange(req, resp, err);
  linkTimeReport("img", code, linkTimeBodyBytes(req), code == 200 ? err : err + resp.substr(0, 120));
}

// The value of a top-level "id" in a small JSON answer ("" when absent).
std::string linkTimeJsonId(const std::string& resp) {
  JsonDocument doc;
  if (deserializeJson(doc, resp)) return std::string();
  return std::string(doc["id"] | "");
}

// LINKX file <photo path>: one Files API upload (the multipart body the upload-once path
// builds), then its deletion, each reported.
void linkTimeFile(const String& path) {
  LinkTimePhotos ph;
  if (!ph.load(path)) { reply("LINKX ERR file: the photo could not be read"); return; }
  const std::string boundary = "rbm2linkx" + std::to_string((unsigned)esp_random());
  agent::HttpRequest req = linkTimeAntRequest("POST", "/v1/files");
  req.headers.push_back({"anthropic-beta", "files-api-2025-04-14"});
  req.headers.push_back({"content-type", "multipart/form-data; boundary=" + boundary});
  req.body = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"rbm2.jpg\"\r\n" +
             "Content-Type: image/jpeg\r\n\r\n";
  req.splices.push_back(agent::BodySplice{req.body.size(), ph.bytes[0], ph.len[0], false});
  req.body += "\r\n--" + boundary + "--\r\n";
  std::string resp, err;
  int code = linkTimeExchange(req, resp, err);
  linkTimeReport("file", code, linkTimeBodyBytes(req), code == 200 ? err : err + resp.substr(0, 120));
  const std::string id = code == 200 ? linkTimeJsonId(resp) : std::string();
  if (id.empty()) {   // a stored upload with no id cannot be deleted: say so on the delete's line
    if (code == 200) Serial.println("LINKX fdel code=0 body=0 conn=-1 head=-1 up=-1 paced=0 wait=-1 hdrs=-1 read=-1 "
                                    "total=-1 err=no file id in the upload answer");
    return;
  }
  agent::HttpRequest del = linkTimeAntRequest("DELETE", "/v1/files/" + id);
  del.headers.push_back({"anthropic-beta", "files-api-2025-04-14"});
  code = linkTimeExchange(del, resp, err);
  linkTimeReport("fdel", code, 0, err);
}

// LINKX get <host> <path>: a bodiless GET (the handshake to a host, e.g. Telegram's).
void linkTimeGet(const String& host, const String& path) {
  agent::HttpRequest req;
  req.method = "GET";
  req.host = host.c_str();
  req.path = path.c_str();
  req.timeoutMs = 20000;
  std::string resp, err;
  const int code = linkTimeExchange(req, resp, err);
  linkTimeReport("get", code, 0, err);
}

void linkTimeCmd(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  const String verb = sp < 0 ? arg : arg.substring(0, sp);
  String rest = sp < 0 ? String() : arg.substring(sp + 1);
  rest.trim();
  const uint32_t seed = esp_random();
  if (verb == "pad") { linkTimePad((size_t)rest.toInt(), seed); return; }
  if (verb == "img") {
    const int s2 = rest.indexOf(' ');
    if (s2 > 0) { linkTimeImg((size_t)rest.substring(0, s2).toInt(), rest.substring(s2 + 1), seed); return; }
  }
  if (verb == "file" && rest.length()) { linkTimeFile(rest); return; }
  if (verb == "get") {
    const int s2 = rest.indexOf(' ');
    if (s2 > 0) { linkTimeGet(rest.substring(0, s2), rest.substring(s2 + 1)); return; }
  }
  reply("LINKX usage: LINKX pad <bytes> | img <pad bytes> <path>... | file <path> | get <host> <path>");
}

// CARDTIME append <bytes> | read <bytes> <slice> | replace <bytes> | rawreplace <bytes>:
// one card operation under the card lock, as the transcript, the ledger and the legacy
// mirror will do it. wait = ms to take the lock; hold = ms the lock was held.
uint8_t* cardTimeBuffer(size_t n, char fill) {
  uint8_t* b = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  if (!b) return nullptr;
  for (size_t i = 0; i < n; i++) b[i] = (uint8_t)((i % 97 == 96) ? '\n' : fill + (char)(i % 23));
  return b;
}

void cardTimeAppend(size_t n) {
  uint8_t* b = cardTimeBuffer(n, 'a');
  if (!b) { reply("CARDTIME ERR no PSRAM"); return; }
  const uint32_t t0 = millis();
  size_t wrote = 0;
  uint32_t t1 = 0, t2 = 0;
  {
    agent::memory::LoopLock g(5000);
    t1 = millis();
    if (g) {
      fs::FS& fs = agent::memory::dataFs();
      fs.mkdir(kLinkTimeDir);
      File f = fs.open("/mem/rbm2/append.jsonl", FILE_APPEND);
      if (f) { wrote = f.write(b, n); f.close(); }
    }
    t2 = millis();
  }
  heap_caps_free(b);
  Serial.printf("CARDTIME append bytes=%u wrote=%u wait=%lu hold=%lu\n", (unsigned)n, (unsigned)wrote,
                (unsigned long)(t1 - t0), (unsigned long)(t2 - t1));
}

// The read file is written once (untimed) at the asked size, then read front to back in
// slices, each slice under its own hold, as the restart fill reads the transcript.
bool cardTimeEnsure(const char* path, size_t n) {
  agent::memory::LoopLock g(5000);
  if (!g) return false;
  fs::FS& fs = agent::memory::dataFs();
  File f = fs.open(path, FILE_READ);
  const bool same = f && f.size() == n;
  if (f) f.close();
  if (same) return true;
  uint8_t* b = cardTimeBuffer(n, 'r');
  if (!b) return false;
  fs.mkdir(kLinkTimeDir);
  File w = fs.open(path, FILE_WRITE);
  const bool ok = w && w.write(b, n) == n;
  if (w) w.close();
  heap_caps_free(b);
  return ok;
}

void cardTimeRead(size_t n, size_t slice) {
  const char* path = "/mem/rbm2/read.bin";
  if (!slice || slice > 65536 || !cardTimeEnsure(path, n)) { reply("CARDTIME ERR read setup"); return; }
  uint8_t* b = (uint8_t*)heap_caps_malloc(slice, MALLOC_CAP_SPIRAM);
  if (!b) { reply("CARDTIME ERR no PSRAM"); return; }
  size_t got = 0, slices = 0;
  uint32_t holdMax = 0, holdSum = 0;
  const uint32_t t0 = millis();
  while (got < n) {
    agent::memory::LoopLock g(5000);
    if (!g) break;
    const uint32_t h0 = millis();
    File f = agent::memory::dataFs().open(path, FILE_READ);
    if (!f || !f.seek(got)) break;
    const size_t r = f.read(b, slice);
    f.close();
    const uint32_t h = millis() - h0;
    holdSum += h;
    if (h > holdMax) holdMax = h;
    if (!r) break;
    got += r;
    slices++;
  }
  const uint32_t total = millis() - t0;
  heap_caps_free(b);
  Serial.printf("CARDTIME read bytes=%u got=%u slice=%u slices=%u total=%lu holdSum=%lu holdMax=%lu\n",
                (unsigned)n, (unsigned)got, (unsigned)slice, (unsigned)slices, (unsigned long)total,
                (unsigned long)holdSum, (unsigned long)holdMax);
}

// replace: the file store's whole-file replace (part file, rename, index rewrite) through
// agent::files::saveText. rawreplace: the same bytes as part file plus rename only, so
// replace minus rawreplace is the index write.
void cardTimeReplace(size_t n, bool raw) {
  uint8_t* b = cardTimeBuffer(n, 'p');
  if (!b) { reply("CARDTIME ERR no PSRAM"); return; }
  const std::string text((const char*)b, n);
  heap_caps_free(b);
  std::string err;
  bool ok = false;
  const uint32_t t0 = millis();
  uint32_t t1 = 0, t2 = 0;
  {
    agent::memory::LoopLock g(5000);
    t1 = millis();
    if (g && raw) {
      fs::FS& fs = agent::memory::dataFs();
      fs.mkdir(kLinkTimeDir);
      File f = fs.open("/mem/rbm2/replace.part", FILE_WRITE);
      ok = f && f.write((const uint8_t*)text.data(), n) == n;
      if (f) f.close();
      fs.remove("/mem/rbm2/replace.md");
      ok = ok && fs.rename("/mem/rbm2/replace.part", "/mem/rbm2/replace.md");
    } else if (g) {
      ok = agent::files::saveText("rbm2", "replace.md", text, err);
      if (!ok) agent::files::noteRefusal(err);   // a full store is noted, as every save path does
    }
    t2 = millis();
  }
  Serial.printf("CARDTIME %s bytes=%u ok=%d wait=%lu hold=%lu err=%s\n", raw ? "rawreplace" : "replace", (unsigned)n,
                (int)ok, (unsigned long)(t1 - t0), (unsigned long)(t2 - t1), err.empty() ? "-" : err.c_str());
}

void cardTimeCmd(String arg) {
  arg.trim();
  const int sp = arg.indexOf(' ');
  const String verb = sp < 0 ? arg : arg.substring(0, sp);
  String rest = sp < 0 ? String() : arg.substring(sp + 1);
  rest.trim();
  const size_t n = (size_t)rest.toInt();
  esp_task_wdt_delete(nullptr);
  if (n == 0 || n > 262144) reply("CARDTIME usage: CARDTIME append|replace|rawreplace <bytes> | read <bytes> <slice>");
  else if (verb == "append") cardTimeAppend(n);
  else if (verb == "read") cardTimeRead(n, (size_t)rest.substring(rest.indexOf(' ') + 1).toInt());
  else if (verb == "replace") cardTimeReplace(n, false);
  else if (verb == "rawreplace") cardTimeReplace(n, true);
  else reply("CARDTIME usage: CARDTIME append|replace|rawreplace <bytes> | read <bytes> <slice>");
  esp_task_wdt_add(nullptr);
  Serial.flush();
}

// Dispatch one complete command line (no trailing newline). Trims leading ws.
void dispatch(String line) {
  line.trim();
  if (line.length() == 0) return;
  if (line.startsWith("FSPUT ")) { fsputBegin(line.substring(6)); return; }
  if (line.startsWith("FSTAT ")) { fstat(line.substring(6)); return; }
  if (line == "EPISCAN" || line.startsWith("EPISCAN ")) { epiScan(line.substring(7)); return; }   // lane E2-Z73
  if (line.startsWith("EPIDUMP ")) { epiDump(line.substring(8)); return; }
  if (line.startsWith("EPIWALK ")) { epiWalk(line.substring(8)); return; }
  if (line == "EPIOUT") { epiOut(); return; }

  if (line == "PING") {
    reply("PONG");                                       // F13 liveness / reconnect probe
    return;
  }
  if (line.startsWith("SFXVOL ")) {
    // Set master speaker volume 0-100 (persisted; applies to SFX + TTS + beep).
    int v = line.substring(7).toInt();
    agent::store::setSfxVolume((uint8_t)(v < 0 ? 0 : v > 100 ? 100 : v));
    ::sfx::refreshConfig();
    Serial.printf("SFXVOL -> %u%%\n", agent::store::sfxVolume());
    return;
  }
  if (line.startsWith("SFX ")) {
    // Play a sound clip by event slug (bypasses the level gate - a test
    // affordance; still respects the speaker fault + voice mute).
    String slug = line.substring(4); slug.trim();
    String lowMemory;
    const bool ok = ::sfx::play(slug.c_str(), &lowMemory);
    Serial.printf("SFX %s -> %s (level=%u theme=%s tier=%s vol=%u)\n", slug.c_str(),
                  !ok ? "unknown slug" : lowMemory.length() ? lowMemory.c_str() : "queued", ::sfx::level(), ::sfx::theme(),
                  ::sfx::tierStr(), agent::store::sfxVolume());
    return;
  }
  if (line == "PLAY" || line.startsWith("PLAY ")) {
    // Music player drill (CUM-40): "PLAY" all of /music, "PLAY <name>" one track,
    // "PLAY stop|pause". WAV plays; MP3 needs the Helix decoder build.
    String arg = line.length() > 4 ? line.substring(5) : String(""); arg.trim();
    String low = arg; low.toLowerCase();
    if (low == "stop")       { music::stop();  Serial.println("PLAY stop"); }
    else if (low == "pause") { music::pause(); Serial.println("PLAY pause"); }
    else if (arg.length() == 0) { int n = music::playAll(); Serial.printf("PLAY all -> %d track(s), mp3=%s\n", n, music::mp3Supported() ? "yes" : "no"); }
    else { bool ok = nimbus::orch::validMusicName(arg.c_str()) && music::playNow({std::string(arg.c_str())}) >= 0; Serial.printf("PLAY %s -> %s\n", arg.c_str(), ok ? "queued" : "invalid name"); }
    return;
  }
  if (line == "STATUS") {
    const int  mode = s_h.mode ? s_h.mode() : 0;
    const bool wifi = s_h.wifiStaUp ? s_h.wifiStaUp() : false;
    const String ip = s_h.wifiIp ? s_h.wifiIp() : String("0.0.0.0");
    const int  rssi = s_h.rssi ? s_h.rssi() : 0;
    // Storage-tier + memory fields (docs/orchestrator-storage.md) so HIL can assert
    // the degraded/PSRAM paths without a camera: sd=present|absent, psram present,
    // vector count/cap, flashfull, and the internal-heap low-water mark (proves the
    // VDB working set is NOT eating the ~300 KB internal SRAM).
    agent::memory::Stats ms = agent::memory::stats();
    bool drainA = false, drainD = false; uint16_t restMv = 0;
    if (s_h.drainState) s_h.drainState(drainA, drainD, restMv);
    // ⚠ scr= sits AFTER heap= on purpose. tests/hil/device.py pins
    // "mode=<n> wifi=<n> ip=.. rssi=.. heap=.." exactly and only becomes
    // tolerant (.*?) after heap=, so a field inserted before that point turns
    // the whole existing HIL suite red.
    // It reports the driver that ACTUALLY bound, not the stored preference:
    // when the fail-soft path trips they differ, and that is precisely the case
    // a test has to be able to see.
    const char* scr = (s_h.screenIsTft && s_h.screenIsTft()) ? "tft" : "eink";
    // scrok= is the honest tri-state "panel is up AND answering" verdict (CUM-388/
    // 423), NOT the stored driver preference scr= reports: a wrong-variant flash
    // (Solide image on a Freenove) reads scr=tft while the controller is dead. It
    // reuses the same verdict the health "screen" row does, so a flasher / HIL can
    // catch the black-glass-but-online case instead of trusting scr= alone. Values:
    // 1 (answering), 0 (a disqualifier held), unknown (a shared-MISO board that
    // cannot self-check). Absent hook (never in a wired console build) defaults to 1
    // so a missing seam is not read as a false fault. Sits after heap= (tolerant), like scr=.
    const char* scrok =
        nimbus::display::scrokToken(s_h.panelResponding ? s_h.panelResponding()
                                                        : nimbus::display::Scrok::Yes);
    // board= is the compile-time SOLIDE_BOARD slug (pinout identity, distinct from
    // the runtime scr=). Appended at the very END so nothing before heap= shifts.
    // nvs=<used>/<total> nvsfree=<B> nvsfail=<n> (CUM-479) ride after it, in BYTES:
    // the settings partition's use (every namespace) and the writes that did not
    // land since boot, so a bench run can assert the owner-config headroom.
    nimbus::store::NvsUsage nvsU;
    nimbus::sys::nvsUsage(nvsU);
    // clk= (CUM-504) is 1 once the wall clock is real (SNTP synced; the same strict
    // memory::clockSynced test /api/state clock.synced uses), so a HIL leg can assert
    // "synced within 60 s of READY" over serial. Appended after board=.
#ifndef SOLIDE_BOARD
#define SOLIDE_BOARD solide_s3
#endif
#define NIMBUS_STR2(x) #x
#define NIMBUS_STR(x) NIMBUS_STR2(x)
    Serial.printf("STATUS fw=" NIMBUS_FW_VERSION " build=" NIMBUS_FW_BUILD " mode=%d wifi=%d ip=%s rssi=%d heap=%u scr=%s scrok=%s want=%s minheap=%u psram=%u "
                  "nvsdeg=%d sd=%s sdlost=%d vec=%d/%d flashfull=%d faults=0x%02x jobs=%d sfx=%s/%u/%s vol=%u sync=%s drain=%d/%d restmv=%u ota=%s lastOta=%s uptime=%lu board=%s "
                  "nvs=%u/%u nvsfree=%u nvsfail=%u clk=%d\n",
                  mode,
                  int(wifi), ip.c_str(), rssi, unsigned(ESP.getFreeHeap()),
                  scr, scrok, agent::store::screenModel().c_str(),
                  unsigned(ESP.getMinFreeHeap()), unsigned(ESP.getPsramSize()),
                  int(nimbus::sys::nvsDegraded()),
                  ms.sdPresent ? "present" : "absent", int(agent::memory::sdLost()),
                  ms.vectorCount, ms.maxVectors,
                  int(ms.flashFull), unsigned(nimbus::fault::mask()),
                  // READ-ONLY router job count. The only other reads were
                  // posture-scaled (bright=/seg=) or a different field
                  // entirely (/api/state's `jobs`), so there was no way to ask
                  // "are the sessions still there?" without feeding a frame,
                  // which itself refreshes them.
                  s_h.jobCount ? s_h.jobCount() : -1,
                  ::sfx::tierStr(), ::sfx::level(), ::sfx::theme(),
                  agent::store::sfxVolume(), sfxsync::statusStr(),
                  int(drainA), int(drainD), restMv,
                  otaupd::statusStr(), otaupd::lastResult().c_str(),
                  (unsigned long)millis(), NIMBUS_STR(SOLIDE_BOARD),
                  unsigned(nvsU.usedBytes), unsigned(nvsU.totalBytes), unsigned(nvsU.freeBytes),
                  unsigned(nimbus::sys::persistFailures()),
                  int(agent::memory::clockSynced()));
    Serial.flush();
    return;
  }
  if (line == "FAULT?") {
    // Resilience: report the injected-fault mask (which capabilities are simulated-absent).
    Serial.printf("FAULT mask=0x%02x", unsigned(nimbus::fault::mask()));
    for (uint8_t i = 0; i < nimbus::fault::COUNT; i++)
      if (nimbus::fault::active(nimbus::fault::Cap(i)))
        Serial.printf(" %s", nimbus::fault::name(nimbus::fault::Cap(i)));
    Serial.println();
    Serial.flush();
    return;
  }
  if (line == "SAFETY?") {
    // CUM-215: one-line summary of the Safety activity log + scoped allowlist so the
    // HIL suite can assert a verdict was recorded without opening the web UI.
    Serial.printf("SAFETY %s\n", agent::safety::consoleSummary().c_str());
    Serial.flush();
    return;
  }
  if (line.startsWith("FAULT ")) {
    // FAULT <sd|memory|mic|speaker|led|screen> <on|off>  |  FAULT clear
    // Marks a capability simulated-absent so its degraded path runs on demand.
    // Two program-2026-10-18 extensions precede the capability parse:
    //   FAULT sram_ballast <bytes>  (0 = release) pins internal SRAM down so the
    //     turn/loop heap gates run without unplugging RAM (study T6). Self-held
    //     here: up to 16 heap_caps internal blocks, never a fault cap.
    //   FAULT embed_fail <on|off>  an embedding-only outage (lane P wires it).
    //   FAULT scratch_fail <on|off>  the scratchpad file write fails.
    String rest = line.substring(6); rest.trim();
    // E2-Z10: FAULT sd stall - every card call blocks kStallMs (1.5 s) and then fails, at
    // the one gate both engines' card calls pass (the bench incident; the latch closes
    // after three). FAULT sd on fails each call at once there too; off/clear end both.
    // E2-Z57: FAULT sd wedge [boot] [ms]: after a write that returned OK every read fails (after ms, default 50)
    // until the card recovery's hand init (SPI-card images); "boot" keeps it across a restart. FAULT sd off ends it.
    if (rest.startsWith("sd wedge")) {
#if defined(NIMBUS_CARD_RECOVERY)
      String a = rest.substring(8); a.trim();
      const bool boot = a.startsWith("boot");
      if (boot) { a = a.substring(4); a.trim(); }
      nimbus::cardrec::setWedge(true, boot, a.length() ? (uint32_t)a.toInt() : 50u);
      Serial.printf("FAULT sd=wedge boot=%d card=%s\n", int(boot), nimbus::card::stateName());
#else
      Serial.println("FAULT sd wedge: no card recovery in this image (an SDMMC board)");
#endif
      Serial.flush();
      return;
    }
    // E2-Z63: FAULT sd on boot: from the next boot on, the card is held before memory opens (the flash tier with the
    // card present), until FAULT sd off or FAULT clear. This boot is not changed.
    if (rest.startsWith("sd on boot")) {
      setSdHeldAtBoot(true);
      Serial.println("FAULT sd=on boot: the card is held from the next boot on");
      Serial.flush();
      return;
    }
    // E2-F1: FAULT sd mbr once|always|off: the write of sector 0 (the partition table, which the format writes last)
    // fails without reaching the card; FAULT clear ends it too (src/sys/card_diag.h).
    if (rest.startsWith("sd mbr")) {
      String a = rest.substring(6); a.trim();
      using M = nimbus::carddiag::Sector0Fail;
      const M m = a == "once" ? M::Once : a == "always" ? M::Always : M::Off;
      nimbus::carddiag::setSector0Fail(m);
      Serial.printf("FAULT sd=mbr %s\n", m == M::Once ? "once" : m == M::Always ? "always" : "off");
      Serial.flush();
      return;
    }
    if (rest == "sd stall") {
      nimbus::card::setInject(nimbus::card::Inject::Stall);
      Serial.printf("FAULT sd=stall card=%s\n", nimbus::card::stateName());
      Serial.flush();
      return;
    }
    if (rest.startsWith("sram_ballast")) {
      String a = rest.substring(12); a.trim();
      faultSramBallast((size_t)a.toInt());
      return;
    }
    if (rest.startsWith("embed_fail")) {
      String a = rest.substring(10); a.trim();
      const bool on = !(a == "off" || a == "0" || a == "false");
      if (s_h.embedFail) reply(s_h.embedFail(on));
      else reply("FAULT embed_fail: not wired in this build (lane P)");
      return;
    }
    if (rest.startsWith("scratch_fail")) {
      String a = rest.substring(12); a.trim();
      const bool on = !(a == "off" || a == "0" || a == "false");
      if (s_h.scratchFail) reply(s_h.scratchFail(on));
      else reply("FAULT scratch_fail: not wired in this build");
      return;
    }
    if (rest == "clear" || rest == "none" || rest == "off") {
      // Every injected fault lives in the registry mask (embed_fail included), so
      // clearAll ends them all; the embedding outage also ends its pause, as
      // "FAULT embed_fail off" does, so the queue drains at once.
      const bool embedWas = nimbus::fault::active(nimbus::fault::EMBED_FAIL);
      nimbus::fault::clearAll();
      nimbus::card::setInject(nimbus::card::Inject::Off);
#if defined(NIMBUS_CARD_RECOVERY)
      nimbus::cardrec::setWedge(false, false, 0);   // E2-Z61: and the wedge seam, its boot word included
#endif
      setSdHeldAtBoot(false);   // E2-Z63: and the card held from boot
      nimbus::carddiag::setSector0Fail(nimbus::carddiag::Sector0Fail::Off);   // E2-F1: and the sector-0 seam
      if (embedWas && s_h.embedFail) s_h.embedFail(false);
      faultSramBallast(0);   // release any ballast too
      s_ttsMuted = false;    // and the AUDIOINJECT speech mute
      if (s_h.embedFail) s_h.embedFail(false);       // and the embedding outage
      if (s_h.scratchFail) s_h.scratchFail(false);   // and the scratchpad write failure (re-saves)
      agent::memory::applyConfig();
      Serial.println("FAULT cleared mask=0x00");
      Serial.flush();
      return;
    }
    int sp = rest.indexOf(' ');
    String capS = (sp < 0) ? rest : rest.substring(0, sp);
    String onS  = (sp < 0) ? String("on") : rest.substring(sp + 1); onS.trim();
    const bool on = !(onS == "off" || onS == "0" || onS == "false");
    nimbus::fault::Cap c;
    if (!nimbus::fault::parse(capS.c_str(), c)) {
      Serial.printf("FAULT unknown capability '%s' (sd|memory|mic|speaker|led|screen|sd_io|provider|relay_noslot|embed_fail)\n",
                    capS.c_str());
      Serial.flush();
      return;
    }
    nimbus::fault::set(c, on);
    if (c == nimbus::fault::SD) {
      nimbus::card::setInject(on ? nimbus::card::Inject::Fail : nimbus::card::Inject::Off);
      if (!on) setSdHeldAtBoot(false);   // E2-Z63: FAULT sd off ends the card held from boot
#if defined(NIMBUS_CARD_RECOVERY)
      if (!on) nimbus::cardrec::setWedge(false, false, 0);   // E2-Z57: FAULT sd off ends the wedge seam too
#endif
      agent::memory::applyConfig();   // re-apply degraded cap live
    }
    Serial.printf("FAULT %s=%d mask=0x%02x\n", nimbus::fault::name(c), int(on),
                  unsigned(nimbus::fault::mask()));
    Serial.flush();
    return;
  }
  if (line == "RENDER?") {
    int seg; bool single; bool dark; uint8_t bright;
    ringSummary(seg, single, dark, bright);
    const uint8_t screen = s_h.curScreen ? s_h.curScreen() : 0;
    const uint8_t post   = s_h.posture ? s_h.posture() : 0;
    Serial.printf("RENDER screen=%d posture=%d seg=%d single=%d dark=%d bright=%d\n",
                  int(screen), int(post), seg, int(single), int(dark), int(bright));
    Serial.flush();
    return;
  }
  if (line == "MENU?") {
    Serial.println(s_h.menuView ? s_h.menuView() : String("MENU (no hook)"));
    Serial.flush();
    return;
  }
  if (line == "LEDSTATE") {
    // Physical ring-layer diagnostic (vs RENDER?'s COMPOSED intent): reports what
    // the driver is ACTUALLY driving - is the raw showFrame layer live, or has it
    // gone stale and fallen back to a Pattern (e.g. a stuck white boot Pulse)?
    const solide::leds::State st = solide::leds::currentState();
    Serial.printf("LEDSTATE raw=%d pattern=%s rgb=%d,%d,%d bright=%d seg=%d alive=%d\n",
                  int(st.rawFrame),
                  solide::leds::patternName(solide::leds::Pattern(st.pattern)),
                  int(st.r), int(st.g), int(st.b), int(st.bright), st.segCount,
                  int(st.taskAlive));
    Serial.flush();
    return;
  }
  if (line == "LEDTEST") {
    // Eyes-on data-path test. TEST led only proves the RMT worker task exists;
    // it cannot distinguish a healthy task from DIN/DOUT swapped, a missing
    // common ground, or GPIO21 not reaching the first pixel. Patterns animate
    // on the driver's own task, so the main loop may block briefly here.
    const solide::leds::State before = solide::leds::currentState();
    solide::leds::clearFrame();
    solide::leds::setBrightness(40);
    const uint8_t rgb[3][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}};
    const char* names[3] = {"red", "green", "blue"};
    for (int i = 0; i < 3; ++i) {
      Serial.printf("LEDTEST %s\n", names[i]);
      Serial.flush();
      solide::leds::show(solide::leds::Pattern::Solid,
                         rgb[i][0], rgb[i][1], rgb[i][2]);
      delay(1000);
    }
    solide::leds::off();
    solide::leds::setBrightness(before.bright);
    Serial.println("LEDTEST done (expected: red, green, blue; normal control resumed)");
    Serial.flush();
    return;
  }
  if (line.startsWith("RINGANIM ")) {
    // CUM-42: select the working-ring animation variant so the five candidates can be
    // A/B'd on the physical ring / on-screen ring against the web simulator. 0=comet+
    // tail (default), 1=comet+sparks, 2=dual comet, 3=breathing arc, 4=fireflies.
    const int v = line.substring(9).toInt();
    if (v < 0 || v >= (int)nimbus::ring::kRunStyleCount) { reply("RINGANIM range 0-4"); return; }
    static const char* kNames[] = {"comet+tail", "comet+sparks", "dual-comet", "breathing-arc", "fireflies"};
    nimbus::hw::setRunStyle((nimbus::ring::RunStyle)v);
    Serial.printf("RINGANIM %d (%s)\n", v, kNames[v]);
    Serial.flush();
    return;
  }
  if (line.startsWith("TURN ")) {
    String t = line.substring(5);
    Serial.printf("TURN <- %s\n", t.c_str());               // F17 - reply arrives async
    Serial.flush();
    if (s_h.turn) s_h.turn(t);  // -> orchestrator; reply mirrored as ORCH REPLY [serial]
    return;
  }
  if (line.startsWith("SPKSAY ")) {
    // TTS the text and play it on the speaker, in the format the CONFIGURED provider
    // emits (OpenAI -> WAV; Mistral/Voxtral -> MP3 via minimp3). This mirrors the real
    // reply.speak routing so the bench proves the owner's actual provider. Watchdog off
    // during the blocking network synth + playback (both exceed the main-loop budget).
    String txt = line.substring(7);
    bool mp3 = false;
    const char* fmt = core::speakerTtsFormat(std::string(agent::tts::activeProvider().c_str()), &mp3);
    const char* path = mp3 ? "/tts.mp3" : "/tts.wav";
    Serial.printf("SPKSAY synth+play (%s): %s\n", fmt, txt.c_str()); Serial.flush();
    esp_task_wdt_delete(nullptr);
    size_t n = agent::tts::synthesizeToFile(txt, path, fmt);
    bool played = false;
    if (n) played = mp3 ? music::streamMp3File(LittleFS, path)
                        : solide::audio::playWavFile(LittleFS, path);
    esp_task_wdt_add(nullptr);
    Serial.printf("SPKSAY bytes=%u fmt=%s played=%d (did you HEAR it?)\n",
                  (unsigned)n, fmt, (int)played);
    return;
  }
  if (line == "ASK?") {
    // E2-F1: the Ask screen's text as the device would draw it (one line; line breaks as " | ").
    String t = s_h.askText ? s_h.askText() : String("(n/a)");
    t.replace("\n", " | ");
    Serial.printf("ASK %s\n", t.c_str());
    return;
  }
  if (line == "MAC?") {
    // E2-F1: the chip's MAC (the USB serial number of the native USB port, and the Wi-Fi station's address), so a
    // destructive leg can bind the HTTP target to this board before it erases anything.
    Serial.printf("MAC %s\n", WiFi.macAddress().c_str());
    return;
  }
  if (line == "WEBTOK?") {
    // Print the per-device web/MCP auth token (TEST build only) so the HIL harness can
    // exercise the authenticated path. On a real device the owner does NOT read this
    // token off the QR (CUM-45): the QR carries a single-use ?c= code, exchanged for
    // the token at POST /api/signin/exchange.
    Serial.printf("WEBTOK %s\n", agent::store::webAuthToken().c_str());
    return;
  }
  if (line == "CLOUD?") {
    String j;
    nimbus::relay::statusJson(j);
    Serial.printf("CLOUD %s\n", j.c_str());
    return;
  }
  if (line == "CLOUDPAIR") {
    // Ensure opted in, then start pairing. The code + claim URL print via CLOUD? and
    // show on the panel; the owner claims it at app.cumulo-nimbus.ai.
    nimbus::relay::requestOptIn(true);
    nimbus::relay::requestPair();
    Serial.println("CLOUDPAIR started (poll CLOUD? for the code)");
    return;
  }
  if (line == "CLOUDOFF") {
    nimbus::relay::requestUnpair();
    nimbus::relay::requestOptIn(false);
    Serial.println("CLOUDOFF (unpaired + disabled)");
    return;
  }
  if (line.startsWith("CLOUDLOOP")) {
    // Prove the loopback replay path with no cloud dependency: GET a local route
    // through the same code the tunnel uses. Default /api/state.
    String path = line.length() > 10 ? line.substring(10) : "/api/state";
    path.trim();
    if (path.isEmpty()) path = "/api/state";
    String body;
    int st = nimbus::relay::loopbackSelfTest(path, body);
    if (body.startsWith("\x1f\x8b")) body = "(gzip)";   // the page and its script: no text to print
    Serial.printf("CLOUDLOOP %s -> %d\n%s\n", path.c_str(), st, body.c_str());
    return;
  }
  if (line == "WIFIAP" || line == "WIFIAP on") {
    // Force the setup network to be reachable NOW: drop the station so it stops
    // competing for the radio. This is the on-device escape hatch, driven from the
    // console until the menu row lands.
    nimbus::net::publishSetupNetwork();
    Serial.printf("WIFIAP on ssid=%s ip=%s (station stopped)\n",
                  nimbus::net::apSsid().c_str(), nimbus::net::apIp().c_str());
    Serial.flush();
    return;
  }
  if (line == "WIFIAP off") {
    nimbus::net::cancelSetupHold();
    Serial.println("WIFIAP off (joining resumed)");
    Serial.flush();
    return;
  }
  if (line == "WIFIAP drop") {
    // TEST SEAM (CUM-190 HIL): force a setup-AP teardown so the HIL can assert the
    // firmware self-recovers it - no reboot - via the reconcile watchdog. Mirrors the
    // white-screen dropSoftAP() path; softAPIP() falls to 0.0.0.0 until restore.
    nimbus::net::dropSoftAP();
    Serial.printf("WIFIAP drop ip=%s (setup AP torn down)\n",
                  nimbus::net::apIp().c_str());
    Serial.flush();
    return;
  }
  if (line == "WIFIAP?") {
    // TEST SEAM (CUM-190 HIL): report the setup-AP state + uptime so a poll can watch
    // the AP address return and confirm the device did NOT reset (uptime monotonic).
    // radio= (CUM-468) is what the setup-AP reconcile now decides on - the driver's own
    // AP state (net::apRadioUp), which up= (the netif address) cannot show. Appended
    // last so every existing WIFIAP? regex still matches.
    Serial.printf("WIFIAP? ssid=%s ip=%s up=%d sta=%d onboarded=%d uptime=%lu radio=%d\n",
                  nimbus::net::apSsid().c_str(), nimbus::net::apIp().c_str(),
                  (int)(nimbus::net::apIp() != "0.0.0.0" && nimbus::net::apIp().length() > 0),
                  (int)nimbus::net::staConnected(),
                  (int)agent::store::onboarded(),
                  (unsigned long)millis(),
                  (int)nimbus::net::apRadioUp());
    Serial.flush();
    return;
  }
  if (line == "WIFISCAN") {
    // What the radio can actually SEE. Blocking is fine for a console command (the
    // WDT is released around it, the MICREC pattern); the running firmware only ever
    // scans asynchronously.
    Serial.println("WIFISCAN scanning...");
    Serial.flush();
    esp_task_wdt_delete(nullptr);
    // Quiet the station first. With a stored network that is out of range the core's
    // auto-reconnect owns the radio continuously and the scan just returns -2 - the
    // same radio starvation that hides the setup AP.
    const bool wasJoined = (WiFi.status() == WL_CONNECTED);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(/*wifioff=*/false, /*eraseap=*/false);
    delay(300);
    const int n = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/true);
    WiFi.setAutoReconnect(true);
    // ...and REJOIN. setAutoReconnect(true) alone does not: an explicit
    // disconnect() raises ASSOC_LEAVE, which the core short-circuits BEFORE it
    // consults the auto-reconnect flag. So the station stayed down until the
    // next reboot while the comment above claimed it was "restored below" - a
    // diagnostic that silently takes the device off the network is worse than
    // no diagnostic.
    if (wasJoined) {
      WiFi.begin();
      Serial.println("WIFISCAN rejoining...");
    }
    esp_task_wdt_add(nullptr);
    Serial.printf("WIFISCAN n=%d\n", n);
    for (int i = 0; i < n; i++)
      Serial.printf("  ssid=%s rssi=%d enc=%d\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i),
                    int(WiFi.encryptionType(i) != WIFI_AUTH_OPEN));
    WiFi.scanDelete();
    Serial.flush();
    return;
  }
  if (line.startsWith("WIFIRENAME ")) {
    // Correct a mistyped network name while KEEPING its password. Without this a
    // typo is unrecoverable without re-entering the secret, since the store never
    // hands one out. The password is moved inside the store and never printed.
    String rest = line.substring(11);
    const int bar = rest.indexOf('|');
    if (bar < 0) { Serial.println("WIFIRENAME usage: WIFIRENAME <old>|<new>"); return; }
    String from = rest.substring(0, bar), to = rest.substring(bar + 1);
    from.trim(); to.trim();
    const bool ok = nimbus::net::wifistore::rename(from, to);
    Serial.printf("WIFIRENAME '%s' -> '%s' : %s\n", from.c_str(), to.c_str(),
                  ok ? "ok" : "failed");
    if (ok) Serial.printf("WIFIKNOWN n=%d %s\n", nimbus::net::knownCount(),
                          nimbus::net::knownNetworksJson().c_str());
    Serial.flush();
    return;
  }
  if (line == "WIFIKNOWN?") {
    // The saved-network list. NAMES ONLY - a password must never reach a console
    // transcript or an HIL log. Proves on real hardware that the legacy single slot
    // migrated into the list and that the list survives a restart.
    Serial.printf("WIFIKNOWN n=%d %s\n", nimbus::net::knownCount(),
                  nimbus::net::knownNetworksJson().c_str());
    return;
  }
  if (line == "MEDIATEST") {
    // Self-test the durable media sidecar path end-to-end on the real SD: write a
    // small file to LittleFS, stream-capture it via captureMediaFile (-> content-
    // addressed /mem/blobs/<hash>.bin + an episodic Audio row), then report over
    // /api/log (HTTP-readable). captured=1 + episodic++ proves the streaming copy +
    // episodic append work on the card. SD-gated: captured=0 with no card.
    const char* p = "/mediatest.bin";
    File f = LittleFS.open(p, FILE_WRITE);
    if (f) { f.print("nimbus media self-test payload 0123456789abcdef"); f.close(); }
    int before = agent::memory::stats().episodicMsgs;
    bool ok = agent::memory::captureMediaFile("mediatest", "user", nimbus::orch::MsgKind::Audio,
                                              "media self-test", p, "bin");
    int after = agent::memory::stats().episodicMsgs;
    LittleFS.remove(p);
    agent::alogf("[mediatest] captured=%d episodic %d->%d haveSd=%d", (int)ok, before, after,
                 (int)agent::memory::haveSd());
    Serial.printf("MEDIATEST captured=%d episodic %d->%d haveSd=%d\n", (int)ok, before, after,
                  (int)agent::memory::haveSd());
    return;
  }
  if (line == "MICREC") {
    // Record ~4 s from the mic, then transcribe it. Reports sample count (mic
    // captured audio?) + transcript (STT works?). Watchdog off during record+STT.
    Serial.println("MICREC recording 4s - SPEAK NOW..."); Serial.flush();
    esp_task_wdt_delete(nullptr);
    size_t bytes = solide::audio::recordToFile(LittleFS, "/mic.pcm", 4000, nullptr);
    String tr = agent::stt::transcribePcm("/mic.pcm", 16000);  // mic is 16 kHz mono;
                                                               // WAV header streams inline
    esp_task_wdt_add(nullptr);
    Serial.printf("MICREC bytes=%u transcript=\"%s\"\n", (unsigned)bytes, tr.c_str());
    return;
  }
  if (line == "VOICE?") {
    reply(s_h.voiceState ? s_h.voiceState() : String("VOICE unavailable"));
    return;
  }
  if (line == "STTKEY placeholder" || line == "STTKEY off") {
    // CUM-456 bench seam: a RAM-only placeholder speech-to-text key so hold-to-talk
    // can be driven on a keyless bench board (the offline leg never sends it; an
    // online provider answers it with HTTP 401). Nothing is persisted.
    const bool on = line.endsWith("placeholder");
    agent::stt::setPlaceholderKey(on);
    Serial.printf("STTKEY< %s avail=%d\n", on ? "placeholder" : "off",
                  int(agent::stt::available()));
    Serial.flush();
    return;
  }
  if (line.startsWith("VOICE ")) {
    // Simulate a voice transcript: inject a turn on the "voice" chatId so the reply
    // renders on the panel (Ask screen), exactly like a real hold-to-talk would -
    // testable without the physical mic.
    String t = line.substring(6);
    Serial.printf("VOICE inject <- %s\n", t.c_str()); Serial.flush();
    agent::telegram::injectMessage("voice", t);
    return;
  }
  if (line.startsWith("TTSTG ")) {
    // TTS the text (configured provider) and send it to the owner as a Telegram
    // audio message - lets us HEAR the voice even with the bench speaker dead.
    String txt = line.substring(6);
    String allow = agent::store::telegramAllowlist();
    int c = allow.indexOf(','); String chat = (c > 0) ? allow.substring(0, c) : allow; chat.trim();
    if (chat.length() == 0) { Serial.println("TTSTG: no allowlist chat"); return; }
    Serial.printf("TTSTG synth (%s): %s\n", agent::store::ttsProvider().c_str(), txt.c_str()); Serial.flush();
    esp_task_wdt_delete(nullptr);
    size_t n = agent::tts::synthesizeToFile(txt, "/tts.mp3", "mp3");
    esp_task_wdt_add(nullptr);
    // notice-route: the test console's media check (test builds only), no person's conversation
    bool ok = n ? agent::telegram::sendMedia(chat, "audio", "/tts.mp3", "Nimbus voice") : false;
    Serial.printf("TTSTG bytes=%u queued=%d\n", (unsigned)n, (int)ok);
    return;
  }
  if (line.startsWith("VOICETEXT")) {
    // VOICETEXT <chars> | VOICETEXT off: the next Telegram voice reply (reply.telegram
    // voice:true, or the tts action's Telegram fallback) voices a fixed text of about
    // <chars> characters instead of the model's - so a leg can prove the long-text split
    // without trusting the model not to shorten what it was given. One shot.
    String arg = line.substring(9);
    arg.trim();
    if (arg == "off") { agent::voicereply::setTestTextOverride(String()); reply("VOICETEXT off"); return; }
    const long want = arg.toInt();
    if (want < 50 || want > 2300) { reply("VOICETEXT usage: VOICETEXT <50..2300 characters> | off"); return; }
    String text;
    for (int n = 1; (long)text.length() < want; n++) {
      text += "This is sentence number " + String(n) + " of the bench voice check, read in full. ";
    }
    text.trim();
    agent::voicereply::setTestTextOverride(text);
    Serial.printf("VOICETEXT armed %u chars\n", (unsigned)text.length());
    Serial.flush();
    return;
  }
  if (line == "TGSEND") {
    // Media-send smoke test: write a small file to LittleFS and send it as a
    // Telegram document to the first allowlisted chat.
    String allow = agent::store::telegramAllowlist();
    int c = allow.indexOf(',');
    String chat = (c > 0) ? allow.substring(0, c) : allow; chat.trim();
    if (chat.length() == 0) { Serial.println("TGSEND: no allowlist chat configured"); return; }
    File f = LittleFS.open("/tgtest.txt", FILE_WRITE);
    if (f) {
      f.printf("Nimbus media-send test. uptime=%lus heap=%u\n",
               (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap());
      f.close();
    }
    // notice-route: the test console's media check (test builds only), no person's conversation
    bool ok = agent::telegram::sendMedia(chat, "document", "/tgtest.txt", "Nimbus test document");
    Serial.printf("TGSEND queued=%d chat=%s\n", (int)ok, chat.c_str());
    return;
  }
  if (line == "PROMPT?") {
    // Dump the World system prompt composed on the most recent turn, framed so a
    // test can capture it whole. Chunked with small flushes because it is multi-KB
    // and the shared serial TX (20 ms bounded) tears large single bursts.
    String p = agent::orchestrator::lastInstructions();
    Serial.printf("PROMPT BEGIN len=%u\n", (unsigned)p.length());
    Serial.flush();
    const int chunk = 256;
    for (int i = 0; i < (int)p.length(); i += chunk) {
      Serial.print(p.substring(i, i + chunk));
      Serial.flush();
      delay(5);
    }
    Serial.print("\nPROMPT END\n");
    Serial.flush();
    return;
  }
  if (line.startsWith("WIFI ")) {
    // WIFI <ssid>|<pass>  (F8). The password may contain anything except '|'.
    String rest = line.substring(5);
    int bar = rest.indexOf('|');
    String ssid = bar < 0 ? rest : rest.substring(0, bar);
    String pass = bar < 0 ? String("") : rest.substring(bar + 1);
    Serial.printf("WIFI provisioning ssid=%s\n", ssid.c_str());  // async GOT_IP/DISCONNECTED
    Serial.flush();
    if (s_h.wifi) s_h.wifi(ssid, pass);
    return;
  }
  if (line == "REBOOT") {
    reply("REBOOTING");                                    // F13 flap/recover
    if (s_h.reboot) s_h.reboot();
    return;
  }
  if (line == "REBOOT cold") {
    // CUM-504 HIL seam: restart with the wall clock CLEARED, so the next boot starts
    // unsynced exactly as a power-on does. A plain REBOOT carries the RTC-held clock
    // across the software reset (bench B read epoch 2798 at uptime 310 s), so a
    // clock-sync leg run after one would pass on firmware that never starts SNTP.
    // settimeofday() lands in the RTC boot-time registers, which survive the restart;
    // the reply is flushed first, so the restart follows the rewind immediately.
    reply("REBOOTING cold (clock cleared)");
    struct timeval tv = {0, 0};
    settimeofday(&tv, nullptr);
    if (s_h.reboot) s_h.reboot();
    return;
  }
  if (line == "FACTRESET") {
    // HIL trigger for the same deferred factory reset the web /api/factory-reset
    // uses: the main loop preserves hardware identity, erases config, reboots.
    reply(s_h.factoryReset ? "FACTRESET ok" : "FACTRESET no-hook");
    if (s_h.factoryReset) s_h.factoryReset();
    return;
  }
  if (line.startsWith("CALGATE")) {
    // First-run touch-calibration GATE (CUM-245). "CALGATE" / "CALGATE?" reports the live
    // gate state; "CALGATE skip" drives the deliberate long-hold skip the same way an
    // on-glass hold does (serviceCalGate reads the RAW panel, not the injectable TAP
    // buffer, so the skip is otherwise undriveable from the console). "CALGATE clear"
    // erases the stored cal and restarts into the out-of-box touch state (a factory
    // reset keeps tchCal as hardware identity, so this is the only way a calibrated
    // bench board reaches it). The four-corner SOLVE stays a finger-on-glass leg.
    // Reports: active=<0|1> kind=<res|cap> stored=<0|1>.
    String a = line.substring(7); a.trim();
    if (a.startsWith("?")) { a = a.substring(1); a.trim(); }
    if (a.length() && a != "skip" && a != "clear") { reply("ERR calgate want ?|skip|clear"); return; }
    const int op = (a == "skip") ? 1 : (a == "clear" ? 2 : 0);
    const String st = s_h.calGate ? s_h.calGate(op) : String("unavailable");
    Serial.printf("CALGATE %s\n", st.c_str());
    Serial.flush();
    return;
  }
  if (line == "HEAPWALK?") {   // lane E2-Z22: the internal heap's used blocks
    heapwalk::run();
    return;
  }
  if (line == "ALLOCBT?") {   // lane E2-Z22: the call stacks of the last large failed allocations
    nimbus::heapwatch::printAllocBacktraces();
    return;
  }
  if (line == "HEAPINFO?" || line == "HEAPINFO") {
    // CUM-448 SRAM investigation: the per-capability heap picture the web /api/state
    // mem block only summarizes. One line per region class, then the free-block size
    // histogram of the INTERNAL heap (fragmentation shape), so a headroom lever can be
    // judged on numbers instead of on a single "free" figure.
    struct Cap { const char* name; uint32_t caps; } caps[] = {
        {"internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT},
        {"dma",      MALLOC_CAP_DMA},
        {"spiram",   MALLOC_CAP_SPIRAM},
        {"exec",     MALLOC_CAP_EXEC},
    };
    for (const Cap& c : caps) {
      multi_heap_info_t i{};
      heap_caps_get_info(&i, c.caps);
      Serial.printf("HEAPINFO %s free=%u alloc=%u largest=%u minfree=%u blocks_alloc=%u blocks_free=%u total_blocks=%u\n",
                    c.name, (unsigned)i.total_free_bytes, (unsigned)i.total_allocated_bytes,
                    (unsigned)i.largest_free_block, (unsigned)i.minimum_free_bytes,
                    (unsigned)i.allocated_blocks, (unsigned)i.free_blocks, (unsigned)i.total_blocks);
    }
    Serial.println("HEAPINFO end");
    Serial.flush();
    return;
  }
  if (line == "HEAPREGIONS?" || line == "HEAPREGIONS") {
    // The IDF's own region print (per heap: caps, size, free, largest, alloc/free blocks).
    heap_caps_print_heap_info(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    Serial.println("HEAPREGIONS end");
    Serial.flush();
    return;
  }
  if (line == "TASKS?" || line == "TASKS") {
    // Every FreeRTOS task with its stack high-water mark (bytes still unused at its
    // lowest point) and priority: stack sizes are internal SRAM, so an oversized stack
    // is headroom sitting idle. configUSE_TRACE_FACILITY is on in the Arduino core.
    const UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t* st = (TaskStatus_t*)heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!st) st = (TaskStatus_t*)malloc(n * sizeof(TaskStatus_t));
    if (!st) { reply("TASKS err=oom"); return; }
    uint32_t total = 0;
    const UBaseType_t got = uxTaskGetSystemState(st, n, &total);
    for (UBaseType_t i = 0; i < got; i++) {
      Serial.printf("TASK name=%s prio=%u hwm=%u state=%d core=%d\n", st[i].pcTaskName,
                    (unsigned)st[i].uxCurrentPriority, (unsigned)st[i].usStackHighWaterMark * sizeof(StackType_t),
                    (int)st[i].eCurrentState, (int)st[i].xCoreID);
    }
    free(st);
    Serial.printf("TASKS n=%u end\n", (unsigned)got);
    Serial.flush();
    return;
  }
  if (line == "HANG") {
    reply("HANGING");                                      // F12 - proves the WDT once added
    if (s_h.hang) s_h.hang();
    return;
  }
  if (line.startsWith("TEST ")) {
    // Passthrough to the solide-drivers self-test (RESULT lines print directly),
    // so the HIL selftest_gate runs against the PRODUCT firmware, not just the
    // 08_selftest_console example.
    solide::selftest::run(line.substring(5).c_str());
    return;
  }
  if (line == "SELFTEST" || line == "SELFTEST FULL") {
    // Firmware self-test engine (the same one the menu / /api/selftest / the
    // device.selftest tool use). FULL adds the audible acoustic tests, but only
    // when the device isn't silent (so a bench-silent board doesn't blare).
    const bool wantAudible = line.endsWith("FULL");
    esp_task_wdt_delete(nullptr);
    auto items = nimbus::hw::runNow(wantAudible && !::sfx::isSilent());
    esp_task_wdt_add(nullptr);
    Serial.print(nimbus::hw::selfTestText(items));
    Serial.printf("SELFTEST %s\n", nimbus::hw::selfTestSummary(items).c_str());
    return;
  }
  if (line == "OTA?") {
    // OTA state one-liner: machine state, progress, latest release seen by the
    // last check, and the persisted last outcome (ok/rollback/sha-fail/...).
    Serial.printf("OTA state=%s err=%s pct=%d latest=%s notes=%s lastOta=%s pend=%d boots=%d prev=%s slot=%s held=%d chan=%s\n",
                  otaupd::statusStr(), otaupd::lastError()[0] ? otaupd::lastError() : "-",
                  otaupd::progressPct(),
                  otaupd::latestSeen().c_str(), otaupd::latestNotes().c_str(),
                  otaupd::lastResult().c_str(), agent::store::otaPending(),
                  agent::store::otaBootCount(), agent::store::otaPrevSlot().c_str(),
                  esp_ota_get_running_partition()->label, otaupd::held() ? 1 : 0,
                  nimbus::ota::channelSlug(otaupd::channel()));
    return;
  }
  if (line == "OTACHAN candidate" || line == "OTACHAN stable") {
    // The update channel file (/data/ota_channel.txt) for the bench OTA leg.
    const auto c = line.endsWith("candidate") ? nimbus::ota::Channel::Candidate
                                              : nimbus::ota::Channel::Stable;
    const bool ok = otaupd::setChannel(c);
    Serial.printf("OTACHAN %s %s\n", nimbus::ota::channelSlug(otaupd::channel()), ok ? "ok" : "failed");
    return;
  }
  if (line == "OTACHECK") {
    Serial.printf("OTACHECK %s\n", otaupd::requestCheck() ? "started" : "refused");
    return;
  }
  if (line == "OTAAPPLY" || line.startsWith("OTAAPPLY ")) {
    const bool dry = line.indexOf(" dry") > 0, force = line.indexOf(" force") > 0;
    const char* why = "";
    const bool ok = otaupd::requestInstall(dry, force, &why);
    Serial.printf("OTAAPPLY %s%s%s\n", ok ? "started" : "refused",
                  ok ? "" : ": ", ok ? "" : why);
    return;
  }
  if (line.startsWith("OTAURL ")) {
    // RAM-only manifest-URL override for HIL (points the next OTACHECK/OTAAPPLY
    // at a local TLS server; lost on reboot).
    String u = line.substring(7); u.trim();
    if (u == "clear") u = "";   // back to the real GitHub manifest URL
    otaupd::setManifestUrl(u);
    Serial.printf("OTAURL %s\n", u.c_str());
    return;
  }
  if (line.startsWith("OTASIM ")) {
    // Rollback-drill seams: `OTASIM arm <slotLabel>` arms the pend guard as if we
    // just flipped from <slotLabel>; `OTASIM crash` makes every boot abort() while
    // pending (synthetic bad image); `OTASIM clear` drops all sim state.
    String a = line.substring(7); a.trim();
    if (a.startsWith("arm")) { String l = a.substring(3); l.trim(); otaupd::simArm(l); Serial.printf("OTASIM armed prev=%s\n", l.c_str()); }
    else if (a == "crash") { otaupd::simCrash(true); Serial.println("OTASIM crash-on-boot ARMED (while pending)"); }
    else if (a == "clear") { otaupd::simClear(); Serial.println("OTASIM cleared"); }
    else Serial.println("OTASIM arm <slot>|crash|clear");
    return;
  }
  if (line.startsWith("CARD") && nimbus::carddiag::handle(line)) return;   // E2-Z57: the card's diagnostics
  if (line == "RTCCLEAR" && nimbus::carddiag::handle(line)) return;
  if (line == "CARD?") {
    // E2-Z10: the card fault latch - state, consecutive failures, closures this boot.
    const nimbus::card::CardLatch l = nimbus::card::snapshot();
    const nimbus::cardrec::Counters rc = nimbus::cardrec::counters();   // E2-Z57: the card recovery
    Serial.printf("CARD state=%s fails=%u closures=%u answered=%d inject=%u sdlost=%d havesd=%d rec=%s bus=%d "
                  "inits=%lu retries=%lu initFails=%lu disarmed=%d\n",
                  nimbus::card::stateName(), unsigned(l.fails()), unsigned(l.closures()),
                  int(l.answered()), unsigned(nimbus::card::inject()), int(agent::memory::sdLost()),
                  int(agent::memory::haveSd()), !rc.built ? "none" : rc.on ? "on" : "off", int(rc.bus),
                  (unsigned long)rc.inits, (unsigned long)rc.retries, (unsigned long)rc.initFails,
                  int(rc.disarmed));
    Serial.flush();
    return;
  }
  if (line == "SDCHECK") {
    // SD graceful degradation: force one liveness probe + note (bypasses the loop's
    // cadence gate). Repeat to drive the demote/promote state machine deterministically
    // (2 failing probes -> demote; 2 passing -> promote). Pair with `FAULT sd_io on|off`.
    bool ok = agent::memory::forceSdProbe();
    Serial.printf("SDCHECK probe=%d sdlost=%d\n", int(ok), int(agent::memory::sdLost()));
    return;
  }
  if (line == "CTX?" || line.startsWith("CTX? ")) {
    String chat = line.length() > 4 ? line.substring(5) : String("");
    chat.trim();
    reply(s_h.ctxInfo ? s_h.ctxInfo(chat) : String("ERR ctx unavailable"));
    return;
  }
  if (line == "FOLDRESET") {
    // Lane F: bench rows reset the device-wide daily fold count between rows (the
    // cap would otherwise carry from one row into the next). Drained on tg_poll.
    agent::orchestrator::stageFoldDailyReset();
    reply("FOLDRESET staged (CTX? shows paidToday=0 after the next pump pass)");
    return;
  }
  if (line.startsWith("COMPACT")) {
    String chat = line.length() > 7 ? line.substring(8) : String("");
    chat.trim();
    if (!chat.length()) { reply("ERR usage: COMPACT <chat>"); return; }
    reply(s_h.compactNow ? s_h.compactNow(chat) : String("ERR compact unavailable"));
    return;
  }
  if (line.startsWith("MEMFILL ")) {
    // MEMFILL <epi|vec> <n> [bytes] - chunked ≤200/call; loop the command to reach
    // a cap. Session "hiltest-*" rows; cleanup = normal retention/prune paths.
    String rest = line.substring(8);
    int sp1 = rest.indexOf(' ');
    if (sp1 < 0) { reply("ERR usage: MEMFILL <epi|vec> <n> [bytes]"); return; }
    String kind = rest.substring(0, sp1);
    String tail = rest.substring(sp1 + 1); tail.trim();
    int sp2 = tail.indexOf(' ');
    int n = (sp2 < 0 ? tail : tail.substring(0, sp2)).toInt();
    int bytes = sp2 < 0 ? 64 : tail.substring(sp2 + 1).toInt();
    if (n <= 0) { reply("ERR usage: MEMFILL <epi|vec> <n> [bytes]"); return; }
    reply(s_h.memFill ? s_h.memFill(kind, n, bytes) : String("ERR memfill unavailable"));
    return;
  }
  if (line.startsWith("EPIQ ")) {
    String rest = line.substring(5); rest.trim();
    String before;
    if (rest.startsWith("@")) {            // "@<cursor> <text>"
      int sp = rest.indexOf(' ');
      if (sp < 0) { reply("ERR usage: EPIQ [@<cursor>] [--full] <text>"); return; }
      before = rest.substring(1, sp);
      rest = rest.substring(sp + 1); rest.trim();
    }
    const bool full = rest.startsWith("--full ");   // whole rows, not 48-byte previews
    if (full) { rest = rest.substring(7); rest.trim(); }
    if (!rest.length()) { reply("ERR usage: EPIQ [@<cursor>] [--full] <text>"); return; }
    reply(s_h.epiQuery ? s_h.epiQuery(before, rest, full) : String("ERR epiq unavailable"));
    return;
  }
  if (line.startsWith("CACHETIPS DRILL")) {
    int n = 0, gap = 0;
    if (sscanf(line.c_str() + 15, "%d %d", &n, &gap) != 2 || n < 1 || n > 512 || gap < 0) {
      reply("ERR usage: CACHETIPS DRILL <turns 1-512> <gap seconds>");
      return;
    }
    reply(s_h.cacheTipsDrill ? s_h.cacheTipsDrill(n, gap) : String("ERR cachetips unavailable (new engine only)"));
    return;
  }
  if (line == "DREAM") {
    // Fire the reserved nightly upkeep (the pending drain, then maintenance; no model
    // call). Queued for the turn task like TURN: the reply is "DREAM queued", and
    // "DREAM fired ok=..." follows when the night ends. Test-only affordance for
    // HIL verification of the upkeep.
    if (s_h.dreamNow) {
      reply(s_h.dreamNow());
    } else {
      reply("ERR dream unavailable (Orchestrator mode only)");
    }
    return;
  }
  if (line.startsWith("SLEEPMV")) {
    // SLEEPMV [<mv>] - read or set the low-battery deep-sleep threshold.
    // 0 = OFF.
    //
    // ⚠ SAFETY KNOB. It exists for the bench case this hit on first bring-up:
    // a board with NO PACK CONNECTED reads ~0 mV on the divider, which is
    // indistinguishable from a flat battery, so the device deep-sleeps every few
    // seconds and cannot be worked on at all. Setting it to 0 disarms the
    // protection PERMANENTLY (it is NVS-backed, not reset at reboot) - with a
    // real pack fitted that risks a deep discharge the pack may not recover
    // from. Restore it (the per-cell default: 6000 on 2S, 3000 on 1S) the moment a
    // battery is connected.
    //
    // The range and default are PACK voltages, so they scale with the effective
    // series-cell count (CUM-372): a 1S board's ceiling is 3400, not the 2S 6800.
    // Derive them so the help text matches what the store actually accepts.
    const uint8_t cells = agent::store::battCellsEff();
    const uint16_t ceilMv = nimbus::power::sleepMvCeilFor(cells);
    const uint16_t dfltMv = nimbus::power::sleepMvDefaultFor(cells);
    String a = line.substring(7); a.trim();
    if (a.length() == 0) {
      Serial.printf("SLEEPMV %u%s\n", unsigned(agent::store::sleepMv()),
                    agent::store::sleepMv() == 0 ? " (OFF - protection disarmed)" : "");
      Serial.flush();
      return;
    }
    const long mv = a.toInt();
    if (mv < 0 || mv > ceilMv) {
      reply(String("ERR sleepmv 0-") + ceilMv + " (0 = off)");
      return;
    }
    agent::store::setSleepMv(uint16_t(mv));
    String note;
    if (mv == 0) { note = " (OFF - restore to "; note += dfltMv; note += " when a pack is fitted)"; }
    Serial.printf("SLEEPMV -> %ld%s\n", mv, note.c_str());
    Serial.flush();
    return;
  }
  if (line == "SLEEP") {
    // Enter the low-batt deep sleep immediately (mechanics test). The board goes
    // dark: knob rotation or the 5-min timer wakes it; USB console dies with it.
    if (s_h.sleepNow) {
      Serial.println("SLEEP entering low-battery deep sleep (rotate knob or wait 5 min)");
      Serial.flush();
      s_h.sleepNow();
    } else {
      reply("ERR sleep unavailable");
    }
    return;
  }
  if (line == "POWEROFF?") {
    // Report the power-off wake decision WITHOUT sleeping, so HIL can assert the
    // per-variant wake wiring (Freenove touch INT vs Solide's unwired T_IRQ) on
    // any attached board. Format: "POWEROFF tapWakes=<0|1> pin=<gpio>".
    if (s_h.powerOffInfo) {
      Serial.printf("POWEROFF %s\n", s_h.powerOffInfo().c_str());
    } else {
      reply("ERR poweroff unavailable");
    }
    Serial.flush();
    return;
  }
  if (line == "SLEEP?") {
    // CUM-248: the wake-ARMING plan the power-off path WILL apply, WITHOUT sleeping.
    // Format: "SLEEP tapWakes=<0|1> pin=<gpio> level=<0|1|-> ctrl=<ft6336u|xpt2046|
    // none> timer=<secs> canWakeOnTouch=<0|1>". The soak asserts a coherent arm every
    // cycle - a missing/incoherent report IS the owner's "won't wake" failure mode.
    if (s_h.wakePlanInfo) {
      Serial.printf("SLEEP %s\n", s_h.wakePlanInfo().c_str());
    } else {
      reply("ERR sleepplan unavailable");
    }
    Serial.flush();
    return;
  }
  if (line == "WAKE?") {
    // CUM-248: this-boot wake facts captured at boot, so the soak proves a fresh boot
    // came from deep sleep. Format: "WAKE reset=<slug> cause=<slug> poweroff=<0|1>".
    if (s_h.wakeInfo) {
      Serial.printf("WAKE %s\n", s_h.wakeInfo().c_str());
    } else {
      reply("ERR wakeinfo unavailable");
    }
    Serial.flush();
    return;
  }
  if (line.startsWith("POWEROFF ")) {
    // CUM-248 soak: POWEROFF <secs> runs the REAL clean-shutdown + deep-sleep path but
    // ALSO arms a timer wake for <secs>, so the board wakes on its own with no finger.
    // The panel goes dark and USB serial dies with the chip; it re-enumerates on wake.
    String a = line.substring(9); a.trim();
    const int secs = a.toInt();
    if (secs <= 0) { reply("ERR poweroff want <secs> > 0 (bare POWEROFF = no timer)"); return; }
    if (s_h.powerOffTimed) {
      Serial.printf("POWEROFF entering deep sleep, timer wake in %ds\n", secs);
      Serial.flush();
      s_h.powerOffTimed(secs);
    } else {
      reply("ERR poweroff unavailable");
    }
    return;
  }
  if (line == "POWEROFF") {
    // Enter the real clean-shutdown + deep sleep NOW (mechanics test). The board
    // goes dark and USB console dies with it: a tap wakes a touch-wake board, a
    // power-cycle wakes one whose touch INT is unwired.
    if (s_h.powerOffNow) {
      Serial.println("POWEROFF entering deep sleep (tap the screen or power-cycle to wake)");
      Serial.flush();
      s_h.powerOffNow();
    } else {
      reply("ERR poweroff unavailable");
    }
    return;
  }
  if (line.startsWith("ACTFB ")) {
    // CUM-309: fire the REAL menu-action feedback seam (sound + ring swell + toast)
    // for a named MenuAction index and Outcome index (0=Ok,1=Ack,2=Failed), then
    // record the mapped cue for FEEDBACK?. This is the "serial TAP injection on the
    // test build" the issue calls out: it exercises the on-device seam without a
    // finger. Format: "ACTFB <action> <outcome>". Example: ACTFB 6 0 (Reset -> Ok).
    String a = line.substring(6); a.trim();
    const int sp = a.indexOf(' ');
    if (sp <= 0) { reply("ERR actfb want <action> <outcome>"); return; }
    const int action  = a.substring(0, sp).toInt();
    const int outcome = a.substring(sp + 1).toInt();
    if (action < 0 || action >= int(nimbus::action::MenuAction::COUNT)) {
      Serial.printf("ERR actfb action 0-%d\n", int(nimbus::action::MenuAction::COUNT) - 1);
      return;
    }
    if (outcome < 0 || outcome > int(nimbus::action::Outcome::Failed)) {
      reply("ERR actfb outcome 0-2 (0=ok 1=ack 2=failed)");
      return;
    }
    recordActionFeedback(action, outcome);
    if (s_h.menuActionFeedback) s_h.menuActionFeedback(action, outcome);
    Serial.printf("ACTFB fired action=%d outcome=%d\n", action, outcome);
    Serial.flush();
    return;
  }
  if (line == "FEEDBACK?") {
    // CUM-309: report the last cue ACTFB (or a menu press) produced, so a HIL leg can
    // assert confirm-on-success and flag-on-failure with no camera or ears. Format:
    // "FEEDBACK seen=<0|1> action=<n> outcome=<n> sfx=<slug> ring=<success|ack|
    // failure> toast=<line|->". The physical tone + ring colour stay an owner leg.
    Serial.printf("FEEDBACK seen=%d action=%d outcome=%d sfx=%s ring=%s toast=%s\n",
                  s_fbSeen ? 1 : 0, s_fbAction, s_fbOutcome, s_fbSfx, s_fbRing, s_fbToast);
    Serial.flush();
    return;
  }
  if (line == "BATTRESET") {
    // Throw away everything the model LEARNED by observation (rate EWMA + the
    // as-new health baselines) while keeping the owner's BATTCAL anchor. Needed
    // after a drain campaign taught it a synthetic ~1 A load - that state persists
    // to NVS, so flashing the fix does not undo the poisoning.
    if (s_h.battReset) {
      String r = s_h.battReset();
      Serial.printf("BATTRESET %s\n", r.c_str());
    } else {
      reply("ERR battreset unavailable");
    }
    Serial.flush();
    return;
  }
  if (line == "BATTCAL") {
    // Owner asserts "the pack is full right now": anchor 100% to the current
    // reading (fixes the S3 ADC's under-read of a full 2S pack) and persist it.
    if (s_h.battCal) {
      String r = s_h.battCal();
      Serial.printf("BATTCAL %s\n", r.c_str());
    } else {
      reply("ERR battcal unavailable");
    }
    return;
  }
  if (line.startsWith("DRAIN ")) {
    // Battery drain campaign: pin the ring to ~2 A solid white until 'off'. `deep`
    // suppresses the clean T2 shutdown so the pack runs to the real cutoff.
    String a = line.substring(6); a.trim();
    const bool on   = a.startsWith("on");
    const bool deep = a.indexOf("deep") >= 0;
    if (s_h.drain) Serial.printf("DRAIN %s\n", s_h.drain(on, deep).c_str());
    else           reply("ERR drain unavailable");
    return;
  }
  if (line.startsWith("STORAGE ")) {
    // Discharge down to a storage SoC (~70%) then hold. `off` cancels.
    String a = line.substring(8); a.trim();
    const int pct = a.startsWith("off") ? 0 : a.toInt();
    if (s_h.storage) Serial.printf("STORAGE %s\n", s_h.storage(pct).c_str());
    else             reply("ERR storage unavailable");
    return;
  }
  if (line == "SAVER" || line.startsWith("SAVER ")) {
    // Force the screensaver screen now (bare SAVER), or set + persist the idle
    // threshold in minutes (SAVER <0-1440>, 0 = off). Applied by the main loop.
    int v = -1;
    if (line.length() > 5) {
      String a = line.substring(6); a.trim();
      v = a.toInt();
      if (v < 0 || v > 1440 || (v == 0 && a != "0")) { reply("ERR saver want 0-1440 minutes (bare SAVER = force now)"); return; }
    }
    s_saverCmd = v;
    s_saverPending = true;
    reply(v < 0 ? "SAVER< force" : (String("SAVER< min=") + v));
    return;
  }
  if (line.startsWith("TAP ")) {
    // Inject a synthetic tap so the touch UI is HIL-driveable with no finger -
    // the ENC seam's counterpart. "TAP <x> <y>" presses and releases at a panel
    // coordinate; "TAP <x> <y> HOLD" presses and stays down (release with TAPUP)
    // so press-and-hold to talk can be exercised.
    String a = line.substring(4); a.trim();
    const int sp = a.indexOf(' ');
    if (sp <= 0) { reply("ERR tap want <x> <y> [HOLD]"); return; }
    const int x = a.substring(0, sp).toInt();
    String rest = a.substring(sp + 1); rest.trim();
    const int sp2 = rest.indexOf(' ');
    const int y = (sp2 > 0 ? rest.substring(0, sp2) : rest).toInt();
    const bool hold = rest.endsWith("HOLD");
    // ⚠ Bounds come from the DRIVER, never hardcoded. These were literal
    // 240x320 and survived the rotation to landscape, so every tap past x=240 -
    // which includes the gear, at the top-RIGHT - was refused with "out of
    // range" while the panel was happily 320 wide.
    const int panelW = solide::display_tft::kW;
    const int panelH = solide::display_tft::kH;
    if (x < 0 || x >= panelW || y < 0 || y >= panelH) {
      Serial.printf("ERR tap out of range (%dx%d)\n", panelW, panelH);
      return;
    }
    // injectTap queues press-then-release across SEPARATE polls; injectDown
    // holds until TAPUP. Injecting a down/up pair in one dispatch would have
    // both consumed by a single poll and no gesture would ever fire.
    if (hold) nimbus::hw::touch::injectDown(int16_t(x), int16_t(y));
    else      nimbus::hw::touch::injectTap(int16_t(x), int16_t(y));
    Serial.printf("TAP< %d %d%s\n", x, y, hold ? " HOLD" : "");
    Serial.flush();
    return;
  }
  if (line == "TAPUP") {
    nimbus::hw::touch::injectUp();
    reply("TAPUP<");
    return;
  }
  if (line.startsWith("PANELPROBE")) {
    String a = line.substring(10); a.trim();
    if (!a.length()) { reply("ERR panelprobe want 0|1"); return; }
    const bool on = (a.toInt() != 0);
    Serial.printf("PANELPROBE -> %d %s\n", int(on),
                  (s_h.panelProbe && s_h.panelProbe(on)) ? "applied" : "unavailable");
    return;
  }
  if (line.startsWith("PROFILE")) {
    String a = line.substring(7); a.trim();
    if (!a.length()) { reply("ERR profile want 0|1|2 (0=Dark 1=Balanced 2=Full)"); return; }
    const int p = a.toInt();
    if (p < 0 || p > 2) { reply("ERR profile want 0|1|2"); return; }
    const bool ok = s_h.setProfile ? s_h.setProfile(p) : false;
    Serial.printf("PROFILE -> %d %s\n", p, ok ? "applied" : "unavailable");
    return;
  }
  if (line == "TFTBREAK") {
    // DRILL (mirrors OTASIM): reproduce the white screen on demand by hard-
    // resetting the panel behind the firmware's back, so the recovery path is
    // PROVEN rather than assumed. The panel loses its configuration exactly as
    // it does in the field; the dirty-gate health check should notice within
    // kHealMs and repaint without a restart.
    solide::display_tft::holdReset(true);
    solide::display_tft::holdReset(false);
    Serial.printf("TFTBREAK panel reset behind the driver; healthy=%d (expect 0)\n",
                  int(solide::display_tft::healthy()));
    return;
  }
  if (line == "TFTHEALTH?") {
    Serial.printf("TFTHEALTH healthy=%d heals=%lu backlight=%u\n",
                  int(solide::display_tft::healthy()),
                  (unsigned long)nimbus::hw::tft::healCount(),
                  unsigned(nimbus::hw::tft::backlight()));
    return;
  }
  if (line == "TOUCHISO?") {
    // ISOLATION TEST - the decisive one for the dead touch. The panel's SDO and
    // the touch's T_DO are bridged onto one MISO line. Holding the panel in
    // RESET makes it release that pin; if the touch controller answers ONLY in
    // that window, the panel is not tri-stating and the bridge is a HARDWARE
    // conflict (needs a series resistor / separate MISO), not a firmware bug.
    uint16_t ax = 0, ay = 0, az = 0, bx = 0, by = 0, bz = 0;
    const bool before = solide::touch::readRaw(ax, ay, az);
    solide::display_tft::holdReset(true);
    const bool during = solide::touch::readRaw(bx, by, bz);
    solide::display_tft::holdReset(false);
    solide::display_tft::reinit();
    solide::display_tft::setFlip(nimbus::effectiveTftFlip(agent::store::tftFlip()));
    Serial.printf("TOUCHISO normal=%d,%d,%u(%d) panelInReset=%d,%d,%u(%d)\n",
                  ax, ay, az, int(before), bx, by, bz, int(during));
    return;
  }
  if (line.startsWith("TFTHZ")) {
    // Sweep the panel clock and MEASURE the pixel path at each step, instead of
    // asking someone to look at the glass. Prints mismatches per 64 pixels.
    String a = line.substring(5); a.trim();
    if (a.length()) {
      solide::display_tft::setPanelHz(uint32_t(a.toInt()) * 1000000u);
      Serial.printf("TFTHZ -> %u MHz\n", unsigned(solide::display_tft::panelHz() / 1000000u));
      return;
    }
    const uint32_t save = solide::display_tft::panelHz();
    Serial.println("TFTHZ sweep (mismatched pixels per 64, 3 runs each):");
    for (uint32_t mhz : {4u, 10u, 20u, 26u, 40u}) {
      solide::display_tft::setPanelHz(mhz * 1000000u);
      int a1 = solide::display_tft::pixelRoundTrip(64);
      int a2 = solide::display_tft::pixelRoundTrip(64);
      int a3 = solide::display_tft::pixelRoundTrip(64);
      Serial.printf("  %2u MHz : %2d %2d %2d\n", unsigned(mhz), a1, a2, a3);
    }
    solide::display_tft::setPanelHz(save);
    Serial.printf("TFTHZ restored %u MHz\n", unsigned(save / 1000000u));
    return;
  }
  if (line == "TFTPWR?") {
    // Is the panel POWERED AND DISPLAYING, or merely storing pixels?
    // TFTFILL? proves GRAM accepts and keeps data; it says nothing about whether
    // the glass is lit by it. RDDPM (0x0A) carries booster / sleep / display-on,
    // and if it is readable it is the only way to tell those apart from here.
    // Dumped at several widths because a wrong dummy-cycle count shows up as a
    // BIT-SHIFTED value rather than an obviously bad one.
    for (int w = 1; w <= 3; w++)
      Serial.printf("TFTPWR rddpm(w=%d)=0x%08lX\n", w,
                    (unsigned long)solide::display_tft::readReg(0x0A, w));
    Serial.printf("TFTPWR rddst=0x%08lX  madctl_expect=0x%02X\n",
                  (unsigned long)solide::display_tft::readReg(0x09, 4),
                  solide::display_tft::flipped() ? 0xE8 : 0x28);
    // Now force sleep-out + display-on and re-read: if the register is real, it
    // must CHANGE. If it reads identically either way it is not reporting state
    // and must not be trusted as a health signal.
    solide::display_tft::rearm();
    delay(20);
    Serial.printf("TFTPWR after-rearm rddpm=0x%08lX rddst=0x%08lX\n",
                  (unsigned long)solide::display_tft::readReg(0x0A, 1),
                  (unsigned long)solide::display_tft::readReg(0x09, 4));
    return;
  }
  if (line == "TFTFILL?") {
    // Drive the REAL full-panel path (the same fill the driver uses), then read
    // pixels back from the far corners. If the panel holds a full frame, the
    // blit, the window addressing and the display are all sound and any blank
    // screen is downstream of the panel entirely.
    struct { const char* name; uint16_t c; } steps[] = {
      {"red", 0xF800}, {"green", 0x07E0}, {"blue", 0x001F},
    };
    for (auto& st : steps) {
      solide::display_tft::fill(st.c);
      delay(60);
      const uint16_t a = solide::display_tft::readPixel(2, 2);
      const uint16_t b = solide::display_tft::readPixel(
          solide::display_tft::kW / 2, solide::display_tft::kH / 2);
      const uint16_t c = solide::display_tft::readPixel(
          solide::display_tft::kW - 3, solide::display_tft::kH - 3);
      Serial.printf("TFTFILL %-5s want=0x%04X  tl=0x%04X mid=0x%04X br=0x%04X  %s\n",
                    st.name, st.c, a, b, c,
                    (a == st.c && b == st.c && c == st.c) ? "OK" : "MISMATCH");
    }
    return;
  }
  if (line == "TFTID?") {
    // Decides WHERE the touch fault is. The panel's SDO and the touch's T_DO are
    // bridged onto one MISO line (GPIO 1) on this module. If the PANEL reads back
    // plausibly, MISO + the pin are fine and the fault is in the touch path; if
    // nothing reads back, the shared MISO line itself is the problem.
    const uint32_t id   = solide::display_tft::readReg(0x04, 3);   // RDDID
    const uint32_t dst  = solide::display_tft::readReg(0x09, 4);   // RDDST
    const uint32_t pm   = solide::display_tft::readReg(0x0A, 1);   // RDDPM
    Serial.printf("TFTID id=0x%06lX status=0x%08lX power=0x%02lX\n",
                  (unsigned long)id, (unsigned long)dst, (unsigned long)pm);
    return;
  }
  if (line.startsWith("TFTFLIP")) {
    // Which end of the LANDSCAPE colour panel is up. The mounting decides it and
    // software cannot detect it, so this exists to dial it in on a live device
    // rather than guess at build time and reflash. MADCTL-only: instant, and it
    // does not blank the panel.
    String a = line.substring(7); a.trim();
    if (!a.length()) {
      Serial.printf("TFTFLIP %d\n", int(agent::store::tftFlip()));
      return;
    }
    const bool on = (a.toInt() != 0);
    agent::store::setTftFlip(on);
    if (s_h.tftFlip) s_h.tftFlip(on);
    Serial.printf("TFTFLIP -> %d\n", int(on));
    return;
  }
  if (line.startsWith("TCAL")) {
    // Read or set the touch calibration measured from TOUCH?/bringup corner
    // values: "TCAL" prints it, "TCAL <minX,maxX,minY,maxY[,flags]>" stores and
    // applies it (flags: 1 swapXY, 2 invertX, 4 invertY). Parsed with the SAME
    // portable parser the web field uses, so the two cannot disagree.
    String a = line.substring(4); a.trim();
    if (a.length() == 0) {
      const String cur = agent::store::touchCal();
      Serial.printf("TCAL %s\n", cur.length() ? cur.c_str() : "(defaults)");
      Serial.flush();
      return;
    }
    nimbus::touch::Cal c;
    if (!nimbus::touch::parseCal(std::string(a.c_str()), c)) {
      reply("ERR tcal want minX,maxX,minY,maxY[,flags] (0-4095, min<max, flags 0-7)");
      return;
    }
    agent::store::setTouchCal(a);
    solide::touch::Calibration sc;
    sc.minX = c.minX; sc.maxX = c.maxX;
    sc.minY = c.minY; sc.maxY = c.maxY;
    sc.swapXY = c.swapXY; sc.invertX = c.invertX; sc.invertY = c.invertY;
    solide::touch::setCalibration(sc);
    Serial.printf("TCAL< %s (applied + persisted)\n", a.c_str());
    Serial.flush();
    return;
  }
  if (line == "TOUCH?") {
    // Raw XPT2046 state - isolates a touch-hardware fault from a hit-test or
    // render fault, and gives the corner values the calibration is read from.
    uint16_t rx = 0, ry = 0, rz = 0;
    const bool hit = solide::touch::readRaw(rx, ry, rz);
    // ⚠ z is the PRESSURE ESTIMATE (z1 - z2 + 4095), not a raw register. An idle
    // panel reads ~10 and a dead chip reads exactly 4095 - so a LOW z proves the
    // controller is answering, and raw=0,0 with a low z is simply "no finger"
    // (x/y are only sampled above the threshold). Read the other way round, this
    // line reads like dead hardware; it was, once.
    const solide::touch::Point p = solide::touch::read();
    Serial.printf("TOUCH present=%d raw=%u,%u z=%u down=%d px=%d,%d\n",
                  int(solide::touch::present()), rx, ry, rz, int(p.down), p.x, p.y);
    (void)hit;
    Serial.flush();
    return;
  }
  if (line.startsWith("TOUCHDIAG")) {
    // Finger-free XPT2046 link check (CUM-392). Reads the single-ended channels
    // that need NO touch (TEMP0, TEMP1, VBAT, AUX) through the SAME bus, settings
    // (2 MHz, MODE0) and chip select the driver's readRaw uses, so it exercises
    // exactly the path a touch read takes. A healthy link returns stable, DISTINCT
    // TEMP0 vs TEMP1; a MISO contended by a panel that will not tri-state its SDO
    // returns every channel pinned near one value (or all-zero / all-ones). This is
    // the finger-free A/B: run it with PROBES OFF, then PROBES ON, on one image.
    String a = line.substring(9); a.trim();
    if (a.startsWith("?")) { a = a.substring(1); a.trim(); }
    int n = a.length() ? a.toInt() : 50;
    if (n < 1) n = 1;
    if (n > 1000) n = 1000;
    const int8_t tcs = solide::board().tft.tcs;
    if (solide::board().touchKind != solide::TouchKind::ResistiveSpi || tcs < 0) {
      reply("TOUCHDIAG resistive-only (no XPT2046 on this board)");
      return;
    }
    // Single-ended control bytes: START | A2..A0 | MODE=0 (12-bit) | SER/DFR=1 |
    // PD=11 (reference + ADC on, so the internal channels read stable values).
    const uint8_t kCmd[4]  = {0x87 /*TEMP0*/, 0xF7 /*TEMP1*/, 0xA7 /*VBAT*/, 0xE7 /*AUX*/};
    const char*   kName[4] = {"TEMP0", "TEMP1", "VBAT ", "AUX  "};
    uint16_t mn[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}, mx[4] = {0, 0, 0, 0};
    double sum[4] = {0, 0, 0, 0}, sumsq[4] = {0, 0, 0, 0};
    int allZero = 0, allOnes = 0;
    SPIClass& bus = *solide::display_tft::bus();
    const SPISettings touchSPI(2000000, MSBFIRST, SPI_MODE0);   // the driver's kTouchSPI
    pinMode(tcs, OUTPUT);
    for (int i = 0; i < n; i++) {
      while (solide::display_tft::busy()) delay(1);   // read on an idle bus, like the driver
      uint16_t v[4] = {0, 0, 0, 0};
      bus.beginTransaction(touchSPI);
      digitalWrite(tcs, LOW);
      for (int c = 0; c < 4; c++) {
        // Two conversions, keep the second: the first settles after the channel
        // switch, exactly as the driver's X/Y read does (touch.cpp sampleRaw).
        for (int rep = 0; rep < 2; rep++) {
          bus.transfer(kCmd[c]);
          const uint8_t hi = bus.transfer(0x00);
          const uint8_t lo = bus.transfer(0x00);
          v[c] = uint16_t((((hi << 8) | lo) >> 3) & 0x0FFF);
        }
      }
      digitalWrite(tcs, HIGH);
      bus.endTransaction();
      bool z = true, o = true;
      for (int c = 0; c < 4; c++) {
        if (v[c] < mn[c]) mn[c] = v[c];
        if (v[c] > mx[c]) mx[c] = v[c];
        sum[c] += v[c];
        sumsq[c] += double(v[c]) * double(v[c]);
        if (v[c] != 0)      z = false;
        if (v[c] != 0x0FFF) o = false;
      }
      if (z) allZero++;
      if (o) allOnes++;
    }
    Serial.printf("TOUCHDIAG n=%d tcs=%d sharedMiso=%d gated=%d\n", n, int(tcs),
                  int(nimbus::boardSharedMisoResistiveTouch()),
                  int(nimbus::hw::tft::panelReadbackGated()));
    for (int c = 0; c < 4; c++) {
      const double mean = sum[c] / double(n);
      const double var  = sumsq[c] / double(n) - mean * mean;
      const double sd   = var > 0.0 ? sqrt(var) : 0.0;
      Serial.printf("TOUCHDIAG %s min=%u max=%u mean=%.1f sd=%.1f\n", kName[c],
                    unsigned(mn[c]), unsigned(mx[c]), mean, sd);
    }
    Serial.printf("TOUCHDIAG frames allzero=%d allones=%d\n", allZero, allOnes);
    Serial.flush();
    return;
  }
  if (line.startsWith("PROBES")) {
    // Master A/B for the shared-MISO touch regression (CUM-392). ON forces the
    // panel readbacks (+ the FIX-4 touch poll) back on to try to reproduce dead
    // touch on a susceptible unit; OFF is the fixed baseline; ? reports. A unit
    // whose panel releases MISO cleanly will read clean in both phases. See
    // tft_out setPanelReadOverride / main.cpp h.probes.
    String a = line.substring(6); a.trim();
    int mode = 2;   // query
    if (a == "ON" || a == "on" || a == "1")       mode = 1;
    else if (a == "OFF" || a == "off" || a == "0") mode = 0;
    else if (a.length() && a != "?") { reply("ERR probes want ON|OFF|?"); return; }
    const String st = s_h.probes ? s_h.probes(mode) : String("unavailable");
    Serial.printf("PROBES %s -> %s\n",
                  mode == 1 ? "ON" : mode == 0 ? "OFF" : "?", st.c_str());
    Serial.flush();
    return;
  }
  if (line.startsWith("BUSLOAD")) {
    // Force a full repaint every loop so TOUCHDIAG? runs under worst-case shared-bus
    // traffic (CUM-392). See main.cpp h.busLoad.
    String a = line.substring(7); a.trim();
    int mode = 2;   // query
    if (a == "ON" || a == "on" || a == "1")       mode = 1;
    else if (a == "OFF" || a == "off" || a == "0") mode = 0;
    else if (a.length() && a != "?") { reply("ERR busload want ON|OFF"); return; }
    const String st = s_h.busLoad ? s_h.busLoad(mode) : String("unavailable");
    Serial.printf("BUSLOAD %s -> %s\n",
                  mode == 1 ? "ON" : mode == 0 ? "OFF" : "?", st.c_str());
    Serial.flush();
    return;
  }
  if (line == "BLE?") {
    // BLE radio state: enabled = advertising-enabled, connected = a central is
    // linked. Lets the harness assert the Connectivity > Bluetooth toggle works.
    int en = 0, conn = 0;
    if (s_h.bleState) s_h.bleState(en, conn);
    Serial.printf("BLE enabled=%d connected=%d\n", en, conn);
    Serial.flush();
    return;
  }
  if (line == "BLEMAC?") {
    // Device BLE address - both boards advertise "Nimbus", so a client targets
    // the spare by ADDRESS, not scan-by-name.
    Serial.printf("BLEMAC %s\n", s_h.bleMac ? s_h.bleMac().c_str() : "(n/a)");
    Serial.flush();
    return;
  }
  if (line == "BONDS?") {
    // Bonded-central count (persists in NVS across reboot) + whether a pairing
    // is mid-flight. Asserts bonding survives reboot + Forget wipes it.
    int bonds = 0, pairing = 0;
    if (s_h.bleBonds) s_h.bleBonds(bonds, pairing);
    Serial.printf("BONDS count=%d pairing=%d\n", bonds, pairing);
    Serial.flush();
    return;
  }
  if (line == "FORGETBONDS") {
    if (s_h.bleForget) s_h.bleForget();
    Serial.println("BONDS cleared");
    Serial.flush();
    return;
  }
  if (line == "RAWFRAME?") {
    // 1 while the Active-posture Animator owns the ring via showFrame() (P-E).
    const int rf = (s_h.rawFrameActive && s_h.rawFrameActive()) ? 1 : 0;
    Serial.printf("RAWFRAME %d\n", rf);
    Serial.flush();
    return;
  }
  if (line.startsWith("NSNFEED ")) {
    // Feed a synthetic nsn frame (hex) through the SAME decoder/mapper/router
    // path a real BLE frame takes, so the notifier UI can be driven with no
    // broker and no BLE. The host builds the frame with the reference encoder
    // (../nsnotify notify/broker/frame.py), which keeps the wire format's
    // single source of truth - this end only moves bytes.
    //
    // ⚠ Needed because macOS BLE permissions block host-side bleak on this
    // bench, so without it the session-card UI can only ever be observed in its
    // EMPTY state.
    //
    // The frame is stamped with millis() at the moment the console pump runs,
    // which is LATER in the loop iteration than the cached now=millis() the
    // following tick() uses - so the stamp is a few ms in the future. That is
    // fine (Mapper::timeout compares signed), and it is the same reason real
    // BLE frames are safe: net::ble::drain() feeds the loop's own `now`.
    // ⚠ It was NOT fine while that comparison was unsigned: the tiny negative
    // wrapped to ~4.29e9 ms and the next tick expired every job, so an injected
    // frame vanished within one iteration and the cards never rendered. Fixed
    // in notifier_map.cpp; regression-tested by test_notifier's
    // test_timeout_ignores_a_frame_stamped_in_the_future.
    String hex = line.substring(8); hex.trim();
    if (hex.length() < 2 || (hex.length() % 2) != 0) {
      reply("ERR nsnfeed want an even-length hex string");
      return;
    }
    if (!s_h.nsnFeedByte) { reply("ERR nsnfeed unavailable (orchestrator mode?)"); return; }
    size_t n = 0;
    for (size_t i = 0; i + 1 < size_t(hex.length()); i += 2) {
      auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      const int hi = nib(hex[i]), lo = nib(hex[i + 1]);
      if (hi < 0 || lo < 0) { reply("ERR nsnfeed non-hex character"); return; }
      s_h.nsnFeedByte(uint8_t((hi << 4) | lo));
      n++;
    }
    Serial.printf("NSNFEED< %u bytes jobs=%d\n", unsigned(n),
                  s_h.jobCount ? s_h.jobCount() : -1);
    Serial.flush();
    return;
  }
  if (line.startsWith("SCREEN ")) {
    // SCREEN <eink|tft>: persist the scrModel NVS key + restart (boot-resolved,
    // like MODE). "tft" is the only supported value; "eink" is the frozen legacy
    // value, kept so this seam can drive the unsupported-display notice on demand.
    // A cable-only setter matters because the recovery/setup screen is shown on
    // the very panel whose config this fixes.
    String a = line.substring(7); a.trim();
    if (a != "eink" && a != "tft") { reply("ERR screen must be eink|tft"); return; }
    agent::store::setScreenModel(a);
    Serial.printf("SCREEN -> %s (persist + reboot)\n", a.c_str());
    Serial.flush();
    delay(120);
    ESP.restart();
    return;
  }
  if (line == "SCREEN?") {
    Serial.printf("SCREEN want=%s bound=%s\n",
                  agent::store::screenModel().c_str(),
                  (s_h.screenIsTft && s_h.screenIsTft()) ? "tft" : "eink");
    Serial.flush();
    return;
  }
  if (line.startsWith("MODE ")) {
    // MODE <0|1>: persist + restart (mode is boot-resolved). The harness's
    // ensure_mode() waits for the fresh READY beacon to confirm.
    const int m = line.substring(5).toInt();
    if (m == 0 || m == 1) {
      Serial.printf("MODE -> %d (persist + reboot)\n", m);
      Serial.flush();
      if (s_h.setMode) s_h.setMode(m);
    } else {
      reply("ERR mode must be 0|1");
    }
    return;
  }

  if (line.startsWith("PANIC ")) {
    String a = line.substring(6); a.trim();
    if ((String(" ") + a + " ").indexOf(" arm=turn ") >= 0) {
      // Arm a mid-turn panic (tg_poll deep in the transport). The flag is a word anywhere
      // in `PANIC <kind> arm=turn [round=N]`; the rest (kind, round) goes to the hook.
      String kind = a; kind.replace("arm=turn", ""); kind.trim();
      if (kind.length() == 0) kind = "nullptr";
      reply(s_h.panicArmTurn ? s_h.panicArmTurn(kind)
                             : String("PANIC arm=turn: not wired in this build (lane O1)"));
      return;
    }
    panicNow(a);
    return;
  }
  if (line.startsWith("NVSFILL ")) {
    nvsFill(line.substring(8).toInt());
    return;
  }
  if (line == "EPIPRUNE" || line.startsWith("EPIPRUNE ")) {
    // Force the 6-hourly retention pass NOW (study: before/after blob counts). A
    // turn in flight or a busy card defers it: the line says so and nothing is
    // removed. Default window matches the loop's pruneRetention(30).
    String a = line.length() > 8 ? line.substring(9) : String(""); a.trim();
    const int days = a.length() ? a.toInt() : 30;
    nimbus::orch::EpiPruneReport rep;
    const nimbus::orch::RetentionStatus st = agent::memory::pruneRetention(days, &rep);
    Serial.printf("EPIPRUNE days=%d %s\n", days, nimbus::orch::retentionSummary(st, rep).c_str());
    Serial.flush();
    return;
  }
  if (line.startsWith("LINKX ")) { linkTimeCmd(line.substring(6)); return; }
  if (line.startsWith("CARDTIME ")) { cardTimeCmd(line.substring(9)); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // E2STATE? (E2-Z17 B4: and the flash tier's bytes, cap and evictions) (E2-Z8, G64 leftover e): what engine 2 drives on the screen and the ring, in one line: the turn
  // (its chat), the screen and posture, the ring's segments, and the last manual compaction.
  if (line == "E2STATE?") {
    int seg; bool single; bool dark; uint8_t bright;
    ringSummary(seg, single, dark, bright);
    Serial.printf("E2STATE turn=%d chat=%s screen=%d posture=%d seg=%d single=%d dark=%d %s %s\n",
                  int(agent::orchestrator::turnInFlight()), agent::orchestrator::currentChat().c_str(),
                  int(s_h.curScreen ? s_h.curScreen() : 0), int(s_h.posture ? s_h.posture() : 0), seg, int(single),
                  int(dark), agent::txdev::tierLine().c_str(), agent::orchestrator::foldStatusText().c_str());
    Serial.flush();
    return;
  }
  // TXASIDE <chat>: the chat's /mem/tx folder renamed into /mem/tx-aside (kept whole), so the next
  // boot of that chat is a first engine-2 start (E2-MIG bench: a unit an earlier test image ran on).
  if (line.startsWith("TXASIDE ")) { Serial.println(agent::migratedev::setAside(line.substring(8).c_str()).c_str()); return; }
  // TXDROP <chat>: that chat's stored engine-2 conversations erased, card and flash tier (lane E2-Z77); restart after.
  if (line.startsWith("TXDROP ")) { Serial.println(agent::migratedev::dropChat(line.substring(7).c_str()).c_str()); return; }
#endif
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  if (line.startsWith("AIDREAD ")) { aidReadCmd(line.substring(8)); return; }
#endif
#if defined(NIMBUS_LAT_TRACE)
  if (line.startsWith("LAT ")) {
    if (!nimbus::lat::command(line.substring(4))) reply("LAT: not done (no memory for its rows, no clock, or a bad count)");
    return;
  }
#endif
  if (line == "LOGMS on" || line == "LOGMS off") {
    nimbus::linkTime::linkTimeLogMs = (line == "LOGMS on");
    Serial.printf("LOGMS %s now=%lu\n", nimbus::linkTime::linkTimeLogMs ? "on" : "off", (unsigned long)millis());
    return;
  }
  if (line == "BATTPIN?" || line.startsWith("BATTPIN? ")) {   // lane E2-Z69: the battery pin with each pull
    battPinProbe(line.length() > 8 ? line.substring(8) : String());
    return;
  }
  if (line == "CLOCK?" || line.startsWith("CLOCK ")) {
    // CLOCK <epoch> places the device at a chosen instant without waiting or NTP (study:
    // CLOCK + TZCHK); CLOCK +N / at HH:MM / off / ? hold a forward skew (clockSkewCmd).
    clockSkewCmd(line == "CLOCK?" ? String("?") : line.substring(6));
    return;
  }
  if (line.startsWith("TZCHK ")) {
    String rest = line.substring(6); rest.trim();
    int sp = rest.lastIndexOf(' ');   // "<posix tz> <epoch>" - tz may contain no space, epoch is last
    if (sp <= 0) { reply("TZCHK usage: TZCHK <posix-tz> <epoch>"); return; }
    String tz = rest.substring(0, sp); tz.trim();
    tzCheck(tz, atoll(rest.substring(sp + 1).c_str()));
    return;
  }
  if (line.startsWith("CAPTEST ")) {
    capTest(line.substring(8));
    return;
  }
  if (line.startsWith("BUDGET ")) {
    budgetTest(line.substring(7));
    return;
  }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  if (line == "TOOLS?") {
    toolsManifest();
    return;
  }
#endif
  if (line.startsWith("HOSTVIA ")) { hostVia(line.substring(8)); return; }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (line.startsWith("TLSRESUME ")) {   // lane E2-TLS1: whole and short handshakes, counted (src/sys/tls_resume.h)
    if (!nimbus::tlsresume::command(line.substring(10))) reply("TLSRESUME usage: TLSRESUME on | off | spoil | ?");
    return;
  }
#endif
  if (line.startsWith("PROVFAULT ")) {
    provFault(line.substring(10));
    return;
  }
  if (line.startsWith("SPENDSET")) {
    spendSet(line.substring(8));
    return;
  }
  if (line.startsWith("FLSTAT ")) { flashStat(line.substring(7)); return; }
  if (line.startsWith("BATTFLAP")) { battFlap(line.substring(8)); return; }
  if (line.startsWith("TGARCDROP ")) { tgArcDrop(line.substring(10)); return; }
  if (line.startsWith("TGINJECT ")) {
    tgInject(line.substring(9));
    return;
  }
  if (line == "TGSTALL?") {
    reply(String("TGSTALL silent=") + nimbus::pollwatch::silentS() + " step=" + nimbus::pollwatch::lastStep() +
          " streak=" + nimbus::pollwatch::streakAtBoot() + " afterStall=" + (nimbus::pollwatch::bootAfterStall() ? 1 : 0));
    return;
  }
  if (line.startsWith("TGSTALL ")) {
    // Lane TGSTALL: stop the poll task the way Lumi's stopped (spin) or blocked (block);
    // the liveness guard restarts the device about 5 minutes later. off disarms.
    String a = line.substring(8); a.trim();
    const int kind = a == "spin" ? 1 : a == "block" ? 2 : a == "off" ? 0 : -1;
    if (kind < 0) { reply("ERR TGSTALL spin|block|off"); return; }
    agent::telegram::armTestStall(kind);
    reply(String("TGSTALL armed=") + a);
    return;
  }
  if (line.startsWith("UNSENT ")) {
    unsentTest(line.substring(7));
    return;
  }
  if (line.startsWith("VISIONCHECK ")) {
    visionCheck(line.substring(12));
    return;
  }
  if (line == "PARK?" || line.startsWith("PARK ")) {
    parkTest(line == "PARK?" ? String() : line.substring(5));
    return;
  }
  if (line == "IMGMODE?" || line.startsWith("IMGMODE ")) {
    imgMode(line == "IMGMODE?" ? String("?") : line.substring(8));
    return;
  }
  if (line.startsWith("AUDIOINJECT ")) {
    // AUDIOINJECT <path>: run the hold-to-talk release path on a 16 kHz mono 16-bit
    // WAV already on the card (FSPUT it first). Text-to-speech stays off: the
    // speaker fault and the speech mute are armed until `AUDIOINJECT off`.
    String path = line.substring(12); path.trim();
    if (path == "off") {
      s_ttsMuted = false;
      nimbus::fault::set(nimbus::fault::SPEAKER, false);
      reply("AUDIOINJECT off: speech mute and speaker fault cleared");
      return;
    }
    const String said = s_h.audioInject ? s_h.audioInject(path)
                                        : String("AUDIOINJECT: not wired in this build (voice owner)");
    if (said.length()) reply(said);   // engine 2 says it after the turn, from loop() itself (main.cpp afterPass)
    return;
  }

  if (line.startsWith("CUTARM ")) {
    // CUTARM append|part|swap <n> | off (lane RB-REC7 bench, ruling 87): the next write of that kind panics
    // at its cut point, the bench's stand-in for a power cut (files_subsystem.h testArmCut).
    String rest = line.substring(7);
    rest.trim();
    using agent::files::TestCut;
    if (rest == "off") {
      agent::files::testArmCut(TestCut::None, 0);
      reply("CUTARM off");
      return;
    }
    const int sp = rest.indexOf(' ');
    const String kind = sp > 0 ? rest.substring(0, sp) : rest;
    const long at = sp > 0 ? rest.substring(sp + 1).toInt() : -1;
    const TestCut w = kind == "append" ? TestCut::Append : kind == "part" ? TestCut::Part
                    : kind == "swap" ? TestCut::Swap : TestCut::None;
    if (w == TestCut::None || at < 0) { reply("CUTARM usage: CUTARM append|part|swap <n> | off"); return; }
    agent::files::testArmCut(w, (uint32_t)at);
    reply(String("CUTARM armed ") + kind + " " + at);
    return;
  }
  if (line.startsWith("ALLOCREFUSE")) {
    // ALLOCREFUSE <n> [min bytes] | heap [min bytes] | off | ? (lane RB-REC7 bench, ruling 87): the working allocator
    // (psram_alloc.h) refuses the n-th block of at least <min bytes> (default 1024) asked for from now, once,
    // then serves as the device's PSRAM hooks do. The file aids must end such a call with no change.
    String rest = line.length() > 11 ? line.substring(12) : String("?");
    rest.trim();
    if (rest == "?") {
      Serial.printf("ALLOCREFUSE armed=%ld seen=%ld refused=%ld heap=%ld\n", s_refuseAt, s_refuseSeen, s_refused,
                    agent::files::testHeapRefused());
      return;
    }
    if (rest.startsWith("heap")) {   // ALLOCREFUSE heap [min bytes]: the next files.append's plan (files_subsystem.h)
      const long minB = rest.length() > 5 ? rest.substring(5).toInt() : 4096;
      agent::files::testArmHeapRefuse((size_t)(minB > 0 ? minB : 4096));
      reply(String("ALLOCREFUSE armed heap min ") + (minB > 0 ? minB : 4096));
      return;
    }
    if (rest == "off") {
      s_refuseAt = -1;
      nimbus::orch::setWorkingAllocators(psramWorkingAlloc, psramWorkingFree);
      reply("ALLOCREFUSE off");
      return;
    }
    const int sp = rest.indexOf(' ');
    const long n = (sp > 0 ? rest.substring(0, sp) : rest).toInt();
    const long minB = sp > 0 ? rest.substring(sp + 1).toInt() : 1024;
    if (n < 1 || minB < 0) { reply("ALLOCREFUSE usage: ALLOCREFUSE <n> [min bytes] | off | ?"); return; }
    s_refuseMin = (size_t)minB;
    s_refuseSeen = 0;
    s_refuseAt = n;
    nimbus::orch::setWorkingAllocators(refusingWorkingAlloc, psramWorkingFree);
    reply(String("ALLOCREFUSE armed ") + n + " min " + minB);
    return;
  }
  if (line.startsWith("TOOLSTALL ")) {
    // TOOLSTALL <ms>: the next tool dispatch holds the card lock for <ms> before it
    // runs, the way a slow tool does (the HIL stall leg). 0 disarms.
    const long ms = line.substring(10).toInt();
    if (ms < 0 || ms > 120000) { reply("TOOLSTALL usage: TOOLSTALL <0..120000 ms>"); return; }
    agent::memory::testArmToolStall((uint32_t)ms);
    reply(String("TOOLSTALL armed ") + ms + " ms");
    return;
  }
  if (line == "LOOPGUARD?") {
    // LOOPGUARD?: the loop guard counters (nimbus/sys/loop_guard.h). blocking= must
    // stay 0: a blocking card-lock take on the watched loop is the watchdog bug class.
    const agent::memory::LoopGuardStats g = agent::memory::loopGuardStats();
    const nimbus::sys::LoopPassMonitor& p = nimbus::loopwatch::passes();
    char buf[256];
    snprintf(buf, sizeof buf,
             "LOOPGUARD blocking=%u caller=0x%08x busy=%u parked=%u dropped=%u longHolds=%u "
             "longestHoldMs=%u tool=%s maxPassMs=%u slowPasses=%u",
             (unsigned)g.watchedBlockingTakes, (unsigned)g.lastBlockingCaller,
             (unsigned)g.loopBusySkips, (unsigned)g.parkedEvents, (unsigned)g.droppedEvents,
             (unsigned)g.longHolds, (unsigned)g.longestHoldMs,
             g.longestHoldTool[0] ? g.longestHoldTool : "-", (unsigned)p.maxPassMs(),
             (unsigned)p.slowPasses());
    reply(buf);
    return;
  }
  if (line == "TGGUARD?") { tgGuardStatus(); return; }
  if (line == "WEBGUARD?") { webGuardStatus(); return; }
  if (line == "MODELS?" || line == "MODELS passive") { modelsTest(line.substring(line.indexOf(' ') + 1)); return; }
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  if (line == "HISTV2" || line.startsWith("HISTV2 ")) {
    // HISTV2 [0|1]: the turn-structured history switch (RAM only, on at boot).
    // 0 restores the previous window and capture byte for byte (the bench's
    // byte-identical leg); no argument reports the state.
    String a = line.length() > 6 ? line.substring(7) : String("");
    a.trim();
    if (a == "0" || a == "1") agent::history::setV2Enabled(a == "1");
    Serial.printf("HISTV2 %d\n", agent::history::v2Enabled() ? 1 : 0);
    Serial.flush();
    return;
  }
#endif

  if (line.startsWith("HISTADD ")) {
    // HISTADD <chat> <n> <text>: capture <n> owner rows of <text> in <chat>, as a
    // replay storm leaves them (the history's xN collapse, L19-26), with no turn
    // and no provider call. The console runs on the watched main loop, so the card
    // lock is only tried (busy = nothing written, retry) and n is capped at 50 per
    // line to keep the pass short; repeat the line for a bigger storm.
    String rest = line.substring(8);
    rest.trim();
    const int a = rest.indexOf(' ');
    const int b = a < 0 ? -1 : rest.indexOf(' ', a + 1);
    if (a <= 0 || b <= a) { reply("HISTADD usage: HISTADD <chat> <n> <text>"); return; }
    const String chat = rest.substring(0, a);
    int n = rest.substring(a + 1, b).toInt();
    if (n < 1) n = 1;
    if (n > 50) n = 50;
    const String text = rest.substring(b + 1);
    agent::memory::LoopLock held;
    if (!held) { reply("HISTADD busy: a turn holds the card - retry"); return; }
    for (int i = 0; i < n; i++)
      agent::memory::captureMessage(chat.c_str(), "user", nimbus::orch::MsgKind::Message, text, "",
                                    String("from:bench"));
    Serial.printf("HISTADD chat=%s n=%d\n", chat.c_str(), n);
    Serial.flush();
    return;
  }

  // Unknown: echo the first token so the harness can see what was rejected.
  int sp = line.indexOf(' ');
  String verb = sp < 0 ? line : line.substring(0, sp);
  Serial.printf("ERR unknown '%s'\n", verb.c_str());
  Serial.flush();
}

}  // namespace

void begin(const Hooks& h) { s_h = h; }

void ready() {
  const int mode = s_h.mode ? s_h.mode() : 0;
  const String ip = s_h.wifiIp ? s_h.wifiIp() : String("0.0.0.0");
  Serial.printf("READY mode=%d ip=%s\n", mode, ip.c_str());  // F11/F14 boot beacon
  Serial.flush();
}

void pumpOrch() {
  // A file transfer in progress owns the byte stream: raw base64 straight to SD.
  if (s_fsActive) { fsputPump(); return; }
  // Serial is otherwise idle in Orchestrator mode: read whole lines, dispatch.
  int budget = kByteBudget;
  while (Serial.available() > 0 && budget-- > 0) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' || c == '\r') {
      if (s_line.length()) {
        dispatch(s_line);
        // Assigning a null C string frees the line's heap block (String::copy ->
        // invalidate); "" or an empty String would keep its capacity. A long TGINJECT
        // line must not hold up to kLineCap of internal RAM for the rest of the boot.
        s_line = static_cast<const char*>(nullptr);
        if (s_fsActive) { fsputPump(); return; }  // FSPUT just armed - hand the stream over
      }
    } else if (s_line.length() < kLineCap) {
      s_line += char(c);
    }
    // (chars past the cap are dropped until the next newline - matches the cap
    //  behavior of the existing orch mini-console.)
  }
}

void pumpBoot() {
  // See test_console.h. A setup()-time reader that answers PING only: the full
  // dispatch() needs the hooks main.cpp wires late in setup(), and before this
  // pump nothing read Serial at all mid-boot (the kit's reopen after a restart
  // met a healthy but PING-silent board for the whole of setup()).
  // Storm run 3 (24 Oct): the answer stays on the CONSOLE seam by construction -
  // Serial only, never telegram::send, never a captured row - and it is MARKED
  // "(boot console)" so no transcript or owner-facing scan can ever mistake it
  // for the assistant's word (the storm legs' probes ask the model to answer
  // "pong"; this line is the kit's liveness echo, not owner content). The kit's
  // PING expect() is a substring match, so the mark keeps the F13 contract.
  static String s_bootLine;
  int budget = kByteBudget;
  while (Serial.available() > 0 && budget-- > 0) {
    const int c = Serial.read();
    if (c < 0) break;
    if (c == '\n' || c == '\r') {
      if (s_bootLine == "PING") {
        Serial.printf("PONG (boot console)\n");   // F13 liveness / reconnect probe
        Serial.flush();
      }
      s_bootLine = static_cast<const char*>(nullptr);   // free the line's heap block
    } else if (s_bootLine.length() < kLineCap) {
      s_bootLine += char(c);
    }
  }
}

void onRender(uint8_t screenId, uint8_t posture, int segCount, bool single,
              bool dark, uint8_t bright) {
  // Same schema as the RENDER? reply so L3 render tests can poll OR consume this
  // push stream deterministically (F2/F4). Emitted on every render.
  Serial.printf("RENDER screen=%d posture=%d seg=%d single=%d dark=%d bright=%d\n",
                int(screenId), int(posture), segCount, int(single), int(dark),
                int(bright));
  Serial.flush();
}

bool popSaverCmd(int& minsOut) {
  if (!s_saverPending) return false;
  minsOut = s_saverCmd;
  s_saverPending = false;
  return true;
}

// One badge per failure EPISODE, not per retry: Arduino re-emits DISCONNECTED on
// every reconnect attempt (~3 s), and each re-armed badge made main.cpp repaint
// StatusIdle - invisible on the status screen (identical-frame skip) but a REAL
// full refresh whenever the Screensaver was up, flapping logo->status->logo at the
// retry cadence ("standby screen refreshes non stop with no WiFi", owner
// 2026-07-23). Latch after the first arm; a successful association re-arms.
static bool s_badgeLatched = false;

void onWifiReason(int reason) {
  if (!s_badgeLatched) { s_badge = true; s_badgeLatched = true; }
  s_badgeReason = reason;                                   // reason stays fresh for F9
  Serial.printf("WIFI_DISCONNECTED reason=%d\n", reason);   // every event - HIL parses these
  Serial.flush();
}

void onWifiGotIp(const String& ip) {
  s_badge = false;         // a successful association clears any pending auth-fail badge
  s_badgeLatched = false;  // ...and re-arms the one-shot for the NEXT failure episode
  Serial.printf("WIFI_GOT_IP %s\n", ip.c_str());            // F8
  Serial.flush();
}

bool errorBadgePending(int& reasonOut) {
  reasonOut = s_badgeReason;
  return s_badge;
}

void clearErrorBadge() { s_badge = false; }

bool sdHeldAtBoot() { return s_sdHeldBoot == kSdHeldBootMagic; }
bool ttsMuted() { return s_ttsMuted; }
void setTtsMuted(bool on) { s_ttsMuted = on; }

}  // namespace nimbus::tc

#endif  // NIMBUS_TEST
