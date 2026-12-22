#pragma once
#include <Arduino.h>
#include <esp_task_wdt.h>

#include <mutex>

// lock_within - a std::mutex (it has no timed lock) taken within a bound, the task watchdog fed meanwhile (lane E2-LAT2):
// for the step before a planned restart or a deep sleep, which must not wait for a task that never lets go.
namespace nimbus::sys {

// `lk` (std::defer_lock) holds its mutex on return, or false after `ms`.
inline bool takeWithin(std::unique_lock<std::mutex>& lk, uint32_t ms) {
  const uint32_t t0 = millis();
  while (!lk.try_lock()) {
    if (millis() - t0 >= ms) return false;
    esp_task_wdt_reset();
    delay(10);
  }
  return true;
}

}  // namespace nimbus::sys
