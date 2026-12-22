// The text window as the earlier engine's build compiles it (lane E2-LAT2): main.cpp names engine 2, the shipped
// one, so this unit names none and gives the value an engine-1 image holds, the 6 s it was released with.
#include "nimbus/net/tg_settle.h"

#include <cstdint>

uint32_t e1TextWindowMs() { return nimbus::net::kSettleQuietTextMs; }
