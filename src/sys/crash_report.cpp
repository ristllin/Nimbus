#include "crash_report.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <esp_app_desc.h>    // esp_app_get_elf_sha256 - fw-match
#include <esp_attr.h>        // RTC_NOINIT_ATTR - the breadcrumb
#include <esp_heap_caps.h>
#include <esp_partition.h>   // the coredump partition: blank check + stored CRC
#include <esp_rom_sys.h>     // esp_rom_get_reset_reason - the raw hardware code
#include <esp_sleep.h>
#include <esp_system.h>
#include <time.h>

#include <cstring>
#include <new>
#if __has_include(<esp_core_dump.h>)
#include <esp_core_dump.h>
#endif

#include "agent_log.h"
#include "config_nvs.h"   // deviceName() for the owner notice
#include "errlog_fs.h"
#include "nimbus/crash_summary.h"
#include "nimbus/harness/hooks.h"   // TurnSource - mirrored by value in turn_journal.h
#include "nimbus/logring.h"
#include "nimbus/orch/restart_notice.h"
#include "nimbus/sys/poll_guard.h"   // isPollStallReason: the guard's own restart
#include "poll_watch.h"             // the guard's streak at this boot
#include "nimbus/orch/turn_journal.h"
#include "nimbus/sys/boot_record.h"
#include "nimbus/sys/image_boot.h"
#include "nimbus/sys/panic_arm.h"
#include "nimbus/sys/reset_reason.h"
#include "ota_update.h"   // lastResult() - the boot line's ota= field
#include "version.h"
#include "../agent/memory_subsystem.h"
#include "../agent/orchestrator.h"   // firstAllowedChat - the owner notice's recipient
#include "../agent/device_notice.h"  // E2-NTC1: the one route
#include "../agent/telegram.h"       // send - the reply queue

using nimbus::sys::ResetReason;

// One table for every reset reason (lib/core reset_reason.h): a new or renumbered IDF
// value fails the build here instead of silently printing "unknown".
static_assert(ESP_RST_UNKNOWN == (int)ResetReason::Unknown, "reset mirror");
static_assert(ESP_RST_POWERON == (int)ResetReason::PowerOn, "reset mirror");
static_assert(ESP_RST_EXT == (int)ResetReason::Ext, "reset mirror");
static_assert(ESP_RST_SW == (int)ResetReason::Sw, "reset mirror");
static_assert(ESP_RST_PANIC == (int)ResetReason::Panic, "reset mirror");
static_assert(ESP_RST_INT_WDT == (int)ResetReason::IntWdt, "reset mirror");
static_assert(ESP_RST_TASK_WDT == (int)ResetReason::TaskWdt, "reset mirror");
static_assert(ESP_RST_WDT == (int)ResetReason::Wdt, "reset mirror");
static_assert(ESP_RST_DEEPSLEEP == (int)ResetReason::DeepSleep, "reset mirror");
static_assert(ESP_RST_BROWNOUT == (int)ResetReason::Brownout, "reset mirror");
static_assert(ESP_RST_SDIO == (int)ResetReason::Sdio, "reset mirror");
static_assert(ESP_RST_USB == (int)ResetReason::Usb, "reset mirror");
static_assert(ESP_RST_JTAG == (int)ResetReason::Jtag, "reset mirror");
static_assert(ESP_RST_EFUSE == (int)ResetReason::Efuse, "reset mirror");
static_assert(ESP_RST_PWR_GLITCH == (int)ResetReason::PwrGlitch, "reset mirror");
static_assert(ESP_RST_CPU_LOCKUP == (int)ResetReason::CpuLockup, "reset mirror");
static_assert(ESP_RST_CPU_LOCKUP == nimbus::sys::kLastResetReason,
              "ESP_RST_CPU_LOCKUP must stay the last reset reason; extend reset_reason.h");

static_assert((int)agent::TurnSource::Owner == nimbus::orch::kTurnSourceOwner, "turn source mirror");
static_assert((int)agent::TurnSource::Synthesis == nimbus::orch::kTurnSourceSynthesis, "turn source mirror");
static_assert((int)agent::TurnSource::Loop == nimbus::orch::kTurnSourceLoop, "turn source mirror");
static_assert((int)agent::TurnSource::Serial == nimbus::orch::kTurnSourceSerial, "turn source mirror");

namespace nimbus::crash {

namespace {

constexpr char kSeenName[] = "crash.seen";
constexpr char kJournalDir[] = "/crash";
constexpr char kJournalPath[] = "/crash/turn.json";

int      g_reason = 0;
uint32_t g_raw = 0;
uint64_t g_epoch = 0;
bool     g_reported = false;
// Allocated only when a dump exists (PSRAM: it is far over the 128 B spill threshold),
// so a device that never crashed carries no static cost for it.
Report*  g_report = nullptr;
// Has this image booted before (nimbus/sys/image_boot.h)? Read once storage attaches.
nimbus::sys::ImageBoot g_image = nimbus::sys::ImageBoot::Unknown;

// RTC breadcrumb (F4): survives software, panic, watchdog and USB resets and deep
// sleep; power-on garbage fails its magic/CRC. Updated from the boot task, the loop
// and the turn task, so every update runs under a spinlock (byte copies only).
RTC_NOINIT_ATTR nimbus::sys::Breadcrumb s_crumb;
portMUX_TYPE g_crumbMux = portMUX_INITIALIZER_UNLOCKED;
std::string g_prev = "none";   // where the previous run stopped
nimbus::sys::Breadcrumb g_prevCrumb{};   // the previous run's record, as found at boot
uint32_t g_crumbTickMs = 0;

// Crash UX journal: the in-flight turn, mirrored in RAM so a round update rewrites
// the file only when the round actually moves. tg_poll only (the turn task).
nimbus::orch::TurnJournal g_journal;
bool        g_journalActive = false;
bool        g_journalOnDisk = false;   // the turn-start write landed (removeJournal)
bool        g_turnAnswered = false;    // turnAnswered came: only the turn's end is still due
std::string g_textHead;
// The journal a crash left behind, read once at boot (collectTurnJournal).
nimbus::orch::TurnJournal g_lostTurn;
bool        g_lostTurnFound = false;

// The owner's restart notice: sent at boot, or held for the owner's next turn
// (nimbus/orch/restart_notice.h). Boot (loop task) and turn start (tg_poll) both touch
// it, so each call runs under a spinlock; the calls only move strings, never allocate.
nimbus::orch::RestartNoticeQueue g_notices;
portMUX_TYPE g_noticeMux = portMUX_INITIALIZER_UNLOCKED;
// Engine 2 (lane E2-FIX12): the engine answers a person's cut turn itself (plain/resume.h), so
// the crash notice planned for it is kept here and sent only if the engine could not take the
// turn (releaseOwnerNotice). Loop task at boot, tg_poll after: moved under g_noticeMux.
// The seam may settle the turn (release or drop) before queueCrashNotice ran (tg_poll starts in
// the orchestrator boot): the outcome is recorded either way and applied by whichever comes second.
enum class OwnerTurn : uint8_t { Open = 0, Released = 1, Dropped = 2 };
bool        g_ownerTurnsResumed = false;
OwnerTurn   g_ownerTurn = OwnerTurn::Open;
std::string g_keptOwnerNotice;

void sendRestartNotice(std::string text, const char* when) {
  if (text.empty()) return;
  // E2-NTC1: the one route (staged at boot, sent and recorded on tg_poll); engine 1: firstAllowedChat, at once.
  const bool queued = agent::notice::toOwner(String(text.c_str()), agent::orchestrator::firstAllowedChat, /*block=*/false);
  agent::alogcf(errlog::cat::kBoot, "crash: owner notice %s (%s)", queued ? "queued" : "not queued", when);
}

const char* wakeCause() {
  switch (esp_sleep_get_wakeup_cause()) {
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "none";
    case ESP_SLEEP_WAKEUP_TIMER:     return "timer";
    case ESP_SLEEP_WAKEUP_EXT0:      return "ext0";
    case ESP_SLEEP_WAKEUP_EXT1:      return "ext1";
    case ESP_SLEEP_WAKEUP_GPIO:      return "gpio";
    case ESP_SLEEP_WAKEUP_TOUCHPAD:  return "touch";
    case ESP_SLEEP_WAKEUP_ULP:       return "ulp";
    default:                         return "other";
  }
}

std::string redacted(const std::string& s) {
  return core::LogRing::redact(s, agent::logring::g_secrets);
}

#if __has_include(<esp_core_dump.h>) && CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && \
    CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
// The partition's first word is the image size; 0xFFFFFFFF is a blank (or erased)
// partition - a fresh device, or a factory reset.
bool partitionBlank(const esp_partition_t* part) {
  uint32_t word = 0;
  if (esp_partition_read(part, 0, &word, sizeof word) != ESP_OK) return false;
  return word == 0xFFFFFFFFu;
}

// Read the dump into `r`: state, fingerprint, size, summary and panic reason. Never
// erases it, never copies the register file or any stack byte.
void readDump(Report& r) {
  const esp_partition_t* part =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
  if (!part) return;   // no coredump partition on this table: nothing to report
  r.partBytes = (uint32_t)part->size;
  if (partitionBlank(part)) return;   // ImageState::None
  size_t addr = 0, size = 0;
  if (esp_core_dump_image_get(&addr, &size) != ESP_OK) {
    r.state = ImageState::BadSize;
    return;
  }
  r.size = (uint32_t)size;
  if (size >= 4) esp_partition_read(part, size - 4, &r.fp, sizeof r.fp);   // stored CRC32
  const esp_err_t chk = esp_core_dump_image_check();
  if (chk == ESP_ERR_INVALID_CRC) { r.state = ImageState::BadCrc; return; }
  if (chk != ESP_OK) { r.state = ImageState::ReadError; return; }
  r.state = ImageState::Valid;

  // The summary is ~220 B: keep it off the boot task's stack.
  auto* sum = (esp_core_dump_summary_t*)heap_caps_malloc(sizeof(esp_core_dump_summary_t),
                                                         MALLOC_CAP_SPIRAM);
  if (!sum) sum = (esp_core_dump_summary_t*)malloc(sizeof(esp_core_dump_summary_t));
  if (sum) {
    memset(sum, 0, sizeof *sum);
    if (esp_core_dump_get_summary(sum) == ESP_OK) {
      RawSummary raw;   // exc_a stays zero: the device never copies the registers
      static_assert(sizeof raw.exc_task == sizeof sum->exc_task, "summary mirror");
      static_assert(sizeof raw.bt == sizeof sum->exc_bt_info.bt, "summary mirror");
      static_assert(sizeof raw.app_elf_sha256 == sizeof sum->app_elf_sha256, "summary mirror");
      memcpy(raw.exc_task, sum->exc_task, sizeof raw.exc_task);
      raw.exc_pc = sum->exc_pc;
      memcpy(raw.bt, sum->exc_bt_info.bt, sizeof raw.bt);
      raw.depth = sum->exc_bt_info.depth;
      raw.corrupted = sum->exc_bt_info.corrupted;
      memcpy(raw.app_elf_sha256, sum->app_elf_sha256, sizeof raw.app_elf_sha256);
      raw.app_elf_sha256[sizeof raw.app_elf_sha256 - 1] = 0;
      raw.exc_cause = sum->ex_info.exc_cause;
      raw.exc_vaddr = sum->ex_info.exc_vaddr;
      fromRaw(raw, r);
    }
    heap_caps_free(sum);
  }
  char why[kMaxWhyBytes + 1] = {};
  if (esp_core_dump_get_panic_reason(why, sizeof why) == ESP_OK) r.why = why;
}
#else
void readDump(Report&) {}   // a build without the ELF flash dump has nothing to read
#endif

// Small LittleFS helpers for the turn journal (LittleFS is mounted in Orchestrator
// mode, the only mode that runs turns). Caller holds no lock; these take it. The
// write is skipped under the forensic memory floors (turn_journal.h says why).
bool writeJournal() {
  if (!nimbus::orch::journalWriteAllowed(
          (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
          (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)))
    return false;
  const std::string body = nimbus::orch::renderTurnJournal(g_journal);
  agent::memory::Lock g;
  LittleFS.mkdir(kJournalDir);
  File f = LittleFS.open(kJournalPath, FILE_WRITE);
  if (!f) return false;
  const size_t n = f.write((const uint8_t*)body.data(), body.size());
  f.close();
  return n == body.size();
}

// Read and delete the journal (every boot).
bool takeJournal(nimbus::orch::TurnJournal& out) {
  std::string body;
  {
    agent::memory::Lock g;
    File f = LittleFS.open(kJournalPath, FILE_READ);
    if (!f) return false;
    uint8_t buf[128];
    while (body.size() < 512) {
      const int n = f.read(buf, sizeof buf);
      if (n <= 0) break;
      body.append((const char*)buf, (size_t)n);
    }
    f.close();
    LittleFS.remove(kJournalPath);
  }
  return nimbus::orch::parseTurnJournal(body, out);
}

std::string localHhmm(uint64_t epoch) {
  if (!epoch) return {};
  const time_t t = (time_t)epoch;
  struct tm tmv;
  localtime_r(&t, &tmv);
  char b[8];
  snprintf(b, sizeof b, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
  return b;
}

}  // namespace

void captureBreadcrumb() {
  g_prevCrumb = s_crumb;
  g_prev = nimbus::sys::breadcrumbSummary(s_crumb);
  stage(nimbus::sys::Stage::OtaGuard);
}

void stage(nimbus::sys::Stage st, const char* mark) {
  const uint32_t heapMin = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
  const uint32_t boot = errlog::bootNumber();
  portENTER_CRITICAL(&g_crumbMux);
  nimbus::sys::markBreadcrumb(s_crumb, st, mark, millis(), heapMin, boot);
  portEXIT_CRITICAL(&g_crumbMux);
}

void breadcrumbTick() {
  const uint32_t now = millis();
  if (now - g_crumbTickMs < 5000) return;
  g_crumbTickMs = now;
  char mark[sizeof s_crumb.mark];
  nimbus::sys::Stage st;
  portENTER_CRITICAL(&g_crumbMux);
  memcpy(mark, s_crumb.mark, sizeof mark);
  st = (nimbus::sys::Stage)s_crumb.stage;
  portEXIT_CRITICAL(&g_crumbMux);
  mark[sizeof mark - 1] = 0;
  stage(st, mark);
}

void bootRecord(bool orch) {
  g_reason = (int)esp_reset_reason();
  g_raw = (uint32_t)esp_rom_get_reset_reason(0);
  const time_t now = time(nullptr);
  g_epoch = now >= 1600000000 ? (uint64_t)now : 0;   // the RTC keeps it across SW/panic/WDT resets
  nimbus::sys::BootFacts f;
  f.fw = NIMBUS_FW_VERSION;
  f.build = NIMBUS_FW_BUILD;
  f.reason = g_reason;
  f.raw = g_raw;
  f.wake = wakeCause();
  f.orch = orch;
  f.epoch = g_epoch;
  f.ota = std::string(otaupd::lastResult().c_str());
  f.prev = g_prev;
  agent::alogc(errlog::cat::kBoot, nimbus::sys::bootLine(f).c_str());
}

// The first boot of a newly written image (lane E2-FIX12): the marker beside crash.seen names
// the image that last booted; it is written only when the image changed. No storage, no id of
// its own or a write the store refused: Unknown (a crash-type reset is still told).
void noteImageBoot() {
  if (!errlog::storageAttached()) return;
  char elf[sizeof(RawSummary::app_elf_sha256)] = {};
  esp_app_get_elf_sha256(elf, sizeof elf);
  const std::string stored = errlog::readState(nimbus::sys::kImageSeenName, nimbus::sys::kImageSeenMaxBytes);
  const bool wrote = nimbus::sys::imageSeenWriteDue(stored, elf) &&
                     errlog::writeState(nimbus::sys::kImageSeenName,
                                        nimbus::sys::renderImageSeen(elf, errlog::bootNumber()));
  // E2-REP6: an unreadable marker reads "" like a missing one; only a marker that reads back is First.
  const std::string back = wrote ? errlog::readState(nimbus::sys::kImageSeenName, nimbus::sys::kImageSeenMaxBytes) : "";
  g_image = nimbus::sys::imageBootOf(stored, elf, back);
}

void reportOnce() {
  if (g_reported) return;
  g_reported = true;
  noteImageBoot();
  Report r;
  readDump(r);
  if (r.state == ImageState::None) return;   // fresh or erased: crash=none, silent
  r.thisReset = nimbus::sys::isCrashReset(g_reason);
  char elf[sizeof(RawSummary::app_elf_sha256)] = {};
  esp_app_get_elf_sha256(elf, sizeof elf);
  r.fwMatch = !r.elf.empty() && r.elf == elf;
  const bool attached = errlog::storageAttached();
  r.newKnown = attached;
  if (attached) r.isNew = isNewCrash(parseSeen(errlog::readState(kSeenName, 64)), r.fp);
  for (const std::string& line : reportLines(r))
    agent::alogc(errlog::cat::kBoot, line.c_str());
  // Recorded after the lines were handed to the log: a reset in between reports the
  // dump again (a duplicate), never loses it.
  if (attached && r.isNew) errlog::writeState(kSeenName, renderSeen(r.fp, r.elf, errlog::bootNumber()));
  g_report = new (std::nothrow) Report(std::move(r));
}

int resetReason() { return g_reason; }
uint32_t rawResetCode() { return g_raw; }
bool crashBoot() { return nimbus::sys::isCrashReset(g_reason); }

std::string bootRowSuffix() {
  if (!g_report) return {};
  const std::string one = oneLiner(*g_report);   // redacted where it is read, not stored
  return one.empty() ? std::string() : " " + redacted(one);
}

void fillBootState(JsonObject o) {
  o["n"] = errlog::bootNumber();
  o["reason"] = nimbus::sys::resetSlug(g_reason, nimbus::sys::ResetVocab::BootRow);
  o["raw"] = nimbus::sys::hexCode(g_raw);
  o["t"] = g_epoch;
  if (!g_report) {
    o["crash"] = nullptr;
    return;
  }
  const Report& r = *g_report;
  JsonObject c = o["crash"].to<JsonObject>();
  c["state"] = imageStateStr(r.state);
  c["fp"] = hex8(r.fp);
  if (r.newKnown) c["new"] = r.isNew;
  c["thisReset"] = r.thisReset;
  c["size"] = r.size;
  if (r.state != ImageState::Valid) return;
  c["task"] = r.task;
  c["pc"] = "0x" + hex8(r.pc);
  c["cause"] = causeName(r.cause);
  c["why"] = redacted(whyOf(r));   // at read time: provider keys are registered by then
  c["fwMatch"] = r.fwMatch;
}

void noteTurnText(const std::string& text) { g_textHead = text.substr(0, 16); }

void turnStarted(int source, const std::string& chat, const std::string& textHead) {
  g_journal = nimbus::orch::TurnJournal();
  g_journal.chat = chat;
  g_journal.kind = nimbus::orch::turnKindFor(source, chat, textHead.empty() ? g_textHead : textHead);
  const time_t now = time(nullptr);
  g_journal.at = now >= 1600000000 ? (uint64_t)now : 0;
  g_journal.upMs = millis();
  g_journalActive = true;
  g_turnAnswered = false;
  g_textHead.clear();
  stage(nimbus::sys::Stage::Turn, g_journal.kind.c_str());
  g_journalOnDisk = writeJournal();
  // A held restart notice goes out at the owner's next turn (not at a routine's).
  std::string held;
  portENTER_CRITICAL(&g_noticeMux);
  held = g_notices.atTurnStart(g_journal.kind);
  portEXIT_CRITICAL(&g_noticeMux);
  sendRestartNotice(std::move(held), "the owner's next turn");
}

void turnRound(int round) {
  // Turns run on tg_poll; a head loop elsewhere must not move this turn's journal.
  if (strcmp(pcTaskGetName(nullptr), "tg_poll") != 0) return;
  if (!g_journalActive || round <= g_journal.round) return;
  g_journal.round = round;
  // RTC only: a file open per round would put an abort-capable allocation on the
  // turn path at the moment the round gate measured memory (turn_journal.h).
  stage(nimbus::sys::Stage::Turn, nimbus::orch::turnMark(g_journal.kind, round).c_str());
}

#ifdef NIMBUS_TEST
static void dropUnfiredArm();   // test builds: the armed mid-turn panic (end of file)
#endif

static void removeJournal() {
  g_journalActive = false;
  if (!g_journalOnDisk) return;
  g_journalOnDisk = false;
  agent::memory::Lock g;
  LittleFS.remove(kJournalPath);
}

void turnAnswered() {
  if (!g_journalActive) return;
  g_turnAnswered = true;
  stage(nimbus::sys::Stage::Turn, nimbus::orch::kAnsweredMark);   // names no request (kindFromTurnMark)
  removeJournal();
}

void turnEnded() {
  if (!g_journalActive && !g_turnAnswered) return;
#ifdef NIMBUS_TEST
  dropUnfiredArm();
#endif
  g_turnAnswered = false;
  stage(nimbus::sys::Stage::Idle);
  removeJournal();
}

void collectTurnJournal() {
  g_lostTurnFound = takeJournal(g_lostTurn);
  if (g_lostTurnFound || !nimbus::sys::breadcrumbValid(g_prevCrumb) ||
      g_prevCrumb.stage != (uint8_t)nimbus::sys::Stage::Turn)
    return;
  // The journal write was skipped (low memory) but the breadcrumb says a turn was in
  // flight: name its kind from the mark, without a time.
  const std::string kind = nimbus::orch::kindFromTurnMark(g_prevCrumb.mark);
  if (kind.empty()) return;
  g_lostTurn = nimbus::orch::TurnJournal();
  g_lostTurn.kind = kind;
  g_lostTurnFound = true;
}

// The first boot of a newly written image is not a crash when the reset reason is the only sign
// (a cable flash ends in a reset the chip reports as watchdog): no notice. A crash record of this
// firmware for this reset is still told (nimbus/sys/image_boot.h).
bool crashNoticeDueNow(const Report* dump) {
  if (nimbus::sys::crashNoticeDue(g_reason, g_image, dump && dump->fwMatch)) return true;
  agent::alogcf(errlog::cat::kBoot, "crash: no owner notice: the first boot of this image (reset %s, no crash record of it)",
                nimbus::sys::resetSlug(g_reason, nimbus::sys::ResetVocab::BootRow).c_str());
  return false;
}

// Engine 2: a person's cut request is the engine's to answer (one resume, else its own plain
// notice); its notice is kept and sent only if the engine cannot take the turn. Only a journal
// that names the chat (the seam can boot no other: lostOwnerTurn). A release or drop that came
// first is applied here. Returns the text to send at boot; `toEngine` when it was kept.
std::string settleAtBoot(nimbus::orch::RestartNoticePlan plan, const nimbus::orch::TurnJournal* j, bool& toEngine) {
  const bool kept = plan.timing == nimbus::orch::NoticeTiming::Now && j && !j->chat.empty() &&
                    nimbus::orch::isOwnerRequestKind(j->kind);
  std::string now, dropped;
  portENTER_CRITICAL(&g_noticeMux);
  toEngine = kept && g_ownerTurnsResumed && g_ownerTurn != OwnerTurn::Released;
  if (toEngine) g_keptOwnerNotice.swap(plan.text);
  if (toEngine && g_ownerTurn == OwnerTurn::Dropped) dropped.swap(g_keptOwnerNotice);   // the engine told the person
  now = g_notices.atBoot(std::move(plan));
  portEXIT_CRITICAL(&g_noticeMux);
  return now;
}

void queueCrashNotice() {
  if (!crashBoot()) return;
  // A crash's own dump names its cause; an older dump (this crash wrote none) does not.
  const Report* dump = (g_report && describesThisCrash(*g_report)) ? g_report : nullptr;
  if (!crashNoticeDueNow(dump)) return;
  const nimbus::orch::TurnJournal* j = g_lostTurnFound ? &g_lostTurn : nullptr;
  const char* cause = plainCause(crashKind(dump, g_reason));
  const std::string name(sys::deviceName().c_str());
  const std::string hhmm = j ? localHhmm(j->at) : std::string();
  // Held only when the crash cut a background turn (the owner is not waiting on it);
  // sent once at the owner's next turn (restart_notice.h). A restart the poll task's
  // liveness guard asked for says so in its own words, once per streak (poll_guard.h);
  // without its RTC record (it did not survive) the owner is told, never left guessing.
  // Whether the cut request runs again: Telegram serves its page again only while the
  // poll runs this boot and the poison guard has not skipped it (turn_journal.h). The
  // orchestrator boot that started the poll task and read the guard record has joined.
  const bool stall = dump && nimbus::sys::isPollStallReason(dump->why);
  const agent::telegram::GuardStatus gs = agent::telegram::guardStatus();
  const nimbus::orch::StallReplay replay{agent::telegram::enabled() && gs.booted, gs.tries};
  nimbus::orch::RestartNoticePlan plan =
      stall ? nimbus::orch::planStallNotice(name, j, hhmm,
                                            nimbus::pollwatch::bootAfterStall() ? nimbus::pollwatch::streakAtBoot() : 1,
                                            replay)
            : nimbus::orch::planRestartNotice(name, g_reason, j, hhmm, cause);
  const nimbus::orch::NoticeTiming timing = plan.timing;
  bool toEngine = false;
  std::string now = settleAtBoot(std::move(plan), j, toEngine);
  agent::alogcf(errlog::cat::kBoot, "crash: owner notice %s (turn=%s)",
                toEngine                                     ? "kept for the engine's resume"
                : timing == nimbus::orch::NoticeTiming::Now  ? "at boot"
                : timing == nimbus::orch::NoticeTiming::Held ? "held for the owner's next turn"
                                                             : "none",
                j ? j->kind.c_str() : "none");
  sendRestartNotice(std::move(now), "at boot");
}

void ownerTurnsResumed() {
  portENTER_CRITICAL(&g_noticeMux);
  g_ownerTurnsResumed = true;
  portEXIT_CRITICAL(&g_noticeMux);
}

bool lostOwnerTurn(std::string& chat, std::string& kind) {
  if (!g_lostTurnFound || g_lostTurn.chat.empty() || !nimbus::orch::isOwnerRequestKind(g_lostTurn.kind)) return false;
  chat = g_lostTurn.chat;
  kind = g_lostTurn.kind;
  return true;
}

void releaseOwnerNotice() {
  std::string text;
  portENTER_CRITICAL(&g_noticeMux);
  g_ownerTurn = OwnerTurn::Released;
  text.swap(g_keptOwnerNotice);
  portEXIT_CRITICAL(&g_noticeMux);
  if (!text.empty() || crashBoot() || !g_lostTurnFound) {
    sendRestartNotice(std::move(text), "the engine could not resume the turn");
    return;
  }
  // E2-REP4: a software restart (no crash notice) cut a person's request before the engine stored
  // it: one true line, unless its Telegram page is served again and answered.
  const agent::telegram::GuardStatus gs = agent::telegram::guardStatus();
  const nimbus::orch::StallReplay replay{agent::telegram::enabled() && gs.booted, gs.tries};
  const std::string line = nimbus::orch::restartCutNotice(std::string(sys::deviceName().c_str()), g_lostTurn,
                                                          localHhmm(g_lostTurn.at), replay);
  if (line.empty()) return;
  const bool queued = nimbus::orch::isTelegramChatId(g_lostTurn.chat)   // E2-NTC1: the one route, recorded
                          ? agent::notice::toChat(String(g_lostTurn.chat.c_str()), String(line.c_str()), false)
                          : agent::notice::toOwner(String(line.c_str()), agent::orchestrator::firstAllowedChat, false);
  agent::alogcf(errlog::cat::kBoot, "crash: cut request line %s (software restart)", queued ? "queued" : "not queued");
}

void dropOwnerNotice() {
  std::string text;
  portENTER_CRITICAL(&g_noticeMux);
  g_ownerTurn = OwnerTurn::Dropped;
  text.swap(g_keptOwnerNotice);
  portEXIT_CRITICAL(&g_noticeMux);
}

#ifdef NIMBUS_TEST
namespace {
// Written by the console (loop task), read by tg_poll: a two-field copy under a
// spinlock, never torn.
nimbus::sys::PanicArm g_arm;
portMUX_TYPE g_armMux = portMUX_INITIALIZER_UNLOCKED;

// The faults behind PANIC <kind> arm=turn. Both used to be undone by the optimizer: a
// store through a constant null pointer is undefined behavior, so GCC deleted the call
// (the armed nullptr armed nothing), and `return pad[..] + deepen(depth + 1)` became a
// loop through tail-recursion elimination (the armed canary spun tg_poll forever,
// never touching the end of its stack). tools/release_gate/check_panic_actions.py
// checks the built test image for both.

// The fault address comes from a volatile load, so the compiler cannot prove it null:
// a real store to 0x00000000, a StoreProhibited exception like the console's form.
volatile uintptr_t g_faultAddr = 0;
__attribute__((noinline, used)) void faultNullStore() {
  *reinterpret_cast<volatile uint32_t*>(g_faultAddr) = 0x0badc0de;
}

// Each frame keeps a live 512 B buffer and does work after the recursive call, and the
// function is built without optimization, so every call takes a new frame: the
// recursion walks the task's stack down into the end-of-stack watchpoint (or the
// FreeRTOS overflow check) whatever stack the task has.
volatile uint32_t g_deepSink = 0;
__attribute__((noinline, used, optimize("O0"))) void faultDeepen(uint32_t depth) {
  volatile uint8_t pad[512];
  for (size_t i = 0; i < sizeof pad; ++i) pad[i] = (uint8_t)(depth + i);
  faultDeepen(depth + 1);
  g_deepSink = g_deepSink + pad[depth % sizeof pad];   // after the call: never a tail call
}
void faultCanary() { faultDeepen(0); }

void faultAbort() { abort(); }

// A fault came back without resetting the chip: say so, and still crash, with this as
// the crash reason (crash-why), so the bench reads why the asked-for kind did not fire.
[[noreturn]] void faultDidNotTrigger(nimbus::sys::PanicKind k) {
  char why[96];
  snprintf(why, sizeof why, "PANIC %s arm=turn: the fault did not trigger in %s",
           nimbus::sys::panicKindName(k), pcTaskGetName(nullptr));
  Serial.println(why);
  Serial.flush();
  esp_system_abort(why);
}

const nimbus::sys::PanicActions kFaults{faultAbort, faultNullStore, faultCanary, faultDidNotTrigger};

nimbus::sys::PanicArm takeArm() {
  portENTER_CRITICAL(&g_armMux);
  const nimbus::sys::PanicArm a = g_arm;
  portEXIT_CRITICAL(&g_armMux);
  return a;
}

void setArm(const nimbus::sys::PanicArm& a) {
  portENTER_CRITICAL(&g_armMux);
  g_arm = a;
  portEXIT_CRITICAL(&g_armMux);
}
}  // namespace

String armTurnPanic(const String& spec) {
  nimbus::sys::PanicArm a;
  if (!nimbus::sys::parsePanicArm(std::string(spec.c_str()), a))
    return "PANIC arm=turn: kind must be nullptr|abort|canary, optional round=N (0-50)";
  setArm(a);
  return String(nimbus::sys::panicArmReply(a).c_str());
}

void testPanicPoint() {
  const nimbus::sys::PanicArm a = takeArm();
  if (!nimbus::sys::panicArmFires(a, g_journalActive, g_journal.round)) return;
  setArm(nimbus::sys::PanicArm());
  Serial.printf("PANIC %s firing at round %d of the turn\n", nimbus::sys::panicKindName(a.kind),
                g_journal.round);
  Serial.flush();
  nimbus::sys::firePanic(a.kind, kFaults);   // never returns: the fault, or an honest abort
}

// The armed turn ended before its round: drop the arm so it never fires in a later,
// unrelated turn.
static void dropUnfiredArm() {
  const nimbus::sys::PanicArm a = takeArm();
  if (a.kind == nimbus::sys::PanicKind::None) return;
  setArm(nimbus::sys::PanicArm());
  agent::alogf("PANIC arm=turn dropped: the turn ended at round %d, before round %d",
               g_journal.round, a.round);
}
#endif

}  // namespace nimbus::crash
