#pragma once
// card_format_state - the last Format card as an event of this boot (lane E2-F1; the policy and the words:
// nimbus/sys/card_format.h). A format that tried keeps its end in RTC memory across its restart; the first boot after
// takes it into RAM and clears the record, so the page and the log see it on that boot only. A refusal (no restart)
// is this boot's event at once.
#include <cstdint>

#include "nimbus/sys/card_format.h"

namespace nimbus::sys {

// A format that tried ended (just before its restart): the record for the next boot.
void setCardFormatEnd(const CardFormatRun& run, uint32_t ms);
// A refusal (the route's or the loop's): this boot's event, logged now (the device keeps running).
void noteCardFormatRefusal(CardFormatEnd e);
// This boot's event (None: no format this boot or the boot before, or the card was remounted or reopened since: the
// note described a card state that is gone).
CardFormatEvent cardFormatEvent();
// Once, at boot after the card's mount was tried: the record taken and cleared, the durable log's line (on the card
// when it mounted, else held for the flash log), and the display's line for this boot (null: none).
const char* noteCardFormatAtBoot(bool mountedNow);
// R522: the store mounted the card again (Rescan SD): this boot's event no longer describes the card in the slot.
void noteCardRemounted();

}  // namespace nimbus::sys
