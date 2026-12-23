#pragma once

// Engine 2 only (lane E2-PHO3; defined in orchestrator_plain.cpp): the copies of the last turn's photos at the provider
// (Anthropic's or OpenAI's Files API) are made after the reply went out, one a pass in the poll task's staged-work slot
// (main.cpp stagedWorkPending and stagedWorkRun). Poll task only.
namespace agent::orchestrator {
bool photoCopyDue();   // a copy is wanted, no message waits and its provider is not waiting after a failure
void photoCopyStep();
void photoDeleteStep();   // one queued deletion of a copy, at its own home (the photo step's: vision::idleStep)
}  // namespace agent::orchestrator
