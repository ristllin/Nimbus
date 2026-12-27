#pragma once
#include <cstddef>
#include <cstdint>

// sfx_clip - a built-in sound as it lies in flash (packed without loss) and the way it is played: unpacked whole into
// working memory, played to its end, freed. tools/sounds/embed_basic.py packs the clips and says how the form came
// about; test/test_sfx_clip runs this code over the firmware's own clips. Portable: the device hands in PSRAM and its
// speaker (src/sfx/sound_fx.cpp).
//
// The packed form is one gzip member (nimbus/inflate.h) of 1 + 2n bytes for n samples:
//   byte 0         the order: how often the difference between neighbors was taken (0 to kClipMaxOrder)
//   bytes 1..n     the low bytes of the n differences, the sign folded into the lowest bit (0, -1, 1 are 0, 1, 2)
//   n more bytes   their high bytes
// The member's checksum covers all of it, the order too. All sums are modulo 65,536.
namespace nimbus {
namespace sfx {

struct PackedClip {
  const char* slug;
  const uint8_t* gz;
  uint32_t gzBytes;
  uint32_t samples;   // 16-bit mono; the member has to unpack to exactly this many
  uint32_t rate;
};

inline constexpr int kClipMaxOrder = 8;

// The working memory unpackClip needs for this clip: the inflater's tables, the samples, the unpacked bytes.
size_t clipMemory(const PackedClip& c);

// Unpacks the clip into `mem` (clipMemory(c) bytes from an allocator). Returns its c.samples samples, which lie in
// `mem`; nullptr when anything about it is damaged (the checksum or the length is wrong): such a clip is no sound.
const int16_t* unpackClip(const PackedClip& c, void* mem);

enum class ClipPlay : uint8_t {
  Played,
  NotOpened,   // the speaker refused it
  Damaged,
  NoMemory,    // no working memory in one piece: nothing plays, and the speaker was not asked (not its failure)
};

// One clip from flash to the speaker. `alloc(bytes)` gives the working memory or nullptr, `release(p)` takes it back
// and `play(samples, count, rate)` returns after the last sample (the memory is freed right after it).
template <class Alloc, class Release, class Play>
ClipPlay playClip(const PackedClip& c, Alloc alloc, Release release, Play play) {
  void* mem = alloc(clipMemory(c));
  if (!mem) return ClipPlay::NoMemory;
  ClipPlay r = ClipPlay::Damaged;
  if (const int16_t* pcm = unpackClip(c, mem)) r = play(pcm, c.samples, c.rate) ? ClipPlay::Played : ClipPlay::NotOpened;
  release(mem);
  return r;
}

}  // namespace sfx
}  // namespace nimbus
