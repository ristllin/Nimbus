#include "loop_watch.h"

#include <Arduino.h>

#include "agent_log.h"

#ifdef NIMBUS_TEST
#include <esp_debug_helpers.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <rom/ets_sys.h>
#include <esp_partition.h>
#include <nvs.h>
#endif

namespace nimbus::loopwatch {
namespace {
sys::LoopPassMonitor g_passes;   // loop task only: no lock
uint32_t g_lastEntryMs = 0;
}  // namespace

void notePass() {
  const uint32_t now = millis();
  if (g_lastEntryMs) {
    const uint32_t passMs = now - g_lastEntryMs;
    if (g_passes.note(passMs, now)) agent::alog(sys::slowPassLine(passMs, g_passes).c_str());
  }
  g_lastEntryMs = now;
}

const sys::LoopPassMonitor& passes() { return g_passes; }

#ifdef NIMBUS_TEST
volatile uint16_t g_at = 0;
namespace {
volatile uint32_t g_reportedFor = 0;   // the pass (its entry time) last reported, and how far
volatile uint32_t g_reportedAge = 0;
// Every task's state and current priority once a stall passes 3 s (who runs while the loop waits).
void dumpTasks() {
  const UBaseType_t n = uxTaskGetNumberOfTasks();
  TaskStatus_t* st = (TaskStatus_t*)heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!st) return;
  uint32_t total = 0;
  const UBaseType_t got = uxTaskGetSystemState(st, n, &total);
  for (UBaseType_t i = 0; i < got; i++)
    ets_printf("LOOPSTALL task=%s state=%d prio=%u/%u core=%d\n", st[i].pcTaskName, (int)st[i].eCurrentState,
               (unsigned)st[i].uxCurrentPriority, (unsigned)st[i].uxBasePriority, (int)st[i].xCoreID);
  heap_caps_free(st);
}
void stallTick(void*) {
  const uint32_t entry = g_lastEntryMs;
  if (!entry) return;
  const uint32_t age = millis() - entry;
  if (age < 1200) return;
  if (g_reportedFor == entry && age < g_reportedAge + 500) return;
  const bool firstLong = g_reportedFor != entry;
  g_reportedFor = entry;
  g_reportedAge = age;
  ets_printf("LOOPSTALL at=%u age=%u\n", unsigned(g_at), unsigned(age));
  if (firstLong) {
    dumpTasks();
    esp_backtrace_print_all_tasks(16);   // DIAGNOSTIC: where tg_poll is while the loop waits
  }
}
}  // namespace

// DIAGNOSTIC (lane E2-Z72, removed before the lane ends): which wait the loop meets. Every 250 ms on core 1:
// an NVS read (the NVS lock and a flash read) and a raw read of the nvs partition (the flash path alone); a step
// over 1 s is printed.
void probeTask(void*) {
  const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, nullptr);
  nvs_handle_t h = 0;
  const bool nvsOk = nvs_open("solide", NVS_READONLY, &h) == ESP_OK;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    uint32_t t0 = millis();
    int32_t v = 0;
    if (nvsOk) (void)nvs_get_i32(h, "brightOvr", &v);
    uint32_t t1 = millis();
    uint32_t w = 0;
    if (part) (void)esp_partition_read(part, 0, &w, sizeof w);
    uint32_t t2 = millis();
    if (t1 - t0 > 1000 || t2 - t1 > 1000)
      ets_printf("PROBE nvs=%u flash=%u at=%u\n", unsigned(t1 - t0), unsigned(t2 - t1), unsigned(g_at));
  }
}

void startStallWatch() {
  xTaskCreatePinnedToCore(probeTask, "probe", 3072, nullptr, 1, nullptr, 1);
  static esp_timer_handle_t t = nullptr;
  if (t) return;
  esp_timer_create_args_t a = {};
  a.callback = stallTick;
  a.name = "loopstall";
  if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_periodic(t, 250 * 1000);
}
#endif

}  // namespace nimbus::loopwatch
