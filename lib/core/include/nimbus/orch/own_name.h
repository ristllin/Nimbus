#pragma once
// own_name.h - a stored picture's own name (lane E2-HST1), for the device and a hosted Nimbus.
#include <cstddef>
#include <cstdint>
#include <string>

namespace nimbus {
namespace orch {

// `stem`, a hyphen and six signs drawn for this one picture: "a-red-cat-k3x9q2". An answer in a chat names its picture,
// so the name of a deleted one must not come back with the next: the old answer would show that one, also when it was
// made in another person's chat. Drawn, not the time: a board may have no clock yet, and neither a restart nor a
// restored backup repeats a draw. `drawn`: 32 random bits (device: esp_random()). Digits and consonants without l, so
// that no word comes out by chance. The caller still asks its store whether the name is free. A long stem is cut, so that
// the name with its ending, and a counter where it was taken, is one the store takes (kStoreNameMax): it is asked after
// the picture was paid for.
constexpr size_t kOwnStemMax = 32;
inline std::string ownName(std::string stem, uint32_t drawn) {
  static const char kSigns[] = "0123456789bcdfghjkmnpqrstvwxyz";
  constexpr uint32_t kCount = sizeof(kSigns) - 1;
  if (stem.size() > kOwnStemMax) stem.resize(kOwnStemMax);
  while (!stem.empty() && stem.back() == '-') stem.pop_back();
  std::string out = stem + "-";
  for (int i = 0; i < 6; ++i, drawn /= kCount) out += kSigns[drawn % kCount];
  return out;
}

}  // namespace orch
}  // namespace nimbus
