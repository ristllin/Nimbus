#include "loop_watch.h"

#include <Arduino.h>

#include "agent_log.h"

#ifdef NIMBUS_TEST
#include <esp_timer.h>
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
void stallTick(void*) {
  const uint32_t entry = g_lastEntryMs;
  if (!entry) return;
  const uint32_t age = millis() - entry;
  if (age < 3000) return;
  if (g_reportedFor == entry && age < g_reportedAge + 1000) return;
  g_reportedFor = entry;
  g_reportedAge = age;
  ets_printf("LOOPSTALL at=%u age=%u\n", unsigned(g_at), unsigned(age));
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
