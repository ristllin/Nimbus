#pragma once
// photo_copies.h - the copies of a chat's photos at the provider (lane E2-FIX610). A photo sent to a direct Anthropic head
// is uploaded once and named by its id for up to 30 days (providers/image_parts.h kUploadExpiryE2S). A conversation that
// is over keeps none of them: the owner's /clear, and a chat that lost its access, queue the deletion of every copy at
// once; the idle step then deletes one a pass. A restart before that empties the queue: what is left goes at its expiry.
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "nimbus/harness/providers.h"
#include "nimbus/orch/tx/log.h"

namespace agent {
namespace plain {

// The chat of a transcript key: "<chat>", or "<chat>_c<n>" after a /clear.
inline std::string chatOfKey(const std::string& key) {
  const size_t at = key.rfind("_c");
  const bool numbered = at != std::string::npos && at + 2 < key.size() &&
                        std::all_of(key.begin() + (long)at + 2, key.end(), [](char c) { return c >= '0' && c <= '9'; });
  return numbered ? key.substr(0, at) : key;
}

// The conversation `key` is over. Returns how many copies go.
struct CopyClock {   // the device clock and the wall clock (0: not set)
  uint32_t nowMs = 0;
  uint64_t epoch = 0;
};
inline int endPhotoCopies(nimbus::orch::tx::TxFiles& files, const std::string& key, const CopyClock& t) {
  return providers::dropChatPhotoCopies(key, nimbus::orch::tx::keptIdsOf(files, key), t.nowMs, t.epoch);
}

// Of the conversations `folders` (the store's, one a key), every one of a chat `removed` answers true for.
inline int endRemovedPhotoCopies(nimbus::orch::tx::TxFiles& files, const std::vector<std::string>& folders,
                                 bool (*removed)(const std::string& chat), const CopyClock& t) {
  int n = 0;
  for (const std::string& key : folders)
    if (removed(chatOfKey(key))) n += endPhotoCopies(files, key, t);
  return n;
}

}  // namespace plain
}  // namespace agent
