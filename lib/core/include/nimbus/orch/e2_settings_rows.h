#pragma once
#include <ArduinoJson.h>

#include "nimbus/orch/tx/budget.h"

// e2_settings_rows - engine 2's four owner settings as the web page's rows (lane E2-Z16): one
// [field, label, min, max, value] row each, the field being the name POST /api/orch takes. The device
// (src/net/webui.cpp) and the hosted daemon (nimbusd web_api.h) send the same rows, so the page builds the
// same inputs on both.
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
}

}  // namespace orch
}  // namespace nimbus
