#include "nimbus/inflate.h"

#include <cstring>

namespace nimbus {
namespace gz {
namespace {

constexpr size_t kHead = 10;   // the fixed gzip head; the generators write no optional field
constexpr size_t kTail = 8;    // the checksum and the unpacked size
constexpr int kMaxBits = 15;   // the longest code RFC 1951 allows

uint32_t le32(const uint8_t* p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// The CRC-32 of RFC 1952, four bits at a time: a 64-byte table.
uint32_t crc32(const uint8_t* p, size_t n) {
  static constexpr uint32_t kNibble[16] = {0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4,
                                           0x4db26158, 0x5005713c, 0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
                                           0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
  uint32_t c = 0xffffffffu;
  for (size_t i = 0; i < n; i++) {
    c ^= p[i];
    c = (c >> 4) ^ kNibble[c & 15];
    c = (c >> 4) ^ kNibble[c & 15];
  }
  return ~c;
}

// The packed bits and the unpacked bytes so far. `bad` latches: once set, nothing is read or written any more.
struct Stream {
  const uint8_t* in;
  const uint8_t* end;
  uint8_t* out;
  size_t cap;
  size_t at = 0;
  uint32_t hold = 0;   // bits taken from `in` and not used yet, lowest first
  int have = 0;
  bool bad = false;

  uint32_t bits(int n) {   // n <= 16
    while (have < n) {
      if (in == end) {
        bad = true;
        return 0;
      }
      hold |= (uint32_t)*in++ << have;
      have += 8;
    }
    const uint32_t v = hold & ((1u << n) - 1);
    hold >>= n;
    have -= n;
    return v;
  }

  void put(uint8_t b) {
    if (at == cap)
      bad = true;
    else
      out[at++] = b;
  }

  void repeat(size_t back, size_t len) {
    if (back > at || len > cap - at) {
      bad = true;
      return;
    }
    for (size_t i = 0; i < len; i++, at++) out[at] = out[at - back];
  }
};

// Builds a canonical code from its lengths: count[l] codes of length l, `symbol` in code order. Returns the codes
// left unused, negative when the lengths ask for more codes than there are.
int buildCode(uint16_t* count, uint16_t* symbol, const uint8_t* lengths, int n) {
  for (int l = 0; l <= kMaxBits; l++) count[l] = 0;
  for (int i = 0; i < n; i++) count[lengths[i]]++;
  int left = 1;
  for (int l = 1; l <= kMaxBits; l++) {
    left = left * 2 - count[l];
    if (left < 0) return left;
  }
  uint16_t offset[kMaxBits + 1];
  offset[1] = 0;
  for (int l = 1; l < kMaxBits; l++) offset[l + 1] = (uint16_t)(offset[l] + count[l]);
  for (int i = 0; i < n; i++)
    if (lengths[i]) symbol[offset[lengths[i]]++] = (uint16_t)i;
  return left;
}

// A code may be complete, or a single one-bit code (RFC 1951, 3.2.7: a block with one distance).
bool usable(int left, const uint16_t* count, int n) { return left == 0 || (left > 0 && n - count[0] == 1 && count[1] == 1); }

// The next symbol of a code, one bit at a time. The bits are taken here and not through Stream::bits(): this loop is
// where nearly all of the time goes.
int decode(Stream& s, const uint16_t* count, const uint16_t* symbol) {
  int code = 0, first = 0, index = 0;
  uint32_t hold = s.hold;
  int have = s.have;
  for (int l = 1; l <= kMaxBits; l++) {
    if (!have) {
      if (s.in == s.end) break;
      hold = *s.in++;
      have = 8;
    }
    code |= (int)(hold & 1);
    hold >>= 1;
    have--;
    const int c = count[l];
    if (code - first < c) {
      s.hold = hold;
      s.have = have;
      return symbol[index + code - first];
    }
    index += c;
    first = (first + c) * 2;
    code *= 2;
  }
  s.bad = true;   // the input ended, or a bit pattern no code has
  return -1;
}

void storedBlock(Stream& s) {
  s.hold = 0;
  s.have = 0;   // the length starts on a byte; fewer than eight bits were ever held here
  const uint32_t len = s.bits(16);
  const uint32_t check = s.bits(16);
  if (s.bad || (len ^ 0xffffu) != check || len > (size_t)(s.end - s.in) || len > s.cap - s.at) {
    s.bad = true;
    return;
  }
  std::memcpy(s.out + s.at, s.in, len);
  s.in += len;
  s.at += len;
}

void copyMatch(Stream& s, int sym, const Tables& t) {
  static constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
  static constexpr uint8_t kLenBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
  static constexpr uint16_t kDistBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
  static constexpr uint8_t kDistBits[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                            6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
  sym -= 257;
  if (sym >= 29) {
    s.bad = true;
    return;
  }
  const size_t len = kLenBase[sym] + s.bits(kLenBits[sym]);
  const int d = decode(s, t.distCount, t.distSymbol);   // under 30: no code is built for more
  if (s.bad) return;
  const size_t back = kDistBase[d] + s.bits(kDistBits[d]);
  if (!s.bad) s.repeat(back, len);
}

void codedBlock(Stream& s, const Tables& t) {
  while (!s.bad) {
    const int sym = decode(s, t.litCount, t.litSymbol);
    if (s.bad || sym == 256) return;
    if (sym < 256)
      s.put((uint8_t)sym);
    else
      copyMatch(s, sym, t);
  }
}

void fixedCodes(Tables& t) {
  for (int i = 0; i < 288; i++) t.lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
  buildCode(t.litCount, t.litSymbol, t.lengths, 288);
  for (int i = 0; i < 30; i++) t.lengths[i] = 5;
  buildCode(t.distCount, t.distSymbol, t.lengths, 30);
}

// The code lengths of a dynamic block, run-length coded with the code just built from the first 19.
void readLengths(Stream& s, Tables& t, int total) {
  int i = 0;
  while (i < total) {
    const int sym = decode(s, t.litCount, t.litSymbol);
    if (s.bad) return;
    if (sym < 16) {
      t.lengths[i++] = (uint8_t)sym;
      continue;
    }
    if (sym == 16 && i == 0) break;   // nothing to repeat yet
    const uint8_t v = sym == 16 ? t.lengths[i - 1] : 0;
    const int n = sym == 16 ? 3 + (int)s.bits(2) : sym == 17 ? 3 + (int)s.bits(3) : 11 + (int)s.bits(7);
    if (s.bad || n > total - i) break;
    std::memset(t.lengths + i, v, (size_t)n);
    i += n;
  }
  if (i != total) s.bad = true;
}

void dynamicCodes(Stream& s, Tables& t) {
  static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  const int nlit = (int)s.bits(5) + 257, ndist = (int)s.bits(5) + 1, ncode = (int)s.bits(4) + 4;
  if (s.bad || nlit > 286 || ndist > 30) {
    s.bad = true;
    return;
  }
  std::memset(t.lengths, 0, 19);
  for (int i = 0; i < ncode; i++) t.lengths[kOrder[i]] = (uint8_t)s.bits(3);
  if (s.bad || buildCode(t.litCount, t.litSymbol, t.lengths, 19) != 0) {
    s.bad = true;
    return;
  }
  readLengths(s, t, nlit + ndist);
  if (s.bad || t.lengths[256] == 0) {   // no end-of-block code: such a block could never end
    s.bad = true;
    return;
  }
  uint8_t* dist = t.lengths + nlit;
  const int leftLit = buildCode(t.litCount, t.litSymbol, t.lengths, nlit);
  const int leftDist = buildCode(t.distCount, t.distSymbol, dist, ndist);
  // No distance code at all is legal too: a block of literals only.
  const bool distOk = usable(leftDist, t.distCount, ndist) || t.distCount[0] == ndist;
  if (!usable(leftLit, t.litCount, nlit) || !distOk) s.bad = true;
}

bool blocks(Stream& s, Tables& t) {
  for (bool last = false; !last;) {
    last = s.bits(1) != 0;
    const uint32_t type = s.bits(2);
    if (s.bad || type == 3) return false;
    if (type == 0) {
      storedBlock(s);
    } else {
      if (type == 1)
        fixedCodes(t);
      else
        dynamicCodes(s, t);
      codedBlock(s, t);
    }
    if (s.bad) return false;
  }
  return true;
}

}  // namespace

size_t unpackedSize(const uint8_t* gz, size_t n) { return gz && n > kHead + kTail ? le32(gz + n - 4) : 0; }

size_t unpack(const uint8_t* gz, size_t n, uint8_t* out, size_t cap, Tables& t) {
  const size_t want = unpackedSize(gz, n);
  if (!want || want > cap || !out) return 0;
  if (gz[0] != 0x1f || gz[1] != 0x8b || gz[2] != 8 || gz[3] != 0) return 0;
  const uint8_t* tail = gz + n - kTail;
  Stream s{gz + kHead, tail, out, want};
  if (!blocks(s, t) || s.at != want || s.in != tail) return 0;
  return crc32(out, want) == le32(tail) ? want : 0;
}

}  // namespace gz
}  // namespace nimbus
