#pragma once
// Host stand-in: the test that uses it defines the clock.
#include <cstdint>
extern "C" int64_t esp_timer_get_time();
