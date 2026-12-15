#pragma once
// card_format_seam - the Format card's test seam on the released line (lane R522, carried from lane E2-F1). Test
// images only (NIMBUS_TEST); the write hook itself only where the image links the wrap (NIMBUS_CARD_FORMAT_SEAM:
// the test and test-cyd envs add -Wl,--wrap=ff_disk_write). Engine 2 keeps the same seam in src/sys/card_diag.h,
// under its card latch's write wrap; the released line has neither, so the seam has its own file and wrap here.
#include <Arduino.h>
#include <cstdint>

namespace nimbus::carddiag {

// FAULT sd mbr once|always|off: a write that covers sector 0 (the partition table, which f_mkfs writes LAST) fails
// without reaching the card, after every other sector of the format was written, so the card is left as a real
// half-made volume. "once" fails the next such write only; "always" every one until off or FAULT clear.
enum class Sector0Fail : uint8_t { Off, Once, Always };
void setSector0Fail(Sector0Fail m);
Sector0Fail sector0Fail();
// The write wrap asks: true when this write is to fail by the seam (a "once" is spent).
bool takeSector0Fail(uint32_t sector, uint32_t count);
// CARDMBRSTART <lba>: the first partition's start in sector 0 set to <lba> (read, patch offset 0x1C6, write), so a
// format whose last write (sector 0) then fails leaves the old table pointing at a sector the format overwrote (the
// bench's case of ruling 207). Prints old and new. True: the line was this verb.
bool handleMbrStart(const String& line);

}  // namespace nimbus::carddiag
