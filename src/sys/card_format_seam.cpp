// Lane R522: the Format card's test seam (card_format_seam.h). In a product image this file compiles to nothing.
#include "card_format_seam.h"

#if defined(NIMBUS_TEST)
#include <atomic>
#include <cstdlib>

#include <diskio.h>
#include <esp_heap_caps.h>
#include <ff.h>

#if defined(NIMBUS_CARD_FORMAT_SEAM)
extern "C" DRESULT __real_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count);
#endif

namespace nimbus::carddiag {
namespace {
std::atomic<uint8_t> s_sector0{0};   // Sector0Fail, as its number

DRESULT writeThrough(const BYTE* buf, LBA_t sector) {
#if defined(NIMBUS_CARD_FORMAT_SEAM)
  return __real_ff_disk_write(0, buf, sector, 1);   // past the seam: this verb sets the table up for it
#else
  return ff_disk_write(0, buf, sector, 1);
#endif
}
uint32_t le32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
}  // namespace

void setSector0Fail(Sector0Fail m) { s_sector0.store(uint8_t(m)); }
Sector0Fail sector0Fail() { return Sector0Fail(s_sector0.load()); }
bool takeSector0Fail(uint32_t sector, uint32_t count) {
  if (sector != 0 || count == 0) return false;
  uint8_t m = s_sector0.load();
  if (m == uint8_t(Sector0Fail::Always)) return true;
  return m == uint8_t(Sector0Fail::Once) && s_sector0.compare_exchange_strong(m, uint8_t(Sector0Fail::Off));
}

bool handleMbrStart(const String& line) {
  if (!line.startsWith("CARDMBRSTART ")) return false;
  uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
  if (!buf) {
    Serial.println("CARDMBRSTART no memory");
    return true;
  }
  const uint32_t want = strtoul(line.substring(13).c_str(), nullptr, 0);
  if (ff_disk_read(0, buf, 0, 1) != RES_OK || buf[510] != 0x55 || buf[511] != 0xAA) {
    Serial.println("CARDMBRSTART no partition table in sector 0");
    free(buf);
    return true;
  }
  const uint32_t old = le32(buf + 0x1C6);
  for (int k = 0; k < 4; k++) buf[0x1C6 + k] = uint8_t(want >> (8 * k));
  const DRESULT w = writeThrough(buf, 0);
  free(buf);
  Serial.printf("CARDMBRSTART old=%lu new=%lu write=%u\n", (unsigned long)old, (unsigned long)want, unsigned(w));
  return true;
}

}  // namespace nimbus::carddiag

#if defined(NIMBUS_CARD_FORMAT_SEAM)
// Every FatFs write passes here in the seam's images (the link flag in platformio.ini, test envs only).
extern "C" DRESULT __wrap_ff_disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
  if (nimbus::carddiag::takeSector0Fail(uint32_t(sector), uint32_t(count))) return RES_ERROR;
  return __real_ff_disk_write(pdrv, buff, sector, count);
}
#endif
#endif  // NIMBUS_TEST
