#pragma once
#include <utility>

#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema
#include "nimbus/orch/openq_tools.h"
#include "nimbus/orch/tool_registry.h"

// plain/openq.h - the owner's open questions on engine 2 (lane E2-Z6, gap G04; ruling 130 item 1: kept as a
// feature). engine 1's store (orch::OpenQuestions, /data/openq.txt; hosted: the rig's openq_) and its
// openq.edit handler, under engine 2's declaration (texts.h kBehindMore). The band rides the notes block
// (RequestFacts::openQuestions, ChatBindingDeps::openQuestions) and the raise-once check runs after each
// completed owner turn (ChatBindingDeps::observeOpenQ).
namespace agent {
namespace plain {

// openq.edit on `reg` with engine 2's declaration, owner only. False when the declaration is missing.
inline bool bindOpenQ(nimbus::orch::ToolRegistry& reg, const nimbus::orch::OpenQToolContext& ctx) {
  const auto* d = toolDecl("openq.edit");
  if (!d) return false;
  reg.add("openq.edit", d->description,
          [ctx](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
            return nimbus::orch::openQEdit(ctx, a, who);
          },
          declSchema(*d, false));
  reg.setAdminOnly("openq.edit");
  return true;
}

}  // namespace plain
}  // namespace agent
