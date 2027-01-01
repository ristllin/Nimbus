// orchestrator_plain.cpp - the plain engine's device seam (engine 2). Lane E2-DEV binds the engine.
//
// An engine-2 device image (the *-e2 envs, -DNIMBUS_ENGINE=2) links this file instead of
// orchestrator_e1.cpp (tools/engine/engine1_only.txt). A person's message is one engine-2 turn:
// plain::ChatBinding (nimbus/harness/plain/chat_binding.h, a copy of nimbusd's one-chat rig) over
// the device's parts, each reused from engine 1 or an earlier lane:
//   - the platform hooks of orchestrator_e1.cpp's buildTurnDeps, plus PSRAM allocLarge/freeLarge;
//   - the shared TLS transport (transport_tls.h deviceTransport), wrapped only to read the memory
//     figures around each request;
//   - the head on its provider slot (lane E2-R8a, plain/head_slot.h: store::resolvedOrchHost, its key,
//     store::orchModel), the summarizer ladder (store::subModel of the head's provider, then of each
//     keyed provider of store::subPriority), the person's role (roleOfChat), the day start and rounds;
//   - the transcript on the card (tx_store_device.h, /mem/tx; RAM only with no card);
//   - a part goes out once: Telegram through telegram::sendPart (no second split), the web and
//     voice chats through the common deliver();
//   - the shared registry (memory::registry: note, the file tools, calc, web_search, more), compaction (plain_fold_device's two
//     files), suppression, the money guard and one breaker, the seen-index rebuild at boot;
//   - the earlier engine's conversation imported at each boot of a chat, and its standing rules
//     copied into pinned notes once per boot (migrate_device.h, lane E2-MIG).
// One resident chat (one arena, sized for the head): a message for another chat, another model
// or another role boots the binding again over the same card (the transcript is refilled).
// Every provider slot the released engine has: Anthropic, OpenAI, Mistral, Z.ai, a custom endpoint and
// the Cumulo router (lane E2-R8a); spend, park and price on the head's own provider.
// Lane E2-P-SUB binds sub-agents (plain/agents.h) over engine 1's job fabric: the shared journal on
// flash (orch_persist.h FlashJournalStore, g_journal) and the portable JobEngine with this engine's
// closures; agent_start, agent_list and agent_stop on the shared registry; pollJobs pumps the jobs
// between turns; a finished job's report is saved whole as agents/<id>-<name>.md and runs as one
// report turn in the chat that started it (never inside another turn).
// Lane E2-CHAT adds the owner's daily chat:
//   - the owner's slash commands never reach the model (commands_plain.cpp): engine 1's handlers
//     where the command does not depend on the engine; /clear, /compact and /budget act on engine 2;
//   - photos: the Telegram intake's photo set (agent::vision) as the message's image parts, the
//     bytes through the photo hook while the turn holds the set (chat_photos.h);
//   - skills: the skill files on the card (skills_device.h) in the index and, inject: context,
//     in their own room after the notes (one that does not fit is listed; nothing is said in the chat);
//   - usage: each turn filed once where the owner sees usage (store::recordProviderSpend);
//   - the progress line of a long Telegram turn (installProgress over turnProgressLine).
// Lane E2-SCHED binds the schedule entries (schedule_binding.h): pollJobs runs the loops tick, and
// its fire hook (injectScheduledTurn) boots the chat an entry delivers to. A reminder sends its
// stored text with no model request; a routine runs isolated on the small model through
// plain::runRoutine (its outbox and state on the card's /mem/routines), refused while the monthly
// limit holds. Engine 1's nightly upkeep record has nothing to run here.
#include "nimbus/sd_recovery.h"   // E2-B4: the flash-tier line
#include "orchestrator.h"
#include "orchestrator_common.h"   // g_fabric, g_sinks, g_sessMux, deliver, the voice flags

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "orchestrator_plain.cpp is the engine-2 seam: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include <Arduino.h>
#include <esp_attr.h>   // RTC_NOINIT_ATTR - the held-items mark (E2-BFIX1)
#include <esp_heap_caps.h>
#include <string.h>   // memcpy, strncpy - the staged update notice
#include <time.h>     // localtime_r, gmtime_r - utcOffsetAt

#include <atomic>
#include <esp_task_wdt.h>  // esp_task_wdt_reset - its bounded wait on the watched main loop
#include <memory>
#include <mutex>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "../sys/agent_log.h"
#include "../sys/config_nvs.h"      // deviceName - the resume's plain crash notice (E2-FIX12)
#include "../sys/crash_report.h"    // the crash journal of a person's turn, the kept notice (E2-FIX12)
#include "../sys/heap_watch.h"     // heapwatch::psramFirst - the turn's PSRAM-first switch
#include "nimbus/net/tg_reply_drain.h"   // sendTgResultParts (E2-RPT2)
#include "nimbus/request_memory.h"   // lane E2-M1: a request the device's own memory failed
#include "../sys/psram_static.h"   // the notice slot in PSRAM, as on engine 1
#include "files_subsystem.h"    // files::recentFiles - the file tools' recent-files list (E2-TOOLS)
#include <LittleFS.h>           // the jobs' stop list on flash (lane E2-P-SUB)
#include "agent_config.h"       // AGENT_MAX_ACTIVE_INFLIGHT, ORCH_DISPATCH_MIN_HEAP, AGENT_POLL_INTERVAL_MS
#include "../hw/selftest.h"     // localTimeStr - a job's finished record
#include "fs_atomic.h"          // writeFileAtomic - the jobs' stop list (lane E2-P-SUB)
#include "orch_persist.h"       // FlashJournalStore - the sub-agent journal (lane E2-P-SUB)
#include "nimbus/harness/plain/agents.h"   // the agent tools and the report turn (lane E2-P-SUB)
#include "nimbus/harness/plain/fetch_notes.h"   // fetchNote, ChatNotes - a download's outcome (E2-OWN1)
#include "nimbus/orch/action_rules.h"     // actionAllowed - the needs-you ask is the owner's (G42)
#include "nimbus/harness/plain/guards.h"   // kStuckArcMs - the stuck-turn reaper (G107)
#include "adapters/adapter_factory.h"      // backendHue - a sub-agent's ring colour (G40)
#include "../sfx/sound_fx.h"               // the spawn sound (G40), the turn cues (G41)
#include "nimbus/harness/plain/cues.h"     // G41: when a turn cue plays
#include "adapters/provider_file_fetch.h"  // captureProviderFile - a sub-agent's produced file (G44)
#include "skills.h"                        // skills::spawnCapsule - a skill in a sub-agent's brief (G46)
#include "nimbus/orch/failure_chain.h"     // sanitizeFailText, FailureChain::kTextMax - device.status lastFail (G63)
#include "nimbus/orch/head_switch.h"       // parkPause - providerPause (G87)
#include "nimbus/orch/budget.h"            // installedHistoryProfile - the owner's profile (G58)
#include "nimbus/orch/deliver_text.h"      // telegramParts - results that go out as they are (E2-RPT2)
#include "nimbus/orch/model_choices.h"     // effectiveModelChoices - a job's model (lane E2-P-SUB)
#include "nimbus/orch/model_selectable.h"  // PickRole
#include "adapters/image_vision.h"   // the photo set the Telegram intake keeps (R1)
#include "budget_command.h"     // noteTurnEnd - /model's last reply
#include "cache_tips_device.h"  // E2-DRM1: the daily check's records and its tick
#include "degraded_device.h"     // noteTurn: the head_fallback row (E2-PARK1)
#include "commands_plain.h"     // the owner's slash commands
#include "loops_subsystem.h"    // checkDue, routineGrants, quietHoursEndMinute (lane E2-SCHED)
#include "app_log_store.h"           // E2-ASK1: what ran after outside content
#include "tools_plain_connectors.h"  // connectorsdev::beforeTurn (E2-P-CONN1)
#include "connectors.h"               // attachList, attachBearer (E2-P-CONN2)
#include "nimbus/orch/connectors_wire.h"
#include "file_tools_device.h"  // tools::takeOutsideCall - the call just dispatched read outside content (E2-FSAFE)
#include "memory_subsystem.h"   // memory::captureMessage, memory::registry
#include "storage_tier.h"       // memory::importWaitsForCard (E2-CARD1)
#include "migrate_device.h"     // migratedev::fill, importRulesOnce - the earlier engine's history and rules
#include "connector_tools_dev.h"     // lane E2-C2: the connector line and tools
#include "history_tools_device.h"   // E2-SRCH: search and view
#include "nimbus/fault.h"       // FAULT sd: a card that is fitted but faulted
#include "nimbus/net/tg_settle.h"    // withoutCrossedNote: a history row keeps what was sent
#include "nimbus/sys/card_latch.h"   // E2-Z63: the latch and the gate, named when storage refuses with the card mounted
#include <solide/storage.h>          // E2-Z63: available(): the card is mounted
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/chat_commands.h"   // readGeneration, writeGeneration - /clear (P7)
#include "nimbus/harness/plain/held_mark.h"       // E2-Z34: the restart line's mark carries its boot
#include "nimbus/harness/plain/photo_copies.h"    // E2-FIX610: a conversation that is over keeps no copy
#include "nimbus/harness/plain/notices.h"         // E2-NTC1: the device's own messages in the conversation
#include "nimbus/orch/tx/old_engine.h"            // rowIdNumber (E2-NTC1)
#include "device_notice.h"                        // notice::drainStaged (E2-NTC1)
#include "app_log_store.h"                        // applog::anyChanged (E2-ASK2)
#include "asks_device.h"                          // the desk of what waits for the owner (E2-ASK2)
#include <algorithm>
#include "nimbus/harness/plain/chat_photos.h"
#include "nimbus/harness/plain/photo_caps.h"   // deviceViewCapacity (E2-PHO1)
#include "nimbus/harness/plain/flash_carry.h"   // E2-Z15 item 12: the carry to the card
#include "nimbus/harness/plain/head_gate.h"   // engine 1's gates: inbound screen, provider limit, park (E2-FIX14)
#include "nimbus/harness/plain/schedule_binding.h"   // reminder and routine fires (lane E2-SCHED)
#include "nimbus/harness/plain/surface.h"           // the web pages' asks, answered here (lane E2-P-SURF)
#include "safety_activity_store.h"   // safety::record - a call the rails refused (lane E2-P-SURF)
#include "nimbus/harness/plain/waiting.h"            // the messages kept during the read-in (E2-FIX13)
#include "nimbus/orch/turn_journal.h"              // kTurnSourceOwner - the crash journal (E2-FIX12)
#include "nimbus/orch/provider_caps.h"               // spendStop, dayStopLine (E2-SPD1)
#include "nimbus/orch/spend_ceiling.h"               // kSpendFrozenError - a routine waits while frozen
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope
#include "nimbus/harness/log.h"           // hlog::setSink - the harness lines into alog
#include "nimbus/orch/blob_store.h"        // blobPath - an earlier photo's stored copy
#include "../sys/config_nvs.h"   // sys::deviceName - engine 1's inbound-block line (E2-FIX14)
#include "nimbus/orch/moderation.h"   // ModGate, ModAction (E2-FIX14)
#include "nimbus/orch/no_dash.h"      // applyOutputFilters - the owner's output rules (E2-FIX14)
#include "prefs_subsystem.h"          // filtersForRole (E2-FIX14)
#include "version.h"                  // NIMBUS_FW_VERSION (E2-FIX14)
#include "notes_device.h"       // notesdev::pinnedNotesFor, notebook (the rails' pending shelf)
#include "tools_plain_skills.h"  // E2-P-SKILL: skill_save on the rails, the held notes' answers
#include "schedule_device.h"    // scheduledev::fire, host - the schedule entries (lane E2-SCHED)
#include "skills_device.h"      // skillsdev::chatSkills
#include "spend_ceiling_store.h"   // spend::frozen, spend::commit, spend::limitMicro
#include "store.h"              // the slot keys, orchModel, subModel, resolvedOrchHost
#include "provider_verify.h"    // customToolsVerified - a custom endpoint's tools (E2-R8a)
#include "nimbus/harness/plain/head_slot.h"   // headSlotFor - the head on its provider slot (E2-R8a)
#include "nimbus/orch/model_caps.h"           // caps::slotName - a slot's key (E2-R8a)
#include "nimbus/orch/model_catalog.h"        // parseModelStore - an unknown model marked unusable (E2-R8a)
#include "telegram.h"           // telegram::ownerChat, sendPart, turnUpdateIds, seenIndex
#include "photo_copy_step.h"    // E2-PHO3: photoCopyDue, photoCopyStep
#include "restart_store.h"      // E2-Z58: restartStoreAsked, restartStoreRun
#include "page_work.h"          // E2-LAT2: pageWorkWaiting
#include "../sys/restart_card.h"   // E2-Z58: the one restart handler (this step first, then the card part)
#include "../sys/tls_arbiter.h"    // E2-SML5: is a TLS work slot free
#include "nimbus/harness/providers.h"   // uploadTurnPhotos (E2-REP4), TurnPhotoIds
#include "transport_tls.h"      // deviceTransport, deviceProviderDeps
#include "tx_store_device.h"    // txdev::cardTxFiles
#include "truth_device.h"       // E2-Z8 G35: the truth check's probe and state
#include "tools_plain_device.h"  // tools::switchHead - device_control's deferred head switch (E2-P-TOOLS)
#include "nimbus/harness/jobs.h"  // keyFromTag - the head arc's ring key (E2-P-TOOLS)

namespace agent {
namespace orchestrator {

namespace {

namespace plain = agent::plain;

// Device copy (owner-facing, never model text), sent with system provenance. The owner's copy pass of 15 Dec 2026
// (lane E2-COPYA): what happened in the person's terms, the one next step, a support reference on an error.
constexpr const char* kTextModeLine =
    "Your own AI service hasn't been checked yet, so the assistant can only chat, not do things for you like "
    "reminders or notes. To check it, tap Save & Verify on the device's web page under Assistant > Models.";
// Lane E2-P-TOOLS: after a head switch the owner asked for, the model that answers from now on.
constexpr const char* kHeadSwitchedLine = "Done. From now on, %s answers you.";
// Lane E2-REP1: the switch was accepted but the device could not store it (the head is unchanged).
constexpr const char* kHeadNotSwitchedLine =
    "Couldn't switch the AI model. Try again, or change it on the device's web page under Assistant > Models. "
    "(ref S15)";
// Lane E2-FIX13: a message that arrives while the earlier conversation is read in is kept and answered
// by itself when the reading is done. The person is told once per chat (the first message kept). The owner's
// ruling of 14 Dec 2026: the device says "starting up".
constexpr const char* kReadingLine = "The assistant is still starting up. It will answer your messages in order in a moment.";
// The card did not store the kept message: it is still answered, unless the device restarts before.
constexpr const char* kReadingRamLine =
    "The assistant is still starting up and will answer in a moment. If the device restarts before then, send this "
    "again.";
// Not kept (ruling 116: the true cause and the way out): the list is full, or the card did not read it.
constexpr const char* kReadingFullLine =
    "The assistant is still starting up and many messages are already waiting, so this one wasn't kept. Send it "
    "again in a few minutes.";
constexpr const char* kReadingUnreadLine =
    "The assistant is still starting up and couldn't keep this message. Send it again in a few minutes. (ref S02)";
constexpr const char* kNoStartLine =
    "The assistant couldn't start this conversation. Restart the device (unplug it and plug it back in), then try "
    "again. (ref E01)";
// G11 (ruling 130 item 4): engine 1's answer to a revoked person or a stranger on a public-mode device (compose.cpp
// speakerLine: no access, contact the owner), sent by the device itself: no model turn, no paid request.
constexpr const char* kNoAccessLine =
    "You don't have access to this assistant. Contact the owner if you think this is a mistake.";
// Lane E2-FIX3 (ruling 116): the true cause and the owner's way out of each refusal below.
constexpr const char* kNumberUnreadLine = plain::kNumberUnreadLine;   // E2-Z40: one text, the binding's too
constexpr const char* kClearNotStoredLine =
    "Couldn't start a new conversation because the memory card didn't respond. You can keep chatting here; try "
    "/clear again later. (ref S14)";

// Lane E2-Z8 G61 (ruling 130 item 6): no card is fitted, so the conversation is on internal flash; told once
// a boot, and again each time summarised history had to leave it.
// E2-B4 (ruling 187): it was "No memory card is fitted ..."; the words are in nimbus/sd_recovery.h (host-tested).
const char* const kFlashTierLine = nimbus::sdFlashTierLineE2();   // PC-0461; PC-0493; E2-B4
const char* const kFlashTierFullLine = nimbus::sdFlashTierFullLineE2();   // PC-0462; ruling 191 item 4
// PC-0465 (ruling 133 item 4): what went to the card at the first boot where it is in use. PC-0494, PC-0495
// (E2-Z24): true for both cases of the ruling: the conversation already on the card goes on, or, where the card
// had none, the newest one from internal memory does; true after a no-card boot too ("is in use"). E2-Z37: search
// reaches the carried ones only when they are below the current one (PC-0535: a current conversation that is the
// chat's first, or a move that failed, says when); the ending is chosen from both counters (PC-0536: chats of
// both kinds; none when no conversation was carried).
// The owner's copy pass (E2-COPYA): one plain sentence, no counts (they stay in the log).
constexpr const char* kFlashCarriedLine = "Your memory card is working again, and everything saved meanwhile is now on it.";
// The owner's copy pass asked for the log only until a third failed start; the device keeps no count of failed
// starts, so the line stays, in customer words (deferred row background:card.carry_kept).
constexpr const char* kFlashCarryKeptLine =
    "Some earlier conversations couldn't be moved to your memory card yet. They're safe on the device, and it tries "
    "again at the next restart.";
// PC-0463 (E2-Z15, review of wave 3): said once a boot when a conversation /clear closed left internal memory.
const char* const kFlashTierClosedLine = nimbus::sdFlashTierClosedLineE2();   // ruling 191 item 4

// G74 (E2-Z8): engine 1's /clear boundary row, byte for byte (lib/harness conversation.cpp kClearBoundaryText and
// kClearBoundaryTag, an engine-1 file), tagged e2 as every row engine 2 writes (test_e2_z8_wiring pins them).
constexpr const char* kClearRowText = "Conversation cleared.";
constexpr const char* kClearRowTags = "ev:clear,e2";

// Lane E2-BFIX1: the person's line when a restart came before storage took a turn the device held in RAM.
constexpr const char* kHeldLostLine =
    "The device restarted before it saved your last message and its reply, so the assistant won't remember them. "
    "Repeat anything important. (ref S11)";

bool                  s_begun = false;   // tg_poll only (begin runs before the poll task starts)
std::atomic<bool>     s_inTurn{false};   // written on tg_poll, read by the web task (the spinner)
std::atomic<uint32_t> s_turns{0};        // messages answered since boot (any task reads it)
String                s_turnChat;        // turn task only, as engine 1's currentChat()
// G10: a sub-agent's report turn runs as engine 1's SubagentReport class (inScheduledTurn, unattendedFacts):
// the action rules then refuse files, memory, schedules, the light and speech, settings and the owner's
// tool servers (ruling 76), and every send (lane E2-CCH2: the request offers it now; its reply is what reaches the chat).
std::atomic<bool>     s_reportTurn{false};
// Lane E2-Z5 G07, G50: a wake-up's or an owner reminder's turn in its chat runs as engine 1's fire class
// (TurnClass::Wakeup or Reminder, the wake-up's hop): the same seams as a report turn read it.
std::atomic<bool>     s_fireTurn{false};
nimbus::orch::UnattendedFacts s_fireFacts;   // turn task only
std::string s_fireChat;   // E2-Z28: the chat of an isolated routine or wake-up fire (turn task only)
bool s_fireChatTurnRan = false;   // E2-Z28: this fire ran a turn in its chat (turn task only)
plain::WhoIsThere s_there;        // E2-SAY1 (ruling 695 a): the chats a person wrote in within the hour (tg_poll)
uint64_t s_ownerWroteAt = 0;      // E2-Z28: the owner's last message (epoch s): a wake-up chain restarts after it
std::atomic<uint32_t> s_turnArcSinceMs{0};   // G107: when this turn lit the head arc (0: no turn's arc)

String (*s_otaInstallHook)() = nullptr;

// ---- the device's parts ---------------------------------------------------------

// orchestrator_e1.cpp buildTurnDeps' platform, plus the arena's PSRAM block.
const Platform& devicePlatform() {
  static Platform p;
  static bool made = false;
  if (!made) {
    made = true;
    p.nowMs = [] { return (uint32_t)millis(); };
    p.nowEpoch = [] {
      const time_t t = time(nullptr);
      return t > 1000000000 ? (uint64_t)t : (uint64_t)0;
    };
    p.freeHeap = [] { return (uint32_t)ESP.getFreeHeap(); };
    p.largestFreeBlock = [] {
      return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    };
    p.delayMs = [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); };
    p.allocLarge = [](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); };
    p.freeLarge = [](void* q) { heap_caps_free(q); };
  }
  return p;
}

uint32_t internalLargest() {
  return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static_assert(plain::kLocalMemoryFloor == ORCH_TURN_HARD_FLOOR, "engine 2's memory floor is the turn floor");

// deviceTransport, read around: the largest internal block before each request (the TLS
// handshake's need) and after it, the smallest of the turn kept.
// Lane E2-M1: a request the device's own memory failed is marked HttpResponse::localMemory by behaviour,
// never by its error text (nimbus/request_memory.h, round 2 finding E): a failed allocation of this task
// or of the network stack's tasks during the request (every heap_caps and malloc failure reports to the
// ring: mbedTLS's PSRAM calloc, lwIP's mem_malloc, the Wi-Fi driver, the AES DMA bounce), or internal free
// under the turn floor both when it started and when it returned (what fails with no allocation failing:
// a full static Wi-Fi TX ring, lwIP's ERR_MEM on its queue limits). Read on every request; the exchange
// uses it for one with no answer or an answer it could not read (finding F1). Every marked or failed
// request logs the readings ("e2: req failed: memory=..."), which the hardware leg reads.
class MeasuredTransport : public HttpTransport {
 public:
  bool exec(const HttpRequest& req, HttpResponse& out, std::string& err) override {
    note(internalLargest());
    nimbus::heapwatch::RequestMemoryReading m;
    m.floor = ORCH_TURN_HARD_FLOOR;
    m.failsBefore = nimbus::heapwatch::allocFails();
    m.freeBefore = ESP.getFreeHeap();
    const uint32_t t0 = millis();
    nimbus::heapwatch::requestBegin();   // round 3: the tied failures counted in the hook, never overrun
    const bool ok = deviceTransport().exec(req, out, err);
    m.tied = nimbus::heapwatch::requestEnd();
    note(internalLargest());
    ++requests;
    m.failsAfter = nimbus::heapwatch::allocFails();
    m.freeAfter = ESP.getFreeHeap();
    out.localMemory = nimbus::heapwatch::requestMemoryFailed(m);
    logRequest(req, out.status, millis() - t0);
    if (!ok || out.localMemory)
      alogf("e2: req failed: memory=%d af=%u->%u tied=%u free=%u->%u floor=%u status=%d", (int)out.localMemory,
            (unsigned)m.failsBefore, (unsigned)m.failsAfter, (unsigned)m.tied, (unsigned)m.freeBefore,
            (unsigned)m.freeAfter, (unsigned)m.floor, out.status);
    return ok;
  }
  int execJson(const HttpRequest& req, JsonDocument& doc, const JsonDocument& filter, std::string& err) override {
    note(internalLargest());
    const int st = deviceTransport().execJson(req, doc, filter, err);
    note(internalLargest());
    ++requests;
    return st;
  }
  void reset() {
    minLargest = minPsram = UINT32_MAX;
    requests = 0;
  }
  uint32_t minLargest = UINT32_MAX;
  uint32_t minPsram = UINT32_MAX;   // PSRAM free low water across the turn's requests (lane E2-FIX4)
  uint32_t requests = 0;

 private:
  void note(uint32_t v) {
    if (v < minLargest) minLargest = v;
    const uint32_t ps = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (ps < minPsram) minPsram = ps;
  }
  // One request on one line (lane E2-FIX4, the photo measurement): its bytes on the wire, the photos
  // spliced into it and their base64 bytes, and how long the exchange took.
  static void logRequest(const HttpRequest& req, int status, uint32_t ms) {
    size_t photoB = 0;
    for (const auto& sp : req.splices) photoB += spliceLen(sp);
    alogf("e2: req bodyB=%u photos=%u photoB64=%u ms=%u status=%d", (unsigned)bodyLength(req), (unsigned)req.splices.size(),
          (unsigned)photoB, (unsigned)ms, status);
  }
};
MeasuredTransport s_transport;

bool localChat(const String& chatId) { return chatId == "web" || chatId == "voice" || chatId == "serial"; }

// One part out, once: Telegram sends it as made; the web, voice and serial chats take it through
// the common deliver() (the reply sinks, the outbound screen).
bool sendOnePart(const std::string& chat, const std::string& part) {
  const String c(chat.c_str());
  if (localChat(c)) {
    bool queued = false;
    // notice-route: the model reply (stored by the turn) or a device line (recorded by sendDevice, deliverRecorded, bareSink)
    const bool delivered = deliver(c, String(part.c_str()), /*system=*/false, &queued);
    return delivered && queued;
  }
  // E2-FBK1 (item 98): it waits when Telegram cannot be reached; a report turn's does not, there the findings follow.
  // notice-route: the model reply (stored by the turn) or a device line (recorded by sendDevice, deliverRecorded, bareSink)
  return telegram::sendPart(c, part, !s_reportTurn.load(std::memory_order_relaxed));
}

std::unique_ptr<plain::ChatBinding> s_chat;   // the one resident chat (tg_poll only)

// ---- /clear: a new conversation keeps the stored one --------------------------------
// The conversation of a chat is the transcript under its key: generation 0 is the chat id itself
// (what the history import fills), generation n is "<chat>_c<n>". /clear moves the chat to the
// next generation; every earlier transcript stays on the card as it was. The generation is kept
// in /mem/tx/<chat>.gen (plain::readGeneration, written by temp and rename); with no card fitted it
// is kept in RAM until the restart. Lane E2-FIX2B (finding P7): a read that cannot tell is an error
// for that message (never generation 0) and is not kept; the next message reads again.
// E2-Z27: the copy is every chat's number, read once at the first poll pass while the card answers
// (primeGenerations), so a message that comes while the card stalls still finds its conversation.
plain::GenerationCache s_gens;   // tg_poll only
const char* s_noStartWhy = nullptr;   // the owner's line when chatFor answered null (tg_poll only; E2-FIX3)

bool noCardFitted() { return !memory::haveSd() && !memory::sdLost() && !nimbus::fault::active(nimbus::fault::SD); }

// Lane E2-Z8 G61 (ruling 130 item 6): with no card fitted at boot the conversation, its /clear number and
// the turn records live on the internal-flash tier (384 KB, the oldest summarised segment first out); a
// card that was fitted and stopped answering keeps the RAM hold (E2-STORE, ruling 81) and its line.
nimbus::orch::tx::CardTxFiles& txFiles() { return txdev::flashThisBoot() ? txdev::flashTxFiles() : txdev::cardTxFiles(); }
bool noTier() { return txdev::flashThisBoot() && !flashMounted(); }   // neither: RAM only, by design
// E2-CARD1 (CUM-1037): the earlier engine's conversation is on a card this start did not reach: no import here.
bool importHeld() {
  return memory::importWaitsForCard(txdev::flashThisBoot(), memory::sdMissingWithData(), memory::cardHoldRecorded());
}

// The chat's generation; false when the card could not tell.
// E2-Z34 (board eleven A1): `standIn` asks for a stand-in when the card does not answer: the message is never
// refused for a moment's outage; its turn runs on the bare key, held in memory (ChatBindingConfig::provisional),
// and is stored under the number read once the card answers (attachStandIn). Not cached: read again each time.
bool generationOf(const String& chatId, uint32_t& g, bool* standIn = nullptr) {
  g = 0;
  if (s_gens.known(chatId.c_str(), g)) return true;
  if (!noTier()) {
    const plain::GenRead r = plain::readGeneration(txFiles(), chatId.c_str(), g);
    if (r == plain::GenRead::Unknown && standIn && !txdev::flashThisBoot() && !txdev::cardUsable()) {
      alogf("e2: the conversation number of chat %s waits for the card: the turn runs held in memory", chatId.c_str());
      g = 0;
      return *standIn = true;
    }
    if (r == plain::GenRead::Unknown) {
      alogf("e2: the conversation number of chat %s could not be read: tried again with the next message", chatId.c_str());
      s_noStartWhy = kNumberUnreadLine;
      return false;
    }
  }
  s_gens.set(chatId.c_str(), g);
  return true;
}

// E2-Z27 (board-10 step 4): every chat's number, once a boot, while the card answers; tried again each
// pass until it does. A first message that came while the card stalled could not read its number and was
// lost; with this copy it runs, held in RAM until the card takes it.
void primeGenerations() {
  if (s_gens.primed() || noTier()) return;
  if (!txdev::flashThisBoot() && !txdev::cardUsable()) return;
  if (s_gens.prime(txFiles())) alogf("e2: conversation numbers read for this boot");
}

// The chat's transcript key; "" when its generation could not be read.
std::string txKeyFor(const String& chatId, bool* standIn = nullptr) {
  uint32_t g = 0;
  if (!generationOf(chatId, g, standIn)) return std::string();
  return g ? std::string(chatId.c_str()) + "_c" + std::to_string(g) : std::string(chatId.c_str());
}

// ---- the turn's photos ------------------------------------------------------------
std::unique_ptr<nimbus::orch::TurnImages> s_photos;   // the running turn's set (tg_poll only)

// An earlier photo still in view on this turn (tx::visiblePhotos, lane E2-FIX4): its stored copy on the
// card (the intake keeps every photo at /mem/blobs/<ref>.jpg, or .bin for one sent as a file),
// read into PSRAM once per turn in slices (readPhotoSliced). Freed after the turn.
struct CarriedPhoto {
  std::string ref;
  uint8_t* bytes = nullptr;
  size_t len = 0;
  std::string mime;
};
std::vector<CarriedPhoto> s_carried;   // tg_poll only
size_t s_carriedPeak = 0;              // E2-Z35: the turn's PSRAM high-water of carried copies (tg_poll only)

size_t carriedBytes() {
  size_t n = 0;
  for (const CarriedPhoto& c : s_carried) n += c.bytes ? c.len : 0;
  return n;
}

// E2-PHO1: the device's photo caps live in plain/photo_caps.h (host-tested): kViewsBytesMax, the earlier budget by
// form, the routed bytes.
plain::ViewCapacity deviceViewCapacity() { return plain::deviceViewCapacity(); }

void dropCarried() {
  if (s_carriedPeak) alogf("e2: carried photos peak %u B", (unsigned)s_carriedPeak);
  s_carriedPeak = 0;
  for (CarriedPhoto& c : s_carried) free(c.bytes);
  s_carried.clear();
}

// E2-Z35 (ruling 138 item 3): after an answered request, a carried copy that request did not hold (neither in view
// nor holding a view place) is freed; a later view reads it from the card again. What stays is bounded by the
// caps (in view 600,000 B; views 600,000 B, or up to kViewsBytesMax on a direct head: E2-Z68), whatever the
// number of photos the turn views.
void holdCarried(const std::vector<std::string>& held) {
  for (auto it = s_carried.begin(); it != s_carried.end();) {
    if (!it->bytes || std::find(held.begin(), held.end(), it->ref) != held.end()) {
      ++it;
      continue;
    }
    free(it->bytes);
    it = s_carried.erase(it);
  }
}

// An earlier photo's stored copy into PSRAM in slices of kPhotoSliceBytes, the card lock held for one
// slice at a time (lane E2-FIX4: a 200 KB photo read whole held it about 100 ms, a 512 KB one would
// hold it about 260 ms). Null with `why` when it is missing, too large or cannot be read whole.
constexpr size_t kPhotoSliceBytes = 32 * 1024;
const char kLowMemory[] = "device low on memory";   // readPhotoSliced's `why` when PSRAM had no room (E2-Z45)
// The size of the card file at `path`; false when there is none.
bool cardFileSize(const std::string& path, size_t& size) {
  memory::Lock lk;
  File f = memory::dataFs().open(path.c_str(), FILE_READ);
  if (!f) return false;
  size = f.size();
  f.close();
  return true;
}
// `want` bytes of the card file at `path` from `at`, in one lock hold; false when they are not all there or the file no
// longer has `size` bytes (changed or cut under us: never shown as less than it is).
bool readCardSlice(const std::string& path, size_t size, size_t at, uint8_t* to, size_t want) {
  memory::Lock lk;
  File f = memory::dataFs().open(path.c_str(), FILE_READ);
  const bool whole = f && f.size() == size && f.seek(at) && f.read(to, want) == want;
  if (f) f.close();
  return whole;
}
uint8_t* readPhotoSliced(const std::string& path, size_t& len, uint32_t& longestMs, const char*& why) {
  len = 0;
  longestMs = 0;
  why = "could not be fetched";
  size_t size = 0;
  if (!cardFileSize(path, size)) return nullptr;
  if (!size || size > nimbus::orch::kImagePartBytes) {
    if (size) why = "too large";
    return nullptr;
  }
  uint8_t* buf = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);   // PSRAM only, as loadToPsram
  if (!buf) {
    why = kLowMemory;
    return nullptr;
  }
  for (size_t at = 0; at < size;) {
    const size_t want = size - at < kPhotoSliceBytes ? size - at : kPhotoSliceBytes;
    const uint32_t t0 = millis();
    const bool got = readCardSlice(path, size, at, buf + at, want);
    const uint32_t ms = millis() - t0;
    if (ms > longestMs) longestMs = ms;
    if (!got) {
      free(buf);
      return nullptr;
    }
    at += want;
  }
  len = size;
  why = "";
  return buf;
}

// E2-Z45 item 9: a photo's size and type without reading it whole: this message's photo, a carried copy, else the
// card file's size and its first bytes (a migrated photo has no stored size; the planner needs one to give places).
plain::Status photoSizeFor(const std::string& ref, size_t& len, std::string& mime) {
  plain::PhotoBytes px;
  if (plain::photoBytesFrom(s_photos.get(), ref, px).ok()) {
    len = px.len;
    mime = px.mime;
    return plain::Status::success();
  }
  for (const CarriedPhoto& c : s_carried)
    if (c.ref == ref && c.bytes) {
      len = c.len;
      mime = c.mime;
      return plain::Status::success();
    }
  const std::string hash = ref.size() > 1 && ref[0] == 'p' ? ref.substr(1) : std::string();
  for (const char* ext : {"jpg", "bin"}) {
    if (hash.empty() || !memory::haveSd()) break;
    const std::string path = nimbus::orch::blobPath("/mem/blobs", hash, ext);
    uint8_t head[16] = {0};
    size_t size = 0, got = 0;
    {
      memory::Lock lk;
      File f = memory::dataFs().open(path.c_str(), FILE_READ);
      if (!f) continue;
      size = f.size();
      got = f.read(head, sizeof head);
      f.close();
    }
    const char* m = got ? nimbus::orch::sniffImageMime(head, got) : "";
    if (!size || !*m) break;
    len = size;
    mime = m;
    return plain::Status::success();
  }
  return plain::Status::fail(nimbus::orch::tx::Err::NotFound, "e2.photoSize");
}

plain::Status carriedPhoto(const std::string& ref, plain::PhotoBytes& out) {
  for (const CarriedPhoto& c : s_carried)
    if (c.ref == ref) {
      if (!c.bytes) {   // read once this turn and not there: its line, no second card read
        out = plain::PhotoBytes{};
        return plain::Status::fail(nimbus::orch::tx::Err::NotFound, "e2.carriedPhoto");
      }
      out.bytes = c.bytes;
      out.len = c.len;
      out.mime = c.mime;
      return plain::Status::success();
    }
  CarriedPhoto c;
  c.ref = ref;
  uint32_t readMs = 0, longestMs = 0;
  const char* why = "";
  const std::string hash = ref.size() > 1 && ref[0] == 'p' ? ref.substr(1) : std::string();
  for (const char* ext : {"jpg", "bin"}) {
    if (hash.empty() || !memory::haveSd()) break;
    const std::string path = nimbus::orch::blobPath("/mem/blobs", hash, ext);
    {
      memory::Lock lk;
      if (!memory::dataFs().exists(path.c_str())) continue;
    }
    readMs = millis();
    c.bytes = readPhotoSliced(path, c.len, longestMs, why);
    readMs = millis() - readMs;
    if (!c.bytes) alogf("e2: earlier photo %s not read (%s)", ref.c_str(), why);
    break;
  }
  if (!c.bytes && why == kLowMemory) {   // E2-Z45 item 9: not remembered; the next request reads the card again
    out = plain::PhotoBytes{};
    return plain::Status::fail(nimbus::orch::tx::Err::Busy, "e2.carriedPhoto.memory");
  }
  const char* mime = c.bytes ? nimbus::orch::sniffImageMime(c.bytes, c.len) : "";
  if (!*mime) {
    free(c.bytes);
    c.bytes = nullptr;
    c.len = 0;
    s_carried.push_back(std::move(c));   // remembered: the turn's next render does not read the card again
    out = plain::PhotoBytes{};
    return plain::Status::fail(nimbus::orch::tx::Err::NotFound, "e2.carriedPhoto");
  }
  c.mime = mime;
  out.bytes = c.bytes;
  out.len = c.len;
  out.mime = c.mime;
  alogf("e2: earlier photo %s shown again (%u B, card read %u ms, longest hold %u ms)", ref.c_str(), (unsigned)c.len,
        (unsigned)readMs, (unsigned)longestMs);
  s_carried.push_back(std::move(c));
  s_carriedPeak = std::max(s_carriedPeak, carriedBytes());
  return plain::Status::success();
}

// E2-PHO1: the turn's photo ids on a direct key: providers::TurnPhotoIds, the composition the tests run too (renewal
// fixed at the turn's first photo, ids pinned for the turn, one upload attempt a photo, none after a network failure).
providers::TurnPhotoIds s_ids;   // tg_poll only

void dropCarriedCopy(const std::string& ref) {
  for (auto it = s_carried.begin(); it != s_carried.end(); ++it)
    if (it->ref == ref) {
      free(it->bytes);
      s_carried.erase(it);
      return;
    }
}

// A turn of the binding `cfg` names its photos by id where its head has a home for their copies (E2-PHO1: pinned until it
// ends; it ends on every way out, its unkept ids queued for deletion). Around the boot as well (E2-PHO2): the turn a restart
// cut is resumed in there, and names the copies it has instead of holding up to 30 photos in memory. What a turn read from the
// card is freed with it, whatever started it: a message, a wake-up, a sub-agent's report, that resume.
struct PhotoIdsTurn {
  explicit PhotoIdsTurn(const plain::ChatBindingConfig& cfg, bool wanted = true) {
    if (wanted && plain::photoHomeOfHead(cfg.provider, cfg.model, cfg.routed, cfg.dialect) >= 0) s_ids.begin(cfg.chatKey);
  }
  ~PhotoIdsTurn() {
    s_ids.end();
    dropCarried();
  }
};

std::string keyOf(const std::string& p);   // below, with the slots
// The Cumulo router's base URL or host.
std::string routerBase() {
  const String b = store::cumuloBase();
  return b.length() ? b.c_str() : CUMULO_HOST_DEFAULT;
}
std::string routerKey() { return keyOf("cumulo"); }
// What a call about a photo's copy goes out with. E2-PHO4: the router beside the direct keys: a chat may hold copies at both,
// whichever head it is on, and image_parts.cpp sends only those kept through Cumulo there. On the heap: 430 B of a turn's
// deepest stack (an upload is asked for while the request is built). Null: no memory for it.
std::unique_ptr<providers::ProviderDeps> photoDeps() {
  std::unique_ptr<providers::ProviderDeps> pd(new (std::nothrow) providers::ProviderDeps(deviceProviderDeps()));
  if (!pd) return pd;
  pd->routerBase = routerBase;
  pd->routerKey = routerKey;
  return pd;
}
int uploadOne(void*, nimbus::orch::TurnImages& set, int& status) {
  const std::unique_ptr<providers::ProviderDeps> pd = photoDeps();
  if (!pd) return status = 0;   // no memory: as with no answer, the photo goes as bytes this turn
  return providers::uploadTurnPhotos(*pd, set, &status);
}

// Where TurnPhotoIds and the copy step get a photo's bytes: this message's own set, else the card. `ctx`: the last read's
// status (plain::Status), for the planner's words about a photo that is not in the request.
bool readPhoto(void* ctx, const std::string& ref, providers::CardCopy& copy) {
  plain::Status& st = *static_cast<plain::Status*>(ctx);
  plain::PhotoBytes px;
  st = plain::photoBytesFrom(s_photos.get(), ref, px);
  if (!st.ok()) st = carriedPhoto(ref, px);
  if (!st.ok()) return false;
  copy.bytes = px.bytes, copy.len = px.len;
  copy.mime = nimbus::orch::sniffImageMime(px.bytes, px.len);   // a static literal: it outlives the call
  return true;
}
void dropPhotoCopy(void*, const std::string& ref) { dropCarriedCopy(ref); }
// E2-FIX610: the photo's file was deleted from the card (the card answers, before and after, and says it has none); not a
// photo of this message, which is in memory whatever the card holds.
bool gonePhoto(void*, const std::string& ref) {
  if (!txdev::cardUsable() || ref.size() < 2) return false;
  const std::string hash = ref.substr(1);
  if (s_photos && s_photos->holds(hash)) return false;
  bool gone = false;
  {
    memory::Lock lk;
    gone = plain::photoFileGone(memory::dataFs().mountpoint(), hash);
  }
  return gone && txdev::cardUsable();
}
providers::PhotoIo photoIo(plain::Status& last) {
  providers::PhotoIo io;
  io.read = readPhoto, io.drop = dropPhotoCopy, io.gone = gonePhoto, io.upload = uploadOne, io.ctx = &last;
  return io;
}

// A photo on a direct Anthropic or OpenAI head, in the form TurnPhotoIds gives it for this turn: its bytes, its copy's id (a
// held one needs no card read: its size and type from the card's stat), or a failure (its line).
plain::Status photoByForm(const std::string& ref, plain::PhotoBytes& out) {
  using Form = providers::TurnPhotoIds::Form;
  plain::Status st = plain::Status::success();
  providers::TurnPhotoIds::Ask a;
  a.ref = ref;
  a.inlineOk = out.inlineOk;
  const Form form = s_ids.form(a, photoIo(st), (uint32_t)millis());
  out = plain::PhotoBytes{};
  if (form == Form::None) return st.ok() ? plain::Status::fail(nimbus::orch::tx::Err::Busy, "e2.photoByForm") : st;
  if (form == Form::Id) {
    out.fileId = a.id;
    if (!photoSizeFor(ref, out.len, out.mime).ok()) out.mime = "image/jpeg";   // the provider holds it either way
    return plain::Status::success();
  }
  out.bytes = a.copy.bytes, out.len = a.copy.len, out.mime = a.copy.mime;
  return plain::Status::success();
}

// The photo hook: this message's photos, else an earlier one from the card; on a direct Anthropic or OpenAI head by its form.
plain::Status photoFor(const std::string& ref, plain::PhotoBytes& out) {
  if (s_ids.on()) return photoByForm(ref, out);
  const bool inlineOk = out.inlineOk;
  if (plain::photoBytesFrom(s_photos.get(), ref, out).ok()) return plain::Status::success();
  // E2-FIX612: the ids are off (a head with no home, a web page's rebuild) and it has no inline place: its line, no card read.
  if (!inlineOk) return plain::Status::fail(nimbus::orch::tx::Err::Busy, "e2.photoFor");
  return carriedPhoto(ref, out);
}

// Lane E2-PARK1: the same photo with no file id, for a fall-back head (nothing uploaded to the head's provider).
plain::Status photoInlineFor(const std::string& ref, plain::PhotoBytes& out) {
  return plain::photoBytesFrom(s_photos.get(), ref, out).ok() ? plain::Status::success() : carriedPhoto(ref, out);
}

// E2-OWN1 (B3): no chat line about a skill that does not fit its room (it is listed; the Skills page says so). The
// told list E2-BFIX4 kept at /data/skill-told.txt is left inert on flash: nothing reads or writes it any more.
plain::ChatNotes s_chatNotes;           // E2-OWN1 (B2c): download outcomes for each chat's next turn (tg_poll only)

// ---- the head on its provider slot (lane E2-R8a) -----------------------------------------
// A slot's key, read when a request is rendered (never stored by the engine); each slot is named by
// the facts table's own slot name.
std::string keyOf(const std::string& p) {
  namespace caps = nimbus::orch::caps;
  String k;
  if (p == caps::slotName(caps::Slot::Anthropic)) k = store::anthropicKey();
  else if (p == caps::slotName(caps::Slot::OpenAI)) k = store::openaiKey();
  else if (p == caps::slotName(caps::Slot::Mistral)) k = store::mistralKey();
  else if (p == caps::slotName(caps::Slot::Zai)) k = store::zaiKey();
  else if (p == "custom") k = store::customKey();
  else if (p == "cumulo") k = store::cumuloKey();
  return std::string(k.c_str(), k.length());
}

// What the device knows about its slots (plain/head_slot.h).
plain::SlotSettings slotSettings() {
  plain::SlotSettings set;
  set.key = keyOf;
  set.customBase = store::customBase().c_str();
  set.customConv = store::customConv().c_str();
  set.customTools = provider_verify::customToolsVerified();
  set.zaiHost = store::zaiBase().c_str();
  set.routerHost = routerBase();
  return set;
}

// The compaction ladder (the released engine's: the head's provider first, then each keyed provider
// of the sub-agent priority), each rung its provider's small model, at most three.
std::vector<plain::SummarizerRung> summarizerLadder(const std::string& head, const plain::SlotSettings& set) {
  std::vector<std::string> order{head};
  const std::string pri(store::subPriority().c_str());
  for (size_t at = 0; at <= pri.size();) {
    size_t end = pri.find(',', at);
    if (end == std::string::npos) end = pri.size();
    std::string p = pri.substr(at, end - at);
    while (!p.empty() && p.front() == ' ') p.erase(0, 1);
    while (!p.empty() && p.back() == ' ') p.pop_back();
    if (!p.empty() && std::find(order.begin(), order.end(), p) == order.end() && store::providerHasKey(String(p.c_str())))
      order.push_back(p);
    at = end + 1;
  }
  std::vector<plain::SummarizerRung> rungs;
  for (const std::string& p : order) {
    plain::HeadSlot slot;
    if (rungs.size() < 3 && plain::headSlotFor(set, p, std::string(store::subModel(String(p.c_str())).c_str()), slot).ok())
      rungs.push_back(plain::rungOf(slot));
  }
  return rungs;
}

// The owner's order of providers.
std::vector<std::string> priorityList() {
  std::vector<std::string> out;
  const std::string pri(store::providerPriority().c_str());
  for (size_t at = 0; at <= pri.size();) {
    size_t end = pri.find(',', at);
    if (end == std::string::npos) end = pri.size();
    std::string p = pri.substr(at, end - at);
    while (!p.empty() && p.front() == ' ') p.erase(0, 1);
    while (!p.empty() && p.back() == ' ') p.pop_back();
    if (!p.empty()) out.push_back(p);
    at = end + 1;
  }
  return out;
}
// Lane E2-FBK1: his services with a key, in his order, and what closes each now (a message that nobody answered says it).
// With the mid-turn setting off one that nothing closes is left out: he chose that it is not asked.
void servicesFor(std::vector<plain::ServiceState>& out) {
  for (const std::string& p : priorityList()) {
    const String ps(p.c_str());
    if (!store::providerHasKey(ps)) continue;
    const plain::ServiceState s = plain::serviceStateOf(p, keyOf(p), store::providerOverBudget(ps), (uint32_t)millis());
    if (s.why != plain::NoAnswer::NotAsked || store::midTurnFailover()) out.push_back(s);
  }
}
// Lane E2-P-FO: the heads a failed round may move to (engine 1's fallbackOrder, plain::fallbackSlots):
// none with midTurnFailover off; else by the owner's rule set over the provider priority, each provider
// keyed and not parked, paused or over its monthly limit, on its own head model.
// E2-PARK1 R4: the start past a held head (ask.held) does not read the mid-turn setting, as engine 1's
// startPastParkedHead does not; the move inside a turn keeps it.
void fallbacksFor(const plain::SlotSettings& set, const plain::FailoverAsk& ask, std::vector<plain::HeadSlot>& out) {
  if (!ask.held && !store::midTurnFailover()) return;
  plain::FallbackPlan plan;
  plan.rulesJson = store::fallbackRulesJson().c_str();
  plan.priority = priorityList();
  plan.open = [](const std::string& p) {
    const String ps(p.c_str());
    std::string held;
    return store::providerHasKey(ps) && !plain::headHeld(p, keyOf(p), store::providerOverBudget(ps), (uint32_t)millis(), held);
  };
  plan.model = [](const std::string& p) { return std::string(store::orchModel(String(p.c_str())).c_str()); };
  plain::fallbackSlots(set, plan, ask, out);
}

// The provider said it does not know the model (lane E2-R8a, design section 9): its row in the provider's
// model store is marked unusable, so the pickers stop offering it (as the verify's usability probe does).
void markUnusable(const std::string& provider, const std::string& model) {
  const String p(provider.c_str());
  nimbus::orch::ModelStoreMeta meta;
  std::vector<nimbus::orch::ModelInfo> rows;
  if (!nimbus::orch::parseModelStore(provider.c_str(), store::modelStoreText(p), meta, &rows)) return;
  for (nimbus::orch::ModelInfo& m : rows) {
    if (m.id != model || !m.usable) continue;
    m.usable = false;
    m.probed = true;
    const bool kept = store::setModelStoreText(p, nimbus::orch::serializeModelStore(meta, rows));
    alogf("e2: %s does not know %s: marked unusable%s", provider.c_str(), model.c_str(), kept ? "" : " (not stored)");
    return;
  }
}

// One turn's usage where the owner sees it (the Usage page, /usage: tokens and cost per provider,
// the month), once per turn; store::recordProviderSpend also counts it against the monthly limits.
nimbus::orch::TokenUsage s_lastUsage, s_sessUsage;   // the Usage panel's last turn and session (tg_poll writes)
std::mutex s_usageMx;                                 // the web task reads them
void recordUsage(const plain::TurnOutcome& out, const std::string& provider, const std::string& model) {
  const nimbus::orch::TurnSpend spend = plain::turnSpendOf(out, provider, model);
  store::recordProviderSpend(spend, "turn");
  {
    std::lock_guard<std::mutex> lk(s_usageMx);
    s_lastUsage = spend.total();
    s_sessUsage += s_lastUsage;
  }
  // E2-PARK1: /model's last reply and the head_fallback row name the provider that answered.
  const bool moved = out.switches && !out.shares.empty();
  const std::string served = moved ? out.shares.back().provider : provider;
  budget::noteTurnEnd(served, plain::answeringModel(out, model), provider, "owner", out.delivered);
  std::string path;
  for (const plain::HeadShare& h : out.shares) path += (path.empty() ? "" : " -> ") + h.provider;
  degraded::noteTurn(provider, served, path, out.rounds > 0);
}

// The boot's import of the earlier engine's conversation, on one line (what the bench reads).
void logImport(const plain::ChatBinding& b) {
  if (!b.migrationRan()) return;
  const nimbus::orch::tx::MigrationOutcome& o = b.migration();
  alogf("e2: import chat=%s %s@%s step=%s reentry=%d digest0=%d carried=%d verdict=%s exported=%d asks=%u turns=%u "
        "imported=%u named=%u items=%u hi=m%08x ms=%u queries=%u stackFree=%u intLargest=%u psramFree=%u",
        b.config().chatId.c_str(), nimbus::orch::tx::errSlug(b.migrationStatus().err),
        b.migrationStatus().where ? b.migrationStatus().where : "", nimbus::orch::tx::migrationStepSlug(o.step),
        (int)o.reentry, (int)o.digest0, (int)o.carried, nimbus::orch::tx::digest0VerdictSlug(o.verdict),
        (int)o.exported, (unsigned)o.asks, (unsigned)o.turns, (unsigned)o.imported, (unsigned)o.named,
        (unsigned)o.items, (unsigned)o.hi, (unsigned)b.migrationMs(), (unsigned)migratedev::lastQueries(),
        (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)internalLargest(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

// The resident binding when it serves this message (`keep`), else it is let go and `keep` is
// false. E2-STORE: a binding whose turns are held only in RAM (the card did not answer at its
// boot) is never dropped with them (ruling 81). Its own chat and role keep it, on its model and
// conversation, until the card is back; another chat or role is refused meanwhile (null, keep true).
// Lane E2-Z8 G58, G59: the settings a binding copies when it boots (the zone, the day start, the round limit,
// the monthly ceiling and the owner's history profile), read now; a change rebuilds it from storage.
nimbus::orch::tx::Profile ownerProfile() { return nimbus::orch::tx::toTxProfile(nimbus::orch::installedHistoryProfile()); }
bool settingsSame(const plain::ChatBindingConfig& c) {
  return c.timeZone == store::deviceTz().c_str() && c.dayStartMin == store::dayStartMin() &&
         c.storedRounds == store::orchLoopRounds() && c.monthlyCeilingMicro == spend::ceilingInForceMicro() &&
         c.profile == ownerProfile();
}

bool sayInstead(const String& chatId, const char* line, const char* kept = nullptr);   // below

// E2-Z24 (review item 15): the no-tier case of residentFor (plain::noTierResident).
plain::ChatBinding* noTierResident(const String& chatId, bool same, bool& keep, bool owner, bool residentOwner) {
  static bool changeTold = false;
  const plain::NoTierResident r = plain::noTierResident(same, !keep, changeTold, owner, residentOwner);
  alogf("e2: chat %s: no storage, %s", chatId.c_str(), r.serve ? "served" : "refused");
  keep = true;
  if (!r.serve) return s_noStartWhy = r.line, nullptr;
  if (r.line) changeTold = true, (void)sayInstead(chatId, r.line);
  return s_chat.get();
}

bool attachStandIn(const std::string& key);   // E2-Z34, below (the held mark)
void heldStoredAndDropped(const std::string& chat);   // E2-Z58 review D, below (the held mark)

// E2-Z34: before a turn of the chat whose resident binding is a stand-in: its number, if the card tells it now,
// and its held turns stored there (a binding on another key is dropped, and the chat boots on the right one).
// E2-Z40: whichever chat's message it is (another chat is refused while the stand-in holds turns), and only once the
// card answers; a number the answering card still cannot tell gives the stand-in its /clear line.
void attachStandInFor(const String& chatId) {
  (void)chatId;
  if (!s_chat || !s_chat->provisional()) return;
  if (!txdev::cardUsable()) return s_chat->numberUnread(false);   // E2-Z52: decided each time, never latched
  const std::string key = txKeyFor(String(s_chat->config().chatId.c_str()));
  s_chat->numberUnread(key.empty());
  if (!key.empty()) (void)attachStandIn(key);
}

// Review C5 (E2-COPYA): the owner (the admin, or the device's own web chat) gets the held lines with his way out.
bool ownerChat(const String& chatId, nimbus::orch::Role role) {
  return role == nimbus::orch::Role::Admin || localChat(chatId);
}

// Second read C3: whose chat the resident binding holds. A group (a Telegram chat id below zero) the owner allowed is
// one he can send /clear in himself (the third read), so it is "another of your chats".
bool heldIsTheOwners(const plain::ChatBindingConfig& c) {
  return ownerChat(String(c.chatId.c_str()), c.role) || (!c.chatId.empty() && c.chatId[0] == '-');
}

plain::ChatBinding* residentFor(const String& chatId, const plain::HeadSlot& head, nimbus::orch::Role role, bool& keep) {
  keep = false;
  if (!s_chat) return nullptr;
  const plain::ChatBindingConfig& c = s_chat->config();
  const bool same = c.chatId == chatId.c_str() && c.role == role;
  const std::string key = txKeyFor(chatId);
  keep = same && (key.empty() || c.chatKey == key) && c.model == head.model && c.provider == head.provider &&
         c.host == head.endpoint.host && c.dialect == head.dialect &&   // P7: an unread number keeps the resident
         settingsSame(c);                                              // G58, G59
  if (keep) return s_chat.get();
  // E2-Z24 (review item 15): with no tier at all (no card, no flash) the conversation lives only in this binding:
  // kept for its chat (a new head or settings told once to wait for a restart), another chat refused truly.
  const bool owner = ownerChat(chatId, role);
  const bool hisChat = heldIsTheOwners(c);
  if (noTier()) return noTierResident(chatId, same, keep, owner, hisChat);
  // E2-Z15: reload() writes the items held in RAM first and answers false while any is left (ruling 81).
  if (!s_chat->reload()) {
    alogf("e2: chat %s keeps its RAM-only binding until the card is back", c.chatId.c_str());
    keep = true;
    if (!same) s_noStartWhy = s_chat->elsewhereLine(owner, hisChat);   // E2-FIX3, E2-FIX5: the true cause
    return same ? s_chat.get() : nullptr;
  }
  heldStoredAndDropped(c.chatId);   // E2-Z58 review D: reload() stored what was held
  s_chat.reset();   // another chat, model or role: the arena goes back before the next one
  return nullptr;
}

void onResumed(const std::string& chat, const plain::ResumeReport& r);   // E2-FIX12, below

// Lane E2-P-SURF: a call the rails refused or put on the shelf is an entry on the Safety tab. The owner's copy pass
// (E2-COPYA): the reason and the excerpt in plain words, the call itself in the log.
const char* railAction(const std::string& tool) {
  if (tool == "note") return "change a note";
  if (tool == "skill_save") return "save a skill";
  if (tool == "skill_delete") return "delete a skill";
  if (tool == "schedule") return "change a routine";
  if (tool == "send" || tool == "speak") return "send a message";
  return "make a change";
}

void noteRail(const plain::TurnCtx& t, const plain::ToolCall& c, bool kept) {
  // Review C14: the Safety entry keeps a short safe excerpt of the call (a refused call shows nowhere else; a kept one
  // is also on the pending shelf).
  const nimbus::orch::SafetyEntry e =
      nimbus::orch::railEntry(kept, railAction(c.name), localChat(String(t.chatId.c_str())) ? "web" : "telegram", t.chatId, c.argsJson);
  alogf("e2: rails %s %s %s", kept ? "kept" : "refused", c.name.c_str(), c.argsJson.c_str());
  agent::safety::record(e.verdict, e.rule, e.channel, e.sender, e.source, e.excerpt);
}

// RailsDeps::pending: a note change goes to the notes' pending shelf; skill_save is kept waiting in the
// skill store (lane E2-P-SKILL); an app's change, a send to another person, a shared link, a helper and a routine are kept as they
// were written (lane E2-ASK2, asks_device.h); any other call is refused.
plain::Status railKeep(const plain::TurnCtx& t, const plain::ToolCall& c) {
  plain::Status held;
  asksdev::dirty();   // the desk asks him, with buttons (E2-ASK2)
  if (tools::skillsplain::railHeld(t, c, held)) return held;
  if (c.name != "note" || !t.who) return asksdev::keep(t, c);
  const PsramFirstScope psram;
  JsonDocument args;
  (void)deserializeJson(args, c.argsJson, DeserializationOption::NestingLimit(64));
  memory::Lock lk;   // E2-Z15 item 6: one writer at a time over the notes' files (the LAN's held note)
  const nimbus::orch::ToolResult r =
      notesdev::notebook().keep(args.as<JsonObjectConst>(), *t.who, nimbus::orch::notes::Origin::Tainted);
  return r.success ? plain::Status::success() : plain::Status::fail(nimbus::orch::tx::Err::InvalidArgument, "e2.rails.kept");
}

bool sayInstead(const String& chatId, const char* line, const char* kept);   // below

// G11: a Telegram chat with no access (an explicit Unknown row: the owner revoked it; a stranger on a
// public-mode device) gets no turn. The device's own chats (web, voice, serial) are the owner's.
bool noAccess(const String& chatId) {
  return !localChat(chatId) && roleOfChat(chatId) == nimbus::orch::Role::Unknown;
}


// The configured head on its provider slot (lane E2-R8a); false (logged) when no slot reaches it.
bool headNow(const plain::SlotSettings& set, plain::HeadSlot& head) {
  const String host = store::resolvedOrchHost();
  const std::string provider(host.c_str()), model(store::orchModel(host).c_str());
  if (plain::headSlotFor(set, provider, model, head).ok()) return true;
  alogf("e2: the head %s/%s names no provider slot engine 2 can reach", provider.c_str(), model.c_str());
  return false;
}

// E2-CFIX3, E2-FIX610: whose chat it is, for every line about the owner's accounts (plain::chatOnDevice).
plain::LimitChat limitChatOf(const std::string& chat) {
  return plain::chatOnDevice(chat, telegram::ownerChat().c_str());
}

// A custom chat endpoint whose verify found no window or no tool call runs in text mode: the owner is told once a boot
// (another chat neither hears it nor takes that once).
void tellTextMode(const String& chatId, plain::Dialect dialect) {
  static bool told = false;
  if (dialect != plain::Dialect::Flat || told || !limitChatOf(std::string(chatId.c_str())).owner) return;
  told = true;
  sayInstead(chatId, kTextModeLine);
}

// E2-REP1 (review F): engine 1's wire inside a turn: each answered request's spend is pending at once
// (store::recordProviderSpend's turn booking clears it), and each further request asks paidCallAllowed and
// the provider's own limit first.
void limitsInTurn(plain::ChatBindingDeps& d) {
  d.overBudget = [](const std::string& p) { return store::providerOverBudget(String(p.c_str())); };   // E2-FIX14: the resume
  d.limitChat = limitChatOf;
  d.pendingSpend = [](const std::string& p, const std::string& m, const nimbus::orch::TokenUsage& u) {
    nimbus::orch::notePendingUsage(p.c_str(), m.c_str(), nimbus::orch::TokenUsage{}, u);
  };
  d.paidHeld = [](const std::string& p) -> std::string {
    // The owner's words: the engine chooses the chat's (plain::limitTurnLine).
    if (!nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Wire))
      return plain::accountStopLine(plain::overallCap(), /*owner=*/true);
    return store::providerOverBudget(String(p.c_str())) ? plain::overBudgetLine(p) : std::string();
  };
}

// Lane E2-Z72: the turn task's pace, one tick (the connector tools pace with it too, lane E2-C2).
void turnPace() { vTaskDelay(1); }

// A Telegram chat's turn hooks (the web chat shows its own spinner).
void progressHooks(plain::ChatBindingDeps& d, const String& chatId) {
  // Lane E2-Z72 (P-A), every chat: one tick after each tool call and at the engine's own scan's chunk boundaries. The
  // turn task (priority 3) ran five searches with no pause; the relay task (2) below it on core 0 held the NVS lock
  // the whole time, and the main loop waiting on that lock was restarted by the 8 s task watchdog.
  // E2-PAR1: a routine fire's time on every chat is the owner's loop deadline, as on engine 1.
  d.loopDeadlineS = [] { return (uint32_t)store::orchLoopDeadlineS(); };
  // E2-PAR1 par2-4: a routine fire acknowledges a waiting Telegram message whatever its own chat (no typing, no line).
  d.fireAck = [] { (void)telegram::turnAckQueued(); };
  d.pace = turnPace;
  if (localChat(chatId)) return;
  // E2-P-TOOLS: each step peeks for a message that arrived meanwhile and acknowledges it (turnAckQueued, 10 s apart).
  // G55: and renews the typing indicator first on a turn a person started (engine 1's keepAlive; at most one
  // send every 4 s, telegram.cpp maybeTyping). E2-PAR1: the binding says whose turn it is; a wake-up's,
  // reminder's or report's turn never shows typing (v5.2.1 turn_progress.cpp personTurn).
  d.onProgress = [chat = chatId](const plain::ProgressEvent& e) {
    if (e.person) telegram::turnTyping(chat);
    (void)telegram::turnAckQueued();
  };
  d.progress.send = [](const std::string& chat, const std::string& text, int64_t& msgId) {   // the line (RB-E3)
    msgId = 0;   // a new line each time: no edit on this path
    bool left = false;
    // notice-route: the progress line: edited in place, never recorded (deliver.h ProgressDeps)
    const bool ok = telegram::turnProgressLine(String(chat.c_str()), String(text.c_str()), &left);
    if (!left) msgId = plain::kProgressNotSent;   // E2-PROG1: nothing reached Telegram, the line may be tried again
    return ok;
  };
}

// Lane E2-Z8 (ruling 130): engine 1's per-turn facts the engine-2 library reads through ChatBindingDeps
// (lane E2-Z6's halves), each read when the turn needs it, never copied at boot.
nimbus::orch::Principal chatPrincipal(const std::string& chatId);   // below

// E2-Z17 (G102, ruling 130 item 14): engine 1's staleness check of a routine note held through quiet hours for 3 h
// or longer: one request with no tools on the head provider's sub model, inside the money gates (the spend
// ceiling, the provider's monthly limit) and the provider park; anything that stops it sends the note as stored.
plain::OwnerSink::Recheck heldRecheck(const std::string& note, std::string& text) {
  using R = plain::OwnerSink::Recheck;
  const String host = store::resolvedOrchHost();
  const std::string provider(host.c_str()), model(store::subModel(host).c_str());
  std::string held;
  plain::HeadSlot slot;
  if (keyOf(provider).empty() || !nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Wire) ||
      plain::headHeld(provider, keyOf(provider), store::providerOverBudget(host), (uint32_t)millis(), held) ||
      !plain::headSlotFor(slotSettings(), provider, model, slot).ok())
    return R::AsStored;
  plain::ExchangeResult ex;
  plain::Status st;
  {
    PsramFirstScope psramFirst;
    st = plain::staleAsk(devicePlatform(), s_transport, plain::rungOf(slot), note, ex);
  }
  if (ex.step.usage.responses) {
    nimbus::orch::TurnSpend spend;
    spend.add(provider.c_str(), model.c_str(), plain::ledgerUsage(provider, model, ex.step.usage));
    store::recordProviderSpend(spend, "recheck");
  }
  // Review of wave 4: only a reply that ended its turn normally counts; a refusal, a cut or a blank text keeps the
  // note as stored (plain::recheckVerdict).
  const bool answered = st.ok() && ex.err == plain::ExchangeErr::None;
  const bool endTurn = ex.step.stop == plain::StopReason::EndTurn;
  alogf("e2: held note re-check %s/%s: answered=%d stop=%s", provider.c_str(), model.c_str(), (int)answered,
        plain::stopSlug(ex.step.stop));
  text = ex.step.text;
  return plain::recheckVerdict(answered, endTurn, ex.step.text);
}

std::string s_cumuloLastGood;   // G30: the router's last selector that answered (tg_poll; engine 1's g_cumuloLastGood)

String turnTags(uint64_t row);   // below

// The answer's row in the chat's history, as it left (after the owner's output rules, E2-FIX14), and G41's reply cue:
// once per turn.
void fileReply(const String& chatId, const String& text, uint64_t m) {
  memory::captureMessage(chatId.c_str(), "assistant", nimbus::orch::MsgKind::Message, text, "", turnTags(m));
  ::sfx::fire(nimbus::sfx::Ev::ReplySent);
}

// Lane E2-LAT2 (ChatBindingDeps::replied): the running turn's reply is with the person. Its row goes first, so a page
// that asks for the history the moment it has the reply finds it there.
void replyHandedOver(const std::string& chat, const std::string& text, uint64_t m) {
  const String chatId(chat.c_str());
  if (!text.empty()) fileReply(chatId, String(text.c_str()), m);
  if (g_sinks.replied) g_sinks.replied(chatId);
}

void parityDeps(plain::ChatBindingDeps& d, const std::string& provider) {
  d.heldRecheck = heldRecheck;      // E2-Z17 G102: a long-held routine note's staleness check
  d.principalFor = chatPrincipal;   // G60: the member's quota as the Members page has it now
  d.voiceReplies = [] { return store::ttsEnabled(); };   // G52
  // G30: a refused router pick answers on the last good selector, then the router default; a refused model
  // moves the stored pick (engine 1's settleFallback), and the next message boots on it.
  d.routerDefault = CUMULO_MODEL;
  d.routerLastGood = &s_cumuloLastGood;
  d.routerPickMoved = [](const std::string& used) {
    if (!store::setOrchModel("cumulo", String(used.c_str())))
      alogf("e2: the router pick %s could not be stored", used.empty() ? CUMULO_MODEL : used.c_str());
  };
  // G35: the truth check (installed on every chat by the binding), its probe and the shared state file.
  d.truthProbe = truthdev::plainProbe(provider);
  d.truthState = truthdev::plainState();
  d.truthSave = truthdev::savePlainState;
  d.replied = replyHandedOver;   // E2-LAT2: its history row and the web page, now and not at the turn's end
  d.answered = nimbus::crash::turnAnswered;   // and then nothing of this message is lost by a restart
  d.directive = [] { return std::string(store::sysPrompt().c_str()); };   // G05: "" is the shipped default
  d.e2Settings = [] { return store::e2Settings(); };   // G12: the person's turn ceiling and compaction
  // G04: the owner's open questions on his turns (the binding asks only then), and the raise-once check
  // after each delivered owner turn, as engine 1's observeOwnerTurn.
  d.openQuestions = [] { return prefs::openQBlockForRole(true); };
  d.observeOpenQ = [](const std::string& o, const std::string& r) {
    const std::string line = prefs::observeOwnerTurn(o, r);
    if (!line.empty()) alogf("e2: open questions: %s", line.c_str());
  };
}

// The chat's binding for the configured head (its provider slot and model) and this role, booted
// (null when it could not start).
// E2-SRCH: search and view read the turn's own conversation; lane E2-C2: the two connector tools are answered
// first, and the line comes from the last finished sweep and the working cards.
void bindTurnTools(plain::ChatBindingDeps& d) {
  d.turnTool = [](const plain::ToolCall& c, const plain::TurnCtx& t, plain::ToolOutput& o) {
    return connectortools::answer(c, t, o) || historydev::answer(c, t, o);
  };
  d.connectorFacts = connectortools::facts;
  d.connectorShare = connectortools::share;
  d.ranAfterOutside = applog::ranAtProvider;   // E2-ASK1: his routines' turns too
  connectortools::usePace(turnPace);   // E2-Z72's pace: after the request and at every chunk of the answer
}

// ---- lane E2-NTC1: what the device tells a person, in that person's conversation ---------------------------------
// Every device-authored message is recorded in the chat it went to (agent::notice, device_notice.h): its day-stream row
// (tagged e2: never imported as an assistant item) is the durable record, and a "[device sent <stamp>] <words>" note
// joins the chat's transcript at once when the chat is resident and idle, else at the chat's next turn
// (ChatMessage::owed: the rows ChatBinding::owes, not in the log's delivered set nor shown in RAM, appended after the
// turn reloads the stored conversation, before the message). A chat booted again (a restart, the one binding moving) is owed a
// replay once. No chat is booted for a notice. tg_poll only.
std::vector<std::string> s_noticeDue;   // chats owed a replay
constexpr uint32_t kNoticeReplayHours = 7 * 24;   // the rows a replay reads: this chat's newest of the last week
constexpr int kNoticeReplayRows = 64;

bool noticeDue(const std::string& chat) {
  return std::find(s_noticeDue.begin(), s_noticeDue.end(), chat) != s_noticeDue.end();
}
void markNoticeDue(const std::string& chat) {
  if (!noticeDue(chat)) s_noticeDue.push_back(chat);
}

uint64_t noticeNow() {
  const time_t t = time(nullptr);
  return t >= 1000000000 ? (uint64_t)t : 0;
}
// The zone offset at the notice's own time (a replay across a zone change keeps its stamp).
int16_t noticeTz(uint64_t at) { return (int16_t)utcOffsetAt((uint32_t)(at ? at : (uint64_t)time(nullptr))); }

// The chat's newest day-stream rows of the last week (newest first): a notice older than its newest 64 rows was taken
// by a turn of the chat already.
std::vector<nimbus::orch::EpisodicMessage> noticeRows(const std::string& chat) {
  nimbus::orch::MsgQuery q;
  q.sessionId = chat;
  q.haveKind = true;
  q.kind = nimbus::orch::MsgKind::Message;
  q.limit = kNoticeReplayRows;
  const uint32_t now = memory::nowHours();
  q.sinceHours = now > kNoticeReplayHours ? now - kNoticeReplayHours : 0;
  memory::Lock lk;
  return memory::episodic().query(q);
}

// What `b`'s chat may be owed (its notice rows since its last /clear; the turn takes those ChatBinding::owes after its
// reload), taken off the due list. A turn that leaves one owed puts the chat back on the list (turnWithNotes).
std::vector<plain::NoticeRow> takeOwed(const plain::ChatBinding& b, const std::string& chat) {
  std::vector<plain::NoticeRow> owed;
  if (!noticeDue(chat)) return owed;
  {
    PsramFirstScope psram;
    owed = plain::noticesToReplay(noticeRows(chat));
  }
  for (plain::NoticeRow& r : owed) r.tzMinutes = noticeTz(r.at);
  s_noticeDue.erase(std::remove(s_noticeDue.begin(), s_noticeDue.end(), chat), s_noticeDue.end());
  return owed;
}

// A booted chat becomes the resident one and is owed a replay of its notices (once).
void becomeResident(std::unique_ptr<plain::ChatBinding> b, const String& chatId) {
  s_chat = std::move(b);
  markNoticeDue(std::string(chatId.c_str(), chatId.length()));
}

}  // namespace

const char* otherChat(const char* chat) { return limitChatOf(chat).owner ? "" : chat; }

void recordNotice(const String& chatId, const String& text, const char* ownTag, bool outside) {
  if (!chatId.length() || !text.length()) return;
  if (noAccess(chatId)) return;   // a chat that cannot converse has no conversation to keep it in
  const std::string chat(chatId.c_str(), chatId.length());
  const std::string words = plain::noticeWords(ownTag ? ownTag : "", std::string(text.c_str(), text.length()));   // E2-ASK2: of a card its number
  const uint64_t at = noticeNow();
  const String tags(plain::noticeRowTags(ownTag ? ownTag : "", at, outside).c_str());
  const uint64_t row = nimbus::orch::tx::rowIdNumber(
      std::string(memory::captureMessage(chat.c_str(), "assistant", nimbus::orch::MsgKind::Message, text, "", tags).c_str()));
  const bool ready = !noticeDue(chat) && s_chat && s_chat->config().chatId == chat;
  if (ready && s_chat->appendNotice(words, at, noticeTz(at), row, outside).ok()) return;
  if (row) return markNoticeDue(chat);
  alogf("e2: a notice to %s has no stored row and the chat could not take it now: not kept", chat.c_str());
}

namespace {

// E2-NTC1: every device line a binding sends is recorded as it went (the one choke, ChatBinding::sendDevice and
// deliverRecorded). The binding is busy meanwhile, so recordNotice keeps the chat due (no append mid-turn).
void recordSentLine(const std::string& chat, const std::string& line, bool outside, const char* tag) {
  recordNotice(String(chat.c_str()), String(line.c_str()), tag, outside);
}
// Lane E2-SML2: the history row of a message the schedule sent outside any turn, once per note: a restart between its
// send and its append asks again, and the row is found by the note's id. The transcript's note is the sink's append.
void recordFireRow(const std::string& chat, const std::string& words, const std::string& id) {
  const String chatId(chat.c_str());
  if (noAccess(chatId)) return;
  {
    PsramFirstScope psram;
    if (plain::fireRowThere(noticeRows(chat), id)) return;
  }
  memory::captureMessage(chatId.c_str(), "assistant", nimbus::orch::MsgKind::Message, String(words.c_str()), "",
                         String(plain::fireRowTags(id).c_str()));
}
// Lane E2-FIX610: the chat's stored rows show the line of a pause of this kind of the last hour (a restart, or another
// chat's turn, emptied the binding's breaker since).
bool pauseToldBefore(const std::string& chat, const char* tag) {
  PsramFirstScope psram;
  return plain::noticeSentWithin(noticeRows(chat), tag, noticeNow(), nimbus::orch::kSpendRateWindowMs / 1000);
}
// A binding's channel: one part to the chat, and what it sends of its own recorded as it went.
void channelDeps(plain::ChatBindingDeps& d) {
  d.sendPart = sendOnePart;
  d.recordLine = recordSentLine;
  d.recordFire = recordFireRow;
  d.pauseTold = pauseToldBefore;
}

// A small file of the flash whole, "" when there is none (at most 8,192 B).
std::string smallFile(const char* path) {
  std::string out;
  File f = LittleFS.open(path, "r");
  if (!f) return out;
  while (f.available() && out.size() < 8192) out += (char)f.read();
  f.close();
  return out;
}
constexpr const char* kConnectorsOutPath = "/data/connectors_out.bin";   // lane E2-CON1

// A new binding for the chat, not booted yet (null: it cannot be made).
std::unique_ptr<plain::ChatBinding> newBinding(const String& chatId, nimbus::orch::Role role, const plain::SlotSettings& set,
                                               const plain::HeadSlot& head) {
  const std::string provider = head.provider, model = head.model;
  // The binding's parts on the heap, off the tg_poll stack: a routine fire boots a chat from deep in
  // the loops tick (lane E2-FIX2B; tools/release_gate/check_tg_poll_stack.py).
  struct Parts {
    plain::ChatBindingConfig cfg;
    plain::ChatBindingDeps d;
  };
  std::unique_ptr<Parts> parts(new (std::nothrow) Parts());
  if (!parts) return nullptr;
  plain::ChatBindingConfig& cfg = parts->cfg;
  cfg.chatKey = txKeyFor(chatId, &cfg.provisional);   // E2-Z34: a stand-in while the card does not answer
  cfg.chatId = chatId.c_str();
  plain::useSlot(head, cfg);
  cfg.summarizers = summarizerLadder(provider, set);
  cfg.role = role;
  cfg.timeZone = store::deviceTz().c_str();
  cfg.dayStartMin = store::dayStartMin();
  cfg.storedRounds = store::orchLoopRounds();
  cfg.monthlyCeilingMicro = spend::ceilingInForceMicro();   // E2-Z41: the ceiling in force (0 when it is off)
  cfg.profile = ownerProfile();   // G58: the owner's /budget profile (Full unless he chose a smaller one)
  if (cfg.chatKey.empty()) return nullptr;   // P7: the conversation number could not be read (logged)
  if (!nimbus::orch::tx::chatKeyOk(cfg.chatKey)) {
    alogf("e2: chat %s has no transcript key", chatId.c_str());
    return nullptr;
  }
  plain::ChatBindingDeps& d = parts->d;
  d.platform = &devicePlatform();
  d.transport = &s_transport;
  d.files = &txFiles();   // G61: the card, or the flash tier with no card
  d.registry = &memory::registry();
  channelDeps(d);
  d.key = [provider] { return keyOf(provider); };
  d.pinnedNotes = [](const nimbus::orch::Principal& who) { return notesdev::pinnedNotesFor(who); };
  d.compactCtl = deviceCompactCtlIO();
  if (!localChat(chatId)) d.seen = &telegram::seenIndex();
  d.log = [](const std::string& line) { alog(line.c_str()); };
  // Lane E2-TOOLS: the files a person may read, for the request. Lane E2-FSAFE: a call that read outside
  // content (web_search; a file from inbox/, agents/ or another person, as the tool marked it) stores an
  // outside result, so the turn is tainted; the rails then keep its note changes on the pending shelf.
  d.outside = [](const std::string&) { return tools::takeOutsideCall(); };
  d.connectors = [] { return connectors::attachList(); };   // E2-P-CONN2: plain_plan.h providerTools
  d.bearer = [](const nimbus::orch::ConnectorInfo& c) { return connectors::attachBearer(c); };
  plain::connectorWatch.load = [] { return smallFile(kConnectorsOutPath); };   // lane E2-CON1
  plain::connectorWatch.save = [](const std::string& b) { return agent::writeFileAtomic(kConnectorsOutPath, b, "connectors_out", false); };
  d.toolServersWaiting = [] { return connectors::mcp::pendingServers(); };   // E2-REP2
  d.connectorsToAdd = [] { return connectors::notSetUp(); };   // E2-Z32 (ruling 136 item 1)
  d.railPending = railKeep;
  d.railNoted = noteRail;
  d.samePerson = &orchestrator::samePerson;   // E2-HST1: the owner's phone, named in a guarded turn on the web page
  d.appTool = asksdev::appTool, d.droppedLately = asksdev::droppedLately, d.listsMarked = applog::anyChanged, d.vouched = asksdev::vouched;   // E2-ASK2
  d.jobs = g_jobs;   // lane E2-INT630: begin() makes it before any chat
  d.recentFiles = [](const nimbus::orch::Principal& who) -> nimbus::orch::tx::RecentFilesBlock::Source {
    return [who](std::vector<nimbus::orch::tx::RecentFile>& out) { return files::recentFiles(who, out); };
  };
  d.photo = photoFor, d.photoInline = photoInlineFor;   // E2-PARK1: no upload for a fall-back
  d.photosHeld = holdCarried, d.photoSize = photoSizeFor;   // the carried copies and sizes (E2-Z35/Z45)
  d.viewCapacity = deviceViewCapacity();
  bindTurnTools(d);   // E2-SRCH: search and view; lane E2-C2: the connector line and tools
  d.skills = [](const nimbus::orch::Principal&) { return skillsdev::chatSkills(); };
  d.usage = [provider, model](const plain::TurnOutcome& out) { recordUsage(out, provider, model); };
  // Lane E2-CMP: the summarizer's requests count where a turn's do (the usage view and the monthly ceiling).
  d.compactUsage = [](const std::string& provider, const std::string& m, const nimbus::orch::TokenUsage& u) {
    nimbus::orch::TurnSpend spend;
    spend.add(provider.c_str(), m.c_str(), u);
    store::recordProviderSpend(spend, "compact");
  };
  progressHooks(d, chatId);
  d.oldEngine = migratedev::fill;   // E2-MIG: the earlier engine's conversation, before the log opens
  // No card fitted at all (none mounted at begin()): the chat runs from RAM by design. A card
  // that is lost, faulted or not answering is an outage: the binding reloads it (E2-STORE).
  d.noCard = noTier;   // G61: with the flash tier the log is stored, so a log that cannot open is an outage
  d.importHeld = importHeld;
  // Lane E2-FIX12: the boot's crash resume (plain/resume.h) names the device in its plain notice and
  // hands back what it sent, for the chat's history rows.
  d.deviceName = nimbus::sys::deviceName().c_str();
  d.resumed = [chat = std::string(chatId.c_str())](const plain::ResumeReport& r) { onResumed(chat, r); };
  // Lane E2-FIX14: engine 1's money gate after each turn (the shared park), and its deliver()'s
  // rules on every reply: the owner's output rules, then the outbound screen (a member's chat only).
  d.parkHead = true;
  d.replyFilter = [](const std::string& chat, const std::string& text) {
    const uint32_t mask = prefs::filtersForRole(roleOfChat(String(chat.c_str())) == nimbus::orch::Role::Admin);
    return mask ? nimbus::orch::applyOutputFilters(text, mask) : text;
  };
  d.replyScreen = [](const std::string& chat, const std::string& text) {
    return moderateGate(nimbus::orch::ModGate::OutboundReply, String(chat.c_str()), String(text.c_str())) !=
           nimbus::orch::ModAction::Block;
  };
  d.fallbacks = [set](const plain::FailoverAsk& ask, std::vector<plain::HeadSlot>& out) { fallbacksFor(set, ask, out); };   // E2-P-FO
  d.services = servicesFor;   // E2-FBK1
  limitsInTurn(d);   // E2-REP1 (review F)
  parityDeps(d, provider);   // E2-Z8
  return std::unique_ptr<plain::ChatBinding>(new (std::nothrow) plain::ChatBinding(cfg, d));
}

// The resident binding when it serves the chat (null when it has to stay for another), else a new one in `fresh`. noinline
// (E2-PHO2): the settings, the head and the parts are off the stack before the boot, which may run a whole turn.
__attribute__((noinline)) plain::ChatBinding* residentOrNew(const String& chatId, nimbus::orch::Role role,
                                                            std::unique_ptr<plain::ChatBinding>& fresh) {
  s_noStartWhy = nullptr;
  const plain::SlotSettings set = slotSettings();
  plain::HeadSlot head;
  if (!headNow(set, head)) return nullptr;
  bool keep = false;
  attachStandInFor(chatId);   // E2-Z34: a stand-in goes to its conversation once the number reads
  plain::ChatBinding* resident = residentFor(chatId, head, role, keep);
  if (keep) return resident;
  fresh = newBinding(chatId, role, set, head);
  return nullptr;
}

plain::ChatBinding* chatFor(const String& chatId, nimbus::orch::Role role) {
  std::unique_ptr<plain::ChatBinding> b;
  plain::ChatBinding* const resident = residentOrNew(chatId, role, b);
  if (!b) return resident;
  const uint32_t spiFree0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  const uint32_t spiBig0 = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  const uint32_t t0 = millis();
  txFiles().resetHolds();
  plain::Status st;
  {
    // The resumed turn's. Not before the clock is set (review K2): the ids in head.json cannot be judged yet, and it would
    // upload every photo in view again; without them its newest photos go as bytes.
    const PhotoIdsTurn ids(b->config(), noticeNow() != 0);
    PsramFirstScope psramFirst;
    const store::TurnFigures figures;   // E2-LAT2: as any turn's (a restart it asks for writes them first: onRestart)
    st = b->boot();
  }
  applog::writeOwed();
  const nimbus::orch::tx::TxArena* a = b->arena();
  alogf("e2: boot chat=%s model=%s %s@%s arena=%u B psram free %u -> %u B, largest %u -> %u B, %u ms",
        chatId.c_str(), b->config().model.c_str(), nimbus::orch::tx::errSlug(st.err), (st.where ? st.where : ""),
        (unsigned)(a ? a->capacity() : 0), (unsigned)spiFree0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)spiBig0, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), (unsigned)(millis() - t0));
  const nimbus::orch::tx::CardHolds& h = txFiles().holds();
  alogf("e2: boot holdMs read=%u list=%u whole=%u rename=%u n=%u reads readTotalMs=%u readB=%u", (unsigned)h.readMs,
        (unsigned)h.listMs, (unsigned)h.wholeMs, (unsigned)h.renameMs, (unsigned)h.reads, (unsigned)h.readTotalMs,
        (unsigned)h.readBytes);
  logImport(*b);
  if (!st.ok()) return nullptr;
  becomeResident(std::move(b), chatId);   // E2-NTC1: and it takes its owed notices once
  tellTextMode(chatId, s_chat->config().dialect);
  return s_chat.get();
}

// The day-stream row id "m%08x" as a number (0: none).
uint64_t rowNumber(const String& id) {
  if (id.length() < 2 || id[0] != 'm') return 0;
  return (uint64_t)strtoull(id.c_str() + 1, nullptr, 16);
}

// Effects a turn's tools asked for, after the turn: a head switch device_control accepted (lane
// E2-P-TOOLS: the head setting written by engine 1's executor, the chat told which model answers
// now), an install through the hook the web route set, a restart.
nimbus::orch::Principal chatPrincipal(const std::string& chatId);
// G42 (E2-Z17): the needs-you state's rule (plain/cues.h AskCue) over the common half's emitAsk and clearAsk.
const plain::AskCue& askCue() {
  static const plain::AskCue c{[] { emitAsk(); }, [] { clearAsk(); }};
  return c;
}

void runDeferred(const plain::DeferredEffects& d, const String& chatId) {
  if (!d.mask) return;
  if (d.has(plain::Deferred::HeadSwitch)) {
    const std::string& to = d.arg[static_cast<size_t>(plain::Deferred::HeadSwitch)];
    const bool ok = tools::switchHead(to);
    alogf("e2: head switch to %s: %s", to.c_str(), ok ? "done" : "not stored");
    if (ok) {
      char line[160];
      snprintf(line, sizeof line, kHeadSwitchedLine, to.c_str() + to.find('/') + 1);
      sayInstead(chatId, line);
    }
    else sayInstead(chatId, kHeadNotSwitchedLine);   // E2-REP1: the truth, never a switch that did not happen
  }
  // G42: a question the turn sent and waits on raises the needs-you state (engine 1's owner-only gate).
  (void)askCue().afterTurn(d, chatPrincipal(chatId.c_str()), inScheduledTurn());   // E2-Z17: plain/cues.h AskCue
  if (d.has(plain::Deferred::Install) && s_otaInstallHook) alogf("e2: install: %s", s_otaInstallHook().c_str());
  if (d.has(plain::Deferred::Restart)) {
    alog("e2: restart asked by the turn");
    delay(500);
    ESP.restart();
  }
}

// One turn's figures on one log line: what the bench reads.
void logTurn(const plain::ChatBinding& b, const plain::TurnOutcome& out, const plain::Status& st, uint32_t ms) {
  const nimbus::orch::tx::TurnEndFacts& e = out.end;
  uint32_t reqBytes = 0;
  for (const auto& x : e.exchanges) reqBytes = x.requestBytes > reqBytes ? x.requestBytes : reqBytes;
  const nimbus::orch::tx::CardHolds& h = txFiles().holds();
  alogf("e2: turn chat=%s model=%s %s@%s cause=%s ms=%u rounds=%u tools=%u req=%u maxReqB=%u prompt=%u out=%u "
        "cacheR=%u cacheW=%u lastPrompt=%u uUSD=%u parts=%u/%u cacheW1h=%u",
        b.config().chatId.c_str(), plain::answeringModel(out, b.config().model).c_str(),   // E2-CFIX1: who answered
        nimbus::orch::tx::errSlug(st.err), (st.where ? st.where : ""),
        e.cause.c_str(), (unsigned)ms, (unsigned)out.rounds, (unsigned)out.toolCalls, (unsigned)out.headRequests,
        (unsigned)reqBytes, (unsigned)e.promptTokens, (unsigned)e.outputTokens, (unsigned)e.cacheReadTokens,
        (unsigned)e.cacheWriteTokens, (unsigned)e.lastPromptTokens, (unsigned)e.microUsd, (unsigned)b.sentParts(),
        (unsigned)(b.sentParts() + b.refusedParts()), (unsigned)e.cacheWrite1hTokens);
  alogf("e2: mem stackFree=%u intLargestMin=%u intLargestNow=%u psramFree=%u psramMin=%u psramLargest=%u reqs=%u "
        "holdMs append=%u whole=%u rename=%u read=%u list=%u n=%u/%u/%u/%u refused=%u/%u/%u readTotalMs=%u readB=%u",
        (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)s_transport.minLargest, (unsigned)internalLargest(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)s_transport.minPsram,
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
        (unsigned)s_transport.requests, (unsigned)h.appendMs, (unsigned)h.wholeMs, (unsigned)h.renameMs,
        (unsigned)h.readMs, (unsigned)h.listMs, (unsigned)h.appends, (unsigned)h.wholes, (unsigned)h.renames,
        (unsigned)h.reads, (unsigned)h.refusedNoCard, (unsigned)h.refusedFloor, (unsigned)h.refusedTask,
        (unsigned)h.readTotalMs, (unsigned)h.readBytes);
}

// ---- held items across a restart (lane E2-BFIX1) ---------------------------------------
// A chat whose turn items storage refused and the engine still holds in RAM (tx::TxLog::flushHeld writes
// them in order once the card takes a line). The mark lives in RTC memory (48 B of RTC slow memory, no
// DRAM): a restart, a crash or a watchdog keeps it, and the next boot tells the person once. A power
// cut loses it; the turn's own storage line already said what is kept only until a restart.
// E2-Z58: the last run's mark is taken into RAM at engine start and told once; this boot's own marks are
// never told in this boot (plain/held_mark.h). No random boot id decides it (board twelve, run ASH-43).
RTC_NOINIT_ATTR plain::HeldMark s_heldMark;
std::atomic<bool> s_heldNow{false};   // E2-Z58: the resident chat holds turns in RAM (noteHeld, any task reads)
// E2-Z58 review B: and storing them is short (the binding loaded, no import pending: only the RAM items' flush), the
// only case a restart's handler stores; a reload with the earlier engine's import can take 35 s (run ASH-43).
std::atomic<bool> s_heldShort{false};
plain::HeldMark s_lastRunMark{};   // E2-Z58: the last run's mark, taken in begin() before anything of this boot marks
uint32_t s_heldFlushAt = 0;    // tg_poll only: the last flush try
uint8_t s_heldTellTries = 0;   // tg_poll only: the boot's line, tried a bounded number of times

// E2-Z58 review D: the chat's held turns were stored and its binding is dropped next: no mark, nothing held.
void heldStoredAndDropped(const std::string& chat) {
  plain::markHeld(s_heldMark, s_lastRunMark, chat, false);
  s_heldNow.store(false, std::memory_order_relaxed);
  s_heldShort.store(false, std::memory_order_relaxed);
}

// E2-Z63 round two (board thirteen, R2 try 5: a turn held while the card was mounted and answering): when storage
// refuses more items while the card is mounted, one line names every check that decides it: the latch, the gate,
// memory's own card flags, the SD fault and the binding's kind. A log line only; nothing changes.
void noteRefusedWhy(plain::ChatBinding& b, uint32_t held) {
  static uint32_t s_lastHeld = 0;
  const bool more = held > s_lastHeld;
  s_lastHeld = held;
  if (!more || !solide::storage::available()) return;
  alogf("e2: storage refused %u item(s) of %s with the card mounted: latch=%s gate=%s cardAtBoot=%d sdLost=%d "
        "sdFault=%d haveSd=%d binding=%s", (unsigned)held, b.config().chatId.c_str(), nimbus::card::stateName(),
        nimbus::card::stopped() ? "stopped" : "open", (int)memory::cardAtBoot(), (int)memory::sdLost(),
        (int)nimbus::fault::active(nimbus::fault::SD), (int)memory::haveSd(),
        b.provisional() ? "stand-in" : b.unloaded() ? "unloaded" : "loaded");
}

void noteHeld(plain::ChatBinding& b) {
  plain::PlainEngine* e = b.engine();
  // E2-Z27: a turn that ran while the stored conversation could not be loaded (the card stopped answering
  // before this chat booted) is in RAM only as well: it counts until reload() stores it.
  const bool held = e && (e->heldItems() > 0 || b.unloaded());
  plain::markHeld(s_heldMark, s_lastRunMark, b.config().chatId, held);
  s_heldNow.store(held, std::memory_order_relaxed);   // E2-Z58: read by a restart's handler on another task
  s_heldShort.store(held && !b.unloaded() && !b.importPending(), std::memory_order_relaxed);
  if (e) noteRefusedWhy(b, e->heldItems());
  if (!held) return;
  alogf("e2: %u item(s) of %s held for the card", (unsigned)e->heldItems(), b.config().chatId.c_str());
}

// E2-Z34: the resident stand-in (it booted while the card could not tell the number) once the number reads:
// its turns are stored in their conversation (ChatBinding::attach). True: they went to another conversation and
// the binding was dropped, so the caller boots one on `key`. False: the same key (stored as after an outage), not
// a stand-in, or the card refused (still held, tried again).
bool attachStandIn(const std::string& key) {
  if (!s_chat || !s_chat->provisional()) return false;
  const std::string chat = s_chat->config().chatId;
  const bool ok = s_chat->attach(key);
  alogf("e2: the turns of %s held while the card did not answer: %s conversation %s", chat.c_str(),
        ok ? "stored in" : "wait for", key.c_str());
  if (!s_chat->moved()) return false;
  heldStoredAndDropped(chat);
  s_chat.reset();
  return true;
}

// Between turns, every 5 s while items are held: the card takes them now if it will.
void flushHeldItems(bool now = false) {
  if (!s_chat || s_inTurn.load(std::memory_order_relaxed)) return;
  plain::PlainEngine* e = s_chat->engine();
  const bool unloaded = s_chat->unloaded();
  if (!e || (!e->heldItems() && !unloaded) || (!now && millis() - s_heldFlushAt < 5000)) return;
  s_heldFlushAt = millis();
  if (unloaded) {   // E2-Z27: the turns run while the card stalled, stored once it answers, not at the next message
    if (!txdev::cardUsable()) return attachStandInFor(String());   // E2-Z52: a stand-in's /clear line off (not latched)
    bool stored = false;
    {
      PsramFirstScope psramFirst;
      if (s_chat->provisional()) {   // E2-Z34: the number first, then its conversation
        const std::string key = txKeyFor(String(s_chat->config().chatId.c_str()));
        if (key.empty()) return s_chat->numberUnread(true);   // E2-Z40: /clear is the way out (its line)
        if (attachStandIn(key)) return;
      }
      stored = s_chat->reload();
    }
    if (!stored) return;
    alogf("e2: the turns of %s kept in RAM while the card did not answer are stored", s_chat->config().chatId.c_str());
    noteHeld(*s_chat);
    return;
  }
  const uint32_t before = e->heldItems();
  {
    PsramFirstScope psramFirst;
    (void)e->flushHeld();
  }
  if (e->heldItems() < before)
    alogf("e2: %u held item(s) of %s stored, %u still held", (unsigned)(before - e->heldItems()),
          s_chat->config().chatId.c_str(), (unsigned)e->heldItems());
  noteHeld(*s_chat);
}

// E2-Z52: the held step at once when the card answers (the web page's Clear, as a message does since E2-Z40).
void flushHeldNowIfCard() {
  if (txdev::cardUsable()) flushHeldItems(/*now=*/true);
}

// ---- a planned restart stores held turns first (lane E2-Z58 item 3) ----------------------
// Every software restart (ESP.restart, esp_restart: the web restart, the chat command, an update, the console, the
// settings menu) runs the shutdown handlers on the restarting task first. When the resident chat holds turns in
// RAM and the card answers, the handler asks the poll task (the binding's only task) to store them through its
// staged-work slot, which also ends a long poll at once, and waits at most kRestartStoreMs in all; then the restart
// goes ahead, and turns still held keep their mark, so the next boot carries the line (item 1). A watchdog or a
// crash runs no handler. Before all that (E2-LAT2) the figures a running turn holds back are written: about 1 s, 3 s
// when another task keeps their locks.
constexpr uint32_t kRestartStoreMs = 5000;
std::atomic<uint8_t> s_restartStore{0};   // 0 none, 1 asked, 2 done

// E2-Z58 review B: only the RAM items' flush of a loaded binding with no import pending; never a reload.
void storeHeldShort() {
  if (s_chat && !s_inTurn.load(std::memory_order_relaxed) && !s_chat->unloaded() && !s_chat->importPending())
    flushHeldNowIfCard();
}

void storeHeldBeforeRestart() {
  store::writeFiguresBeforeStop();   // E2-LAT2: a running turn's figures; they are on the internal flash, whatever the card does
  if (!s_begun || !txdev::cardUsable()) return;
  // Review A: after Erase Storage, the card format or the factory reset nothing goes back onto the wiped store (the
  // mark stays: those turns were not stored). Review B: a long step is never started here; the mark carries the line.
  if (memory::erasing() || nimbus::sys::heldStoreSkipped()) return;
  if (!s_heldShort.load(std::memory_order_relaxed)) return;
  if (telegram::onTurnTask()) return storeHeldShort();   // the restart runs on the poll task itself
  // E2-F1: the poll task was joined (a card format's quiesce that then could not have the card lock): no task is left
  // to answer the handshake, and none touches the binding: the short step runs here, under the card lock had within
  // the same bound as the handshake (the store's own lock re-enters it; a lock still busy keeps the mark).
  if (!telegram::taskAlive()) {
    bool had = false;
    for (const uint32_t t0 = millis(); !had && millis() - t0 < kRestartStoreMs;) {
      esp_task_wdt_reset();   // the main loop is watched (8 s): the lock is tried in fed slices
      had = memory::tryLock(200);
    }
    if (!had) return;
    storeHeldShort();
    memory::unlock();
    return;
  }
  s_restartStore.store(1);
  const uint32_t t0 = millis();
  while (s_restartStore.load() != 2 && millis() - t0 < kRestartStoreMs) {
    esp_task_wdt_reset();   // the main loop is watched (8 s); a task the watchdog does not watch is not hurt
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  // The card's part (close, unmount) follows in the same handler (src/sys/restart_card.cpp).
}

// E2-PHO3: the resident chat's photos get no copy any more (its next turn, if it has one, notes them anew).
void endWantedCopies() {
  if (s_chat && s_chat->engine()) s_chat->engine()->dropWantedCopies();
}

}  // namespace

bool photoCopyDue() {
  const plain::PlainEngine* e = s_chat ? s_chat->engine() : nullptr;
  return e && e->photoCopyDue() && !s_inTurn.load(std::memory_order_relaxed) && !telegram::messageWaiting();
}

void photoDeleteStep() {
  if (const auto pd = photoDeps()) (void)providers::uploadDeleteStep(*pd, (uint32_t)millis());
}

void photoCopyStep() {
  if (!photoCopyDue()) return;
  // Another provider since, or, on Cumulo, another model (its provider is in its name): the next message notes the photos anew.
  const plain::ChatBindingConfig& c = s_chat->config();
  const String host = store::resolvedOrchHost();
  if (host != c.provider.c_str() || (c.routed && store::orchModel(host) != c.model.c_str())) return endWantedCopies();
  PsramFirstScope psramFirst;
  plain::Status st = plain::Status::success();
  (void)s_chat->engine()->photoCopyStep(photoIo(st));   // the uploader and the transport log it
  dropCarried();   // what the step read, and its note of a photo the card did not give
}

bool restartStoreAsked() { return s_restartStore.load() == 1; }

void restartStoreRun() {
  storeHeldShort();
  s_restartStore.store(2);
}

namespace {

// Once after a boot: a mark the last run left means its held items never reached the card.
void tellHeldLost() {
  if (s_heldTellTries >= 20) return;
  const std::string due = plain::heldLostDue(s_lastRunMark);
  if (due.empty()) return;   // none, this boot's own (E2-Z34), or told already this boot
  ++s_heldTellTries;
  const String chat(due.c_str());
  if (!sayInstead(chat, kHeldLostLine)) return;   // tried again at the next poll
  plain::heldLostTold(s_heldMark, s_lastRunMark);
  if (s_chat) noteHeld(*s_chat);   // round 3: the slot is free now: this boot's held turns get their mark
  alogf("e2: %s told its last exchange was not kept (a restart came before the card took it)", chat.c_str());
}

// Why no engine-2 turn can run at all (None: one can), and the line a message of `chatId` gets for it: the owner's words
// in his chats, the neutral line in every other (plain::accountWords, ruling 429).
plain::AccountStop stopFor(const String& host) {
  if (!store::providerHasKey(host)) return plain::AccountStop::NoKey;
  return spend::frozen() ? plain::overallCap() : plain::AccountStop::None;
}
bool stopped(const String& host) { return stopFor(host) != plain::AccountStop::None; }
std::string refusalFor(plain::AccountStop stop, const String& chatId) {
  const std::string chat(chatId.c_str(), chatId.length());
  return plain::accountStopLine(stop, limitChatOf(chat).owner, chat);
}

// The person's message into the chat's day stream (the web chat's history, a later migration's
// rows). `turn`: an engine-2 turn stores it, so it is tagged e2 and never imported (RB-MG1a);
// otherwise (a device line answered it) the import brings it in once (plain::ownerRowTags, P10).
// The row keeps what the person sent, never the device's note that it crossed an answer.
String captureOwnerRow(const String& text, const String& fromName, const String& chatId, bool turn) {
  const std::string tags = plain::ownerRowTags(std::string(fromName.c_str(), fromName.length()), turn);
  const String sent = text.substring(0, nimbus::net::withoutCrossedNote(text.c_str(), text.length()));
  return memory::captureMessage(chatId.c_str(), "user", nimbus::orch::MsgKind::Message, sent, "", String(tags.c_str()));
}

// P10: a message a device line answered reaches the conversation through the import at the chat's
// next boot, so a resident binding that holds nothing in RAM only is let go (the next message boots it).
void leaveToImport(const String& chatId) {
  // E2-Z15: never with items held in RAM (reload writes them first; still held: the binding stays).
  if (s_chat && s_chat->config().chatId == chatId.c_str() && !s_chat->unloaded() && s_chat->reload()) {
    heldStoredAndDropped(s_chat->config().chatId);   // E2-Z58 review D: reload() stored what was held
    s_chat.reset();
  }
}

// One device line instead of a turn (system provenance, never model text). E2-NTC1: what went out is recorded in
// the chat's conversation (`kept`: without the service's own words, when the line quotes them; MessageGate::kept).
bool sayInstead(const String& chatId, const char* line, const char* kept) {
  bool queued = false;
  // notice-route: sayInstead: recorded below
  const bool sent = deliver(chatId, String(line), /*system=*/true, &queued);
  if (sent && queued) recordNotice(chatId, String(kept && *kept ? kept : line), "", /*outside=*/false);
  return sent && queued;
}

// E2-MIG: a chat's first engine-2 start waits until the earlier engine's history is indexed (the
// chat's own key only: a conversation /clear started takes no import). `quiet`: no log line (the
// poll task's check of the kept messages, every few seconds).
bool waitsForHistory(const String& chatId, bool quiet = false) {
  const bool resident = s_chat && s_chat->config().chatId == chatId.c_str();
  const bool baseKey = txKeyFor(chatId) == chatId.c_str();
  return !resident && baseKey && !migratedev::historyReady(chatId.c_str(), quiet);
}

const char* channelOf(const String& chatId) {
  return chatId == "web" ? "web" : chatId == "voice" ? "voice" : chatId == "serial" ? "console" : "tg";
}

// The crash journal of a person's turn (E2-FIX12): its chat and kind for the next boot.
// A sub-agent's report turn (lane E2-P-SUB) is journaled as a turn no person started: a restart inside it
// is closed at the chat's next boot without a resume (plain/resume.h), its report already stored.
void journalTurn(const String& chatId, const plain::ChatMessage& msg) {
  const char* head = !msg.parts.empty() ? "[image]" : !msg.stored.empty() ? "[file]" : "";
  const bool unattended = msg.trigger == plain::Trigger::AgentResult || msg.trigger == plain::Trigger::Routine;
  const int source = unattended                                   ? nimbus::orch::kTurnSourceSynthesis
                     : chatId == "serial"                        ? nimbus::orch::kTurnSourceSerial
                                                                 : nimbus::orch::kTurnSourceOwner;
  nimbus::crash::turnStarted(source, chatId.c_str(), head);
}

// Lane E2-FIX14: engine 1's gates before a turn (plain/head_gate.h), each over the shared code engine 1
// calls: the inbound screen (moderateGate, InboundText; engine 1's line), the provider's own monthly
// limit (store::providerOverBudget) and the shared provider park (its flash file is registered by
// provider_gate.cpp).
std::string headKeyText() { return keyOf(std::string(store::resolvedOrchHost().c_str())); }

// Lane E2-PARK1: a fall-back the owner's rules name for a held head (`cls`) is open, priced and sized, as the
// binding's own fail-over targets are (none with mid-turn fail-over off).
bool standInOpen(nimbus::orch::ErrorClass cls);
// The head's held cause as engine 1 classes it (R14: the stand-in for the cause, never class None by default).
nimbus::orch::ErrorClass heldClassNow() {
  nimbus::orch::ParkEntry e;
  const bool parked = plain::parkEntryOf(store::resolvedOrchHost().c_str(), (uint32_t)millis(), e) &&
                      e.kind != nimbus::orch::ParkKind::None;
  return plain::heldClassOf(parked ? e.kind : nimbus::orch::ParkKind::None, !parked || e.paused != 0);
}
bool standInNow() { return standInOpen(heldClassNow()); }

bool standInOpen(nimbus::orch::ErrorClass cls) {
  const String host = store::resolvedOrchHost();
  plain::FailoverAsk ask;
  ask.provider = host.c_str();
  ask.model = store::orchModel(host).c_str();
  ask.held = true;
  ask.heldClass = cls;
  std::vector<plain::HeadSlot> slots;
  fallbacksFor(slotSettings(), ask, slots);
  for (const plain::HeadSlot& h : slots) {
    nimbus::orch::tx::HeadBudget b;
    plain::HeadRates r;
    if (nimbus::orch::tx::budgetFor(nimbus::orch::tx::HeadKey{h.provider, h.model, h.endpoint.routed},
                                    nimbus::orch::tx::kDefaultProfile, b).ok() &&
        plain::slotRatesFor(h.provider, h.model, r))
      return true;
  }
  return false;
}

plain::MessageGateDeps gateDeps() {
  plain::MessageGateDeps g;
  g.provider = store::resolvedOrchHost().c_str();
  g.key = headKeyText;
  g.nowMs = [] { return (uint32_t)millis(); };
  g.inbound = [](const std::string& chat, const std::string& text) -> std::string {
    if (moderateGate(nimbus::orch::ModGate::InboundText, String(chat.c_str()), String(text.c_str())) !=
        nimbus::orch::ModAction::Block)
      return std::string();
    return std::string("Sorry, the assistant can't help with that kind of request. If you meant something else, try "
                       "asking another way. (ref C01)");
  };
  g.overBudget = [](const std::string& p) { return store::providerOverBudget(String(p.c_str())); };
  g.limitChat = limitChatOf;   // E2-CFIX3
  g.standIn = standInOpen;     // E2-PARK1
  g.services = servicesFor;    // E2-FBK1
  return g;
}

// The park's re-check handed to a message that then sent nothing goes back (E2-FIX14).
void handBack(bool probe) {
  if (probe) nimbus::orch::providerPark().releaseProbe(store::resolvedOrchHost().c_str());
}

// After the turn: a turn refused before its first request hands the re-check back (E2-FIX14).
void afterTurn(bool probe, const plain::Status& st, const plain::TurnOutcome& out) {
  if (!st.ok() && out.headRequests == 0) handBack(probe);
}

// The reply as it left (after the owner's output rules), else the model's text (E2-FIX14).
String historyText(const plain::ChatBinding& b, const plain::TurnOutcome& out) {
  return String((b.shownReply().empty() ? out.text : b.shownReply()).c_str());
}

// Lane E2-P-SURF: the tags of a turn's answer row: e2, and "turn:m<row>" (the message's row), the id the chat's
// Turn anatomy button asks /api/trace for.
String turnTags(uint64_t row) {
  if (!row) return String("e2");
  char b[32];
  snprintf(b, sizeof b, "e2,turn:m%08x", (unsigned)row);
  return String(b);
}

// G62: engine 1's turn floors (turnHeapOk: ORCH_TURN_HARD_FLOOR total free for a person's turn,
// ORCH_AUTO_TURN_MIN_HEAP for an automatic one: a report, a routine, a wake-up; ORCH_TURN_MIN_LARGEST_BLOCK the
// largest internal block): below either no turn starts; both readings are logged.
// The owner's copy pass (E2-COPYA) asks to keep the message and start it once memory is back; until that is built
// (deferred row turn:low_memory) the line says what the device does today: nothing is kept, so send it again.
constexpr const char* kLowMemoryLine = "The device is busy finishing something else. Send your message again in a few seconds.";
bool heapLow(const String& chatId, uint32_t floor = ORCH_TURN_HARD_FLOOR) {
  const uint32_t freeNow = ESP.getFreeHeap(), largest = internalLargest();
  if (freeNow >= floor && largest >= ORCH_TURN_MIN_LARGEST_BLOCK) return false;
  alogf("e2: no turn for %s: free heap %u B (floor %u), largest internal block %u B (floor %u)", chatId.c_str(),
        (unsigned)freeNow, (unsigned)floor, (unsigned)largest, (unsigned)ORCH_TURN_MIN_LARGEST_BLOCK);
  return true;
}

// G63: the last failed turn for device.status lastFail (engine 1's record: RAM only, reset at boot).
std::mutex  s_lastFailMx;
std::string s_lastFailTurn, s_lastFailSrc, s_lastFailCause;
uint32_t    s_lastFailMs = 0;

void noteLastFail(const String& chatId, uint64_t row, const plain::Status& st, const plain::TurnOutcome& out) {
  char turn[16];
  snprintf(turn, sizeof turn, "m%08x", (unsigned)row);
  std::string cause = std::string(nimbus::orch::tx::errSlug(st.err)) + "@" + (st.where ? st.where : "");
  if (!out.end.cause.empty()) cause += " " + out.end.cause;
  cause = nimbus::orch::sanitizeFailText(cause.data(), cause.size(), nimbus::orch::FailureChain::kTextMax);
  std::lock_guard<std::mutex> lk(s_lastFailMx);
  s_lastFailTurn = row ? turn : "";
  s_lastFailSrc = chatId.c_str();
  s_lastFailCause = std::move(cause);
  s_lastFailMs = millis() | 1u;
}

// Before a turn: G48, a person's message starts its chat's run, and the turn's spawns are attended ones in it
// (engine 1's noteWrote and runTurn); a report turn's origin is deliverReports' (one wave of the results' run),
// a wake-up's routineOrigin's. G41: a person's turn plays engine 1's turn-start cue.
void turnBegins(const String& chatId, const plain::ChatMessage& msg) {
  const bool person = msg.trigger != plain::Trigger::AgentResult && msg.trigger != plain::Trigger::Routine;
  if (g_jobs && person) plain::beginPersonRun(*g_jobs, chatId.c_str());
  if (plain::turnStartCue(msg.trigger, chatId.c_str())) ::sfx::fire(nimbus::sfx::Ev::TurnStart);   // G41: "Roger that."
}

// After a turn: its summary row in the chat's history (G57: the chip and the Turn anatomy button).
void turnRows(const plain::ChatBinding& b, const String& chatId, const plain::ChatMessage& msg,
              const plain::TurnOutcome& out, const plain::Status& st) {
  if (msg.m)
    memory::captureMessage(chatId.c_str(), "system", nimbus::orch::MsgKind::Log,
                           String(plain::surface::turnEndRow(out, b.config().provider, b.config().model, st.ok()).c_str()), "",
                           String(plain::surface::turnEndTags(msg.m).c_str()));
  // The answer's row and its sound went with the answer (replyHandedOver); the turn's status line is recorded where it
  // went out (E2-NTC1: ChatBinding::deliverRecorded, d.recordLine).
  if (!b.replyTold() && plain::replySentCue(out)) fileReply(chatId, historyText(b, out), msg.m);
}

// One turn of `b` for `msg` (its day-stream row already written) and what follows it: the figures,
// the answer's history row, the deferred effects, the skill lines. Returns whether a part went out;
// E2-OWN1 (B2c): the facts kept for this chat ride its turn as device notes, and (E2-NTC1) what the device told it
// since its transcript's mark; a turn that did not start keeps both.
plain::Status turnWithNotes(plain::ChatBinding& b, const String& chatId, const plain::ChatMessage& msg,
                            std::vector<plain::NoticeRow> owed, plain::TurnOutcome& out) {
  const std::string noteKey(chatId.c_str(), chatId.length());
  b.owe(std::move(owed));
  plain::Status st;
  if (s_chatNotes.size()) {
    plain::ChatMessage withNotes = msg;
    withNotes.notes = s_chatNotes.take(noteKey);
    st = b.turn(withNotes, out);
    if (!st.ok() && st.err == nimbus::orch::tx::Err::Busy) s_chatNotes.putBack(noteKey, withNotes.notes);
  } else {
    st = b.turn(msg, out);
  }
  // Whatever way the turn returned (Busy, before boot, a report run before, held): a row still owed keeps the chat due;
  // never owed and not due at once.
  if (b.owedAfter(b.owedRows())) markNoticeDue(noteKey);
  return st;
}

// `status` (optional) is the binding's answer (Busy: the turn did not start, nothing stored).
bool turnFor(plain::ChatBinding& b, const String& chatId, const plain::ChatMessage& msg, plain::Status* status = nullptr,
             bool* replied = nullptr) {
  txFiles().resetHolds();
  s_transport.reset();
  plain::TurnOutcome& out = b.freshOutcome();   // the binding's (E2-PHO2): the turn runs below this
  plain::Status st;
  const uint32_t t0 = millis();
  const uint64_t startEpoch = (uint64_t)time(nullptr);   // E2-DRM1: the record's start
  // E2-NTC1: what the device told this chat since its transcript's mark rides this turn (before the message, after the
  // binding reloads its stored conversation).
  std::vector<plain::NoticeRow> owed = takeOwed(b, std::string(chatId.c_str(), chatId.length()));
  // The crash journal (E2-FIX12): a restart inside this turn (a kept message's too) names its chat at the
  // next boot, where the engine resumes it once (bootLostChat).
  journalTurn(chatId, msg);
  turnBegins(chatId, msg);
  engineSetHeadArc(true);   // E2-P-TOOLS: the ring shows the turn working, as engine 1's TurnGuard does
  s_turnArcSinceMs.store(millis() | 1u, std::memory_order_relaxed);   // G107: the reaper's clock
  {
    const PhotoIdsTurn ids(b.config());   // E2-REP4: where the uploader serves the head (the route still checks the table)
    PsramFirstScope psramFirst;
    const store::TurnFigures figures;   // E2-LAT2: the spend files are written once, after the replies went out
    st = turnWithNotes(b, chatId, msg, std::move(owed), out);
  }
  applog::writeOwed();   // E2-ASK1: the reply is out
  s_turnArcSinceMs.store(0, std::memory_order_relaxed);
  engineSetHeadArc(false);
  nimbus::crash::turnEnded();
  if (status) *status = st;
  if (out.modelUnusable) markUnusable(out.unusableProvider, out.unusableModel);   // R2: the head that said so
  // G63; E2-M1 round 2: a memory end too (its Status is ok: the turn ended by design).
  if ((!st.ok() && st.err != nimbus::orch::tx::Err::Busy) || out.end.cause == "memory") noteLastFail(chatId, msg.m, st, out);
  afterTurn(msg.probe, st, out);   // E2-FIX14: a turn refused before its first request gives the re-check back
  logTurn(b, out, st, millis() - t0);
  {
    // E2-DRM1: the daily check's record of this turn. Every turn its own head answered used the chat's cache (a touch);
    // only a person's message counts (routine and wake-up fires in the chat, sub-agent reports and resumes touch).
    nimbus::orch::cachetips::TurnOf t;
    t.chat = nimbus::orch::cachetips::hash32(chatId.c_str());
    t.model = nimbus::orch::cachetips::modelTag(b.config().provider.c_str(), b.config().model.c_str());
    t.start = startEpoch;
    t.durS = (millis() - t0) / 1000;
    t.anthropicWire = b.config().dialect == plain::Dialect::AnthropicMessages;
    t.answered = out.rounds > 0;
    t.person = msg.trigger == plain::Trigger::Owner;
    t.switched = out.switches || out.failOver;
    t.firstPrefix = out.first.prefix;
    t.firstRead = out.first.read;
    t.firstHour = out.first.hour;
    cachetips::noteTurn(t);
  }
  noteHeld(b);   // E2-BFIX1: items storage still holds in RAM are named at the next boot if a restart comes first
  if (!msg.parts.empty())
    alogf("e2: photos=%u bytes=%u psramFree=%u psramLargest=%u", (unsigned)msg.parts.size(),
          (unsigned)(s_photos ? s_photos->bytes() : 0), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  turnRows(b, chatId, msg, out, st);
  if (replied) *replied = out.delivered && !out.text.empty();   // the model's own reply, not a status line
  telegram::turnEnded();   // E2-LAT2: Telegram is asked before the photos' copies are made
  runDeferred(out.deferred, chatId);
  const bool sent = b.sentParts() > 0;
  return sent;
}

// ---- messages kept while the earlier conversation is read in (lane E2-FIX13) -------------------
// A chat's list (plain/waiting.h) is on the card at /mem/tx/<chat>.wait.json. Each kept message has
// its day-stream row at once, tagged e2 (its turn stores it later, so the import never takes it).
static_assert(plain::kWaitingMax == 32, "kReadingFullLine names the bound");
std::vector<std::unique_ptr<plain::WaitingInbox>> s_waiting;   // one list per chat (tg_poll only)
bool s_answeringKept = false;     // a kept message's turn runs (tg_poll; the web sink reads it there)
uint32_t s_keptRetryAt = 0;       // a chat that could not start: the next try (millis; 0 = none)
std::vector<std::string> s_keptStallTold;   // chats told they could not start while messages wait

// The chat's list as known now (null: none made this boot).
plain::WaitingInbox* existingWaiting(const std::string& chat) {
  for (auto& w : s_waiting)
    if (w->chatId() == chat) return w.get();
  return nullptr;
}

// The chat's list, read from the card (a list not read yet is read again on each call). A list made
// before the card was mounted, still empty, is made again on the card.
plain::WaitingInbox* waitingFor(const std::string& chat) {
  plain::WaitingInbox* in = existingWaiting(chat);
  const bool remake = in && in->ramOnly() && in->empty() && memory::haveSd();
  if (!in || remake) {
    std::unique_ptr<plain::WaitingInbox> w(
        new (std::nothrow) plain::WaitingInbox(memory::haveSd() ? &txdev::cardTxFiles() : nullptr, chat));
    if (!w) return nullptr;
    for (auto& old : s_waiting)
      if (old->chatId() == chat) old.swap(w);
    if (!remake) s_waiting.push_back(std::move(w));
    in = existingWaiting(chat);
  }
  if (!in->loaded() && !in->load().ok()) alogf("e2: the waiting messages of %s could not be read: read again later", chat.c_str());
  return in;
}

bool hasKept(const String& chatId) {
  const plain::WaitingInbox* in = existingWaiting(chatId.c_str());
  return in && !in->empty();
}

// The lists a restart left on the card, read once (a listing that fails is tried again in 30 s).
void loadWaitingLists() {
  static bool done = false;
  static uint32_t lastTry = 0;
  if (done || !memory::haveSd() || (lastTry && (uint32_t)(millis() - lastTry) < 30000)) return;
  lastTry = millis() | 1;
  std::vector<std::string> names;
  if (!txdev::cardTxFiles().list(nimbus::orch::tx::kTxRoot, names)) return;
  done = true;
  std::string chat;
  for (const std::string& n : names)   // a list, or the .tmp a cut left in its place (E2-REP6)
    if (plain::waitingChatOf(n, chat) && nimbus::orch::tx::chatKeyOk(chat)) (void)waitingFor(chat);
}

// A kept message's photos (E2-REP4: with what a head that takes no images reads: the description and
// the true text), for its answer after the read-in.
void keepPhotos(const String& host, plain::WaitingMessage& w) {
  const std::string model(store::orchModel(host).c_str());
  w.parts = plain::photoParts(s_photos.get(), host.c_str(), model, w.text);
  w.photosBlind = !w.parts.empty() && !plain::seesPhotos(host.c_str(), model);
  const std::string blindText = plain::photoTextBlind(s_photos.get(), w.text);
  if (blindText != w.text) w.blindText = blindText;
}

// The message, kept until the read-in ends (or joined to the chat's earlier kept messages, so they
// are answered in the order they came). The person is told once: with the first message kept.
bool keepMessage(const String& text, const String& fromName, const String& chatId) {
  plain::WaitingInbox* in = waitingFor(chatId.c_str());
  plain::WaitingMessage w;
  w.ch = channelOf(chatId);
  if (!localChat(chatId)) {
    w.src = telegram::turnUpdateIds(chatId);
    w.stored = telegram::turnStoredPaths(chatId);
  }
  if (in && !w.src.empty() && in->holds(w.src)) {
    alogf("e2: message to %s kept already (served again): not kept twice", chatId.c_str());
    return true;
  }
  const char* refused = !in || !in->loaded() ? kReadingUnreadLine
                        : in->messages().size() >= plain::kWaitingMax ? kReadingFullLine : nullptr;
  if (refused) {   // not kept: the import brings its row into the conversation (P10)
    captureOwnerRow(text, fromName, chatId, false);
    return sayInstead(chatId, refused);
  }
  const bool first = in->empty();
  const String host = store::resolvedOrchHost();
  w.text = std::string(text.c_str(), text.length());
  w.from = std::string(fromName.c_str(), fromName.length());
  keepPhotos(host, w);
  w.tzMinutes = (int16_t)(utcOffsetAt((uint32_t)time(nullptr)));
  w.m = rowNumber(captureOwnerRow(text, fromName, chatId, true));
  const plain::HoldVerdict v = in->hold(w);
  const char* line = v == plain::HoldVerdict::KeptInRam ? kReadingRamLine : first ? kReadingLine : nullptr;
  alogf("e2: message to %s kept until the earlier conversation is read in (%s, %u waiting, %u photos, told=%d)",
        chatId.c_str(), v == plain::HoldVerdict::Kept ? "stored" : "RAM only", (unsigned)in->messages().size(),
        (unsigned)w.parts.size(), line ? 1 : 0);
  return line ? sayInstead(chatId, line) : true;
}

// Was the person told why his kept messages wait (keptStalled)?
bool keptTold(const String& chatId) {
  return std::find(s_keptStallTold.begin(), s_keptStallTold.end(), std::string(chatId.c_str())) != s_keptStallTold.end();
}
// The binding a kept message is answered on (null: no turn can run; `line`, for a caller that says it, is the person's
// line). E2-SML2: a setting's line (no key, a cap) is made only while it is still to be said: making it writes the cause
// to the owner's log.
plain::ChatBinding* keptBinding(const String& chatId, std::string* line) {
  const plain::AccountStop stop = stopFor(store::resolvedOrchHost());   // read once: the line is that stop's
  if (stop != plain::AccountStop::None) {
    if (line && !keptTold(chatId)) *line = refusalFor(stop, chatId);
    return nullptr;
  }
  plain::ChatBinding* b = chatFor(chatId, roleOfChat(chatId));
  if (!b && line) *line = s_noStartWhy ? s_noStartWhy : kNoStartLine;
  return b;
}

// No turn can run yet (the chat could not start: the card, memory, a held conversation; E2-REP1: a
// setting, the monthly ceiling, the provider's limit, the park or a pause): the messages stay kept and
// are tried again in a minute, never dropped (their rows are engine 2's, so only a turn stores them,
// ruling 81); the person is told the cause once while it lasts (ruling 116; null or "": no line).
plain::WaitingAnswer keptStalled(const String& chatId, const char* line, const char* kept = nullptr) {
  s_keptRetryAt = millis() | 1;
  if (keptTold(chatId)) return plain::WaitingAnswer::Later;
  s_keptStallTold.push_back(chatId.c_str());
  alogf("e2: chat %s cannot run a turn yet: its kept messages wait and are tried again in a minute", chatId.c_str());
  if (line && *line) sayInstead(chatId, line, kept);
  return plain::WaitingAnswer::Later;
}

// One kept message, answered once the read-in ended: its turn. E2-REP1: a setting or the money gates
// holding every turn back keep it waiting with a retry, the person told the cause once (it is never
// dropped: its row is tagged e2, so neither the import nor a later turn would bring it in).
plain::WaitingAnswer answerKept(const plain::WaitingMessage& w, const String& chatId) {
  if (noAccess(chatId)) {   // G11: access revoked while it waited: told so, no turn
    sayInstead(chatId, kNoAccessLine);
    return plain::WaitingAnswer::Done;
  }
  std::string line;
  plain::ChatBinding* b = keptBinding(chatId, &line);
  if (!b) return keptStalled(chatId, line.c_str());
  if (heapLow(chatId)) {   // G62: kept, tried again in a minute; no line, so no told mark
    s_keptRetryAt = millis() | 1;   // the held head's line still goes on a later try (review of wave 1)
    return plain::WaitingAnswer::Later;
  }
  // Told already and still held: the park is only read, so the retries spend none of its latches.
  const String host = store::resolvedOrchHost();
  std::string why;
  if (keptTold(chatId) &&
      plain::headHeld(host.c_str(), keyOf(host.c_str()), store::providerOverBudget(host), (uint32_t)millis(), why) &&
      !standInNow())
    return keptStalled(chatId, nullptr);
  // E2-FIX14: a kept message's turn passes engine 1's money gates as a new message does (its inbound screen
  // ran when it came): over the limit, parked or paused, no request.
  plain::MessageGateDeps g = gateDeps();
  g.inbound = nullptr;
  const plain::MessageGate gate = plain::gateMessage(g, chatId.c_str(), w.text, /*personWrote=*/true);
  if (gate.verdict != plain::GateVerdict::Run && gate.verdict != plain::GateVerdict::StandIn) {
    alogf("e2: a message to %s kept during the read-in: the head is held (%s), no request", chatId.c_str(), gate.why);
    return keptStalled(chatId, gate.line.c_str(), gate.kept.c_str());
  }
  s_keptStallTold.clear();
  plain::ChatMessage msg;
  msg.probe = gate.probe;
  msg.standIn = gate.verdict == plain::GateVerdict::StandIn;   // E2-PARK1
  msg.text = w.text;
  msg.ch = w.ch;
  msg.src = w.src;
  msg.stored = w.stored;
  msg.parts = w.parts;   // the photos' bytes come from the card's copy (the photo hook)
  // E2-REP4: a head that takes no images reads each photo's kept description and the true text.
  msg.photosBlind = !msg.parts.empty() && !plain::seesPhotos(host.c_str(), store::orchModel(host).c_str());
  if (msg.photosBlind && !w.blindText.empty()) msg.text = w.blindText;
  msg.tzMinutes = w.tzMinutes;
  msg.m = w.m;
  alogf("e2: a message to %s kept during the read-in is answered now", chatId.c_str());
  s_there.wrote(chatId.c_str(), (uint64_t)time(nullptr));   // a kept message
  (void)turnFor(*b, chatId, msg);
  s_turns.fetch_add(1, std::memory_order_relaxed);
  plain::surface::askBox().invalidate();   // round 3: no earlier turn's page served as the last one
  return plain::WaitingAnswer::Done;
}

// Did a turn take this message before a restart (its row or update ids are in the conversation)?
bool keptTaken(const plain::WaitingMessage& w, const String& chatId) {
  plain::ChatBinding* b = keptBinding(chatId, nullptr);
  return b && b->holdsMessage(w.src, w.m);
}

// Every chat's kept messages, answered in order once its read-in ended (tg_poll, between turns;
// looked at every 5 s while any wait).
void answerKeptMessages() {
  static uint32_t last = 0;
  if ((uint32_t)(millis() - last) < 5000) return;
  if (s_keptRetryAt && (uint32_t)(millis() - s_keptRetryAt) < 60000) return;
  last = millis();
  s_keptRetryAt = 0;
  for (size_t i = 0; i < s_waiting.size(); ++i) {
    const std::string chat = s_waiting[i]->chatId();
    plain::WaitingInbox* in = waitingFor(chat);   // read again when the card did not answer before
    const String chatId(chat.c_str());
    if (!in || !in->loaded() || in->empty() || waitsForHistory(chatId, /*quiet=*/true)) continue;
    plain::WaitingDrainFns f;
    f.taken = [&chatId](const plain::WaitingMessage& w) { return keptTaken(w, chatId); };
    f.answer = [&chatId](const plain::WaitingMessage& w) { return answerKept(w, chatId); };
    s_inTurn.store(true, std::memory_order_relaxed);
    s_turnChat = chatId;
    s_answeringKept = true;
    const size_t n = plain::answerWaiting(*in, f);
    s_answeringKept = false;
    s_turnChat = String();
    s_inTurn.store(false, std::memory_order_relaxed);
    alogf("e2: %u kept message(s) of %s answered after the read-in, %u still waiting", (unsigned)n, chatId.c_str(),
          (unsigned)in->messages().size());
  }
}

// Lane E2-FIX14: true when the message was answered before the gates (a re-served update) or by them
// (a block, the limit, the park); `sent` then says whether a line went out. `gate` holds the verdict.
bool answeredBeforeTurn(const String& text, const String& fromName, const String& chatId, const String& host,
                        plain::MessageGate& gate, bool& sent) {
  const std::string stop = refusalFor(stopFor(host), chatId);   // read once: a stop that lifts meanwhile never leaves him with nothing
  if (!stop.empty()) {
    captureOwnerRow(text, fromName, chatId, false);
    leaveToImport(chatId);
    sent = sayInstead(chatId, stop.c_str());
    return true;
  }
  sent = true;
  // RB-TG1 before the gates: an update the resident chat already took (re-served after a restart) is
  // neither answered nor counted again, and never spends the park's one short answer.
  if (!localChat(chatId) && s_chat && s_chat->config().chatId == chatId.c_str() &&
      s_chat->allSeen(telegram::turnUpdateIds(chatId))) {
    alogf("e2: message to %s already taken before the restart: not answered again", chatId.c_str());
    return true;
  }
  gate = plain::gateMessage(gateDeps(), chatId.c_str(), text.c_str(), /*personWrote=*/true);
  if (gate.verdict == plain::GateVerdict::Blocked) {   // engine 1: no turn, nothing kept, its one line
    alogf("moderation: inbound blocked (chat=%s)", chatId.c_str());
    sent = sayInstead(chatId, gate.line.c_str(), gate.kept.c_str());
    return true;
  }
  if (gate.verdict != plain::GateVerdict::Held) return false;
  // No request: the limit, the park or a pause.
  alogf("e2: %s holds the head (%s): no request, %s", host.c_str(), gate.why,
        gate.line.empty() ? "the person was told this episode" : "the person is told");
  captureOwnerRow(text, fromName, chatId, false);
  leaveToImport(chatId);
  sent = !gate.line.empty() && sayInstead(chatId, gate.line.c_str(), gate.kept.c_str());
  return true;
}

// Lane E2-PARK1: the stand-in closed between the gate and the turn (nothing stored, nothing sent): the
// message gets the held head's line as the gate gives it with no fall-back (never silence).
bool heldAfterAll(const String& text, const String& chatId) {
  plain::MessageGateDeps g = gateDeps();
  g.inbound = nullptr;
  g.standIn = nullptr;
  const plain::MessageGate gate = plain::gateMessage(g, chatId.c_str(), text.c_str(), /*personWrote=*/true);
  handBack(gate.probe);
  alogf("e2: the fall-back for %s closed before the turn: %s", chatId.c_str(), gate.why);
  return !gate.line.empty() && sayInstead(chatId, gate.line.c_str(), gate.kept.c_str());
}

// G101: engine 1's one-time notice that a refreshed model list dropped the owner's stored head or helper model
// (store::takeModelNotice), taken only on the owner's own turn (the spend freeze's owner test) and delivered as
// a device line into his chat and its history; any other turn leaves it pending.
void takeModelNoticeFor(const String& chatId) {
  if (!limitChatOf(std::string(chatId.c_str())).notice) return;
  const std::string text = store::takeModelNotice();
  if (text.empty()) return;
  const String line(text.c_str());
  sayInstead(chatId, line.c_str());   // E2-NTC1: recorded in his conversation (it was a "system" row nothing read)
}

// E2-Z15 item 12 (ruling 133 item 4): at the first boot where the card answers, the conversations and the members'
// notes the flash tier kept go to the card once (plain/flash_carry.h), before any chat boots on the card, with one
// line to the owner. Held routine notes on flash go by loadOutboxes (E2-Z12). tg_poll only.
void carryFlashOnce() {
  static bool done = false;
  if (done || !s_begun) return;
  done = true;
  if (!txdev::cardUsable() || !flashMounted()) return;
  const std::vector<std::string> folders = txdev::flashFolders();
  const uint32_t notesCarried = notesdev::carryMemberNotes();
  if (folders.empty() && !notesCarried) return memory::clearCardHold();
  plain::CarryReport r;
  {
    PsramFirstScope psram;   // E2-CARD1: a chat whose import is due keeps its first conversation for it
    r = plain::carryConversations(txdev::flashTxFiles(), txdev::cardTxFiles(), folders, migratedev::importDue);
  }
  if (!r.kept) memory::clearCardHold();
  s_gens.clear();   // the card's numbers moved: read again (primeGenerations, after the carry)
  alogf("e2: flash carried to the card: conversations=%u current=%u stayed=%u unreached=%u kept=%u bytes=%u notes=%u",
        (unsigned)r.conversations, (unsigned)r.current, (unsigned)r.stayed, (unsigned)r.unreached, (unsigned)r.kept,
        (unsigned)r.bytes, (unsigned)notesCarried);
  const String owner = notice::ownerChat();   // E2-NTC1: the one resolver
  const char* line = r.kept ? kFlashCarryKeptLine : kFlashCarriedLine;   // the counts are in the log line above
  if (r.kept || r.conversations || notesCarried) (void)sayInstead(owner.length() ? owner : String("web"), line);
}

// G61: the person hears that the conversation is on internal flash (once a boot), and again after
// summarised history left the tier.
void tellFlashTier(const String& chatId) {
  static bool told = false, closedTold = false;
  static uint64_t liveSeen = 0;
  static uint32_t bulkSeen = 0;
  if (!txdev::flashThisBoot() || noTier()) return;
  const uint64_t closed = txdev::flashTierClosedLeft(), live = txdev::flashTierLeft() - closed;
  if (closed && !closedTold) {   // PC-0463: earlier conversations left, said once a boot
    closedTold = told = true;
    liveSeen = live;
    (void)sayInstead(chatId, kFlashTierClosedLine);
    return;
  }
  if (told && live == liveSeen) return;
  // E2-Z17 B3: a card held from boot is told by the boot's own notice (sdHeldFromBootNoticeE2: reseat or replace).
  if (!told && live == liveSeen && txdev::cardHeldFromBoot()) return void(told = true);
  // E2-Z24: attachments left. The owner's copy pass (E2-COPYA): the log says so, the person is told nothing (a view
  // of one says it is gone, and the assistant tells them then).
  const uint32_t bulk = txdev::flashTierBulkLeft();
  if (bulk != bulkSeen) alogf("e2: stored attachments left internal memory to free space (%u)", (unsigned)bulk);
  const char* line = live != liveSeen ? kFlashTierFullLine : kFlashTierLine;
  told = true;
  liveSeen = live;
  bulkSeen = bulk;
  (void)sayInstead(chatId, line);
}

// One person's message as one engine-2 turn (tg_poll). Returns whether a reply went out.
bool runOne(const String& text, const String& fromName, const String& chatId) {
  if (noAccess(chatId)) {   // G11: engine 1's line, the message kept in the chat's history; no request
    captureOwnerRow(text, fromName, chatId, false);
    alogf("e2: chat %s has no access: told so, no turn", chatId.c_str());
    return sayInstead(chatId, kNoAccessLine);
  }
  const String host = store::resolvedOrchHost();
  plain::MessageGate gate;
  bool gated = false;
  if (answeredBeforeTurn(text, fromName, chatId, host, gate, gated)) return gated;
  // E2-FIX13: kept while the earlier conversation is read in, and after it behind the messages kept
  // before (answered in order on this task's next pass; each kept turn passes the gates again).
  if (hasKept(chatId) || waitsForHistory(chatId)) {
    handBack(gate.probe);
    return keepMessage(text, fromName, chatId);
  }
  tools::connectorsdev::beforeTurn();   // E2-P-CONN1: engine 1's MCP reconcile and discovery, before the turn
  const std::string model(store::orchModel(host).c_str());
  plain::ChatBinding* b = chatFor(chatId, roleOfChat(chatId));
  if (!b) {
    handBack(gate.probe);
    captureOwnerRow(text, fromName, chatId, false);
    return sayInstead(chatId, s_noStartWhy ? s_noStartWhy : kNoStartLine);
  }
  plain::ChatMessage msg;
  msg.ch = channelOf(chatId);
  if (!localChat(chatId)) msg.src = telegram::turnUpdateIds(chatId);
  msg.stored = telegram::turnStoredPaths(chatId);   // E2-FIX10: the files stored for this message (E2-IN1: a web one's too)
  // RB-TG1: a message the transcript already holds (re-served after a restart) was stored and
  // answered then: no second row, no second answer.
  if (b->allSeen(msg.src)) {
    alogf("e2: message to %s already taken before the restart: not answered again", chatId.c_str());
    handBack(gate.probe);
    return true;
  }
  if (heapLow(chatId)) {   // G62: as engine 1, the message is deferred before its row (the person resends)
    handBack(gate.probe);
    return sayInstead(chatId, kLowMemoryLine);
  }
  takeModelNoticeFor(chatId);   // G101: the owner's one-time notice of a dropped model, before his answer
  msg.probe = gate.probe;
  msg.standIn = gate.verdict == plain::GateVerdict::StandIn;   // E2-PARK1: start on the fall-back
  const String row = captureOwnerRow(text, fromName, chatId, true);
  // E2-P-PHOTO: a head without image input reads each photo's one description (engine 1's caption walk,
  // made only for such a head) as its line; a seeing head gets the pixels and no caption call.
  msg.photosBlind = !plain::seesPhotos(host.c_str(), model);
  msg.text = plain::photoText(s_photos.get(), host.c_str(), model, std::string(text.c_str(), text.length()));
  msg.parts = plain::photoParts(s_photos.get(), host.c_str(), model, msg.text);
  msg.tzMinutes = (int16_t)(utcOffsetAt((uint32_t)time(nullptr)));
  msg.m = rowNumber(row);
  plain::Status st;
  const bool sent = turnFor(*b, chatId, msg, &st);
  tellFlashTier(chatId);   // G61
  return msg.standIn && st.err == nimbus::orch::tx::Err::Busy ? heldAfterAll(text, chatId) : sent;
}

// ---- what the owner's commands ask of engine 2 -----------------------------------------

// The chat's binding for its configured head, booted; null when no turn could run for it.
plain::ChatBinding* bindingFor(const String& chatId) {
  const String host = store::resolvedOrchHost();
  if (stopped(host)) return nullptr;
  return chatFor(chatId, roleOfChat(chatId));
}

// /clear's next number, stored before anything uses it (P7; E2-FIX3, R2 and R4): never a number a
// transcript holds; an unreadable number is left by writing a fresh one; a write the card did not
// take did not happen, here or in RAM. False: the chat stays on its number.
bool advanceGeneration(const String& chatId) {
  uint32_t now = 0;
  const bool read = generationOf(chatId, now);
  uint32_t next = now + 1;
  if (!noTier()) {
    nimbus::orch::tx::TxFiles& files = txFiles();
    if (!plain::freeGeneration(files, chatId.c_str(), read ? now : 0, next) ||
        !plain::storeGeneration(files, chatId.c_str(), next)) {
      alogf("e2: /clear %s refused: conversation number %u not stored", chatId.c_str(), (unsigned)next);
      return false;
    }
  } else if (!read) {
    return false;
  }
  s_gens.set(chatId.c_str(), next);
  return true;
}

// Review of wave 1: a sub-agent's brief stops at the newest episodic row of the chat when its /clear landed (RAM,
// tg_poll). Since G74 the /clear also writes its boundary row (ev:clear,e2), which stops the brief after a
// restart too; engine 2's own search reads that row as its own, not as a boundary (E2-Z15 item 3).
std::vector<std::pair<std::string, std::string>> s_clearCut;   // chat, its newest row id at the clear

// A chat's newest conversation rows as a sub-agent's brief reads them (G45: messages, images, files, audio).
std::vector<nimbus::orch::EpisodicMessage> briefRows(const std::string& chatId, int limit) {
  nimbus::orch::MsgQuery q;
  q.sessionId = chatId;
  q.haveKind = true;
  q.kind = nimbus::orch::MsgKind::Message;
  q.alsoKinds = {nimbus::orch::MsgKind::Image, nimbus::orch::MsgKind::File, nimbus::orch::MsgKind::Audio};
  q.limit = limit;
  memory::Lock lk;
  return memory::episodic().query(q);
}

std::string newestRowOf(const String& chatId) {
  const std::vector<nimbus::orch::EpisodicMessage> rows = briefRows(chatId.c_str(), 1);
  return rows.empty() ? std::string() : rows.front().id;
}

void noteClearCutoff(const String& chatId) {
  const std::string id = newestRowOf(chatId);
  for (auto& c : s_clearCut)
    if (c.first == chatId.c_str()) return void(c.second = id);
  s_clearCut.emplace_back(chatId.c_str(), id);
}

std::string clearedThru(const std::string& chatId) {
  for (const auto& c : s_clearCut)
    if (c.first == chatId) return c.second;
  return std::string();
}

// /clear's new conversation `key` takes the turns held in RAM (E2-FIX3; E2-Z40: a stand-in's too, attach). False:
// the card refused them: still held, stored in `key` before the next message.
bool heldIntoNew(plain::ChatBinding& held, bool standIn, const String& chatId, const std::string& key) {
  if (standIn) {
    const bool ok = held.attach(key);
    alogf("e2: /clear %s: the turns held under a stand-in %s %s", chatId.c_str(), ok ? "stored in" : "not yet stored in",
          key.c_str());
    if (ok) heldStoredAndDropped(held.config().chatId);   // E2-Z58 review D: stored; the caller drops the binding
    return ok;
  }
  const plain::Status st = held.storeHeldAs(key);
  alogf("e2: /clear %s: the turns held in RAM %s %s (%s)", chatId.c_str(), st.ok() ? "stored in" : "not yet stored in",
        key.c_str(), nimbus::orch::tx::errSlug(st.err));
  if (st.ok()) heldStoredAndDropped(held.config().chatId);   // E2-Z58 review D
  return st.ok();
}

// Lane E2-FIX610: the conversation `key` is over: its photo copies at the provider are deleted (plain/photo_copies.h).
void dropPhotoCopies(const std::string& key) {
  if (key.empty()) return;
  if (s_chat && s_chat->config().chatKey == key) endWantedCopies();   // the binding stays, for the turns it holds in RAM
  const int n = plain::endPhotoCopies(txFiles(), key, {(uint32_t)millis(), noticeNow()});
  if (n) alogf("e2: %s is over: %d photo copies at the provider are being deleted", key.c_str(), n);
}
// And every conversation of a chat that lost its access, once after each change of who has it (any task sets the flag;
// tg_poll reads the store).
std::atomic<bool> s_accessChanged{false};
void dropRemovedCopies() {
  if (!s_accessChanged.exchange(false, std::memory_order_relaxed)) return;
  if (s_chat && noAccess(String(s_chat->config().chatId.c_str()))) endWantedCopies();
  std::vector<std::string> folders;
  if (!txdev::txFolders(folders)) return s_accessChanged.store(true, std::memory_order_relaxed);   // away: the next pass
  const int n = plain::endRemovedPhotoCopies(
      txFiles(), folders, [](const std::string& chat) { return noAccess(String(chat.c_str())); },
      {(uint32_t)millis(), noticeNow()});
  if (n) alogf("e2: %d photo copies of chats without access are being deleted at the provider", n);
}

// The conversation a /clear of `chatId` ends (`held`: the turns it holds in RAM).
std::string endedKey(const plain::ChatBinding* held, const String& chatId) {
  return held ? held->config().chatKey : txKeyFor(chatId);
}

bool clearChat(const String& chatId, String& why) {
  why = String();
  flushHeldNowIfCard();   // E2-Z52: held turns to their own conversation first
  // E2-STORE with E2-CHAT: a binding whose turns are held only in RAM is never dropped with them
  // (ruling 81). The conversation stays as it is until the card is back. E2-FIX3 (finding R1): when
  // a history import that cannot finish is all that holds it, /clear stores those turns in the new
  // conversation (the earlier history stays on the card as it is).
  plain::ChatBinding* held = s_chat && s_chat->config().chatId == chatId.c_str() ? s_chat.get() : nullptr;
  // E2-Z40: a stand-in is never refused here: /clear is its way out (its held turns start the new conversation).
  const bool standIn = held && held->provisional();
  const bool moveHeld = held && !held->provisional() && !held->reload();
  if (moveHeld && !held->importStuck()) {
    alogf("e2: /clear %s refused: the turns held in RAM are not stored yet", chatId.c_str());
    why = kClearNotStoredLine;
    return false;
  }
  const std::string ended = endedKey(held, chatId);
  if (!advanceGeneration(chatId)) {
    why = kClearNotStoredLine;
    return false;
  }
  noteClearCutoff(chatId);   // the new conversation starts here, whatever the binding answers next
  // G74 (E2-Z8): engine 1's boundary row, once the new number is stored: the web chat's divider, the
  // earlier engine's history and a sub-agent's brief stop at it, after a restart too (tagged e2: never imported).
  (void)memory::captureMessage(chatId.c_str(), "system", nimbus::orch::MsgKind::Message, String(kClearRowText), "",
                               String(kClearRowTags));
  const std::string key = txKeyFor(chatId);
  const bool keepHeld = (standIn || moveHeld) && !heldIntoNew(*held, standIn, chatId, key);
  if (held && !keepHeld) {   // round 3: reload() or heldIntoNew stored what was held
    heldStoredAndDropped(held->config().chatId);
    s_chat.reset();   // the arena goes back first
  }
  dropPhotoCopies(ended);
  alogf("e2: /clear %s: conversation %s", chatId.c_str(), key.c_str());
  s_noStartWhy = nullptr;
  if (bindingFor(chatId)) return true;
  if (s_noStartWhy) why = s_noStartWhy;
  return false;
}

// G64 (E2-Z8): the last manual compaction and the chat's figures after it, for the test seams (CTX?,
// /api/test/ctx), read from any task.
std::mutex s_compactMx;
std::string s_compactLast = "none";
void noteCompaction(plain::ChatBinding& b, const String& chatId, const plain::Status& st) {
  plain::BudgetView v;
  const bool view = b.budgetView(v).ok();
  char line[200];
  snprintf(line, sizeof line, "chat=%s result=%s reqs=%u recent=%u summary=%u due=%u", chatId.c_str(),
           nimbus::orch::tx::errSlug(st.err), (unsigned)s_transport.requests, view ? (unsigned)v.recentTokens : 0u,
           view ? (unsigned)v.summaryTokens : 0u, view ? (unsigned)v.dueTokens : 0u);
  std::lock_guard<std::mutex> lk(s_compactMx);
  s_compactLast = line;
}

// E2-Z15 item 10 (person-facing, PC-0466): /compact's lines: said only when the run really starts, or why not.
constexpr const char* kCompactStartedLine = "Summarizing older messages now.";
constexpr const char* kCompactBusyLine = "Already summarizing this conversation. You'll get a message when it's done.";
// E2-Z24: eight chats already waiting (engine 1's words for its own full summary queue, person-facing).
constexpr const char* kCompactQueueFullLine =
    "The assistant is busy summarizing other conversations. Try again in a few minutes.";
constexpr const char* kCompactUnloadedLine = "This conversation is still opening. Try again in a minute.";

// `acknowledge`: say why when it cannot run (busy, not loaded); the start line itself is /compact's (staged below).
bool compactChatWith(const String& chatId, bool acknowledge) {
  plain::ChatBinding* b = bindingFor(chatId);
  if (!b) return false;
  s_transport.reset();
  plain::Status st;
  {
    PsramFirstScope psramFirst;
    st = b->compactNow();
  }
  if (acknowledge && st.err == nimbus::orch::tx::Err::Busy) (void)sayInstead(chatId, kCompactBusyLine);
  if (acknowledge && st.err == nimbus::orch::tx::Err::NotStored && b->unloaded()) (void)sayInstead(chatId, kCompactUnloadedLine);
  alogf("e2: /compact %s: %s@%s reqs=%u", chatId.c_str(), nimbus::orch::tx::errSlug(st.err), st.where ? st.where : "",
        (unsigned)s_transport.requests);
  noteCompaction(*b, chatId, st);   // G64: what CTX? and /api/test/ctx report
  return true;   // the driver answered on the chat (done, nothing to do, or failed), or the line above said why not
}

// E2-Z17 (G100): /compact is staged as engine 1's manual summary is: the command says it started and returns at
// once, and the summary runs from the next pump pass (drainStagedCompact), never inside the command; the driver's
// own line follows when it is done. One staged at a time; a chat not loaded is told so and nothing is staged.
// E2-Z24 (review item 14): one staged per chat, chats in the order they asked (plain::CompactQueue): another chat's
// /compact waits its turn; only the same chat's second /compact is told its summary is already running.
plain::CompactQueue s_compactStaged;   // tg_poll only

bool compactChat(const String& chatId) {   // /compact
  plain::ChatBinding* b = bindingFor(chatId);
  if (!b) return false;
  if (b->unloaded()) return sayInstead(chatId, kCompactUnloadedLine), true;
  const plain::CompactQueue::Stage st = s_compactStaged.stage(chatId.c_str());
  if (st == plain::CompactQueue::Stage::Already) return sayInstead(chatId, kCompactBusyLine), true;
  if (st == plain::CompactQueue::Stage::Full) return sayInstead(chatId, kCompactQueueFullLine), true;
  (void)sayInstead(chatId, kCompactStartedLine);
  return true;
}

void drainStagedCompact() {
  if (s_compactStaged.empty() || s_inTurn.load(std::memory_order_relaxed)) return;
  const String chat(s_compactStaged.take().c_str());   // one chat a pass
  (void)compactChatWith(chat, true);
}

// PC-0177: engine 2's budget figures (rulings 105 and 106), in tokens. The owner's copy pass (E2-COPYA): a bare
// /budget shows the spending text only; the figures go to the log for support, never to the chat.
String budgetViewText(const String& chatId) {
  plain::ChatBinding* b = bindingFor(chatId);
  plain::BudgetView v;
  if (!b || !b->budgetView(v).ok()) return String();
  alogf("e2: /budget in tokens: system %u, tools %u, fixed %u; summary %u (cap %u); recent %u (part %u); compaction "
        "%u, aim %u; rounds %u, hard limit %u s",
        (unsigned)v.systemTokens, (unsigned)v.toolsTokens, (unsigned)v.fixedTokens, (unsigned)v.summaryTokens,
        (unsigned)v.summaryBudgetTokens, (unsigned)v.recentTokens, (unsigned)v.recentPartTokens, (unsigned)v.dueTokens,
        (unsigned)v.aimTokens, (unsigned)v.maxRounds, (unsigned)v.hardTimeS);
  return String();
}

const e2cmd::EngineOps& engineOps() {
  static e2cmd::EngineOps ops;
  if (!ops.clear) {
    ops.clear = clearChat;
    ops.compact = compactChat;
    ops.budgetView = budgetViewText;
  }
  return ops;
}

// The staged post-update notice (stageUpdateNotice may run on any task): one slot in PSRAM (as on
// engine 1), copied under the spinlock into a second PSRAM buffer the poll task reads, nothing
// allocated or logged inside it, nothing large on the tg_poll stack.
constexpr size_t     kNoticeBytes = 512;
char                 (&s_noticeText)[kNoticeBytes] = ::nimbus::psramStatic<char[kNoticeBytes]>();
char                 (&s_noticeOut)[kNoticeBytes] = ::nimbus::psramStatic<char[kNoticeBytes]>();   // tg_poll only
volatile bool        s_noticePending = false;
portMUX_TYPE         s_noticeMux = portMUX_INITIALIZER_UNLOCKED;

void drainUpdateNotice() {
  if (!s_noticePending) return;
  portENTER_CRITICAL(&s_noticeMux);
  memcpy(s_noticeOut, s_noticeText, kNoticeBytes);
  s_noticePending = false;
  portEXIT_CRITICAL(&s_noticeMux);
  // E2-NTC1: sent and recorded in his conversation (the "system" row before was read by nothing: the regression of
  // engine 1's recordNotice, which stored it as his chat's assistant row).
  (void)notice::toOwner(String(s_noticeOut), telegram::ownerChat, /*block=*/false);
}

// The owner chat's engine boots before its first message, so the seen index holds what the card
// holds before a re-served update is answered (RB-TG1). tg_poll, once.
bool s_bootTried = false;

// Lane E2-FIX14: the web page's "Clear conversation", staged by requestConvClear (any task) and run on
// tg_poll as the web chat's /clear (clearChat): a new conversation, the earlier one kept on the card.
// A clear that could not start is told on the web chat with its true cause.
std::atomic<bool> s_convClearReq{false};
void drainConvClear() {
  if (!s_convClearReq.exchange(false, std::memory_order_relaxed)) return;
  String why;
  const bool started = clearChat("web", why);
  alogf("e2: the web page's clear conversation: %s", started ? "a new conversation" : "not started");
  if (!started) sayInstead("web", why.length() ? why.c_str() : kNoStartLine);
}

void bootOwnerChat() {
  if (s_bootTried) return;
  if (!memory::episodicIndexComplete()) return;   // E2-MIG: tried again once the history is indexed
  s_bootTried = true;
  const String owner = telegram::ownerChat();
  const String host = store::resolvedOrchHost();
  if (owner.length() == 0 || stopped(host)) return;
  (void)chatFor(owner, roleOfChat(owner));
}

// Lane E2-FIX12: what the boot's crash resume sent goes where a turn's reply goes in the chat's
// history (runOne's rows), and a resumed turn's deferred effects run as after any turn.
void onResumed(const std::string& chat, const plain::ResumeReport& r) {
  using BootAction = nimbus::orch::intents::BootAction;
  const plain::TurnOutcome& out = r.outcome;
  std::string assistant;
  if (r.action == BootAction::Resume && out.delivered) assistant = out.text;
  if (r.action == BootAction::SendStored) assistant = r.text;
  if (!assistant.empty())
    memory::captureMessage(chat.c_str(), "assistant", nimbus::orch::MsgKind::Message, String(assistant.c_str()), "", "e2");
  // E2-NTC1: the crash notice and a resumed turn's status line are recorded where they went out (the binding's
  // deliverRecorded, d.recordLine), as a turn's are.
  if (r.action == BootAction::Resume) runDeferred(out.deferred, String(chat.c_str()));
}

// Lane E2-FIX12: a person's message a restart cut (the crash journal names its chat) is taken up
// at boot by that chat's engine (plain/resume.h: one resume, else the plain crash notice), before
// the owner chat boots. The boot is journaled like a turn, so a cut inside the resume is named at
// the next boot. A chat that cannot boot gets the crash notice the device kept (a crash only).
// tg_poll, once (tried again while the chat waits for its history import).
bool s_lostTried = false;
void bootLostChat() {
  if (s_lostTried) return;
  std::string chat, kind;
  if (!nimbus::crash::lostOwnerTurn(chat, kind)) {
    s_lostTried = true;
    return;
  }
  const String chatId(chat.c_str());
  if (noAccess(chatId)) {   // G11: a chat with no access is never resumed
    s_lostTried = true;
    nimbus::crash::dropOwnerNotice();
    return;
  }
  if (waitsForHistory(chatId)) return;
  s_lostTried = true;
  const String host = store::resolvedOrchHost();
  if (stopped(host)) {
    alogf("e2: the restart cut a message to %s; its engine cannot start", chatId.c_str());
    nimbus::crash::releaseOwnerNotice();
    return;
  }
  alogf("e2: the restart cut a message to %s: its chat boots now", chatId.c_str());
  nimbus::crash::turnStarted(kind == "console" ? nimbus::orch::kTurnSourceSerial : nimbus::orch::kTurnSourceOwner,
                             chat, kind == "photo" ? "[image]" : kind == "file" ? "[file]" : "");
  s_inTurn.store(true, std::memory_order_relaxed);
  plain::ChatBinding* b = chatFor(chatId, roleOfChat(chatId));
  s_inTurn.store(false, std::memory_order_relaxed);
  nimbus::crash::turnEnded();
  // Dropped only when the engine sent the person a line (the answer, the stored answer or its
  // notice); a boot that found no open turn, or whose send was refused, leaves the person the
  // device's own notice (a crash only).
  using BootAction = nimbus::orch::intents::BootAction;
  const plain::ResumeReport* r = b ? &b->lastResume() : nullptr;
  const bool told = r && r->status.ok() &&
                    (r->action == BootAction::Resume || r->action == BootAction::SendStored || r->action == BootAction::Notice);
  if (!told) return nimbus::crash::releaseOwnerNotice();
  s_there.wrote(chat, (uint64_t)time(nullptr));   // a message taken up: he is there (E2-SAY1)
  nimbus::crash::dropOwnerNotice();
}

// ---- reminders and routines (lane E2-SCHED) ------------------------------------------
namespace sch = nimbus::orch::schedule;

// Engine 1's nightly upkeep record (lib/harness dream.h kLoopId, an engine-1 file): no model text.
constexpr char kUpkeepId[] = "dream";

// One outbox of routine notes per chat, on the card (/mem/routines/held-<chat>.json); with no card on the
// internal-flash tier of a no-card boot (G13, txdev::routineFilesOrNull), one outbox per chat and tier. tg_poll only.
struct HeldSlot {
  std::string chatId;
  nimbus::orch::tx::TxFiles* tier;
  std::unique_ptr<plain::HeldStore> store;
};
std::vector<HeldSlot> s_held;

plain::HeldStore* heldOn(const std::string& chatId, nimbus::orch::tx::TxFiles* tier) {
  if (!tier) return nullptr;   // a fitted card is away: no outbox, a routine waits as "no card"
  for (HeldSlot& h : s_held)
    if (h.chatId == chatId && h.tier == tier) return h.store.get();
  const PsramFirstScope psram;   // E2-Z17 (B6): an outbox lives for the boot: PSRAM, not internal
  std::unique_ptr<plain::HeldStore> st(
      new (std::nothrow) plain::HeldStore(plain::heldFileOn(*tier, plain::heldPathFor(chatId))));
  if (!st) return nullptr;
  (void)st->load();
  s_held.push_back(HeldSlot{chatId, tier, std::move(st)});
  return s_held.back().store.get();
}

plain::HeldStore* heldFor(const std::string& chatId) { return heldOn(chatId, txdev::routineFilesOrNull()); }

plain::QuietHours quietNow() {
  plain::QuietHours q;
  q.endMinute = loops::quietHoursEndMinute();
  return q;
}

int16_t tzNow() { return (int16_t)utcOffsetAt((uint32_t)time(nullptr)); }

// The chat a fire delivers to with no binding (a head engine 2 cannot boot): the reminder's text
// still goes, through the same one-part send. E2-NTC1: with no transcript to append to, what went is recorded as the
// device's notice (its row; the chat's next turn takes it), with its mark (E2-SML3 U4). Only a reminder goes here.
plain::OwnerSink bareSink(const std::string& chatId) {
  static Channel ch;
  ch.send = sendOnePart;
  ch.isAllowed = [](const std::string&) { return true; };
  return plain::bareOwnerSink(
      chatId,
      [](const plain::DeliverInput& in, plain::DeliverOutcome& out) {
        return plain::deliverTurn(plain::DeliverDeps{&ch, nullptr, nullptr}, in, out);
      },
      [chatId](const std::string& words, bool outside) {
        recordNotice(String(chatId.c_str()), String(words.c_str()), "", outside);
        alogf("e2: reminder to %s sent with no transcript (the chat could not start)", chatId.c_str());
      });
}

// A fire with no chat binding (a head engine 2 cannot boot): the reminder's text still goes; a
// routine waits as "chat could not start" (P15: the card is there, so not "no card").
void bareBinding(sch::FireBinding& fb, const std::string& chatId) {
  fb.owner = bareSink(chatId);
  fb.files = txdev::routineFilesOrNull();   // G13: the flash tier with no card at boot
  fb.tzMinutes = tzNow();
  fb.dayStartMin = store::dayStartMin();
}

// The log's word for an entry's kind.
const char* kindWord(sch::Kind k) {
  if (k == sch::Kind::Reminder) return "reminder";
  return k == sch::Kind::Wakeup ? "wakeup" : "routine";
}

// Lane E2-FIX14: a routine or a wake-up (E2-P-MEM) sends no request while the head's provider is over its
// limit or held by the park (a refused key, an empty credit, a pause); it waits for its next slot. A
// reminder goes (it sends its stored text, no request). The overall monthly limit first, as before.
// E2-PARK1 R8: a turn no person writes (a routine, a wake-up, an agent's report) while the head is held, or its
// re-check is due: true when a stand-in is open, so the turn starts there instead of waiting (engine 1's
// start-past covers every turn); never the head's re-check.
bool unattendedStandIn(const std::string& provider, bool held) {
  nimbus::orch::ParkEntry e;
  const bool due = plain::parkEntryOf(provider, (uint32_t)millis(), e) && e.kind != nimbus::orch::ParkKind::None &&
                   (e.seamMask & (1u << (uint8_t)nimbus::orch::PaidSeam::Chat)) && !e.recheckInMs;
  return (held || due) && standInNow();
}

bool routineHeld(sch::Kind kind, const String& host, nimbus::orch::FireOutcome& out, bool& standIn) {
  standIn = false;
  if (kind == sch::Kind::Reminder) return false;
  if (spend::frozen()) {
    out.deferred = true;
    out.error = nimbus::orch::kSpendFrozenError;
    return true;
  }
  std::string held;
  const std::string provider(host.c_str());
  const bool h = plain::headHeld(provider, keyOf(provider), store::providerOverBudget(host), (uint32_t)millis(), held);
  if ((standIn = unattendedStandIn(provider, h))) return false;
  if (!h) return false;
  out.deferred = true;
  out.error = "paid requests are held: " + held;
  return true;
}

// G07, G50: a wake-up's or an owner reminder's turn in its chat (engine 1 runs it there, with the chat's
// conversation): its device note, the class of its fire for the seams, its reply an ordinary reply.
nimbus::orch::FireOutcome chatFireTurn(plain::ChatBinding& b, const String& chat, const sch::ChatFire& f, bool standIn) {
  plain::ChatMessage msg;
  msg.trigger = plain::Trigger::Routine;
  msg.standIn = standIn;
  msg.text = f.text;
  msg.outside = f.outside;   // E2-SML3
  msg.closed = true;
  msg.ch = channelOf(chat);
  msg.tzMinutes = tzNow();
  s_fireFacts = nimbus::orch::UnattendedFacts{};
  s_fireFacts.cls = f.cls;
  s_fireFacts.hops = f.hops;
  plain::Status st = plain::Status::success();
  s_inTurn.store(true, std::memory_order_relaxed);
  s_turnChat = chat;
  s_fireTurn.store(true, std::memory_order_relaxed);
  bool replied = false;
  (void)turnFor(b, chat, msg, &st, &replied);
  s_fireChatTurnRan = true;   // E2-Z28: the binding's part count restarted with this turn (the fire log's parts)
  s_fireTurn.store(false, std::memory_order_relaxed);
  s_fireFacts = nimbus::orch::UnattendedFacts{};
  s_turns.fetch_add(1, std::memory_order_relaxed);
  plain::surface::askBox().invalidate();   // round 3: no earlier turn's page served as the last one
  s_turnChat = String();
  s_inTurn.store(false, std::memory_order_relaxed);
  return sch::chatTurnOutcome(st, replied, (uint64_t)time(nullptr));   // review of wave 2: a status line is no answer
}

// Review of wave 1: a routine or wake-up waits below engine 1's automatic-turn floor (a reminder goes).
bool autoHeapLow(sch::Kind kind, const String& chat, nimbus::orch::FireOutcome& out) {
  if (kind == sch::Kind::Reminder || !heapLow(chat, ORCH_AUTO_TURN_MIN_HEAP)) return false;
  out.deferred = true;
  out.retryAfterSec = 60;
  return true;
}

// G07, G50: a wake-up, and an owner's reminder while its head can answer, is a turn in its chat; a reminder
// whose head is held or refused sends its stored text (fire: no inChat answer).
void bindChatTurns(sch::FireBinding& fb, plain::ChatBinding* b, const String& chat, sch::Kind kind, const String& host,
                   bool standIn) {
  bool si = standIn;
  if (kind == sch::Kind::Reminder) {
    nimbus::orch::FireOutcome probe;
    if (stopped(host) || routineHeld(sch::Kind::Wakeup, host, probe, si)) return;
  }
  fb.inChat = [b, chat, si](const sch::ChatFire& f) { return chatFireTurn(*b, chat, f, si); };
  fb.ownerWroteAt = s_ownerWroteAt;   // E2-Z28: hops count since the owner last wrote (engine 1)
  const uint64_t now = (uint64_t)time(nullptr);
  fb.quiet = plain::inQuiet(quietNow(), now, tzNow());   // review of wave 2: held, as engine 1
  // E2-Z17 (B1): a wake-up in quiet hours waits for their end, then runs in its chat.
  if (fb.quiet) fb.quietLeftS = (uint32_t)(plain::quietEndAfter(quietNow(), now, tzNow()) - now);
}

// E2-Z15 item 12 (ruling 133 item 3): while a fitted card is held from boot the routines run from flash, where
// the card's outside-content marks cannot be read: fail closed, as after outside content (no grants).
bool routineGrantsNow() { return loops::routineGrants() && !txdev::cardHeldFromBoot(); }

// Review of wave 2: an isolated routine or wake-up fire is a turn nobody writes for the registry's rails
// (inScheduledTurn, unattendedFacts: engine 1's OwnerAttended rows close to it); a wake-up's in-chat turn sets
// its own facts (chatFireTurn). A reminder's stored text needs none.
void routineTurn(sch::Kind kind, bool on, const std::string& chat = std::string()) {
  if (kind == sch::Kind::Reminder) return;
  s_fireFacts = nimbus::orch::UnattendedFacts{};
  s_fireChat = on ? chat : std::string();   // E2-Z28: the fire's own chat, where its sub-agent's report comes back
  if (on) {
    s_fireFacts.cls = kind == sch::Kind::Wakeup ? nimbus::orch::TurnClass::Wakeup : nimbus::orch::TurnClass::Routine;
    s_fireFacts.routineGrants = routineGrantsNow();
  }
  s_fireTurn.store(on, std::memory_order_relaxed);
}

// G48: engine 1's spawn origin of a routine (engine.cpp runTurn, ruling 76 item 7): unattended, no attach
// and no owner project; with the owner's switch on it may start sub-agents in its own run (the caps of
// ruling 80), otherwise in none (refused).
void routineOrigin(sch::Kind kind) {
  if (!g_jobs) return;
  const bool spends = kind != sch::Kind::Reminder && routineGrantsNow();
  g_jobs->setSpawnOrigin(JobEngine::SpawnOrigin{true, false, spends, spends ? g_jobs->beginRun() : 0u});
}

// E2-Z17 (B1): what an isolated fire did with its note, for its log line ("-" when no routine ran).
const char* s_fireResult = "-";
int s_fireTools = -1;   // E2-Z21 (item 6): the tools an isolated fire offered (-1: none ran)
const char* fireResultWord(plain::FireResult r) {
  switch (r) {
    case plain::FireResult::Sent: return "sent";
    case plain::FireResult::Held: return "held(quiet)";
    case plain::FireResult::Silent: return "silent";
    default: return "failed";
  }
}

// The tier a fire's routine files are on: the card, the flash tier (held: a fitted card did not answer at
// boot, so no grants, ruling 133 item 3), or none (a fitted card is away: a routine waits).
const char* fireTierWord() {
  if (!txdev::routineFilesOrNull()) return "none";
  if (!txdev::flashThisBoot()) return "card";
  return txdev::cardHeldFromBoot() ? "flash(held)" : "flash";
}

// One schedule entry's fire (the loops tick, tg_poll, between turns).
nimbus::orch::FireOutcome fireEntry(const String& chatIn, const String& id) {
  nimbus::orch::FireOutcome out;
  const std::string sid(id.c_str(), id.length());
  if (sid == kUpkeepId) {   // engine 1's memory upkeep: engine 2 keeps no vector memory to tend
    out.ok = true;
    out.detail = std::to_string((unsigned long)time(nullptr));
    alog("e2: the nightly upkeep record is engine 1's: nothing to run");
    return out;
  }
  sch::Kind kind = sch::Kind::Routine;
  if (!sch::entryKind(scheduledev::host(), sid, kind)) kind = sch::Kind::Routine;   // fire() answers it
  const String chat = chatIn.length() ? chatIn : telegram::ownerChat();
  const std::string chatId(chat.c_str(), chat.length());
  const String host = store::resolvedOrchHost();
  bool standIn = false;
  if (routineHeld(kind, host, out, standIn)) return out;   // the money guard: a routine or wake-up waits, a reminder goes
  if (autoHeapLow(kind, chat, out)) return out;
  plain::ChatBinding* b = nullptr;
  if (chat.length() && !(kind != sch::Kind::Reminder && stopped(host)))
    b = chatFor(chat, roleOfChat(chat));
  // The binding of the fire on the heap, off the tg_poll stack (lane E2-FIX2B: the routine path is
  // the deepest the poll task runs).
  struct FireParts {
    sch::FireBinding fb;
    plain::ScheduleBindingDeps d;
  };
  std::unique_ptr<FireParts> parts(new (std::nothrow) FireParts());
  if (!parts) {
    out.deferred = true;   // no error text: the loops tick counts it as a memory deferral
    out.retryAfterSec = 60;
    return out;
  }
  sch::FireBinding& fb = parts->fb;
  // The routine runs on the head provider's small model; its spend and park are that provider's.
  const std::string provider(host.c_str());
  const std::string sub(store::subModel(host).c_str());
  if (b) {
    plain::ScheduleBindingDeps& d = parts->d;
    d.held = heldFor(chatId);
    d.quiet = quietNow();
    d.grants = routineGrantsNow();
    d.tzMinutes = tzNow();
    d.routineModel = sub;
    d.standIn = standIn;   // R8: the fire starts on the stand-in
    d.fired = [provider, sub](const plain::FireReport& rep) {
      s_fireResult = fireResultWord(rep.result);   // E2-Z17 (B1): the fire's log line says where the note went
      s_fireTools = rep.tools;                     // E2-Z21 (item 6): and the tools it offered
      if (!rep.ownerLine.empty()) {   // E2-SML3: a limit of the owner's stopped it: he is told, whose chat it is or not
        s_fireResult = "cut(limit)";
        (void)notice::toOwner(String(rep.ownerLine.c_str()), telegram::ownerChat);
      }
      store::recordProviderSpend(plain::turnSpendOf(rep.outcome, provider, sub), "routine");
      // E2-FIX14: the park learns what the routine's head answered; nobody was told, so the owner's next
      // message still gets the episode's notice (engine 1: a routine may carry it, never take it).
      plain::noteHeadOutcome(provider, keyOf(provider), rep.outcome, /*probe=*/false, /*told=*/false,
                             (uint32_t)millis());
    };
    fb = plain::fireBindingFor(*b, txdev::routineFilesOrNull(), d);   // G13: the flash tier with no card at boot
    bindChatTurns(fb, b, chat, kind, host, standIn);
  } else {
    bareBinding(fb, chatId);
  }
  txFiles().resetHolds();
  s_transport.reset();
  const uint32_t t0 = millis(), parts0 = b ? b->sentParts() : 0;
  s_fireChatTurnRan = false;
  s_fireResult = "-";
  s_fireTools = -1;
  routineOrigin(kind);   // G48: a routine's spawns are unattended (its own run with the owner's switch on)
  routineTurn(kind, true, chatId);   // review of wave 2: the registry's rails see a turn nobody writes
  {
    PsramFirstScope psramFirst;
    const store::TurnFigures figures;   // E2-LAT2: as a person's turn
    out = scheduledev::fire(nimbus::orch::LoopFireRequest{sid, std::string(), chatId, std::string()}, fb);
  }
  applog::writeOwed();
  routineTurn(kind, false);
  if (g_jobs) g_jobs->setSpawnOrigin(JobEngine::SpawnOrigin{});
  alogf("e2: fire %s %s chat=%s tier=%s grants=%d quiet=%d tools=%d note=%s ok=%d deferred=%d answered=%d parts=%u "
        "reqs=%u ms=%u err=%s",
        sid.c_str(), kindWord(kind), chatId.c_str(), fireTierWord(), (int)fb.grants, (int)fb.quiet, s_fireTools,
        s_fireResult,
        (int)out.ok, (int)out.deferred, (int)out.answered, (unsigned)(b ? sch::fireParts(s_fireChatTurnRan, parts0, b->sentParts()) : 0),
        (unsigned)s_transport.requests, (unsigned)(millis() - t0), out.error.c_str());
  return out;
}

// E2-SML2 (review W2): a chat that was removed or revoked is owed nothing: its notes hold the owner's data.
bool owedNothing(HeldSlot& h) {
  if (!accessEnded(String(h.chatId.c_str()))) return false;
  if (const size_t n = h.store->dropAll())
    alogf("e2: outbox %s: %u held note(s) of a chat with no access dropped", h.chatId.c_str(), (unsigned)n);
  return true;
}

// The outboxes' due work (a quiet-hours note once they end), one note a pass, every 30 s.
void drainOutboxes() {
  static uint32_t last = 0;
  if ((uint32_t)(millis() - last) < 30000) return;
  last = millis();
  const uint64_t now = (uint64_t)time(nullptr);
  if (now < 1000000000) return;   // no clock yet: a note waits for one
  const plain::QuietHours quiet = quietNow();
  const bool quietNowFlag = plain::inQuiet(quiet, now, tzNow());
  for (HeldSlot& h : s_held) {
    if (owedNothing(h)) continue;
    // Only an outbox with work due boots its chat (a held note in quiet hours never moves the resident chat).
    bool due = false;
    for (const plain::HeldNote& n : h.store->notes())
      due = due || !quietNowFlag || n.state == plain::HeldState::Sent || n.expires <= now || h.store->wasDelivered(n);
    if (!due) continue;
    const String chat(h.chatId.c_str());
    const String host = store::resolvedOrchHost();
    plain::ChatBinding* b = chatFor(chat, roleOfChat(chat));
    const size_t held = h.store->notes().size();
    const bool worked = b && plain::drainHeld(*h.store, b->ownerSink(), now, tzNow(), quiet, b->config().dayStartMin);
    alogf("e2: outbox %s: %u held, %s (%u left)", h.chatId.c_str(), (unsigned)held,
          !b ? "chat did not start" : worked ? "one note done" : "nothing went", (unsigned)h.store->notes().size());
    if (worked) return;
  }
}

// ---- lane E2-PARK1: the park's own re-check and the owner's "answering again" line ---------------
// One small request to a parked provider whose re-check is due (engine 1's askParkedHost): the head's model on
// its slot, never sent twice, its spend counted as engine 1 counts it.
plain::RecheckAnswer recheckSend(const std::string& provider) {
  plain::RecheckAnswer a;
  const String ps(provider.c_str());
  const std::string model(store::orchModel(ps).c_str());
  plain::HeadSlot slot;
  if (!plain::headSlotFor(slotSettings(), provider, model, slot).ok()) return a;
  plain::ExchangeResult ex;
  s_transport.reset();
  plain::Status st;
  {
    PsramFirstScope psramFirst;
    st = plain::recheckAsk(devicePlatform(), s_transport, plain::rungOf(slot), ex);
  }
  a.sent = ex.requests > 0;
  a.answered = st.ok() && ex.err == plain::ExchangeErr::None;
  a.refused = ex.parkHost;
  a.status = ex.httpStatus;
  a.body = ex.parkBody;
  a.billing = ex.billing;
  if (ex.step.usage.responses) {
    nimbus::orch::TurnSpend spend;
    spend.add(provider.c_str(), model.c_str(), plain::ledgerUsage(provider, model, ex.step.usage));
    store::recordProviderSpend(spend, "recheck");
  }
  alogf("e2: park re-check %s/%s: sent=%d answered=%d refused=%d HTTP %d", provider.c_str(), model.c_str(),
        (int)a.sent, (int)a.answered, (int)a.refused, a.status);
  return a;
}

// The owner's line when a provider he was told about answers again: once, outside quiet hours, on his chat.
void tellBack() {
  const uint64_t now = (uint64_t)time(nullptr);
  if (plain::backLines().empty() || now < 1000000000 || plain::inQuiet(quietNow(), now, tzNow())) return;
  std::string provider;
  if (!plain::backLines().take(provider)) return;
  std::string held;   // R5: held again since (a refusal, a pause): no "back" line
  if (plain::headHeld(provider, keyOf(provider), store::providerOverBudget(String(provider.c_str())), (uint32_t)millis(),
                      held)) {
    alogf("e2: %s is held again: no \"answering again\" line", provider.c_str());
    return;
  }
  const String host = store::resolvedOrchHost();
  const std::string model = provider == host.c_str() ? std::string(store::orchModel(host).c_str()) : std::string();
  const String owner = notice::ownerChat().length() ? notice::ownerChat() : String("web");   // E2-NTC1: the one resolver
  alogf("e2: %s answers again: the owner is told", provider.c_str());
  (void)sayInstead(owner, plain::backLine(provider, model).c_str());
}

// Between turns, every 30 s: a lifted dollar-limit pause is noted, one due re-check goes out (so no person's
// message is the re-check while a fall-back answers), and a due "answering again" line is sent.
void parkUpkeep() {
  static uint32_t last = 0;
  if (s_inTurn.load(std::memory_order_relaxed) || (last && (uint32_t)(millis() - last) < 30000)) return;
  last = millis() | 1;
  plain::noteLimitState(store::resolvedOrchHost().c_str());
  if (nimbus::orch::paidCallAllowed(nimbus::orch::SpendSeam::Fold)) {
    plain::RecheckDeps d;
    d.askable = [](const std::string& p) {
      const String ps(p.c_str());
      return store::providerHasKey(ps) && !store::providerOverBudget(ps);
    };
    d.key = keyOf;
    d.send = recheckSend;
    d.nowMs = (uint32_t)millis();
    (void)plain::recheckParked(d);
  }
  tellBack();
}

// One tier's outboxes (held-<chat>.json): loaded into s_held. False when the listing failed (`card`: say so).
bool loadOutboxesOn(nimbus::orch::tx::TxFiles& tier, bool card) {
  std::vector<std::string> names;
  if (!tier.list(sch::kStateDir, names)) {
    if (card) alog("e2: the outboxes on the card could not be listed: tried again in 30 s");
    return !card;   // the flash tier holds no folder yet: nothing to load
  }
  const std::string pre = "held-", ext = ".json";
  for (const std::string& n : names)
    if (n.size() > pre.size() + ext.size() && n.rfind(pre, 0) == 0 && n.compare(n.size() - ext.size(), ext.size(), ext) == 0)
      (void)heldOn(n.substr(pre.size(), n.size() - pre.size() - ext.size()), &tier);
  return true;
}

// The outboxes a restart left on the card: loaded once, so their notes go when quiet hours end.
// Lane E2-FIX2B (finding P12): a listing that fails is tried again every 30 s until one answers.
void loadOutboxes() {
  static bool done = false;
  static uint32_t lastTry = 0;
  static bool tried = false;
  if (done) return;
  if (tried && (uint32_t)(millis() - lastTry) < 30000) return;
  tried = true;
  lastTry = millis();
  nimbus::orch::tx::TxFiles* tier = txdev::routineFilesOrNull();
  if (!tier) return;   // a fitted card is away: tried again once it is back
  if (!loadOutboxesOn(*tier, txdev::cardUsable())) return;
  done = true;
  // Review of wave 2: notes a no-card boot held on the flash tier go too once the card is usable.
  if (txdev::cardUsable()) (void)loadOutboxesOn(txdev::flashRoutineFiles(), false);
}

// ---- sub-agents (lane E2-P-SUB) ----------------------------------------------------------
constexpr const char* kStopListPath = "/data/jobs_stopping.txt";   // the stop list, as on engine 1
std::string s_reportsFor;   // the chat whose parked reports the last pump named (tg_poll only)

// Lane E2-Z38 (review wave 5, finding 7): a sub-agent's report waits through quiet hours: the job engine holds it (no
// synthesis, no raw fallback) and its next pump after them takes it up. Lane E2-SAY1 (ruling 695 a): not one that a
// person asked for who is there now.
bool personThere(const std::string& chat) { return s_there.there(chat, (uint64_t)time(nullptr)); }
bool reportsQuiet() { return plain::inQuiet(quietNow(), (uint64_t)time(nullptr), tzNow()); }

// One report turn in `chat` (plain::deliverReports, from the job pump between turns). Busy, with
// nothing stored, when no turn can run for that chat now: the report waits in the JobEngine.
plain::Status reportTurnIn(const std::string& chatId, std::vector<JobEngine::FreshResult>& results) {
  const plain::Status busy = plain::Status::fail(nimbus::orch::tx::Err::Busy, "e2.reportTurn");
  if (reportsQuiet() && !personThere(chatId) && !g_journal.unreportedNearFull()) return busy;   // E2-Z53: the job engine's own lapse
  const String chat(chatId.c_str());
  const String host = store::resolvedOrchHost();
  if (s_inTurn.load(std::memory_order_relaxed) || chat.length() == 0 || hasKept(chat) ||
      waitsForHistory(chat, true) || heapLow(chat, ORCH_AUTO_TURN_MIN_HEAP))   // G62: below the floors the report waits
    return busy;
  // E2-FIX14: a report turn sends no request while the head is over its limit, parked or paused: the report
  // waits in the JobEngine (it never takes the park's re-check; a person's message does).
  std::string held = "stopped";
  const bool stop = stopped(host);
  const bool h = stop ||
      plain::headHeld(host.c_str(), keyOf(host.c_str()), store::providerOverBudget(host), (uint32_t)millis(), held);
  const bool standIn = !stop && unattendedStandIn(host.c_str(), h);   // R8: on the stand-in when one is open
  plain::ChatBinding* b = chatFor(chat, roleOfChat(chat));
  if (!b) return busy;
  if (h && !standIn) {
    alogf("e2: an agent report for %s waits: %s", chatId.c_str(), held.c_str());
    b->judgeReports(results);   // E2-RPT2: one told before a restart waits for nothing
    return busy;
  }
  plain::ChatMessage msg;
  msg.trigger = plain::Trigger::AgentResult;
  msg.closed = true;
  msg.standIn = standIn;
  msg.reports = &results;
  msg.ch = channelOf(chat);
  msg.tzMinutes = (int16_t)(utcOffsetAt((uint32_t)time(nullptr)));
  plain::Status st = busy;
  s_inTurn.store(true, std::memory_order_relaxed);
  s_turnChat = chat;
  s_reportTurn.store(true, std::memory_order_relaxed);   // G10: the SubagentReport class for this turn
  // The provider's own tools, never the owner's connectors there: ChatBinding::connectorRide.
  (void)turnFor(*b, chat, msg, &st);   // the shared turn: journaled, figures, history row, deferred effects
  s_reportTurn.store(false, std::memory_order_relaxed);
  s_turns.fetch_add(1, std::memory_order_relaxed);
  plain::surface::askBox().invalidate();   // round 3: no earlier turn's page served as the last one
  s_turnChat = String();
  s_inTurn.store(false, std::memory_order_relaxed);
  return plain::reportTurnEnd(st, b->lastOutcome(), b->replyWithheld());   // Busy too when the owner's limit stopped it before a reply (E2-UNA2)
}

// Lane E2-RPT2 (review W1): the results of sub-agents that go out as they are go out at once, as an answer does: the job engine marks
// them once Telegram has them. False: nothing of them left, and it keeps them (tg_reply_drain.h sendTgResultParts).
bool resultsOut(const String& chat, const String& body, uint8_t& unsure) {
  const std::vector<std::string> parts = nimbus::orch::telegramParts(body.c_str());
  return nimbus::net::sendTgResultParts(
      parts.size(), unsure, telegram::replyRoom,
      [&](size_t i, bool& left, uint8_t& n) {
        return telegram::sendResultPart(chat, parts[i], left, n);   // notice-route: recorded by the job engine's delivery
      },
      [&](size_t i) {
        String rest;
        for (; i < parts.size(); ++i) rest += parts[i].c_str();
        (void)telegram::send(chat, rest);   // notice-route: recorded by the job engine's delivery
      });
}

nimbus::orch::Principal chatPrincipal(const std::string& chatId) {
  nimbus::orch::Quota q;
  tenantQuotaOf(chatId, q);
  return nimbus::orch::principalForRole(chatId, roleOfChat(String(chatId.c_str())), q);
}

// The job engine's model and key reads (engine 1's buildJobDeps, the same store calls).
void jobModelDeps(JobEngine::Deps& d) {
  d.subPriority = [] { return std::string(store::subPriority().c_str()); };   // engine 1's order (E2-R8a)
  d.providerHasKey = [](const std::string& p) { return store::providerHasKey(String(p.c_str())); };
  d.overBudget = [](const std::string& p) { return store::providerOverBudget(String(p.c_str())); };
  d.subModel = [](const std::string& p) { return std::string(store::subModel(String(p.c_str())).c_str()); };
  d.subDefault = [](const std::string& p) {   // lane E2-CUM1
    return std::string(store::roleDefaultModel(String(p.c_str()), nimbus::orch::DefaultRole::Sub).c_str());
  };
  // A job naming a connector runs on its provider (engine 1's spawn skill routing, E2-REP5 PC-0275).
  d.connectorProvider = [](const std::string& skill) { return connectors::providerForName(skill); };
  // G44: a file task (deliver-pdf, code_interpreter) runs where its file can come back: the PDF route.
  d.fileSpawnProvider = [] { return std::string(nimbus::orch::pdfRouteProvider(connectors::pdfRoute())); };
  // G46: an approved spawn skill goes in front of the brief (engine 1's resolver).
  d.resolveSkill = [](const std::string& id) { return skills::spawnCapsule(id); };
  d.helperNamed = [](const std::string& name) {   // lane E2-SUB1: a name that cannot go along starts nothing
    SkillMeta skill;
    const bool saved = skills::find(name, skill);
    return plain::helperNamed(name, connectors::attachList(), saved ? &skill : nullptr, connectortools::facts().found);
  };
  d.modelIsValid = [](const std::string& p, const std::string& m) {
    return store::modelSelectable(String(p.c_str()), String(m.c_str()), nimbus::orch::PickRole::Any);
  };
  d.modelChoices = [](const std::string& p) {
    return nimbus::orch::effectiveModelChoices(p.c_str(), std::string(store::modelChoices(String(p.c_str())).c_str()));
  };
  d.recordSpawnUsage = [](const std::string& backend, const std::string& model, const nimbus::orch::TokenUsage& u) {
    const String be(backend.c_str());
    const String resolved = (model.empty() || model == "default") ? store::subModel(be) : String(model.c_str());
    nimbus::orch::meterSeamUsage(nimbus::orch::SpendSeam::Sub, backend.c_str(), resolved.c_str(), u);
  };
}

// Lane E2-SUB1: a photo of the chat named for a helper by its ref: this turn's as it is in memory, else the card's copy when
// a message of the conversation carries it.
constexpr char kTurnPhoto[] = "turn:";
bool chatPhoto(const std::string& chatId, plain::HelperFile& f) {
  plain::PhotoBytes px;
  if (s_turnChat == chatId.c_str() && plain::photoBytesFrom(s_photos.get(), f.name, px).ok()) {
    f.path = kTurnPhoto;
    f.size = px.len;
    return true;
  }
  const std::string key = txKeyFor(String(chatId.c_str()));
  if (!memory::haveSd()) return f.unlooked = plain::texts::tool_results::kHelperNoCard, false;
  if (key.empty()) return f.unlooked = plain::texts::tool_results::kHelperSearchCut, false;   // which conversation is not known
  if (!plain::photoInChat(txFiles(), key, f, [] { return (uint32_t)millis(); })) return false;
  for (const char* ext : {"jpg", "bin"}) {
    f.path = nimbus::orch::blobPath("/mem/blobs", f.name.substr(1), ext);
    if (cardFileSize(f.path, f.size)) return true;
  }
  return false;
}
bool readHelperFile(const plain::HelperFile& f, size_t at, uint8_t* to, size_t want) {
  if (f.path != kTurnPhoto) return readCardSlice(f.path, f.size, at, to, want);
  plain::PhotoBytes px;
  const bool whole = plain::photoBytesFrom(s_photos.get(), f.name, px).ok() && px.len == f.size && at + want <= px.len;
  if (whole) memcpy(to, px.bytes + at, want);
  return whole;
}

// The job engine's file reads and writes: a brief's files, the whole report, the stop list.
void jobFileDeps(JobEngine::Deps& d) {
  d.readDoc = [](const std::string& chatId, const std::string& project, const std::string& name) {
    return files::readDocText(project, name, nimbus::orch::principalForRole(chatId, roleOfChat(String(chatId.c_str()))));
  };
  // Lane E2-SUB1: a file named for a helper, as the person of its chat may read it (read_file's boundary); its bytes slice
  // by slice.
  d.helperFiles.find = [](const std::string& chatId, plain::HelperFile& f) {
    const size_t slash = f.name.find('/');
    if (slash == std::string::npos) return false;
    if (!memory::haveSd()) return f.unlooked = plain::texts::tool_results::kHelperNoCard, false;
    const nimbus::orch::Principal who = chatPrincipal(chatId);
    f.path = files::readablePath(f.name.substr(0, slash), f.name.substr(slash + 1), who);
    f.outside = files::readsOthersFile(who, f.name);
    return !f.path.empty() && cardFileSize(f.path, f.size);
  };
  d.helperFiles.photo = chatPhoto;
  d.helperFiles.read = readHelperFile;
  d.persistResult = [](const std::string& project, const std::string& name, const std::string& tag,
                       const std::string& text, const std::string& chatId) -> std::string {
    std::string path, err;
    if (project != plain::kAgentsProject || !plain::agentReportPath(tag, name, path).ok()) return std::string();
    const std::string file = path.substr(project.size() + 1);
    if (!files::saveText(project, file, plain::agentReportFile(text), err, chatPrincipal(chatId).ns))   // the owner's under "owner" (E2-SML3 N4)
      return "[persist FAILED: " + files::refusalForHead(err) + "]";
    return "[saved: " + path + "]";
  };
  // G44: a file the sub-agent produced (a code sandbox PDF, a chart) saved as the spawning chat's person's own (as the
  // report above); its line is the saved-file outcome, so the report turn may send it.
  d.fetchArtifact = [](const std::string& backend, const std::string& fileId, const std::string& fileName,
                       const std::string& project, const std::string& name, const std::string& tag,
                       const std::string& chatId) {
    const std::string note = agent::captureProviderFile(backend, fileId, fileName, project, name, tag, chatPrincipal(chatId).ns);
    static const char kFileSaved[] = "[file saved: ";   // the JobEngine records "[saved: p/f]" among the saved files
    return note.rfind(kFileSaved, 0) == 0 ? "[saved: " + note.substr(sizeof(kFileSaved) - 1) : note;
  };
  // G45: the brief carries the chat's last messages, in an attended spawn only (jobs.cpp).
  d.chatContext = [](const std::string& chatId) -> std::string {
    if (chatId.empty() || chatId == "system") return std::string();
    const std::vector<nimbus::orch::EpisodicMessage> rows = briefRows(chatId, plain::kBriefRowsRead);
    return plain::briefContext(rows, clearedThru(chatId));
  };
  d.loadStopping = [] { return smallFile(kStopListPath); };
  d.saveStopping = [](const std::string& text) {
    LittleFS.mkdir("/data");
    return agent::writeFileAtomic(kStopListPath, text, "jobs_stopping", false);
  };
}

JobEngine::Deps buildJobDeps() {
  JobEngine::Deps d;
  d.ownerChat = [](const std::string& chat) { return limitChatOf(chat).owner; };   // E2-FIX610: whose key and limits
  d.accessEnded = [](const std::string& chat) { return accessEnded(String(chat.c_str())); };   // E2-SML2 (review W2)
  d.principalFor = chatPrincipal;
  d.platform.nowMs = [] { return (uint32_t)millis(); };
  d.platform.freeHeap = [] { return (uint32_t)ESP.getFreeHeap(); };
  d.fabric = g_fabric;
  d.journal = &g_journal;
  // The job engine's own lines (a failure with nothing else running, a stop) to the person, and into
  // the chat's history tagged as job deliveries (never read back by a model), as engine 1's
  // capturingDelivery does; one lambda, no std::function of the same signature inside it (the tg_poll
  // stack gate resolves such a call to every handler of that signature, itself included).
  d.deliver = [](const std::string& chatId, const std::string& text) {
    const String body(text.c_str()), chat(chatId.c_str());
    bool queued = false;
    // Lane E2-UNA2: a sub-agent's words pass the screen of a reply (review U11); the device's own lines are exempt.
    const bool outside = !g_jobs || g_jobs->deliversOutside();
    if (g_jobs && g_jobs->deliversResults() && telegram::enabled() && !localChat(chat)) {   // E2-SML5: no token, no waiting for it
      uint8_t unsure = g_jobs->resultsUnsure();
      try {   // X7: with no memory for the text or its parts they wait
        String out;
        if (!screenReply(chat, body, /*system=*/!outside, out)) return;
        queued = out.length() && resultsOut(chat, out, unsure);   // a String that found no memory is empty
      } catch (const std::bad_alloc&) {
        alogf("e2: no memory to send a sub-agent's results to %s: they wait", chat.c_str());
      }
      if (!queued) return g_jobs->notTaken(unsure);
    // notice-route: device line: recorded below (recordNotice), once the reply queue took it
    } else if (!deliver(chat, body, /*system=*/!outside, &queued)) return;   // screened out: never captured
    // E2-NTC1: in the person's conversation, fenced when a sub-agent's words are in it (lane E2-UNA2: the device's own lines
    // are not, so the next order of the person's runs); tg_poll (the job pump runs in orchTick, the poll task's tick).
    // E2-SML2: that notice's row is the history's one copy (the page draws every message row, so a second one showed the
    // line twice); a line the queue refused keeps the job's row.
    if (queued) recordNotice(chat, body, "", outside);
    else memory::captureMessage(chatId.c_str(), "tool", nimbus::orch::MsgKind::Message, body, "", agent::kJobDeliveryTag);
  };
  // G40: engine 1's ring, panel and sound wiring (orchestrator_e1.cpp buildJobDeps): each job's state as an
  // attention event in its provider's colour (sound_fx plays done, error and needs-you from it), the spawn cue.
  d.event = [](const nimbus::attn::Event& e) {
    if (g_sinks.event) g_sinks.event(e);
  };
  d.fire = [](const char* cue) {
    if (strcmp(cue, "spawn") == 0) ::sfx::fire(nimbus::sfx::Ev::AgentSpawn);
  };
  d.backendHue = [](const char* b) { return backendHue(b); };
  jobModelDeps(d);
  jobFileDeps(d);
  d.nowString = [] { return std::string(nimbus::hw::localTimeStr().c_str()); };
  d.nowEpoch = [] {
    const time_t t = time(nullptr);
    return t > 1600000000 ? (uint32_t)t : 0u;
  };
  d.turnInFlight = [] { return s_inTurn.load(std::memory_order_relaxed); };
  d.holdReports = reportsQuiet;
  d.personThere = personThere;
  d.ownerWaiting = g_sinks.ownerWaiting;
  d.slotTaken = arbiter::taken;   // E2-SML5: a look at a helper does not wait for hold to talk's upload
  // The pump only names the chat whose reports are parked; pumpJobs runs them after the pump returns
  // (a direct call: the report turn's frames never sit under the pump's, nor under a std::function a
  // turn also calls, which the tg_poll stack gate would read as a turn inside a turn).
  d.synthesize = [](const std::string& chatId) { s_reportsFor = chatId; };
  d.reportTurns = true;   // E2-P-SUB2: a failure is a report turn; a report a restart left waiting comes after it
  d.reportProject = plain::kAgentsProject;   // G48: a report wave's spawn keeps the agents project
  return d;
}

// The journal from flash, the job engine over it and the agent tools on the shared registry.
void beginAgents() {
  static FlashJournalStore& journalStore = ::nimbus::psramObject<FlashJournalStore>();
  journalStore.begin();
  g_journal.begin(&journalStore);
  static JobEngine& engine = ::nimbus::psramObject<JobEngine>(
      buildJobDeps(), JobEngine::Tuning{AGENT_MAX_ACTIVE_INFLIGHT, ORCH_DISPATCH_MIN_HEAP, AGENT_POLL_INTERVAL_MS,
                                          AGENT_LOOK_GAP_MS});
  g_jobs = &engine;
  g_jobs->setAttnHoldMs(g_attnHoldMs);   // E2-Z76: the owner's attention-hold setting, latched before this boot step
  plain::AgentsDeps a;
  a.jobs = g_jobs;
  // E2-Z28: a routine fire is no turn; its spawns belong to its own chat (the board's grants-on routine).
  a.chat = [] { return plain::agentChat(turnInFlight(), std::string(s_turnChat.c_str()), s_fireTurn.load(std::memory_order_relaxed), s_fireChat); };
  a.dispatchNow = [] { (void)g_jobs->dispatchQueued(); };   // one request on this task, between the turn's rounds
  a.reportWait = [](bool alone) { return plain::reportWaitText(quietNow(), (uint64_t)time(nullptr), tzNow(), alone); };
  const plain::Status st = plain::registerAgentTools(memory::registry(), a);
  alogf("e2: agents %s (%d open job%s)", nimbus::orch::tx::errSlug(st.err), g_journal.count(), g_journal.count() == 1 ? "" : "s");
}

// Lane E2-P-SUB: the jobs (dispatch, poll, the stop list) and a finished one's report turn; the active
// count keeps the Telegram loop pumping. noinline: its frame stays off pollJobs' (the tg_poll stack gate).
__attribute__((noinline)) int pumpJobs() {
  if (!g_jobs) return 0;
  const int n = g_jobs->pumpToReport() + g_jobs->stoppingCount();
  if (s_reportsFor.empty() || s_inTurn.load(std::memory_order_relaxed)) return n;   // never inside a turn
  const std::string chatId = std::move(s_reportsFor);
  s_reportsFor.clear();
  refreshSessionSnapshot();   // E2-LAT2: the page lists the agent as done while its report's turn runs
  int ran = 0;
  const plain::Status st = plain::deliverReports(*g_jobs, chatId, reportTurnIn, ran);
  if (ran || !st.ok()) alogf("e2: agent reports for %s: %d ran, %s", chatId.c_str(), ran, nimbus::orch::tx::errSlug(st.err));
  return n;
}

}  // namespace

// ---- lifecycle --------------------------------------------------------------

void begin(HeavyFabric* fabric, const Sinks& sinks) {
  g_fabric = fabric;
  g_sinks = sinks;
  s_lastRunMark = plain::takeAtBoot(s_heldMark);   // E2-Z58: the last run's mark, before this boot can mark
  nimbus::sys::setBeforeRestart(storeHeldBeforeRestart);   // E2-Z58 item 3: a planned restart stores first
  if (!g_sessMux) g_sessMux = xSemaphoreCreateMutex();   // guards the session snapshot
  if (g_fabric) beginAgents();                            // lane E2-P-SUB
  refreshSessionSnapshot();                               // from the restored journal
  // L24 (turn_memory.h): a turn keeps its small blocks in PSRAM, as on engine 1.
  setPsramFirstSwitch([](bool on) { nimbus::heapwatch::psramFirst(on); });
  // The harness library's log seam (compaction, the wire, the summarizer) into the device log, as engine 1
  // installs it: without a sink every such line is dropped (lane E2-BENCH: a failed /compact left no cause).
  hlog::setSink([](const char* line) { alog(line); });
  nimbus::crash::ownerTurnsResumed();   // E2-FIX12: a person's cut turn is this engine's to answer
  // E2-Z76: the stored roles, as engine 1's boot loads them. Without this every restart left the table empty: a
  // guest or a revoked chat still on the allowlist read as a user, and the next role change saved over the rest.
  loadTenants();
  // E2-Z76 (the boot audit): two more steps only engine 1's boot took. An enabled Code Interpreter card of a release
  // before v4.6.0 becomes the Code sandbox switch (a no-op once done); one Cumulo price fetch is asked for 150 s
  // after boot when no router prices are stored (the passive list refresh covers an upgrade only after 10 minutes).
  connectors::migrateCodeInterpreterCards();
  provider_verify::queueRouterPriceRefill(150000);
  s_begun = true;
  // E2-Z34: the conversation numbers as early as the card allows, before the poll task starts (its first pass
  // waits for the first long poll, 20 to 38 s on the board). A carry at the first pass drops this copy and the
  // pass reads it again (carryFlashOnce). Not the fix for a card that stops before this: the stand-in is.
  primeGenerations();
  alog("orchestrator: engine 2 ready (Claude heads)");
}

// ---- turn entry points ------------------------------------------------------

// G86 (E2-Z8): engine 1's rule (orchestrator_e1.cpp handleMessage): only the owner's own words may confirm
// a head switch; web, serial and voice are his channels, a Telegram chat when it is the admin's.
std::mutex s_turnOwnerMx;
nimbus::orch::OwnerMessage s_turnOwner;
uint32_t s_ownerMsgs = 0;
void noteTurnOwner(const String& text, const String& chatId) {
  std::lock_guard<std::mutex> lk(s_turnOwnerMx);
  s_turnOwner = nimbus::orch::OwnerMessage();
  if (text.length() && nimbus::orch::ownerChannel(std::string(chatId.c_str()), roleOfChat(chatId) == nimbus::orch::Role::Admin)) {
    s_turnOwner.text = text.c_str();
    s_turnOwner.number = ++s_ownerMsgs;
  }
}

nimbus::orch::OwnerMessage turnOwnerMessage() {
  std::lock_guard<std::mutex> lk(s_turnOwnerMx);
  return s_turnOwner;
}

void handleMessage(const String& text, const String& fromName, const String& chatId) {
  carryFlashOnce();   // E2-Z15 item 12: a message before the first pump pass
  primeGenerations();   // E2-Z27: the boot's conversation numbers, before the card can stall
  tellHeldLost();       // E2-Z40: the previous run's lost exchange is told before this message's answer
  if (txdev::cardUsable()) flushHeldItems(/*now=*/true);   // E2-Z40: held turns attached before any refusal is decided
  askCue().onMessage();   // G42: a message answers any pending needs-you ask (engine 1's handleMessage)
  // E2-Z28: engine 1's noteWrote: the owner's message restarts any wake-up chain's hop count.
  if (nimbus::orch::actionCaller(chatPrincipal(chatId.c_str()), false).owner()) s_ownerWroteAt = (uint64_t)time(nullptr);
  s_there.wrote(std::string(chatId.c_str()), (uint64_t)time(nullptr));   // E2-SAY1
  // Hold-to-talk (CUM-456): a voice message counts as finished once its reply went out.
  const bool voice = chatId == "voice";
  if (voice) {
    s_voiceOk.store(false, std::memory_order_relaxed);
    s_inVoiceMessage = true;
  }
  // The photos the intake kept for this message (R1): held for the turn, freed after it.
  s_photos = nimbus::orch::takeTurnImages(chatId.c_str(), text.c_str());
  if (s_begun && e2cmd::handle(text, chatId, engineOps())) {
    if (voice) s_voiceOk.store(true, std::memory_order_relaxed);
  } else if (s_begun) {
    s_inTurn.store(true, std::memory_order_relaxed);
    s_turnChat = chatId;
    noteTurnOwner(text, chatId);   // G86
    const bool sent = runOne(text, fromName, chatId);
    noteTurnOwner(String(), String());
    if (voice) s_voiceOk.store(sent, std::memory_order_relaxed);
    s_turns.fetch_add(1, std::memory_order_relaxed);
    plain::surface::askBox().invalidate();   // round 3: no earlier turn's page served as the last one
    s_turnChat = String();
    s_inTurn.store(false, std::memory_order_relaxed);
  }
  s_photos.reset();
  if (voice) {
    s_inVoiceMessage = false;
    s_voiceHandled.fetch_add(1, std::memory_order_release);
  }
}

// The loops fire hook (main.cpp): lane E2-SCHED's fire of a schedule entry. The record itself is
// read again by id (its text, kind and state), so the request's prompt and framing flags are unused.
nimbus::orch::FireOutcome injectScheduledTurn(const String& chatId, const String&, const String&, const String& id,
                                              bool, bool, bool, bool) {
  return fireEntry(chatId, id);
}

// Lane E2-P-SURF: the web pages' asks (/api/lastturn, /api/trace, /api/fold/status). The engine's arena is
// this task's, so a page stages its ask and this answers it between turns (plain/surface.h).
void serveWebAsks() {
  plain::surface::AskReq q;
  if (!plain::surface::askBox().pending(q)) return;
  std::string body;
  {
    const PsramFirstScope psramFirst;   // a rendered request is large: it goes to PSRAM
    plain::PlainEngine* e = s_chat ? s_chat->engine() : nullptr;
    const std::string chat = s_chat ? s_chat->config().chatId : std::string();
    body = plain::surface::answerAsk(
        q, e, chat, (uint64_t)time(nullptr),
        [](size_t n) -> void* { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); },
        [](void* p) { heap_caps_free(p); });
  }
  plain::surface::askBox().answer(q.id, std::move(body));
  dropCarried();   // the photos a rebuilt request read from the card (E2-FIX612)
}

uint32_t msToNextAgentLook() { return g_jobs ? g_jobs->msToNextLook() : UINT32_MAX; }

// Whatever a page staged for this pass: each of the drains above and below takes its own, run or refused.
bool pageWorkWaiting() {
  return s_begun && (plain::surface::askBox().waiting() || plain::surface::foldSlot().waiting() ||
                     s_convClearReq.load(std::memory_order_relaxed));
}

// G92: a staged Summarize now runs here, on the turn task that owns the arena: the chat's compaction
// (compactChat, /compact's), for the resident chat when the page named none.
void drainManualFold() {
  std::string chat;
  if (!plain::surface::foldSlot().take(chat)) return;
  // Only the web chat or the owner's (the route checked it; review of wave 2): never the resident one instead.
  const bool known = !chat.empty() && (chat == "web" || chat == telegram::ownerChat().c_str());
  alogf("e2: Summarize now for %s: %s", chat.c_str(), known ? "runs" : "not a known chat");
  if (known) (void)compactChatWith(String(chat.c_str()), false);   // the page shows its own state
}

// The rules file into the notes; what the owner hears about it goes to his chat (E2-SAY1: also for a rule saved on the page).
// It waits here until it could be sent: it can hold the last copy of his words.
std::string s_rulesLine;   // tg_poll only
void importRulesNow() {
  migratedev::importRulesOnce(&s_rulesLine);
  if (!s_rulesLine.empty() && notice::toOwner(String(s_rulesLine.c_str()), nullptr)) s_rulesLine.clear();
}

// ---- what waits for the owner (lane E2-ASK2, asks_device.h) -----------------------------------
bool heldForQuiet(const std::string& chat) {
  return reportsQuiet() && !personThere(std::string(notice::ownerChat().c_str())) && (chat.empty() || !personThere(chat));
}

// The assistant's routines that wait for the owner now.
static std::vector<std::string> routinesWaiting() {
  std::vector<std::string> out;
  loops::withTable([&out](std::vector<nimbus::orch::LoopRecord>& all) {
    for (const nimbus::orch::LoopRecord& l : all)
      if (l.createdBy == nimbus::orch::CreatedBy::Agent && !l.approved) out.push_back(l.id);
  });
  return out;
}

__attribute__((noinline)) plain::KeptRun runKept(const std::string& chat, const std::string& tool, const std::string& argsJson) {
  const PsramFirstScope psram;
  JsonDocument args;
  (void)deserializeJson(args, argsJson, DeserializationOption::NestingLimit(64));
  const std::vector<std::string> before = routinesWaiting();
  tools::connectorsdev::lastCall() = {};
  s_inTurn.store(true, std::memory_order_relaxed);
  s_turnChat = chat.c_str();
  nimbus::orch::ToolResult r;
  {
    const plain::DispatchTaint taint(true);   // its words were written after outside content: a text to another person says so there
    r = memory::registry().dispatch(tool, args.as<JsonObjectConst>(), chatPrincipal(chat));
  }
  s_turnChat = String();
  s_inTurn.store(false, std::memory_order_relaxed);
  plain::KeptRun out;
  out.ok = r.success;
  out.text = r.success ? r.output : r.error;
  const tools::connectorsdev::LastCall last = tools::connectorsdev::lastCall();
  const bool app = !nimbus::orch::mcp::serverOf(tool).empty();
  out.sent = app ? last.sent : r.success || r.unsure;
  out.answered = app ? last.answered : !r.unsure;
  if (r.success && tool == "schedule")   // his tap was the yes to the routine itself: no second question
    for (const std::string& id : routinesWaiting())
      if (std::find(before.begin(), before.end(), id) == before.end() || id == (args["id"] | "")) loops::approveLoop(String(id.c_str()));
  return out;
}

int pollJobs() {
  if (!s_begun) return 0;
  carryFlashOnce();       // E2-Z15 item 12: before any chat boots on a card that answers again
  primeGenerations();     // E2-Z27: the boot's conversation numbers, while the card answers
  serveWebAsks();         // E2-P-SURF: the web pages' asks, between turns
  drainManualFold();      // G92: the page's Summarize now
  drainStagedCompact();   // E2-Z17 G100: a /compact the command staged
  importRulesNow();       // the earlier engine's standing rules as pinned notes, again after a change
  tools::skillsplain::pump();       // E2-P-SKILL: the Rules page's answers to held notes
  bootLostChat();         // once: a person's message a restart cut is resumed (E2-FIX12)
  bootOwnerChat();        // once: the owner chat's transcript and seen index before its next message
  tellHeldLost();         // E2-BFIX1: once, a turn the last run held in RAM and never stored
  flushHeldItems();       // E2-BFIX1: and what this run holds, to the card once it takes a line
  loadWaitingLists();     // E2-FIX13: the messages a restart left kept for the read-in
  answerKeptMessages();   // and those kept, answered in order once their chat's read-in ended
  drainTerminates();      // the journal's staged terminates (web stops), on the journal's writer task
  drainUpdateNotice();    // the fixed post-update notice - tg_poll only
  notice::drainStaged();  // E2-NTC1: notices raised on other tasks, sent and recorded here
  asksdev::pump();        // E2-ASK2: what waits for the owner: one card a pass
  tools::connectorsdev::idle();   // E2-ASK2: the tool lists, before the first message needs them
  drainConvClear();       // the web page's "Clear conversation" (E2-FIX14)
  // Lane E2-SCHED: the loops tick (at most one due entry; 20 s-gated, heap and Wi-Fi guarded inside)
  // and the outboxes of routine notes. tg_poll, between turns.
  loadOutboxes();
  loops::checkDue((uint64_t)time(nullptr), s_inTurn.load(std::memory_order_relaxed), ESP.getFreeHeap());
  drainOutboxes();
  dropRemovedCopies();    // E2-FIX610: a chat that lost its access keeps no photo copy at the provider
  parkUpkeep();           // E2-PARK1: the park's own re-check and the "answering again" line
  cachetips::tick(s_inTurn.load(std::memory_order_relaxed));   // E2-DRM1: the hourly write and the daily check
  if (!s_inTurn.load(std::memory_order_relaxed)) files::tickFetch();   // E2-P-OUT2: fetch_url, as engine 1 pumps it
  // E2-OWN1 (B2c): each download that ended waits, as one fact line, for the next turn of the chat that asked.
  // A request no turn of a chat asked for (LAN MCP, review fetch-4/5) gets no note: nobody would take it.
  for (const nimbus::orch::FetchReq& r : files::fetchTakeOutcomes())
    if (!r.chat.empty()) s_chatNotes.add(r.chat, plain::fetchNote(r));
  const int n = pumpJobs();
  refreshSessionSnapshot();
  return n;
}

void setOtaInstallHook(String (*fn)()) { s_otaInstallHook = fn; }
// The owner's copy pass (E2-COPYA): the install page's address is the owner's to give (open question), so the line
// names none yet.
String otaInstallReply() {
  return s_otaInstallHook ? s_otaInstallHook()
                          : String("This device can't update over Wi-Fi. Connect it to a computer with a USB cable to "
                                   "update it.");
}

void stageUpdateNotice(const String& text) {
  portENTER_CRITICAL(&s_noticeMux);
  strncpy(s_noticeText, text.c_str(), kNoticeBytes - 1);
  s_noticeText[kNoticeBytes - 1] = 0;
  s_noticePending = true;
  portEXIT_CRITICAL(&s_noticeMux);
}

// ---- status for the web and the tools ---------------------------------------

bool turnInFlight() { return s_inTurn.load(std::memory_order_relaxed); }
bool answeringKept() { return s_answeringKept; }
uint32_t turnCount() { return s_turns.load(std::memory_order_relaxed); }
// G87: engine 1's answer (orchestrator_e1.cpp providerPause): the park on that seam (a due re-check is open) and
// the provider's monthly limit, so the web's PDF route skips a parked or over-limit sandbox provider.
nimbus::orch::HeadPause providerPause(const std::string& p, nimbus::orch::PaidSeam seam) {
  nimbus::orch::HeadPause hp = nimbus::orch::parkPause(p, seam, millis(), /*dueIsOpen=*/true);
  hp.overBudget = store::providerOverBudget(String(p.c_str()));
  return hp;
}
bool toolRidesLoop(const std::string&) { return false; }

// ---- last-turn data ---------------------------------------------------------

nimbus::orch::TokenUsage lastTurnUsage() {
  std::lock_guard<std::mutex> lk(s_usageMx);
  return s_lastUsage;
}
nimbus::orch::TokenUsage sessionUsage() {
  std::lock_guard<std::mutex> lk(s_usageMx);
  return s_sessUsage;
}
String lastFailJson() {
  std::lock_guard<std::mutex> lk(s_lastFailMx);
  if (!s_lastFailMs) return String("null");
  JsonDocument d;
  d["turn"] = s_lastFailTurn;
  d["src"] = s_lastFailSrc;
  d["agoS"] = (uint32_t)((millis() - s_lastFailMs) / 1000u);
  d["cause"] = s_lastFailCause;
  String out;
  serializeJson(d, out);
  return out;
}
char* lastTurnDebugPs(size_t& outLen) {
  outLen = 0;
  return nullptr;
}
String lastInstructions() { return String(); }

// ---- the turn in flight -----------------------------------------------------

bool inScheduledTurn() {
  return s_reportTurn.load(std::memory_order_relaxed) || s_fireTurn.load(std::memory_order_relaxed);
}
bool turnReadOutsideContent() { return false; }
bool telegramForTurn() { return false; }
// G90: engine 1's rule (engine.cpp turnFileSend_): a file send can land in a chat on a turn whose answer
// Telegram delivers (a Telegram chat's turn also needs an allowlisted chat); outside a turn, an allowlisted
// chat exists. image_generate's result then names send instead of the Files list.
bool fileSendForTurn() {
  if (!turnInFlight()) return telegramDeliverable(std::string());
  return telegramDeliverable(std::string(s_turnChat.c_str())) &&
         (localChat(s_turnChat) || telegramDeliverable(std::string()));
}
nimbus::orch::UnattendedFacts unattendedFacts() {
  if (s_reportTurn.load(std::memory_order_relaxed)) return plain::reportTurnFacts();
  return s_fireTurn.load(std::memory_order_relaxed) ? s_fireFacts : nimbus::orch::UnattendedFacts{};
}
String currentChat() { return s_turnChat; }
void noteTurnSpoke() {}

// ---- fold status ------------------------------------------------------------

// G92: the page's Summarize now, staged for the turn task (drainManualFold); "" = the resident chat.
bool stageManualFold(const char* chat) { return plain::surface::foldSlot().stage(chat ? chat : ""); }

bool foldStatusJsonFor(const std::string&, std::string&) { return false; }
String foldStatusText(const char*) {   // G64: the last manual compaction's real result (tokens), never a fixed line
  std::lock_guard<std::mutex> lk(s_compactMx);
  return String("fold: engine 2 last compaction ") + s_compactLast.c_str();
}
#ifdef NIMBUS_TEST
void stageFoldDailyReset() {}
#endif

// ---- clear conversation and the staged maintenance ----------------------------

String memorySnapshot() { return String(); }
void requestMemoryClear() {}   // engine 2 keeps no assistant memory (the web route says so: E2-FIX14)
void requestConvReset() {}     // engine 2 keeps no provider-side conversation to reset
// Lane E2-FIX14: the web page's "Clear conversation" is the web chat's /clear on engine 2, staged here
// (the web task) and run by tg_poll's next pollJobs (drainConvClear).
void requestConvClear() { s_convClearReq.store(true, std::memory_order_relaxed); }
void noteConfigChanged() {}

// ---- what the common half asks of the engine ----------------------------------

// G40: engine 2 runs sub-agents (lane E2-P-SUB): the common half keeps the head arc lit while they run.
bool engineRunning() { return s_begun; }
// G107: a turn whose head arc is lit past the attended hard wall plus 2 min is taken as stuck: its arc is
// cleared once (the common half counts ring.backstopFires). A turn that ends later clears it again, harmlessly.
bool engineReapStuckTurn(uint32_t nowMs) {
  uint32_t since = s_turnArcSinceMs.load(std::memory_order_relaxed);
  if (!plain::turnArcStuck(since, nowMs) || !s_turnArcSinceMs.compare_exchange_strong(since, 0u)) return false;
  engineSetHeadArc(false);
  return true;
}
// The head's ring arc (E2-P-TOOLS): engine 1's event on the attention Router (blue comet, then off).
void engineSetHeadArc(bool on) {
  if (g_sinks.event) g_sinks.event(headArcEvent(on));
}
String withTurnTag(const char* base) { return String(base); }
void engineNoteToolReplied(const std::string&) {}

// ---- engine-neutral helpers ---------------------------------------------------

// The local zone's offset from UTC in minutes at unixSec (DST-aware): the computation of
// lib/harness conversation.cpp's utcOffsetAtUnix, which an engine-2 image does not compile.
int32_t utcOffsetAt(uint32_t unixSec) {
  const time_t t = (time_t)unixSec;
  if (t < 1000000000) return 0;   // clock not set
  std::tm local = {}, utc = {};
  localtime_r(&t, &local);
  gmtime_r(&t, &utc);
  int days = local.tm_yday - utc.tm_yday;
  if (days > 1) days = -1;        // local is still Dec 31, UTC already Jan 1
  else if (days < -1) days = 1;   // and the reverse
  return days * 1440 + (local.tm_hour - utc.tm_hour) * 60 + (local.tm_min - utc.tm_min);
}

void noteAccessChanged() { s_accessChanged.store(true, std::memory_order_relaxed); }
bool tellChat(const String& chatId, const String& text) { return sayInstead(chatId, text.c_str()); }

}  // namespace orchestrator
}  // namespace agent
