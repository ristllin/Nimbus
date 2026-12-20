#pragma once
#include <ArduinoJson.h>

#include "nimbus/orch/tx/budget.h"

// e2_settings_rows - engine 2's owner settings as the web page's rows (lane E2-Z16): one
// [field, label, min, max, value] row each, the field being the name POST /api/orch takes. The device
// (src/net/webui.cpp) and the hosted daemon (nimbusd web_api.h) send the same rows, so the page builds the
// same inputs on both. A row of two choices (lane E2-CCH1) adds a sixth element, the labels of its min and its max
// (the page draws a choice list, not a number), and a seventh, its hint; a five-element row stays a number.
namespace nimbus {
namespace orch {

// `photos`: the photo budget's row (E2-PHO1: the device's; the hosted daemon keeps its own photo caps and omits it).
inline void e2SettingRows(ArduinoJson::JsonArray rows, const tx::EngineSettings& e, bool photos = true) {
  auto row = [&](const char* f, const char* label, uint32_t lo, uint32_t hi, uint32_t v) {
    ArduinoJson::JsonArray a = rows.add<ArduinoJson::JsonArray>();
    a.add(f); a.add(label); a.add(lo); a.add(hi); a.add(v);
    return a;
  };
  row(tx::kSettingRecentTokens, "Recent part kept after a compaction, tokens", tx::kRecentTokensMin, tx::kRecentTokensMax, e.recentTokens);
  row(tx::kSettingSummaryTokens, "Summary budget, tokens", tx::kSummaryTokensMin, tx::kSummaryTokensMax, e.summaryTokens);
  row(tx::kSettingMaxRounds, "Max rounds per turn", tx::kMaxRoundsMin, tx::kMaxRoundsMax, e.maxRounds);
  row(tx::kSettingHardTimeS, "Hard time limit, seconds", tx::kHardTimeMinS, tx::kHardTimeMaxS, e.hardTimeS);
  // E2-CCH1: the cache lifetime, a choice of two (5 or 60 minutes).
  ArduinoJson::JsonArray c = row(tx::kSettingCacheMin, "Cache lifetime", tx::kCacheMinDefault, tx::kCacheMinLong, e.cacheMin);
  ArduinoJson::JsonArray labels = c.add<ArduinoJson::JsonArray>();
  labels.add("5 minutes (cheaper for most chats)");
  labels.add("1 hour");
  c.add("1 hour costs more unless you often reply 5 to 60 minutes apart.");
  // E2-PHO1: the earlier photos an inline head gets as images (the device only).
  if (photos) row(tx::kSettingPhotosInView, "Earlier photos sent as images", tx::kPhotosInViewMin, tx::kPhotosInViewMax, e.photosInView);
}

}  // namespace orch
}  // namespace nimbus
