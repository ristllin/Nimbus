#pragma once
// Host stand-in: one task, time is the test's.
#include <Arduino.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portTICK_PERIOD_MS 1
inline TickType_t xTaskGetTickCount() { return millis(); }
inline void vTaskDelay(TickType_t t) { delay(t); }
typedef void* TaskHandle_t;
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return nullptr; }
