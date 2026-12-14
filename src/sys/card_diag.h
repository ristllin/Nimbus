#pragma once
// Lane E2-Z57: the card's diagnostic ring and console ops (NIMBUS_TEST builds only; a product image has none of
// this: the header declares nothing outside NIMBUS_TEST, and card_diag.cpp compiles to an empty unit).
#if defined(NIMBUS_TEST)
#include <Arduino.h>
#include <cstdint>

namespace nimbus::carddiag {

// One FatFs disk call as the latch wrap saw it: the op ('I'nit, 'S'tatus, 'R'ead, 'W'rite, 'C'trl), the sector (or the
// ioctl command), the count, the result (0xEE: refused by a closed latch, the bus was not touched), when it began and
// how long it took.
void record(char op, uint32_t sector, uint16_t count, uint8_t res, uint32_t t0, uint32_t ms);

// The console ops (CARDRING?, CARDRAW, CARDFS?, CARDMANUAL, CARDRW, CARDPATTERN, CARDSPIRESET, CARDID?, CARDLATCH reset, RTCCLEAR); false: not ours.
bool handle(const String& line);

// E2-F1: the format's test seam (FAULT sd mbr once|always|off): a write that covers sector 0 (the partition table,
// which f_mkfs writes LAST) fails without reaching the card, after every other sector of the format was written, so
// the card is left as a real half-made volume. "once" fails the next such write only; "always" every one until off
// or FAULT clear. The failure is noted by the card latch like any failed write. Test images only.
enum class Sector0Fail : uint8_t { Off, Once, Always };
void setSector0Fail(Sector0Fail m);
Sector0Fail sector0Fail();
// The write wrap asks: true when this write is to fail by the seam (a "once" is spent).
bool takeSector0Fail(uint32_t sector, uint32_t count);



}  // namespace nimbus::carddiag
#endif
