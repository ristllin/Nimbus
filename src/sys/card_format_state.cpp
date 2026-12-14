#include "card_format_state.h"

#include <esp_attr.h>

#include "agent_log.h"

namespace nimbus::sys {
namespace {
RTC_NOINIT_ATTR CardFormatRecord s_rec;
}  // namespace

void setCardFormatEnd(const CardFormatRun& run, uint32_t ms) {
  s_rec = cardFormatRecord(run, ms);
  if (cardFormatRestarts(run.end)) return;   // logged at the next boot, once the card's mount was tried
  s_rec.logged = 1;                          // a refusal: nothing written, no restart: logged now
  agent::alogf("card format: %s; nothing was written", cardFormatSlug(run.end));
}
CardFormatEnd lastCardFormatEnd() { return cardFormatEndOf(s_rec); }
uint8_t lastCardFormatTries() { return lastCardFormatEnd() == CardFormatEnd::None ? 0 : s_rec.tries; }
uint32_t lastCardFormatMs() { return lastCardFormatEnd() == CardFormatEnd::None ? 0 : s_rec.ms; }

const char* noteCardFormatAtBoot(bool mountedNow) {
  const CardFormatEnd e = lastCardFormatEnd();
  if (e == CardFormatEnd::None || s_rec.logged) return nullptr;   // once: the first boot after the format
  s_rec.logged = 1;
  // The filesystem's own code (FRESULT) is printed by the driver on the serial line only ("SD: f_mkfs failed
  // (FRESULT n)"); the driver returns no code to read here.
  agent::alogf("card format: %s after %u %s in %lu ms; the card %s this boot", cardFormatSlug(e),
               unsigned(s_rec.tries), s_rec.tries == 1 ? "try" : "tries", (unsigned long)s_rec.ms,
               mountedNow ? "mounted" : "did not mount");
  return cardFormatBootLine(e, mountedNow);
}

}  // namespace nimbus::sys
