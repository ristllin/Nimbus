#pragma once
// plain/ability_gate.h - a tool that is there only while its ability can be used (lane E2-ABL1, design v6.5.0 B8): one
// rule for web_search and image_generate, on the device and on a hosted Nimbus. Hidden while the ability is off, has no
// key, is paused or its price was not told yet; a call by name then reads which of them it is. The words are texts.h.
#include <functional>
#include <string>
#include <utility>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/tool_registry.h"

namespace agent {
namespace plain {

// What a call reads while the ability is not there; `noKey`, `notOffered`: the tool's own lines.
inline const char* abilityLine(nimbus::orch::AbilityState s, const char* noKey,
                               const char* notOffered = texts::tool_results::kSearchNotOffered) {
  namespace tr = texts::tool_results;
  switch (s) {
    case nimbus::orch::AbilityState::Off:     return tr::kAbilityOff;
    case nimbus::orch::AbilityState::NotRead:
    case nimbus::orch::AbilityState::Paused:  return tr::kAbilityPaused;
    case nimbus::orch::AbilityState::NotTold: return tr::kAbilityNotTold;
    case nimbus::orch::AbilityState::NotOffered: return notOffered;
    default:                                  return noKey;
  }
}

// `state` is asked at every listing and every call, never kept. The refusal carries the account's mark: a chat that is
// not the owner's reads only that the tool is not available.
inline void gateByAbility(nimbus::orch::ToolRegistry& reg, const std::string& tool,
                          std::function<nimbus::orch::AbilityState()> state, const char* noKey) {
  if (!state) return;
  reg.setGate(tool, [state] { return state() == nimbus::orch::AbilityState::Ok; }, noKey, nimbus::orch::kToolCodeAccount);
  const char* notOffered =
      tool == "image_generate" ? texts::tool_results::kImageNotOffered : texts::tool_results::kSearchNotOffered;
  reg.setGateLine(tool, [state, noKey, notOffered] { return std::string(abilityLine(state(), noKey, notOffered)); });
}

}  // namespace plain
}  // namespace agent
