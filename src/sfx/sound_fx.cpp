#include "sound_fx.h"
#include "sfx_sync.h"
#include "speaker_turn.h"  // whose turn on the speaker; the memory check reads after taking it
#include "music.h"   // streamMp3File (MP3 reply playback) + stopForSpeech (I2S duck)

#include <Arduino.h>
#include <atomic>
#include <ArduinoJson.h>
#include <SD.h>
#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <solide/audio.h>
#include <solide/storage.h>   // activeFs() - is the mounted card the raw SD global?
#include <solide/ring.h>   // ring::Status - the JobState vocabulary for edge mapping

#include "../sys/agent_log.h"
#include "../sys/heap_watch.h"    // allocFails - did a failed open really run out of memory
#include "../sys/ps_json.h"       // PsramJsonAllocator (manifest parse off internal heap)
#include "../sys/psram_static.h"  // the reply record lives in PSRAM, not internal .bss
#include "../agent/store.h"
#include "../agent/memory_subsystem.h"  // memory::haveSd()
#include "nimbus/fault.h"
#include "nimbus/sfx_clip.h"        // playClip - a built-in clip from flash to the speaker (host-tested)
#include "nimbus/sfx_paths.h"
#include "nimbus/speaker_memory.h"  // CueGate - when the speaker may open (host-tested)
#include "nimbus/speaker_reply.h"   // ReplyTicket - the spoken reply's outcome (host-tested)

#include "sfx_basic_data.h"  // generated: the embedded basic clips, packed (THE one include site)

#ifndef BOARD_HAS_PSRAM
#error "the built-in sounds are unpacked into PSRAM: a board without it needs a way of its own (playEmbedded)"
#endif

namespace sfx {

using nimbus::sfx::Ev;
using nimbus::sfx::RateGate;

namespace {

constexpr int kQueueDepth = 2;
constexpr int kMaxVariants = 8;   // variants per (slug, pool) the resolver considers
// sfx task stack. minimp3's ~15 KB per-frame decode scratch now lives in PSRAM
// (music::streamMp3File -> mp3dec_decode_frame_ex, CUM-222), so the stack no longer
// carries it. What remains is the sync tick's TLS client (~8 KB peak) plus playback
// transients, so 12 KB gives comfortable margin (matches the async_tcp TLS stack).
// See begin() for the full rationale + the bench validation note.
constexpr uint32_t kSfxStackBytes = 12288;
// How long a spoken reply waits for a track it stopped to close. A track leaves at its next
// chunk, so this only runs out with the card lock stuck. Under the reply tool's own 10 s wait.
constexpr uint32_t kReplyTurnWaitMs = 5000;

struct Item {
  uint8_t ev;
  bool    forced;   // console/web test play: skip nothing at play time, it was pre-gated
  bool    speak = false;  // play a synthesized reply (LittleFS) instead of an event
                          // clip - the reply.speak tool queues here so an in-turn TTS
                          // readout never blocks tg_poll for the clip's duration
                          // (a ~12 s inline fetch+playback starved loopTask's
                          // watchdog: task_wdt -> abort, field "harness reset").
  bool    mp3 = false;    // reply format: true => /reply.mp3 (minimp3), false =>
                          // /reply.wav. A Mistral (MP3-only) device uses the MP3
                          // branch so it can finally speak.
  uint32_t ticket = 0;    // the reply's ticket (g_reply): its outcome is reported there
};

bool          g_began = false;
bool          g_orch = false;
volatile bool g_muted = false;
volatile bool g_cfgDirty = false;           // web/menu asked to re-read config; sfx task services it
uint8_t       g_level = 0;
char          g_theme[12] = "pulse";
RateGate      g_gate;                       // 300 ms global gap / 2 s per-event
QueueHandle_t g_q = nullptr;

// Variant counts per (event, pool): [0] = /sfx/custom/ (owner-dropped clips,
// directory-scanned - never synced), [1] = active theme pool, [2] = general.
// Rebuilt by rescan() from the synced /sfx/manifest.json + the custom dir scan;
// zero => tier absent.
constexpr int kPoolCustom  = 0;
constexpr int kPoolTheme   = 1;
constexpr int kPoolGeneral = 2;
uint8_t g_counts[(int)Ev::COUNT][3] = {};

// Per-job status edge table (round-robin): fire only on CHANGE to a trigger
// status - brokers re-send frames and a stuck job must not re-voice every frame.
struct JobEdge { uint32_t key; uint8_t status; bool used; };
JobEdge (&g_jobs)[12] = ::nimbus::psramStatic<JobEdge[12]>();   // PSRAM (offsets the reply record's internal bytes)
int     g_jobsNext = 0;

bool sdUsable() {
  // E2-F1: never while the card is being erased (the store's barrier) or formatted (the format's stop).
  return agent::memory::haveSd() && cardIsRawSd() && !nimbus::fault::active(nimbus::fault::SD) &&
         !agent::memory::erasing() && !cardUseStopped();
}

bool speakerUsable() { return !nimbus::fault::active(nimbus::fault::SPEAKER); }

// Try one pool's WAV for the event (random variant). True if a file PLAYED.
bool playFromPool(Ev e, const char* pool, uint8_t count) {
  if (count == 0) return false;
  const uint8_t k = esp_random() % count;
  char path[64];
  snprintf(path, sizeof(path), "/sfx/%s/%s-%u.wav", pool, nimbus::sfx::slug(e), k);
  CardUse use;   // E2-F1: the clip's reads (its length, a few seconds at most)
  return use && solide::audio::playWavFile(SD, path);
}

// One event's sound, when memory allows (nimbus/speaker_memory.h: a failed open is not worth
// trying, it takes the radio's buffers while it fails). sfx task only.
nimbus::sfx::CueGate g_cueGate(speakerProfileHere());

const nimbus::sfx::PackedClip* embeddedClip(Ev e) {
  const char* s = nimbus::sfx::slug(e);
  for (const auto& c : sfx_basic::kClips)
    if (strcmp(c.slug, s) == 0) return &c;
  return nullptr;
}

// What one built-in clip takes, for the bench (test builds, console SFX <slug>): the time to unpack it, and PSRAM free
// and in its largest block before, while and after it plays. The first line comes right before the speaker is asked.
#ifdef NIMBUS_TEST
class ClipProbe {
 public:
  explicit ClipProbe(const nimbus::sfx::PackedClip& c) : c_(c), before_(now()), at_(micros()) {}
  void unpacked() {
    const uint32_t us = micros() - at_;
    const Psram during = now();
    Serial.printf("SFXCLIP %s ready unpack=%uus psram before=%u/%u during=%u/%u\n", c_.slug, (unsigned)us,
                  before_.free, before_.largest, during.free, during.largest);
    at_ = micros();
  }
  void done() {
    const uint32_t ms = (micros() - at_) / 1000;
    const Psram after = now();
    Serial.printf("SFXCLIP %s done play=%ums of %ums psram after=%u/%u\n", c_.slug, (unsigned)ms,
                  (unsigned)(c_.samples * 1000 / c_.rate), after.free, after.largest);
  }

 private:
  struct Psram {
    unsigned free, largest;
  };
  static Psram now() {
    return {(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)};
  }
  const nimbus::sfx::PackedClip& c_;
  Psram before_;
  uint32_t at_;
};
#else
struct ClipProbe {
  explicit ClipProbe(const nimbus::sfx::PackedClip&) {}
  void unpacked() {}
  void done() {}
};
#endif

// The built-in clip, unpacked into PSRAM for as long as it plays: one piece of at most 59,409 B, never internal
// memory. When PSRAM has no such piece nothing plays, the log says so once (until a clip finds room again), and
// `clipRoom` turns false, so that it does not count as a memory failure of the speaker, which was not asked at all.
bool playEmbedded(Ev e, bool& clipRoom) {
  using nimbus::sfx::ClipPlay;
  const nimbus::sfx::PackedClip* c = embeddedClip(e);
  if (!c) return false;
  ClipProbe probe(*c);
  const ClipPlay r = nimbus::sfx::playClip(
      *c, [](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }, heap_caps_free,
      [&probe](const int16_t* pcm, size_t n, uint32_t rate) {
        probe.unpacked();
        return solide::audio::playPcm(pcm, n, rate);
      });
  probe.done();
  clipRoom = r != ClipPlay::NoMemory;
  if (g_cueGate.clipLineDue(clipRoom)) agent::alogf("sfx: %s did not play: no PSRAM to unpack it", c->slug);
  return r == ClipPlay::Played;
}

// One tier of the resolver: SD custom pool -> SD theme pool -> SD general pool -> embedded
// basic. /sfx/custom/ is the owner's local override folder: drop <slug>-<n>.wav files there
// (numbered from 0) and they win over everything.
constexpr int kClipTiers = 4;
bool playTier(Ev e, int tier, bool sd, bool& clipRoom) {
  switch (tier) {
    case 0: return sd && playFromPool(e, "custom", g_counts[(int)e][kPoolCustom]);
    case 1: return sd && playFromPool(e, g_theme, g_counts[(int)e][kPoolTheme]);
    case 2: return sd && playFromPool(e, "general", g_counts[(int)e][kPoolGeneral]);
    default: return playEmbedded(e, clipRoom);
  }
}

// The resolver. Every missing clip falls through and "nothing played" is a valid, silent outcome.
// A failed allocation ends the walk: the next tier would be one more open (nimbus/speaker_memory.h).
nimbus::sfx::ClipResult resolveAndPlay(Ev e) {
  if (!speakerUsable() || g_muted) return {false, false};   // re-check at play time (queue delay)
  const bool sd = sdUsable();
  bool clipRoom = true;
  nimbus::sfx::ClipResult r = nimbus::sfx::playFirstTier(
      kClipTiers, [e, sd, &clipRoom](int tier) { return playTier(e, tier, sd, clipRoom); },
      [] { return (uint32_t)nimbus::heapwatch::allocFails(); });
  if (!clipRoom) r.allocFailed = false;   // PSRAM was short, not the speaker's memory: the cues are not held for it
  return r;
}

uint32_t dmaFreeNow() { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL); }
uint32_t dmaLargestNow() { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL); }

// A sound the owner asked for did not play: the log says so, since nothing else will.
void askedNotPlayed(const Item& it, const char* why) {
  if (!g_cueGate.askedLineDue(millis())) return;
  agent::alogf("sfx: %s did not play: %s", nimbus::sfx::slug((Ev)it.ev), why);
}

void cueRefused(uint32_t dmaFree, uint32_t dmaLargest) {
  if (!g_cueGate.logDue(millis())) return;
  agent::alogf("sfx: %u sound(s) skipped, low memory (DMA free %u, largest %u, hold %u s)",
               (unsigned)g_cueGate.skipped(), (unsigned)dmaFree, (unsigned)dmaLargest,
               (unsigned)(g_cueGate.holdMs() / 1000));
  g_cueGate.clearSkipped();
}

void playEvent(const Item& it) {
  using nimbus::sfx::SoundKind;
  SpeakerTurn turn;
  if (!turn.take(0)) {   // a track is on the speaker
    if (it.forced) askedNotPlayed(it, "a track is playing");
    return;
  }
  const uint32_t dmaFree = dmaFreeNow();
  const uint32_t dmaLargest = dmaLargestNow();
  if (!g_cueGate.allow(it.forced ? SoundKind::Asked : SoundKind::Cue, dmaFree, dmaLargest, millis())) {
    if (it.forced) askedNotPlayed(it, nimbus::sfx::speakerLowMemoryReason(dmaFree).c_str());
    else cueRefused(dmaFree, dmaLargest);
    return;
  }
  const nimbus::sfx::ClipResult r = resolveAndPlay((Ev)it.ev);
  g_cueGate.finished(r.played, r.allocFailed, millis());
  if (it.forced && !r.played)
    askedNotPlayed(it, r.allocFailed ? "the speaker could not open, out of memory" : "no clip, no room to unpack it, or the speaker would not open");
}

// Read NVS config into the live engine state and recount SD variants. Runs
// ONLY on the sfx task (or pre-task at boot) so g_level/g_theme/g_counts stay
// single-writer - playback (also on the sfx task) can never read a half-rebuilt
// count table. Post-boot config edits arrive via the g_cfgDirty flag, never by
// mutating this state from the web/menu task.
void applyConfig() {
  g_level = g_orch ? agent::store::sfxLevelOrch() : agent::store::sfxLevelNotif();
  String t = agent::store::sfxTheme();
  strncpy(g_theme, t.c_str(), sizeof(g_theme) - 1);
  g_theme[sizeof(g_theme) - 1] = 0;
  // Master speaker volume is a driver-global (covers SFX + TTS + beep); set it
  // here so it applies at boot and re-applies on any config change.
  solide::audio::setVolume(agent::store::sfxVolume() / 100.0f);
  rescan();
}

// The newest spoken reply's outcome: the sfx task writes it, the turn's reply.speak
// reads it (awaitReplyStart). Short critical sections only.
nimbus::sfx::ReplyTicket& g_reply = ::nimbus::psramStatic<nimbus::sfx::ReplyTicket>();   // PSRAM; the mux stays internal
portMUX_TYPE  g_replyMux = portMUX_INITIALIZER_UNLOCKED;
uint32_t      g_playingTicket = 0;   // sfx task only: the reply the open hook reports for

void replyOpened(bool ok, const char* why) {
  portENTER_CRITICAL(&g_replyMux);
  if (ok) g_reply.playing(g_playingTicket);
  else g_reply.failed(g_playingTicket, why);
  portEXIT_CRITICAL(&g_replyMux);
}

void replyDone(uint32_t ticket) {
  portENTER_CRITICAL(&g_replyMux);
  g_reply.done(ticket);
  portEXIT_CRITICAL(&g_replyMux);
}

// Play one spoken reply on this task and report its outcome to its ticket.
void playReply(const Item& it) {
  g_playingTicket = it.ticket;
  if (!speakerUsable() || g_muted) {
    replyOpened(false, g_muted ? "the microphone is recording" : "the speaker is marked faulty");
    return;
  }
  // Both the reply and any music track feed the ONE shared I2S TX (the driver
  // serializes it with a whole-clip mutex), so an active track would make the
  // reply queue behind minutes of audio. Duck music first: a spoken reply wins.
  music::stopForSpeech();
  // The track gives its buffers back only when it has closed: read the memory after that.
  SpeakerTurn turn;
  if (!turn.take(kReplyTurnWaitMs)) {
    replyOpened(false, "the playing track did not stop in time");
    return;
  }
  const bool played = it.mp3 ? music::streamMp3File(LittleFS, "/reply.mp3", replyOpened)
                             : music::streamWavFile(LittleFS, "/reply.wav", replyOpened);
  if (!played) agent::alogf("sfx: %s did not play to its end", it.mp3 ? "/reply.mp3" : "/reply.wav");
  replyDone(it.ticket);   // a no-op for a failed ticket: done never hides a failure
}

void sfxTask(void*) {
  Item it;
  for (;;) {
    if (g_cfgDirty) { g_cfgDirty = false; applyConfig(); }   // serviced on THIS task
    // Wait for a sound; on idle timeouts run the SD sync's bounded tick. One
    // shared task/stack - a second dedicated sync task measurably starved the
    // ~25 KB resting internal heap. A sound queued mid-download plays right
    // after the current bounded step finishes (a few seconds, worst case).
    if (xQueueReceive(g_q, &it, pdMS_TO_TICKS(2000)) == pdTRUE) {
      if (it.speak) {
        // Spoken reply. /reply.wav|/reply.mp3 may be overwritten by a rapid next
        // synth - acceptable for speech (latest wins; the older ticket then reads as
        // replaced). Muted/faulted checks re-run here, not just at post time.
        playReply(it);
      } else {
        playEvent(it);
      }
    } else {
      sfxsync::tick();
    }
  }
}

}  // namespace

void begin(bool orchestratorMode) {
  if (g_began) return;
  g_orch = orchestratorMode;
  applyConfig();   // synchronous at boot - single-threaded, no sfx task yet
  g_q = xQueueCreate(kQueueDepth, sizeof(Item));
  if (!g_q) {   // a decorative subsystem must never brick the device - bail quietly
    agent::alogf("sfx: queue alloc failed - sfx disabled");
    return;     // g_began stays false: fire()/play() no-op, tier reports off
  }
  // Low priority, core 0 (main loop + LED render live on core 1): a sound is
  // decoration - it must never contend with rendering or the radio tasks.
  // Stack: playback transients + the sync tick's TLS client (~8 KB peak). A spoken
  // MP3 reply decodes on this task via music::streamMp3File, but minimp3's ~15 KB
  // mp3dec_scratch_t (grbuf + syn + maindata) now lives in PSRAM via
  // mp3dec_decode_frame_ex (CUM-222) instead of on this stack, so 12 KB holds the
  // remaining TLS+playback depth with margin (was 20 KB when the scratch was on the
  // stack; that -8 KB returns to the internal-SRAM free pool - bench-measured
  // heapMin +~9 KB on the Solide S3. The largest contiguous block is layout-bound and
  // did not move on that board). If a
  // board cannot spare this, xTaskCreate fails and sfx (and on-device voice) degrade
  // gracefully rather than bricking. High-water is surfaced in /api/state
  // (mem.sfxStackMin). BENCH: confirm the sfx + music stack high-water keeps >2 KB
  // free on a real MP3 reply / track and that free internal heap stays healthy.
  if (xTaskCreatePinnedToCore(sfxTask, "sfx", kSfxStackBytes, nullptr, 1, nullptr, 0) != pdPASS) {
    agent::alogf("sfx: task create failed - sfx disabled");
    vQueueDelete(g_q);
    g_q = nullptr;
    return;
  }
  g_began = true;
  agent::alogf("sfx: up (mode=%s level=%u theme=%s tier=%s)",
               g_orch ? "orch" : "notifier", g_level, g_theme, tierStr());
}

void fire(Ev e) {
  if (!g_began || !g_q) return;
  if (!nimbus::sfx::shouldPlay(e, g_level, g_orch)) return;
  if (!speakerUsable() || g_muted) return;
  if (!g_gate.allow(e, millis())) return;
  Item it{(uint8_t)e, false};
  xQueueSend(g_q, &it, 0);   // full queue -> drop; sounds never backpressure
}

bool onJobState(uint32_t key, uint8_t status) {
  using solide::ring::Status;
  // Find / update the edge slot for this key.
  JobEdge* slot = nullptr;
  for (auto& j : g_jobs)
    if (j.used && j.key == key) { slot = &j; break; }
  if (status == (uint8_t)Status::Offline) {
    if (slot) slot->used = false;      // job gone - free the slot, no sound
    return slot != nullptr;            // a LIVE job leaving is an edge; a re-sent
  }                                    // offline for an unknown key is not
  if (slot && slot->status == status) return false;   // repeat frame - not an edge
  if (!slot) {                                   // new key: prefer a free slot,
    for (auto& j : g_jobs)                       // evict a live one only when full
      if (!j.used) { slot = &j; break; }
    if (!slot) {
      slot = &g_jobs[g_jobsNext];
      g_jobsNext = (g_jobsNext + 1) % (int)(sizeof(g_jobs) / sizeof(g_jobs[0]));
    }
    slot->used = true;
    slot->key = key;
  }
  slot->status = status;
  switch ((Status)status) {
    case Status::Done:             fire(Ev::AgentDone); break;
    case Status::Error:            fire(Ev::Error); break;
    case Status::WaitingInput:
    case Status::AwaitingApproval: fire(Ev::NeedsYou); break;
    default: break;   // Idle/Running edges stay silent here (spawn has its own hook)
  }
  return true;
}

uint32_t speakReply(bool mp3) {
  if (!g_began || !g_q) return 0;
  if (!speakerUsable()) return 0;
  Item it{0, false, true, mp3};
  portENTER_CRITICAL(&g_replyMux);
  it.ticket = g_reply.queue();
  portEXIT_CRITICAL(&g_replyMux);
  if (xQueueSend(g_q, &it, 0) == pdTRUE) return it.ticket;
  portENTER_CRITICAL(&g_replyMux);
  g_reply.failed(it.ticket, "the sound queue is full");   // full queue -> honest 0
  portEXIT_CRITICAL(&g_replyMux);
  return 0;
}

bool awaitReplyStart(uint32_t ticket, uint32_t timeoutMs, String* why) {
  const uint32_t start = millis();
  for (;;) {
    // Copy the small record under the lock and read it outside: no allocation may
    // happen inside a critical section.
    portENTER_CRITICAL(&g_replyMux);
    const nimbus::sfx::ReplyTicket snap = g_reply;
    portEXIT_CRITICAL(&g_replyMux);
    const nimbus::sfx::ReplyState st = snap.state(ticket);
    if (nimbus::sfx::started(st)) return true;
    if (nimbus::sfx::settled(st)) {
      if (why) *why = snap.why(ticket).c_str();
      return false;
    }
    if (millis() - start >= timeoutMs) {
      if (why) *why = String("the speaker did not start within ") + (unsigned)(timeoutMs / 1000) +
                      " s (it may still play)";
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

bool play(const char* s, String* lowMemory) {
  Ev e;
  if (!g_began || !nimbus::sfx::parseSlug(s, e)) return false;
  if (!speakerUsable() || g_muted) return true;   // known slug, muted - "handled"
  if (lowMemory) {   // the caller can answer the owner: say it now, queue nothing
    const uint32_t dmaFree = dmaFreeNow();
    if (!nimbus::sfx::speakerMemoryOk(speakerProfileHere(), nimbus::sfx::SoundKind::Asked, dmaFree, dmaLargestNow())) {
      *lowMemory = nimbus::sfx::speakerLowMemoryReason(dmaFree).c_str();
      agent::alogif("sfx: %s not played: %s", s, lowMemory->c_str());
      return true;
    }
  }
  Item it{(uint8_t)e, true};
  xQueueSend(g_q, &it, 0);
  return true;
}

void setMuted(bool m) { g_muted = m; }

void refreshConfig() {
  // Called from the web (config apply) and on-device menu tasks. Do NOT read
  // NVS or rescan the SD manifest here - that would write g_level/g_theme/
  // g_counts from a foreign task while the sfx task plays. Flag it; the sfx
  // task applies it on its next wake. Pre-boot (no task yet) apply inline.
  if (!g_began) { applyConfig(); return; }
  g_cfgDirty = true;
}

// Count the owner's /sfx/custom/ clips by directory scan (there is no manifest
// for that pool - it is never synced; safeRepoPath refuses sd/custom/ entries).
// Files must be "<slug>-<n>.wav" numbered contiguously from 0; a sparse set
// still falls through safely (a missing variant just misses into the theme pool).
void scanCustomDir() {
  File dir = SD.open("/sfx/custom");
  if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return; }
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    if (!f.isDirectory()) {
      const char* nm = f.name();
      const char* base = strrchr(nm, '/');
      base = base ? base + 1 : nm;
      char slugBuf[24];
      unsigned n = 0;
      Ev e;
      if (nimbus::sfx::parseClipFilename(base, slugBuf, sizeof(slugBuf), &n) &&
          nimbus::sfx::parseSlug(slugBuf, e) && n < kMaxVariants &&
          g_counts[(int)e][kPoolCustom] < kMaxVariants)
        g_counts[(int)e][kPoolCustom]++;
    }
    f.close();
  }
  dir.close();
}

void rescan() {
  memset(g_counts, 0, sizeof(g_counts));
  CardUse use;   // E2-F1: the custom folder's walk and the manifest's read
  if (!use || !sdUsable()) {
    agent::alogf(agent::memory::haveSd() && !cardIsRawSd()
                     ? "sfx: rescan - SD sound tier off on this board (card is not the SPI SD)"
                     : "sfx: rescan - no SD");
    return;
  }
  scanCustomDir();
  File f = SD.open("/sfx/manifest.json", FILE_READ);
  if (!f) { agent::alogf("sfx: rescan - no /sfx/manifest.json"); return; }
  JsonDocument filter;
  filter["files"].add<JsonObject>()["path"] = true;
  JsonDocument doc(&agent::PsramJsonAllocator::instance());
  DeserializationError err = deserializeJson(doc, f, DeserializationOption::Filter(filter));
  f.close();
  if (err) { agent::alogf("sfx: manifest parse: %s", err.c_str()); return; }
  for (JsonObjectConst fo : doc["files"].as<JsonArrayConst>()) {
    const char* p = fo["path"] | "";
    if (strncmp(p, "sd/", 3) != 0) continue;      // basic tier is embedded, skip
    const char* pool = p + 3;
    const char* sl = strchr(pool, '/');
    if (!sl) continue;
    const size_t poolLen = (size_t)(sl - pool);
    int poolIdx = -1;
    if (strncmp(pool, g_theme, poolLen) == 0 && g_theme[poolLen] == 0) poolIdx = kPoolTheme;
    else if (poolLen == 7 && strncmp(pool, "general", 7) == 0)         poolIdx = kPoolGeneral;
    if (poolIdx < 0) continue;
    // "<slug>-<n>.wav" -> slug (shared, host-tested parser)
    char slugBuf[24];
    unsigned n = 0;
    if (!nimbus::sfx::parseClipFilename(sl + 1, slugBuf, sizeof(slugBuf), &n)) continue;
    Ev e;
    if (!nimbus::sfx::parseSlug(slugBuf, e)) continue;
    if (g_counts[(int)e][poolIdx] < kMaxVariants) g_counts[(int)e][poolIdx]++;
  }
  int custN = 0, themeN = 0, genN = 0;
  for (const auto& row : g_counts) {
    custN += row[kPoolCustom];
    themeN += row[kPoolTheme];
    genN += row[kPoolGeneral];
  }
  agent::alogf("sfx: rescan - custom=%d, theme(%s)=%d, general=%d clips",
               custN, g_theme, themeN, genN);
}

bool cardIsRawSd() { return &solide::storage::activeFs() == static_cast<fs::FS*>(&SD); }

// E2-F1: the card format's handshake (sound_fx.h). The count goes up BEFORE the stop flag is read, so a use that
// passed the check is always seen by the format's wait.
namespace {
std::atomic<int> g_cardUses{0};
std::atomic<bool> g_cardStop{false};
}  // namespace
void stopCardUse() { g_cardStop.store(true); }
bool cardUseStopped() { return g_cardStop.load(); }
bool cardWorkIdle() { return g_cardUses.load() == 0; }
bool cardUseBegin() {
  g_cardUses.fetch_add(1);
  if (!g_cardStop.load()) return true;
  g_cardUses.fetch_sub(1);
  return false;
}
void cardUseEnd() { g_cardUses.fetch_sub(1); }

const char* tierStr() {
  if (g_level == 0) return "off";
  if (sdUsable())
    for (const auto& row : g_counts)
      if (row[0] || row[1] || row[2]) return "sd";
  return "basic";
}

uint8_t     level() { return g_level; }
const char* theme() { return g_theme; }

bool isSilent() { return g_level == 0 || !speakerUsable() || g_muted; }

}  // namespace sfx
