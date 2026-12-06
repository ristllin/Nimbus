#pragma once
// The card recovery of SPI-card boards (lane E2-Z57; the decision is nimbus/sys/card_recovery.h). Compiled in when the
// board's env sets NIMBUS_CARD_RECOVERY (platformio.ini [s3] card_recovery_flags: SPI-card envs only; an SDMMC board
// such as the Freenove never sets it). Everything here answers "off" without it.
#include <cstdint>

namespace nimbus::cardrec {

struct Counters {
  bool built = false;      // compiled into this image
  bool bus = false;        // the driver's SPIClass was captured at its init
  bool on = false;         // recovery turned on this boot
  bool disarmed = false;   // an attempt failed: no more attempts this boot
  uint32_t inits = 0, retries = 0, initFails = 0;
};

Counters counters();
bool on();

// The wrap's two data calls (src/sys/card_latch_wrap.cpp). `call` runs the driver's own read or write and returns
// whether it succeeded. Without NIMBUS_CARD_RECOVERY they only run it.
using Call = bool (*)(void* ctx);
bool write(Call call, void* ctx);
bool read(Call call, void* ctx, bool latchOpen);

// The owner's one notice per boot that recovery is on (PC-0564): due, then taken by the notice path.
bool noticeDue();
void noticeTaken();

#if defined(NIMBUS_CARD_RECOVERY) && defined(NIMBUS_TEST)
// FAULT sd wedge: after a write that returned OK, every read fails after `delayMs` without touching the bus, until a
// hand init has run. fromBoot keeps it set across a restart (RTC memory) so a boot meets it from its first write.
void setWedge(bool on, bool fromBoot, uint32_t delayMs);
bool wedgeActive();
#endif

#if defined(NIMBUS_CARD_RECOVERY)
void* driverSpi();   // SPIClass*, or nullptr before the driver's init
#endif

}  // namespace nimbus::cardrec
