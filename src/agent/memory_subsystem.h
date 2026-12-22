#pragma once
#include <functional>
#include <Arduino.h>
#include <FS.h>

#include <string>

#include "nimbus/orch/episodic.h"
#include "nimbus/orch/mem_config.h"
#include "nimbus/orch/retention.h"   // RetentionStatus (pruneRetention's outcome)
#include "nimbus/orch/memory_tools.h"
#include "nimbus/orch/scratchpad.h"
#include "nimbus/orch/memory_tools.h"   // RecallOut
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/vector_archive.h"
#include "nimbus/sd_recovery.h"         // SdNotice: which card notice goes out
#include "nimbus/orch/vector_memory.h"
#include "memory_restore.h"   // CUM-406: restore report types (portable, Arduino-free)
#include "nimbus/sys/loop_guard.h"   // kLoopLockWaitMs: LoopLock's longest try
#include "nimbus/sys/web_guard.h"    // kWebLockWaitMs: WebLock's longest try

// memory_subsystem - the device integration hub for the orchestrator "World"
// memory (Part B). It owns the portable engines (VectorMemory + Scratchpad +
// MemConfig + episodic store), binds the real provider embedder
// (agent::embeddings), persists to flash, and registers the memory.* MCP tools.
// Deliberately DECOUPLED from the turn loop: it is driven by the web dashboard
// and the LAN MCP endpoint (handleMcp), so it goes live without touching the
// (watchdog-sensitive) orchestrator turn path. The turn loop can later read
// context()/registry() to inject recall + expose tools - that wiring is additive.
//
// Persistence: vectors -> LittleFS /data/orchvec.bin (binary blob), scratchpad
// -> NVS. SD is the design's scale target for the vectors; LittleFS works with no
// SD and holds the thousands of small int8 vectors a desk device accumulates.
namespace agent {
struct ItemBytes;   // item_bytes.h
namespace memory {

// Choose the filesystem for the vector/episodic blobs (and, via dataFs(), voice
// clips). Call BEFORE begin() with the SD card's FS when a card is mounted (16 GB+
// vs LittleFS's few MB); defaults to LittleFS so a card-less device still works.
void      setDataFs(fs::FS& fs);
fs::FS&   dataFs();   // the active store (SD when mounted, else LittleFS)
// DANGER: recursively delete the durable store root (/mem on SD, else /data) -
// every vector blob, episodic day-stream, file, and media blob. A reboot must
// follow so the in-RAM engines reload empty. Web Danger-zone action only.
bool      eraseDurableStore();
// E2-Z17 (B2): would eraseDurableStore() refuse now (the card that holds the store went away, or the latch held it
// from boot)? The web route asks first, so it answers the refusal instead of saying the device restarts.
bool      eraseWouldRefuse();
// Factory-reset sweep: eraseDurableStore() PLUS every private sidecar (the
// authoritative path list lives in this function's body - LittleFS /data,
// loose audio, /log on both tiers, SD /music + settings mirror). Works in BOTH
// modes: it adopts the live SD routing even when begin() never ran (Notifier).
// Returns false whenever private data could survive: the erase would target
// the wrong tier while a card with memories is unreachable (see
// factoryEraseWouldRefuse), the store erase was refused, or any delete of
// existing data failed. The caller must then ABORT the reset instead of
// rebooting into a device that reads clean while the data survives.
bool      eraseAllPrivateData();
// True when a factory erase would refuse right now: no card mounted this boot
// but evidence a card holds memories (CUM-405), or the store's card was
// demoted/pulled since boot. The web handler pre-checks this so the browser
// never paints "everything erased" over a refusal.
bool      factoryEraseWouldRefuse();
// The last word before the post-erase restart: re-sweeps every sidecar tree a
// writer could have repopulated past the quiesce timeout (trace dossiers,
// usage, loops, TTS/staging audio, the safety log's /log). Best-effort mop -
// the NVS erase has already happened, so a failure is logged, never refused.
bool      finalSweepPass();
// The FULL reset's internal-file-area step (order: nimbus/orch/reset_plan.h): erase
// EVERY block of the LittleFS partition and lay down an empty file system.
// Deleting files only unlinks them; their old blocks stay readable in a raw read
// of the flash until reused, and LittleFS's format rewrites only the superblock.
// Unmounts LittleFS first (under the engine lock), and nothing remounts it, so no
// writer reaches the partition afterwards: call it only on the way to a restart.
// Feeds the caller's watchdog between 64 KB erases. False when an erase failed:
// the reset then stops before the settings are touched. A format failure is
// logged only (the blocks are already erased; the next boot formats them).
bool      scrubInternalFs();

// Load config + persisted state, bind the embedder, register tools. Safe to call
// once from setup() in either mode (Notifier can still browse an existing store).
void begin();

// Concurrency guard for the shared engines (VectorMemory / Scratchpad / episodic).
// They are touched by TWO tasks - the AsyncTCP web/MCP handler task and the Telegram
// turn/poll task - so unguarded access races (iterator invalidation / heap corruption).
// lock()/unlock() wrap a RECURSIVE FreeRTOS mutex (re-entrant, so nested calls like
// handleMcp -> persistVectors can't self-deadlock). Hold it only around in-RAM engine
// ops, NEVER across a blocking network embed. Prefer the RAII `Lock` guard.
void lock();
void unlock();
// Run fn with the card lock this task holds given up (the tool call's whole-call lock), for a
// tool that takes the lock per bounded card operation itself: RB-REC4's file scans hold it per
// 4 KB read, never across a scan. On the web task, or with no lock held, fn runs as is.
void withCardReleased(const std::function<void()>& fn);
// Create the card lock. Called first thing in setup() (after the OTA boot guard) so
// the lock exists for the first log line and in Notifier mode; begin() calls it too.
void lockInit();
// True once begin() has resolved the storage tier; haveSd() is meaningless before.
bool storageResolved();
struct Lock {
  Lock() { lock(); }
  ~Lock() { unlock(); }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;
};

// The loop's way into the card lock (nimbus/sys/loop_guard.h). A turn holds the lock
// across a whole tool dispatch, which can include a long card scan, so a task the
// watchdog watches (the main loop, and the web task) must never wait for it: on such a
// task LoopLock tries for at most kLoopLockWaitMs and reports busy; on any other task,
// or when the caller already holds the lock, it acquires like Lock. Every nested Lock under a held
// LoopLock re-enters the recursive mutex at once. Use it as
//   LoopLock g; if (!g) return;   // busy: skip, a later pass retries
// (LoopLock g(0) for work the loop retries every pass: it never waits at all).
// test_loop_guard checks that every storage call the loop makes opens with one.
class LoopLock {
 public:
  explicit LoopLock(uint32_t maxWaitMs = nimbus::sys::kLoopLockWaitMs);
  ~LoopLock();
  explicit operator bool() const { return held_; }
  LoopLock(const LoopLock&) = delete;
  LoopLock& operator=(const LoopLock&) = delete;

 private:
  bool held_ = false;
};

// The web server's way into the card lock (nimbus/sys/web_guard.h). Web handlers run
// on the AsyncTCP task, which the task watchdog watches, and a turn can hold the card
// lock for a whole tool call, so a web path never waits for it unbounded: WebLock tries
// for at most kWebLockWaitMs and reports busy, and the route answers degraded or 503
// with Retry-After. Every nested Lock under a held WebLock re-enters the recursive
// mutex at once, so it is taken once at the top of the handler (or filler):
//   WebLock g; if (!g) return sendBusy(r);
// test_web_guard checks that every web path that reaches the card lock opens with one.
class WebLock {
 public:
  explicit WebLock(uint32_t maxWaitMs = nimbus::sys::kWebLockWaitMs);
  ~WebLock();
  explicit operator bool() const { return held_; }
  WebLock(const WebLock&) = delete;
  WebLock& operator=(const WebLock&) = delete;

 private:
  bool held_ = false;
};

// Web guard counters (test console WEBGUARD?, the HIL web-stall leg).
struct WebGuardStats {
  uint32_t webBlockingTakes = 0;     // blocking lock() calls on the web task (a bug)
  uintptr_t lastWebBlockingCaller = 0;
  uint32_t webBusy = 0;              // WebLock found the lock busy (a degraded or 503 answer)
  uint32_t netUnderLock = 0;         // network requests started while holding the card lock (a bug)
  uintptr_t lastNetCaller = 0;
  uint32_t netLockReleases = 0;      // embeddings that released the card lock for their request
  bool webTaskKnown = false;         // the AsyncTCP task is recorded
  bool webTaskWatched = false;       // ... and subscribed to the task watchdog
};
WebGuardStats webGuardStats();

// Called at the start of every TLS work-slot request (agent::arbiter::acquireWork): a
// network request by a task that holds the card lock is counted and named once per
// boot (the caller's return address, for addr2line). The request still runs.
void noteNetworkStart(uintptr_t caller);

// True when the calling task holds the card lock (any depth). Lane RB-TS1: the Telegram
// task sends a turn's reply at once only when it does not (no network under the lock).
bool cardLockHeldHere();

// Loop guard counters (test console LOOPGUARD?, the HIL stall leg).
struct LoopGuardStats {
  uint32_t watchedBlockingTakes = 0;   // blocking lock() calls on a watched task (a bug)
  uintptr_t lastBlockingCaller = 0;    // return address of the last one (addr2line)
  uint32_t loopBusySkips = 0;          // LoopLock found the lock busy and skipped
  uint32_t parkedEvents = 0;           // timeline events parked while the lock was busy
  uint32_t droppedEvents = 0;          // parked events lost because the park was full
  uint32_t longHolds = 0;              // tool dispatches that held the lock >= kLongHoldMs
  uint32_t longestHoldMs = 0;
  char longestHoldTool[32] = {};
};
LoopGuardStats loopGuardStats();
#ifdef NIMBUS_TEST
// TOOLSTALL: the next tool dispatch holds the card lock for `ms` before it runs (the
// HIL stall leg's stand-in for a slow tool). 0 disarms.
void testArmToolStall(uint32_t ms);
#endif

// Non-blocking variant of lock() for latency-sensitive callers (CUM-401 ruling): try
// to take the recursive card lock, waiting at most timeoutMs. Returns true if acquired
// (the caller MUST pair it with unlock()); false if the lock was busy that long (the
// caller then SKIPS the guarded card work instead of stalling). This keeps SD access
// single-threaded through the ONE shared lock while letting the durable error-log
// writer degrade to best-effort under card contention rather than block the loop/
// AsyncTCP task and risk a watchdog reset.
bool tryLock(uint32_t timeoutMs);

// Storage-tier status (docs/orchestrator-storage.md). haveSd(): bulk blobs are on
// the SD card (/mem); false = degraded on internal flash (/data), vectors capped.
// flashFull(): a degraded vector persist hit the LittleFS free floor and paused
// (surfaced in STATUS / the dashboard banner). Both resolve after begin().
bool haveSd();
// True while a durable-store erase / factory sweep is running (the g_erasing
// barrier). Writers of private sidecar files (orch_persist) consult it so a
// racing persist cannot recreate a just-swept file (release gate 2026-10-04).
bool erasing();
// Lane E2-F1: a full-card format is about to run its first try (the caller holds the card lock): the same barrier goes
// up for the rest of this boot, so no store writer writes to the card being formatted. A restart follows every
// format; for one that wrote nothing it comes down first (lowerFormatBarrier).
void raiseFormatBarrier();
// A format that wrote nothing (it never reached its first try): the barrier down again, so the restart that follows
// stores the held turns as on any restart. Only the format calls it, under the card lock it holds, and only when the
// barrier was down before its first try (the same flag is the store erase's: eraseDurableStore raises it too, and a
// failed erase leaves it up on purpose; nimbus::sys::cardFormatLowersBarrier).
void lowerFormatBarrier();
bool flashFull();
// sdMissingWithData() (CUM-405): no SD card mounted this boot, yet evidence says a
// card holds the owner's memories (a card was present the previous boot, or a
// non-empty /mem/vectors.bin is still readable off the card). Drives the loud
// "SD not detected, memories are on the card" Memory-panel banner so a flaky /
// undetected card never reads as a silent empty store. Resolved once in begin().
bool sdMissingWithData();
// Lane E2-CARD1 (CUM-1037): a boot ran on internal flash while a card that holds the memories was not reached (written
// by begin() on such a boot, kept across later boots without the card); cleared by the carry to the card once it left
// nothing on flash (orchestrator_plain.cpp carryFlashOnce). Read by the import's wait (storage_tier.h importWaitsForCard).
bool cardHoldRecorded();
void clearCardHold();

// SD graceful degradation (the HIL test spec). A card present at boot can
// vanish mid-run; the subsystem degrades to no-card behaviour WITHOUT a reboot and
// recovers when the card answers again - no data loss (episodic appends are held in
// the RAM ring and written once the card answers; vectors re-cap). sdLost(): the card was mounted at begin() but
// is currently unusable (demoted). tickSdHealth(): call from the main loop - an
// adaptive liveness probe that drives promote (and idle demote); watch the sdLost()
// edge for the user-facing CTA. noteSdIoResult(): fed by real SD writes for
// responsive demote. demoteSd()/promoteSd(): explicit transitions (probe/button).
bool sdLost();
// E2-Z58: the card was the store when memory opened (the restart card step tries its lock only then).
bool cardAtBoot();
void tickSdHealth(uint32_t nowMs);
void noteSdIoResult(bool ok);
void demoteSd();
bool promoteSd();
bool forceSdProbe();   // test/console: one immediate probe+note (bypasses the cadence gate)

// SD outage recovery. What the card refused while it was lost (history rows, the
// vectors) is held and written once it answers; a card still lost once internal memory
// has recovered is remounted (at most once a minute). sdRecoveryDue() is cheap and
// lock-free (the Telegram task's idle wait polls it); sdRecoveryStep() runs one bounded
// step on that task between turns, never on the main loop. sdOutageNoticeDue(): the
// owner's one notice per outage is due now (main.cpp sends it, then sdOutageNoticeSent()).
// Internal memory can take a driver's setup allocations now (a card remount, a Wi-Fi AP
// start): a 4 KB DMA-capable block and 16 KB internal free. Below that a setup can fail
// half-way (a card left unmounted) or crash inside the driver (the Wi-Fi AP start).
bool roomForDriverSetup();
bool sdRecoveryDue();
void sdRecoveryStep();
bool sdOutageNoticeDue(uint32_t nowMs);
void sdOutageNoticeSent(uint32_t nowMs);
// Which notice: the outage line, the held-from-boot line (the card stopped answering before memory
// opened, so this boot runs without it: E2-Z10) or the recovery notice; nimbus::sdNoticeText gives the words.
nimbus::SdNotice sdOutageNoticeKind();   // which notice; its words: nimbus::sdNoticeText()

// Append one battery telemetry row to the SD discharge log (/mem/battery/d<N>.jsonl,
// day-partitioned). SD-gated (no-op with no card / while demoted). The caller logs
// DISCHARGING ticks only - bounds growth + captures the prediction-relevant data.
void appendBatteryHistory(uint32_t hours, uint16_t mv, uint8_t pct, const char* state);

// The registry with the memory.* tools (device.*/session.* are added elsewhere).
nimbus::orch::ToolRegistry& registry();

// Engine accessors (for the web dashboard's browse/edit endpoints).
nimbus::orch::VectorMemory&  vectors();
// The TTL-expired cold store (CUM-225). Populated + persisted only when an SD card
// is present; empty and unused on a card-less device. Exposed for the web dashboard.
nimbus::orch::VectorArchive& archive();
nimbus::orch::Scratchpad&    scratchpad();
nimbus::orch::MemConfig&     config();
nimbus::orch::EpisodicStore& episodic();
// R1/L19-5: replace the text of the newest photo (or file) row of `sessionId` whose
// stored copy is `ref` (the 16-hex blob hash): a photo's short record written after
// its row, or its description read again once a provider is open. Every later read
// of the row returns the new text (the history window, the episodic tool, the web).
// False when no such row is in the chat's recent rows.
bool replaceMediaRowText(const char* sessionId, const std::string& ref, const String& text);

// Associative recall for a live turn (Phase 2): embed `queryText` and return up to
// `k` recalled memories formatted as prompt bullets ("[NN%] content"), filtered by
// the configured relevance threshold. k<=0 uses the configured retrieval_count.
// Fail-OPEN: returns {} on empty query / no embed key / embed timeout / empty
// store, so a turn is never blocked by recall. Bounded by the embed timeout.
// `who` bounds what this turn may recall (v3.7.0). The prompt's
// [RELEVANT MEMORIES] block MUST obey the same boundary as memory.search -
// otherwise the tool refuses a fact while the prompt hands it over anyway.
std::vector<std::string> recall(const String& queryText, int k = 0,
                                const nimbus::orch::Principal& who = {});
// The same recall with its outcome: when embeddings cannot serve it (parked, no
// key, a failed call) the hits come from a keyword scan and `degraded` names why,
// so the turn's prompt says recall is keyword-only. The engine's recall seam.
nimbus::orch::RecallOut recallFor(const String& queryText, int k,
                                  const nimbus::orch::Principal& who);
// Lane RB-TS1: embed `text` now for the recall of the turn that will answer it (the
// Telegram task calls this while the settle hold waits on a single held text). It
// makes the embedding only when that turn's recall would (memory not faulted, vectors
// stored, a key, not parked, the embed path's memory floors) and keeps it in one slot;
// recallFor uses it, once, when its query is exactly `text` with the same embedder
// within 30 s, and embeds as before otherwise (nimbus/orch/recall_warm.h).
void warmRecall(const String& text);

// Persist current state. persistVectors() writes the whole blob (O(n), cheap for
// the device's scale); called automatically after a mutating MCP call.
// Returns false when nothing durable was written (flash floor or write error);
// the pending-embed drain then keeps its entry queued.
bool persistVectors();
void persistArchive();    // TTL-expired cold store -> SD /mem/archive.bin (dirty-gated, SD-only)
// Returns false when the save did not land (the notes then live in RAM only until
// restart); the failure is in the persist ledger (a route's SaveScope answers 507)
// and the scratchpad's prompt header and the tool result say so.
bool persistScratchpad();
bool persistMemConfig();  // retrieval knobs -> NVS (fixes silent reset-on-reboot); same verdict
void persistEpisodic();   // whole-blob to LittleFS /data/episodic.bin
void applyConfig();       // push MemConfig -> engines (VDB capacity cap); call after a config change

// Episodic auto-capture (Q2): the orchestrator calls these each turn so past
// messages/sessions become queryable (memory.episodic / GET /api/mem/episodic) and
// survive reboot. captureMessage persists after each append. Safe no-ops if the
// subsystem isn't begun. kind defaults to a plain chat Message.
void captureSession(const char* sessionId, const char* provider, const String& title);
// tags: optional freeform labels on the row (the EpisodicMessage.tags field, which
// already round-trips both persistence formats). Convention: "from:<sender name>"
// on user rows - the unified chat view renders it as the sender label.
// Returns the captured row's id ("m%08x"), or "" when nothing was captured -
// the per-chat conversation window uses it to exclude the in-flight user row
// (captured BEFORE compose, deliberately durable-first). All prior callers
// ignore the return value (additive change).
String captureMessage(const char* sessionId, const char* role, nimbus::orch::MsgKind kind,
                      const String& text, const String& blobPath = "", const String& tags = "");

// Glass Box: reserve a row id WITHOUT writing a row ("m%08x", same counter as
// captureMessage). Used to mint a boot-stable turn id for turns that have no
// user row to key on (scheduled loops, synthesis/dream). Safe against the boot
// recovery path - any row written later in the turn takes a HIGHER id, so
// nextIdHint() still resumes past all persisted history.
String mintRowId();

// Device-event timeline row (Glass Box A3): a kind=Log row in the reserved
// "system" session, tagged "ev:<ev>" - boots, mode switches, OTA lifecycle, SD
// demote/promote, dream outcomes. Queryable by the model via memory.episodic
// (session "system", since_hours/before_hours) and rendered by the web timeline.
// ev: short slug ("boot","mode","ota","sd","dream","error").
void captureEvent(const char* ev, const String& text);
// A chat row the main loop writes itself (the degraded boot's owner notice, main.cpp):
// it opens with a LoopLock, so a busy card lock returns false at once and a later pass
// retries (the loop never waits for the card), and so does an unset clock (a row needs
// the real time). True once the row was attempted.
bool captureLoopMessage(const char* sessionId, const char* role, const String& text, const String& tags);
// Flush events held while the clock was unsynced (pre-SNTP boot rows). Cheap
// no-op when none pending; called from the main loop tick + on later captures.
void flushPendingEvents();

// Glass-box trace gate (A4): true when trace rows may write (SD append-log live
// + owner `otrace` knob ON). The hook wiring checks this per fire.
bool traceActive();

// ---- Glass Box P3: per-turn "dossier" files (/mem/trace/<turnId>.txt) --------
// The full turn anatomy (system prompt + per-turn input + raw model output +
// tool-loop transcript). Too big for a JSONL row, so it lives as a file keyed by
// the turn id and referenced from the ev:turnend row's blobPath.
// writeTraceFile keeps a bounded RING (oldest evicted) so trace can never grow
// without limit; both are no-ops unless traceActive(). Called on tg_poll only.
bool  writeTraceFile(const String& turnId, const char* buf, size_t len);
// Read one dossier into a PSRAM buffer (caller frees). Returns nullptr if absent.
char* readTraceFilePs(const String& turnId, size_t& outLen);
// Ring bounds - a dossier is capped by the caller; these bound the directory.
static const int    kTraceFilesMax = 16;
static const size_t kTraceBytesMax = 768 * 1024;

// Glass Box P4: park the FULL text of a clipped trace row in the existing
// content-addressed blob store (/mem/blobs), returning the path for the row's
// blobPath. Dedup + the 6 h retention sweep come free with that store. Returns
// "" with no SD (the row keeps its clip - degraded, never broken). *writeFailed
// (may be null), false in every early-return case, is true only when the SD
// was there and the write failed (L19-24: the row then carries the lost-sidecar
// mark and the blobWriteFails counter grows).
String persistTraceBlob(const String& text, bool* writeFailed = nullptr);

// Trace/media sidecar writes that failed since boot (RAM counter, /api/state,
// L19-24). A failure leaves the row with its clipped text only; this is what
// tells the trace view and the owner the full texts are missing.
uint32_t blobWriteFails();

// True once SNTP has produced a real epoch (~2020+). Pre-sync, decay/prune/
// boost-on-use are guarded off (Release C3) - boot-relative hours vs stored
// real epochs would mis-age every entry.
bool clockSynced();

// Capture a media message with a DURABLE content-addressed sidecar under
// /mem/blobs (docs/orchestrator-storage.md §4): store `bytes` (voice note, TTS
// reply, artifact), then record an episodic row referencing it by blobPath. `ext`
// is the file extension without a dot ("ogg","mp3","wav"). SD-gated: a no-op with
// no card (media stays ephemeral in degraded mode), so the card-less path is intact.
void captureMedia(const char* sessionId, const char* role, nimbus::orch::MsgKind kind,
                  const String& text, const uint8_t* bytes, size_t len, const char* ext);

// Like captureMedia but takes an item (item_bytes.h): a block in memory, or a file on
// LittleFS STREAMED into the content-addressed sidecar in a small buffer - never loading the
// whole file into RAM (large media like the ~480 KB mic recording). Content-address dedup: an
// identical blob isn't re-copied. Returns true only when the row itself reached the
// card too (the blob alone is not enough: a refused or queued row write is held in RAM
// and lost by a restart, so storeFullFact must not say the item stays in history; the
// Telegram caller also skips the photo's vision record and history ref then). SD-gated
// no-op (returns false with no card). The caller keeps owning/deleting the item.
// `sentEpoch` (an inbound Telegram item's send time, 0 when none) stamps the row with
// that time instead of the arrival hour and tags it "sent:<epoch>". `refOut`
// (optional) receives the blob ref (the 16-hex content hash) the row carries: the
// turn's owner row names its media by it (histV2 att: tag), so each photo or voice
// note is stored once and joined to its turn.
bool captureMediaFile(const char* sessionId, const char* role, nimbus::orch::MsgKind kind,
                      const String& text, const ItemBytes& item, const char* ext, int64_t sentEpoch = 0,
                      std::string* refOut = nullptr);

// Retention maintenance (§4): on the SD append-log, prune day-streams older than
// `retentionDays` and, once the episodic index covers the whole card,
// reference-count-scan away unreferenced blob sidecars. Never runs while a turn is
// in flight, and never waits on a busy card lock: it then returns DeferredTurn /
// DeferredBusy having touched nothing, and the caller retries on its next loop
// pass (main.cpp drives it through a RetentionSchedule).
// Nothing under the Telegram archive root is ever removed. On a pass that ran,
// `report` (when given) receives what it removed (the test console prints it).
nimbus::orch::RetentionStatus pruneRetention(int retentionDays = 30,
                                             nimbus::orch::EpiPruneReport* report = nullptr);

// Index backfill (§3a): after a boot scan that stopped at its budget, index one
// more bounded slice of the history still on the card. Called from the main loop
// every pass; it paces itself (one slice per 250 ms) and runs only while no turn
// is in flight and the TLS work slot is free. Logs once when the index completes.
void episodicBackfillTick(uint32_t nowMs);

// True when the episodic index covers every row on the card (or there is no SD
// append-log). Lock-free, for /api/state.
bool episodicIndexComplete();

// Ask for a retention pass now, out of schedule (test builds, POST
// /api/test/epiprune). The main loop runs it through the same schedule and turn
// gate as the 6-hourly pass, so during a turn it is deferred and logged once,
// then runs when the turn ends. consumeRetentionRequest() is the loop's side:
// true once per request.
void requestRetentionPass();
bool consumeRetentionRequest();

// ---- CUM-406: memory restore write path -------------------------------------
// Parse ONE backup artifact's JSON body (the shapes backup_device.py writes; a
// {"kind":"vectors|episodic|scratchpad","dryRun":bool,...} envelope), apply it to
// the live engines under the shared Lock, persist, and return the JSON reply string.
// dryRun validates + counts without writing. Idempotent: vectors REPLACE-BY-ID (safe
// to re-run/page), episodic APPENDS (id-deduped within the call; restore_device.py
// guards a non-empty store), scratchpad REPLACES. Secrets are never touched. Driven
// by POST /api/mem/import (web_memory) + tools/restore_device.py. The portable
// parse/apply core (memory_restore.h) is what the native round-trip test exercises.
// The body is parsed straight from the caller's (PSRAM) buffer - no internal-heap copy.
// A malformed/truncated shape (or a "count" mismatch) is rejected with NO write; a
// null/absent scratchpad is rejected rather than applied (which would wipe it). The
// reply reconciles honestly (vectors: stored/evicted; episodic: stored/truncated).
std::string restoreImport(const char* body, size_t len);

// Handle one MCP JSON-RPC request (the LAN endpoint + the web bridge both call
// this); auto-persists after a mutating tools/call. Returns the response string.
std::string handleMcp(const std::string& jsonRpcRequest,
                      const nimbus::orch::Principal& who);

// Dashboard stats.
struct Stats {
  int  vectorCount = 0;
  int  scratchItems = 0;
  int  episodicMsgs = 0;
  bool embedAvailable = false;   // configured provider has a key
  bool embedLocked = false;      // a vector has been embedded (config is frozen)
  bool sdPresent = false;        // bulk store on SD (/mem) vs degraded flash (/data)
  bool sdMissingWithData = false;// CUM-405: no card mounted, but a card likely holds memories
  bool flashFull = false;        // degraded vector persist paused (LittleFS floor)
  int  maxVectors = 0;           // effective capacity cap (tier-aware)
  int  archivedCount = 0;        // TTL-expired memories held in the SD cold store (0 with no SD)
  // v4.0.0 deep history: did the boot scan stop at its budget (older rows are on
  // the card but not indexed), and the oldest day it DID index. Surfaced so
  // "where did my old history go" has an answer instead of looking like loss.
  bool epiHydrateTruncated = false;
  int  epiIndexFloorDay = 0;
  // Index backfill: rows the boot scan indexed, rows the backfill added since,
  // and whether the index now covers the whole card (false while it is still
  // being indexed, or when the backfill stopped at its cap or on read errors).
  int  epiBootIndexed = 0;
  int  epiBackfillRows = 0;
  bool epiIndexComplete = true;
  // Memory writes waiting for an embedding (an outage), and why embeddings are
  // parked right now ("" = not parked).
  int    pending = 0;
  String embedParked;
};

// ---- memory writes that survive an embedding outage (lane P) ----------------
// The pending-embed queue: facts written while the embedder was failing, kept on
// the card (else LittleFS) and stored once embeddings work again.
bool persistPending();        // durable write of the queue; false = not durable
int  pendingCount();
// Lane CTX: keep `content` as a memory of namespace `ns` with no embedding call now: it
// joins this queue (stored when the drain next embeds; keyword recall finds it
// meanwhile). For a device-side move that must not run a TLS embed (the boot move of
// a standing rule that was a dated fact). `createdHours` dates the memory (0 = now).
// "" = queued (or already queued), else why not.
std::string queueFact(const std::string& content, const std::string& ns, float importance,
                      const char* ttl, uint32_t createdHours = 0);
// Drain notes for this namespace's next turn ("... -> now stored"), taken once.
std::string pendingNotes(const std::string& ns);
String embedParkedWhy();      // "" when embeddings are not parked
// Lane DEGRADE: the embedding outage as the degraded line reads it. For the main loop: it
// opens with a LoopLock(0) and never waits, so false means the card lock is busy and the
// caller keeps its last answer.
struct EmbedHealth {
  bool parked = false;   // embeddings are parked
  int  pending = 0;      // memory writes waiting for an embedding
  nimbus::orch::EmbedFail kind = nimbus::orch::EmbedFail::None;   // what parked them (None = not parked)
  std::string detail;    // classifyEmbedFail's secret-safe detail ("1024/768", a provider slug)
};
bool embedHealth(EmbedHealth& out);
void noteEmbedConfigChanged();// an embed config or key save: the park ends
// A provider key was saved or cleared: re-decide which keyed provider embeds
// (nimbus/orch/embed_pick.h), now if the card lock frees within 200 ms, else at the
// next memory read or drain. Safe on any task, before begin() too.
void noteProviderKeysChanged();
// The Telegram task's staged-work slot: a cheap RAM-only "due" predicate and one
// drain step. Never inside a turn.
bool embedDrainDue();
void drainPendingStep();
// Dream phase 1: up to maxEntries steps within budgetMs; returns how many stored.
int  drainPendingBurst(int maxEntries, uint32_t budgetMs);
#ifdef NIMBUS_TEST
String setEmbedFault(bool on);   // FAULT embed_fail on|off (test build only)
String setScratchFault(bool on); // FAULT scratch_fail on|off (test build only)
#endif
Stats stats();

// Wall-clock hours source for TTL stamping (NTP time if synced, else boot-
// relative). Exposed so the web layer stamps episodic rows consistently.
uint32_t nowHours();

#ifdef NIMBUS_TEST
// HIL max-memory seams (plan §1f): bulk-fill stores with synthetic tagged rows so
// cap boundaries are reachable in seconds with zero LLM spend. CHUNKED - each call
// does at most 200 rows (console/watchdog-safe); the harness loops the command.
// Episodic rows: session "hiltest-epi", kind=message, text "MARKER-<i> <pad>".
// Vector rows: deterministic pseudo-random int8 embeddings, importance ramps so
// cap-eviction order is assertable. Returns rows added this call.
int testFillEpisodic(int n, int bytesPerRow, const char* exactText = nullptr);
int testFillVectors(int n, const char* ns = "", float importance = 0.0f);
// Bench seam: `n` (<=200) rows dated epoch-day `dayNum`, ~bytesPerRow each, every
// `blobEvery`-th one referencing a fresh /mem/blobs sidecar (0 = none). SD only.
int testSeedEpisodicDay(uint32_t dayNum, int n, int bytesPerRow, int blobEvery);
#endif

}  // namespace memory
}  // namespace agent
