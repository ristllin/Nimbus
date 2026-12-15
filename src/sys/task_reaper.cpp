#include "task_reaper.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstring>

#include "agent_log.h"
#include "nimbus/task_reap.h"

namespace nimbus::sysreap {

namespace {
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
nimbus::sys::ReapBook s_book;   // under s_mux
}  // namespace

void endThisTask() {
  void* me = xTaskGetCurrentTaskHandle();
  for (;;) {
    portENTER_CRITICAL(&s_mux);
    const bool booked = s_book.add(me);
    portEXIT_CRITICAL(&s_mux);
    if (booked) break;
    vTaskDelay(pdMS_TO_TICKS(100));   // a full book: the loop empties it within a pass
  }
  for (;;) vTaskSuspend(nullptr);
}

void reapEnded() {
  void* booked[nimbus::sys::ReapBook::kMax];
  portENTER_CRITICAL(&s_mux);
  const size_t n = s_book.copy(booked);
  portEXIT_CRITICAL(&s_mux);
  for (size_t i = 0; i < n; ++i) {
    TaskHandle_t h = static_cast<TaskHandle_t>(booked[i]);
    if (eTaskGetState(h) != eSuspended) continue;   // booked, not suspended yet: the next pass
    char name[configMAX_TASK_NAME_LEN];
    std::strncpy(name, pcTaskGetName(h), sizeof name - 1);
    name[sizeof name - 1] = '\0';
    vTaskDelete(h);
    portENTER_CRITICAL(&s_mux);
    (void)s_book.remove(booked[i]);
    portEXIT_CRITICAL(&s_mux);
    agent::alogLevelf(nimbus::errlog::Level::Info, "tasks: %s ended, deleted by the loop (loop stack free %u B)", name,
                      (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  }
}

bool reapTaskWithin(const char* name, uint32_t ms) {
  const uint32_t t0 = millis();
  for (;;) {
    reapEnded();
    if (!xTaskGetHandle(name)) return true;
    if (millis() - t0 >= ms) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

}  // namespace nimbus::sysreap
