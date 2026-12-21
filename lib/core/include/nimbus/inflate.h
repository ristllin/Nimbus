#pragma once
#include <cstddef>
#include <cstdint>

// inflate - unpacks one gzip member (RFC 1952, RFC 1951) that rides the firmware image, whole, into a buffer the
// caller owns. The docs pack keeps its text this way (nimbus/docs_pack.h). One implementation for the device, the
// host tests and the hosted daemon, so what the tests prove is what the device runs (the ESP32-S3 ROM has an
// inflater of its own, which no host test could run).
//
// Safe on any input: it never reads outside [gz, gz + n) and never writes outside [out, out + cap), and a member
// that is damaged, cut short or larger than `cap` answers 0. The checksum in the member's last bytes is compared
// too, so a flipped bit answers 0 and never text that is almost right.
namespace nimbus {
namespace gz {

// The decoder's tables (about 1 KB). The caller keeps them beside its buffer, never on a task's stack.
struct Tables {
  uint16_t litCount[16];
  uint16_t litSymbol[288];
  uint16_t distCount[16];
  uint16_t distSymbol[32];
  uint8_t lengths[320];
};

// The size the member says it unpacks to (its last four bytes); 0 when `n` is too short for a member.
size_t unpackedSize(const uint8_t* gz, size_t n);

// Unpacks the whole member. Returns the bytes written, 0 on any damage; `out` is then garbage, not text.
size_t unpack(const uint8_t* gz, size_t n, uint8_t* out, size_t cap, Tables& t);

}  // namespace gz
}  // namespace nimbus
