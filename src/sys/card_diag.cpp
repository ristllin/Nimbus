// Lane E2-Z57: the card's diagnostic ring and console ops. NIMBUS_TEST builds only: in a product image this file
// compiles to nothing (the whole body is inside the guard) and the latch wrap records nothing.
#include "card_diag.h"

#if defined(NIMBUS_TEST)
#include <SD.h>
#include <SPI.h>
#include <esp_system.h>
#include <ff.h>
#include <diskio.h>
#include <sys/stat.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#include <esp_heap_caps.h>

#include "nimbus/sys/card_latch.h"
#include "solide/boards/active_board.h"
#include "solide/storage.h"

extern "C" DRESULT __real_ff_disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count);
extern "C" DRESULT __real_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count);
extern "C" uint8_t _rtc_noinit_start;
extern "C" uint8_t _rtc_noinit_end;

#include "card_recovery_spi.h"   // the driver's SPIClass, captured by the card recovery (SPI-card envs)

namespace nimbus::carddiag {
namespace {

struct Call {
  uint32_t t0, ms, sector;
  uint16_t count;
  char op;
  uint8_t res;
};
constexpr size_t kFirst = 64;   // the boot's first calls
constexpr size_t kLast = 32;    // and the latest ones, rolling
std::atomic<uint32_t> s_total{0};

// E2-Z62: the ring lives in PSRAM (else the heap), made at the first recorded call, so a test image's static DRAM
// stays at its baseline (the two arrays and the ops' block buffers were 4.2 KB of .bss). One block: the boot's
// first kFirst calls, then the rolling kLast. Null when no memory could be had: then nothing is recorded.
Call* ringCalls() {
  static std::atomic<Call*> made{nullptr};
  Call* r = made.load(std::memory_order_acquire);
  if (r) return r;
  Call* n = static_cast<Call*>(heap_caps_calloc(kFirst + kLast, sizeof(Call), MALLOC_CAP_SPIRAM));
  if (!n) n = static_cast<Call*>(std::calloc(kFirst + kLast, sizeof(Call)));
  if (!n) return nullptr;
  Call* none = nullptr;
  if (made.compare_exchange_strong(none, n, std::memory_order_acq_rel)) return n;
  std::free(n);   // another task made it first
  return none;
}

// One 512 B block buffer per use, from the heap (never static: see ringCalls).
std::unique_ptr<uint8_t[]> blockBuf(size_t blocks = 1) {
  return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[512 * blocks]());
}

void printCall(size_t i, const Call& c) {
  Serial.printf("CARDRING %u t=%lu op=%c sec=%lu n=%u res=%u ms=%lu\n", unsigned(i), (unsigned long)c.t0, c.op,
                (unsigned long)c.sector, unsigned(c.count), unsigned(c.res), (unsigned long)c.ms);
}

const char* resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_USB: return "usb";
    default: return "other";
  }
}

std::atomic<uint8_t> s_sector0{0};   // E2-F1: Sector0Fail, as its number
}  // namespace

void setSector0Fail(Sector0Fail m) { s_sector0.store(uint8_t(m)); }
Sector0Fail sector0Fail() { return Sector0Fail(s_sector0.load()); }
bool takeSector0Fail(uint32_t sector, uint32_t count) {
  if (sector != 0 || count == 0) return false;
  uint8_t m = s_sector0.load();
  if (m == uint8_t(Sector0Fail::Always)) return true;
  return m == uint8_t(Sector0Fail::Once) && s_sector0.compare_exchange_strong(m, uint8_t(Sector0Fail::Off));
}

namespace {
void ring(const String& arg) {
  const nimbus::card::CardLatch l = nimbus::card::snapshot();
  const uint32_t total = s_total.load();
  Serial.printf("CARDRING reset=%s total=%lu state=%s answered=%d closures=%lu\n", resetName(esp_reset_reason()),
                (unsigned long)total, nimbus::card::stateName(), int(l.answered()), (unsigned long)l.closures());
  const Call* calls = ringCalls();
  if (!calls) {
    Serial.println("CARDRING none: no memory for the ring");
  } else if (arg == "last") {
    const uint32_t n = total < kLast ? total : kLast;
    for (uint32_t k = 0; k < n; k++) printCall(total - n + k, calls[kFirst + (total - n + k) % kLast]);
  } else {
    for (uint32_t i = 0; i < total && i < kFirst; i++) printCall(i, calls[i]);
  }
  Serial.println("CARDRING end");
}

uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// A raw read of one sector through the driver, around the latch (it neither asks nor feeds it).
void raw(const String& arg) {
  const std::unique_ptr<uint8_t[]> hold = blockBuf();
  if (!hold) { Serial.println("CARDRAW no memory"); return; }
  uint8_t* const buf = hold.get();
  const uint32_t sector = strtoul(arg.c_str(), nullptr, 0);
  const uint32_t t0 = millis();
  const DRESULT r = __real_ff_disk_read(0, buf, sector, 1);
  const uint32_t ms = millis() - t0;
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", buf[i]);
  Serial.printf("CARDRAW sec=%lu res=%d ms=%lu sig=%02x%02x head=%s\n", (unsigned long)sector, int(r), (unsigned long)ms,
                buf[510], buf[511], hex);
  if (r != RES_OK) return;
  // The boot record's fields (FAT32), or the MBR's first partition, or the FSINFO sector's own fields.
  Serial.printf("CARDRAW mbr_p1_lba=%lu vbr_spc=%u rsvd=%u nfats=%u fatsz32=%lu rootclus=%lu fsinfo=%u\n",
                (unsigned long)le32(buf + 0x1C6), buf[13], le16(buf + 14), buf[16], (unsigned long)le32(buf + 36),
                (unsigned long)le32(buf + 44), le16(buf + 48));
  Serial.printf("CARDRAW fsinfo_lead=%08lx struct=%08lx free=%lu next=%lu trail=%08lx\n", (unsigned long)le32(buf),
                (unsigned long)le32(buf + 484), (unsigned long)le32(buf + 488), (unsigned long)le32(buf + 492),
                (unsigned long)le32(buf + 508));
}

// FatFs as memory's start uses it: the free-space call, the log folder, an append to the durable log.
void fsCheck() {
  FATFS* fs = nullptr;
  DWORD fre = 0;
  uint32_t t0 = millis();
  const FRESULT fr = f_getfree("0:", &fre, &fs);
  Serial.printf("CARDFS getfree res=%d ms=%lu free_clusters=%lu csize=%u\n", int(fr), (unsigned long)(millis() - t0),
                (unsigned long)fre, fs ? unsigned(fs->csize) : 0u);
  struct stat st;
  t0 = millis();
  const int sr = stat("/sd/log", &st);
  Serial.printf("CARDFS stat /sd/log res=%d errno=%d ms=%lu\n", sr, sr ? errno : 0, (unsigned long)(millis() - t0));
  t0 = millis();
  FILE* f = fopen("/sd/log/nimbus.log", "a");
  const uint32_t openMs = millis() - t0;
  int w = -1, c = -1;
  if (f) {
    w = fputs("E2-Z57 card check append\n", f);
    c = fclose(f);
  }
  Serial.printf("CARDFS append open=%d errno=%d openMs=%lu write=%d close=%d allMs=%lu\n", f ? 1 : 0, f ? 0 : errno,
                (unsigned long)openMs, w, c, (unsigned long)(millis() - t0));
}

SPIClass& bus() {
  static SPIClass s(FSPI);
  return s;
}

uint8_t xfer(uint8_t b) { return bus().transfer(b); }

// One SPI command frame; the first response byte that is not 0xFF, within 16 tries.
uint8_t command(uint8_t cmd, uint32_t arg, uint8_t crc) {
  xfer(0x40 | cmd);
  for (int s = 24; s >= 0; s -= 8) xfer(uint8_t(arg >> s));
  xfer(crc);
  uint8_t r = 0xFF;
  for (int i = 0; i < 16 && r == 0xFF; i++) r = xfer(0xFF);
  return r;
}

// What an interrupted transfer needs: chip select high and 80 clocks, stop-transmission, go-idle (SPI mode, 400 kHz).
void spiReset() {
  const auto& sd = solide::activeBoard().sd;
  solide::storage::end();
  SD.end();
  bus().begin(sd.sck, sd.miso, sd.mosi, sd.cs);
  pinMode(sd.cs, OUTPUT);
  bus().beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  digitalWrite(sd.cs, HIGH);
  for (int i = 0; i < 10; i++) xfer(0xFF);
  digitalWrite(sd.cs, LOW);
  const uint8_t r12 = command(12, 0, 0x61);
  uint8_t busy = 0;
  for (int i = 0; i < 2000 && busy != 0xFF; i++) busy = xfer(0xFF);   // a card still busy holds MISO low
  const uint8_t r0 = command(0, 0, 0x95);
  digitalWrite(sd.cs, HIGH);
  xfer(0xFF);
  bus().endTransaction();
  Serial.printf("CARDSPIRESET cmd12=%02x busy_end=%02x cmd0=%02x\n", r12, busy, r0);
}

// The card's own answers to the init sequence, by hand at 400 kHz (no driver state): CMD0, CMD8, CMD55+ACMD41 until
// ready, CMD58 (OCR). Then a single-block read of `sector` (CMD17) with the data token it gave or 0xFF.
void manualInit(const String& arg) {
  const uint32_t sector = strtoul(arg.c_str(), nullptr, 0);
  const auto& sd = solide::activeBoard().sd;
  solide::storage::end();
  SD.end();
  bus().begin(sd.sck, sd.miso, sd.mosi, sd.cs);
  pinMode(sd.cs, OUTPUT);
  bus().beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  digitalWrite(sd.cs, HIGH);
  for (int i = 0; i < 20; i++) xfer(0xFF);
  digitalWrite(sd.cs, LOW);
  const uint8_t r0 = command(0, 0, 0x95);
  const uint8_t r8 = command(8, 0x1AA, 0x87);
  uint8_t r8b[4];
  for (int i = 0; i < 4; i++) r8b[i] = xfer(0xFF);
  uint8_t r41 = 0xFF;
  const uint32_t t0 = millis();
  int tries = 0;
  do {
    command(55, 0, 0x65);
    r41 = command(41, 0x40000000, 0x77);
    tries++;
  } while (r41 == 0x01 && millis() - t0 < 1500);
  const uint8_t r58 = command(58, 0, 0xFD);
  uint8_t ocr[4];
  for (int i = 0; i < 4; i++) ocr[i] = xfer(0xFF);
  const uint8_t r17 = command(17, sector, 0xFF);
  uint8_t tok = 0xFF;
  const uint32_t t1 = millis();
  while (tok == 0xFF && millis() - t1 < 500) tok = xfer(0xFF);
  const uint32_t tokMs = millis() - t1;
  for (int i = 0; i < 514 && tok == 0xFE; i++) xfer(0xFF);   // the block and its CRC, discarded
  digitalWrite(sd.cs, HIGH);
  xfer(0xFF);
  bus().endTransaction();
  Serial.printf("CARDMANUAL cmd0=%02x cmd8=%02x/%02x%02x%02x%02x acmd41=%02x tries=%d ms=%lu cmd58=%02x ocr=%02x%02x%02x%02x "
                "cmd17=%02x token=%02x tokMs=%lu\n", r0, r8, r8b[0], r8b[1], r8b[2], r8b[3], r41, tries,
                (unsigned long)(millis() - t0), r58, ocr[0], ocr[1], ocr[2], ocr[3], r17, tok, (unsigned long)tokMs);
}

// One block in (CMD17), into buf; the data token, or 0xFF on a timeout of 500 ms.
uint8_t blockRead(uint32_t sector, uint8_t* buf, uint8_t& r1, uint32_t& ms) {
  r1 = command(17, sector, 0xFF);
  uint8_t tok = 0xFF;
  const uint32_t t1 = millis();
  while (tok == 0xFF && millis() - t1 < 500) tok = xfer(0xFF);
  ms = millis() - t1;
  if (tok == 0xFE) {
    for (int i = 0; i < 512; i++) buf[i] = xfer(0xFF);
    xfer(0xFF);
    xfer(0xFF);
  }
  return tok;
}

// One block out (CMD24) with the start token, the data, a dummy CRC; the data response and the busy time.
void blockWrite(uint32_t sector, const uint8_t* buf, uint8_t& r1, uint8_t& resp, uint32_t& busyMs) {
  r1 = command(24, sector, 0xFF);
  xfer(0xFF);
  xfer(0xFE);
  for (int i = 0; i < 512; i++) xfer(buf[i]);
  xfer(0xFF);
  xfer(0xFF);
  resp = xfer(0xFF);
  const uint32_t t0 = millis();
  uint8_t b = 0;
  while (b != 0xFF && millis() - t0 < 1000) b = xfer(0xFF);
  busyMs = millis() - t0;
}

// CMD0, CMD8, ACMD41 until ready: the card in its transfer state again (CS low on return). The ACMD41 reply.
uint8_t handInit() {
  const auto& sd = solide::activeBoard().sd;
  digitalWrite(sd.cs, HIGH);
  for (int i = 0; i < 20; i++) xfer(0xFF);
  digitalWrite(sd.cs, LOW);
  command(0, 0, 0x95);
  command(8, 0x1AA, 0x87);
  for (int i = 0; i < 4; i++) xfer(0xFF);
  uint8_t r41 = 0xFF;
  const uint32_t t0 = millis();
  do {
    command(55, 0, 0x65);
    r41 = command(41, 0x40000000, 0x77);
  } while (r41 == 0x01 && millis() - t0 < 1500);
  return r41;
}

// Does a write land? On a block outside the used area: read it, write a pattern, init again, read it back, put the
// first bytes back, init again, read back. The card is left as it was found.
void pattern(const String& arg) {
  const std::unique_ptr<uint8_t[]> hold = blockBuf(3);
  if (!hold) { Serial.println("CARDPATTERN no memory"); return; }
  uint8_t* const orig = hold.get();
  uint8_t* const pat = orig + 512;
  uint8_t* const back = orig + 1024;
  const uint32_t sector = strtoul(arg.c_str(), nullptr, 0);
  const auto& sd = solide::activeBoard().sd;
  solide::storage::end();
  SD.end();
  bus().begin(sd.sck, sd.miso, sd.mosi, sd.cs);
  pinMode(sd.cs, OUTPUT);
  bus().beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  uint8_t r1, resp;
  uint32_t ms, busy;
  const uint8_t a41 = handInit();
  const uint8_t t1 = blockRead(sector, orig, r1, ms);
  for (int i = 0; i < 512; i++) pat[i] = uint8_t(0xA5 ^ i);
  uint8_t w1 = 0, b1 = 0, w2 = 0, b2 = 0;
  bool same1 = false, same2 = false;
  uint32_t busy1 = 0, busy2 = 0;
  if (t1 == 0xFE) {
    blockWrite(sector, pat, w1, resp, busy1);
    b1 = resp;
    handInit();
    const uint8_t t2 = blockRead(sector, back, r1, ms);
    same1 = t2 == 0xFE && memcmp(back, pat, 512) == 0;
    handInit();
    blockWrite(sector, orig, w2, resp, busy2);
    b2 = resp;
    handInit();
    const uint8_t t3 = blockRead(sector, back, r1, ms);
    same2 = t3 == 0xFE && memcmp(back, orig, 512) == 0;
  }
  digitalWrite(sd.cs, HIGH);
  xfer(0xFF);
  bus().endTransaction();
  Serial.printf("CARDPATTERN sec=%lu acmd41=%02x read=%02x write1=%02x/%02x/%lums landed=%d restore=%02x/%02x/%lums "
                "restored=%d\n", (unsigned long)sector, a41, t1, w1, b1, (unsigned long)busy1, int(same1), w2, b2,
                (unsigned long)busy2, int(same2));
}

// The card by hand, start to end: init, read a block, write the same bytes back, status, read again (twice).
void manualRw(const String& arg) {
  const std::unique_ptr<uint8_t[]> hold = blockBuf();
  if (!hold) { Serial.println("CARDRW no memory"); return; }
  uint8_t* const buf = hold.get();
  const uint32_t sector = strtoul(arg.c_str(), nullptr, 0);
  const auto& sd = solide::activeBoard().sd;
  solide::storage::end();
  SD.end();
  bus().begin(sd.sck, sd.miso, sd.mosi, sd.cs);
  pinMode(sd.cs, OUTPUT);
  bus().beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  digitalWrite(sd.cs, HIGH);
  for (int i = 0; i < 20; i++) xfer(0xFF);
  digitalWrite(sd.cs, LOW);
  const uint8_t r0 = command(0, 0, 0x95);
  command(8, 0x1AA, 0x87);
  for (int i = 0; i < 4; i++) xfer(0xFF);
  uint8_t r41 = 0xFF;
  const uint32_t t0 = millis();
  do {
    command(55, 0, 0x65);
    r41 = command(41, 0x40000000, 0x77);
  } while (r41 == 0x01 && millis() - t0 < 1500);
  uint8_t r1a, r1w, wr, r13, r1b, r1c;
  uint32_t msa, busy, msb, msc;
  const uint8_t ta = blockRead(sector, buf, r1a, msa);
  if (ta != 0xFE) {
    Serial.printf("CARDRW sec=%lu cmd0=%02x acmd41=%02x read1 cmd17=%02x token=%02x: no write\n", (unsigned long)sector,
                  r0, r41, r1a, ta);
  } else {
    blockWrite(sector, buf, r1w, wr, busy);
    r13 = command(13, 0, 0x0D);
    const uint8_t r13b = xfer(0xFF);
    const uint8_t tb = blockRead(sector, buf, r1b, msb);
    const uint8_t tc = blockRead(sector, buf, r1c, msc);
    Serial.printf("CARDRW sec=%lu cmd0=%02x acmd41=%02x read1=%02x/%02x write cmd24=%02x resp=%02x busyMs=%lu "
                  "cmd13=%02x/%02x read2=%02x/%02x/%lums read3=%02x/%02x/%lums\n", (unsigned long)sector, r0, r41, r1a, ta,
                  r1w, wr, (unsigned long)busy, r13, r13b, r1b, tb, (unsigned long)msb, r1c, tc, (unsigned long)msc);
  }
  digitalWrite(sd.cs, HIGH);
  xfer(0xFF);
  bus().endTransaction();
}

void rtcClear() {
  const size_t n = size_t(&_rtc_noinit_end - &_rtc_noinit_start);
  memset(&_rtc_noinit_start, 0, n);
  Serial.printf("RTCCLEAR bytes=%u restarting\n", unsigned(n));
  Serial.flush();
  delay(200);
  esp_restart();
}

String argOf(const String& line, size_t at) {
  String a = line.length() > at ? line.substring(at) : String();
  a.trim();
  return a;
}

// ---- the card's identity on the driver's own bus (SPI-card envs) ---------------------------------------------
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

SPIClass* driverBus() {
#if defined(NIMBUS_CARD_RECOVERY)
  return static_cast<SPIClass*>(nimbus::cardrec::driverSpi());
#else
  return nullptr;
#endif
}

uint8_t dx(uint8_t b) { return driverBus()->transfer(b); }

uint8_t dcmd(uint8_t cmd, uint32_t arg) {
  uint8_t p[6] = {uint8_t(0x40 | cmd), uint8_t(arg >> 24), uint8_t(arg >> 16), uint8_t(arg >> 8), uint8_t(arg), 0};
  p[5] = uint8_t(crc7(p, 5) << 1 | 1);
  for (uint8_t b : p) dx(b);
  uint8_t r = 0xFF;
  for (int i = 0; i < 16 && r == 0xFF; i++) r = dx(0xFF);
  return r;
}

// Reads a data block after a command that sends one (CID, CSD, SD status): the token, then n bytes and the CRC.
bool dblock(uint8_t* out, int n) {
  uint8_t tok = 0xFF;
  const uint32_t t0 = millis();
  while (tok == 0xFF && millis() - t0 < 300) tok = dx(0xFF);
  if (tok != 0xFE) return false;
  for (int i = 0; i < n; i++) out[i] = dx(0xFF);
  dx(0xFF);
  dx(0xFF);
  return true;
}

// The card's identity: CID (CMD10), CSD (CMD9), SD status (ACMD13: the speed class), on the driver's bus at 400 kHz.
void identity() {
  SPIClass* bus = driverBus();
  if (!bus) { Serial.println("CARDID no driver bus"); return; }
  const int cs = solide::activeBoard().sd.cs;
  uint8_t cid[16] = {}, csd[16] = {}, sst[64] = {};
  bus->beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
  digitalWrite(cs, LOW);
  const uint8_t r10 = dcmd(10, 0);
  const bool okCid = r10 == 0 && dblock(cid, 16);
  const uint8_t r9 = dcmd(9, 0);
  const bool okCsd = r9 == 0 && dblock(csd, 16);
  dcmd(55, 0);
  const uint8_t r13 = dcmd(13, 0);
  dx(0xFF);   // the second byte of R2
  const bool okSst = r13 == 0 && dblock(sst, 64);
  digitalWrite(cs, HIGH);
  dx(0xFF);
  bus->endTransaction();
  char hex[33];
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", cid[i]);
  Serial.printf("CARDID cid ok=%d raw=%s\n", int(okCid), hex);
  if (okCid) {
    const uint16_t mdt = uint16_t((cid[13] & 0x0F) << 8 | cid[14]);
    const uint32_t psn = uint32_t(cid[9]) << 24 | uint32_t(cid[10]) << 16 | uint32_t(cid[11]) << 8 | cid[12];
    Serial.printf("CARDID mid=0x%02x oid=%c%c pnm=%c%c%c%c%c prv=%u.%u psn_last4=%04lu mdt=%u-%02u\n", cid[0], cid[1],
                  cid[2], cid[3], cid[4], cid[5], cid[6], cid[7], cid[8] >> 4, cid[8] & 0x0F,
                  (unsigned long)(psn % 10000), 2000 + (mdt >> 4), mdt & 0x0F);
  }
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", csd[i]);
  Serial.printf("CARDID csd ok=%d raw=%s\n", int(okCsd), hex);
  if (okCsd) {
    const uint32_t csize = uint32_t(csd[7] & 0x3F) << 16 | uint32_t(csd[8]) << 8 | csd[9];
    Serial.printf("CARDID csd_ver=%u tran_speed=0x%02x c_size=%lu capacity_mb=%lu\n", csd[0] >> 6, csd[3],
                  (unsigned long)csize, (unsigned long)((csize + 1) / 2));
  }
  Serial.printf("CARDID sdstatus ok=%d speed_class=%u uhs_grade=%u video_class=%u app_class=%u\n", int(okSst), sst[8],
                sst[14] >> 4, sst[15], sst[21] & 0x0F);
}

}  // namespace

void record(char op, uint32_t sector, uint16_t count, uint8_t res, uint32_t t0, uint32_t ms) {
  Call* const calls = ringCalls();
  if (!calls) return;
  const uint32_t i = s_total.fetch_add(1);
  const Call c{t0, ms, sector, count, op, res};
  if (i < kFirst) calls[i] = c;
  calls[kFirst + i % kLast] = c;
}

// E2-F1: CARDMBRSTART <lba>: the first partition's start in sector 0 set to <lba> (read, patch offset 0x1C6, write,
// around the latch), so a format whose last write (sector 0) then fails leaves the old table pointing at a sector the
// format overwrote (the bench's case of ruling 207: the table at 64, the new boot sector at 63). Prints old and new.
void mbrStart(const String& arg) {
  const std::unique_ptr<uint8_t[]> hold = blockBuf();
  if (!hold) { Serial.println("CARDMBRSTART no memory"); return; }
  uint8_t* const buf = hold.get();
  const uint32_t want = strtoul(arg.c_str(), nullptr, 0);
  if (__real_ff_disk_read(0, buf, 0, 1) != RES_OK || buf[510] != 0x55 || buf[511] != 0xAA) {
    Serial.println("CARDMBRSTART no partition table in sector 0");
    return;
  }
  const uint32_t old = le32(buf + 0x1C6);
  for (int k = 0; k < 4; k++) buf[0x1C6 + k] = uint8_t(want >> (8 * k));
  const DRESULT w = __real_ff_disk_write(0, buf, 0, 1);
  Serial.printf("CARDMBRSTART old=%lu new=%lu write=%u\n", (unsigned long)old, (unsigned long)want, unsigned(w));
}

bool handle(const String& line) {
  if (line.startsWith("CARDMBRSTART ")) { mbrStart(argOf(line, 13)); return true; }
  if (line.startsWith("CARDRING?")) { ring(argOf(line, 9)); return true; }
  if (line.startsWith("CARDRAW ")) { raw(argOf(line, 8)); return true; }
  if (line == "CARDFS?") { fsCheck(); return true; }
  if (line == "CARDSPIRESET") { spiReset(); return true; }
  if (line.startsWith("CARDMANUAL")) { manualInit(argOf(line, 10)); return true; }
  if (line.startsWith("CARDRW")) { manualRw(argOf(line, 6)); return true; }
  if (line.startsWith("CARDPATTERN")) { pattern(argOf(line, 11)); return true; }
  if (line == "CARDLATCH reset") {
    nimbus::card::resetForTest();
    Serial.printf("CARDLATCH state=%s\n", nimbus::card::stateName());
    return true;
  }
  if (line == "RTCCLEAR") { rtcClear(); return true; }
  if (line == "CARDID?") { identity(); return true; }
  return false;
}

}  // namespace nimbus::carddiag
#endif
