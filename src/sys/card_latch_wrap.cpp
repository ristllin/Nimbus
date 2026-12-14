// The memory card's one gate (lane E2-Z10): FatFs reaches the card only through its five
// disk entry points, so the linker wraps them (platformio.ini sd_wrap_flags) and each
// passes nimbus::card::gate(). A closed latch answers at once without touching the bus
// (nimbus/sys/card_latch.h). Both card backends (SPI SD on the Solide board, SD_MMC on
// the Freenove board) and both engines come through here; the card is the only FATFS
// volume on the device (LittleFS does not use ff_diskio).
#include <Arduino.h>
#include <ff.h>
#include <diskio.h>

#include "nimbus/sys/card_latch.h"
#include "card_recovery_spi.h"   // E2-Z57: the card recovery of SPI-card boards
#if defined(NIMBUS_TEST)
#include "card_diag.h"   // E2-Z57: the boot's card calls, for the console (test images only)
#endif

extern "C" {
DSTATUS __real_ff_disk_initialize(BYTE pdrv);
DSTATUS __real_ff_disk_status(BYTE pdrv);
DRESULT __real_ff_disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count);
DRESULT __real_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count);
DRESULT __real_ff_disk_ioctl(BYTE pdrv, BYTE cmd, void* buff);
DSTATUS __wrap_ff_disk_initialize(BYTE pdrv);
DSTATUS __wrap_ff_disk_status(BYTE pdrv);
DRESULT __wrap_ff_disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count);
DRESULT __wrap_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count);
DRESULT __wrap_ff_disk_ioctl(BYTE pdrv, BYTE cmd, void* buff);
}

namespace {
uint32_t nowMs() { return millis(); }
void sleepMs(uint32_t ms) { delay(ms); }

template <class F>
bool run(F& f) {
  return nimbus::card::gate([](void* c) { return (*static_cast<F*>(c))(); }, &f, nowMs, sleepMs);
}

// E2-Z57: one call into the test image's diagnostic ring (0xEE: refused by a closed latch); nothing in a product image.
inline void note(char op, uint32_t sector, uint32_t count, bool ran, uint8_t res, uint32_t t0) {
#if defined(NIMBUS_TEST)
  nimbus::carddiag::record(op, sector, uint16_t(count), ran ? res : 0xEE, t0, millis() - t0);
#else
  (void)op, (void)sector, (void)count, (void)ran, (void)res, (void)t0;
#endif
}
}  // namespace

extern "C" DSTATUS __wrap_ff_disk_initialize(BYTE pdrv) {
  DSTATUS s = STA_NOINIT;
  auto f = [&] { s = __real_ff_disk_initialize(pdrv); return !(s & STA_NOINIT); };
  const uint32_t t0 = millis();
  const bool ran = run(f);
  note('I', 0, 0, ran, s, t0);
  return ran ? s : DSTATUS(STA_NOINIT);
}

extern "C" DSTATUS __wrap_ff_disk_status(BYTE pdrv) {
  DSTATUS s = STA_NOINIT;
  auto f = [&] { s = __real_ff_disk_status(pdrv); return !(s & STA_NOINIT); };
  const uint32_t t0 = millis();
  const bool ran = run(f);
  note('S', 0, 0, ran, s, t0);
  return ran ? s : DSTATUS(STA_NOINIT);
}

// E2-Z57: the data calls pass the card recovery (src/sys/card_recovery_spi.h): on an SPI-card board a read that fails
// right after a write gets one hand init and one retry, and once that worked every write is followed by a hand init.
// Without NIMBUS_CARD_RECOVERY the recovery only runs the call.
extern "C" DRESULT __wrap_ff_disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
  DRESULT r = RES_NOTRDY;
  auto call = [&] {
    r = __real_ff_disk_read(pdrv, buff, sector, count);
    return r == RES_OK;
  };
  auto f = [&] {
    return nimbus::cardrec::read([](void* c) { return (*static_cast<decltype(call)*>(c))(); }, &call,
                                 nimbus::card::usable());
  };
  const uint32_t t0 = millis();
  const bool ran = run(f);
  if (ran && r == RES_NOTRDY) r = RES_ERROR;   // a read the wedge seam failed never reached the driver
  note('R', sector, count, ran, r, t0);
  return ran ? r : RES_NOTRDY;
}

extern "C" DRESULT __wrap_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
  DRESULT r = RES_NOTRDY;
  auto call = [&] {
#if defined(NIMBUS_TEST)
    // E2-F1: the format's seam: the write of sector 0 (the partition table) fails without reaching the card.
    if (nimbus::carddiag::takeSector0Fail(uint32_t(sector), uint32_t(count))) {
      r = RES_ERROR;
      return false;
    }
#endif
    r = __real_ff_disk_write(pdrv, buff, sector, count);
    return r == RES_OK;
  };
  auto f = [&] { return nimbus::cardrec::write([](void* c) { return (*static_cast<decltype(call)*>(c))(); }, &call); };
  const uint32_t t0 = millis();
  const bool ran = run(f);
  note('W', sector, count, ran, r, t0);
  return ran ? r : RES_NOTRDY;
}

extern "C" DRESULT __wrap_ff_disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
  DRESULT r = RES_NOTRDY;
  // RES_PARERR is a command the driver does not support (FatFs asks CTRL_TRIM on every
  // delete, FF_USE_TRIM=1, and the SPI driver refuses it): the card answered, so it is no
  // failure of the card.
  auto f = [&] {
    r = __real_ff_disk_ioctl(pdrv, cmd, buff);
    return r == RES_OK || r == RES_PARERR;
  };
  const uint32_t t0 = millis();
  const bool ran = run(f);
  note('C', cmd, 0, ran, r, t0);
  return ran ? r : RES_NOTRDY;
}
