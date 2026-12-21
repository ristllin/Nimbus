// The host half of test_inflate.py (lane E2-SIZE1): runs nimbus::gz::unpack over cases from standard input, each
// "input length, capacity" (two little-endian 32-bit words) and the input bytes, and writes each result: the bytes
// unpack() reported and those bytes. Input and output sit in exactly sized heap blocks, so the address sanitizer
// this file is built with stops the run at the first byte read or written outside them.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "nimbus/inflate.h"

static bool word(uint32_t& v) { return std::fread(&v, 1, sizeof v, stdin) == sizeof v; }

int main() {
  uint32_t n, cap;
  while (word(n) && word(cap)) {
    std::unique_ptr<uint8_t[]> in(new uint8_t[n]), out(new uint8_t[cap]);
    if (std::fread(in.get(), 1, n, stdin) != n) return 2;
    nimbus::gz::Tables t;
    std::memset(&t, 0xA5, sizeof t);   // the caller's tables start as garbage
    const uint32_t got = (uint32_t)nimbus::gz::unpack(in.get(), n, out.get(), cap, t);
    std::fwrite(&got, 1, sizeof got, stdout);
    std::fwrite(out.get(), 1, got, stdout);
  }
  return 0;
}
