#include "music.h"

#include <SD.h>
#include <solide/storage.h>   // activeFs(): the mounted card (SD_MMC on Freenove, SD on solide)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <solide/audio.h>

#include <algorithm>

#include <esp_heap_caps.h>

#include "../agent/memory_subsystem.h"      // tool registry
#include "../agent/store.h"                 // sfxVolume (shared master)
#include "../sys/agent_log.h"
#include "minimp3.h"                        // vendored CC0 MP3 decoder (lib/minimp3)
#include "nimbus/audio_cue.h"               // CUM-296 low-volume honesty cue (host-tested)
#include "nimbus/fault.h"
#include "nimbus/orch/media.h"
#include "nimbus/orch/status_json.h"           // addText, addQuoted: a file name in the status JSON
#include "nimbus/orch/tool_registry.h"
#include "nimbus/speaker_memory.h"             // speakerMemoryOk - room for the speaker and the radio
#include "nimbus/speaker_reply.h"              // speakerOpenFailReason - a failed open, said plainly
#include "nimbus/tts_catalog.h"             // core::downmixStereoToMono (host-tested)
#include "speaker_turn.h"                   // the memory check reads only on this task's turn

namespace music {

using nimbus::orch::MediaFormat;
using nimbus::orch::MediaQueue;
using nimbus::orch::MediaState;

static const char* kDir = "/music";

// The queue is the single source of truth for state + control; the player task and
// the caller both touch it under this mutex (short holds only, never across a play).
static MediaQueue        g_q;
static SemaphoreHandle_t g_mux = nullptr;
static bool              g_begun = false;
// Bumped by playNow/next/stop so a track currently streaming notices the queue
// changed under it and yields immediately (a "play now" must interrupt, not wait
// out the current track). The streaming loop captures it and bails when it moves.
static volatile uint32_t g_gen = 0;
// E2-OWN1: PCM bytes this track handed to the speaker (music task only), logged when the track ends, so a bench or
// the owner's log reads that a played file really reached the speaker.
static uint32_t g_fed = 0;

// ⚠ ALL SD access in this file goes through agent::memory::Lock - the one mutex
// this codebase uses to serialize the shared SD/SPI bus (memory_subsystem.h). The
// music task streams for minutes; an unlocked f.read racing a memory/file SD write
// corrupts the bus. Held ONLY around each SD op, never across spkFeedBytes.

struct Lock {
  Lock()  { if (g_mux) xSemaphoreTakeRecursive(g_mux, portMAX_DELAY); }
  ~Lock() { if (g_mux) xSemaphoreGiveRecursive(g_mux); }
};

bool mp3Supported() { return true; }   // minimp3 (CC0) is vendored in lib/minimp3

// A /music track by name, or a stored file by its absolute store path (E2-OWN1, validStoreTrack).
static std::string fullPath(const std::string& name) {
  if (!name.empty() && name[0] == '/') return name;
  return std::string(kDir) + "/" + name;
}

static bool trackOk(const std::string& t) {
  return nimbus::orch::validMusicName(t.c_str()) || nimbus::orch::validStoreTrack(t.c_str());
}

std::vector<std::string> listMusicDir() {
  std::vector<std::string> out;
  agent::memory::Lock sdlk;   // the dir scan is quick; hold the SD-bus lock for it
  File dir = solide::storage::activeFs().open(kDir);
  if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return out; }
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    if (!f.isDirectory()) {
      const char* nm = f.name();
      // f.name() can be a full path on some cores - keep only the basename.
      const char* base = nm;
      for (const char* p = nm; *p; p++) if (*p == '/') base = p + 1;
      if (nimbus::orch::validMusicName(base)) out.emplace_back(base);
    }
    f.close();
  }
  dir.close();
  std::sort(out.begin(), out.end());
  return out;
}

// Between-chunk playback control: returns false when the track should STOP; blocks
// (yielding) while Paused. A brief recursive-mutex hold reads the queue state; the
// give/take around the delay keeps the lock free while parked so control ops land.
static bool keepPlaying(uint32_t gen) {
  Lock lk;
  if (g_q.state() == MediaState::Stopped || g_gen != gen) return false;
  while (g_q.state() == MediaState::Paused && g_gen == gen) {
    xSemaphoreGiveRecursive(g_mux);
    vTaskDelay(pdMS_TO_TICKS(80));
    xSemaphoreTakeRecursive(g_mux, portMAX_DELAY);
  }
  return g_q.state() != MediaState::Stopped && g_gen == gen;
}

// Parse a canonical RIFF/WAVE header: walk chunks for 'fmt ' (sample rate) and
// 'data' (payload length). Returns true with rate+dataLen set when a data chunk is
// found. Caller holds the SD-bus lock. Split out to keep streamWav under the
// complexity gate.
static bool parseWavHeader(File& f, uint32_t& rate, uint32_t& dataLen) {
  uint8_t hdr[12];
  if (f.read(hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) return false;
  while (f.available() >= 8) {
    uint8_t ch[8];
    if (f.read(ch, 8) != 8) return false;
    const uint32_t clen = (uint32_t)ch[4] | (ch[5] << 8) | (ch[6] << 16) | ((uint32_t)ch[7] << 24);
    if (!memcmp(ch, "fmt ", 4)) {
      uint8_t fmt[16] = {0};
      const uint32_t take = clen < 16 ? clen : 16;
      f.read(fmt, take);
      rate = (uint32_t)fmt[4] | (fmt[5] << 8) | (fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
      if (clen > take) f.seek(f.position() + (clen - take));
    } else if (!memcmp(ch, "data", 4)) {
      dataLen = clen;
      return true;
    } else {
      f.seek(f.position() + clen + (clen & 1));   // skip (chunks are word-aligned)
    }
  }
  return false;
}

// Room for what the owner asked for: the open can leave the radio room (nimbus/speaker_memory.h).
// Read on the caller's speaker turn, when no other sound holds the driver's buffers.
static bool roomToOpen(uint32_t& dmaFree) {
  dmaFree = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  const uint32_t dmaLargest = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  return nimbus::sfx::speakerMemoryOk(sfx::speakerProfileHere(), nimbus::sfx::SoundKind::Asked, dmaFree, dmaLargest);
}

// Open the speaker, or log why it would not start and tell the hook. Every player in
// this file opens through here, so a failed open is never swallowed.
static bool openSpeaker(uint32_t rate, OpenHook onOpen) {
  // What the owner asked for fails honestly rather than take the last DMA memory and maybe fail anyway.
  uint32_t dmaFree = 0;
  if (!roomToOpen(dmaFree)) {
    const std::string lowWhy = nimbus::sfx::speakerLowMemoryReason(dmaFree);
    agent::alogf("speaker: %s", nimbus::sfx::speakerFailText(lowWhy).c_str());
    if (onOpen) onOpen(false, lowWhy.c_str());
    return false;
  }
  if (solide::audio::spkOpen(rate)) {
    if (onOpen) onOpen(true, "");
    return true;
  }
  const std::string why = nimbus::sfx::speakerOpenFailReason(
      heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  agent::alogf("speaker: %s", nimbus::sfx::speakerFailText(why).c_str());
  if (onOpen) onOpen(false, why.c_str());
  return false;
}

// ---- the streaming WAV player (chunked, watchdog-safe, responsive control) ----
// Returns true if the track played to its end, false if stop was requested.
static bool streamWav(const std::string& path, uint32_t gen) {
  File f;
  uint32_t rate = 16000, dataLen = 0;
  bool haveData = false;
  { agent::memory::Lock sdlk;
    f = solide::storage::activeFs().open(path.c_str(), FILE_READ);
    if (f) haveData = parseWavHeader(f, rate, dataLen); }
  if (!f) { agent::alogf("music: open failed %s", path.c_str()); return true; }
  if (!haveData || rate < 8000 || rate > 48000) {
    agent::memory::Lock sdlk; f.close(); agent::alogf("music: not a usable WAV %s", path.c_str()); return true;
  }

  solide::audio::setVolume(agent::store::sfxVolume() / 100.0f);
  if (!openSpeaker(rate, nullptr)) {
    agent::memory::Lock sdlk;
    f.close();
    return true;   // skipped, like an unopenable file; the log line says why
  }
  uint8_t buf[1024];
  uint32_t left = dataLen;
  bool finished = true;
  while (left > 0) {
    if (!keepPlaying(gen)) { finished = false; break; }   // stop/replace ends, pause holds
    const uint32_t want = left < sizeof(buf) ? left : (uint32_t)sizeof(buf);
    int got;
    { agent::memory::Lock sdlk; got = f.read(buf, want); }   // SD op under the bus lock
    if (got <= 0) break;
    solide::audio::spkFeedBytes(buf, (size_t)got);   // blocks on I2S DMA (yields) - NOT under a lock
    g_fed += (uint32_t)got;
    left -= (uint32_t)got;
  }
  solide::audio::spkClose();
  { agent::memory::Lock sdlk; f.close(); }
  return finished;
}

// ---- the streaming MP3 player (minimp3 decode -> spkFeedBytes, watchdog-safe) --
// The decoder state (~7 KB), the input + PCM buffers, AND minimp3's ~15 KB per-frame
// decode scratch all live in PSRAM, not on the task stack (CUM-222). minimp3 normally
// puts that scratch on the caller's stack, which forced the sfx task to 20 KB and left
// the 8 KB music task one MP3 track away from a stack overflow; routing it through
// mp3dec_decode_frame_ex(scratch) keeps the scarce internal SRAM free. Decode one
// frame at a time, downmix stereo to the mono speaker, feed LE16 PCM to I2S, and poll
// the same stop/pause control between frames so a 3-minute clip stays responsive and
// never blocks a watchdog-watched task.
struct Mp3Work {
  mp3dec_t dec;
  uint8_t  in[8192];
  mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];   // int16 interleaved
  int16_t  mono[MINIMP3_MAX_SAMPLES_PER_FRAME / 2];   // downmix scratch
  void*    scratch;                                   // minimp3 per-frame scratch (PSRAM)
};

// Feed one decoded frame to the speaker, downmixing stereo to mono. Split out to
// keep streamMp3 under the complexity gate. The mix math lives in lib/core so it is
// host-tested independent of the I2S sink.
static void feedMp3Frame(Mp3Work* w, int samples, int channels) {
  if (channels == 2) {
    core::downmixStereoToMono(w->pcm, samples, w->mono);
    solide::audio::spkFeedBytes((const uint8_t*)w->mono, (size_t)samples * 2);
    g_fed += (uint32_t)samples * 2;
  } else {
    solide::audio::spkFeedBytes((const uint8_t*)w->pcm, (size_t)samples * 2);
    g_fed += (uint32_t)samples * 2;
  }
}

// Top up the sliding MP3 input window from the file. `useSdLock` wraps the read in
// the shared SD-bus lock (SD music path); the LittleFS reply path passes false - it
// is not on the SD/SPI bus, so it must not contend for that mutex.
static void refillMp3(File& f, Mp3Work* w, size_t& avail, bool useSdLock) {
  if (avail >= 2048) return;
  int r;
  if (useSdLock) { agent::memory::Lock sdlk; r = f.read(w->in + avail, (int)(sizeof(w->in) - avail)); }
  else           { r = f.read(w->in + avail, (int)(sizeof(w->in) - avail)); }
  if (r > 0) avail += (size_t)r;
}

// Open the speaker at the stream's sample rate on the first decoded frame. False when
// the driver would not start (logged, told to the hook): the caller stops, since every
// later feed would be dropped and the clip would only look played.
static bool openSpeakerOnce(bool& opened, int hz, OpenHook onOpen) {
  if (opened) return true;
  uint32_t rate = hz ? (uint32_t)hz : 44100u;
  rate = rate < 8000 ? 8000 : (rate > 48000 ? 48000 : rate);
  solide::audio::setVolume(agent::store::sfxVolume() / 100.0f);
  if (!openSpeaker(rate, onOpen)) return false;
  opened = true;
  return true;
}

// The shared decode loop for both the SD-music and the LittleFS-reply paths. `f` is
// an already-open MP3 file; `useSdLock` locks each file read on the SD-bus mutex
// (SD path only). When `hasGen`, the SD queue's stop/pause control is honored via
// keepPlaying(gen); the reply path passes hasGen=false and only stops on a speaker
// fault. Returns true if the clip played to its natural end. Watchdog-safe: the
// per-frame spkFeedBytes blocks on the I2S DMA, which yields.
static bool decodeMp3Stream(File& f, Mp3Work* w, bool useSdLock, uint32_t gen, bool hasGen,
                            OpenHook onOpen = nullptr) {
  mp3dec_init(&w->dec);
  size_t avail = 0;
  bool opened = false, finished = true;
  for (;;) {
    refillMp3(f, w, avail, useSdLock);
    if (avail == 0) break;                       // EOF, all frames consumed
    if (hasGen ? !keepPlaying(gen)
               : nimbus::fault::active(nimbus::fault::SPEAKER)) { finished = false; break; }
    mp3dec_frame_info_t info;
    const int samples = mp3dec_decode_frame_ex(&w->dec, w->in, (int)avail, w->pcm, &info, w->scratch);
    if (info.frame_bytes <= 0) break;            // no full frame + no more input -> done
    memmove(w->in, w->in + info.frame_bytes, avail - (size_t)info.frame_bytes);
    avail -= (size_t)info.frame_bytes;
    if (samples <= 0) continue;                  // skipped ID3/junk, keep going
    if (!openSpeakerOnce(opened, info.hz, onOpen)) return false;
    feedMp3Frame(w, samples, info.channels);
  }
  if (opened) solide::audio::spkClose();
  else if (onOpen) onOpen(false, "the clip has no playable audio");
  return finished && opened;
}

// Allocate the decode work buffer (~13 KB) plus minimp3's per-frame scratch (~15 KB)
// in PSRAM (never on the caller's task stack). Falls back to internal heap only if
// PSRAM is exhausted. Caller frees with freeMp3Work().
static Mp3Work* allocMp3Work() {
  Mp3Work* w = (Mp3Work*)heap_caps_malloc(sizeof(Mp3Work), MALLOC_CAP_SPIRAM);
  if (!w) w = (Mp3Work*)malloc(sizeof(Mp3Work));
  if (!w) return nullptr;
  w->scratch = heap_caps_malloc((size_t)mp3dec_scratch_size(), MALLOC_CAP_SPIRAM);
  if (!w->scratch) w->scratch = malloc((size_t)mp3dec_scratch_size());
  if (!w->scratch) { heap_caps_free(w); return nullptr; }
  return w;
}

// Free a work buffer and its scratch. heap_caps_free handles both the PSRAM and the
// internal-heap fallback allocations.
static void freeMp3Work(Mp3Work* w) {
  if (!w) return;
  heap_caps_free(w->scratch);
  heap_caps_free(w);
}

static bool streamMp3(const std::string& path, uint32_t gen) {
  File f;
  { agent::memory::Lock sdlk; f = solide::storage::activeFs().open(path.c_str(), FILE_READ); }
  if (!f) { agent::alogf("music: open failed %s", path.c_str()); return true; }
  Mp3Work* w = allocMp3Work();
  if (!w) { agent::memory::Lock sdlk; f.close(); agent::alogf("music: MP3 out of memory"); return true; }
  // A track the speaker could not open, or with no playable audio, is skipped (true),
  // like an unopenable file; only a stop or skip ends the queue's advance (false).
  const bool played = decodeMp3Stream(f, w, /*useSdLock=*/true, gen, /*hasGen=*/true);
  const bool finished = played || keepPlaying(gen);
  freeMp3Work(w);
  { agent::memory::Lock sdlk; f.close(); }
  return finished;
}

bool streamMp3File(fs::FS& fs, const char* path, OpenHook onOpen) {
  auto fail = [onOpen](const char* why) {
    if (onOpen) onOpen(false, why);
    return false;
  };
  if (nimbus::fault::active(nimbus::fault::SPEAKER)) return fail("the speaker is marked faulty");
  File f = fs.open(path, FILE_READ);
  if (!f) { agent::alogf("music: mp3 reply open failed %s", path); return fail("the clip file could not be opened"); }
  Mp3Work* w = allocMp3Work();
  if (!w) { f.close(); agent::alogf("music: MP3 reply out of memory"); return fail("not enough memory to decode the clip"); }
  // No SD-bus lock (LittleFS is off that bus) and no queue gen (a short reply clip
  // is not a controllable track). Natural EOF returns true; a mid-clip speaker fault,
  // a speaker that would not open or a clip with no audio returns false.
  bool ok = decodeMp3Stream(f, w, /*useSdLock=*/false, /*gen=*/0, /*hasGen=*/false, onOpen);
  freeMp3Work(w);
  f.close();
  return ok;
}

bool streamWavFile(fs::FS& fs, const char* path, OpenHook onOpen) {
  auto fail = [onOpen](const char* why) {
    if (onOpen) onOpen(false, why);
    return false;
  };
  if (nimbus::fault::active(nimbus::fault::SPEAKER)) return fail("the speaker is marked faulty");
  File f = fs.open(path, FILE_READ);
  if (!f) { agent::alogf("music: wav reply open failed %s", path); return fail("the clip file could not be opened"); }
  uint32_t rate = 16000, dataLen = 0;
  if (!parseWavHeader(f, rate, dataLen) || rate < 8000 || rate > 48000) {
    f.close();
    agent::alogf("music: not a usable WAV reply %s", path);
    return fail("the clip is not a usable WAV file");
  }
  solide::audio::setVolume(agent::store::sfxVolume() / 100.0f);
  if (!openSpeaker(rate, onOpen)) { f.close(); return false; }
  uint8_t buf[1024];
  uint32_t left = dataLen;
  bool finished = true;
  while (left > 0) {
    if (nimbus::fault::active(nimbus::fault::SPEAKER)) { finished = false; break; }
    const int got = f.read(buf, left < sizeof(buf) ? left : (uint32_t)sizeof(buf));
    if (got <= 0) break;
    solide::audio::spkFeedBytes(buf, (size_t)got);   // blocks on I2S DMA (yields)
    left -= (uint32_t)got;
  }
  solide::audio::spkClose();
  f.close();
  return finished;
}

void stopForSpeech() {
  Lock lk;
  // Stop ANY non-stopped track, not just an actively Playing one. A PAUSED track
  // leaves the music task parked inside keepPlaying() with the driver's whole-clip
  // I2S TX mutex still held (spkClose runs only after the stream loop exits), so a
  // reply's spkOpen would block forever. Bumping g_gen + Stopped forces keepPlaying
  // to return false, the loop exits, spkClose releases the TX, and the reply plays.
  if (g_q.state() != MediaState::Stopped) { g_q.stop(); g_gen++; }
}

// Take the speaker for this track once the clip in front of it has closed, so the memory reads
// true. False when the queue moved on while it waited, or memory says no: then the queue stops,
// because every further track and every repeat would meet the same refusal in a tight loop.
static bool takeSpeakerForTrack(sfx::SpeakerTurn& turn, uint32_t gen) {
  while (!turn.take(200)) {
    if (!keepPlaying(gen)) return false;
  }
  if (!keepPlaying(gen)) return false;   // a reply may have stopped it just before the turn came
  uint32_t dmaFree = 0;
  if (roomToOpen(dmaFree)) return true;
  agent::alogf("music: stopped: %s", nimbus::sfx::speakerLowMemoryReason(dmaFree).c_str());
  Lock lk;
  g_q.stop();
  g_gen++;
  return false;
}

static void playTrack(const std::string& name, uint32_t gen) {
  if (nimbus::fault::active(nimbus::fault::SPEAKER)) { vTaskDelay(pdMS_TO_TICKS(200)); return; }
  sfx::SpeakerTurn turn;
  if (!takeSpeakerForTrack(turn, gen)) return;
  const std::string path = fullPath(name);
  // Sniff from the file head so a mislabeled extension is still handled right.
  MediaFormat fmt = MediaFormat::Unknown;
  {
    agent::memory::Lock sdlk;
    File f = solide::storage::activeFs().open(path.c_str(), FILE_READ);
    if (f) { uint8_t head[12]; int n = f.read(head, sizeof head); f.close();
             fmt = nimbus::orch::sniffFormat(head, n < 0 ? 0 : (size_t)n, name.c_str()); }
  }
  bool finished = true;
  g_fed = 0;
  if (fmt == MediaFormat::Wav) {
    finished = streamWav(path, gen);
  } else if (fmt == MediaFormat::Mp3) {
    finished = streamMp3(path, gen);   // minimp3 decode -> speaker (CC0, lib/minimp3)
  } else {
    agent::alogf("music: %s unsupported format, skipping", name.c_str());
  }
  // Advance to the next track only on a NATURAL finish AND if nothing changed the
  // queue under us (a stop/skip/replace bumped g_gen); otherwise leave the queue as
  // the control op set it, so the task's next pass reads the right current track.
  if (fmt != MediaFormat::Unknown)
    agent::alogf("music: %s %s, %u B of PCM to the speaker", finished ? "played" : "stopped", name.c_str(), (unsigned)g_fed);
  if (finished) { Lock lk; if (g_gen == gen) g_q.trackFinished(); }
}

static void musicTask(void*) {
  for (;;) {
    std::string cur;
    bool playing = false;
    uint32_t gen = 0;
    { Lock lk; playing = g_q.playing(); cur = g_q.current(); gen = g_gen; }
    if (playing && !cur.empty()) playTrack(cur, gen);
    else vTaskDelay(pdMS_TO_TICKS(120));
  }
}

void begin() {
  if (g_begun) return;
  g_begun = true;
  g_mux = xSemaphoreCreateRecursiveMutex();
  // Low priority on core 0 (same as the SFX task); 8 KB stack covers SD + decode.
  xTaskCreatePinnedToCore(musicTask, "music", 8192, nullptr, 1, nullptr, 0);
}

// ---- control API -----------------------------------------------------------

int playNow(const std::vector<std::string>& tracks) {
  std::vector<std::string> valid;
  for (const auto& t : tracks) if (trackOk(t)) valid.push_back(t);
  Lock lk;
  int n = g_q.playNow(valid);
  g_gen++;   // interrupt whatever is streaming so the new queue plays NOW
  return n;
}

int playAll() { return playNow(listMusicDir()); }

bool enqueue(const std::string& track) {
  if (!trackOk(track)) return false;
  Lock lk;
  return g_q.enqueue(track);   // append only - does not disturb the current track
}

void pause()  { Lock lk; g_q.pause(); }              // holds position; NOT an interrupt
void resume() { Lock lk; g_q.play(); }
void stop()   { Lock lk; g_q.stop(); g_gen++; }       // interrupt + halt
bool next()   { Lock lk; bool r = g_q.next(); g_gen++; return r; }   // interrupt + skip

bool stopIfCurrent(const std::string& name) {
  Lock lk;
  // Bump g_gen + Stopped so the streaming loop bails at its NEXT keepPlaying (which
  // it checks before every read), before the caller removes/renames the file under
  // its open handle. The caller holds the SD-bus lock across the destructive op, so
  // the player is fenced out of the card until then; this just makes sure it stops
  // reading rather than streaming into a reused cluster.
  if (g_q.state() != MediaState::Stopped && g_q.current() == name) {
    g_q.stop();
    g_gen++;
    return true;
  }
  return false;
}
void setRepeat(bool on) { Lock lk; g_q.setRepeat(on); }

String statusJson() {
  Lock lk;
  String j = "{\"state\":\"";
  j += nimbus::orch::mediaStateName(g_q.state());
  j += '"';
  nimbus::orch::addText(j, "current", g_q.current().c_str());   // a file's name: stored text (E2-SML2)
  j += ",\"index\":" + String(g_q.index());
  j += ",\"count\":" + String(g_q.size());
  j += ",\"repeat\":" + String(g_q.repeat() ? "true" : "false");
  j += ",\"tracks\":[";
  const auto& ts = g_q.tracks();
  for (size_t i = 0; i < ts.size(); i++) {
    if (i) j += ",";
    nimbus::orch::addQuoted(j, ts[i].c_str());
  }
  j += "]}";
  return j;
}

// CUM-296: when playback starts with the master volume below the audible floor,
// sustained music is effectively silent on the small speaker while the player still
// reports "playing". Ride an honest low-volume note on the media.play result so the
// assistant tells the user it is a volume setting, not a fault. The cue is spliced into
// the status JSON object (a JSON consumer ignores the extra fields); a no-op when the
// volume is audible. The floor and the exact copy live in nimbus::audio_cue (host-tested).
static std::string withVolumeCue(std::string status) {
  const uint8_t vol = agent::store::sfxVolume();
  const std::string cue = nimbus::lowVolumeCue(vol);
  if (cue.empty() || status.empty() || status.back() != '}') return status;
  status.pop_back();   // reopen the object to append fields (cue is ASCII, no JSON escaping needed)
  status += ",\"volumePct\":" + std::to_string(vol) + ",\"note\":\"" + cue + "\"}";
  return status;
}

// ---- media.* tools ---------------------------------------------------------
// The handlers are both engines' (lane E2-P-OUT2: engine 2 reaches them as media_play, media_pause and
// media_stop, src/agent/tools_plain_files.cpp); only engine 1 registers them under these names.

static std::string argStr(ArduinoJson::JsonObjectConst a, const char* k) {
  const char* v = a[k] | (const char*)nullptr;
  return v ? std::string(v) : std::string();
}

nimbus::orch::ToolResult playTool(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
  const std::string path = argStr(a, "path");
  const bool queue = a["queue"] | false;
  if (path.empty()) {
    int n = playAll();
    return nimbus::orch::ToolResult::ok(
        n ? withVolumeCue(std::string(statusJson().c_str()))
          : std::string("{\"error\":\"no tracks in /music\"}"));
  }
  if (!nimbus::orch::validMusicName(path.c_str()))
    return nimbus::orch::ToolResult::fail("invalid track name (SD /music, .wav or .mp3)");
  if (queue) { enqueue(path); resume(); }
  else       { playNow({path}); }
  return nimbus::orch::ToolResult::ok(withVolumeCue(std::string(statusJson().c_str())));
}

nimbus::orch::ToolResult playStored(const std::string& absPath, bool queue) {
  if (!nimbus::orch::validStoreTrack(absPath.c_str())) return nimbus::orch::ToolResult::fail(absPath);
  if (queue) { enqueue(absPath); resume(); }
  else       { playNow({absPath}); }
  return nimbus::orch::ToolResult::ok(withVolumeCue(std::string(statusJson().c_str())));
}

MediaFormat sniffFile(const std::string& absPath) {
  agent::memory::Lock sdlk;
  File f = solide::storage::activeFs().open(absPath.c_str(), FILE_READ);
  if (!f) return MediaFormat::Unknown;
  uint8_t head[12];
  const int n = f.read(head, sizeof head);
  f.close();
  // The content only: a stored name's extension is the asker's word, not the file's.
  return nimbus::orch::sniffFormat(head, n < 0 ? 0 : (size_t)n, "");
}

nimbus::orch::ToolResult pauseTool(ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
  pause();
  return nimbus::orch::ToolResult::ok(std::string(statusJson().c_str()));
}

nimbus::orch::ToolResult stopTool(ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
  stop();
  return nimbus::orch::ToolResult::ok(std::string(statusJson().c_str()));
}

nimbus::orch::ToolResult listTool(ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
  String j = "{\"available\":[";
  auto tracks = listMusicDir();
  for (size_t i = 0; i < tracks.size(); i++) { if (i) j += ","; j += "\""; j += tracks[i].c_str(); j += "\""; }
  j += "],\"player\":"; j += statusJson(); j += "}";
  return nimbus::orch::ToolResult::ok(std::string(j.c_str()));
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: no old-engine tool registers on engine 2 (RB-I0)
void registerTools() {
  auto& reg = agent::memory::registry();

  reg.add("media.play",
          "Play music from the device's SD /music folder on the speaker. With no "
          "argument, plays every track. 'path' plays one track now; add 'queue':true "
          "to append it instead of replacing. WAV plays today; MP3 needs the decoder.",
          playTool,
          R"({"type":"object","properties":{"path":{"type":"string"},"queue":{"type":"boolean"}}})");

  reg.add("media.pause", "Pause music playback (resume with media.play).", pauseTool,
          R"({"type":"object","properties":{}})");

  reg.add("media.stop", "Stop music playback and clear the queue.", stopTool,
          R"({"type":"object","properties":{}})");

  reg.add("media.list", "List the tracks in SD /music and the current playback state.", listTool,
          R"({"type":"object","properties":{}})");
}
#endif

}  // namespace music
