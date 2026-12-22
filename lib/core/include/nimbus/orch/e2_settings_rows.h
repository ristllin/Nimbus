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
// `daily`: the device's daily check runs (lane E2-DRM1): its switch is the last row (the hosted daemon has none).
inline void e2SettingRows(ArduinoJson::JsonArray rows, const tx::EngineSettings& e, bool photos = true, bool daily = false) {
  auto row = [&](const char* f, const char* label, uint32_t lo, uint32_t hi, uint32_t v) {
    ArduinoJson::JsonArray a = rows.add<ArduinoJson::JsonArray>();
    a.add(f); a.add(label); a.add(lo); a.add(hi); a.add(v);
    return a;
  };
  row(tx::kSettingRecentTokens, "Recent part kept after a compaction, tokens", tx::kRecentTokensMin, tx::kRecentTokensMax, e.recentTokens);
  row(tx::kSettingSummaryTokens, "Summary budget, tokens", tx::kSummaryTokensMin, tx::kSummaryTokensMax, e.summaryTokens);
  row(tx::kSettingMaxRounds, "Max rounds per turn", tx::kMaxRoundsMin, tx::kMaxRoundsMax, e.maxRounds);
  row(tx::kSettingHardTimeS, "Hard time limit, seconds", tx::kHardTimeMinS, tx::kHardTimeMaxS, e.hardTimeS);
  // A choice of two (lane E2-CCH1): the labels of its min and its max, then its hint.
  auto choice = [&](const char* f, const char* label, uint32_t lo, uint32_t hi, uint32_t v, const char* const* words) {
    ArduinoJson::JsonArray c = row(f, label, lo, hi, v);
    ArduinoJson::JsonArray labels = c.add<ArduinoJson::JsonArray>();
    labels.add(words[0]);
    labels.add(words[1]);
    c.add(words[2]);
  };
  static const char* const kCache[] = {"5 minutes (cheaper for most chats)", "1 hour",
                                       "1 hour costs more unless you often reply 5 to 60 minutes apart."};
  choice(tx::kSettingCacheMin, "Cache lifetime", tx::kCacheMinDefault, tx::kCacheMinLong, e.cacheMin, kCache);
  // E2-PHO1: the earlier photos an inline head gets as images (the device only); a direct Anthropic or OpenAI key sends
  // uploaded copies instead (E2-PHO2), so the label says whose it is.
  if (photos) row(tx::kSettingPhotosInView, "Earlier photos sent as images (Mistral, Cumulo)", tx::kPhotosInViewMin, tx::kPhotosInViewMax, e.photosInView);
  static const char* const kTips[] = {"Off", "On", "A message when another setting costs less."};
  if (daily) choice(tx::kSettingSuggest, "Setting suggestions from the daily check", 0, 1, e.suggest ? 1 : 0, kTips);
}

}  // namespace orch
}  // namespace nimbus
