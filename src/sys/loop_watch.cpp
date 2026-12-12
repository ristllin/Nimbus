#include "loop_watch.h"

#include <Arduino.h>

#include "agent_log.h"

#ifdef NIMBUS_TEST
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <rom/ets_sys.h>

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
  if (firstLong) dumpTasks();
}
}  // namespace

void startStallWatch() {
  static esp_timer_handle_t t = nullptr;
  if (t) return;
  esp_timer_create_args_t a = {};
  a.callback = stallTick;
  a.name = "loopstall";
  if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_periodic(t, 250 * 1000);
}
#endif

}  // namespace nimbus::loopwatch
