#pragma once
#include "nimbus/orch/openq_tools.h"
#include "nimbus/orch/tool_registry.h"

// plain/openq.h - the owner's open questions on engine 2 (lane E2-Z6, gap G04; ruling 130 item 1: kept as a
// feature). engine 1's store (orch::OpenQuestions, /data/openq.txt; hosted: the rig's openq_) and its
// openq.edit handler, under engine 2's declaration (texts.h kBehindMore). The band rides the notes block
// (RequestFacts::openQuestions, ChatBindingDeps::openQuestions) and the raise-once check runs after each
// completed owner turn (ChatBindingDeps::observeOpenQ).
namespace agent {
namespace plain {

// openq.edit on `reg` with engine 2's declaration, owner only (plain_openq.cpp). False when the declaration
// is missing.
bool bindOpenQ(nimbus::orch::ToolRegistry& reg, const nimbus::orch::OpenQToolContext& ctx);

}  // namespace plain
}  // namespace agent
