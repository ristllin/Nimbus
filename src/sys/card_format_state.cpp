#include "card_format_state.h"

#include <esp_attr.h>

#include <atomic>

#include "agent_log.h"

namespace nimbus::sys {
namespace {
RTC_NOINIT_ATTR CardFormatRecord s_rec;   // only between a format's restart and the next boot
CardFormatEvent s_event;                  // this boot's event (RAM: gone at the next restart)
uint32_t s_cardSeen = 0;                  // the card's remounts when the event was taken
// R522: engine 2 counts the card latch's remounts and reopenings; this line has no latch, so the store's own remount
// (Rescan SD after a lost card) counts here. A remount since the event: the note was about another card state.
std::atomic<uint32_t> s_remounts{0};   // the web task (Rescan SD) writes it, the web task and the loop read it
uint32_t cardSeen() { return s_remounts.load(); }
}  // namespace

void noteCardRemounted() { ++s_remounts; }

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
