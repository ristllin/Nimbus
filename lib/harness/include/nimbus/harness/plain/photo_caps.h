#pragma once
// plain/photo_caps.h - the device's photo caps (lane E2-PHO1), host-testable: the device binding
// (src/agent/orchestrator_plain.cpp) and the tests read the same figures.
#include <cstdint>
#include <string>

#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/turn_images.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/orch/tx/rules.h"

namespace agent {
namespace plain {

// E2-Z68: the most stored bytes the views of one request may carry on a direct, non-floor head (the PSRAM bound).
inline constexpr uint32_t kViewsBytesMax = 1500000;
// E2-PHO1: by file id on a direct Anthropic or OpenAI key, 20 earlier photos; while the cache is warm the set may grow to 30
// and is trimmed back at the next cold open. 20 usual photos are about 13,000 window tokens; 20 large ones up to 96,000 at
// Claude and 60,000 at OpenAI (tx/rules.h PhotoFacts).
inline constexpr uint16_t kFileRefPhotos = 20, kFileRefPhotosWarm = 30;
// On a routed head the earlier bytes that always fit the router's 4,194,304 B beside a whole album (85,000 B of text +
// 2,796,204 B of album base64 leave 1,313,100 B: 984,825 B stored).
inline constexpr uint32_t kRoutedEarlierBytes = 980000;

// Where the photo copies of a head live (providers::photoHomeOf; -1: it is sent bytes). E2-PHO4: behind the Cumulo router the
// head's wire says which provider it reaches (head_slot.h: Messages is Anthropic's, Responses OpenAI's). On a direct key a model
// whose row names no file ids has none (E2-FBK1: gpt-5.5, which no row of its own describes).
int photoHomeOfHead(const std::string& slug, const std::string& model, bool routed, Dialect d);   // plain_route.cpp

// The device's caps: in view 4 / 600,000 B (the hosted rule, kept for a host without earlierCount), views 10, the
// arrival album's limits, and the earlier-photo budget by form (the owner's inline budget at its default).
inline ViewCapacity deviceViewCapacity() {
  ViewCapacity v{4, 600000u, (uint16_t)nimbus::orch::kTurnImageMax, 600000u, (uint16_t)nimbus::orch::kTurnImageMax,
                 (uint32_t)nimbus::orch::kTurnImageBytes, kViewsBytesMax};
  v.earlierCount = nimbus::orch::tx::kPhotosInViewDefault;
  v.earlierBytes = v.earlierCount * nimbus::orch::tx::kPhotoPlaceBytes;
  v.fileRefCount = kFileRefPhotos;
  v.fileRefWarmCount = kFileRefPhotosWarm;
  v.routedBytes = kRoutedEarlierBytes;
  v.routedIds = true;
  return v;
}

// The host's caps with the owner's inline budget (`photosInView`, clamped by the settings): kPhotoPlaceBytes a place.
// A host without an earlier budget (earlierCount 0) is returned as it is.
inline ViewCapacity withPhotoBudget(ViewCapacity v, uint16_t photosInView) {
  if (!v.earlierCount) return v;
  v.earlierCount = photosInView;
  v.earlierBytes = v.earlierCount * nimbus::orch::tx::kPhotoPlaceBytes;
  return v;
}

}  // namespace plain
}  // namespace agent
