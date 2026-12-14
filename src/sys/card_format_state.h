#pragma once
// card_format_state - the last Format card's end, kept in RTC memory across the restart that follows it (lane E2-F1;
// the policy and the words: nimbus/sys/card_format.h). A power cycle clears it.
#include <cstdint>

#include "nimbus/sys/card_format.h"

namespace nimbus::sys {

// The format just ended (before the restart, or with no restart for a refusal).
void setCardFormatEnd(const CardFormatRun& run, uint32_t ms);
// The last format's end this power-on (None: no format since power-on).
CardFormatEnd lastCardFormatEnd();
uint8_t lastCardFormatTries();
uint32_t lastCardFormatMs();
// Once per record, at the first boot after the format, once the card's mount was tried: the durable log's line (on
// the card when it mounted, else the flash log) and the display's line for that boot (null: none, or not the first).
const char* noteCardFormatAtBoot(bool mountedNow);

}  // namespace nimbus::sys
