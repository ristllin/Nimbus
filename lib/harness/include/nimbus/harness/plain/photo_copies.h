#pragma once
// photo_copies.h - the copies of a chat's photos at the provider (lane E2-FIX610). A photo sent to a direct Anthropic head
// is uploaded once and named by its id for up to 30 days (providers/image_parts.h kUploadExpiryE2S). A conversation that
// is over keeps none of them: the owner's /clear, and a chat that lost its access, queue the deletion of every copy at
// once; the idle step then deletes one a pass. A restart before that empties the queue: what is left goes at its expiry.
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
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

// Was the file of photo `hash` deleted from the card mounted at `mount`? Only a positive "no such file" for both names the
// intake writes says so: stat takes no file handle, and a read error or a card with every handle taken is not ENOENT.
inline bool photoFileGone(const char* mount, const std::string& hash) {
  if (!mount || hash.empty()) return false;
  for (const char* ext : {"jpg", "bin"}) {
    char path[128];
    struct stat st;
    const int n = std::snprintf(path, sizeof path, "%s/mem/blobs/%s.%s", mount, hash.c_str(), ext);
    if (n <= 0 || n >= (int)sizeof path) return false;
    errno = 0;
    if (::stat(path, &st) == 0 || errno != ENOENT) return false;
  }
  return true;
}

struct CopyClock {   // the device clock and the wall clock (0: not set)
  uint32_t nowMs = 0;
  uint64_t epoch = 0;
};
// The conversation `key` is over. Returns how many copies go.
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
