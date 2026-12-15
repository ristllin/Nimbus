// The text window as an engine-2 build compiles it (lane E2-PAR1, review par-rules-5): the native env names no
// engine, so this unit names engine 2 before it includes the header, and main.cpp checks the value it gives. On
// base 1afcf836e it was 2,000 ms; v5.2.1 and engine 1 hold 6,000 ms.
#define NIMBUS_ENGINE 2
#include "nimbus/net/tg_settle.h"

#include <cstdint>

uint32_t e2TextWindowMs() { return nimbus::net::kSettleQuietTextMs; }
