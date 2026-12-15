#pragma once
// arg_types.h - engine 2's answer to a tool argument of the wrong JSON type (lane E2-OWN1, B1b). The registry
// checks every call's arguments against the tool's schema before the handler runs
// (orch::ToolRegistry::setArgTypeText); this is the text it answers with, for any tool: the argument, the type it
// must be and the argument's own declared description (the declaration's words, nothing added). Bench 15 Dec: the
// first device_control call of 11 of 11 fresh chats sent its object argument as a string.
#include <string>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/tool_registry.h"

namespace agent {
namespace plain {

inline std::string argTypeText(const std::string& arg, const std::string& type, const std::string& description) {
  namespace tr = texts::tool_results;
  const char first = type.empty() ? 'x' : type[0];
  const bool vowel = first == 'a' || first == 'e' || first == 'i' || first == 'o' || first == 'u';
  std::string out = arg + tr::kArgMustBe + (vowel ? tr::kArgAn : tr::kArgA) + type;
  if (!description.empty()) out += ": " + description;
  return out;
}

// `more` on an engine-2 registry, with the argument type check every engine-2 registry carries (a copy made with
// operator= carries it too, as a routine's does).
inline void registerMore(nimbus::orch::ToolRegistry& reg) {
  reg.setArgTypeText(argTypeText);
  nimbus::orch::registerMore(reg);
}

}  // namespace plain
}  // namespace agent
