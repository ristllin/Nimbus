// Hand-rolled Telegram Bot API client for Nimbus. Ported from Nuage-Solide
// src/telegram_client.cpp (Head Orchestrator v2). Single FreeRTOS task (tg_poll,
// core 0, 16 KB stack) interleaves long-poll GET and outbound POST sendMessage so
// only one TLS session is open at any moment. No UniversalTelegramBot; inbound is
// hand-scanned (no ArduinoJson) so the mbedTLS handshake keeps its stack.
//
// Dropped from the Nuage original (Nimbus doesn't have these modules): the
// heaptrace tracer, provider_verify gate, and the netheal self-heal ladder. What
// remains is the full poll/send/voice machinery + a simple consecutive-fail
// backoff. The RST-close (net_util tlsClose) and the persistent poll socket are
// kept - they survive the S3/PSRAM relaxation (plan §3.7).
//
// LIVE-GATED: needs a bot token + allowlist + STA WiFi. VOICE is BENCH-BROKEN +
// key-gated - the STT sink (setSttSink) is unset here so voice notes are answered
// "please send text"; the download/getFile machinery is ported compile-clean.
#include "telegram.h"
#include "../sys/config_nvs.h"   // sys::deviceName - self-identifying 409 alert
#include "../sys/net_util.h"
#include "agent_config.h"
#include "store.h"
#include "../sys/agent_log.h"
#include "../sys/heap_watch.h"   // activity tag: Telegram downloads
#include "../sys/ota_update.h"   // readStoredPrices (E2-SML3)
#include "../sys/psram_static.h" // pending-slot buffers live in PSRAM, not internal .bss
#include <esp_task_wdt.h>       // quiesce() feeds the main-task WDT while it waits
#include "memory_subsystem.h"   // captureMediaFile - durable voice-note sidecar
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // engine 1: histV2 (tools/engine/guard_files.txt)
#include "nimbus/harness/turn_inbox.h"   // histV2: what the sender sent, for the turn's history row
#else
#include "nimbus/harness/plain/forwarded.h"   // E2-SML2 W1: a forward's words are data
#include "nimbus/net/tg_inbox.h"     // RB-TG1: documents and long pastes to inbox/
#include "nimbus/orch/chat_attach.h"  // E2-IN1: the files of a web message
#include "nimbus/orch/seen_index.h"  // RB-TG1: the updates engine 2 already took
#include "nimbus/orch/tx/budget.h"   // RB-TG1: tx::kInlineMessageCap, the paste cap
#include "nimbus/orch/tx/rules.h"    // photoNotShown (lane E2-ALB1)
#endif
#include "adapters/image_vision.h"   // R1: a photo goes to the head as an image (a transcription as the fallback)
#include "files_subsystem.h"        // per-sender storage limit, checked pre-download
#include "tg_archive.h"             // lane R: every update and every send is archived on SD
#include "orchestrator.h"           // roleOfChat / tenantQuotaOf - who is sending
#include "device_notice.h"          // E2-NTC1: the one route
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "asks_device.h"            // a tap on a card's button (E2-ASK2)
#endif
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "ability_device.h"         // whether listening is on (E2-ABL1)
#include "loops_subsystem.h"        // webMutationsWaiting - a staged routine change ends the idle wait (E2-FIX5)
#include "page_work.h"              // pageWorkWaiting - so does whatever else a page staged (E2-LAT2)
#endif
#include "nimbus/mem_cap.h"         // utf8CapLen - never sever a character

#include "nimbus/telegram_offset.h"   // nimbus::core::TgOffsetCursor (host-tested)
#include "nimbus/tg_updates.h"        // nimbus::tg::parseUpdates (host-tested filtered parse)
#include "nimbus/orch/msg_batch.h"    // CUM-398 rapid-message batcher + drainPages (host-tested)
#include "nimbus/store/persist.h"       // telegramDisplayName
#include "nimbus/orch/loop_delivery.h"  // telegramOwnerOf: the owner rule from given lists (host-tested)
#include "nimbus/orch/media_label.h"  // the one inbound media label (host-tested)
#include "nimbus/orch/store_full.h"   // a full file store is said once (host-tested)
#include "nimbus/orch/blob_store.h"   // BlobHasher: the content hash of an inbound file
#include "nimbus/net/tg_receive.h"    // the receive cycle: settle, breakers, turns (host-tested)
#include "nimbus/net/tg_buttons.h"    // the buttons under a message that asks (host-tested)
#include "nimbus/net/tg_link.h"       // the kept session's questions: a file, typing (host-tested)
#include "nimbus/net/tg_owner.h"      // which chat the device's notices go to (host-tested)
#include "nimbus/net/owner_notice.h"  // a notice with no Telegram owner goes to the web chat (host-tested)
#include "nimbus/net/media_out.h"     // a file on its way out: the queue's item (E2-SAY1)
#include "nimbus/net/tg_media_memo.h" // blob-hash dedupe of the description step (host-tested)
#include <new>                        // placement new: the memo lives in PSRAM
#include "nimbus/sys/breadcrumb.h"    // crc32: the firmware build id of the guard record
#include "nimbus/net/telegram_auth.h" // nimbus::net::TelegramAuthFailDetector (host-tested)
#include "nimbus/net/tg_poll_sched.h" // CUM-462 idle waits yield to local turns (host-tested)
#include "nimbus/net/tg_backoff.h"    // getUpdates backoff + retry_after (host-tested)
#include "nimbus/voice_note.h"         // lane E2-IN1: what a voice note's sender reads when nobody could hear it (host-tested)
#include "nimbus/net/tg_reply_drain.h" // lane RB-TS1: the reply queue's send rules (host-tested)
#include "nimbus/net/tg_message_body.h" // what a message says to Telegram (host-tested)
#include "nimbus/orch/recall_warm.h"    // lane RB-TS1: the recall embedding made during the hold (host-tested)
#include "nimbus/orch/spend_ceiling.h"  // paidCallAllowed: no embedding ahead while paid calls are paused
#include "adapters/http_multipart.h"  // media send (sendDocument/Photo/Voice)
#include "nimbus/net/tg_receipt.h"     // Telegram's answer -> a delivery receipt (host-tested)

#include <algorithm>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Esp.h>
#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>   // g_sendMx: the reply queue's producers (lane RB-TS1)
#include <esp_heap_caps.h>   // MALLOC_CAP_SPIRAM - queue storage on PSRAM (docs/memory-model.md)
#include <esp_attr.h>        // RTC_NOINIT_ATTR - the storm breakers' record
#include <esp_app_desc.h>    // the running image's ELF hash: the guard record's build id
#include "../sys/poll_watch.h"   // lane TGSTALL: the poll task's liveness beats
#include <time.h>
#include "nimbus/orch/deliver_text.h"   // lane RB-Q1c: the one deliver function (sanitise, split, HTML)
#include "nimbus/orch/spend_guard.h"    // lane QW4: noteHttpDateHeader - a time base without NTP
#include "../sys/task_reaper.h"   // endThisTask: a worker ends without deleting itself (E2-M1)

#define TG_HOST "api.telegram.org"
static const int TG_PORT = 443;

namespace agent {
namespace telegram {

namespace {

struct PendingReply {
  char    chatId[32];
  char    text[4097];   // ONE Telegram message: 4096 chars max + NUL. Long turn
                        // replies / sub-agent results are split into parts of at most
                        // kTelegramPartBytes by send() BEFORE they reach this buffer.
  bool    answerEnd;    // the last part of the running turn's answer (send(turnAnswer), RB-TS1)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  bool    held;         // lane E2-FBK1: a part of an answer that waits for Telegram (sendPartImpl), in ReplyStage::held
  uint8_t unsure;       // of it: its posts with no answer so far
  bool    asIs;         // lane E2-ASK2: its characters as they are, never read as formatting (sendAsIs)
  nimbus::net::TgButtons buttons;   // ... and the buttons under it
#endif
};                      // (the front part's failed attempts: s_frontTries, lane RB-TS1)

struct InboundMsg {
  char chatId[32];
  char from[32];   // honest origin for the unified chat view (was hardcoded "web"
                   // in the drain - a voice/serial inject showed as web-sent)
  char text[4097]; // one full Telegram message (4096 + NUL) - lifts the old 1023
                   // cap on injected (web/serial/voice) messages. The queue slots
                   // live in PSRAM (xQueueCreateWithCaps), so this costs no internal
                   // heap - only the drain's stack local (tg_poll, 16 KB).
  uint32_t queuedAt;   // millis() at injectMessage: the drain logs how long the
                       // message waited for tg_poll (the CUM-462 bench seam)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-IN1: a message that is a turn of its own. Both are PSRAM copies the slot owns, freed when the turn is over.
  char* whole;         // the text of one longer than `text` (null: `text` holds it all)
  char* files;         // the files it brings, "project/name" lines (nimbus/orch/chat_attach.h; null: none)
#endif
};

// One inbound photo, document or voice note of the page being drained: what the
// receive cycle needs to fetch it after the poll socket closes, inside its turn (only
// one TLS session at a time). The caption is not here: it rides the batcher at full
// length. One slot per item, kBatchMaxMediaPerDrain per drain (an album of 10 fits),
// in a lazily allocated PSRAM array (never a static: 10 slots in internal .bss would
// cost the turn's heap), freed for the next page when the page ends.
struct MediaSlot {
  char     fileId[128];
  char     fileUniqueId[48];   // Telegram's stable id: the duplicate key and the files-store hand-off
  char     chatId[32];
  char     from[64];
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  char     fileName[256];      // whole: Telegram's own names end there (lane E2-IN1)
#else
  char     fileName[64];
#endif
  char     mime[48];
  uint32_t size;               // Telegram's size hint (0 = unknown)
  uint32_t width, height;      // the chosen photo rendition (0 when absent)
  int32_t  updateId;
  int64_t  date;               // Telegram's send time
  uint8_t  kind;               // nimbus::tg::Attachment::Kind (Photo, Document, Voice)
  bool     used;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  bool     forwarded;          // E2-SML2 W1: a forwarded voice note's transcript is someone else's words too
  char     forwardedFrom[64];
  int64_t  messageId;          // E2-IN1: a later reply to this photo names it by its ref (PhotoRefs)
#endif
  TurnMedia media;             // filled once processed: the turn's ordered segment list
  const char* why;             // a failed item's reason (a static string), else nullptr
};
static constexpr size_t kMediaSlots = nimbus::orch::kBatchMaxMediaPerDrain;
static MediaSlot* g_slots = nullptr;   // PSRAM, allocated on the first media item
static MediaSlot* ensureSlots() {
  if (!g_slots) {
    g_slots = (MediaSlot*)heap_caps_calloc(kMediaSlots, sizeof(MediaSlot), MALLOC_CAP_SPIRAM);
  }
  return g_slots;
}

// The device's best epoch: the clock when set, else the newest Telegram date seen
// plus the uptime since, else uptime (the hourly ceiling and the answer times need a
// time base before the clock syncs).
static int64_t  s_serverDate = 0;
static uint32_t s_serverDateMs = 0;
static constexpr time_t kClockSet = 1577836800;   // 2020-01-01

static void noteServerDate(int64_t date) {
  if (date <= s_serverDate) return;
  s_serverDate = date;
  s_serverDateMs = millis();
}

static uint32_t deviceEpoch() {
  const time_t t = time(nullptr);
  if (t >= kClockSet) return (uint32_t)t;
  if (s_serverDate > 0) return (uint32_t)(s_serverDate + (millis() - s_serverDateMs) / 1000);
  return 1 + millis() / 1000;
}


#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SAY1: the files and photos that wait, oldest first: a short queue in PSRAM, as the replies have. A turn uploads its
// own inside the call (queueMedia); what another task hands over waits here for the turn task (drainMedia).
static constexpr int MEDIA_QUEUE_DEPTH = 8;
static QueueHandle_t g_mediaQ = nullptr;
static nimbus::net::MediaItem& s_mediaOut = ::nimbus::psramStatic<nimbus::net::MediaItem>();   // the one being sent
#else
// A media file to SEND (device -> owner), drained on the poll task after the poll
// socket closes so only one TLS session is ever resident. One slot: the next
// send overwrites a still-pending one (media sends are rare + owner-facing).
struct PendingMedia {
  char chatId[32];
  char kind[12];     // "document" | "photo" | "voice"
  char path[96];     // source file (LittleFS, or SD /mem/... when sd=true - E1)
  char caption[256];
  bool sd;           // stream from memory::dataFs() (SD) instead of LittleFS
  bool set;
};
static PendingMedia& g_media = ::nimbus::psramStatic<PendingMedia>();   // PSRAM; g_mediaMux stays internal
// sendMedia() may be called from another task/core (console TTSTG/TGSEND on the
// main loop) while the poll task drains g_media - publish/consume the slot under a
// spinlock so the drain never sees a half-written struct (torn 'set').
static portMUX_TYPE g_mediaMux = portMUX_INITIALIZER_UNLOCKED;
#endif

// A single orchestrator turn runs to completion on THIS poll task before the reply
// queue is drained (drain is at the bottom of the loop, after g_cb/g_tick return), so
// every message the turn emits synchronously must fit: reply + ask (applyTurn), an
// optional failover notice (runTurn), plus pollJobs' dispatch note + finished-job
// results in the same iteration. Depth 2 dropped the 3rd+ (send() blocked 100ms then
// returned false, and deliver() ignores that) - size it to hold a full turn's burst.
// A single long reply now ALSO fans out into up to kTelegramMaxParts entries (see send()),
// so the depth must hold that plus the turn burst; sized to 16.
static constexpr int  REPLY_QUEUE_DEPTH    = 16;
// Was 2 with a zero-timeout send: a third rapid message while a turn ran was
// SILENTLY DISCARDED (no error, no reply). Turns are synchronous on this task
// and a media turn is slower than a text turn, so the window is real - and the
// multi-principal tests inject many chats at once. 8 slots x ~4.2 KB lives in
// PSRAM (xQueueCreateWithCaps), so the cost is PSRAM, not internal SRAM.
static constexpr int  INBOUND_QUEUE_DEPTH   = 8;
static constexpr int  MAX_LINE             = 512;
static constexpr int  MAX_RESP             = 4096;
// Long-reply splitting (Telegram caps one message at 4096 chars): send() queues the parts the
// deliver function cuts (nimbus::orch::telegramParts: at most kTelegramPartBytes each, the text
// byte for byte, at most kTelegramMaxParts per reply so a runaway output can't flood the
// queue - the overflow is flagged in-message, never silently cut).
static constexpr uint32_t CONNECT_TIMEOUT  = 10000;  // ms

String          g_token;
String          g_allowlist;
String          g_owners;      // OWNER chat ids (subset of allow). Empty => first allow entry is owner.
MessageCallback g_cb    = nullptr;
TickCallback    g_tick  = nullptr;
SttSink         g_stt   = nullptr;
TaskHandle_t    g_task  = nullptr;
bool            g_polledOk = false;
// Lane DEGRADE: the poll loop's heartbeat, read by the degraded line (telegram::health). It
// is stamped at the top of every cycle and around staged work, so a loop that stops
// cycling (the 4-6 Nov 2026 outage: no log line, /api/state green for 28 hours) is seen
// within minutes. Word-sized reads and writes: any task may read them.
volatile uint32_t s_loopMs = 0;
volatile bool     s_stagedRunning = false;   // staged work (an OTA check or install) is on this task
// Every non-200 getUpdates (and a 200 that does not parse) backs off, honoring
// Telegram's retry_after; no poll goes out before the deadline, even when a local
// turn ends the pause early (nimbus/net/tg_backoff.h). Poll-task-owned.
nimbus::net::TgPollBackoff g_backoff(TG_BACKOFF_STEP_MS, TG_BACKOFF_MAX_STEPS);
// The getUpdates offset: RAM is the truth while the device runs, seeded once from
// NVS when the poll loop starts; the stored copy only matters across a restart
// (nimbus/telegram_offset.h). Poll-task-owned; /api/state reads the published copy.
nimbus::core::TgOffsetCursor g_cursor;
volatile bool     g_pubOffsetSaved = true;
volatile uint32_t g_pubOffsetWrites = 0;
volatile uint32_t g_pubOffsetWriteFails = 0;
volatile uint32_t g_pubStaleDrops = 0;
volatile uint32_t g_pubBackoffEnd = 0;     // millis() when the backoff ends (in the
                                           // past when none: one word, never torn)
// The inbound storm breakers' record (nimbus/net/tg_dup_guard.h: duplicate breaker,
// hourly ceiling, poison guard) in RTC no-init memory: it survives a restart, a panic,
// a watchdog and a brownout, never a power cycle, and costs no settings write. Magic,
// build id and CRC reject garbage; the poll task boots it before the first poll.
RTC_NOINIT_ATTR nimbus::net::TgGuardStore s_guardRtc;
nimbus::net::TgGuard g_guard(s_guardRtc);
int g_resetReason = 0;   // this boot's esp_reset_reason (main.cpp, setResetReason)
volatile uint32_t g_pubDupDrops = 0;
volatile uint32_t g_pubCeilingDrops = 0;
volatile uint32_t g_pubPoisonAcks = 0;
volatile uint8_t  g_pubTries = 0;
volatile bool     g_pubHolding = false;
volatile bool     g_pubBooted = false;   // the record was read this boot (begin())
volatile bool     g_pubKept = false;     // ...and found intact (false: rebuilt)
// CUM-308: a token verified once (getMe) can be REVOKED later while the poll loop
// keeps running - Telegram then 401s every getUpdates while the cached verdict
// still reads "verified". This debounces consecutive poll auth failures (401/403,
// NOT a 409 conflict or a transient network error) into an honest "token rejected"
// verdict, cleared immediately by the next successful poll. Poll-task-owned; the
// verdict is published to g_authRejected for the web/health surface to read.
nimbus::net::TelegramAuthFailDetector g_authDetect;
volatile bool   g_authRejected = false;
volatile int    g_activeJobs = 0;
volatile bool   g_running = false;
QueueHandle_t   g_replyQ   = nullptr;
SemaphoreHandle_t g_sendMx = nullptr;   // the reply queue's producers (send(), lane RB-TS1)
// The receive cycle's turn is running on this task (TgIo::runTurn): its reply is sent at
// once (sendsInline, lane RB-TS1).
static bool s_turnWindow = false;
struct TurnSendWindow {
  const bool was = s_turnWindow;
  TurnSendWindow() { s_turnWindow = true; }
  ~TurnSendWindow() { s_turnWindow = was; }
  TurnSendWindow(const TurnSendWindow&) = delete;
  TurnSendWindow& operator=(const TurnSendWindow&) = delete;
};
QueueHandle_t   g_inboundQ = nullptr;
volatile bool   g_startConcluded = false;   // begin()'s task creation has returned this boot (startConcluded())

// Worst (smallest) free stack the tg_poll task has ever had, in bytes. Updated
// each poll cycle after a turn runs; surfaced in /api/state (mem.pollStackMin) so
// the deepest tool-loop chain's real headroom is visible over HTTP without serial.
volatile uint32_t g_pollStackMinFree = 0xFFFFFFFFu;

// Stack in BYTES. This task runs BOTH the mbedTLS handshake (deep: ECDHE / bignum /
// cert) AND the whole orchestrator turn on top of it. 16 KB was validated for the
// SINGLE-SHOT turn (12 KB overflowed the canary back then), but that predates the
// multi-round tool loop becoming the default path: the loop adds the head-loop
// controller + the per-round step closure + the accumulating message build ON TOP
// of the same handshake+parse chain, and 16 KB overflowed the canary during a
// tool-loop round - captured live on Board 1 2026-07-31 ("Stack canary watchpoint
// triggered (tg_poll)" at headloop round=0, heap healthy at 30 KB, so it is DEPTH
// not heap). This is the true cause of the recurring crash(panic) reboots since
// v3.5.0 (when the loop became the default). +8 KB over the old 16 KB gives real
// headroom over the deepest tool-loop chain; the actual peak is surfaced in
// /api/state (mem.pollStackMin) so the size is set from data, not guessed. The
// internal cost is paid out of internal heap (an early attempt funded it by
// halving the AsyncTCP stack, but that task ALSO runs mbedTLS inline - POST /mcp
// memory.write embeds - so halving just moved the overflow; async_tcp is now a
// measured 12288, see platformio.ini).
//
// Sized from MEASUREMENT, not a round number: a 4-round OpenAI tool-loop turn
// peaked at 16156 B used, and a FAN-OUT turn peaked at 17312 B (min free 3168 at
// an interim 20480 - that size overflowed in the field, do not go back). 24576
// clears the deepest observed peak by ~7.2 KB. The resting-heap cost is covered
// by the display-path reclaim from removing the old renderer, keeping free internal above
// the 30000 B tool-loop gate. If mem.pollStackMin ever trends
// under ~2 KB free, raise this AND reclaim bytes elsewhere (the 8 KB pverify
// task is the known candidate) rather than eating the turn budget.
static constexpr int POLL_STACK_BYTES = 24576;

// ---- helpers ----------------------------------------------------------------

// P8: public-mode mirror + a first-message approval ring, both updated live from
// the web task without a reboot. g_allowlist stays POLL-TASK-OWNED (read in
// allowed()); the web task never mutates it directly - it writes NVS + raises
// s_allowReload, and the poll task re-reads it (takeAccess): at its loop top, and on
// the new engine when a page has come and when a turn would start; the change also ends
// its idle waits. The
// pending ring IS shared (poll pushes, web snapshots/approves), so it takes the
// spinlock.
static volatile bool g_public = false;
static volatile bool s_allowReload = false;
// Live TOKEN swap (owner 2026-07-16: two devices were fighting one bot with 409
// Conflicts - separating them onto two bots must not need a reboot). Staged by the
// web task, drained on the poll task at its loop top: g_token, the offset and the
// poll socket are ALL poll-task-owned, so the swap happens where they live. Same
// single-producer/single-consumer char-buffer+flag handoff as provider_verify.
static char          s_newToken[80] = {};
static volatile bool s_tokenSwap = false;
static portMUX_TYPE  s_tgMux = portMUX_INITIALIZER_UNLOCKED;

// Oversized-safe getUpdates body: a lazily-allocated PSRAM arena replaces the old
// 4 KB static, so a full 4096-char message (or a batch) parses intact. If a batch
// ever exceeds the arena, we re-poll with limit=1 (Telegram re-serves) so a single
// update always fits - nothing is lost or truncated.
static constexpr int kPollBodyCap = 128 * 1024;
static char*         g_pollBody   = nullptr;
static bool          g_limitOne   = false;   // narrow the next poll after an oversized batch
static char* ensurePollBody() {
  if (!g_pollBody) g_pollBody = (char*)heap_caps_malloc(kPollBodyCap, MALLOC_CAP_SPIRAM);
  return g_pollBody;
}

// SRAM headroom (N7): the two staging buffers below used to sit in the scarce
// internal SRAM as .bss statics - the InboundMsg drain slot (~4.1 KB) and the
// three per-call API response scratches (~2.5 KB). tg_poll is the single consumer
// of both and its TLS work is fully serialized (one slot at a time), so a batch
// never needs two of either live at once. They move to the abundant PSRAM pool -
// the same place the poll body and the reply/inbound queues already live - off the
// internal heap that a live turn's TLS handshake is contending for. Lazy-allocated;
// a null (PSRAM exhausted, never seen on an 8 MB board) falls through to each
// caller's existing soft-failure path - the inbound drain leaves messages queued
// (lossless), and the already-best-effort media fetches just skip that pass.
static InboundMsg* g_inboundStage = nullptr;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The copies a queued message owns (InboundMsg::whole and files).
static char* psramText(const String& s) {
  char* p = (char*)heap_caps_malloc(s.length() + 1, MALLOC_CAP_SPIRAM);
  if (p) memcpy(p, s.c_str(), s.length() + 1);
  return p;
}
static void freeOwned(InboundMsg& im) {
  free(im.whole);
  free(im.files);
  im.whole = im.files = nullptr;
}
#endif
static InboundMsg* ensureInboundStage() {
  if (!g_inboundStage)
    g_inboundStage = (InboundMsg*)heap_caps_malloc(sizeof(InboundMsg), MALLOC_CAP_SPIRAM);
  return g_inboundStage;
}

// Lane STACK (8 Nov 2026): the reply drain's slot moves off tg_poll's stack too. A
// PendingReply is 4134 B; as a pollTask local it made pollTask's own frame 4944 B,
// under every turn this task runs (Lumi logged 936 B of 24576 left after a voice note
// that created a routine). Single consumer (tg_poll), like the inbound slot above;
// allocated in begin(). A null leaves replies queued for the next cycle.
// Lane E2-RPT2 (review W1): and with it the pause of the part at the front that did not reach Telegram: 5 s, then 10, up to a minute
// (each try can hold the poll task through two connects), or Telegram's retry_after. A good poll ends one that Telegram did not name.
struct ReplyStage {
  PendingReply part;
  nimbus::net::TgPollBackoff wait{5000, 12};
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  nimbus::net::TgHeldChats<REPLY_QUEUE_DEPTH> held{};   // lane E2-FBK1: of the answers' parts in the reply queue (poll task only)
#endif
};
static ReplyStage* g_replyStage = nullptr;
static ReplyStage* ensureReplyStage() {
  if (!g_replyStage)
    if (void* at = heap_caps_calloc(1, sizeof(ReplyStage), MALLOC_CAP_SPIRAM)) g_replyStage = new (at) ReplyStage;
  return g_replyStage;
}

// A queue item built in PSRAM, not on the caller's stack. send() runs deep inside a
// turn (a tool's notice, a gate warning, the reply itself) and injectMessage() on the
// web task's 12 KB stack; each used to put a ~4.1 KB item on the stack for the copy
// the queue takes. Zeroed like the `T x{}` it replaces; null when PSRAM is exhausted.
template <typename T>
struct PsramItem {
  T* const p = static_cast<T*>(heap_caps_calloc(1, sizeof(T), MALLOC_CAP_SPIRAM));
  PsramItem() = default;
  PsramItem(const PsramItem&) = delete;
  PsramItem& operator=(const PsramItem&) = delete;
  ~PsramItem() { heap_caps_free(p); }
};

// CUM-462: a local turn (voice / web / serial inject) is waiting AND this cycle's
// inbound drain can take it (callback set, staging slot allocated - begin() does
// that up front). The idle waits below end early on this, so it must never stay
// true for a message the drain cannot consume: that would turn every pause into a
// spin and every long-poll into a reconnect. Poll-task-only (g_inboundStage).
static bool localTurnWaiting() {
  return g_cb && g_inboundStage && g_inboundQ && uxQueueMessagesWaiting(g_inboundQ) > 0;
}

// Work another module staged for this task (setStagedWork: an OTA check or install
// whose own task did not fit). Set once at boot, before the task starts; read here.
static bool (*g_stagedPending)() = nullptr;
static void (*g_stagedRun)() = nullptr;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static bool s_archiveOwes = false;   // E2-LAT3: the archive has more to fetch right away (poll task only)
#endif
static bool s_moreToBring = false;   // E2-LAT3: the held page names another item to fetch now (the new engine's alone)
static bool stagedWorkWaiting() { return g_stagedPending && g_stagedRun && g_stagedPending(); }

#if defined(NIMBUS_TEST)
// Settle-marked injected pages (test builds; injectRawUpdates, drainSettledInject): a
// TGINJECT page that opens with {"ok":true,"settle":true, is held by the same settle rule
// as a polled page instead of running at once, and each later settle page joins it
// until the rule dispatches, so the bench replays a sequence in real time (the 25 Oct
// text, then its photo 3 s later) with the device's own timing. No phone and no user
// account can message the test bot, so this is the bench's way through the window.
static constexpr size_t kSettleInjectMax = 4;   // pages held at once
struct HeldPage {
  char*  body;   // a PSRAM copy
  size_t len;
};
static portMUX_TYPE s_settleMux = portMUX_INITIALIZER_UNLOCKED;
static HeldPage s_settlePages[kSettleInjectMax] = {};   // in arrival order (s_settleMux)
static size_t s_settleCount = 0;       // pages held (s_settleMux)
static bool   s_settleFresh = false;   // a page arrived since the rule last looked (s_settleMux)
static bool   s_settleRunning = false; // the held pages were dispatched and run (s_settleMux)
static nimbus::net::TgSettle s_injSettle;   // the hold state (poll task only)
static nimbus::net::HoldTyping s_injTyping; // its typing indicator (poll task only)

static bool settleInjectFresh() {
  portENTER_CRITICAL(&s_settleMux);
  const bool fresh = s_settleFresh;
  portEXIT_CRITICAL(&s_settleMux);
  return fresh;
}
static bool settleInjectHeld() {
  portENTER_CRITICAL(&s_settleMux);
  const bool held = s_settleCount > 0;
  portEXIT_CRITICAL(&s_settleMux);
  return held;
}
#endif  // NIMBUS_TEST

// The idle waits (the inter-cycle pause, a poll-error backoff, an idle long-poll)
// end for a waiting local turn (CUM-462), for staged work, and for a quiesce
// (!g_running): each means "stop idling, let the loop come around". In a test build a
// fresh settle-marked injected page ends them too.
static bool idleWaitEnds() {
#if defined(NIMBUS_TEST)
  if (settleInjectFresh()) return true;
#endif
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return nimbus::net::tgIdleEnds(localTurnWaiting(), stagedWorkWaiting(),
                                 loops::webMutationsWaiting() || orchestrator::pageWorkWaiting() || s_allowReload,
                                 g_running);
#else
  return localTurnWaiting() || stagedWorkWaiting() || !g_running;
#endif
}

// Sleep an idle pause (the inter-cycle pause, a poll-error backoff) in short
// slices, ending it as soon as idleWaitEnds() says so (nimbus/net/tg_poll_sched.h).
static void idlePause(uint32_t pauseMs) {
  const uint32_t start = millis();
  for (;;) {
    // Without the quiesce leg the factory-reset quiesce only ever joined an idle
    // task by luck (release-gate verifier, 2026-10-04).
    const uint32_t ms = nimbus::net::tgIdleSleepMs(idleWaitEnds(), millis() - start, pauseMs);
    if (ms == 0) return;
    nimbus::pollwatch::beat("idle");
    vTaskDelay(pdMS_TO_TICKS(ms));
  }
}

// Whether each cycle's Telegram poll runs or yields to a waiting local turn (never
// two cycles running). Poll-task-owned.
static nimbus::net::TgPollScheduler g_pollSched;

// CUM-398 rapid-message batcher (portable, host-tested). Reused across drains;
// cleared between them. Its accumulated payload rides the WorkingAllocator, which
// main.cpp routes to PSRAM at boot, so a batch never touches internal SRAM. Only
// ever touched on the tg_poll task (both the Telegram drain and the inbound-queue
// drain run there, sequentially - no new task, no second TLS slot).
static nimbus::orch::MessageBatcher g_batch;

// One shared response scratch for the mutually-exclusive Telegram API helpers
// that parse a small JSON body: doSendMessageRaw and the two getFile calls (voice
// + attachment). Each reads its HTTP body here then extracts what it needs before
// the next helper runs, so a single PSRAM buffer replaces three internal statics.
// (The file DOWNLOAD paths stream to LittleFS through their own local buffer, not
// this one.)
static constexpr size_t kTgApiRespCap = 1024;
static char* g_apiResp = nullptr;
static char* ensureApiResp() {
  if (!g_apiResp) g_apiResp = (char*)heap_caps_malloc(kTgApiRespCap, MALLOC_CAP_SPIRAM);
  return g_apiResp;
}

// Files-lane seam (inbound documents/photos). Unset in R1 -> such messages get a
// deterministic "can't store files yet" reply instead of being silently dropped.
static AttachmentSink g_attachSink = nullptr;
struct Pending { char chatId[24]; char name[40]; char preview[64]; };
static Pending (&s_pending)[5] = ::nimbus::psramStatic<Pending[5]>();   // PSRAM; s_tgMux stays internal
static int     s_pendCount = 0;

static void pendingPush(const char* chatId, const char* name, const char* text) {
  portENTER_CRITICAL(&s_tgMux);
  for (int i = 0; i < s_pendCount; i++)
    if (strcmp(s_pending[i].chatId, chatId) == 0) { portEXIT_CRITICAL(&s_tgMux); return; }  // dedup
  int idx;
  if (s_pendCount < 5) idx = s_pendCount++;
  else { for (int i = 1; i < 5; i++) s_pending[i - 1] = s_pending[i]; idx = 4; }  // LRU drop oldest
  strncpy(s_pending[idx].chatId, chatId, sizeof(s_pending[idx].chatId) - 1);
  s_pending[idx].chatId[sizeof(s_pending[idx].chatId) - 1] = 0;
  strncpy(s_pending[idx].name, name && name[0] ? name : "?", sizeof(s_pending[idx].name) - 1);
  s_pending[idx].name[sizeof(s_pending[idx].name) - 1] = 0;
  strncpy(s_pending[idx].preview, text, sizeof(s_pending[idx].preview) - 1);
  s_pending[idx].preview[sizeof(s_pending[idx].preview) - 1] = 0;
  portEXIT_CRITICAL(&s_tgMux);
}

static void pendingRemove(const char* chatId) {
  portENTER_CRITICAL(&s_tgMux);
  for (int i = 0; i < s_pendCount; i++)
    if (strcmp(s_pending[i].chatId, chatId) == 0) {
      for (int j = i + 1; j < s_pendCount; j++) s_pending[j - 1] = s_pending[j];
      s_pendCount--;
      break;
    }
  portEXIT_CRITICAL(&s_tgMux);
}

// Is it on the allowlist (public mode aside)?
static bool listed(const String& chatId) {
  int start = 0;
  while (start < (int)g_allowlist.length()) {
    int end = g_allowlist.indexOf(',', start);
    if (end < 0) end = (int)g_allowlist.length();
    String entry = g_allowlist.substring(start, end);
    entry.trim();
    if (entry == chatId) return true;
    start = end + 1;
  }
  return false;
}

bool allowed(const String& chatId) {
  // SECURITY: FAIL CLOSED. The allowlist IS the device's Telegram auth boundary, and
  // bots are discoverable by username, so an empty allowlist must reject everyone (was
  // fail-OPEN = allow-all, letting any stranger drive live orchestrator turns). A
  // properly provisioned device has tgAllow set; the poll task warns if it doesn't.
  // (Only real inbound Telegram chats reach here; console/web/voice injects bypass this.)
  if (g_public) return true;   // P8: owner opted into public mode (danger)
  return listed(chatId);   // an empty list: nobody
}

// The first entry of a comma-separated id list, trimmed ("" for an empty list).
static String firstListEntry(const String& list) {
  const int e = list.indexOf(',');
  String first = (e < 0) ? list : list.substring(0, e);
  first.trim();
  return first;
}

}  // namespace

// The chat that device notices go to, by the same rule as isOwner: the first explicit
// owner that is also allow-listed, else (no owners set) the first allow-list entry.
// "" when there is none. Poll-task-owned reads (g_owners/g_allowlist), as allowed():
// call it from the poll task (the archive's pressure notice runs there too). The rule
// itself is portable and host-tested (nimbus/net/tg_owner.h).
String ownerChat() {
  const String own(nimbus::net::ownerChatOf(g_owners.c_str(), g_allowlist.c_str(),
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
                                         // E2-SML2: on the list itself. In public mode every chat is allowed, and an
                                         // owner who was removed is not the owner for that.
                                         [](const std::string& c) { return listed(String(c.c_str())); })
#else
                                         [](const std::string& c) { return allowed(String(c.c_str())); })
#endif
                    .c_str());
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (agent::orchestrator::accessEnded(own)) return String();   // E2-SML2 Y5: a revoked chat is nobody's owner
#endif
  return own;
}

namespace {

// Open TLS to api.telegram.org. Retries the handshake: rapid alternating-host
// handshakes on the single arena intermittently fail; a fresh socket + settle
// usually succeeds.
bool tlsConnect(WiFiClientSecure& sc) {
  tlsSetup(sc);
  sc.setHandshakeTimeout(CONNECT_TIMEOUT / 1000);   // seconds
  for (int attempt = 1; attempt <= 2; attempt++) {
    nimbus::pollwatch::beat("telegram connect");
    if (connectHost(sc, TG_HOST, TG_PORT, (int32_t)CONNECT_TIMEOUT, nimbus::tlsresume::GoOn())) return true;
    tlsClose(sc);
    if (attempt < 2) vTaskDelay(pdMS_TO_TICKS(400));
  }
  char err[64] = {};
  sc.lastError(err, sizeof(err));
  alogf("telegram: TLS fail (2x): %s heap=%u", err[0] ? err : "(none)", ESP.getFreeHeap());
  return false;
}

int readLine(WiFiClientSecure& sc, char* buf, int bufLen, uint32_t deadline) {
  int i = 0;
  while ((int32_t)(millis() - deadline) < 0 && i < bufLen - 1) {
    if (!sc.available()) {
      if (!sc.connected()) break;
      nimbus::pollwatch::beat("telegram read");
      vTaskDelay(1);
      continue;
    }
    char c = sc.read();
    if (c == '\n') break;
    if (c != '\r') buf[i++] = c;
  }
  buf[i] = 0;
  return i;
}

int readBody(WiFiClientSecure& sc, char* buf, int bufLen, uint32_t deadline) {
  int n = 0;
  while ((int32_t)(millis() - deadline) < 0 && n < bufLen - 1) {
    if (sc.available()) buf[n++] = sc.read();
    else { if (!sc.connected()) break; nimbus::pollwatch::beat("telegram read"); vTaskDelay(1); }
  }
  buf[n] = 0;
  return n;
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1   // the new engine reads its answers through tg_link.h
bool skipHeaders(WiFiClientSecure& sc, uint32_t deadline) {
  char line[MAX_LINE];
  for (int i = 0; i < 64; i++) {
    int n = readLine(sc, line, sizeof(line), deadline);
    if (n == 0) return true;  // blank line = headers done
  }
  return false;
}
#endif

// ---- JSON field extractor (flat; no nested objects) -------------------------
bool jsonStr(const char* json, const char* key, char* val, int valLen) {
  char needle[64];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* p = strstr(json, needle);
  if (!p) return false;
  p += strlen(needle);
  while (*p == ' ' || *p == ':') p++;
  if (*p == '"') {
    p++;
    int i = 0;
    while (*p && *p != '"' && i < valLen - 1) {
      if (*p == '\\' && *(p+1)) { p++; }  // skip escape prefix
      val[i++] = *p++;
    }
    val[i] = 0;
    return true;
  }
  int i = 0;
  while (*p && *p != ',' && *p != '}' && *p != ']' && i < valLen - 1) val[i++] = *p++;
  val[i] = 0;
  return i > 0;
}

// ---- classification ---------------------------------------------------------
// One getUpdates page is classified into the receive cycle's per-update actions
// (nimbus/net/tg_receive.h runs them): text from an allowed chat is batched into one
// turn per chat; a photo or document becomes a media segment of that turn (its caption
// with it, at full length), fetched and described inside the turn; a voice note is a
// turn of its own; pending-approval, disallowed and inline-handled updates are AckOnly
// (the offset advances past them but they join no turn). A media item with no free
// slot this drain is StopNoAck: the drain stops WITHOUT acking it, and it and the rest
// are served again next cycle. The allowlist gates on message.chat.id (the authorized
// conversation), NEVER message.from.id (sender-controlled).

// The send time of a late or redelivered item in the device's local time ("09:58", or
// "21 Oct 09:58" on another day); "" when it is on time or the clock is unset.
static std::string sentAtOf(int64_t date) {
  const time_t now = time(nullptr);
  if (!nimbus::orch::lateItem((int64_t)now, date)) return std::string();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return nimbus::tg::clockText(date, (int64_t)now);
#else
  struct tm d = {}, n = {};
  const time_t t = (time_t)date;
  localtime_r(&t, &d);
  localtime_r(&now, &n);
  char buf[24];
  const bool sameDay = d.tm_yday == n.tm_yday && d.tm_year == n.tm_year;
  strftime(buf, sizeof buf, sameDay ? "%H:%M" : "%d %b %H:%M", &d);
  return std::string(buf);
#endif
}

static void copyField(char* dst, size_t cap, const std::string& src) {
  strncpy(dst, src.c_str(), cap - 1);
  dst[cap - 1] = 0;
}

// Take a free media slot for an inbound photo, document or voice note: -1 when none is
// free this drain (the caller defers the update) or PSRAM is short.
static int takeSlot(const nimbus::tg::Update& u) {
  MediaSlot* slots = ensureSlots();
  if (!slots) return -1;
  for (size_t i = 0; i < kMediaSlots; ++i) {
    MediaSlot& m = slots[i];
    if (m.used) continue;
    memset(&m, 0, sizeof m);
    copyField(m.fileId, sizeof m.fileId, u.attachment.fileId);
    copyField(m.fileUniqueId, sizeof m.fileUniqueId, u.attachment.fileUniqueId);
    copyField(m.chatId, sizeof m.chatId, u.chatId);
    copyField(m.from, sizeof m.from, u.from);
    copyField(m.mime, sizeof m.mime, u.attachment.mime);
    m.size = u.attachment.fileSize;
    m.width = u.attachment.width;
    m.height = u.attachment.height;
    m.updateId = u.updateId;
    m.date = u.date;
    m.kind = (uint8_t)u.attachment.kind;
    m.used = true;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    copyField(m.fileName, sizeof m.fileName, nimbus::net::nameWithin(u.attachment.fileName, sizeof m.fileName - 1));
    m.forwarded = u.forwarded;
    copyField(m.forwardedFrom, sizeof m.forwardedFrom, u.forwardedFrom);
    m.messageId = u.messageId;
#else
    copyField(m.fileName, sizeof m.fileName, u.attachment.fileName);
#endif
    return (int)i;
  }
  return -1;
}

// The page ended (its turns ran, or it was acked unprocessed): every slot is free.
static void freeSlots() {
  if (!g_slots) return;
  for (size_t i = 0; i < kMediaSlots; ++i) g_slots[i].used = false;
}

// The processed media of the turn about to run, in album order (turnMediaAt).
static int8_t s_turnSlots[kMediaSlots];
static size_t s_turnMedia = 0;
// Lane ECHO fix pass: while Io::runTurn runs the turn, the Telegram message_id
// the turn answers (0 for a non-Telegram turn); the progress line replies to it.
static int64_t s_turnMsgId = 0;
// histV2: the blob ref (16 hex) of the voice note processVoice just stored ("" = none).
static char s_voiceRef[17] = {};
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-FIX10: the file-store paths stored for the turn about to run (its photos, documents, a long
// paste), only those whose store succeeded; cleared with the turn's media (TurnInput::stored).
static std::vector<std::string> s_turnStored;
static std::string s_storedPath;   // the path storeInbound just stored ("" when it stored none)
static String s_filesChat;         // lane E2-IN1: the chat whose own turn (ranAlone) s_turnStored belongs to
#endif

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// E2-IN1: the refs of the photos taken in lately (about 2 KB of PSRAM, made with the first one), and the one an update replies to.
static nimbus::tg::PhotoRefs* s_photoRefs = nullptr;
static void notePhotoRef(const MediaSlot& m, const std::string& ref) {
  if (!s_photoRefs)
    if (void* at = heap_caps_calloc(1, sizeof(nimbus::tg::PhotoRefs), MALLOC_CAP_SPIRAM)) s_photoRefs = new (at) nimbus::tg::PhotoRefs;
  if (s_photoRefs) s_photoRefs->note(m.chatId, m.messageId, ref);
}
static std::string repliedPhoto(const nimbus::tg::Update& u) {
  return u.reply && s_photoRefs ? s_photoRefs->find(u.chatId, u.reply->messageId) : std::string();
}
#endif

// The words an update brings to its turn, a text's or a caption's: someone else's when it was forwarded, after what it
// replies to (E2-IN1).
static std::string turnWords(const nimbus::tg::Update& u) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return agent::plain::wordsOf(u, repliedPhoto(u));   // E2-SML2 W1: every forward is data, and marks its turn
#else
  return u.forwarded ? nimbus::orch::forwardedText(u.text) : u.text;
#endif
}

// Route a text field into cu as a batched turn segment (grouped into one turn per
// chat by the drain driver). Model sees the full length; a late one carries its send
// time. A forwarded "/command" is someone else's words: it enters labeled and never runs.
static void batchTextInto(const nimbus::tg::Update& u, nimbus::orch::ClassifiedUpdate& cu) {
  cu.action = nimbus::orch::ClassifiedUpdate::Action::BatchText;
  cu.chatId = u.chatId;
  cu.from   = u.from;
  cu.text   = turnWords(u);
  cu.sentAt = sentAtOf(u.date);
}

// Voice note: a turn of its own (its transcript), in its place among the chat's
// messages. No free slot: StopNoAck, so it and the rest are served next poll.
static void classifyVoice(const nimbus::tg::Update& u, bool isAllowed, nimbus::orch::ClassifiedUpdate& cu) {
  if (!(isAllowed && u.attachment.fileId.size())) return;
  const int slot = takeSlot(u);
  if (slot < 0) { cu.action = nimbus::orch::ClassifiedUpdate::Action::StopNoAck; return; }
  cu.action = nimbus::orch::ClassifiedUpdate::Action::BatchVoice;
  cu.chatId = u.chatId;
  cu.from = u.from;
  cu.slot = slot;
  cu.sentAt = sentAtOf(u.date);   // lane E2-IN1: "in 20 minutes" counts from when it was said
  alogf("telegram: voice note from %s queued (update %ld)", u.chatId.c_str(), (long)u.updateId);
}

// Inbound file (document/photo): hand to the files lane if installed, else a media
// segment of its chat's turn (fetched and described inside the turn), else route any
// caption as text - never a silent drop. No free slot: StopNoAck.
static void classifyFile(const nimbus::tg::Update& u, const String& chatId, const String& from,
                         bool isAllowed, nimbus::orch::ClassifiedUpdate& cu) {
  const int kind = (u.attachment.kind == nimbus::tg::Attachment::Kind::Document) ? 1 : 2;
  bool handled = false;
  if (isAllowed && g_attachSink)
    handled = g_attachSink(chatId, from, String(u.attachment.fileId.c_str()),
                           String(u.attachment.fileName.c_str()),
                           String(u.attachment.mime.c_str()), u.attachment.fileSize,
                           kind, String(u.text.c_str()));
  if (isAllowed && !handled && u.attachment.fileId.size()) {
    const int slot = takeSlot(u);
    if (slot < 0) { cu.action = nimbus::orch::ClassifiedUpdate::Action::StopNoAck; return; }
    cu.action = nimbus::orch::ClassifiedUpdate::Action::BatchMedia;
    cu.chatId = u.chatId;
    cu.from = u.from;
    cu.text = turnWords(u);   // the caption, at full length
    cu.slot = slot;
    alogf("telegram: media queued (update %ld, group %s, %ux%u)", (long)u.updateId,
          u.mediaGroupId.size() ? u.mediaGroupId.c_str() : "-", (unsigned)u.attachment.width,
          (unsigned)u.attachment.height);
    return;
  }
  if (isAllowed && !handled && g_cb) {
    // Nothing could take it: still route any caption as text (batched with this
    // chat's other messages), else say so - the owner's words are never lost.
    if (u.text.size()) batchTextInto(u, cu);
    else agent::notice::toChat(chatId, "I couldn't take that file. Send the details as a text message instead.", false);
  } else if (!isAllowed) {
    pendingPush(chatId.c_str(), from.c_str(), u.text.c_str());
  }
}

// Plain text message: batch it (a burst becomes ONE turn per chat), or queue an
// unlisted sender for owner approval instead of silently dropping.
static void classifyText(const nimbus::tg::Update& u, const String& chatId,
                         const String& from, bool isAllowed,
                         nimbus::orch::ClassifiedUpdate& cu) {
  if (isAllowed && g_cb) {
    alogf("telegram: msg from %s (chat %s): %.40s", from.c_str(), chatId.c_str(), u.text.c_str());
    batchTextInto(u, cu);
  } else if (!isAllowed && chatId.length()) {
    alogf("telegram: unlisted chat %s (%s) -> pending approval", chatId.c_str(), from.c_str());
    pendingPush(chatId.c_str(), from.c_str(), u.text.c_str());
  }
}

// Parse a getUpdates page body into whole updates (NO side effects - a truncated
// tail update the parser drops is simply re-served next poll). Returns whether the
// body was a well-formed ok:true response (the device folds this into the CUM-308
// auth-fail debounce).
static bool parsePageBody(const char* body, size_t len, std::vector<nimbus::tg::Update>& out) {
  out.clear();
  bool ok = false, truncatedTail = false;
  if (!nimbus::tg::parseUpdates(body, len, out, ok, truncatedTail, nimbus::core::tgBotIdOf(g_token.c_str())) || !ok) {
    alogf("telegram: poll parse failed (ok=%d trunc=%d): %.60s", ok, truncatedTail, body);
    return false;
  }
  return true;   // a well-formed ok:true body - this poll cycle authenticated
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// RB-TG1: the updates engine 2 already took (nimbus/orch/seen_index.h), one PSRAM block made on
// first use. RB-I1's boot rebuilds it from the chat's owner rows and head.json's hw.
static nimbus::orch::SeenIndex g_seen;
nimbus::orch::SeenIndex& seenIndex() {
  static bool tried = false;   // one try: a PSRAM shortfall is said once, not per update
  if (!tried) {
    tried = true;
    if (!g_seen.init([](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }, [](void* p) { free(p); }).ok())
      alog("telegram: no PSRAM for the seen index: a re-served update may be answered again");
  }
  return g_seen;   // not ready (PSRAM short): seen() is false and note() a no-op, as before RB-TG1
}
static_assert(nimbus::net::kSettleQuietTextMs == 1500, "E2-LAT2: engine 2 holds a text alone 1.5 s (tg_settle.h)");
static bool seenBefore(const nimbus::tg::Update& u) {
  if (!seenIndex().seen(u.chatId, (uint64_t)u.updateId)) return false;
  alogf("telegram: update %ld already taken: acked, not answered again", (long)u.updateId);
  return true;
}
#endif

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// E2-IN1: something the assistant does not read (a video, a sticker, a kind nobody knows): an item of its chat's turn like a
// photo, so an album counts it and its caption is answered, but never fetched (toldMedia). No free slot: StopNoAck.
static void classifyTold(const nimbus::tg::Update& u, nimbus::orch::ClassifiedUpdate& cu) {
  const int slot = takeSlot(u);
  if (slot < 0) { cu.action = nimbus::orch::ClassifiedUpdate::Action::StopNoAck; return; }
  cu.action = nimbus::orch::ClassifiedUpdate::Action::BatchMedia;
  cu.chatId = u.chatId;
  cu.from = u.from;
  cu.text = turnWords(u);
  cu.slot = slot;
  alogf("telegram: %s taken as a line (update %ld)", nimbus::tg::kindRow(u.attachment.kind).word, (long)u.updateId);
}

// What becomes of each kind stands in one table, the hosted daemon's too (nimbus/orch/tg_kinds.h).
static void classifyByKind(const nimbus::tg::Update& u, const String& chatId, const String& from, bool isAllowed,
                           nimbus::orch::ClassifiedUpdate& cu) {
  using nimbus::tg::Arrives;
  const Arrives how = nimbus::tg::arrives(nimbus::tg::Side::Board, u.attachment);
  if (!isAllowed) {   // whatever they sent, the owner sees who knocked
    if (chatId.length() && nimbus::net::turnCandidate(u)) pendingPush(chatId.c_str(), from.c_str(), u.text.c_str());
  } else if (how == Arrives::Voice) {
    classifyVoice(u, isAllowed, cu);
  } else if (how == Arrives::Photo || how == Arrives::File) {
    classifyFile(u, chatId, from, isAllowed, cu);
  } else if (how == Arrives::Told) {
    classifyTold(u, cu);
  } else if (u.text.size()) {
    classifyText(u, chatId, from, isAllowed, cu);
  }
}
#endif

// Classify ONE update and run its inline side effect (take a media slot / hand a file
// to the files lane / push an unlisted sender for approval / route a caption as text).
// Returns the drain action. The receive cycle calls this LAZILY, in order, and only for
// updates it actually reaches, after its duplicate breaker - so a side effect never runs
// for an update that is then left un-acked and re-served (which would run it twice).
// `polled` is false for an injected test page, whose ids are not Telegram's: the
// replay guard (which compares ids with the getUpdates offset) does not apply to it.
static nimbus::orch::ClassifiedUpdate handleUpdate(const nimbus::tg::Update& u, bool polled) {
  nimbus::orch::ClassifiedUpdate cu;
  cu.updateId = u.updateId;
  cu.action   = nimbus::orch::ClassifiedUpdate::Action::AckOnly;   // default: handled/ignored
  if (u.updateId <= 0) return cu;   // defensive: never side-effect on a bogus id
  // Replay guard: an update below the offset cursor was already confirmed, so it must
  // not run again. Never expected (the cursor only moves forward); counted, not handled.
  if (polled && !g_cursor.admit(u.updateId)) {
    alogf("telegram: dropped update %ld below the offset cursor %ld", (long)u.updateId,
          (long)g_cursor.offset());
    return cu;
  }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (u.tap) {   // lane E2-ASK2: a tap on a card's button. Never a message and never a turn; done twice it is done once
    agent::asksdev::onTap(*u.tap);
    return cu;
  }
  if (polled && seenBefore(u)) return cu;   // RB-TG1: taken before a reboot or a refused offset write
#endif

  const String chatId(u.chatId.c_str());
  const String from(u.from.c_str());
  const bool isAllowed = chatId.length() && allowed(chatId);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  classifyByKind(u, chatId, from, isAllowed, cu);
#else
  using Kind = nimbus::tg::Attachment::Kind;
  if (u.attachment.kind == Kind::Voice)
    classifyVoice(u, isAllowed, cu);
  else if (u.attachment.kind == Kind::Document || u.attachment.kind == Kind::Photo)
    classifyFile(u, chatId, from, isAllowed, cu);
  else if (u.text.size())
    classifyText(u, chatId, from, isAllowed, cu);
#endif
  return cu;
}

// ---- getUpdates (persistent keep-alive poll socket) -------------------------
static WiFiClientSecure g_pollSc;
static bool             g_pollScOpen = false;
static bool             s_pollChecked = true;   // the certificate setting it was dialed with
// The archive hook skips a fetch that returned the very page the last one did (a held
// page re-polled with nothing new): no re-read, no repeated log line every second.
static nimbus::net::SamePage g_archivedPage;

void closePollSocket() {
  if (!g_pollScOpen) return;
  tlsClose(g_pollSc);
  g_pollScOpen = false;
}

static bool openPollSocket() {
  s_pollChecked = store::tlsVerify();
  return g_pollScOpen = tlsConnect(g_pollSc);
}

// Before the poll socket is asked anything: one dialed with another certificate setting is not used any longer (review L2
// of lane E2-TLS1). The setting can change while a poll waits or a turn runs, and the socket serves both.
static void dropOtherTrust() {
  if (g_pollScOpen && s_pollChecked != store::tlsVerify()) closePollSocket();
}

// Every TLS session of this task other than the poll socket opens here on the earlier engine: the poll
// socket closes first, so at most one session is ever resident. That is what lets a
// held page keep the keep-alive socket open between its re-polls (tg_settle.h). On the new one everything Telegram is
// asked or told goes over the link, and a dial to anybody else closes it (beforeTlsDial).
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
static bool workConnect(WiFiClientSecure& sc) {
  closePollSocket();
  return tlsConnect(sc);
}
#else
// Lane E2-LAT3: that socket as the link's (nimbus/net/tg_link.h). While a page is held its photos come over it too, and
// lane E2-LAT4: a turn's "typing" and peek, and every message, which is the first thing on it (the header's rule).
class PollLinkSocket : public nimbus::net::LinkSocket {
 public:
  bool up() const override { return g_pollScOpen; }
  bool connect() override { return openPollSocket(); }
  void close() override { closePollSocket(); }
  bool send(const char* s, size_t n) override { return g_pollSc.write((const uint8_t*)s, n) == n; }
  int recv(uint8_t* buf, size_t cap, uint32_t waitMs) override {
    const uint32_t start = millis();
    do {
      nimbus::pollwatch::beat("telegram read");
      const int n = g_pollSc.available() > 0 ? g_pollSc.read(buf, cap) : 0;
      if (n > 0) return n;
      if (!g_pollSc.connected()) return -1;
      vTaskDelay(1);
    } while (millis() - start < waitMs);
    return 0;
  }
};
nimbus::net::TgLink& theLink() {
  static PollLinkSocket s_socket;
  static nimbus::net::TgLink s_link(s_socket);
  return s_link;
}
#endif

// Read exactly `want` keep-alive body bytes: store up to bufLen-1, DRAIN the rest
// (so the next response isn't corrupted). Returns stored count, or -1 on a short
// read / disconnect (caller must closePollSocket() + reconnect).
static int readBodyN(WiFiClientSecure& sc, char* buf, int bufLen, long want, uint32_t deadline) {
  int stored = 0; long got = 0;
  while (got < want && (int32_t)(millis() - deadline) < 0) {
    if (sc.available()) {
      char c = sc.read();
      got++;
      if (stored < bufLen - 1) buf[stored++] = c;
    } else if (!sc.connected()) { buf[stored] = 0; return -1; }
    else { nimbus::pollwatch::beat("telegram read"); vTaskDelay(1); }
  }
  buf[stored] = 0;
  return (got >= want) ? stored : -1;
}

// Numeric HTTP status from a "HTTP/1.1 NNN reason" line (0 if not found). Used to
// tell an auth failure (401/403) from a conflict (409) or a normal 200.
static int httpStatusCode(const char* statusLine) {
  const char* sp = strchr(statusLine, ' ');
  return sp ? atoi(sp + 1) : 0;
}

// Classify a getUpdates HTTP status that is not 200 for the CUM-308 debounce. 409 =
// another client polls this same bot token (surface it once; the token is still
// valid); 401/403 = the token was rejected (the revoked-token case); anything else (a
// 429 flood-control answer, a 5xx, a 404 from a malformed token) stays Transient.
// Every one of them is a fetch error the loop backs off from (failPollStatus).
static void classifyPollStatus(int status, nimbus::net::TgPollOutcome* outcome) {
  auto setOutcome = [&](nimbus::net::TgPollOutcome o) { if (outcome) *outcome = o; };
  if (status == 409) {
    setOutcome(nimbus::net::TgPollOutcome::Conflict);
    static bool s_conflictAlerted = false;
    alog("telegram: getUpdates 409 - another device/client polls this bot token");
    if (!s_conflictAlerted && agent::notice::reachesOwner(ownerChat)) {
      s_conflictAlerted = true;
      agent::notice::toOwner(String(nimbus::sys::deviceName().c_str()) +   // E2-NTC1: recorded too
                                 ": another device seems to be using this Telegram bot token, so "
                                 "replies will alternate between them. Give each device its own bot: "
                                 "on the device web page, open Assistant, then Connectors, then Telegram.",
                             ownerChat, /*block=*/false);
    }
    return;
  }
  if (status == 401 || status == 403) {
    setOutcome(nimbus::net::TgPollOutcome::AuthFail);
    alogf("telegram: getUpdates %d - bot token rejected (revoked or invalid)", status);
  }
}

// Read the response header block: Content-Length, a Connection: close hint, and,
// when `retryAfterS` is given, a Retry-After header (seconds; left at -1 when absent).
static void readPollHeaders(uint32_t deadline, long& contentLen, bool& serverClose,
                            int* retryAfterS = nullptr) {
  char line[MAX_LINE];
  for (int i = 0; i < 64; i++) {
    int n = readLine(g_pollSc, line, sizeof(line), deadline);
    if (n == 0) break;
    if (!strncasecmp(line, "Content-Length:", 15)) contentLen = atol(line + 15);
    else if (!strncasecmp(line, "Connection:", 11) && strstr(line, "close")) serverClose = true;
    else if (!strncasecmp(line, "Date:", 5)) nimbus::orch::noteHttpDateHeader(line + 5, millis());   // lane QW4
    else if (retryAfterS && !strncasecmp(line, "Retry-After:", 12))
      *retryAfterS = nimbus::net::tgRetryAfterHeaderS(line + 12);
  }
}

// A getUpdates answer other than 200: read Telegram's retry_after (the
// Retry-After header, else parameters.retry_after in the error body), close the
// socket, report a fetch error, so the loop backs off (honoring retry_after)
// instead of polling again a second later, and classify it. Only the head of the error body is read.
static void failPollStatus(int status, uint32_t deadline, nimbus::orch::RawPage& rp,
                           nimbus::net::TgPollOutcome* outcome) {
  static constexpr long kErrBodyCap = 1024;
  long contentLen = -1;
  bool serverClose = false;
  int retryAfter = -1;
  readPollHeaders(deadline, contentLen, serverClose, &retryAfter);
  char* body = ensurePollBody();
  if (retryAfter < 0 && body && contentLen > 0) {
    const long want = contentLen < kErrBodyCap ? contentLen : kErrBodyCap;
    const int n = readBodyN(g_pollSc, body, (int)want + 1, want, deadline);
    if (n > 0) retryAfter = nimbus::net::tgRetryAfterS(body, (size_t)n);
  }
  closePollSocket();
  rp.retryAfterS = retryAfter;
  rp.fetchError = true;
  alogf("telegram: getUpdates HTTP %d (retry_after %d)", status, retryAfter);
  classifyPollStatus(status, outcome);   // last: its notice may go out at once, over this very socket (review O1)
}

// Read the response body into the PSRAM arena. Returns 0 with `body`/`stored` set on
// success; 1 when the batch is larger than the arena (re-poll limit=1 next cycle,
// pg.rawCount left 0 so the drain ends this cycle - nothing lost); -1 on an alloc or
// socket error. The poll socket is closed on 1 and -1.
static int readPollBodyOrDefer(long contentLen, uint32_t deadline, bool& serverClose,
                               char*& body, int& stored, nimbus::orch::RawPage& rp) {
  body = ensurePollBody();
  if (!body) {   // PSRAM exhausted (should never happen) - drop this cycle and retry.
    alog("telegram: poll body alloc failed; skipping cycle");
    closePollSocket();
    return -1;
  }
  // A batch larger than the arena: re-poll narrow (limit=1) at the SAME offset so a
  // single update always fits - Telegram re-serves the whole batch. Nothing lost.
  if (contentLen > kPollBodyCap - 1) {
    alogf("telegram: getUpdates body %ld B > %d cap - re-polling limit=1", contentLen, kPollBodyCap);
    g_limitOne = true;
    closePollSocket();
    rp.count = 0;   // count(0) < limit -> drainPages stops this cycle
    return 1;
  }
  if (contentLen >= 0) {
    stored = readBodyN(g_pollSc, body, kPollBodyCap, contentLen, deadline);
    if (stored < 0) { closePollSocket(); return -1; }
  } else {
    readBody(g_pollSc, body, kPollBodyCap, deadline);
    stored = (int)strlen(body);
    serverClose = true;
  }
  g_limitOne = false;   // the body fit - resume normal batching
  return 0;
}

// CUM-462: wait for the first byte of a getUpdates response that asked for
// `timeoutS`, giving an idle long-poll up for a waiting local turn - never once a
// decrypted response byte is available, never a Check (timeout 0); see
// nimbus/net/tg_poll_sched.h. Read and GiveUp both hand over to readLine, which
// reads the status line or reports the failure exactly as before. The socket is
// probed only while silent, as readLine does.
static nimbus::net::TgWait awaitPollResponse(uint32_t deadline, int timeoutS) {
  for (;;) {
    const bool bytes = g_pollSc.available() > 0;
    // A quiesce or staged work ends the long-poll wait through the same path as a
    // waiting turn (socket closed, offset uncommitted - Telegram re-sends; nothing
    // is lost), instead of sitting out up to 30s of getUpdates while the factory
    // reset or the update check waits.
    const nimbus::net::TgWait w = nimbus::net::tgWaitStep(
        bytes, bytes || g_pollSc.connected(), (int32_t)(millis() - deadline) >= 0,
        idleWaitEnds(), timeoutS);
    if (w != nimbus::net::TgWait::Keep) return w;
    nimbus::pollwatch::beat("long-poll");
    vTaskDelay(1);
  }
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The changed lists could not be read: tried again after kAccessRetryMs, at the loop's top alone. s_allowReload itself is
// never left set for it: it ends every idle wait, so Telegram would be dialed again and again without a pause.
static bool s_accessUnread = false;
static uint32_t s_accessTriedMs = 0;
static constexpr uint32_t kAccessRetryMs = 5000;
#endif

// P8: a live allowlist / public-mode change (the owner approved a pending sender, edited a chip, or flipped public mode)
// WITHOUT a reboot. Poll task only; the web task sets NVS and this flag.
static void takeAccess() {
  if (!s_allowReload) return;
  s_allowReload = false;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  std::string owners, allow;
  if (!store::telegramLists(owners, allow)) {   // an unread list is no empty one: the lists in force stay (review S10)
    s_accessUnread = true;
    s_accessTriedMs = millis();
    return;
  }
  s_accessUnread = false;
  g_allowlist = allow.c_str();
  g_owners = owners.c_str();
#else
  g_allowlist = store::telegramAllowlist();
  g_owners = store::telegramOwners();
#endif
  g_public = store::telegramPublic();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  agent::orchestrator::noteAccessChanged();   // E2-FIX610: a removed chat keeps no photo copy at the provider
#endif
}

// When a running turn peeks (turnAckQueued): every answered getUpdates counts as the look. Poll task only.
static nimbus::net::PeekGate s_peekGate;
static nimbus::net::AfterTurnLook s_afterTurn;   // rule 4 of tg_poll_sched.h. Poll task only
static void telegramAsked(bool answered) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (answered) s_peekGate.looked(millis());
#else
  (void)answered;   // the earlier engine peeks at each turn's first boundary, as released
#endif
}

// One getUpdates question on the poll socket, opened when it is not: its status line, or none (the socket is closed then),
// or the wait was given up for a waiting local turn.
enum class PollAnswer : uint8_t { Line, None, Yielded };
static PollAnswer askPoll(const char* req, int longPollS, uint32_t& deadline, char* line, size_t cap) {
  if (!g_pollScOpen && !openPollSocket()) { alog("telegram: poll connect fail"); return PollAnswer::None; }
  if (g_pollSc.print(req) == 0) { closePollSocket(); return PollAnswer::None; }
  deadline = millis() + (longPollS + 10) * 1000UL;
  if (awaitPollResponse(deadline, longPollS) == nimbus::net::TgWait::Yield) return PollAnswer::Yielded;
  if (readLine(g_pollSc, line, (int)cap, deadline) > 0) return PollAnswer::Line;
  closePollSocket();
  return PollAnswer::None;
}

// Fetch ONE getUpdates page at `offset`: HTTP + parse the whole updates into `out`
// and fill `rp` (count/limit/fetchError) for the drain driver. Runs NO per-update
// side effects - the driver calls handleUpdate lazily per reached update. Does NOT
// move the offset (the drain advances the cursor AFTER the turns run, CUM-398 crash-
// safety). `outcome` (optional) receives this fetch's auth classification for the
// CUM-308 debounce: AuthFail on 401/403, Conflict on 409, Ok on a clean ok:true body,
// Transient for a connect/socket/parse hiccup or any other status. rp.fetchError marks
// a poll error that drives the backoff: any non-200 status (its retry_after lands in
// rp.retryAfterS), a connect or socket failure, or a 200 body that does not parse. An
// oversized batch leaves rp.count 0 (re-polled limit=1 next).
// `yielded` is set when the idle wait was given up for a waiting local turn (CUM-462).
static void fetchOnePage(int32_t offset, int longPollS, std::vector<nimbus::tg::Update>& out,
                         nimbus::orch::RawPage& rp, bool& yielded,
                         nimbus::net::TgPollOutcome* outcome = nullptr) {
  auto setOutcome = [&](nimbus::net::TgPollOutcome o) { if (outcome) *outcome = o; };
  setOutcome(nimbus::net::TgPollOutcome::Transient);   // default until classified
  s_afterTurn.asked();
  const int usedLimit = g_limitOne ? 1 : 10;   // the getUpdates limit for THIS fetch
  rp.limit = usedLimit;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#define TG_KINDS "%%22message%%22%%2C%%22callback_query%%22"   // lane E2-ASK2: and the taps on a card's buttons
#else
#define TG_KINDS "%%22message%%22"
#endif
  char req[320];
  snprintf(req, sizeof(req),
    "GET /bot%s/getUpdates?offset=%ld&limit=%d&timeout=%d"
    "&allowed_updates=%%5B" TG_KINDS "%%5D HTTP/1.1\r\n"
    "Host: " TG_HOST "\r\n"
    "Connection: keep-alive\r\n\r\n",
    g_token.c_str(), (long)offset, usedLimit, longPollS);
  char line[MAX_LINE];
  uint32_t deadline = 0;
  const bool again = nimbus::net::askKeptPollAgain(g_pollScOpen, longPollS);
  PollAnswer ans = askPoll(req, longPollS, deadline, line, sizeof(line));
  if (ans == PollAnswer::None && again) ans = askPoll(req, longPollS, deadline, line, sizeof(line));
  if (ans == PollAnswer::Yielded) {
    // The socket carries an unanswered request, so it cannot be reused: drop it. The
    // offset is untouched, so anything Telegram held is re-served by the next poll
    // (at-least-once). Neither success nor failure: the outcome stays Transient
    // (neutral for CUM-308) and rp.count stays 0, so nothing is batched or acked.
    nimbus::tlsresume::letGo(g_pollSc);   // given up by the device: no failed try of a short connection
    closePollSocket();
    yielded = true;
    telegramAsked(true);   // nothing was waiting until now
    alogi("telegram: long-poll cut short for a local turn");
    return;
  }

  if (ans == PollAnswer::None) { rp.fetchError = true; return; }
  const int status = httpStatusCode(line);
  // Every status but 200 is a fetch error that backs off. A conflict (409) means the
  // token is VALID (Telegram authenticated it), so it is NOT an auth failure; 401/403
  // is (CUM-308 keeps them apart); classifyPollStatus sets the outcome.
  if (status != 200) { failPollStatus(status, deadline, rp, outcome); return; }

  long contentLen = -1; bool serverClose = false;
  readPollHeaders(deadline, contentLen, serverClose);

  char* body = nullptr;
  int stored = 0;
  const int br = readPollBodyOrDefer(contentLen, deadline, serverClose, body, stored, rp);
  if (br < 0) { rp.fetchError = true; return; }   // alloc/socket error (socket closed inside)
  if (br == 1) return;                            // oversized: deferred to a limit=1 re-poll

  // Honor a server close. Otherwise the keep-alive socket stays open: an idle answer
  // re-polls on it with zero re-handshake churn, and so does a page held for the rest
  // of an album (tg_settle.h). That is safe only because every other TLS user of this
  // task closes it first (beforeTlsDial, drainMedia, the staged work; on the earlier engine
  // workConnect, a turn and the archive tick); test_tg_hooks pins it.
  if (serverClose) closePollSocket();
  // Archive hook (inbound): the raw page as read, before the turn path parses,
  // classifies, batches or deduplicates it (whole updates are kept even when the
  // rest of the page will not parse). A replay is deduplicated by update_id inside
  // (this boot's ring costs no card read); a held page re-polled with nothing new (the
  // same bytes at the same offset) is not handed over again at all.
  if (!g_archivedPage.repeat(offset, (uint32_t)stored, nimbus::sys::crc32((const uint8_t*)body, (size_t)stored)))
    agent::tgarchive::onInboundPage(body, (size_t)stored, g_token);
  const bool parsedOk = parsePageBody(body, (size_t)stored, out);
  rp.count = (int)out.size();
  for (const nimbus::tg::Update& u : out) noteServerDate(u.date);
  // A 200 whose body is not an ok:true page backs off like any failed fetch, instead
  // of polling the same unreadable answer again a second later.
  rp.fetchError = !parsedOk;
  telegramAsked(parsedOk);
  // A clean ok:true body (empty batch or real updates) is proof the token works;
  // an unparseable/ok:false body on a non-error status stays neutral (Transient),
  // never counted as an auth failure.
  setOutcome(parsedOk ? nimbus::net::TgPollOutcome::Ok : nimbus::net::TgPollOutcome::Transient);
}

// The one write of the stored offset (the cursor checks its verdict and counts it).
static bool writeOffset(int32_t v) { return store::setTelegramOffset(v); }

// After each bucket of a page that holds a command: store the offset now, while writes
// land (TgOffsetCursor::checkpoint), so a restart re-runs at most the next bucket.
static void checkpointOffset() { g_cursor.checkpoint(millis(), writeOffset); }

#if defined(NIMBUS_TEST)
// The test seam's page (injectRawUpdates; the console's TGINJECT via injectRawPage):
// one raw getUpdates body in PSRAM, handed to the poll task under the spinlock. From
// then on the poll task owns it (and the two cursors below) until the page has run,
// and frees it there. Test builds only: an injected page can name any chat, the
// owner's included.
static constexpr size_t kRawInjectMax = 64 * 1024;
static char*        s_rawInject = nullptr;
static size_t       s_rawInjectLen = 0;
static portMUX_TYPE s_rawMux = portMUX_INITIALIZER_UNLOCKED;
static size_t       s_injNext = 0;           // poll task: first update not yet taken
static bool         s_injArchived = false;   // poll task: the page passed the archive hook
#endif  // NIMBUS_TEST

// Publish the poll health /api/state reads (telegram::pollStatus) from the poll task.
static void publishPollStatus() {
  g_pubOffsetSaved = g_cursor.saved();
  g_pubOffsetWrites = g_cursor.writeAttempts();
  g_pubOffsetWriteFails = g_cursor.writeFails();
  g_pubStaleDrops = g_cursor.staleDropped();
  const uint32_t now = millis();
  g_pubBackoffEnd = now + g_backoff.remainingMs(now);   // == now (already past) when none
}

// Fold one drain's result into the getUpdates backoff. A poll error backs off: the
// cycle plan skips every poll until the deadline (tgPlanWithBackoff), so the loop itself
// keeps cycling at its normal pace - jobs advance, replies and local turns go out -
// even through a long retry_after; only getUpdates waits. A yielded poll proves
// nothing either way; any other answer clears the backoff.
static void noteDrainResult(int n, bool yielded, int retryAfterS) {
  if (n < 0) {
    const uint32_t backoff = g_backoff.onError(millis(), retryAfterS);
    alogf("telegram: poll error (%u), next poll in %ums", (unsigned)g_backoff.fails(),
          (unsigned)backoff);
    publishPollStatus();
  } else if (!yielded) {
    g_backoff.onOk();
    if (g_replyStage) g_replyStage->wait.onReached(millis());
    if (!g_polledOk) { g_polledOk = true; alog("telegram: poll ok"); }
  }
}

// Keep the stored offset in step with the RAM cursor: one write per newly acked page,
// and while a write is owed and failing (a full NVS), at most one retry a minute. The
// result is checked here; a failure is already recorded by name in the persist ledger
// (nvs.recentFails, the device log) and leaves tgOffsetSaved false in /api/state.
static void persistOffset() {
  g_cursor.persist(millis(), writeOffset);
  publishPollStatus();
}

// "<device name>: <text>", the way every device notice opens.
static String noticeText(const String& text) {
  String name = nimbus::sys::deviceName();
  if (!name.length()) name = "Nimbus";
  return name + ": " + text;
}

// Where routeNotice put a notice.
enum class Routed : uint8_t { Dropped, Owner, Web };

// Route one device notice (nimbus/net/owner_notice.h): with a Telegram owner chat it is
// queued there and captured as that chat's assistant row (with no bot token the queue
// is drained-and-discarded, so the row is what the unarmed owner sees: the web page
// renders it, the storm kit reads it); with no Telegram owner (a web-only device) it is
// captured as an assistant row of the web chat, tagged as a device event, which the chat
// page renders on its next history read. Dropped when the reply queue was full (the
// caller logs it).
static Routed routeNotice(const nimbus::net::NoticeRoute& r, const String& full) {
  // notice-route: routeNotice: recorded by notice::recordRow below
  if (r.telegram && !send(String(r.chat.c_str()), full, /*block=*/false)) return Routed::Dropped;
  agent::notice::recordRow(String(r.chat.c_str()), full, r.tag);   // E2-NTC1: engine 2 records it in that chat (tagged e2)
  return r.telegram ? Routed::Owner : Routed::Web;
}

// The route of a notice of `kind` now (the owner rule, nimbus/net/owner_notice.h).
static nimbus::net::NoticeRoute noticeRoute(nimbus::net::OwnerNotice kind) {
  return nimbus::net::noticeRouteOf(std::string(ownerChat().c_str()), kind);
}

// The web chat already holds this notice from the last kWebNoticeRepeatHours (the same
// tag and words): the web route writes a notice once per episode, not once per boot
// while the store stays full (a web chat is a record the owner scrolls and the model
// reads back). A text search for the notice's own words, so a busy day of chat rows
// cannot push the earlier copy out of reach.
static bool webNoticeRecent(const char* tag, const char* words, const String& full) {
  if (!agent::memory::storageResolved()) return false;
  nimbus::orch::MsgQuery q;
  q.sessionId = "web";
  q.haveKind = true;
  q.kind = nimbus::orch::MsgKind::Message;
  const uint32_t now = agent::memory::nowHours();
  q.sinceHours = now > nimbus::net::kWebNoticeRepeatHours ? now - nimbus::net::kWebNoticeRepeatHours : 0;
  q.textContains = words;
  q.limit = 5;
  std::vector<nimbus::orch::EpisodicMessage> rows;
  {
    agent::memory::Lock lk;
    rows = agent::memory::episodic().query(q);
  }
  const std::string row(full.c_str(), full.length());
  for (const nimbus::orch::EpisodicMessage& m : rows)
    if (m.role == "assistant" && nimbus::net::sameNoticeRow(m.tags, m.text, tag, row)) return true;
  return false;
}

// A raised-once owner notice, sent on the poll task's own outbound path, never from the
// task that raised it. `take` consumes it (false: none is due). `which` names it in the
// log. Every device has a route for it (routeNotice), so it is never left owed; on the
// web route a notice already in the web chat today is not written again.
static void sendOwnerNotice(nimbus::net::OwnerNotice kind, bool (*take)(), const char* text, const char* which) {
  if (!take()) return;
  const nimbus::net::NoticeRoute r = noticeRoute(kind);
  const String full = noticeText(text);
  if (!r.telegram && webNoticeRecent(r.tag, text, full)) {
    alogf("telegram: storage-full notice%s already in the web chat today: not repeated", which);
    return;
  }
  const Routed routed = routeNotice(r, full);
  if (routed == Routed::Dropped)
    alogf("telegram: storage-full notice%s dropped: reply queue full", which);
  else if (routed == Routed::Web)
    alogf("telegram: storage-full notice%s captured for the web chat (no Telegram owner)", which);
  else if (enabled())
    alogf("telegram: storage-full notice sent to the owner%s", which);
  else
    alogf("telegram: storage-full notice captured for the owner%s (no token: the queue discards)", which);
}

// The once-per-boot "settings storage is full" notice (raised by any failed NVS write
// and by the free-entry count dropping below the reserve; taken once per boot, and the
// web route keeps it once per episode - nimbus::sys::takeStorageNotice).
static void sendStorageNotice() {
  sendOwnerNotice(nimbus::net::OwnerNotice::Storage, [] { return nimbus::sys::takeStorageNotice(); },
                  nimbus::store::kStorageNoticeText, "");
}

// The once-per-episode "the file store is full" notice (agent::files::noteRefusal
// raises it). The photo path sends it at once, so it reaches the owner before that
// photo's reply; the poll loop sends one an assistant save raised. Lane FSCAP: the
// reclaim notice rides the same route - the owner should hear that a save only
// landed because older regenerable copies were evicted (same kind, its own text,
// so the web chat's once-per-day dedup treats it as its own notice).
static void sendFileStoreNotice() {
  sendOwnerNotice(nimbus::net::OwnerNotice::FileStore, [] { return agent::files::takeFullNotice(); },
                  nimbus::orch::kStoreFullNotice, " (file store)");
  sendOwnerNotice(nimbus::net::OwnerNotice::FileStore, [] { return agent::files::takeReclaimNotice(); },
                  nimbus::orch::kStoreReclaimNotice, " (file store reclaim)");
}

// ---- sendMessage ------------------------------------------------------------

// The sendMessage request, on a session just opened: false when not every byte was written. noinline: its buffers stand on
// the stack only after the handshake.
__attribute__((noinline)) static bool writeMessage(WiFiClientSecure& sc, const char* chatId, const char* text, bool htmlMode,
                                                   int64_t replyTo, const char* keyboard) {
  const nimbus::net::TgMessageForm form(chatId, htmlMode, replyTo, keyboard);
  if (!form.fits()) return false;

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  constexpr bool kKept = true;   // the next question goes over it
#else
  constexpr bool kKept = false;
#endif
  char req[256];
  snprintf(req, sizeof(req),
    "POST /bot%s/sendMessage HTTP/1.%d\r\n"
    "Host: " TG_HOST "\r\n"
    "Content-Type: application/x-www-form-urlencoded\r\n"
    "Content-Length: %u\r\n"
    "Connection: %s\r\n\r\n",
    g_token.c_str(), kKept ? 1 : 0, (unsigned)form.length(text), kKept ? "keep-alive" : "close");
  const size_t reqLen = strlen(req);
  return sc.print(req) == reqLen && form.write(sc, text);
}

// One raw sendMessage POST. htmlMode adds parse_mode=HTML (the text must then
// already BE converted HTML). replyTo > 0 adds reply_to_message_id (lane ECHO:
// the turn's progress line answers the owner's message, so it has context).
// Returns Telegram's ok verdict; `proved` gets what the POST proved (lane RB-TS1,
// tg_reply_drain.h): delivered, refused, not sent, or written with its answer lost.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-LAT4: over the link. THE RULE: a message is only ever the first thing on a connection just dialed (tg_link.h say(),
// which closes what is open first); then the session stays open for the next question. What was proved so far is told
// however this ends.
struct SendForm {
  bool html;
  const char* keyboard;   // lane E2-ASK2: the buttons under it, as JSON; none: null or ""
  SendForm(bool h, const char* k = nullptr) : html(h), keyboard(k) {}
};
static bool doSendMessageRaw(const char* chatId, const char* text, SendForm form, int64_t replyTo,
                             nimbus::net::TgSend& proved, nimbus::net::TgTry* tried = nullptr) {
  struct Told {
    nimbus::net::TgSend& proved;
    nimbus::net::TgTry* tried;
    nimbus::net::TgSendSeen seen;
    const char* body = nullptr;   // with a 429's retry_after (sendTgPartTried)
    ~Told() {
      proved = nimbus::net::classifyTgSend(seen);
      if (tried) *tried = nimbus::net::tgTryOf(seen, body);
    }
  } told{proved, tried, {}};
  nimbus::net::TgLink& link = theLink();
  link.say(told.seen, [&] { return writeMessage(g_pollSc, chatId, text, form.html, replyTo, form.keyboard); });
  if (!told.seen.connected) alog("telegram: send connect fail");
  if (char* resp = ensureApiResp()) {
    int n = 0;
    for (int got; n < 511 && (got = link.read((uint8_t*)resp + n, 511 - n)) > 0; n += got) {
    }
    resp[n] = 0;
    told.body = resp;
  }
  link.end();
  return nimbus::net::classifyTgSend(told.seen) == nimbus::net::TgSend::Ok;   // a 2xx status is the proof
}
#else
static bool doSendMessageRaw(const char* chatId, const char* text, bool htmlMode, int64_t replyTo,
                             nimbus::net::TgSend& proved, nimbus::net::TgTry* tried = nullptr) {
  nimbus::net::TgSendSeen seen;
  proved = nimbus::net::classifyTgSend(seen);
  if (tried) *tried = nimbus::net::tgTryOf(seen, nullptr);   // E2-PAR1: each POST starts with no status
  WiFiClientSecure sc;   // workConnect frees the single arena first (never 2 resident TLS sessions)
  if (!workConnect(sc)) { alog("telegram: send connect fail"); return false; }
  seen.connected = true;
  seen.wroteAll = writeMessage(sc, chatId, text, htmlMode, replyTo, nullptr);
  proved = nimbus::net::classifyTgSend(seen);
  if (!seen.wroteAll) { tlsClose(sc); return false; }   // a short request: Telegram took nothing

  uint32_t deadline = millis() + 10000;
  char line[MAX_LINE];
  readLine(sc, line, sizeof(line), deadline);   // status line
  seen.status = httpStatusCode(line);
  proved = nimbus::net::classifyTgSend(seen);
  if (tried) *tried = nimbus::net::tgTryOf(seen, nullptr);   // known as soon as the status line is read
  skipHeaders(sc, deadline);
  char* resp = ensureApiResp();
  if (!resp) { tlsClose(sc); return proved == nimbus::net::TgSend::Ok; }
  readBody(sc, resp, 512, deadline);
  tlsClose(sc);
  if (tried) *tried = nimbus::net::tgTryOf(seen, resp);   // E2-PAR1: with a 429's retry_after (sendTgPartTried)

  // A 2xx status is the proof; the body's "ok":true says the same when it was read.
  return proved == nimbus::net::TgSend::Ok;
}
#endif

// One Telegram message out, as the deliver function makes it (lane RB-Q1c,
// nimbus/orch/deliver_text.h): `part` is already deliverable text of at most one
// part, sent as parse_mode=HTML (the model writes markdown; tgHtml maps **bold** /
// *italic* / `code` / ``` / headings / links / bullet lines and escapes everything
// else). FALLBACK: if Telegram rejects the entities, the same part is resent plain.
// Formatting may degrade; the text never does. Nothing is removed from or added to
// the part here: the reply guard's sentence deletion at this seam is gone (v5.2.0).
// Lane RB-TS1: only a REFUSED HTML part is resent plain (nimbus::net::sendTgPart). A part
// that did not reach Telegram is not resent here (the queue's drain retries it later),
// and one whose answer was lost may already be in the chat, so it gets no plain copy.
static bool doSendMessageImpl(const char* chatId, const char* part, int64_t replyTo,
                              nimbus::net::TgSend* proved = nullptr, nimbus::net::TgTry* tried = nullptr) {
  const nimbus::orch::TelegramPart p = nimbus::orch::telegramPart(part ? part : "");
  const nimbus::net::TgSend r = nimbus::net::sendTgPart([&](bool html) {
    nimbus::net::TgSend one = nimbus::net::TgSend::NotSent;
    if (!html) alogf("telegram: html send rejected - resending plain to %s", chatId);
    doSendMessageRaw(chatId, html ? p.html.c_str() : p.plain.c_str(), html, replyTo, one, tried);
    return one;
  });
  if (proved) *proved = r;
  if (tried) tried->r = r;
  const bool ok = r == nimbus::net::TgSend::Ok;
  alogf("telegram: send %s to %s", ok ? "ok" : r == nimbus::net::TgSend::Unconfirmed ? "UNCONFIRMED (answer lost)" : "FAIL",
        chatId);
  return ok;
}

// Delivery only: the reply-queue drain calls this for parts send() already made.
static nimbus::net::TgTry doSendMessage(const char* chatId, const char* text) {
  nimbus::net::TgTry t;
  doSendMessageImpl(chatId, text, 0, nullptr, &t);
  return t;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-ASK2: a message of sendAsIs(). Plain from the first try: what it quotes came from elsewhere, and a formatted copy could
// show a link's name for its address.
__attribute__((noinline)) static nimbus::net::TgTry doSendAsIs(const PendingReply& r) {
  nimbus::net::TgTry t;
  nimbus::net::TgSend proved = nimbus::net::TgSend::NotSent;
  doSendMessageRaw(r.chatId, r.text, {false, nimbus::net::tgKeyboardJson(r.buttons).c_str()}, 0, proved, &t);
  t.r = proved;
  alogf("telegram: a message with %s to %s: %s", r.buttons.any() ? "buttons" : "no formatting", r.chatId,
        proved == nimbus::net::TgSend::Ok ? "ok" : "not confirmed");
  return t;
}

// What a tap is answered with (asks_device.cpp). Each goes over the kept session, and is asked again once when that had ended:
// done twice, each is done once. Poll task only.
static bool tapAsk(const char* what, const std::string& query, uint32_t waitMs) {
  if (!g_token.length() || query.empty()) return false;
  dropOtherTrust();
  const nimbus::net::LinkHead h =
      theLink().get("/bot", g_token.c_str(), what, query.c_str(), nimbus::net::LinkAsk{0, waitMs, /*hint=*/true});
  theLink().end();
  return h.status == 200;
}
__attribute__((noinline)) static bool writeEdit(const char* chatId, int64_t messageId, const char* text) {
  const nimbus::net::TgMessageForm form(chatId, false, 0, nullptr, messageId);
  char req[256];
  const int n = snprintf(req, sizeof(req),
    "POST /bot%s/editMessageText HTTP/1.1\r\n"
    "Host: " TG_HOST "\r\n"
    "Content-Type: application/x-www-form-urlencoded\r\n"
    "Content-Length: %u\r\n"
    "Connection: keep-alive\r\n\r\n",
    g_token.c_str(), (unsigned)form.length(text));
  return form.fits() && n > 0 && n < (int)sizeof(req) && g_pollSc.print(req) == (size_t)n && form.write(g_pollSc, text);
}
#endif

// A notice the poll task sends at once, bypassing the reply queue (the voice note path).
// Archived like every outbound send, and delivered as every reply is: the deliver
// function's parts, in order (a long voice transcript is several messages, not one that
// Telegram refuses). Stops at the first part that fails both ways.
static bool sendNow(const char* chatId, const char* text, int64_t replyTo = 0, nimbus::net::TgSend* proved = nullptr) {
  agent::tgarchive::onOutboundText(String(chatId), String(text ? text : ""), "direct");   // archive hook
  for (const std::string& part : nimbus::orch::telegramParts(text ? text : ""))
    if (!doSendMessageImpl(chatId, part.c_str(), replyTo, proved)) return false;
  return true;
}

// E2-NTC1: a device line sent here at once, then recorded in the conversation of the chat it went to (engine 2; on
// engine 1 the send alone). `outside`: it carries a name from outside the device (fenced).
static bool sendNowRecorded(const char* chatId, const String& text, bool outside = false) {
  // notice-route: sendNowRecorded: recorded below
  const bool ok = sendNow(chatId, text.c_str());
  if (ok) agent::notice::record(String(chatId), text, "", outside);
  return ok;
}

// ---- voice notes (LIVE-GATED + BENCH-BROKEN) --------------------------------
// Reject a Telegram file_id / file_path with chars outside [A-Za-z0-9._/-] so an
// unexpected value can't inject into the HTTP request line (CRLF / header inject).
static bool tgPathSafe(const char* s) {
  if (!s || !*s) return false;
  for (const char* p = s; *p; ++p) {
    char ch = *p;
    if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
          (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-' || ch == '/'))
      return false;
  }
  return true;
}

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
// TGINJECT media (test builds only): a "LOCAL_<path>" file id names a file already on
// the card, copied to the LittleFS staging file instead of downloaded. In a
// production build this is always false and the prefix means nothing.
static bool injectedLocal(const char* fileId, const char* lfsPath, size_t& total, size_t cap) {
#ifdef NIMBUS_TEST
  return agent::tgarchive::copyLocalInject(fileId, lfsPath, total, cap);
#else
  (void)fileId; (void)lfsPath; (void)total; (void)cap;
  return false;
#endif
}

// Step 1 of a voice note or file: resolve its download path via getFile (one retry
// on an empty answer). Connect: no TLS session (the caller stays silent, as before);
// NoPath: Telegram gave no usable path (the caller tells the sender).
enum class TgPath : uint8_t { Ok, Connect, NoPath };
static TgPath resolveFilePath(const char* fileId, char* filePath, size_t cap, const char* what) {
  filePath[0] = 0;
  for (int t = 0; t < 2; t++) {
    WiFiClientSecure sc;
    if (!workConnect(sc)) {
      alogf("telegram: %s getFile connect fail", what);
      return TgPath::Connect;
    }
    char req[256];
    snprintf(req, sizeof(req),
      "GET /bot%s/getFile?file_id=%s HTTP/1.0\r\n"
      "Host: " TG_HOST "\r\nConnection: close\r\n\r\n", g_token.c_str(), fileId);
    sc.print(req);
    uint32_t deadline = millis() + 12000;
    char line[MAX_LINE]; readLine(sc, line, sizeof(line), deadline);
    skipHeaders(sc, deadline);
    char* resp = ensureApiResp();
    if (!resp) { tlsClose(sc); break; }
    readBody(sc, resp, (int)kTgApiRespCap, deadline);
    tlsClose(sc);
    jsonStr(resp, "file_path", filePath, (int)cap);
    if (filePath[0] == 0) { vTaskDelay(pdMS_TO_TICKS(400)); continue; }
    break;
  }
  if (tgPathSafe(filePath)) return TgPath::Ok;
  alogf("telegram: %s file_path missing/unsafe - rejected", what);
  return TgPath::NoPath;
}

// Step 2: stream the file at `filePath` to `localPath` on LittleFS, up to `cap`
// bytes within `timeoutMs`. `total` counts what LANDED (a short write on a full or
// failing FS stops the copy rather than keeping a silently truncated file).
enum class TgDl : uint8_t { Done, Connect, Open, Write };
static TgDl downloadToLfs(const char* filePath, const char* localPath, size_t cap,
                          uint32_t timeoutMs, size_t& total) {
  total = 0;
  WiFiClientSecure sc;
  if (!workConnect(sc)) return TgDl::Connect;
  char req[320];
  snprintf(req, sizeof(req),
    "GET /file/bot%s/%s HTTP/1.0\r\n"
    "Host: " TG_HOST "\r\nConnection: close\r\n\r\n", g_token.c_str(), filePath);
  sc.print(req);
  uint32_t deadline = millis() + timeoutMs;
  char line[MAX_LINE]; readLine(sc, line, sizeof(line), deadline);
  skipHeaders(sc, deadline);
  File f = LittleFS.open(localPath, FILE_WRITE);
  if (!f) { tlsClose(sc); return TgDl::Open; }
  uint8_t buf[512];
  bool writeFail = false;
  while ((int32_t)(millis() - deadline) < 0 && total < cap) {
    if (sc.available()) {
      int r = sc.read(buf, sizeof(buf));
      if (r > 0) {
        if ((int)f.write(buf, r) != r) { writeFail = true; break; }
        total += r;
      }
    } else if (!sc.connected()) break;
    else { nimbus::pollwatch::beat("media download"); delay(2); }
  }
  f.close();
  tlsClose(sc);
  return writeFail ? TgDl::Write : TgDl::Done;
}

// A file copied from the card instead of downloaded: "" when it landed whole, else why.
static const char* localCopyVerdict(const char* localPath, size_t cap, size_t total) {
  if (total > 0 && total < cap) return "";
  LittleFS.remove(localPath);
  return total >= cap ? nimbus::orch::kMediaTooLarge : "download failed";
}

// Steps 1-2 of any inbound file: bring it to `localPath` on LittleFS (the staging
// file, deleted as soon as the durable copies exist), at most `cap` bytes. One
// download per Telegram file: when the archive already holds this very file (same
// update, same file id) it is copied from the card instead; a test build's
// "LOCAL_<path>" id reads a card file. Returns "" on success, else the plain reason it
// could not ("too large", "download failed", ...), which goes into the turn's label.
static const char* fetchToLfs(const MediaSlot& m, const char* localPath, size_t cap, size_t& total) {
  // LittleFS refuses to open a file for write in a nonexistent directory, and nothing
  // else creates /audio - on a fresh filesystem EVERY voice note died here with a
  // silent "voice fs open fail" (field bug, Board 3 2026-07-21).
  if (!LittleFS.exists("/audio")) LittleFS.mkdir("/audio");
  total = 0;
  const agent::tgarchive::InboundRef ref{m.chatId, m.updateId, m.date, m.fileId};
  if (agent::tgarchive::takeFromArchive(ref, localPath, cap, total) ||
      injectedLocal(m.fileId, localPath, total, cap))
    return localCopyVerdict(localPath, cap, total);
  char filePath[160];
  const TgPath fp = resolveFilePath(m.fileId, filePath, sizeof(filePath), "media");
  if (fp != TgPath::Ok) return "download failed";
  // One retry on a short download (voice notes: a long note came back as a short
  // partial transcript with no error anywhere, owner-hit 2026-07-22).
  for (int t = 0; t < 2; t++) {
    const TgDl d = downloadToLfs(filePath, localPath, cap, 60000, total);
    if (d == TgDl::Connect) return "download failed";
    if (d == TgDl::Open) return "storage hiccup";
    // Hitting the cap means the file was TRUNCATED, not finished. Telegram may omit
    // file_size, so the pre-check cannot always catch an oversized file - and storing a
    // torn JPEG durably, then failing to describe it, is the worst of both outcomes.
    if (d == TgDl::Write || total >= cap) {
      LittleFS.remove(localPath);
      return d == TgDl::Write ? "storage full" : nimbus::orch::kMediaTooLarge;
    }
    if (total >= 512) return "";
    vTaskDelay(pdMS_TO_TICKS(400));
  }
  if (total > 0) return "";
  LittleFS.remove(localPath);
  return "download failed";
}

#endif

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The most an item may have. A voice note: 1 MB (a cap of 64 KB silently kept only the first 8-30 s of opus audio).
constexpr size_t budgetOf(nimbus::tg::Attachment::Kind k) {
  return k == nimbus::tg::Attachment::Kind::Voice ? 1024 * 1024 : nimbus::tg::kPhotoBudget;
}

// The items of the held page, brought in while it waits (lane E2-LAT3); empty when no page is held.
static nimbus::net::ItemShelf& shelf() {
  static nimbus::net::ItemShelf s_shelf({[](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }, free});
  return s_shelf;
}
// False from a crash until a page has run whole: an item that crashes the device while it is brought in is then met inside
// its turn, where the storm guard counts it (nimbus/net/tg_dup_guard.h).
static bool s_bringAhead = true;

// An item its turn will ask for: of an allowed chat, not answered before, of a size it takes.
static bool worthBringing(const nimbus::tg::Update& u) {
  using Kind = nimbus::tg::Attachment::Kind;
  const Kind k = u.attachment.kind;
  if (!nimbus::net::turnCandidate(u) || !allowed(String(u.chatId.c_str())) ||
      seenIndex().seen(u.chatId, (uint64_t)u.updateId))
    return false;
  const bool taken = k == Kind::Voice ? g_stt != nullptr : (k == Kind::Photo || k == Kind::Document) && agent::memory::haveSd();
  return taken && u.attachment.fileSize < budgetOf(k);
}

// A download ahead ends when somebody else waits for this task, or after kAheadMaxMs: the turn fetches that item (review T7).
constexpr uint32_t kAheadMaxMs = 10000;
static uint32_t s_aheadSince = 0;
static bool aheadEnds() { return idleWaitEnds() || millis() - s_aheadSince > kAheadMaxMs; }

// One item a cycle, over the open link: the page is asked for again between two of them, so an album still grows.
__attribute__((noinline)) static void bringHeldItem(const std::vector<nimbus::tg::Update>& page) {
  s_moreToBring = false;
  if (!s_bringAhead || !g_token.length()) return;
  const nimbus::tg::Update* u = shelf().next(page, worthBringing);
  if (!u) return;
  s_aheadSince = millis();
  nimbus::net::TgItem item;
  (void)agent::tgarchive::fetchItem(u->attachment.fileId.c_str(), g_token, budgetOf(u->attachment.kind), item, aheadEnds);
  const long id = (long)u->updateId;
  shelf().put(u->updateId, item);
  // T8: with the next one already on the page there is nothing to pause for (never after one that did not come).
  s_moreToBring = item.data && shelf().next(page, worthBringing);
  alogf("telegram: media of update %ld fetched while its page is held (%u bytes, %u ms)", id, (unsigned)item.len,
        (unsigned)(millis() - s_aheadSince));
}

// One inbound item's bytes while it is processed: a block in PSRAM, brought in while its page was held, else downloaded
// now. Nothing of it is written to the internal flash. The block goes when the item is done with.
class StagedItem {
 public:
  explicit StagedItem(const char*) {}
  ~StagedItem() {
    if (!kept_ && item_.data) free(item_.data);
  }
  // Brings `m` in, at most `cap` bytes: "" or the plain reason it could not (it goes into the turn's label).
  const char* fetch(const MediaSlot& m, size_t cap) {
    if (shelf().take(m.updateId, item_)) return "";
    // In the turn nothing ends it but a device that stops (review T7): a slow link still brings the item whole.
    const auto got = agent::tgarchive::fetchItem(m.fileId, g_token, cap, item_, [] { return !g_running; });
    if (got == nimbus::net::ItemGot::Ok) return "";
    if (got == nimbus::net::ItemGot::NoMemory) return nimbus::orch::kMediaLowMemory;
    return got == nimbus::net::ItemGot::TooLarge ? nimbus::orch::kMediaTooLarge : "download failed";
  }
  // The same from the memory card: a stored file the web chat attached (lane E2-IN1).
  const char* load(const std::string& path, size_t cap) {
    agent::memory::Lock card;
    const char* why = "";
    item_.data = agent::vision::loadToPsram(path.c_str(), agent::memory::dataFs(), cap, item_.len, why);
    return item_.len > cap ? nimbus::orch::kMediaTooLarge : why;
  }
  size_t size() const { return item_.len; }
  agent::ItemBytes bytes() const { return agent::ItemBytes(item_.data, item_.len); }
  // The item in one block of at most `cap` bytes; null: `why`.
  uint8_t* block(size_t cap, size_t& len, const char*& why) {
    len = item_.len;
    if (len > cap) why = "too large";
    return why[0] ? nullptr : item_.data;
  }
  void keepBlock() { kept_ = true; }   // it belongs to the turn's photos now, and stays readable here

 private:
  nimbus::net::TgItem item_;
  bool                kept_ = false;
};
#else
// The earlier engine's: a staging file on LittleFS, read into a block for the head's image.
class StagedItem {
 public:
  explicit StagedItem(const char* lfsPath) : path_(lfsPath) {}
  ~StagedItem() {
    if (!kept_ && data_) free(data_);
    if (staged_) LittleFS.remove(path_);
  }
  const char* fetch(const MediaSlot& m, size_t cap) {
    const char* why = fetchToLfs(m, path_, cap, len_);
    staged_ = !why[0];
    return why;
  }
  size_t size() const { return len_; }
  agent::ItemBytes bytes() const { return agent::ItemBytes(path_); }
  uint8_t* block(size_t cap, size_t& len, const char*& why) {
    if (!data_) data_ = agent::vision::loadToPsram(path_, LittleFS, cap, dataLen_, why);
    len = dataLen_;
    return data_;
  }
  void keepBlock() { kept_ = true; }

 private:
  const char* path_;
  uint8_t*    data_ = nullptr;
  size_t      len_ = 0, dataLen_ = 0;
  bool        staged_ = false, kept_ = false;
};
#endif

// An item's content hash (the blob store's 16-hex FNV-1a digest): the
// label's ref, the blob sidecar's name and the files store's dedupe key.
static std::string hashItem(const agent::ItemBytes& item) {
  agent::ItemReader f(item);
  if (!f) return std::string();
  nimbus::orch::BlobHasher h;
  uint8_t buf[512];
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) h.update(buf, n);
  return h.hex();
}

// What the file store needs from the receive boundary: the item's bytes, its content
// hash and Telegram's file_unique_id (the files lane dedupes on them), and the name it
// is kept under: every stored attachment is named by its update id, so a photo can
// never replace an older one after a restart and two documents with the same name
// never overwrite each other.
struct InboundFile {
  const MediaSlot& slot;
  StagedItem& item;
  std::string hash;
  bool photo;
  bool image;   // R1: a photo, or a file in a format a head reads as an image
};

// What the file store did with an inbound item: kept it, refused it because the store
// is full (the owner is told once per episode, the head reads it as a fact), or did
// not keep it for another reason.
enum class Kept : uint8_t { Stored, Full, Failed };

__attribute__((noinline)) static Kept storeInbound(const InboundFile& in, const nimbus::orch::Principal& who) {
  char fname[96];
  if (in.photo || !in.slot.fileName[0])
    snprintf(fname, sizeof(fname), "%s-%ld.%s", in.photo ? "photo" : "file", (long)in.slot.updateId,
             in.photo ? "jpg" : "bin");
  else
    snprintf(fname, sizeof(fname), "%ld-%s", (long)in.slot.updateId, in.slot.fileName);
  // One project per sender keeps a chat's files together and readable at a glance in
  // the web UI. The hash and in.slot.fileUniqueId are the files store's dedupe keys.
  char proj[48];
  snprintf(proj, sizeof(proj), "chat-%s", in.slot.chatId);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!in.photo) {   // RB-TG1: a document is inbox/<update id>-<valid name>, the path its message shows.
    // No content hash: the files store would skip bytes it already holds under another name, and
    // the message names this path.
    snprintf(proj, sizeof(proj), "inbox");
    snprintf(fname, sizeof(fname), "%s", nimbus::net::inboxDocName((uint64_t)in.slot.updateId, in.slot.fileName).c_str());
    std::string derr;
    if (agent::files::saveStream(proj, fname, in.item.bytes(), derr, who.ns)) {
      s_storedPath = std::string(proj) + "/" + fname;
      return Kept::Stored;
    }
    alogf("telegram: attach store failed: %s", derr.c_str());
    if (!agent::files::noteRefusal(derr)) return Kept::Failed;
    sendFileStoreNotice();
    return Kept::Full;
  }
#endif
  std::string ferr;
  if (agent::files::saveStream(proj, fname, in.item.bytes(), ferr, who.ns, in.hash)) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    s_storedPath = std::string(proj) + "/" + fname;   // a copy of bytes already kept adds no entry: no effect
#endif
    return Kept::Stored;
  }
  alogf("telegram: attach store failed: %s", ferr.c_str());
  if (!agent::files::noteRefusal(ferr)) return Kept::Failed;
  sendFileStoreNotice();   // the episode's first refusal: queued before this turn's reply
  return Kept::Full;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// RB-TG1: store the item, then let its label name the inbox path only if the file is there (else
// the document's name, as engine 1 shows it). True when the file store is full.
static bool keepInbound(const InboundFile& in, const nimbus::orch::Principal& who, nimbus::orch::MediaLabel& label) {
  s_storedPath.clear();
  const Kept kept = storeInbound(in, who);
  if (kept == Kept::Stored && !s_storedPath.empty()) s_turnStored.push_back(s_storedPath);   // E2-FIX10
  if (label.cls == nimbus::orch::MediaClass::Stored && kept != Kept::Stored) label.detail = in.slot.fileName;
  return kept == Kept::Full;
}
#endif

static nimbus::orch::Principal senderOf(const char* chatId) {
  return nimbus::orch::principalForRole(
      std::string(chatId), orchestrator::roleOfChat(String(chatId)),
      [&] { nimbus::orch::Quota q;
            orchestrator::tenantQuotaOf(std::string(chatId), q); return q; }());
}

// Why a photo or document cannot be taken before it is fetched ("" when it can).
//
// SD-GATED, by the owner's decision: media on internal flash would compete with the
// firmware's own update slots for a 3.5 MB partition, and one phone photo can be a
// sixth of it. With no card the turn says so plainly instead of half-accepting a file
// the device cannot keep. The sender's storage limit is checked BEFORE the download
// (a quota enforced only after the bytes landed lets every first offender through);
// Telegram's size hint can read low, so the real size is checked again after.
static const char* refusalOf(const MediaSlot& m, const nimbus::orch::Principal& who) {
  if (!tgPathSafe(m.fileId)) return "unreadable file id";
  if (!agent::memory::haveSd()) return nimbus::orch::kMediaNoCard;
  if (m.size && m.size > nimbus::tg::kPhotoBudget) return nimbus::orch::kMediaTooLarge;
  if (files::wouldExceedQuota(who, m.size ? m.size : 1)) return nimbus::orch::kMediaOverQuota;
  return "";
}

// The same limit once the bytes are here and the real size and content are known: a copy
// this sender already keeps is not charged twice. `contentHash` is the file's blob hash.
static const char* refusalAfterFetch(const MediaSlot& m, const nimbus::orch::Principal& who, const StagedItem& item,
                                     std::string& contentHash) {
  contentHash = hashItem(item.bytes());
  if (files::holdsSameContent(m.chatId, contentHash, who.ns) || !files::wouldExceedQuota(who, item.size())) return "";
  return nimbus::orch::kMediaOverQuota;
}

static const nimbus::tg::Update* pageUpdate(int32_t id);

// The words the sender wrote just before media `mediaId` in bucket `turn`: the newest
// plain text of that bucket sent before it, not a forward ("" when none). 25 Oct:
// "Without the mac and cheese. Just the Sunday roast", then the plate with no caption,
// now one turn: the text is the photo's context, as a caption would be.
static String textBefore(size_t turn, int32_t mediaId) {
  const nimbus::tg::Update* best = nullptr;
  for (size_t m = 0; m < g_batch.messageCountAt(turn); ++m) {
    const int32_t id = g_batch.updateIdAt(turn, m);
    if (g_batch.kindAt(turn, m) != nimbus::orch::SegKind::Text || id >= mediaId) continue;
    const nimbus::tg::Update* u = pageUpdate(id);
    if (u && !u->forwarded && (!best || id > best->updateId)) best = u;
  }
  return best ? String(best->text.c_str()) : String();
}

// The vision call's caption context for photo k of n of a turn (the captioner reads it
// after "The sender wrote: "): the album's caption (the first one among its media), else
// the text sent just before the photo in the same turn, and the item's place in it, so
// every photo of an album is described with its caption.
static String visionContext(size_t turn, size_t k, size_t n) {
  String cap;
  for (size_t j = 0; j < n && !cap.length(); ++j) {
    const nimbus::tg::Update* u = pageUpdate(g_batch.mediaUpdateIdAt(turn, j));
    if (!u || !u->text.empty()) cap = g_batch.mediaCaptionAt(turn, j);   // not a forward's mark alone (review S6)
  }
  if (!cap.length()) cap = textBefore(turn, g_batch.mediaUpdateIdAt(turn, k));
  if (n <= 1) return cap;
  const String place = String("(photo ") + (unsigned)(k + 1) + " of " + (unsigned)n + " sent together)";
  return cap.length() ? cap + " " + place : place;
}

// The typing indicator while a turn's media are fetched: at most once per photo, and
// only kTypingGapMs or more after the last one (Telegram shows it for about 5 s; each
// is one short TLS session on this task, so an album never turns into a burst of them).
static constexpr uint32_t kTypingGapMs = 4000;
static_assert(nimbus::net::PeekGate::kRideMs + kTypingGapMs <= nimbus::net::PeekGate::kGapMs, "a peek rides on a typing");
static uint32_t s_lastTypingMs = 0;
static bool     s_typedOnce = false;
// "Typing" is a hint: an open session that stays silent this long is closed and not asked again (one that had ended is
// dialed anew, and a new one is waited for as long).
static constexpr uint32_t kHoldTypingWaitMs = 1500;

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Over the link, opened when it is not: what follows (a peek, the next poll) goes over it too.
static bool linkTyping(const char* chatId) {
  dropOtherTrust();
  const nimbus::net::LinkHead h = theLink().get("/bot", g_token.c_str(), "/sendChatAction?action=typing&chat_id=", chatId,
                                                nimbus::net::LinkAsk{0, kHoldTypingWaitMs, /*hint=*/true});
  theLink().end();
  s_typedOnce = true;
  s_lastTypingMs = millis();
  return h.status == 200;
}
#endif

static void maybeTyping(const char* chatId) {
  if (!g_token.length() || !chatId[0]) return;
  for (const char* p = chatId; *p; ++p)
    if (!((*p >= '0' && *p <= '9') || *p == '-')) return;   // a real Telegram chat id only
  const uint32_t now = millis();
  if (s_typedOnce && now - s_lastTypingMs < kTypingGapMs) return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  linkTyping(chatId);
#else
  char body[64];
  const int len = snprintf(body, sizeof(body), "chat_id=%s&action=typing", chatId);
  if (len <= 0 || len >= (int)sizeof(body)) return;   // never a Content-Length the body cannot meet
  s_typedOnce = true;
  s_lastTypingMs = now;
  WiFiClientSecure sc;
  if (!workConnect(sc)) return;
  char req[256];
  snprintf(req, sizeof(req),
           "POST /bot%s/sendChatAction HTTP/1.0\r\nHost: " TG_HOST "\r\n"
           "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %d\r\n"
           "Connection: close\r\n\r\n",
           g_token.c_str(), len);
  sc.print(req);
  sc.print(body);
  char line[MAX_LINE];
  readLine(sc, line, sizeof(line), millis() + 5000);
  tlsClose(sc);
#endif
}


// Photo or document k of n of turn `turn` (slot `slot`): fetched, hashed, handed to the
// archive (one download), described (a photo), kept in the file store and the episodic
// record, and returned as its segment text - the one label (media_label.h) and the
// description, or why there is none. Never a separate reply: a failure is part of the
// turn, so the assistant answers it with everything else the owner sent.
// The blob-hash dedupe of the paid description step (nimbus/net/tg_media_memo.h): a
// photo sent again with the same bytes and caption is described once. Allocated in
// PSRAM on first use (its strings ride PSRAM too), never a static.
static nimbus::net::MediaMemo* g_memo = nullptr;
static nimbus::net::MediaMemo* memo() {
  if (!g_memo) {
    void* p = heap_caps_malloc(sizeof(nimbus::net::MediaMemo), MALLOC_CAP_SPIRAM);
    if (p) g_memo = new (p) nimbus::net::MediaMemo();
  }
  return g_memo;
}

// Record photo k of n of the turn about to run in its ordered segment list.
static void noteTurnMedia(int slot, const nimbus::orch::MediaLabel& label, bool fetched) {
  MediaSlot& m = g_slots[slot];
  TurnMedia& t = m.media;
  t.k = label.k;
  t.n = label.n;
  t.photo = label.kind == nimbus::orch::MediaKind::Image;
  t.fetched = fetched;
  copyField(t.ref, sizeof t.ref, fetched ? label.ref : std::string());
  copyField(t.mime, sizeof t.mime, m.mime);
  t.sentAt = m.date;
  t.kept = false;   // set once its media row is stored
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (t.photo && fetched) notePhotoRef(m, label.ref);
#endif
  if (s_turnMedia < kMediaSlots) s_turnSlots[s_turnMedia++] = (int8_t)slot;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-ALB1 (list item 24): a picture that did not reach the head says so plainly, why, and what the person can do.
// Any other file over the size limit says the same of a file.
static_assert(nimbus::tg::kPhotoBudget == nimbus::orch::kImagePartBytes, "photoNotShown names the one limit of both");
static void notShown(nimbus::orch::MediaLabel& label, nimbus::orch::PhotoRefusal why, bool picture = true) {
  if (picture) label.kind = nimbus::orch::MediaKind::Image;
  label.cls = nimbus::orch::MediaClass::NotShown;
  label.detail = nimbus::orch::tx::photoNotShown(why, picture);
}
#endif

// The segment of an item that could not be taken or fetched (false: not fetched). The
// reason stays with the item for a reply that has nothing else to answer.
static bool failedSegment(nimbus::orch::MediaLabel& label, const char* why, int slot, std::string& seg) {
  label.cls = nimbus::orch::MediaClass::FetchFailed;
  label.detail = why;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  const std::string mime = g_slots[slot].mime;
  const bool picture =
      label.kind == nimbus::orch::MediaKind::Image || nimbus::orch::imagePartMime(mime)[0] || nimbus::orch::isHeic(mime);
  if (why == nimbus::orch::kMediaTooLarge) notShown(label, nimbus::orch::PhotoRefusal::TooLarge, picture);
#endif
  seg = nimbus::orch::mediaSegment(label);
  noteTurnMedia(slot, label, false);
  g_slots[slot].why = why;
  alogf("telegram: media %d/%d not taken (update %ld): %s", label.k, label.n, (long)g_slots[slot].updateId, why);
  return false;
}

// R1: photo k of n is kept for the head as an image: its bytes, one PSRAM block,
// are held for the turn, no caption call. Whatever head
// is configured: the host that serves each request decides whether it sees the pixels
// or reads a transcription (made only then), so a failover to a seeing host still
// gets the photo. False (the caption step reads it now) when the format is not one a
// head reads, an animated GIF, the turn's photo budget is spent, PSRAM is short, or
// the bench switched native input off.
// `refused`: why the photo itself cannot be shown (None: it is attached, or nothing about the photo forbids it).
static bool attachNative(const InboundFile& in, const String& ctx, nimbus::orch::MediaLabel& label,
                         nimbus::orch::PhotoRefusal& refused) {
  refused = nimbus::orch::PhotoRefusal::None;
  const char* mime = in.slot.mime[0] ? in.slot.mime : "image/jpeg";
  if (!agent::vision::native() || !nimbus::orch::imagePartMime(mime)[0]) return false;
  nimbus::orch::TurnImages* set = agent::vision::turnSet(true);
  if (set->items.size() >= nimbus::orch::kTurnImageMax) {
    refused = nimbus::orch::PhotoRefusal::TurnCount;
    return false;
  }
  size_t len = 0;
  const char* why = "";
  uint8_t* buf = in.item.block(nimbus::orch::kImagePartBytes, len, why);
  // The bytes decide, never the sender's declared type (admitImage sniffs them).
  const char* real = buf ? nimbus::orch::admitImage(*set, buf, len, why) : "";
  if (!*real) {
    if (buf) refused = nimbus::orch::imageRefusal(*set, buf, len);
    else if (len > nimbus::orch::kImagePartBytes) refused = nimbus::orch::PhotoRefusal::TooLarge;
    alogf("telegram: media %d/%d not attached (%s)", label.k, label.n, why);
    return false;
  }
  set->items.push_back(nimbus::orch::attachedImage(label, buf, len, real));
  in.item.keepBlock();
  set->items.back().context = ctx.c_str();   // a blind host's reading gets the sender's words
  label.cls = nimbus::orch::MediaClass::Attached;
  alogf("telegram: media %d/%d attached for the head (%u bytes)", label.k, label.n, (unsigned)len);
  return true;
}

// The fallback (R1): the caption step reads photo k of n (the provider walk, the one
// park, a typed failure). The same bytes and caption already read: no second call
// (L19-6: the content hash comes first). Returns the result's class for the label.
static void transcribeStaged(const InboundFile& in, const String& ctx, nimbus::orch::MediaLabel& label,
                             agent::vision::ReadFail& fail) {
  const MediaSlot& m = in.slot;
  fail = agent::vision::ReadFail::None;
  std::string known;
  nimbus::net::MediaMemo* mm = memo();
  if (mm && mm->find(m.chatId, in.hash, ctx.c_str(), known)) {
    alogf("telegram: media %d/%d read before (same photo and caption): no second call", label.k, label.n);
    label.cls = nimbus::orch::MediaClass::Transcribed;
    label.detail = known;
    return;
  }
  size_t len = 0;
  const char* why = "";
  uint8_t* buf = in.item.block(nimbus::orch::kImagePartBytes, len, why);
  if (!buf) {
    fail = strcmp(why, "too large") == 0 ? agent::vision::ReadFail::TooLarge : agent::vision::ReadFail::LowMemory;
    label.cls = nimbus::orch::MediaClass::NotRead;
    label.detail = why;
    return;
  }
  const char* real = nimbus::orch::sniffImageMime(buf, len);   // the bytes decide the type
  if (!*real) {
    fail = agent::vision::ReadFail::Unsupported;
    label.cls = nimbus::orch::MediaClass::NotRead;
    label.detail = "not a photo format the device reads";
    return;
  }
  alogf("telegram: media %d/%d describing", label.k, label.n);
  closePollSocket();   // the reading model's host is dialed next
  const agent::vision::CaptionResult r = agent::vision::read(buf, len, real, ctx);
  if (!r.text.empty()) {
    if (mm) mm->put(m.chatId, in.hash, ctx.c_str(), r.text);
    label.cls = nimbus::orch::MediaClass::Transcribed;
    label.detail = r.text;
    label.by = r.provider;
    return;
  }
  fail = r.fail;
  label.cls = nimbus::orch::MediaClass::NotRead;
  label.detail = agent::vision::notReadWords(r, agent::orchestrator::otherChat(m.chatId));   // a refusal: kept, read again later
}

// Steps 3-5 once the file is staged: the label's ref (the content hash), the archive's
// copy (one download), then the photo to the head as an image (R1), else its
// transcription or the typed reason it has none; a document keeps its name.
static void archiveNow(const MediaSlot& m, const agent::ItemBytes& item);
static void describePicture(const InboundFile& in, size_t turn, size_t k, size_t n, nimbus::orch::MediaLabel& label,
                            agent::vision::ReadFail& fail);
__attribute__((noinline)) static void describeStaged(const InboundFile& in, size_t turn, size_t k, size_t n, nimbus::orch::MediaLabel& label,
                           agent::vision::ReadFail& fail) {
  const MediaSlot& m = in.slot;
  label.ref = in.hash;
  fail = agent::vision::ReadFail::None;
  archiveNow(m, in.item.bytes());
  if (!in.image) {
    if (nimbus::orch::isHeic(m.mime)) {   // no provider reads HEIC: the sender can resend it
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      notShown(label, nimbus::orch::PhotoRefusal::NotImage);
#else
      label.kind = nimbus::orch::MediaKind::Image;
      label.cls = nimbus::orch::MediaClass::NotRead;
      label.detail = "HEIC format; ask for it sent as a photo";
#endif
      fail = agent::vision::ReadFail::Unsupported;
      return;
    }
    label.cls = nimbus::orch::MediaClass::Stored;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    label.detail = nimbus::net::receivedDocument((uint64_t)m.updateId, m.fileName, m.mime);
#else
    label.detail = m.fileName;
#endif
    return;
  }
  describePicture(in, turn, k, n, label, fail);
}

static void describePicture(const InboundFile& in, size_t turn, size_t k, size_t n, nimbus::orch::MediaLabel& label,
                            agent::vision::ReadFail& fail) {
  label.kind = nimbus::orch::MediaKind::Image;
  const String ctx = visionContext(turn, k, n);
  nimbus::orch::PhotoRefusal refused;
  if (attachNative(in, ctx, label, refused)) return;
  transcribeStaged(in, ctx, label, fail);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (label.cls == nimbus::orch::MediaClass::NotRead && refused != nimbus::orch::PhotoRefusal::None) notShown(label, refused);
#endif
}

// The photo's stored row (R1): a photo kept for the head is stored as kept (for
// image.look) and its turn's end settles the row (the head's note, "seen", or a blind
// host's reading) before it is ever sent as history; any other item's row is its
// segment.
static std::string rowSegment(const nimbus::orch::MediaLabel& label) {
  nimbus::orch::MediaLabel row = label;
  if (row.cls == nimbus::orch::MediaClass::Attached) row.cls = nimbus::orch::MediaClass::Pending;
  return nimbus::orch::mediaSegment(row);
}

// The row beside the turn's own. E2-SML2 Y1: a forwarded file's holds its name, somebody else's words too (an image's
// names none).
static std::string storedRow(const MediaSlot& m, const nimbus::orch::MediaLabel& label, bool image) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (m.forwarded && !image) return agent::plain::forwardedAsData(m.forwardedFrom, rowSegment(label));
#else
  (void)m, (void)image;
#endif
  return rowSegment(label);
}

// Queue the re-read of a photo the caption step could not read at intake, once a
// provider is open again (a refusal, a closed provider or no answer). A photo kept for
// the head is never queued: no caption call is made for a photo the head sees.
static void queueReread(const MediaSlot& m, const nimbus::orch::MediaLabel& label, agent::vision::ReadFail fail,
                        const String& ctx, size_t len, const char* ext) {
  if (!agent::vision::rereadLater(fail)) return;
  agent::vision::PendingRecord r;
  r.chatId = m.chatId;
  r.ref = nimbus::orch::workingCopy(label.ref);
  r.mime = m.mime[0] ? m.mime : "image/jpeg";
  nimbus::orch::MediaLabel bracket = label;   // the bracket alone, from the one formatter
  bracket.cls = nimbus::orch::MediaClass::Pending;
  const std::string seg = nimbus::orch::mediaSegment(bracket);
  r.tag = nimbus::orch::workingCopy(seg.substr(0, seg.find(']') + 1));
  r.context = ctx.c_str();
  r.ext = ext;
  r.len = len;
  agent::vision::recordQueue().push(r);
}

// "Typing" around a photo's download. The earlier engine: on a connection of its own before it. The new one: over the
// session that is open anyway, or none (lane E2-LAT3).
static void holdTyping(const std::string& chat);
static void beforeFetch(const MediaSlot& m, bool photo) {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  if (photo) maybeTyping(m.chatId);
  closePollSocket();
#else
  (void)m, (void)photo;
#endif
}
static void afterFetch(const MediaSlot& m, bool photo) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (photo && (!s_typedOnce || millis() - s_lastTypingMs >= kTypingGapMs)) holdTyping(m.chatId);
#else
  (void)m, (void)photo;
#endif
}

// The archive's copy of an item. The earlier engine's: from its staging file, before the turn. The new one's: after the
// reply, from the chat's own copy (`hash` names it in /mem/blobs), so a photo is written to the card once less before it.
static void archiveNow(const MediaSlot& m, const agent::ItemBytes& item) {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  agent::tgarchive::adoptInbound({m.chatId, m.updateId, m.date, m.fileId}, item);
#else
  (void)m, (void)item;
#endif
}
static void archiveLater(const MediaSlot& m, const std::string& hash, const char* ext, size_t len) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!hash.empty())
    agent::tgarchive::copyLater(m.updateId, m.fileId, nimbus::orch::blobPath("/mem/blobs", hash, ext), len);
#else
  (void)m, (void)hash, (void)ext, (void)len;
#endif
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static nimbus::tg::Attachment::Kind kindOf(const MediaSlot& m) { return (nimbus::tg::Attachment::Kind)m.kind; }
static bool isTold(const MediaSlot& m) { return nimbus::tg::kindRow(kindOf(m)).board == nimbus::tg::Arrives::Told; }

// E2-IN1: item k of n is of a kind the assistant does not read: nothing is fetched, its segment says what came. The first
// such item of the message speaks for all of them to the person: one line, whatever the album holds.
__attribute__((noinline)) static void toldMedia(size_t turn, size_t k, size_t n, const MediaSlot& m, std::string& seg) {
  seg = nimbus::tg::toldItem(kindOf(m), (int)k + 1, (int)n, sentAtOf(m.date));
  std::vector<nimbus::tg::Attachment::Kind> kinds;
  for (size_t j = 0; j < n; ++j) {
    const MediaSlot& other = g_slots[g_batch.mediaSlotAt(turn, j)];
    if (!isTold(other)) continue;
    if (kinds.empty() && j != k) return;
    kinds.push_back(kindOf(other));
  }
  sendNowRecorded(m.chatId, nimbus::tg::notReadLine(nimbus::tg::Side::Board, kinds).c_str());
}
#endif

static bool processMedia(size_t turn, size_t k, size_t n, int slot, std::string& seg) {
  const MediaSlot& m = g_slots[slot];
  const bool photo = m.kind == (uint8_t)nimbus::tg::Attachment::Kind::Photo;
  const char* const ext = photo ? "jpg" : "bin";
  nimbus::orch::MediaLabel label;
  label.kind = photo ? nimbus::orch::MediaKind::Image : nimbus::orch::MediaKind::File;
  label.k = (int)k + 1;
  label.n = (int)n;
  label.sentAt = sentAtOf(m.date);
  const nimbus::orch::Principal who = senderOf(m.chatId);
  const char* why = refusalOf(m, who);
  if (why[0]) return failedSegment(label, why, slot, seg);
  beforeFetch(m, photo);
  nimbus::heapwatch::Scope downloading(nimbus::heapwatch::kTgDownload);
  StagedItem item("/audio/tgattach.bin");
  alogf("telegram: media %d/%d fetch start (update %ld)", label.k, label.n, (long)m.updateId);
  why = item.fetch(m, nimbus::tg::kPhotoBudget);
  std::string contentHash;
  if (!why[0]) why = refusalAfterFetch(m, who, item, contentHash);
  if (why[0]) return failedSegment(label, why, slot, seg);
  alogf("telegram: attachment downloaded %u bytes", (unsigned)item.size());
  downloading.end();
  afterFetch(m, photo);
  const bool image = photo || nimbus::orch::imagePartMime(m.mime)[0];
  const InboundFile in{m, item, contentHash, photo, image};
  agent::vision::ReadFail fail;
  describeStaged(in, turn, k, n, label, fail);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  const bool full = keepInbound(in, who, label);   // RB-TG1: stored before its label names the path
#endif
  seg = nimbus::orch::mediaSegment(label);
  const std::string row = storedRow(m, label, image);
  noteTurnMedia(slot, label, true);
  // Store it through the FILE STORE: that is what makes it count against the sender's
  // storage limit, and a photo someone sent shows up in Memory & Files like any other
  // file. The episodic row is what the MODEL reads later, stamped with the original
  // send time; the blob sidecar is what it can be re-shown from.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  const bool full = storeInbound(in, who) == Kept::Full;
#endif
  g_slots[slot].media.kept = agent::memory::captureMediaFile(
      m.chatId, "user", photo ? nimbus::orch::MsgKind::Image : nimbus::orch::MsgKind::File,
      String(row.c_str()), item.bytes(), ext, m.date);
  if (g_slots[slot].media.kept) archiveLater(m, contentHash, ext, item.size());
  if (g_slots[slot].media.kept && image)
    queueReread(m, label, fail, visionContext(turn, k, n), item.size(), ext);
  // The full store as a fact the owner already has, in this turn's text only (the
  // stored row and the history keep the label): the head answers the photo instead
  // of explaining the store again.
  if (full) seg += nimbus::orch::storeFullFact(photo, g_slots[slot].media.kept);
  return true;
}

// Every photo, path and ref the turn about to run (or just over) brought.
static void dropTurnMedia() {
  s_turnMedia = 0;
  s_voiceRef[0] = 0;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  s_turnStored.clear();
#endif
  agent::vision::dropTurnSet();
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// ---- a message of the web chat that is a turn of its own (lane E2-IN1) ----------------------------------------------

// File k of n a web message brings. A picture goes the way of a photo from Telegram: to the head as an image, its row kept
// for image.look. The page's own copy of it leaves Files once the row holds it. Any other file is a line with its path.
__attribute__((noinline)) static std::string chatFile(const nimbus::orch::ChatAttachment& f, size_t k, size_t n, int slot,
                                                      size_t words) {
  MediaSlot& m = g_slots[slot];
  std::string seg;
  nimbus::orch::MediaLabel label;
  label.kind = f.picture ? nimbus::orch::MediaKind::Image : nimbus::orch::MediaKind::File;
  label.k = (int)k + 1;
  label.n = (int)n;
  label.words = words;
  const std::string path = agent::files::absPath(f.project, f.name);
  if (path.empty()) return (void)failedSegment(label, "it is not in the file store any more", slot, seg), seg;
  if (!f.picture) {
    label.cls = nimbus::orch::MediaClass::Stored;
    label.detail = nimbus::net::documentDetail(f.path(), std::string_view());
    s_turnStored.push_back(f.path());
    return nimbus::orch::mediaSegment(label);
  }
  StagedItem item("");
  const char* why = item.load(path, nimbus::tg::kPhotoBudget);
  if (why[0]) return (void)failedSegment(label, why, slot, seg), seg;
  const InboundFile in{m, item, hashItem(item.bytes()), true, true};
  label.ref = in.hash;
  agent::vision::ReadFail fail = agent::vision::ReadFail::None;
  describePicture(in, 0, k, n, label, fail);
  noteTurnMedia(slot, label, true);
  m.media.kept = agent::memory::captureMediaFile(m.chatId, "user", nimbus::orch::MsgKind::Image,
                                                 String(rowSegment(label).c_str()), item.bytes(), "bin", m.date);
  if (m.media.kept) queueReread(m, label, fail, visionContext(0, k, n), item.size(), "bin");
  if (m.media.kept && f.passing()) agent::files::removeFile(f.project, f.name);
  else s_turnStored.push_back(f.path());
  return nimbus::orch::mediaSegment(label);
}

// The text of a web message with files: one media message a file, the words after the first (as a hosted turn has it).
// Null slots (no PSRAM): the words alone.
__attribute__((noinline)) static String withChatFiles(const InboundMsg& im, const char* words) {
  const std::vector<nimbus::orch::ChatAttachment> files = nimbus::orch::chatAttachments(im.files);
  if (files.empty() || !ensureSlots()) return String(words);
  freeSlots();
  g_batch.clear();
  for (size_t k = 0; k < files.size(); ++k) {
    MediaSlot& m = g_slots[k];
    memset(&m, 0, sizeof m);
    copyField(m.chatId, sizeof m.chatId, im.chatId);
    m.kind = (uint8_t)(files[k].picture ? nimbus::tg::Attachment::Kind::Photo : nimbus::tg::Attachment::Kind::Document);
    m.date = (int64_t)time(nullptr);
    m.used = true;
    g_batch.addMedia(im.chatId, im.from, std::string(), (int)k);
  }
  g_batch.setMediaCaption(0, 0, words);
  const size_t stored = nimbus::orch::tx::storedBytes(words);
  for (size_t k = 0; k < files.size(); ++k) {
    nimbus::pollwatch::beat("web files");
    g_batch.setMediaText(0, k, chatFile(files[k], k, files.size(), (int)k, stored));
  }
  return String(g_batch.render(0).c_str());
}

// Whether `im` was such a message; its turn has run then, and its copies are freed.
__attribute__((noinline)) static bool ranAlone(InboundMsg& im) {
  if (!im.whole && !im.files) return false;
  dropTurnMedia();
  const char* words = im.whole ? im.whole : im.text;
  const String text = im.files ? withChatFiles(im, words) : String(words);
  const String from(im.from[0] ? im.from : im.chatId), chat(im.chatId);
  freeOwned(im);
  g_batch.clear();
  s_filesChat = chat;
  agent::vision::offerTurnSet(chat, text);
  g_cb(from, chat, text);
  s_filesChat = String();
  dropTurnMedia();
  freeSlots();
  agent::vision::endPage();
  return true;
}
#endif

static bool intakeItem(size_t turn, size_t k, size_t n, int slot, std::string& seg) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (isTold(g_slots[slot])) return toldMedia(turn, k, n, g_slots[slot], seg), false;
#endif
  return processMedia(turn, k, n, slot, seg);
}

// A turn of failed media only (no text, no caption, nothing fetched): one plain reply
// to the sender with the reason and the next step, instead of a paid turn.
static void mediaFailed(const char* chatId, size_t count) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!s_turnMedia) return;   // E2-IN1: nothing failed: all of it is of a kind nobody reads here, and its line is out
  count = s_turnMedia;
#endif
  const char* why = "";
  for (size_t i = 0; i < s_turnMedia && !why[0]; ++i) why = g_slots[s_turnSlots[i]].why ? g_slots[s_turnSlots[i]].why : "";
  sendNowRecorded(chatId, String(nimbus::orch::mediaRefusedReply(why, count > 1).c_str()));
}

// An item the poison guard skips (fetching or describing it crashed the device twice):
// its label says so, and the turn runs with everything else that was sent.
static void skipMedia(size_t k, size_t n, int slot, std::string& seg) {
  const MediaSlot& m = g_slots[slot];
  nimbus::orch::MediaLabel label;
  label.kind = m.kind == (uint8_t)nimbus::tg::Attachment::Kind::Photo ? nimbus::orch::MediaKind::Image
                                                                       : nimbus::orch::MediaKind::File;
  label.k = (int)k + 1;
  label.n = (int)n;
  label.sentAt = sentAtOf(m.date);
  failedSegment(label, "it made the device restart twice", slot, seg);
}

// Whether a chat may still write after a wait of seconds, up to a minute (a download, a transcription): one that was
// removed on the web page meanwhile is told nothing more, not even its own words. New engine only (lane E2-TLS1).
static bool mayStillWrite(const char* chatId) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  takeAccess();
  if (allowed(chatId)) return true;
  alog("telegram: a chat lost its access while its voice note was taken in: nothing more is sent to it");
  return false;
#else
  (void)chatId;
  return true;
#endif
}

// Why nobody can listen to a voice note now, for its sender, before anything of it is downloaded; nullptr: somebody can.
// The state is asked by the new engine only (lane E2-ABL1).
static const char* notHeard() {
  static constexpr char kNotSetUp[] = "Voice messages aren't set up on this device. Send a text message instead.";
  if (!g_stt) return kNotSetUp;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  using nimbus::orch::AbilityState;
  switch (ability::state(nimbus::orch::Ability::VoiceIn)) {
    case AbilityState::Off: return "Listening is off. Turn it on under Assistant > Abilities, or send a text message instead.";
    case AbilityState::NoKey: return kNotSetUp;
    case AbilityState::NotOffered: return "This device can't listen to voice messages yet. Send a text message instead.";
    case AbilityState::Paused: return nimbus::voice::kNoteNotNow;
    default: break;
  }
#endif
  return nullptr;
}

// A voice note's turn text: downloaded (one download, shared with the archive),
// transcribed, kept, and echoed. False when it already told the sender why there is
// no transcript (no speech provider, a failed download, an empty note) or its chat was
// removed meanwhile: no turn runs.
static bool processVoice(int slot, std::string& transcript) {
  const MediaSlot& v = g_slots[slot];
  if (!tgPathSafe(v.fileId)) { alog("telegram: voice file_id unsafe - rejected"); return false; }
  // While nobody can listen, voice is unusable here: answer with a nudge to send text
  // and skip the download entirely.
  if (const char* why = notHeard()) {
    sendNowRecorded(v.chatId, why);
    return false;
  }
  if (v.size > nimbus::voice::kNoteBytesMax) {   // Telegram's own figure: told before anything is downloaded (lane E2-IN1)
    sendNowRecorded(v.chatId, nimbus::voice::noteNotReceived(nimbus::orch::kMediaTooLarge).c_str());
    return false;
  }
  beforeFetch(v, false);
  nimbus::heapwatch::Scope downloading(nimbus::heapwatch::kTgDownload);
  StagedItem note("/audio/tgvoice.ogg");   // privacy: gone with this function, wherever it was
  // 1 MB: the old 64 KB cap silently kept only the first 8-30 s of opus audio.
  const char* why = note.fetch(v, nimbus::voice::kNoteBytesMax);   // as budgetOf(Voice)
  if (why[0]) {
    alogf("telegram: voice note not fetched: %s", why);
    if (!mayStillWrite(v.chatId)) return false;
    sendNowRecorded(v.chatId, nimbus::voice::noteNotReceived(why).c_str());
    return false;
  }
  alogf("telegram: voice downloaded %u bytes", (unsigned)note.size());
  downloading.end();
  if (!mayStillWrite(v.chatId)) return false;   // review L9: not transcribed (paid) and not kept either
  archiveNow(v, note.bytes());
  closePollSocket();   // the speech provider is dialed next
  nimbus::voice::SttResult heard = g_stt(note.bytes(), "audio/ogg");
  if (nimbus::voice::noteTryAgain(heard)) {   // one retry: STT flakes are usually a transient TLS/provider hiccup (owner
    vTaskDelay(pdMS_TO_TICKS(1200));          // R5c: never silently ignore voice); never after a refusal (lane E2-IN1)
    heard = g_stt(note.bytes(), "audio/ogg");
  }
  const String text(heard.text.c_str());   // filled only by an answer (stt_result.h)
  // Durable audit copy of the inbound voice note -> /mem/blobs on the SD card, BEFORE
  // the privacy-delete of the working copy (docs/orchestrator-storage.md
  // section 4). SD-gated no-op: with no card, nothing is retained. histV2 and engine 2: the
  // transcript is what the sender said, so it lives in the turn's owner row and the
  // audio row keeps the blob only (stored once); the turn names it by its ref.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  const bool histV2 = agent::history::v2Enabled();
#else
  const bool histV2 = true;   // E2-SML2 Y1: a forwarded note's bare words must not stand in a row of their own
#endif
  std::string ref;
  agent::memory::captureMediaFile(v.chatId, "user", nimbus::orch::MsgKind::Audio,
                                  histV2 ? String() : text, note.bytes(), "ogg", v.date, &ref);
  copyField(s_voiceRef, sizeof s_voiceRef, ref);
  archiveLater(v, ref, "ogg", note.size());
  if (!mayStillWrite(v.chatId)) return false;
  if (text.length() == 0) {
    sendNowRecorded(v.chatId, nimbus::voice::noteNotHeard(heard, ownerChat() == v.chatId).c_str());
    return false;
  }
  alogf("telegram: voice -> \"%.40s\"", text.c_str());
  // notice-route: the echo of the person's own words, which the turn stores as his message
  sendNow(v.chatId, (String("\xF0\x9F\x8E\xA4 ") + text).c_str());   // echo what was heard
  transcript = text.c_str();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (v.forwarded) transcript = agent::plain::forwardedAsData(v.forwardedFrom, transcript);   // E2-SML2 W1
  if (const nimbus::tg::Update* u = pageUpdate(v.updateId))   // E2-IN1: what the note replies to
    transcript = agent::plain::beforeReply(*u, repliedPhoto(*u)) + transcript;
#endif
  return true;
}

// One plain owner notice from the storm breakers, on this task's own outbound path.
// The ceiling-notice wording (the guard split keeps each kind's text in its own lane).
// When the hourly ceiling lets replies resume: "until 14:05", or "for about N minutes"
// before the clock is set.
static String ceilingWhen(const nimbus::net::TgNotice& n) {
  char when[32] = "";
  const time_t at = (time_t)n.resumeAt;
  if (time(nullptr) >= kClockSet) {
    struct tm tm = {};
    localtime_r(&at, &tm);
    strftime(when, sizeof(when), "until %H:%M", &tm);
  } else {
    const uint32_t mins = (n.resumeAt > deviceEpoch() ? n.resumeAt - deviceEpoch() : 0) / 60 + 1;
    snprintf(when, sizeof(when), "for about %u minutes", (unsigned)mins);
  }
  return String(when);
}

static String guardCeilingText(const nimbus::net::TgNotice& n) {
  const String when = ceilingWhen(n);
  if (n.owner)
    return String("Lots of messages this hour, so replies pause ") + when + " to keep costs down (the limit is " +
           (unsigned)nimbus::net::kInboundTurnsPerHour + " an hour). Send anything important again after that.";
  return String("Other people have sent a lot this hour, so replies to them pause ") + when + " (the limit is " +
         (unsigned)nimbus::net::kInboundTurnsPerHour + " an hour). Your own messages still get answers.";
}

// The hourly-ceiling wording for the web chat (no Telegram owner: every Telegram chat is
// one of "the others", and the web chat itself is not limited).
static String guardCeilingWebText(const nimbus::net::TgNotice& n) {
  return String("Lots of Telegram messages this hour, so Telegram replies pause ") + ceilingWhen(n) + " (the limit is " +
         (unsigned)nimbus::net::kInboundTurnsPerHour + " an hour). The web chat still works.";
}

// The poison-notice wording: what the device skipped after two crash restarts (no blame on
// the message; the web chat's reader did not send it, so that wording never says "you").
static String guardPoisonText(const nimbus::net::TgNotice& n, bool web) {
  if (web && n.items == 1)
    return "Something went wrong while handling the last Telegram message, so the device skipped it to keep "
           "working. (ref M04)";
  if (web)
    return String("Something went wrong while handling the last ") + n.items +
           " Telegram messages, so the device skipped them to keep working. (ref M04)";
  if (n.items == 1)
    return "Something went wrong while handling your last message, so the device skipped it to keep working. "
           "Try sending it again in smaller parts or as plain text. (ref M04)";
  return String("Something went wrong while handling your last ") + n.items +
         " messages, so the device skipped them to keep working. Try sending them again in smaller parts or as "
         "plain text. (ref M04)";
}

// A guard notice's words for its route.
static String guardText(const nimbus::net::TgNotice& n, bool web) {
  if (n.kind == nimbus::net::TgNotice::Kind::Ceiling) return web ? guardCeilingWebText(n) : guardCeilingText(n);
  return guardPoisonText(n, web);
}

// A guard notice's kind, as the log names it (the storm grading reads these words).
static const char* guardKindName(nimbus::net::TgNotice::Kind k) {
  switch (k) {
    case nimbus::net::TgNotice::Kind::Duplicate: return "duplicate";
    case nimbus::net::TgNotice::Kind::Ceiling: return "ceiling";
    case nimbus::net::TgNotice::Kind::Poison: break;
  }
  return "poison";
}

static void sendGuardNotice(const nimbus::net::TgNotice& n) {
  const char* kind = guardKindName(n.kind);
  // The copy pass of 15 Dec 2026: a repeat the guard skipped (the same message twice, or a
  // replay of one already answered) is handled, so the person is told nothing; the log keeps it.
  if (n.kind == nimbus::net::TgNotice::Kind::Duplicate) {
    alogf("telegram: guard skipped a repeat (%s), no notice",
          n.verdict == nimbus::net::DupVerdict::Replay ? "replay" : "duplicate");
    return;
  }
  const nimbus::net::NoticeRoute r = noticeRoute(nimbus::net::OwnerNotice::Guard);
  const Routed routed = routeNotice(r, noticeText(guardText(n, !r.telegram)));
  if (routed == Routed::Dropped)
    alogf("telegram: guard notice (%s) dropped: reply queue full", kind);
  else if (routed == Routed::Web)
    alogf("telegram: guard notice (%s) captured for the web chat (no Telegram owner)", kind);
  else if (enabled())
    alogf("telegram: guard notice (%s) queued for the owner", kind);
  else
    alogf("telegram: guard notice (%s) captured for the owner (no token: the queue discards)", kind);
}

// The running image's id for the guard record: a record written by another build
// (its RTC layout may differ) is rebuilt, never read.
static uint32_t guardBuildId() {
  const esp_app_desc_t* d = esp_app_get_description();
  return nimbus::sys::crc32(d->app_elf_sha256, sizeof(d->app_elf_sha256));
}

static void publishGuard() {
  const nimbus::net::TgGuard::Counts c = g_guard.counts();
  g_pubDupDrops = c.dupDrops;
  g_pubCeilingDrops = c.ceilingDrops;
  g_pubPoisonAcks = c.poisonAcks;
  g_pubTries = c.tries;
  g_pubBooted = true;
}

// The storm breakers' record (RTC memory), read once per boot in begin(), before the
// poll task exists, and published at once: kept across a restart, a panic, the
// watchdogs, a brownout (a crash counts a try against work it cut short), a deep-sleep
// wake and a USB reset; rebuilt after a power-on, from another build, or when neither
// copy reads as intact. Once per boot: a second begin() must not count a crash twice.
static void bootGuard() {
  if (g_pubBooted) return;
  const bool kept = g_guard.boot(nimbus::net::bootKindOf(g_resetReason), guardBuildId());
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  s_bringAhead = nimbus::net::bootKindOf(g_resetReason) != nimbus::net::BootKind::Crash;
#endif
  g_pubKept = kept;
  publishGuard();
  alogf("telegram: storm guard %s (reset %d, page tries %u, duplicates %u)", kept ? "kept" : "fresh",
        g_resetReason, (unsigned)g_guard.tries(), (unsigned)g_guard.dupDrops());
}

static void noteHistory(const nimbus::orch::PsString& text);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static String ownerIntake(const std::string& chat, const nimbus::orch::PsString& text);
static void noteTaken();
#endif

// The typing indicator while a plain text is held (tg_settle.h HoldTyping: at its first
// sight, again when Telegram's action lapses), sent on the open keep-alive poll socket:
// no handshake, still one TLS session. Best effort and bounded: skipped with no token, no
// open socket (a handshake for a hint is not worth it) or a chat that is not a real,
// allowed Telegram chat (the text's own chat sees it, nobody else); a socket that stays silent
// for kHoldTypingWaitMs is closed (the next poll reconnects), so a slow moment of Telegram
// never holds the poll task longer than that. On the new engine a socket the server had ended
// is dialed anew at once, as the next poll would.

static bool realChatId(const std::string& chat) {
  if (chat.empty()) return false;
  for (const char c : chat)
    if (!((c >= '0' && c <= '9') || c == '-')) return false;
  return true;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static void holdTyping(const std::string& chat) {
  if (!g_token.length() || !g_pollScOpen || !realChatId(chat) || !allowed(String(chat.c_str()))) return;
  alogif("telegram: typing shown on the open session (%s)", linkTyping(chat.c_str()) ? "ok" : "no answer");
}
#else
// Read the sendChatAction answer whole within `deadline`: false on anything else (the
// caller then closes the socket rather than leave half an answer on it).
static bool readTypingAnswer(uint32_t deadline) {
  char line[MAX_LINE];
  const bool ok = readLine(g_pollSc, line, sizeof(line), deadline) > 0 && httpStatusCode(line) == 200;
  long contentLen = -1;
  bool serverClose = false;
  readPollHeaders(deadline, contentLen, serverClose);
  char body[128];
  const bool drained = contentLen >= 0 && contentLen < (long)sizeof(body) &&
                       readBodyN(g_pollSc, body, sizeof(body), contentLen, deadline) >= 0;
  return ok && drained && !serverClose;
}

// noinline (lane STACK): its 512 B of reply buffers stay in its own frame, which exists
// only while it runs, instead of widening pollTask's frame under every turn.
__attribute__((noinline)) static void holdTyping(const std::string& chat) {
  if (!g_token.length() || !g_pollScOpen || !realChatId(chat) || !allowed(String(chat.c_str()))) return;
  char req[256];
  const int n = snprintf(req, sizeof(req),
                         "GET /bot%s/sendChatAction?chat_id=%s&action=typing HTTP/1.1\r\n"
                         "Host: " TG_HOST "\r\nConnection: keep-alive\r\n\r\n",
                         g_token.c_str(), chat.c_str());
  if (n <= 0 || n >= (int)sizeof(req)) return;
  const bool ok = g_pollSc.print(req) > 0 && readTypingAnswer(millis() + kHoldTypingWaitMs);
  if (!ok) closePollSocket();   // the next poll reconnects
  s_typedOnce = true;   // the photo path's own indicator waits its gap after this one
  s_lastTypingMs = millis();
  alogif("telegram: typing shown on the open session (%s)", ok ? "ok" : "no answer");
}
#endif

// A turn whose first message was sent before its chat's previous answer went out ends
// with the crossed-answer note (tg_receive.h): say so in the log.
static void noteCrossed(const std::string& chat, const nimbus::orch::PsString& text) {
  if (nimbus::net::withoutCrossedNote(text.c_str(), text.size()) != text.size())
    alogf("telegram: a turn for %s was sent before its chat's last answer went out (the turn is told)", chat.c_str());
}

// Lane RB-TS1: the turn's recall embedding is made while the settle hold waits, not
// after it (the hold is quiet time; the embedding cost 1.2 s of handshake and more after
// the hold on the bench, coverage/LINK-2026-11.md section 5). Which pages, and when the
// turn may use the vector: nimbus/orch/recall_warm.h. Not while paid calls are paused.
// One TLS session at a time: the held page's keep-alive socket closes first.
static std::string s_warmedText;   // the held text last embedded (poll task)
static bool s_warmedThisCycle = false;   // this poll cycle spent its time on that embedding

static void warmHeldText(const std::vector<nimbus::tg::Update>& page) {
  // Engine 2 reads no recall vector (lane E2-Z3, G67): no embedding, no closed poll socket, no
  // skipped cycle.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  const nimbus::tg::Update* u = nimbus::orch::warmableHeldText(
      page, [](const std::string& chat) { return allowed(String(chat.c_str())); },
      [](int64_t date) { return !sentAtOf(date).empty(); });   // a late text carries its send time
  if (!u || u->text == s_warmedText) return;
  if (!nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Head)) return;
  s_warmedText = u->text;
  closePollSocket();
  agent::memory::warmRecall(String(u->text.c_str()));
  s_warmedThisCycle = true;
#else
  (void)page;
#endif
}

// The receive cycle's I/O on this task (nimbus/net/tg_receive.h): one TLS session at a
// time: a fetch goes over the poll socket, whatever dials another host closes it first.
struct TgIo {
  bool polled = true;                                  // false: an injected test page
  nimbus::net::TgPollOutcome* outcome = nullptr;       // CUM-308 classification of the fetch

  const std::vector<nimbus::tg::Update>* fetched = nullptr;   // the page this cycle read (RB-TS1)
  nimbus::net::TgFetch fetch(int32_t offset, int timeoutS, std::vector<nimbus::tg::Update>& out) {
    nimbus::net::TgFetch f;
    fetchOnePage(offset, timeoutS, out, f.rp, f.yielded, outcome);
    fetched = &out;
    return f;
  }
  uint32_t nowMs() const { return millis(); }
  int64_t nowEpoch() const {
    const time_t t = time(nullptr);
    return t >= kClockSet ? (int64_t)t : 0;
  }
  uint32_t bestEpoch() const { return deviceEpoch(); }
  bool allowed(const std::string& chat) const {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    takeAccess();   // lane E2-LAT3: the list in force now, for the page that just came and for a turn about to start
#endif
    return telegram::allowed(String(chat.c_str()));
  }
  bool isOwnerChat(const std::string& chat) const { return ownerChat() == chat.c_str(); }
  nimbus::orch::ClassifiedUpdate classify(const nimbus::tg::Update& u) { return handleUpdate(u, polled); }
  bool processMedia(size_t turn, size_t k, size_t n, int slot, std::string& seg) {
    return telegram::intakeItem(turn, k, n, slot, seg);
  }
  void mediaFailed(const std::string& chat, size_t turn) {
    telegram::mediaFailed(chat.c_str(), g_batch.mediaCountAt(turn));
  }
  // What a bucket took in belongs to it alone: its photos (one set for the whole device), its ordered media list, the
  // files stored for it, its voice note's ref. The cycle asks for this after every bucket, however it ended (review S1).
  void dropMedia() { dropTurnMedia(); }
  void skipMedia(size_t, size_t k, size_t n, int slot, std::string& seg) { telegram::skipMedia(k, n, slot, seg); }
  bool processVoice(int slot, std::string& transcript) { return telegram::processVoice(slot, transcript); }
  // One turn per bucket, on this task: the whole tool
  // loop runs here synchronously. The rendered text lives in PSRAM; one at a time.
  // On the new engine it stays open for the turn's first "typing" and closes when the turn dials its provider
  // (beforeTlsDial, lane E2-LAT4: an album's typing opened a session of its own just before the request).
  void runTurn(const std::string& from, const std::string& chat, const nimbus::orch::PsString& text, bool) {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
    closePollSocket();
#endif
    noteHistory(text);   // histV2: the turn's source and stored media, for its history row
    // R1: the photos this turn attached go to the head as images (the engine takes
    // them with the turn and frees them when it ends; a turn that never took them, a
    // command or a refusal, frees them here).
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // Lane E2-CHAT: the set is offered under the text engine 2 receives (the intake's), which is
    // what it takes the set with.
    const String intake = ownerIntake(chat, text);
    agent::vision::offerTurnSet(String(chat.c_str()), intake);
#else
    agent::vision::offerTurnSet(String(chat.c_str()), String(text.c_str()));
#endif
    noteCrossed(chat, text);
    s_turnMsgId = turnMessageId();   // lane ECHO: the progress line replies to this message
    {
      const TurnSendWindow now;   // RB-TS1: the reply goes out when queued
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      if (g_cb) g_cb(String(from.c_str()), String(chat.c_str()), intake);
#else
      if (g_cb) g_cb(String(from.c_str()), String(chat.c_str()), String(text.c_str()));
#endif
    }
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (polled) noteTaken();   // RB-TG1: a re-served update is acked, not answered
#endif
    s_turnMsgId = 0;
    s_warmedText.clear();   // RB-TS1: the next held text is embedded again, even the same words
  }
  void notice(const nimbus::net::TgNotice& n) { sendGuardNotice(n); }
  void typing(const std::string& chat) { holdTyping(chat); }
  void checkpoint() { checkpointOffset(); }
  void endPage() {
    dropMedia();
    freeSlots();
    publishGuard();
    agent::vision::endPage();   // the next page's photos walk the providers from the top
  }
};

// CUM-398 batching, albums as one turn (R2) and the storm breakers: one getUpdates page
// per call, at the RAM offset cursor, through the portable receive cycle. A page that
// may still grow (an album uploading, a burst being typed) is held: re-polled with
// timeout 0 next cycle, nothing classified, acked or stored meanwhile. A dispatched
// page runs its turns (each photo fetched and described inside its turn) and only then
// moves the cursor past itself, so the NEXT poll confirms it server-side whether or not
// NVS took the stored copy. A reset mid-drain re-serves the whole page (at-least-once;
// the duplicate breaker skips what was already answered). Still fully serial on
// tg_poll - no new task, one TLS session at a time. Returns the message count handled
// this cycle, or -1 on a poll error (backoff, with Telegram's retry_after in
// `retryAfterS`). `yielded`: the poll was given up for a waiting local turn (CUM-462;
// returns 0, nothing acked). A page that holds a command is committed bucket by bucket
// (checkpointOffset), so a restart re-runs at most the bucket in flight.
static nimbus::net::TgReceiver g_receiver(g_cursor, g_batch, g_guard);

static const nimbus::tg::Update* pageUpdate(int32_t id) { return g_receiver.updateOf(id); }

// The pause before the next cycle: a held page's settle pace (tg_settle.h repollInMs:
// the last re-poll of a window lands at its end), else `normalMs`.
static uint32_t heldRepollMs(uint32_t normalMs) {
  const uint32_t now = millis();
  uint32_t ms = g_receiver.holding() ? nimbus::net::heldPauseMs(g_receiver.settle(), now, s_moreToBring) : normalMs;
#if defined(NIMBUS_TEST)
  if (s_injSettle.holding()) ms = std::min(ms, s_injSettle.repollInMs(now));
#endif
  return ms;
}

// histV2 (lib/harness turn_inbox.h): what the turn about to run hands its history row -
// its source (the bucket's newest update id and message count, so a re-served page is
// captured once), the refs of the media rows its items left (album order) and what the
// sender sent with each stored item cut back to its label (the media row keeps the
// description). Noted just before the turn is routed; the engine takes it at capture.
static void noteHistory(const nimbus::orch::PsString& text) {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  const std::string voiceRef = s_voiceRef;
  s_voiceRef[0] = 0;
  if (!agent::history::v2Enabled()) return;
  const size_t i = g_receiver.currentTurn();
  if (i >= g_batch.turnCount()) return;
  std::vector<std::string> refs(g_batch.mediaCountAt(i));
  for (size_t j = 0; j < s_turnMedia; ++j) {
    const TurnMedia& t = g_slots[s_turnSlots[j]].media;
    if (t.kept && t.k >= 1 && (size_t)t.k <= refs.size()) refs[(size_t)t.k - 1] = t.ref;
  }
  agent::history::Inbound in = agent::history::inboundForBucket(
      g_batch, i, refs, nimbus::core::tgBotIdOf(g_token.c_str()));
  if (g_batch.voiceAt(i) && !voiceRef.empty()) in.refs.push_back(voiceRef);
  const std::string routed(text.c_str(), text.size());
  // A crossed turn's note is for the model, not the record: the row keeps what was sent.
  const size_t sent = nimbus::net::withoutCrossedNote(routed.c_str(), routed.size());
  if (in.said.empty() && sent != routed.size()) in.said = routed.substr(0, sent);
  agent::history::noteInbound(in, routed);
#else
  (void)text;   // engine 2 has no histV2 note
#endif
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// RB-TG1: an owner text over the inline cap is saved whole as inbox/<update id>.txt and the turn
// gets its head and the pointer (nimbus/net/tg_inbox.h); no card or a refused save: whole.
static String ownerIntake(const std::string& chat, const nimbus::orch::PsString& text) {
  if (text.size() <= nimbus::orch::tx::kInlineMessageCap) return String(text.c_str());
  const size_t i = g_receiver.currentTurn();
  const uint64_t id = i < g_batch.turnCount() ? (uint64_t)g_batch.firstIdAt(i) : 0;
  const std::string ns = senderOf(chat.c_str()).ns;
  const nimbus::net::InboxSave save = [&ns](const std::string& name, const std::string& whole) {
    if (!agent::memory::haveSd()) return false;
    std::string err;
    if (agent::files::saveText("inbox", name, whole, err, ns)) return true;
    alogf("telegram: paste not kept in the inbox: %s", err.c_str());
    return false;
  };
  const nimbus::net::OwnerText t = nimbus::net::ownerTextIntake(std::string(text.c_str(), text.size()), id,
                                                                nimbus::orch::tx::kInlineMessageCap, save);
  if (!t.saved.empty()) alogf("telegram: paste of %u B kept at %s", (unsigned)text.size(), t.saved.c_str());
  if (!t.saved.empty()) s_turnStored.push_back(t.saved);   // E2-FIX10: part of the turn it opens
  return String(t.text.c_str());
}

// Lane E2-DEV: the update ids of the message the running turn handles (TurnInput::src).
std::vector<uint64_t> turnUpdateIdsImpl(const String& chatId) {
  std::vector<uint64_t> ids;
  const size_t turn = g_receiver.currentTurn();
  if (turn >= g_batch.turnCount() || chatId != g_batch.chatIdAt(turn)) return ids;
  for (size_t m = 0; m < g_batch.messageCountAt(turn); ++m) {
    const int64_t id = g_batch.updateIdAt(turn, m);
    if (id > 0) ids.push_back((uint64_t)id);
  }
  return ids;
}

// Lane E2-FIX10: the paths stored for the message the running turn handles (TurnInput::stored), when
// that turn is `chatId`'s; empty otherwise.
std::vector<std::string> turnStoredPathsImpl(const String& chatId) {
  if (s_filesChat.length()) return chatId == s_filesChat ? s_turnStored : std::vector<std::string>();
  const size_t turn = g_receiver.currentTurn();
  if (turn >= g_batch.turnCount() || chatId != g_batch.chatIdAt(turn)) return {};
  return s_turnStored;
}

// E2-PAR1: the pause between close tries, the poll watch fed every second of it. No lock is held here (the turn's
// delivery runs outside the card and config locks, as tlsConnect's own 400 ms pause does).
static void sendRetryPause(uint32_t ms) {
  while (ms) {
    const uint32_t step = ms > 1000 ? 1000 : ms;
    nimbus::pollwatch::beat("telegram send retry");
    vTaskDelay(pdMS_TO_TICKS(step));
    ms -= step;
  }
}

// Lane E2-DEV: one already-made part, sent now (doSendMessageImpl: HTML, then the plain resend). E2-PAR1: with close
// tries (tg_reply_drain.h sendTgPartTried: up to 6, 400 ms apart, none after 20 s, by TgSend and status only).
// `unsure`: its posts with no answer, those of an earlier call too.
static nimbus::net::TgPartEnd triedPart(const String& chatId, const std::string& part, uint32_t& retryAfterS, uint8_t& unsure) {
  nimbus::net::TgPartTries tries{0, unsure};
  const nimbus::net::TgPartEnd end = nimbus::net::sendTgPartTried(
      [&] {
        nimbus::net::TgTry t;
        (void)doSendMessageImpl(chatId.c_str(), part.c_str(), 0, nullptr, &t);
        retryAfterS = t.retryAfterS;
        return t;
      },
      [] { return (uint32_t)millis(); }, sendRetryPause, tries);
  if (tries.tries) alogf("telegram: part for %s after %u failed tries: end=%u", chatId.c_str(), (unsigned)tries.tries, (unsigned)end);
  unsure = tries.unconfirmed;
  return end;
}
static bool isOut(nimbus::net::TgPartEnd end) { return end == nimbus::net::TgPartEnd::Sent || end == nimbus::net::TgPartEnd::LeftAsSent; }

// Lane E2-FBK1 (item 98): one more part of an answer into the reply queue, behind those that wait there.
static bool holdPart(ReplyStage& stage, const String& chatId, const std::string& part, uint8_t unsure) {
  PsramItem<PendingReply> item;
  PendingReply* const r = item.p;
  if (!r || !g_replyQ || part.size() >= sizeof(r->text)) return false;
  chatId.toCharArray(r->chatId, sizeof(r->chatId));
  memcpy(r->text, part.c_str(), part.size() + 1);
  r->held = true;
  r->unsure = unsure;
  const bool ok = xQueueSend(g_replyQ, r, 0) == pdTRUE;
  if (ok) stage.held.add(r->chatId);
  alogf("telegram: a part of the answer for %s %s", chatId.c_str(), ok ? "waits for Telegram" : "is lost: the reply queue is full");
  return ok;
}
static void drainReplyQueue(bool haveToken);

bool sendPartImpl(const String& chatId, const std::string& part, bool mayWait) {
  if (!enabled() || chatId.length() == 0 || part.empty()) return false;
  agent::tgarchive::onOutboundText(chatId, String(part.c_str()), "send");   // archive hook
  ReplyStage* const stage = ensureReplyStage();
  uint32_t retryAfterS = 0;
  nimbus::net::TgPartEnd end = nimbus::net::TgPartEnd::GaveUp;
  const nimbus::net::TgAnswerPart got = nimbus::net::sendTgAnswerPart(
      mayWait && stage && onTurnTask(), [&] { return stage && stage->held.has(chatId.c_str()); }, [] { drainReplyQueue(true); },
      [&](uint8_t& unsure) { return end = triedPart(chatId, part, retryAfterS, unsure); },
      [&](uint8_t unsure) {
        if (!stage->held.n) stage->wait.onError(millis(), retryAfterS || end == nimbus::net::TgPartEnd::RateLimited ? (int)retryAfterS : -1);
        return holdPart(*stage, chatId, part, unsure);
      });
  const bool ok = got == nimbus::net::TgAnswerPart::Out;
  // RB-TS1: a part of the running turn's answer is out: its message is recorded as answered now,
  // so a crash in the rest of the turn does not run it again on the re-served page.
  const size_t turn = g_receiver.currentTurn();
  if (ok && s_turnWindow && turn < g_batch.turnCount() && chatId == g_batch.chatIdAt(turn))
    g_receiver.noteCurrentAnswered(deviceEpoch());
  return got != nimbus::net::TgAnswerPart::Lost;
}

// Lane E2-RPT2 (review W1): one part of a sub-agent's results. The caller tries it again while Telegram is away, so it is archived once it
// is out, and the pause of the reply queue's front part holds for both (drainReplyQueue).
bool sendResultImpl(const String& chatId, const std::string& part, bool& left, uint8_t& unsure) {
  left = false;
  ReplyStage* const stage = ensureReplyStage();
  if (!enabled() || !stage || stage->held.has(chatId.c_str()) || !stage->wait.mayPoll(millis())) return false;   // E2-FBK1: an answer that waits goes first
  uint32_t retryAfterS = 0;
  const nimbus::net::TgPartEnd end = triedPart(chatId, part, retryAfterS, unsure);
  const bool ok = isOut(end);
  left = ok || end == nimbus::net::TgPartEnd::Refused;
  if (ok) agent::tgarchive::onOutboundText(chatId, String(part.c_str()), "send");   // archive hook
  if (left) stage->wait.onOk();
  else stage->wait.onError(millis(), retryAfterS || end == nimbus::net::TgPartEnd::RateLimited ? (int)retryAfterS : -1);
  return ok;
}
// Lane E2-DEV: the seen index for the seam's boot (the public seenIndex() below).
nimbus::orch::SeenIndex& seenIndexRef() { return seenIndex(); }

// RB-TG1: every update of the bucket that just ran is noted as taken (its text, media and voice).
static void noteTaken() {
  const size_t turn = g_receiver.currentTurn();
  if (turn >= g_batch.turnCount()) return;
  const char* chat = g_batch.chatIdAt(turn);
  for (size_t m = 0; m < g_batch.messageCountAt(turn); ++m)
    seenIndex().note(chat, (uint64_t)g_batch.updateIdAt(turn, m));
}
#endif

// What a cycle means for the items brought in ahead (lane E2-LAT3): the page is still held, or it ran, or is fetched anew.
static void heldItems(nimbus::net::TgCycle::Kind k, const std::vector<nimbus::tg::Update>* page) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (k == nimbus::net::TgCycle::Kind::Held && page) return bringHeldItem(*page);
  if (k == nimbus::net::TgCycle::Kind::Ran) s_bringAhead = true;
  s_moreToBring = false;
  shelf().clear();
#else
  (void)k, (void)page;
#endif
}

static int drainAndDispatch(int longPollS, nimbus::net::TgPollOutcome* outcome, bool& yielded,
                            int& retryAfterS) {
  TgIo io;
  io.outcome = outcome;
  const nimbus::net::TgCycle c = g_receiver.cycle(io, longPollS);
  g_pubHolding = g_receiver.holding();
  publishGuard();
  heldItems(c.kind, io.fetched);
  yielded = c.kind == nimbus::net::TgCycle::Kind::Yielded;
  retryAfterS = c.retryAfterS;
  const nimbus::net::TgSettle& st = g_receiver.settle();
  if (c.kind == nimbus::net::TgCycle::Kind::Held) {
    alogif("telegram: settle hold (re-poll %d, %s)", st.repolls(), nimbus::net::settleWhyName(st.why()));
    if (io.fetched) warmHeldText(*io.fetched);   // lane RB-TS1: the turn's recall embedding, now
  }
  else if (c.kind == nimbus::net::TgCycle::Kind::Ran && st.lastHeldMs())
    alogf("telegram: settle dispatch n=%d after %u ms (%s)", c.messages, (unsigned)st.lastHeldMs(),
          nimbus::net::settleWhyName(st.why()));
  if (c.duplicates)
    alogf("telegram: %d duplicate%s dropped (%u since the guard was cleared)", c.duplicates,
          c.duplicates == 1 ? "" : "s", (unsigned)g_guard.dupDrops());
  if (c.ceilingSkips)
    alogf("telegram: hourly ceiling: %d turn%s skipped", c.ceilingSkips, c.ceilingSkips == 1 ? "" : "s");
  if (c.accessSkips) alogf("telegram: %d turn%s of a chat that lost its access not run", c.accessSkips, c.accessSkips == 1 ? "" : "s");
  if (c.kind == nimbus::net::TgCycle::Kind::Poisoned || c.poisonSkips)
    alog("telegram: work that crashed the device twice was skipped unprocessed; the owner is told");
  return c.kind == nimbus::net::TgCycle::Kind::FetchError ? -1 : c.messages;
}

#if defined(NIMBUS_TEST)
// The archive hook of an injected page (plain or settle-marked).
static void archiveInjected(const char* body, size_t len) { agent::tgarchive::onInboundPage(body, len, g_token); }

// Run an injected page through the same receive path as a polled one (the archive
// hook, the duplicate breaker, handleUpdate, the batcher, the media processing, one turn
// per bucket), without fetching and without touching the offset cursor (its ids are not
// Telegram's). A page that stops on a cap (more media than this drain's slots) resumes
// at the update that was not taken on the next cycle, as Telegram would re-serve it;
// the archive sees the page once.
static void drainInjectedPage() {
  portENTER_CRITICAL(&s_rawMux);
  char* body = s_rawInject;
  const size_t len = s_rawInjectLen;
  portEXIT_CRITICAL(&s_rawMux);
  if (!body) return;
  if (!s_injArchived) archiveInjected(body, len);
  s_injArchived = true;
  std::vector<nimbus::tg::Update> ups;
  const bool ok = parsePageBody(body, len, ups);   // parsePageBody logs a failure
  if (ok) {
    TgIo io;
    io.polled = false;
    nimbus::net::TgCycle c;
    const size_t next = g_receiver.injected(io, ups, s_injNext, c);
    alogf("telegram: injected page: %d message%s batched into %d turn%s%s", c.messages,
          c.messages == 1 ? "" : "s", c.turns, c.turns == 1 ? "" : "s",
          next < ups.size() ? " (stopped on a cap: resumes next cycle)" : "");
    if (c.duplicates)
      alogf("telegram: %d duplicate%s dropped (%u since the guard was cleared)", c.duplicates,
            c.duplicates == 1 ? "" : "s", (unsigned)g_guard.dupDrops());
    if (next < ups.size()) {
      s_injNext = next;   // the update that was not taken runs again next cycle
      return;
    }
  }
  s_injNext = 0;
  s_injArchived = false;
  portENTER_CRITICAL(&s_rawMux);
  s_rawInject = nullptr;
  portEXIT_CRITICAL(&s_rawMux);
  heap_caps_free(body);
}

// The held settle-marked pages, parsed in arrival order into one page (false: one of
// them does not parse; it is logged).
static bool settledUpdates(const HeldPage* pages, size_t n, std::vector<nimbus::tg::Update>& ups) {
  ups.clear();
  std::vector<nimbus::tg::Update> one;
  for (size_t i = 0; i < n; ++i) {
    if (!parsePageBody(pages[i].body, pages[i].len, one)) return false;
    ups.insert(ups.end(), one.begin(), one.end());
  }
  return true;
}

// Run the dispatched settle page through the injected receive path (no cursor, no
// poison marks), resuming past a cap stop at once (the stop freed its slots). The
// dispatch is logged before its turns run (the bench times the hold and the turn from
// it), their count after.
static void runSettledPage(const std::vector<nimbus::tg::Update>& ups) {
  alogf("telegram: settle dispatch (injected) n=%u after %u ms (%s)", (unsigned)ups.size(),
        (unsigned)s_injSettle.lastHeldMs(), nimbus::net::settleWhyName(s_injSettle.why()));
  TgIo io;
  io.polled = false;
  int messages = 0, turns = 0;
  for (size_t first = 0; first < ups.size();) {
    nimbus::net::TgCycle c;
    const size_t next = g_receiver.injected(io, ups, first, c);
    messages += c.messages;
    turns += c.turns;
    if (next <= first) break;
    first = next;
  }
  alogf("telegram: settled page ran: %d message%s in %d turn%s", messages, messages == 1 ? "" : "s", turns,
        turns == 1 ? "" : "s");
}

// Free the first `n` held pages (the ones just run or dropped); a page that arrived
// meanwhile moves up and is looked at on the next cycle.
static void releaseSettledPages(size_t n) {
  HeldPage gone[kSettleInjectMax];
  portENTER_CRITICAL(&s_settleMux);
  for (size_t i = 0; i < n; ++i) gone[i] = s_settlePages[i];
  for (size_t i = n; i < s_settleCount; ++i) s_settlePages[i - n] = s_settlePages[i];
  s_settleCount -= n;
  s_settleFresh = s_settleCount > 0;
  s_settleRunning = false;
  portEXIT_CRITICAL(&s_settleMux);
  s_injSettle.reset();
  for (size_t i = 0; i < n; ++i) heap_caps_free(gone[i].body);
}

// The settle-marked injected pages (see s_settlePages): observed by the settle rule on
// every cycle like a held polled page, dispatched as one page when the rule says so.
static void drainSettledInject() {
  HeldPage pages[kSettleInjectMax];
  portENTER_CRITICAL(&s_settleMux);
  const size_t n = s_settleCount;
  for (size_t i = 0; i < n; ++i) pages[i] = s_settlePages[i];
  s_settleFresh = false;
  portEXIT_CRITICAL(&s_settleMux);
  if (!n) return;
  std::vector<nimbus::tg::Update> ups;
  const bool ok = settledUpdates(pages, n, ups);
  if (ok) {
    nimbus::orch::RawPage rp;
    rp.count = (int)ups.size();
    auto allowedChat = [](const std::string& c) { return telegram::allowed(String(c.c_str())); };
    const nimbus::net::SettlePage sp = nimbus::net::settlePageOf(ups, rp, allowedChat);
    const uint32_t now = millis();
    const bool held = s_injSettle.observe(-1, sp, now, TgIo().nowEpoch()) == nimbus::net::Settle::Hold;
    if (s_injTyping.due(held && nimbus::net::typesWhileHeld(sp.tail), now))
      holdTyping(nimbus::net::typingChatOf(ups, allowedChat));
    if (held) {
      alogif("telegram: settle hold (injected, re-poll %d)", s_injSettle.repolls());
      warmHeldText(ups);   // lane RB-TS1: the turn's recall embedding, as for a polled page
      return;
    }
    portENTER_CRITICAL(&s_settleMux);
    s_settleRunning = true;   // later settle pages wait for the next hold
    portEXIT_CRITICAL(&s_settleMux);
    for (size_t i = 0; i < n; ++i) archiveInjected(pages[i].body, pages[i].len);
    runSettledPage(ups);
  }
  releaseSettledPages(n);
}
#endif  // NIMBUS_TEST

// ---- media send (device -> owner; drained on the poll task) -----------------
// Map a kind to the Bot API method + form field + a filename/mime. Photos are sent
// as JPEG/PNG; documents keep their extension; voice must be OGG/Opus.
struct MediaMethod {
  const char* method;
  const char* field;
  const char* mime;
};
static MediaMethod mediaMethod(const char* kind) {
  if (!strcmp(kind, "photo")) return {"sendPhoto", "photo", "image/jpeg"};
  if (!strcmp(kind, "voice")) return {"sendVoice", "voice", "audio/ogg"};
  if (!strcmp(kind, "audio")) return {"sendAudio", "audio", "audio/mpeg"};
  return {"sendDocument", "document", "application/octet-stream"};
}

// The size of a file to upload, for the receipt's log line (SD under the card lock).
static size_t mediaFileSize(const char* path, bool sd) {
  if (sd) {
    agent::memory::Lock g;
    File f = agent::memory::dataFs().open(path, FILE_READ);
    const size_t n = f ? (size_t)f.size() : 0;
    if (f) f.close();
    return n;
  }
  File f = LittleFS.open(path, FILE_READ);
  const size_t n = f ? (size_t)f.size() : 0;
  if (f) f.close();
  return n;
}

// One media upload from this task, Telegram's answer read into a receipt and logged
// ("telegram: sendAudio ok (message_id N, B bytes)" or FAIL with the reason).
// `uploadName` (nullptr = the file's own name) and `title` (an audio's title) are what
// the chat shows. Closes the poll socket first: one TLS session at a time.
struct MediaUpload {
  const char* chatId;
  const char* kind;
  const char* path;
  const char* caption;
  bool sd;
  const char* uploadName;
  const char* title;
};
static nimbus::net::TgReceipt uploadMedia(const MediaUpload& u, size_t* bytesOut, int* httpStatus = nullptr) {
  closePollSocket();   // single-TLS arena
  const MediaMethod mm = mediaMethod(u.kind);
  const char* base = strrchr(u.path, '/');
  base = base ? base + 1 : u.path;
  char path[128];
  snprintf(path, sizeof(path), "/bot%s/%s", g_token.c_str(), mm.method);
  std::vector<httpmp::Field> fields = {{"chat_id", u.chatId}};
  if (u.caption && u.caption[0]) fields.push_back({"caption", u.caption});
  if (u.title && u.title[0]) fields.push_back({"title", u.title});
  const size_t bytes = mediaFileSize(u.path, u.sd);
  if (bytesOut) *bytesOut = bytes;
  String resp, err;
  httpmp::Options opt;
  opt.srcFs = u.sd ? &agent::memory::dataFs() : nullptr;   // E1: SD artifacts
  opt.lockSrc = u.sd;                                      // serialize SD reads (tg_poll)
  opt.httpStatus = httpStatus;
  const bool ok = httpmp::post(TG_HOST, TG_PORT, path, "", fields, mm.field,
                               u.uploadName && u.uploadName[0] ? u.uploadName : base, mm.mime,
                               u.path, resp, err, opt);
  const nimbus::net::TgReceipt r = nimbus::net::parseTgSendAnswer(ok, std::string(err.c_str()),
                                                                  std::string(resp.c_str()));
  alog(nimbus::net::tgSendLogLine(mm.method, r, bytes).c_str());
  return r;
}

// noinline (lane STACK): out of pollTask's frame. What Telegram proved of it comes back; `tell` false: the caller tells of a
// failure (the assistant's own call, E2-SAY1).
template <typename Item>
__attribute__((noinline)) static nimbus::net::TgSend sendMediaItem(const Item& m, bool tell = true) {
  closePollSocket();   // single-TLS arena
  if (g_token.length() == 0) return nimbus::net::TgSend::NotSent;

  const char* base = strrchr(m.path, '/');
  base = base ? base + 1 : m.path;
  agent::tgarchive::onOutboundMedia(String(m.chatId), m.kind, m.path, m.sd, String(m.caption));   // archive hook
  int status = -1;
  const bool ok = uploadMedia({m.chatId, m.kind, m.path, m.caption, m.sd, nullptr, nullptr}, nullptr, &status).ok;
  // A stored file that could not go out stays under Files: say so in the chat, so a
  // "queued for Telegram delivery" never ends in silence (one short notice through
  // the archived direct send, on this task, after the failed upload closed its socket).
  if (!ok && m.sd && tell)
    sendNowRecorded(m.chatId, String("Couldn't send ") + base + " here. It's saved under Files on the device's web page. (ref D01)",
                    /*outside=*/true);
  return ok ? nimbus::net::TgSend::Ok : nimbus::net::classifyTgSend({status >= 0, status >= 0, status});
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Everything that waits, in the order it was asked for.
__attribute__((noinline)) static void drainMedia() {
  while (g_mediaQ && xQueueReceive(g_mediaQ, &s_mediaOut, 0) == pdTRUE) {
    nimbus::pollwatch::beat("media out");
    sendMediaItem(s_mediaOut);
  }
}
#else
__attribute__((noinline)) static void drainMedia() {   // its 398 B copy stays out of pollTask's frame
  PendingMedia m;
  portENTER_CRITICAL(&g_mediaMux);
  if (!g_media.set) { portEXIT_CRITICAL(&g_mediaMux); return; }
  m = g_media;
  g_media.set = false;
  portEXIT_CRITICAL(&g_mediaMux);
  sendMediaItem(m);
}
#endif

#if defined(NIMBUS_TEST)
// TGSTALL: the bench's poll-task stall (armTestStall). Volatile so the spin is not
// folded away; the block waits on nothing.
static volatile int s_testStall = 0;
__attribute__((noinline)) static void runTestStall() {   // noinline: the stall PC decodes here
  const int kind = s_testStall;
  if (kind == 0) return;
  s_testStall = 0;
  nimbus::pollwatch::beat("test stall");
  alogf("telegram: TGSTALL %s - the poll task stops here", kind == 1 ? "spin" : "block");
  if (kind == 1) {
    for (volatile uint32_t n = 0;; n = n + 1) {}
  }
  for (;;) vTaskDelay(portMAX_DELAY);
}
#endif

// ---- the reply queue's drain (lane RB-TS1) ----------------------------------
// One drain, used at the bottom of the poll loop and inside a turn right after the
// turn queued its reply (flushOutbound). The rules are nimbus::net::drainTgReplies:
// the part stays in the queue while it is sent (peek, then take it off), a part that
// did not reach Telegram stays in front and is retried by the next drain, a part
// whose answer was lost is sent at most twice. Poll task only: the queue has this
// one consumer, so the front part and its attempts below are never raced.
static nimbus::net::TgPartTries s_frontTries;   // the attempts of the part at the front
static bool s_draining = false;                 // a drain runs on this task (no nested one)

static void noteDrainStep(const PendingReply& r, nimbus::net::TgDrainStep step, const nimbus::net::TgPartTries& t) {
  using nimbus::net::TgDrainStep;
  if (step == TgDrainStep::Retry)
    alogf("telegram: send retry %u for %s", (unsigned)t.tries, r.chatId);
  else if (step == TgDrainStep::LeaveAsSent)
    alogf("telegram: no answer to %u sends of one part for %s - not sent again", (unsigned)t.unconfirmed, r.chatId);
  else if (step == TgDrainStep::GiveUp)
    alogf("telegram: one part for %s dropped after %u failed sends", r.chatId, (unsigned)t.tries);
}

// Lane E2-FBK1: a waiting part of an answer comes to the front with its unsure posts, and leaves the queue.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static bool frontSeen(const PendingReply& r) {
  if (!s_frontTries.tries) s_frontTries.unconfirmed = r.unsure;
  return true;
}
// `out`: Telegram has it, or nobody knows (else it was given up). A card's parts tell the desk (lane E2-ASK2).
static void heldLeaves(const PendingReply& r, bool out) {
  if (r.held && g_replyStage) g_replyStage->held.left();
  if (r.buttons.n) agent::asksdev::cardOut(r.buttons.n, out, r.buttons.any());
}
#else
static bool frontSeen(const PendingReply&) { return true; }
static void heldLeaves(const PendingReply&, bool) {}
#endif

static void dropReplies(PendingReply& r) {
  while (xQueueReceive(g_replyQ, &r, 0) == pdTRUE) heldLeaves(r, false);
}

static nimbus::net::TgTry sendQueued(const PendingReply& r) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (r.asIs) return doSendAsIs(r);
#endif
  return doSendMessage(r.chatId, r.text);
}

// Send what waits in the reply queue, oldest first. Without a token the queue is
// drained and discarded: the send sink mirrored every reply to serial already.
__attribute__((noinline)) static void drainReplyQueue(bool haveToken) {
  ReplyStage* const stage = ensureReplyStage();
  if (!stage || !g_replyQ || s_draining) return;   // no slot: the replies wait for the next cycle
  PendingReply* const reply = &stage->part;
  struct Draining {   // E2-FBK1: ended by a failure of memory in a send too, or no reply would leave until a restart
    Draining() { s_draining = true; }
    ~Draining() { s_draining = false; }
  } draining;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  s_frontTries.stays = uxQueueSpacesAvailable(g_replyQ) >= nimbus::net::kTgKeepRoom;   // lane E2-RPT2: while there is room behind it
#endif
  if (!haveToken) {
    dropReplies(*reply);
  } else if (!s_frontTries.stays || stage->wait.mayPoll(millis())) {
    nimbus::net::drainTgReplies(
        *reply, s_frontTries,
        [](PendingReply& r) { return xQueuePeek(g_replyQ, &r, 0) == pdTRUE && frontSeen(r); },
        [reply](nimbus::net::TgDrainStep why) {
          // Inside the turn: the last part of its answer is out (or, its answer lost twice,
          // taken as out), so its message is recorded as answered now (tg_receive.h).
          if (reply->answerEnd && s_turnWindow && why != nimbus::net::TgDrainStep::GiveUp)
            g_receiver.noteCurrentAnswered(deviceEpoch());
          heldLeaves(*reply, why != nimbus::net::TgDrainStep::GiveUp);
          xQueueReceive(g_replyQ, reply, 0);   // the part just peeked (one consumer)
        },
        [stage](const PendingReply& r) {
          const nimbus::net::TgTry t = sendQueued(r);
          if (t.r == nimbus::net::TgSend::NotSent) stage->wait.onError(millis(), t.status == 429 ? (int)t.retryAfterS : -1);
          else stage->wait.onOk();
          return t.r;
        },
        noteDrainStep);
  }
  if (!uxQueueMessagesWaiting(g_replyQ)) s_frontTries = nimbus::net::TgPartTries();
}

// A turn's reply goes out as soon as the turn queued it (lane RB-TS1), not after the
// turn's history, memory, usage and summary writes: those took 1.7 s on the bench and
// the owner waited for them (coverage/LINK-2026-11.md section 4). The window is the
// receive cycle's turn (TgIo::runTurn) on this task: there no provider request is in
// flight when the turn's code calls send(), and every TLS session of this task opens
// one at a time (workConnect). Not while this task holds the card lock (the send would
// hold it across a network request), and never from inside a drain.
// A part that already failed is retried by the poll loop's cycles, not by every send()
// of the turn (each attempt would cost a connect timeout inside the turn and use up the
// part's attempts within seconds).
static bool sendsInline() {
  return s_turnWindow && !s_draining && s_frontTries.tries == 0 && onTurnTask() && g_token.length() > 0 &&
         !agent::memory::cardLockHeldHere();
}

// What the turn queued for the owner, in the order the loop bottom sends it: the media
// file first, then the reply parts.
static void flushOutbound() {
  nimbus::pollwatch::beat("replies");
  drainMedia();
  drainReplyQueue(true);
}

// ---- pollTask ---------------------------------------------------------------

// Check connectivity by IP - WiFi.status() can stay at 0 (WL_IDLE_STATUS) if the
// CONNECTED-event malloc failed while the device actually has an IP.
static bool wifiReady() {
  // Cast IP -> uint32 before comparing (arduino-esp32 3.1.x IPAddress operator!=
  // made `!= (uint32_t)0` ambiguous).
  return (uint32_t)WiFi.localIP() != 0u || WiFi.status() == WL_CONNECTED;
}

// The next cycle asks Telegram without a pause: a turn ended and nobody asked since. Never inside a backoff (that would
// spin), nor where no poll comes that could answer.
static bool askNow() {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return g_token.length() && s_afterTurn.owed() && g_backoff.mayPoll(millis());
#else
  return false;
#endif
}

void pollTask(void*) {
  s_loopMs = millis();
  bool haveToken = g_token.length() > 0;   // non-const: a live token swap updates it
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  otaupd::readStoredPrices();   // before the wait for Wi-Fi and the first turn (E2-SML4)
#endif
  while (g_running && !wifiReady()) {
    nimbus::pollwatch::beat("wifi wait");
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  vTaskDelay(pdMS_TO_TICKS(3000));   // let the association RX burst drain before first TLS

  // The ONE read of the stored offset: the RAM cursor is the truth from here on, and
  // the drain never re-reads NVS (the re-read after every drain is what turned a full
  // NVS into the 14 Oct replay loop; test_nvs_full pins this single read).
  g_cursor.seed(store::telegramOffset());
  publishPollStatus();
  if (haveToken) {
    alogf("telegram: poll start (offset=%ld) heap=%u", (long)g_cursor.offset(), ESP.getFreeHeap());
    // SECURITY: warn loudly if a token is set but the allowlist is empty - allowed()
    // now fails CLOSED (rejects all chats), so the bot is inert until an allowlist is set.
    if (store::telegramAllowlist().length() == 0)
      alog("telegram: SECURITY - allowlist EMPTY, rejecting ALL chats; set an allowlist to use the bot");
  } else {
    alog("telegram: no token - local turn processor only (console/web injects + job polling)");
  }

  int activeJobs = 0;
  while (g_running) {
    nimbus::pollwatch::beat("poll loop");
    s_loopMs = millis();   // lane DEGRADE: the loop is cycling
#if defined(NIMBUS_TEST)
    runTestStall();   // TGSTALL: the bench's stall, at the loop top like any staged work
#endif
    // Work staged for this task by another module (setStagedWork: an OTA check or
    // install whose own task did not fit). Here at the loop top every turn, job
    // dispatch and reply send of the previous cycle has returned, so it never runs
    // inside a turn or a helper dispatch and holds no TLS work slot from them. It
    // runs before the Wi-Fi wait below: without Wi-Fi it fails fast and frees the
    // OTA claim (USB updates take the same claim), as its own task would. One run
    // per cycle, and this cycle's Telegram poll is then a Check (an immediate
    // getUpdates, read whole): Telegram is served between runs however steady the
    // staged work, and what a run queued (an update notice) goes out with this
    // cycle's replies before the next run can start. Nothing pauses, stops or
    // restarts this task for it; turns and Telegram simply wait while it runs.
    const bool ranStaged = stagedWorkWaiting();
    if (ranStaged) {
      closePollSocket();   // one TLS session at a time: the staged work opens its own
      s_stagedRunning = true;   // lane DEGRADE: staged work is on this task (not a silent loop)
      nimbus::pollwatch::beat("staged work");   // lane TGSTALL; adjacent to g_stagedRun() (test_poll_watch_wiring)
      g_stagedRun();
      s_stagedRunning = false;
      s_loopMs = millis();
      if (!g_running) break;   // a quiesce arrived during the run: start nothing new
    }

    if (!wifiReady()) {
      closePollSocket();
      nimbus::pollwatch::beat("wifi wait");
      vTaskDelay(pdMS_TO_TICKS(2000));
      continue;
    }

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    if (s_accessUnread && millis() - s_accessTriedMs >= kAccessRetryMs) s_allowReload = true;
#endif
    takeAccess();
    dropOtherTrust();

    // Live token swap: close the OLD bot's long-poll socket, adopt the new token,
    // and RESET the getUpdates offset - the stored offset belongs to the old bot,
    // and a stale high offset on a fresh bot silently skips every message forever
    // (the "changed the token but still can't communicate" failure). The reset goes
    // through the cursor; its stored 0 is an erase, which lands on a full NVS too.
    // The old 409-Conflict fight with the other device dies with the socket, and the
    // old bot's backoff with it.
    if (s_tokenSwap) {
      s_tokenSwap = false;
      closePollSocket();
      g_token = s_newToken;
      haveToken = g_token.length() > 0;
      g_cursor.reset();
      persistOffset();
      g_polledOk = false;
      g_backoff.onOk();
      if (g_replyStage) g_replyStage->wait.onOk();
      // The old bot's held page goes with it, and what was fetched for it: the new bot's update ids are other messages'.
      g_receiver.forgetHold();
      g_pubHolding = false;
      heldItems(nimbus::net::TgCycle::Kind::Idle, nullptr);
      // The new token is unproven: the old bot's auth-fail streak must not carry
      // over (nor claim the new token rejected before it has even been polled).
      g_authDetect.reset();
      g_authRejected = false;
      alogf("telegram: token swapped live - %s (offset reset)",
            haveToken ? "polling the new bot" : "token cleared, poll idle");
    }

    // Telegram long-poll: ONLY with a token. Without one the task still runs so
    // console/web-injected turns and background job polling execute off the main
    // loop (no watchdog reboot on a multi-second turn).
    // CUM-462: a waiting local turn (voice / web / serial) sets this cycle's plan
    // (tg_poll_sched.h): Skip the poll and run the turn below at once - or, right
    // after a skip, Check Telegram first with an immediate getUpdates, so Telegram
    // is served at least every other cycle.
    nimbus::net::TgPoll plan =
        haveToken ? g_pollSched.plan(localTurnWaiting()) : nimbus::net::TgPoll::LongPoll;
    if (haveToken && ranStaged) plan = nimbus::net::TgPoll::Check;   // Telegram's turn first
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    plan = s_afterTurn.plan(plan);
    if (haveToken && s_archiveOwes && plan == nimbus::net::TgPoll::LongPoll) plan = nimbus::net::TgPoll::Check;
#endif
#if defined(NIMBUS_TEST)
    // A held settle-marked injected page is re-checked at the settle pace, not after a
    // long-poll: the poll is an immediate one while it is held.
    if (haveToken && plan == nimbus::net::TgPoll::LongPoll && settleInjectHeld()) plan = nimbus::net::TgPoll::Check;
#endif
    // Inside a getUpdates backoff the cycle does not poll (a local turn still runs).
    if (haveToken) plan = nimbus::net::tgPlanWithBackoff(plan, g_backoff.mayPoll(millis()));
    if (haveToken && plan == nimbus::net::TgPoll::Skip) {
      closePollSocket();   // a skipped poll (a local turn, or a backoff) frees the TLS session
    } else if (haveToken) {
      // Shorten the long-poll while jobs run so the loop cycles + delivers results,
      // but not too short (each cycle's TLS churn drains heap on the no-PSRAM board).
      // While an offset write is owed (a full NVS) it ends when the retry is due. A
      // Check asks for timeout 0.
      int waitS = activeJobs > 0 ? 18 : TELEGRAM_LONG_POLL_TIMEOUT_S;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
      // Lane E2-TLS1: an agent's end is noticed by asking for it, so the poll ends when the next agent is to be asked.
      if (activeJobs > 0) waitS = nimbus::net::tgPollBesideAgentsS(agent::orchestrator::msToNextAgentLook(), waitS);
#endif
      int longPollS = nimbus::net::tgPollTimeoutS(plan, g_cursor.longPollS(waitS, millis()));
      nimbus::net::TgPollOutcome outcome = nimbus::net::TgPollOutcome::Transient;
      bool yielded = false;   // CUM-462: the wait was given up for a waiting local turn
      int retryAfterS = -1;
      int n = drainAndDispatch(longPollS, &outcome, yielded, retryAfterS);
      // CUM-308: fold this cycle's auth classification into the debounce and
      // publish the honest verdict. A revoked token (repeated 401/403) flips
      // g_authRejected within a few cycles; a 409 conflict or a transient network
      // error never does; the next successful poll clears it immediately.
      const bool wasRejected = g_authRejected;
      g_authRejected = g_authDetect.update(outcome);
      if (g_authRejected != wasRejected)
        alogf("telegram: token %s", g_authRejected ? "REJECTED (auth failing) - set a new bot token"
                                                   : "auth recovered - token accepted again");
      noteDrainResult(n, yielded, retryAfterS);

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
      // Free the single arena before ANY non-poll TLS this cycle: active-job polling, a
      // queued reply, or an injected message. A held page keeps it open otherwise.
      // The new engine needs none of it: whatever this task dials closes the link first (beforeTlsDial, TgLink::say),
      // and a link nothing dials past stays open, also while an agent runs (lane E2-INT630).
      if (g_pollScOpen && (g_activeJobs > 0 ||
                           (g_replyQ   && uxQueueMessagesWaiting(g_replyQ)   > 0) ||
                           (g_inboundQ && uxQueueMessagesWaiting(g_inboundQ) > 0)))
        closePollSocket();
#endif
    }

    // The stored offset follows the RAM cursor (a newly acked page now; while a write
    // is owed, at most one retry a minute - also on cycles that skipped the poll). Never
    // while a page is held: a hold stores nothing (it acked nothing either).
    if (haveToken && !g_receiver.holding()) persistOffset();

    // Quiesce: once asked to stop, start NO new work this cycle (an injected local
    // turn, a voice note or file, job polling, reply sends). It all stays queued and
    // the factory reset discards it with the restart. Without this the reset's own
    // quiesce could start a turn and then time out on it.
    if (!g_running) break;

#if defined(NIMBUS_TEST)
    drainInjectedPage();    // a test build's TGINJECT page, if one is waiting
    drainSettledInject();   // and its settle-marked pages, held like a polled page
#endif

    // Dispatch injected inbound messages (console TURN / web / voice) - ALWAYS.
    // CUM-398: batch them the same way as Telegram - a burst of injects for one chat
    // becomes ONE turn per chat. The staging slot is single-consumer (tg_poll only)
    // and lives in PSRAM (N7), off the scarce internal heap; a null (no PSRAM) leaves
    // messages queued for the next cycle. The accumulated batch also rides PSRAM
    // (g_batch / WorkingAllocator), so this adds no internal-SRAM pressure.
    if (g_inboundQ && g_cb) {
      nimbus::pollwatch::beat("local turn");
      InboundMsg* im = ensureInboundStage();
      if (im) {
        g_batch.clear();
        bool runStagedDirectly = false;   // the deferred message could not be re-queued
        [[maybe_unused]] bool runAloneAfter = false;   // the same of a message that is a turn of its own
        while (xQueueReceive(g_inboundQ, im, 0) == pdTRUE) {
          const char* from = im->from[0] ? im->from : im->chatId;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
          // Lane E2-IN1: one that is a turn of its own runs in its place: after the ones before it, or next cycle at the front.
          if (im->whole || im->files) {
            if (g_batch.empty()) ranAlone(*im);
            else if (xQueueSendToFront(g_inboundQ, im, 0) != pdTRUE) runAloneAfter = true;
            break;
          }
#endif
          if (g_batch.add(im->chatId, from, im->text) == nimbus::orch::BatchAdd::Deferred) {
            // A cap fired: put this message back at the FRONT (order preserved) to
            // handle next cycle. This usually has room (we just received a slot), but a
            // concurrent producer (injectMessage from web/serial/voice) can refill the
            // queue in between, so the send CAN fail - do NOT ignore it and drop the
            // message. On a full queue, run this staged message as its own turn below
            // (after the batch's turns), so it is never silently lost.
            if (xQueueSendToFront(g_inboundQ, im, 0) != pdTRUE) {
              alog("telegram: inbound queue full on re-serve; running the staged message now");
              runStagedDirectly = true;
            }
            break;
          }
          // Batched into this drain's turns. The CUM-462 seam: inject -> drain time.
          alogif("telegram: local turn from %s waited %lu ms", from,
                 (unsigned long)(millis() - im->queuedAt));
        }
        for (size_t i = 0; i < g_batch.turnCount(); ++i)
          g_cb(String(g_batch.turnFromAt(i)), String(g_batch.chatIdAt(i)),
               String(g_batch.render(i).c_str()));
        g_batch.clear();
        // im still holds the un-requeued message (the loop broke without overwriting
        // it); run it as its own turn now that the batch's turns have freed the caps.
        if (runStagedDirectly)
          g_cb(String(im->from[0] ? im->from : im->chatId), String(im->chatId), String(im->text));
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
        if (runAloneAfter) ranAlone(*im);
#endif
      }
    }

    // Lane RB-TS1: a cycle that embedded a held text (warmHeldText, about 2 s) goes
    // straight back to the held page instead of also running the cycle's media, jobs,
    // notices, replies, archive and pause: the hold's windows run from first sight, so
    // the page is looked at again on time and the hold ends when it would have.
    if (s_warmedThisCycle) {
      s_warmedThisCycle = false;
      continue;
    }

    nimbus::pollwatch::beat("media out");
    if (haveToken) drainMedia();    // outbound media (device -> owner); own TLS

    // Advance background jobs (orchestrator::pollJobs) - synchronous, this task.
    // This is where a turn (incl. the full tool loop) runs, so it is the deepest
    // this stack gets (the staged OTA run at the loop top is shallower, and the
    // lifetime mark sampled here covers it too). Sample the high-water AFTER it and
    // surface the WORST seen, so the stack size is set from real peaks, not a guess -
    // and so a stack creeping toward the canary is visible long before it overflows
    // (that overflow is the recurring crash(panic); see POLL_STACK_BYTES).
    nimbus::pollwatch::beat("jobs");
    activeJobs = g_tick ? g_tick() : 0;
    g_activeJobs = activeJobs;
    {
      // uxTaskGetStackHighWaterMark returns the MINIMUM free stack ever seen, in
      // StackType_t units - which is uint8_t on the Xtensa ESP32-S3 port (see
      // portmacro.h portSTACK_TYPE), i.e. already BYTES, the same unit as
      // POLL_STACK_BYTES. g_pollStackMinFree keeps the smallest (worst) headroom.
      uint32_t freeBytes = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
      if (freeBytes < g_pollStackMinFree) {
        g_pollStackMinFree = freeBytes;
        alogf("tg_poll stack: min free %u B of %u (worst)", (unsigned)freeBytes,
              (unsigned)POLL_STACK_BYTES);
      }
    }

    // The notice pumps run with or without a token (storm leg a, run 3): the
    // owner chat comes from the allowlist, not the token, and the notice's row
    // (captured by the senders) is the unarmed owner's channel. A token only
    // adds the real Telegram send on top of the row.
    sendStorageNotice();      // once per boot, after a failed NVS write
    sendFileStoreNotice();    // once per full-store episode an assistant save raised

    // Drain reply queue. With a token, deliver to Telegram (retry a few times on a
    // transient TLS failure). Without a token the reply was already mirrored to
    // serial by the send sink, so drain-and-discard to keep the queue from backing up.
    // A part that failed stays at the FRONT (lane RB-Q1c: the parts of a long reply carry
    // no number); the drain stops there and the next cycle retries it (lane RB-TS1).
    nimbus::pollwatch::beat("replies");
    drainReplyQueue(haveToken);

    // Telegram archive: queued outbound items, unfinished media downloads (on this
    // task's single TLS session, after the replies above went out), storage pressure.
    nimbus::pollwatch::beat("archive");
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    // Over the link: nothing to close. Not while a page is held (its own items come first) nor before Telegram was asked
    // after a turn (messageWaiting), and one file a cycle, with Telegram asked between two: a message that waits is not
    // kept waiting by an album's full sizes.
    s_archiveOwes = agent::tgarchive::tick(g_token, [] { return idleWaitEnds() || messageWaiting(); }, nullptr);
#else
    agent::tgarchive::tick(g_token, &idleWaitEnds, &closePollSocket);
#endif

    // Quiesce tighten (verifier round 2): a stop that ended the long-poll above
    // should not run another drain/turn cycle before the exit check - the
    // factory reset is waiting on this task.
    if (!g_running) break;
    // A held page re-polls after the settle pace (shorter at the end of its window);
    // otherwise the normal pause. Either ends for a local turn (CUM-462).
    // After a turn there is none (engine 2): what was sent during it waits at Telegram.
    idlePause(askNow() ? 0 : heldRepollMs(activeJobs > 0 ? 600 : TELEGRAM_POLL_INTERVAL_MS));
  }
  // Publish "gone" BEFORE self-deleting so quiesce() can poll the handle without
  // touching a dead task's state. Queues are deliberately left alive (reboot or
  // a fresh begin() follows; deleting them here is the stop()-crash in reverse).
  nimbus::pollwatch::disarm();   // it stops on purpose: the liveness guard stands down
  g_task = nullptr;
  nimbus::sysreap::endThisTask();   // E2-M1: the loop deletes it, never IDLE0 (crash c1efeadf)
}

}  // namespace

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-DEV: the engine-2 seam's way in (telegram.h); the bodies sit in the file's own namespace.
nimbus::orch::SeenIndex& seenIndex() { return seenIndexRef(); }
std::vector<uint64_t> turnUpdateIds(const String& chatId) { return turnUpdateIdsImpl(chatId); }
std::vector<std::string> turnStoredPaths(const String& chatId) { return turnStoredPathsImpl(chatId); }
bool sendPart(const String& chatId, const std::string& part, bool mayWait) { return sendPartImpl(chatId, part, mayWait); }
bool sendResultPart(const String& chatId, const std::string& part, bool& left, uint8_t& unsure) {
  return sendResultImpl(chatId, part, left, unsure);
}
size_t replyRoom() { return g_replyQ ? uxQueueSpacesAvailable(g_replyQ) : 0; }
bool messageWaiting() {
  return nimbus::net::messageWaits(localTurnWaiting(), g_receiver.holding(), g_token.length() > 0, s_afterTurn);
}
void turnEnded() { s_afterTurn.turnEnded(); }
nimbus::net::TgLink& tgLink() { return theLink(); }
void dropLinkOfOtherTrust() { dropOtherTrust(); }
// Review T5: every TLS dial of the firmware asks here first (connectHost, src/sys/net_util.h), so whatever this task dials,
// its poll socket is closed before; another task's dial changes nothing (the socket is this task's alone).
void beforeTlsDial(const WiFiClientSecure& c) {
  if (&c != &g_pollSc && onTurnTask()) closePollSocket();
}
#endif

// ---- lane PROG: the running turn's round-boundary signals --------------------
// All of this runs on the poll task (the turn's own task) at a round boundary,
// where no provider request is in flight, so never a second resident session: on the
// earlier engine each signal opens its own SHORT TLS session, sequentially, and closes
// it; on the new one they go over the link, which the provider's dial closes. The
// real case (Lumi, 4 Nov) ran 5 min 12 s with no visible sign of work while the
// owner watched a frozen chat.

// A real Telegram chat id is digits (with an optional leading '-' for groups);
// the web/serial/voice pseudo-channels ("web", "serial", ...) must not reach
// the Telegram API.
static bool realChatId(const char* chatId) {
  if (!chatId || !chatId[0]) return false;
  for (const char* p = chatId; *p; ++p)
    if (!((*p >= '0' && *p <= '9') || (p == chatId && *p == '-'))) return false;
  return true;
}

// The typing keep-alive between every tool round and provider request: the same
// rate-limited indicator the media path uses (Telegram shows it ~5 s), so a
// long turn never stops looking alive on the chat it is answering.
void turnTyping(const String& chatId) {
  if (!enabled() || !realChatId(chatId.c_str())) return;
  maybeTyping(chatId.c_str());
}

// The turn's ONE progress line, sent at once (the reply queue drains only after
// the turn, so a queued line would land after the answer it explains).
bool turnProgressLine(const String& chatId, const String& line, bool* left) {
  if (left) *left = false;
  if (!enabled() || !realChatId(chatId.c_str()) || !line.length()) return false;
  // sendNow, not doSendMessageRaw: the line is an outbound text the archive
  // keeps, like every other direct send (the archive-hook test walks the sites).
  // Lane ECHO fix pass: it is sent as a reply to the owner's message the turn
  // answers (s_turnMsgId), so it shows with context instead of floating.
  nimbus::net::TgSend proved = nimbus::net::TgSend::NotSent;
  // notice-route: the progress line: never stored, it is edited in place (deliver.h ProgressDeps)
  const bool ok = sendNow(chatId.c_str(), line.c_str(), s_turnMsgId, &proved);
  if (left) *left = ok || nimbus::net::tgSendLeftDevice(proved);   // refused or answer lost: it left the device
  return ok;
}

// A message that arrived while the turn runs is invisible until the next poll
// (the poller is the turn), so at a boundary the turn PEEKS at the pending
// updates - getUpdates at the current offset with timeout=0, offset NOT
// advanced, so the post-turn poll still processes every message normally - and
// acknowledges each one that arrived past the page being drained (the peek
// re-serves that page; its updates are this turn's own input, never queued).
// Rate-limited (PeekGate): a fast turn's boundaries are seconds apart and a peek that is
// not over an open session dials one.
static int32_t s_peekAckedId = 0;   // high-water: Telegram update ids only grow

// The updates that get the line: one a chat (the earlier engine: every message, as released).
static std::vector<const nimbus::tg::Update*> ackLines(const std::vector<const nimbus::tg::Update*>& queued) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return nimbus::net::peekLines(queued, [](const std::string& chat) { return isAllowed(String(chat.c_str())); });
#else
  std::vector<const nimbus::tg::Update*> out;
  for (const nimbus::tg::Update* u : queued)
    if (!u->edited && !u->chatId.empty() && isAllowed(String(u->chatId.c_str()))) out.push_back(u);
  return out;
#endif
}

int turnAckQueued() {
  if (!enabled() || !g_token.length()) return 0;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  dropOtherTrust();
  if (!s_peekGate.due(millis(), g_pollScOpen)) return 0;
#else
  if (!s_peekGate.due(millis())) return 0;
#endif
  std::vector<nimbus::tg::Update> ups;
  nimbus::orch::RawPage rp;
  bool yielded = false;
  fetchOnePage(g_cursor.offset(), /*longPollS=*/0, ups, rp, yielded);
  // Never hold the poll socket into the next provider request: one TLS session
  // at a time (the post-turn poll reconnects as it always did). On the new engine that
  // request's own dial closes it.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1
  closePollSocket();
#endif
  if (yielded || rp.fetchError) return 0;
  int acked = 0;
  // The peek re-serves the page being drained (the cursor advances only after the
  // drain): without the filter it would acknowledge the very message this turn is
  // answering - and every later bucket already batched - as "queued". The rule is
  // the portable, host-tested one (test_tg_peek).
  const auto toAck = nimbus::net::peekQueuedToAck(
      ups, s_peekAckedId, [](int32_t id) { return pageUpdate(id) != nullptr; });
  if (!toAck.empty()) s_peekAckedId = toAck.back()->updateId;   // in id order
  for (const nimbus::tg::Update* u : ackLines(toAck)) {
    // notice-route: the acknowledgement of a message its own turn stores next (a note would precede the message it answers)
    if (sendNow(u->chatId.c_str(), "Got it. The assistant answers this after what it's working on now."))
      acked++;
  }
  return acked;
}

// ---- public API -------------------------------------------------------------

void begin(const String& token, const String& allowlist, MessageCallback cb) {
  // The turn task ALWAYS runs in Orchestrator mode, even with no token: it is the
  // one place off the watchdog'd main loop where console/web-injected turns run
  // and background jobs poll. The token gates only the Telegram getUpdates
  // long-poll / voice / outbound sends (see pollTask). This is what lets a turn
  // (5-30 s of TLS) execute without rebooting the board.
  g_token     = token;   // may be empty
  g_allowlist = allowlist;
  g_owners    = store::telegramOwners();    // roles (owner vs member)
  g_public    = store::telegramPublic();   // P8
  g_cb        = cb;
  // Queue storage on PSRAM, not the scarce internal heap: the reply item is 4130 B
  // (a full 4 KB Telegram message) x depth 16 = ~66 KB - a big chunk of internal RAM
  // for a task-only (no-ISR) queue on the reply path where PSRAM latency is moot.
  // See docs/memory-model.md. Deleted with vQueueDeleteWithCaps in stop().
  g_replyQ    = xQueueCreateWithCaps(REPLY_QUEUE_DEPTH, sizeof(PendingReply), MALLOC_CAP_SPIRAM);
  if (!g_sendMx) g_sendMx = xSemaphoreCreateMutex();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!g_mediaQ) g_mediaQ = xQueueCreateWithCaps(MEDIA_QUEUE_DEPTH, sizeof(nimbus::net::MediaItem), MALLOC_CAP_SPIRAM);
#endif
  g_inboundQ  = xQueueCreateWithCaps(INBOUND_QUEUE_DEPTH, sizeof(InboundMsg), MALLOC_CAP_SPIRAM);
  // The inbound drain slot (PSRAM) up front, before the task starts: the idle waits
  // end early only for a message the drain can take (localTurnWaiting, CUM-462), so
  // the very first local turn after boot must find it allocated. A null here keeps
  // the old behavior (waits run full; the drain still retries the alloc lazily).
  ensureInboundStage();
  ensureReplyStage();   // the reply drain's slot, off tg_poll's stack (lane STACK)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Review S17: the files v6.1.0 staged an item in, left by a crash. This engine writes neither, so nothing else would
  // ever remove a voice note that lies there.
  for (const char* staged : {"/audio/tgattach.bin", "/audio/tgvoice.ogg"})
    if (LittleFS.exists(staged)) LittleFS.remove(staged);
#endif
  bootGuard();   // before the task: its counters are right from the first moment
  g_running   = true;
  BaseType_t ok = xTaskCreatePinnedToCore(pollTask, "tg_poll", POLL_STACK_BYTES,
                                          nullptr, 3, &g_task, 0);
  if (ok != pdPASS) {
    g_task = nullptr;
    g_startConcluded = true;   // concluded with no task: it will not come this boot (ruling 202)
    alogf("telegram: FAILED to create poll task (heap=%u)", ESP.getFreeHeap());
    return;
  }
  g_startConcluded = true;   // concluded with the task (g_task set above); set once, never cleared this boot
  nimbus::pollwatch::arm(g_task);   // lane TGSTALL: the loop task watches it from now on
  alogf("telegram: turn task up (%s)",
        token.length() ? "Telegram long-poll ON" : "local turns only, no token");
}

#if defined(NIMBUS_TEST)
void armTestStall(int kind) { s_testStall = kind; }
#endif

void setTick(TickCallback cb)   { g_tick = cb; }
void setSttSink(SttSink cb)     { g_stt = cb; }
void setAttachmentSink(AttachmentSink cb) { g_attachSink = cb; }
void setResetReason(int reason) { g_resetReason = reason; }

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SAY1: in a turn the file is uploaded now, behind what waits, and Telegram's answer is the result: what the turn does
// next (a delete, a new version, a restart, the caption's end) finds it in the chat, and the assistant hears of a failure.
// From another task, inside a drain or with the card held it waits, whole, or is refused with the reason.
static nimbus::net::MediaTake queueMedia(const String& chatId, const char* kind, const char* filePath, const String& caption,
                                         bool sd) {
  using nimbus::net::MediaTake;
  if (g_token.length() == 0) return MediaTake::NotSetUp;
  PsramItem<nimbus::net::MediaItem> item;
  if (!item.p || !g_mediaQ) return MediaTake::Full;
  if (!nimbus::net::fillMediaItem(*item.p, chatId.c_str(), kind, filePath, caption.c_str(), sd)) return MediaTake::Invalid;
  if (onTurnTask() && !s_draining && !agent::memory::cardLockHeldHere()) {
    drainMedia();
    nimbus::pollwatch::beat("media out");
    return nimbus::net::mediaTaken(sendMediaItem(*item.p, /*tell=*/false));
  }
  return xQueueSend(g_mediaQ, item.p, 0) == pdTRUE ? MediaTake::Queued : MediaTake::Full;
}
#else
static bool publishMedia(const String& chatId, const char* kind, const char* filePath,
                         const String& caption, bool sd, bool refuseIfBusy) {
  if (g_token.length() == 0 || !filePath || !filePath[0]) return false;
  if (strcmp(kind, "document") && strcmp(kind, "photo") && strcmp(kind, "voice") &&
      strcmp(kind, "audio")) return false;
  portENTER_CRITICAL(&g_mediaMux);
  if (refuseIfBusy && g_media.set) {   // E1 files.send: never silently DROP a queued
    portEXIT_CRITICAL(&g_mediaMux);    // artifact (the legacy overwrite is fine for
    return false;                      // rare owner-facing TTS/console sends)
  }
  chatId.toCharArray(g_media.chatId, sizeof(g_media.chatId));
  strncpy(g_media.kind, kind, sizeof(g_media.kind) - 1); g_media.kind[sizeof(g_media.kind) - 1] = 0;
  strncpy(g_media.path, filePath, sizeof(g_media.path) - 1); g_media.path[sizeof(g_media.path) - 1] = 0;
  caption.toCharArray(g_media.caption, sizeof(g_media.caption));
  g_media.sd = sd;
  g_media.set = true;   // published LAST - picked up by drainMedia() next poll cycle
  portEXIT_CRITICAL(&g_mediaMux);
  return true;
}
#endif

bool onTurnTask() { return g_task != nullptr && xTaskGetCurrentTaskHandle() == g_task; }

MediaReceipt sendMediaNow(const String& chatId, const char* kind, const char* filePath,
                          const MediaOptions& opt) {
  MediaReceipt out;
  if (!onTurnTask()) {
    out.error = "the upload can run only on the Telegram task, inside a turn";
  } else if (g_token.length() == 0) {
    out.error = "no Telegram bot token is set";
  } else if (!filePath || !filePath[0] || !kind ||
             (strcmp(kind, "document") && strcmp(kind, "photo") && strcmp(kind, "voice") &&
              strcmp(kind, "audio"))) {
    out.error = "nothing to upload";
  }
  if (out.error.length()) {
    alogf("telegram: media upload refused (%s)", out.error.c_str());
    return out;
  }
  size_t bytes = 0;
  int status = -1;
  const nimbus::net::TgReceipt r =
      uploadMedia({chatId.c_str(), kind, filePath, opt.caption, false, opt.uploadName, opt.title}, &bytes, &status);
  out.ok = r.ok;
  out.unsure = !r.ok && nimbus::net::classifyTgSend({status >= 0, status >= 0, status}) == nimbus::net::TgSend::Unconfirmed;
  out.messageId = r.messageId;
  out.bytes = bytes;
  out.error = r.error.c_str();
  // Archive what was delivered. On this task the hook copies the file before it
  // returns, so the caller may delete it afterwards.
  if (r.ok)
    agent::tgarchive::onOutboundMedia(chatId, kind, filePath, false,
                                      String(opt.caption ? opt.caption : ""));
  return out;
}

bool sendMedia(const String& chatId, const char* kind, const char* filePath,
               const String& caption) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return queueMedia(chatId, kind, filePath, caption, /*sd=*/false) == nimbus::net::MediaTake::Queued;
#else
  return publishMedia(chatId, kind, filePath, caption, /*sd=*/false, /*refuseIfBusy=*/false);
#endif
}

nimbus::net::MediaTake sendMediaSd(const String& chatId, const char* kind, const char* filePath,
                 const String& caption) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return queueMedia(chatId, kind, filePath, caption, /*sd=*/true);
#else
  return publishMedia(chatId, kind, filePath, caption, /*sd=*/true, /*refuseIfBusy=*/true) ? nimbus::net::MediaTake::Queued
                                                                                           : nimbus::net::MediaTake::Full;
#endif
}

#if defined(NIMBUS_TEST)
// A settle-marked page opens with exactly this (see s_settlePages).
static constexpr char kSettleMark[] = "{\"ok\":true,\"settle\":true,";

static bool settleMarked(const char* body, size_t len) {
  const size_t mark = sizeof(kSettleMark) - 1;
  return len > mark && memcmp(body, kSettleMark, mark) == 0;
}

// Hold a settle-marked page with the others (false: a plain page is running, the held
// pages were dispatched and run, or kSettleInjectMax are held).
static bool holdSettlePage(char* copy, size_t len) {
  portENTER_CRITICAL(&s_settleMux);
  const bool take = !s_settleRunning && s_settleCount < kSettleInjectMax;
  if (take) {
    s_settlePages[s_settleCount++] = HeldPage{copy, len};
    s_settleFresh = true;
  }
  portEXIT_CRITICAL(&s_settleMux);
  return take;
}

bool injectRawUpdates(const char* body, size_t len) {
  if (!body || len == 0 || len > kRawInjectMax) return false;
  char* copy = (char*)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
  if (!copy) return false;
  memcpy(copy, body, len);   // outside the lock: a 64 KB copy must not run with interrupts off
  copy[len] = 0;
  if (settleMarked(copy, len)) {
    portENTER_CRITICAL(&s_rawMux);
    const bool plainRunning = s_rawInject != nullptr;
    portEXIT_CRITICAL(&s_rawMux);
    const bool held = !plainRunning && holdSettlePage(copy, len);
    if (!held) heap_caps_free(copy);
    return held;
  }
  const bool settling = settleInjectHeld();
  portENTER_CRITICAL(&s_rawMux);
  const bool busy = settling || s_rawInject != nullptr;
  if (!busy) {
    s_rawInject = copy;
    s_rawInjectLen = len;
  }
  portEXIT_CRITICAL(&s_rawMux);
  if (busy) heap_caps_free(copy);
  return !busy;
}

// TGINJECT (the console verb): the same seam, with the counts read here by the same
// parser so the console line says what was staged.
String injectRawPage(const String& body) {
  std::vector<nimbus::tg::Update> ups;
  bool ok = false, trunc = false;
  if (!nimbus::tg::parseUpdates(body.c_str(), body.length(), ups, ok, trunc) || !ok)
    return String("TGINJECT parse FAILED ok=") + (ok ? 1 : 0) + " trunc=" + (trunc ? 1 : 0);
  if (body.length() > kRawInjectMax) return "TGINJECT refused: page larger than 64 KB";
  if (!injectRawUpdates(body.c_str(), body.length()))
    return "TGINJECT busy: the previous page is still running (or no PSRAM)";
  int media = 0, text = 0;
  for (const auto& u : ups) {
    if (u.attachment.kind != nimbus::tg::Attachment::Kind::None) media++;
    else if (u.text.size()) text++;
  }
  return String("TGINJECT queued parsed=") + (unsigned)ups.size() + " text=" + text + " media=" + media +
         (settleMarked(body.c_str(), body.length()) ? " settle=1" : "");
}
#endif  // NIMBUS_TEST

bool injectMessage(const String& chatId, const String& text, const String& files) {
  if (!g_inboundQ) return false;
  PsramItem<InboundMsg> item;   // ~4.1 KB the queue copies: PSRAM, not the caller's stack
  if (!item.p) {
    alogf("telegram: no memory to queue a message for %s", chatId.c_str());
    return false;
  }
  InboundMsg& im = *item.p;
  chatId.toCharArray(im.chatId, sizeof(im.chatId));
  // For pseudo-channels the sender IS the channel ("web"/"voice"/"serial") - the
  // drain forwards it as `from`, so the episodic capture labels the origin honestly.
  chatId.toCharArray(im.from, sizeof(im.from));
  text.toCharArray(im.text, sizeof(im.text));
  im.queuedAt = millis();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  im.whole = text.length() >= sizeof(im.text) ? psramText(text) : nullptr;
  im.files = files.length() ? psramText(files) : nullptr;
  if ((files.length() && !im.files) || (text.length() >= sizeof(im.text) && !im.whole)) {   // never a cut one
    alogf("telegram: no memory to queue a message for %s", chatId.c_str());
    freeOwned(im);
    return false;
  }
#else
  (void)files;
#endif
  // Report a full queue instead of dropping in silence: the caller decides what
  // the sender is told (the web/serial/voice surfaces surface it; a drop that
  // nobody can see is the bug this replaces).
  if (xQueueSend(g_inboundQ, &im, 0) != pdTRUE) {
    alogf("telegram: inbound queue FULL - dropped a message for %s", chatId.c_str());
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    freeOwned(im);
#endif
    return false;
  }
  return true;
}

// "Enabled" = the turn task is up AND a token is configured, i.e. Telegram is
// actually usable for send/receive. The task also runs token-less (local turns),
// but that is not "Telegram enabled" for the capability manifest's purposes.
bool enabled() { return g_task != nullptr && g_token.length() > 0; }

void applyToken(const String& token) {
  token.toCharArray(s_newToken, sizeof(s_newToken));
  s_tokenSwap = true;   // drained on the poll task's next loop (within ~one poll cycle)
}

// ---- P8: live allowlist + first-message approval (web surface) --------------
// Hand-built JSON (this TU deliberately avoids ArduinoJson to protect the poll
// task's mbedTLS stack). Only "/\ and control chars need escaping in our fields.
static void jsonEsc(String& out, const char* s) {
  for (; *s; ++s) {
    char c = *s;
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if ((unsigned char)c < 0x20) { /* drop other control chars */ }
    else out += c;
  }
}
String pendingJson() {
  // Snapshot under the lock (no heap work inside the critical section), then
  // serialize outside it.
  Pending snap[5];
  int n;
  portENTER_CRITICAL(&s_tgMux);
  n = s_pendCount;
  for (int i = 0; i < n; i++) snap[i] = s_pending[i];
  portEXIT_CRITICAL(&s_tgMux);
  String out = "[";
  for (int i = 0; i < n; i++) {
    if (i) out += ',';
    out += "{\"chatId\":\""; jsonEsc(out, snap[i].chatId);
    out += "\",\"name\":\"";  jsonEsc(out, snap[i].name);
    out += "\",\"preview\":\""; jsonEsc(out, snap[i].preview);
    out += "\"}";
  }
  out += "]";
  return out;
}

bool isAllowed(const String& chatId) { return allowed(chatId); }   // for the web list badge
bool nobodyAllowed() { return !g_public && !firstListEntry(g_allowlist).length(); }

// Role check: is `chatId` an OWNER (may change settings / trigger OTA), vs a plain
// allow-listed MEMBER (conversational turns only)? An owner MUST first be allow-
// listed. If the owners list is empty (the common single-account setup), the FIRST
// allow-list entry is the owner - so an existing device keeps working and only its
// primary account can do sensitive things until the owner explicitly assigns roles
// in the web UI. Poll-task-owned reads (g_owners/g_allowlist), same as allowed().
bool isOwner(const String& chatId) {
  if (!allowed(chatId)) return false;          // must be allow-listed at all
  String owners = g_owners; owners.trim();
  if (owners.length() == 0) {                  // default: first allow entry is owner
    const String firstId = firstListEntry(g_allowlist);
    return firstId.length() > 0 && firstId == chatId;
  }
  int start = 0;                               // walk the explicit owners list
  while (start < (int)owners.length()) {
    int end = owners.indexOf(',', start);
    if (end < 0) end = (int)owners.length();
    String entry = owners.substring(start, end); entry.trim();
    if (entry == chatId) return true;
    start = end + 1;
  }
  return false;
}


// Signal the poll task to re-read the allowlist + public flag from NVS (after the
// web task has written them). Applied within one poll cycle - no reboot.
void reloadAllowlist() { s_allowReload = true; }
uint32_t pollStackMinFree() { return g_pollStackMinFree; }
bool pollEverOk() { return g_polledOk; }

// Approve a pending sender: append to the allowlist NVS (+ display name), drop it
// from the pending ring, and hot-reload. Idempotent. False when the allowlist did not
// store (a full NVS): the sender stays pending, nothing is half-approved, and the
// route's SaveScope answers 507.
bool approvePending(const String& chatId, const String& name, std::string& words) {
  if (chatId.length() == 0) return false;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // E2-SML2: the list and the chat's row in one step; the first person's chat is the owner's, an admin.
  nimbus::sys::SaveScope save;
  const std::string id(chatId.c_str());
  if (!agent::orchestrator::changePeople(nimbus::orch::people::Act::Allow, id, nimbus::orch::Role::User, words) || save.failed())
    return false;
#else
  (void)words;
  String al = store::telegramAllowlist();
  // already present?
  bool present = false;
  { int s = 0; while (s < (int)al.length()) { int e = al.indexOf(',', s); if (e < 0) e = al.length();
      String t = al.substring(s, e); t.trim(); if (t == chatId) { present = true; break; } s = e + 1; } }
  if (!present) al = al.length() ? (al + "," + chatId) : chatId;
  if (!store::setTelegramAllowlist(al)) return false;
#endif
  if (name.length()) {   // display sidecar "id:name,..."
    // The name is the sender's ATTACKER-CONTROLLED Telegram display name - strip
    // the ',' and ':' delimiters so it can't corrupt/spoof the "id:name,..."
    // parsing (prism; display-only, but keep it clean).
    const String safe(nimbus::store::telegramDisplayName(std::string(name.c_str())).c_str());
    // Upsert, not append: the old blind append meant a re-approve with a new name
    // never renamed (the reader matched the first entry) and the blob grew forever.
    // A name that did not store is display-only; the ledger reports it (507).
    (void)store::replaceTelegramName(chatId, safe);
  }
  pendingRemove(chatId.c_str());
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
  reloadAllowlist();
  // The owner rule from the lists just stored: this runs on the web task, and the poll
  // task's copies (isOwner) neither hold this chat yet nor may be read from here.
  const std::string id(chatId.c_str());
  agent::orchestrator::tenantApproved(
      id, nimbus::orch::telegramOwnerOf(std::string(al.c_str()), std::string(store::telegramOwners().c_str()), id));
#endif
  return true;
}

void denyPending(const String& chatId) { pendingRemove(chatId.c_str()); }   // session tombstone

// A reply's parts go into the queue together or not at all (lane RB-TS1,
// nimbus::net::queueTgParts): the producers' lock is held across each room check and
// the pushes after it, and the poll task only takes parts out, so the room seen is the
// room there. The lock is held only for that (never while waiting for room), so a
// block=false caller waits at most a few ms for it. `wait` bounds the wait for room;
// false (nothing queued, logged) when there is none.
// `buttons` (not null: lane E2-ASK2): the parts go as they are, these under the last one; each carries the card's number.
static bool queueReplyParts(const String& chatId, const std::vector<std::string>& parts, TickType_t wait,
                            bool turnAnswer, PendingReply& r, const nimbus::net::TgButtons* buttons = nullptr) {
  const TickType_t until = xTaskGetTickCount() + wait;
  bool ok = false, busy = false;
  for (;;) {
    if (!g_sendMx || xSemaphoreTake(g_sendMx, pdMS_TO_TICKS(20)) != pdTRUE) {
      busy = true;
      break;
    }
    ok = nimbus::net::queueTgParts(
        parts.size(), [] { return (size_t)uxQueueSpacesAvailable(g_replyQ); },
        [&](size_t i) {
          memset(&r, 0, sizeof(r));   // not `r = PendingReply{}`: that temporary would sit on the stack
          chatId.toCharArray(r.chatId, sizeof(r.chatId));
          // A part is at most kTelegramPartBytes (4,000 B) plus the overflow note: it fits the slot.
          snprintf(r.text, sizeof(r.text), "%s", parts[i].c_str());
          r.answerEnd = turnAnswer && i + 1 == parts.size();
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
          r.asIs = buttons != nullptr;
          if (buttons) r.buttons = *buttons;
          if (i + 1 < parts.size()) r.buttons.set = 0;
#else
          (void)buttons;
#endif
          return xQueueSend(g_replyQ, &r, 0) == pdTRUE;
        },
        [] { return false; });   // no room: the lock is given up below before any wait
    xSemaphoreGive(g_sendMx);
    if (ok || (int32_t)(xTaskGetTickCount() - until) >= 0) break;
    vTaskDelay(pdMS_TO_TICKS(5));
  }
  if (busy) {
    alogf("telegram: reply for %s not queued (the queue is busy)", chatId.c_str());
    return false;
  }
  if (!ok)
    alogf("telegram: reply queue full - %u part%s for %s not queued", (unsigned)parts.size(),
          parts.size() == 1 ? "" : "s", chatId.c_str());
  return ok;
}

static bool s_answerNext = false;   // sendTurnAnswer -> send on the poll task (lane RB-TS1)

bool sendTurnAnswer(const String& chatId, const String& text) {
  s_answerNext = onTurnTask();
  // notice-route: the turn's answer (stored by the turn) or a device line its sender records (the job hook: recordNotice)
  const bool queued = send(chatId, text, /*block=*/true);
  s_answerNext = false;
  return queued;
}

bool send(const String& chatId, const String& text, bool block) {
  const bool turnAnswer = s_answerNext && onTurnTask();   // sendTurnAnswer, this task only
  s_answerNext = false;   // this text only, not a send its flush might make
  if (!g_replyQ) return false;
  // Archive hook (outbound): the whole text, before it is split into parts.
  if (enabled()) agent::tgarchive::onOutboundText(chatId, text, "send");
  // block=true: wait up to 100 ms so a turn's reply isn't dropped on a full
  // queue. block=false: never wait - best-effort for the main render loop.
  const TickType_t wait = block ? pdMS_TO_TICKS(100) : 0;

  // The deliver function (lane RB-Q1c): the text made safe to display, cut into at most
  // kTelegramMaxParts parts of at most kTelegramPartBytes that are the text byte for byte
  // (the last one says so when the reply needed more); nimbusd sends the same parts.
  // Nothing to send is no message.
  const std::vector<std::string> parts = nimbus::orch::telegramParts(text.c_str());
  if (parts.empty()) return true;
  // Lane RB-TS1: inside a turn on this task the reply goes out now (sendsInline). This
  // task is the queue's one consumer, so a full queue is made room for by sending,
  // not by waiting.
  const bool now = sendsInline();
  if (now && uxQueueSpacesAvailable(g_replyQ) < parts.size()) flushOutbound();
  PsramItem<PendingReply> item;   // the queue copies it; PSRAM, not this (often deep) stack
  if (!item.p) return false;
  const bool queued = queueReplyParts(chatId, parts, now ? 0 : wait, turnAnswer, *item.p);
  if (now) flushOutbound();
  return queued;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
void answerTap(const std::string& queryId, const std::string& toast) {
  (void)tapAsk("/answerCallbackQuery?", nimbus::net::tgTapAnswer(queryId, toast), 3000);
}
void dropButtons(const std::string& chatId, int64_t messageId) {
  (void)tapAsk("/editMessageReplyMarkup?", nimbus::net::tgUrlValue(chatId).insert(0, "chat_id=") + "&message_id=" + std::to_string((long long)messageId), 3000);
}
bool editText(const std::string& chatId, int64_t messageId, const std::string& text) {
  if (!g_token.length()) return false;
  dropOtherTrust();
  const nimbus::net::LinkHead h = theLink().change([&] { return writeEdit(chatId.c_str(), messageId, text.c_str()); });
  theLink().end();
  if (h.status != 200) alogf("telegram: a message was not changed (%d)", h.status);
  return h.status == 200;
}

bool sendAsIs(const String& chatId, const String& text, const nimbus::net::TgButtons& buttons) {
  if (!g_replyQ || !chatId.length()) return false;
  // By size alone: what the deliver function takes out of a model's reply (its thinking, a tool call) is shown here as it stands.
  const std::vector<std::string> parts = nimbus::orch::splitDeliverable(text.c_str(), nimbus::orch::kTelegramPartBytes);
  PsramItem<PendingReply> item;
  if (!item.p || parts.size() > nimbus::orch::kTelegramMaxParts) return false;
  if (enabled()) agent::tgarchive::onOutboundText(chatId, text, "send");
  return parts.empty() || queueReplyParts(chatId, parts, 0, false, *item.p, &buttons);
}
#endif

// ⚠ UNSAFE while tg_poll is live: this deletes g_replyQ but does NOT join the
// poll task, so a still-running pollTask loop can call xQueueReceive on the now
// -NULL g_replyQ -> configASSERT(pxQueue) -> abort/reboot (caught live wiring an
// OTA-install "free heap" hook). No caller today. Before calling it again, make
// it join the task first (signal g_running, wait for the task to self-delete,
// THEN delete the queues) - or don't stop the poller at all.
void stop() {
  g_running = false;
  if (g_replyQ) { vQueueDeleteWithCaps(g_replyQ); g_replyQ = nullptr; }
}

bool quiesce(uint32_t timeoutMs) {
  nimbus::pollwatch::disarm();   // stopped on purpose: a turn the quiesce waits out is not a stall
  g_running = false;   // idlePause AND the long-poll wait end on this (the GiveUp
                       // path), so an idle task - token or not - joins within a
                       // slice or two; only a turn mid-provider-call holds it.
  const uint32_t t0 = millis();
  while (g_task != nullptr) {
    if (millis() - t0 >= timeoutMs) break;
    esp_task_wdt_reset();   // this runs ON the watchdog'd main task: a 7s wait
                            // without feeding starved the 8s loop WDT (verifier)
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return g_task == nullptr;
}

bool taskAlive() { return g_task != nullptr; }
bool startConcluded() { return g_startConcluded; }

Health health() {
  Health h;
  h.tokenSet = g_token.length() > 0;
  h.taskAlive = g_task != nullptr;
  h.authRejected = g_authRejected;
  h.fails = g_backoff.fails();
  h.idleMs = millis() - s_loopMs;
  h.busy = s_stagedRunning || agent::orchestrator::turnInFlight();
  return h;
}

void setStagedWork(bool (*pending)(), void (*run)()) {
  g_stagedPending = pending;
  g_stagedRun = run;
}

uint32_t consecutiveFails() { return g_backoff.fails(); }
int      activeJobCount()   { return g_activeJobs; }

PollStatus pollStatus() {
  PollStatus st;
  st.offsetSaved = g_pubOffsetSaved;
  st.offsetWrites = g_pubOffsetWrites;
  st.offsetWriteFails = g_pubOffsetWriteFails;
  st.staleDrops = g_pubStaleDrops;
  const int32_t left = (int32_t)(g_pubBackoffEnd - millis());
  st.backoffMs = left > 0 ? (uint32_t)left : 0;
  return st;
}

size_t turnMediaCount() { return s_turnMedia; }
const TurnMedia* turnMediaAt(size_t i) {
  return (i < s_turnMedia && g_slots) ? &g_slots[s_turnSlots[i]].media : nullptr;
}

GuardStatus guardStatus() {
  GuardStatus g;
  g.dupDrops = g_pubDupDrops;
  g.ceilingDrops = g_pubCeilingDrops;
  g.poisonAcks = g_pubPoisonAcks;
  g.tries = g_pubTries;
  g.holding = g_pubHolding;
  g.booted = g_pubBooted;
  g.kept = g_pubKept;
  return g;
}

// CUM-308: the debounced "the bot token was rejected" verdict. True only after a
// run of consecutive poll auth failures (401/403); a 409 conflict or a transient
// network error never sets it, and a successful poll clears it. The web/health
// surface reads this so a revoked token no longer reports "verified/live".
bool authRejected() { return g_authRejected; }

// Lane BUD: the turn the MessageCallback is running (the spending commands' replay and
// voice rules). Valid inside the callback only, on this task.
int64_t turnMessageDate() { return g_receiver.currentTurnDate(); }
// Lane ECHO fix pass: the message_id of the message the running turn answers.
int64_t turnMessageId() { return g_receiver.currentTurnMessageId(); }
bool inTelegramTurn() { return g_receiver.inTurn(); }
bool turnIsVoiceNote() {
  const size_t i = g_receiver.currentTurn();
  return i < g_batch.turnCount() && g_batch.voiceAt(i);
}

}  // namespace telegram
}  // namespace agent
