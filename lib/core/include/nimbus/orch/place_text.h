#pragma once
#include "nimbus/orch/place_words.h"

// placed - a line's own words, for the place this Nimbus runs in (lane E2-FIX650, item 52). The line builders write their
// words once, as the device says them, and give each text that names the device, its page or its Wi-Fi through here.
// `words` is a text of the source, never a finished line: what a person, a model or a service wrote is not touched.
// A device gets the same pointer back: no byte of flash or RAM. An instance's words are kept for the life of the process.
namespace nimbus {
namespace orch {

#ifdef ARDUINO
constexpr const char* placed(const char* words) { return words; }
#else
const char* placed(const char* words);
#endif

}  // namespace orch
}  // namespace nimbus
