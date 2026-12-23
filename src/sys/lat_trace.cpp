// lat_trace.cpp - where a turn's time goes (lane E2-LAT1; a test image only, see lat_trace.h).
#include "lat_trace.h"
#if defined(NIMBUS_TEST) && defined(NIMBUS_LAT_TRACE)
#include <errno.h>
#include <esp_debug_helpers.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_private/freertos_debug.h>
#include <esp_timer.h>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/reent.h>
#include <sys/stat.h>
#include <xtensa_context.h>

#include <atomic>
#include <cstring>
#include <ctime>
#include <string>

#include "../agent/fs_atomic.h"
#include "heap_watch.h"

namespace nimbus::lat {
namespace {

constexpr int kFrames = 60;
constexpr uint32_t kSamples = 4000, kFiles = 800, kEveryMs = 10, kStackBytes = 3584;

// One place of the turn task, seen `n` times in a row from `ms` on (the last time at `last`).
struct Sample { uint32_t ms, last, n; uint32_t pc[kFrames]; };
// One file from its open to its close, or one rename, delete or listing.
struct FileOp { uint32_t ms, openUs, readUs, writeUs, closeUs, readB, writeB; uint16_t reads, writes; char op, task[11]; char path[64]; };
static_assert(sizeof(Sample) == 252 && sizeof(FileOp) == 108, "tools/lat_report.py reads these two as they are");

Sample* s_samples = nullptr;
FileOp* s_files = nullptr;
std::atomic<bool> s_on{false};
std::atomic<uint32_t> s_nSamples{0}, s_nFiles{0};
std::atomic<int16_t> s_open[64];   // fd -> its row + 1

uint32_t usNow() { return (uint32_t)esp_timer_get_time(); }

int newFile(char op, const char* path) {
  if (!s_on.load(std::memory_order_relaxed)) return -1;
  const uint32_t i = s_nFiles.fetch_add(1);
  if (i >= kFiles) return -1;
  FileOp& f = s_files[i];
  memset(&f, 0, sizeof f);
  f.ms = millis();
  f.op = op;
  strlcpy(f.task, pcTaskGetName(nullptr), sizeof f.task);
  strlcpy(f.path, path ? path : "", sizeof f.path);
  return (int)i;
}
FileOp* rowOf(int fd) {
  if (fd < 0 || fd >= 64) return nullptr;
  const int i = s_open[fd].load(std::memory_order_relaxed) - 1;
  return i >= 0 && s_on.load(std::memory_order_relaxed) ? &s_files[i] : nullptr;
}

// The turn task's stack, walked from its saved context: it shares this task's core and yields to it, so it never runs
// while this reads.
void look(TaskHandle_t t) {
  TaskSnapshot_t snap;
  if (vTaskGetSnapshot(t, &snap) != pdTRUE || !snap.pxTopOfStack) return;
  esp_backtrace_frame_t f{};
  const XtExcFrame* x = reinterpret_cast<const XtExcFrame*>(snap.pxTopOfStack);
  if (x->exit) f.pc = x->pc, f.sp = x->a1, f.next_pc = x->a0;
  else {
    const XtSolFrame* s = reinterpret_cast<const XtSolFrame*>(snap.pxTopOfStack);
    f.pc = s->pc, f.sp = s->a1, f.next_pc = s->a0;
  }
  uint32_t pc[kFrames] = {};
  for (int i = 0; i < kFrames; i++) {
    pc[i] = f.pc;
    if (!f.next_pc || !esp_backtrace_get_next_frame(&f)) break;
  }
  const uint32_t n = s_nSamples.load(), now = millis();
  if (n && !memcmp(s_samples[n - 1].pc, pc, sizeof pc)) {
    s_samples[n - 1].n++;
    s_samples[n - 1].last = now;
    return;
  }
  if (n >= kSamples) return;
  Sample& s = s_samples[n];
  s.ms = s.last = now;
  s.n = 1;
  memcpy(s.pc, pc, sizeof pc);
  s_nSamples.store(n + 1);
}

void watchTask(void*) {
  TickType_t at = xTaskGetTickCount();
  for (;;) {
    vTaskDelayUntil(&at, pdMS_TO_TICKS(kEveryMs));
    if (!s_on.load()) continue;
    if (TaskHandle_t t = xTaskGetHandle("tg_poll")) look(t);
  }
}

// LAT FILL <days> <rows a day>: a usage history as an owner's device has one, then a restart that loads it (the running
// ledger never writes over it). The numbers are made up.
bool fillUsage(int days, int rows) {
  static const char* const kWho[] = {"anthropic|claude-sonnet-5-5", "anthropic|claude-haiku-5-5", "openai|gpt-5.6-luna",
                                     "openai|text-embedding-3-small", "openai|gpt-5.6", "anthropic|claude-opus-5-5",
                                     "mistral|mistral-large-latest", "openai|gpt-4o-mini-tts", "openai|gpt-4o-transcribe",
                                     "zai|glm-5.3", "mistral|mistral-embed", "~other|~other"};
  const uint32_t today = (uint32_t)(time(nullptr) / 86400);
  if (today < 18628 || days < 1 || rows < 1 || rows > 12) return false;
  std::string out;
  for (int d = days - 1; d >= 0; d--)
    for (int r = 0; r < rows; r++) {
      const char* bar = strchr(kWho[r], '|');
      char row[160];
      snprintf(row, sizeof row, "%s%u|%.*s|%u|%u|%u|%s|%u|%u", out.empty() ? "" : ";", (unsigned)(today - d),
               (int)(bar - kWho[r]), kWho[r], 1200u + d * 37 + r, 800u + d * 11, 20u + r, bar + 1, 900000u + d * 1013,
               60000u + d * 101);
      out += row;
    }
  const bool ok = agent::writeFileAtomic("/data/usage_hist.txt", out, "lat", true);
  Serial.printf("LAT fill days=%d rows=%d bytes=%u ok=%d\n", days, rows, (unsigned)out.size(), int(ok));
  Serial.flush();
  if (ok) ESP.restart();
  return ok;
}

// LAT FLASH: one 128-byte read of the file store's flash, a littlefs directory step, into internal memory and into PSRAM.
bool flashReads() {
  const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spiffs");
  uint8_t* in = (uint8_t*)heap_caps_malloc(128, MALLOC_CAP_INTERNAL);
  uint8_t* ps = (uint8_t*)heap_caps_malloc(128, MALLOC_CAP_SPIRAM);
  if (!p || !in || !ps) return heap_caps_free(in), heap_caps_free(ps), false;
  uint32_t us[2] = {};
  for (int k = 0; k < 2; k++) {
    const uint32_t t0 = usNow();
    for (int i = 0; i < 100; i++) (void)esp_partition_read(p, (size_t)i * 128, k ? ps : in, 128);
    us[k] = (usNow() - t0) / 100;
  }
  heap_caps_free(in);
  heap_caps_free(ps);
  Serial.printf("LAT flash read of 128 B: into internal memory %u us, into PSRAM %u us\n", (unsigned)us[0], (unsigned)us[1]);
  return true;
}

}  // namespace

bool command(const String& arg) {
  int days = 0, rows = 0;
  if (sscanf(arg.c_str(), "FILL %d %d", &days, &rows) == 2) return fillUsage(days, rows);
  if (arg == "FLASH") return flashReads();
  if (arg == "CURVE" || arg.startsWith("TLS")) return tlsCommand(arg);
  if (arg == "off") s_on = false;
  if (arg == "on") {
    s_on = false;
    if (!s_samples) {
      if (heapwatch::spawnGate(kStackBytes, "lat") != heapwatch::SpawnVerdict::Ok) return false;
      s_samples = (Sample*)heap_caps_calloc(kSamples, sizeof(Sample), MALLOC_CAP_SPIRAM);
      s_files = (FileOp*)heap_caps_calloc(kFiles, sizeof(FileOp), MALLOC_CAP_SPIRAM);
      if (!s_samples || !s_files) return false;
      xTaskCreatePinnedToCore(watchTask, "lat", kStackBytes, nullptr, 21, nullptr, 0);   // above the turn task, on its core
    }
    for (auto& o : s_open) o = 0;
    s_nSamples = 0;
    s_nFiles = 0;
    s_on = true;
  }
  Serial.printf("LAT %s samples=%u files=%u now=%lu\n", s_on ? "on" : "off", (unsigned)s_nSamples.load(),
                (unsigned)s_nFiles.load(), (unsigned long)millis());
  return true;
}

const uint8_t* rows(bool files, size_t& bytes) {
  bytes = files ? min(s_nFiles.load(), kFiles) * sizeof(FileOp) : s_nSamples.load() * sizeof(Sample);
  return files ? (const uint8_t*)s_files : (const uint8_t*)s_samples;
}

}  // namespace nimbus::lat

// The libc's file calls (both file systems), by the linker's --wrap (platformio.ini lat_trace_flags, the test-cyd images only).
using namespace nimbus::lat;
extern "C" {
int __real__open_r(struct _reent*, const char*, int, int);
int __real__close_r(struct _reent*, int);
ssize_t __real__read_r(struct _reent*, int, void*, size_t);
ssize_t __real__write_r(struct _reent*, int, const void*, size_t);
int __real__rename_r(struct _reent*, const char*, const char*);
int __real__unlink_r(struct _reent*, const char*);
int __real__stat_r(struct _reent*, const char*, struct stat*);

int __wrap__open_r(struct _reent* r, const char* p, int flags, int mode) {
  const int i = newFile((flags & O_ACCMODE) == O_RDONLY ? 'r' : (flags & O_APPEND) ? 'a' : 'w', p);
  const uint32_t t0 = usNow();
  const int fd = __real__open_r(r, p, flags, mode);
  if (i >= 0) {
    s_files[i].openUs = usNow() - t0;
    if (fd >= 0 && fd < 64) s_open[fd] = (int16_t)(i + 1);
    else if (fd < 0) s_files[i].op = 'x';   // no such file
  }
  return fd;
}
int __wrap__close_r(struct _reent* r, int fd) {
  FileOp* f = rowOf(fd);
  if (fd >= 0 && fd < 64) s_open[fd] = 0;
  const uint32_t t0 = usNow();
  const int rc = __real__close_r(r, fd);
  if (f) f->closeUs = usNow() - t0;
  return rc;
}
ssize_t __wrap__read_r(struct _reent* r, int fd, void* b, size_t n) {
  const uint32_t t0 = usNow();
  const ssize_t got = __real__read_r(r, fd, b, n);
  if (FileOp* f = rowOf(fd)) f->readUs += usNow() - t0, f->readB += got > 0 ? got : 0, f->reads++;
  return got;
}
ssize_t __wrap__write_r(struct _reent* r, int fd, const void* b, size_t n) {
  const uint32_t t0 = usNow();
  const ssize_t put = __real__write_r(r, fd, b, n);
  if (FileOp* f = rowOf(fd)) f->writeUs += usNow() - t0, f->writeB += put > 0 ? put : 0, f->writes++;
  return put;
}
int __wrap__rename_r(struct _reent* r, const char* a, const char* b) {
  const int i = newFile('m', b);
  const uint32_t t0 = usNow();
  const int rc = __real__rename_r(r, a, b);
  if (i >= 0) s_files[i].openUs = usNow() - t0;
  return rc;
}
int __wrap__unlink_r(struct _reent* r, const char* p) {
  const int i = newFile('d', p);
  const uint32_t t0 = usNow();
  const int rc = __real__unlink_r(r, p);
  if (i >= 0) s_files[i].openUs = usNow() - t0;
  return rc;
}
int __wrap__stat_r(struct _reent* r, const char* p, struct stat* s) {
  const int i = newFile('s', p);
  const uint32_t t0 = usNow();
  const int rc = __real__stat_r(r, p, s);
  if (i >= 0) s_files[i].openUs = usNow() - t0;
  return rc;
}
}
#endif
