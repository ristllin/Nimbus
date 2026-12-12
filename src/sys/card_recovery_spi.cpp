// The card recovery of SPI-card boards (lane E2-Z57). See card_recovery_spi.h and nimbus/sys/card_recovery.h.
#include "card_recovery_spi.h"

#include <mutex>

#include "nimbus/sys/card_latch.h"
#include "nimbus/sys/card_recovery.h"

#if defined(NIMBUS_CARD_RECOVERY)
#include <Arduino.h>
#include <SPI.h>
#include <esp_attr.h>
#include <sd_diskio.h>

#include "solide/boards/active_board.h"

// The framework's SD driver keeps its SPIClass to itself; the SPI-card envs wrap its init at link time
// (platformio.ini [s3] card_recovery_flags: -Wl,--wrap=_Z11sdcard_inithP8SPIClassi) to learn it and the drive number.
// No link error guards this: with --gc-sections a __real_ reference held only by a discarded section links fine, and
// a renamed sdcard_init would leave the wrap uncalled. tools/release_gate/check_card_recovery_wrap.py (build_all.sh
// and run_gate.py) checks the ELF: the wrap present and SD.begin calling it. That check is what catches it.
extern "C" uint8_t __real__Z11sdcard_inithP8SPIClassi(uint8_t cs, SPIClass* spi, int hz);
namespace {
SPIClass* s_spi = nullptr;
uint8_t s_pdrv = 0xFF;
}
extern "C" uint8_t __wrap__Z11sdcard_inithP8SPIClassi(uint8_t cs, SPIClass* spi, int hz) {
  s_spi = spi;
  s_pdrv = __real__Z11sdcard_inithP8SPIClassi(cs, spi, hz);
  return s_pdrv;
}
#endif

namespace nimbus::cardrec {
namespace {
std::mutex s_mx;
nimbus::card::Recovery s_rec;

#if defined(NIMBUS_CARD_RECOVERY)
// The hand init's bounds. The busy wait (a card still programming after a write) 150 ms; ACMD41, started after CMD0,
// 300 ms (the bench card was ready in 18 ms; the driver allows 1,000 ms at power-up, a card already powered needs far
// less; a card that needs longer is left as before the card recovery: its reads fail and the latch closes). The sums
// of failing calls in one task against the 8 s task watchdog: lanes/E2-Z57/PROGRESS.md, round five; the accepted
// worst case (every init at its full bounds three times in one pass) is 8,279 ms, over 8 s.
constexpr uint32_t kBusyBoundMs = 150;
constexpr uint32_t kAcmd41BoundMs = 300;

// The driver knows the card as SD or SDHC (not MMC, not released by SD.end()): only then a hand init.
bool cardIsSd() {
  if (s_pdrv == 0xFF) return false;
  const sdcard_type_t t = sdcard_type(s_pdrv);
  return t == CARD_SD || t == CARD_SDHC;
}

#if defined(NIMBUS_TEST)
constexpr uint32_t kWedgeMagic = 0x57454447;   // "WEDG": FAULT sd wedge held from boot
RTC_NOINIT_ATTR uint32_t s_wedgeBoot;
RTC_NOINIT_ATTR uint32_t s_wedgeBootMs;
nimbus::card::WedgeSeam s_wedge;
uint32_t s_wedgeMs = 50;
bool s_wedgeLoaded = false;
void loadWedge() {
  if (s_wedgeLoaded) return;
  s_wedgeLoaded = true;
  if (s_wedgeBoot == kWedgeMagic) {
    s_wedge.set(true);
    s_wedgeMs = s_wedgeBootMs <= 2000 ? s_wedgeBootMs : 50;
  }
}
#endif

uint8_t crc7(const uint8_t* d, int n) {
  uint8_t crc = 0;
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int k = 0; k < 8; k++) {
      crc <<= 1;
      if ((b ^ crc) & 0x80) crc ^= 0x09;
      b <<= 1;
    }
  }
  return crc & 0x7F;
}

uint8_t xfer(uint8_t b) { return s_spi->transfer(b); }

uint8_t command(uint8_t cmd, uint32_t arg) {
  uint8_t p[6] = {uint8_t(0x40 | cmd), uint8_t(arg >> 24), uint8_t(arg >> 16), uint8_t(arg >> 8), uint8_t(arg), 0};
  p[5] = uint8_t(crc7(p, 5) << 1 | 1);
  for (uint8_t b : p) xfer(b);
  uint8_t r = 0xFF;
  for (int i = 0; i < 16 && r == 0xFF; i++) r = xfer(0xFF);
  return r;
}

// The card initialized again on the driver's own SPIClass and lock (beginTransaction holds the same SPI bus lock the
// driver's AcquireSPI takes), at 400 kHz: chip select high and 80 clocks, a wait for a card still busy after a
// multi-block write, CMD0, CMD8, CMD55+ACMD41 until ready, CMD59 (CRC on, as the driver set it). The driver's own
// state (card type, frequency, CRC use) is left as it is. Bounded by kBusyBoundMs and kAcmd41BoundMs. Under the bus
// lock it asks the driver again: a card released meanwhile (SD.end() by another task) gets no command. True: the card
// is ready again.
bool handInit() {
#if defined(NIMBUS_TEST)
  s_wedge.handInit();
#endif
  if (!s_spi) return false;
  const int cs = solide::activeBoard().sd.cs;
  s_spi->beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  if (!cardIsSd()) {
    s_spi->endTransaction();
    return false;
  }
  const uint32_t t0 = millis();
  digitalWrite(cs, HIGH);
  for (int i = 0; i < 10; i++) xfer(0xFF);
  digitalWrite(cs, LOW);
  uint8_t idle = 0;
  while (idle != 0xFF && millis() - t0 < kBusyBoundMs) idle = xfer(0xFF);   // still programming: MISO low
  const uint8_t r0 = command(0, 0);
  const uint32_t t41 = millis();
  command(8, 0x1AA);
  for (int i = 0; i < 4; i++) xfer(0xFF);
  uint8_t r41 = 0xFF;
  do {
    command(55, 0);
    r41 = command(41, 0x40000000);
  } while (r41 == 0x01 && millis() - t41 < kAcmd41BoundMs);
  command(59, 1);
  digitalWrite(cs, HIGH);
  xfer(0xFF);
  s_spi->endTransaction();
  return r0 == 0x01 && r41 == 0x00;
}
#endif
}  // namespace

Counters counters() {
  std::lock_guard<std::mutex> lk(s_mx);
  Counters c;
#if defined(NIMBUS_CARD_RECOVERY)
  c.built = true;
  c.bus = s_spi != nullptr;
#endif
  c.on = s_rec.on();
  c.disarmed = s_rec.disarmed();
  c.inits = s_rec.inits();
  c.retries = s_rec.retries();
  c.initFails = s_rec.initFails();
  return c;
}

bool on() {
  std::lock_guard<std::mutex> lk(s_mx);
  return s_rec.on();
}

bool write(Call callFn, void* ctx) {
  auto call = [&] { return callFn(ctx); };
#if defined(NIMBUS_CARD_RECOVERY)
  std::lock_guard<std::mutex> lk(s_mx);
#if defined(NIMBUS_TEST)
  loadWedge();
  auto seamCall = [&] {
    const bool ok = call();
    s_wedge.afterWrite(ok);
    return ok;
  };
  return nimbus::card::writeThrough(s_rec, seamCall, handInit, cardIsSd());
#else
  return nimbus::card::writeThrough(s_rec, call, handInit, cardIsSd());
#endif
#else
  return call();
#endif
}

bool read(Call callFn, void* ctx, bool latchOpen) {
  auto call = [&] { return callFn(ctx); };
#if defined(NIMBUS_CARD_RECOVERY)
  std::lock_guard<std::mutex> lk(s_mx);
#if defined(NIMBUS_TEST)
  loadWedge();
  auto seamCall = [&] {
    if (s_wedge.readFails()) {   // the imitated card: no data after a write until the hand init
      delay(s_wedgeMs);
      return false;
    }
    return call();
  };
  const bool ok = nimbus::card::readThrough(s_rec, seamCall, handInit, latchOpen, cardIsSd());
#else
  const bool ok = nimbus::card::readThrough(s_rec, call, handInit, latchOpen, cardIsSd());
#endif
  return ok;
#else
  (void)latchOpen;
  return call();
#endif
}

bool noticeDue() {
  std::lock_guard<std::mutex> lk(s_mx);
  return s_rec.noticeDue();
}
void noticeTaken() {
  std::lock_guard<std::mutex> lk(s_mx);
  s_rec.noticeTaken();
}

#if defined(NIMBUS_CARD_RECOVERY) && defined(NIMBUS_TEST)
void setWedge(bool on, bool fromBoot, uint32_t delayMs) {
  std::lock_guard<std::mutex> lk(s_mx);
  s_wedgeLoaded = true;
  s_wedge.set(on);
  s_wedgeMs = delayMs ? delayMs : 50;
  s_wedgeBoot = on && fromBoot ? kWedgeMagic : 0;
  s_wedgeBootMs = s_wedgeMs;
}
bool wedgeActive() {
  std::lock_guard<std::mutex> lk(s_mx);
  loadWedge();
  return s_wedge.active();
}
#endif

#if defined(NIMBUS_CARD_RECOVERY)
void* driverSpi() { return s_spi; }
#endif

}  // namespace nimbus::cardrec
