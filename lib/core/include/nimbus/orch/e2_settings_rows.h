#pragma once
#include <ArduinoJson.h>

#include "nimbus/orch/tx/budget.h"

// e2_settings_rows - engine 2's owner settings as the web page's rows (lane E2-Z16): one
// [field, label, min, max, value] row each, the field being the name POST /api/orch takes. The device
// (src/net/webui.cpp) and the hosted daemon (nimbusd web_api.h) send the same rows, so the page builds the
// same inputs on both. A row of fixed choices (lane E2-CCH1) adds a sixth element, [[value, label], ...] (the
// page draws a choice list, not a number), and a seventh, its one-line hint; a five-element row stays a number.
namespace nimbus {
namespace orch {

inline void e2SettingRows(ArduinoJson::JsonArray rows, const tx::EngineSettings& e) {
  auto row = [&](const char* f, const char* label, uint32_t lo, uint32_t hi, uint32_t v) {
    ArduinoJson::JsonArray a = rows.add<ArduinoJson::JsonArray>();
    a.add(f); a.add(label); a.add(lo); a.add(hi); a.add(v);
  };
  row(tx::kSettingRecentTokens, "Recent part kept after a compaction, tokens", tx::kRecentTokensMin, tx::kRecentTokensMax, e.recentTokens);
  row(tx::kSettingSummaryTokens, "Summary budget, tokens", tx::kSummaryTokensMin, tx::kSummaryTokensMax, e.summaryTokens);
  row(tx::kSettingMaxRounds, "Max rounds per turn", tx::kMaxRoundsMin, tx::kMaxRoundsMax, e.maxRounds);
  row(tx::kSettingHardTimeS, "Hard time limit, seconds", tx::kHardTimeMinS, tx::kHardTimeMaxS, e.hardTimeS);
  // E2-CCH1: the cache lifetime, a choice of two.
  ArduinoJson::JsonArray c = rows.add<ArduinoJson::JsonArray>();
  c.add(tx::kSettingCacheMin); c.add("Cache lifetime"); c.add(tx::kCacheMinDefault); c.add(tx::kCacheMinLong);
  c.add(e.cacheMin);
  ArduinoJson::JsonArray choices = c.add<ArduinoJson::JsonArray>();
  ArduinoJson::JsonArray five = choices.add<ArduinoJson::JsonArray>();
  five.add(tx::kCacheMinDefault); five.add("5 minutes (cheaper for most chats)");
  ArduinoJson::JsonArray hour = choices.add<ArduinoJson::JsonArray>();
  hour.add(tx::kCacheMinLong); hour.add("1 hour");
  c.add("1 hour costs more to keep a chat ready, and saves money only if you often reply 5 to 60 minutes apart.");
}

}  // namespace orch
}  // namespace nimbus
