#include "card_format_state.h"

#include <esp_attr.h>

#include "agent_log.h"

namespace nimbus::sys {
namespace {
RTC_NOINIT_ATTR CardFormatRecord s_rec;   // only between a format's restart and the next boot
CardFormatEvent s_event;                  // this boot's event (RAM: gone at the next restart)
}  // namespace

void setCardFormatEnd(const CardFormatRun& run, uint32_t ms) { s_rec = cardFormatRecord(run, ms); }

void noteCardFormatRefusal(CardFormatEnd e) {
  s_event = cardFormatRefusalEvent(e);
  agent::alogf("%s", cardFormatLogLine(s_event, true).c_str());
}

CardFormatEvent cardFormatEvent() { return s_event; }

const char* noteCardFormatAtBoot(bool mountedNow) {
  s_event = takeCardFormatRecord(s_rec);
  if (s_event.end == CardFormatEnd::None) return nullptr;
  agent::alogf("%s", cardFormatLogLine(s_event, mountedNow).c_str());
  return cardFormatBootLine(s_event.end, mountedNow);
}

}  // namespace nimbus::sys
