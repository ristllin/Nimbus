#include "nimbus/sfx_clip.h"

#include "nimbus/inflate.h"

namespace nimbus {
namespace sfx {
namespace {

size_t bodyBytes(const PackedClip& c) { return 1 + (size_t)c.samples * 2; }

}  // namespace

size_t clipMemory(const PackedClip& c) { return sizeof(gz::Tables) + (size_t)c.samples * sizeof(int16_t) + bodyBytes(c); }

const int16_t* unpackClip(const PackedClip& c, void* mem) {
  auto* tables = static_cast<gz::Tables*>(mem);
  auto* pcm = reinterpret_cast<int16_t*>(tables + 1);
  auto* body = reinterpret_cast<uint8_t*>(pcm + c.samples);
  if (gz::unpack(c.gz, c.gzBytes, body, bodyBytes(c), *tables) != bodyBytes(c) || body[0] > kClipMaxOrder) return nullptr;
  const uint8_t* low = body + 1;
  const uint8_t* high = low + c.samples;
  uint16_t sum[kClipMaxOrder] = {};
  for (size_t i = 0; i < c.samples; i++) {
    const uint32_t folded = low[i] | (uint32_t)high[i] << 8;
    uint16_t v = (uint16_t)(folded >> 1 ^ (0u - (folded & 1)));
    for (int k = 0; k < body[0]; k++) v = sum[k] = (uint16_t)(sum[k] + v);
    pcm[i] = (int16_t)v;
  }
  return pcm;
}

}  // namespace sfx
}  // namespace nimbus
