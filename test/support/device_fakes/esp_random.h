#pragma once
// Host stand-in: a fixed value (no test reads randomness from the device files it compiles).
#include <cstdint>
inline uint32_t esp_random() { return 4; }
