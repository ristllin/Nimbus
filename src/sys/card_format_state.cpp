#include "card_format_state.h"

#include <esp_attr.h>

#include "agent_log.h"
#include "nimbus/sys/card_latch.h"

namespace nimbus::sys {
namespace {
RTC_NOINIT_ATTR CardFormatRecord s_rec;   // only between a format's restart and the next boot
CardFormatEvent s_event;                  // this boot's event (RAM: gone at the next restart)
uint32_t s_cardSeen = 0;                  // the card's remounts and reopenings when the event was taken
// A remount or a reopened card (Rescan SD, a recovery) since the event: the note was about another card state.
uint32_t cardSeen() { return nimbus::card::mounts() + nimbus::card::epoch(); }
}  // namespace

void setCardFormatEnd(const CardFormatRun& run, uint32_t ms) { s_rec = cardFormatRecord(run, ms); }

void noteCardFormatRefusal(CardFormatEnd e) {
  s_event = cardFormatRefusalEvent(e);
  s_cardSeen = cardSeen();
  agent::alogf("%s", cardFormatLogLine(s_event, true).c_str());
}

CardFormatEvent cardFormatEvent() { return cardSeen() == s_cardSeen ? s_event : CardFormatEvent(); }

const char* noteCardFormatAtBoot(bool mountedNow) {
  s_event = takeCardFormatRecord(s_rec);
  s_cardSeen = cardSeen();
  if (s_event.end == CardFormatEnd::None) return nullptr;
  agent::alogf("%s", cardFormatLogLine(s_event, mountedNow).c_str());
  return cardFormatBootLine(s_event.end, mountedNow);
}

}  // namespace nimbus::sys
