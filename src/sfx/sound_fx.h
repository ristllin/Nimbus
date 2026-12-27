#pragma once
#include <Arduino.h>
#include <cstdint>

#include "nimbus/sfx_map.h"

// sound_fx - the device SFX engine: sound-cue feedback for device
// operations, the audio counterpart of the ring's Dark/Calm/Full language.
//
// Portable core (event vocabulary, per-mode tier ranks, rate gate) lives in
// lib/core nimbus/sfx_map.*; this layer owns config (NVS via agent::store),
// per-job status EDGE detection, file resolution and playback.
//
// Resolution per event slug (all failures fall through SILENTLY - the device
// is perfect with no SD, no WiFi, no files):
//   SD /sfx/custom/<slug>-<n>.wav   (owner-dropped clips, directory-scanned;
//                                    never synced - the manifest can't touch it)
//   -> SD /sfx/<theme>/<slug>-<n>.wav  (random variant; counts from the synced
//                                       manifest)         [theme = sfxTheme()]
//   -> SD /sfx/general/<slug>-<n>.wav
//   -> embedded basic clip (src/sfx/sfx_basic_data.h, packed in flash, unpacked
//      into PSRAM while it plays; no room there: silence and one log line)
//   -> silence
//
// Playback runs on a dedicated LOW-priority task (solide::audio is synchronous;
// nothing here ever blocks the caller). fire() gates on: level x mode rank
// (sfx_map), nimbus::fault SPEAKER, the voice-capture mute, and the RateGate -
// then enqueues (queue depth 2, drop when full: sounds are decoration, never
// backpressure).
namespace sfx {

// Start the engine. Call once from setup() AFTER NVS/config is readable and
// solide::begin() has run; `orchestratorMode` = the boot-resolved mode (a mode
// switch reboots, so it is fixed for the process lifetime).
void begin(bool orchestratorMode);

// Fire an event through the full gate chain (cheap; safe from any task).
void fire(nimbus::sfx::Ev e);

// JobState feed with per-key EDGE detection: fires AgentDone / Error / NeedsYou
// only when a job's status CHANGES to the trigger status (brokers re-send
// frames; repeats must not re-voice). `status` is solide::ring::Status as int.
// Returns true when this frame was a real EDGE for the key (new job, status
// change, or a live job going Offline) - repeats/heartbeat re-sends return
// false. The screensaver's activity clock keys off this so a chatty broker
// can't keep the panel awake forever.
bool onJobState(uint32_t key, uint8_t status);

// Direct play by slug (console `SFX <slug>` / web test button): bypasses the
// level + rate gates but still respects the speaker fault + voice mute.
// Returns false for an unknown slug (a failed/missing file is still "true" -
// resolution is fall-through by design). A refusal on the sfx task (too little memory, a
// track on the speaker) leaves a log line. A caller that can answer the owner passes
// `lowMemory`: too little free now sets it to the reason and queues nothing.
bool play(const char* slug, String* lowMemory = nullptr);

// Queue a freshly-synthesized spoken reply for playback on the sfx task. `mp3`
// selects the format: true plays /reply.mp3 through the vendored minimp3 decoder
// (a Mistral device emits MP3 only), false plays /reply.wav.
// Returns the reply's ticket (0 = not queued). reply.speak MUST use this rather than
// playing inline: on tg_poll the ~8-12 s fetch+playback starved loopTask's watchdog.
// Any active music track is ducked (stopped) first - both share the one I2S TX.
uint32_t speakReply(bool mp3);
// Wait up to `timeoutMs` for the sfx task to open the speaker for `ticket`. True once
// the clip is playing (or played); false with `why` when the file, the decoder or the
// speaker driver failed, a newer reply replaced it, or the wait ran out. Blocks the
// caller in 50 ms steps: never call it from a task the watchdog watches.
bool awaitReplyStart(uint32_t ticket, uint32_t timeoutMs, String* why);

// Voice capture mute: suppress SFX while the mic records (don't pollute STT).
void setMuted(bool muted);

// Re-read level/theme from NVS (call after a web config save).
void refreshConfig();

// Rebuild the SD variant-count cache from /sfx/manifest.json (call after a
// sync completes or the SD tier changes).
void rescan();

// Can the SD tier reach the card? Its reads and writes go through the raw Arduino
// `SD` (SPI) global. On an SDMMC board (Freenove/CYD) the card is mounted through
// SD_MMC and `SD` is never begun, so every SD call fails "File system is not mounted":
// the sync retried each missing clip 3 times (7 s a clip) on every pass, forever. The
// SD tier (player and sync) runs only where the mounted card IS the raw `SD` global.
bool cardIsRawSd();

// One-word tier summary for STATUS / /api/state: "off" | "basic" | "sd".
const char* tierStr();
// The active level (0-3) for the booted mode, and the active theme slug.
uint8_t     level();
const char* theme();

// Authoritative "the speaker will make no sound right now" predicate. True when
// the level is 0 (owner set silent), the speaker capability is faulted, OR a
// voice capture has muted playback. The orchestrator's audible self-tests
// (beep / loopback / TTS) gate on this so a device set to silent never blares.
bool        isSilent();

// Lane E2-F1: the card format's handshake with this task, the card's other user. Every card use of this task (a
// clip played from the card, a rescan's reads, each step of the clip sync that touches the card: never a network
// wait) is one CardUse; a use starts only while the card is not stopped. The format calls stopCardUse() (no new use
// from here to the restart that follows every format past this point), then waits for cardWorkIdle(): the format's
// end unmounts the card, and a call of this task still inside the card then panicked the device (the bench, 14 Dec
// 18:23Z). The store's barrier is not the signal: it stays down for a format that writes nothing.
void        stopCardUse();
bool        cardUseStopped();
bool        cardWorkIdle();
bool        cardUseBegin();   // false: the card is stopped; do not touch it
void        cardUseEnd();
struct CardUse {
  CardUse() : ok(cardUseBegin()) {}
  ~CardUse() { if (ok) cardUseEnd(); }
  CardUse(const CardUse&) = delete;
  CardUse& operator=(const CardUse&) = delete;
  explicit operator bool() const { return ok; }
  const bool ok;
};

}  // namespace sfx
