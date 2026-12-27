#pragma once
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/tool_registry.h"

// hosted_output - a tool's result as the turn takes it, for every tool a hosted instance runs (lane E2-HST1). The twin of
// the end of ChatBinding::answerCall, which the device's calls pass: with the mark on a text that states the owner's
// account (a key, a credit, a limit), so ChatBinding::dispatchCall gives another person's assistant neutral words, and
// with an action that waits for the end of the turn.
namespace nimbusd {

inline agent::plain::ToolOutput toolOutputOf(const agent::plain::ToolCall& c, const nimbus::orch::ToolResult& r) {
  agent::plain::ToolOutput o;
  o.id = c.id;
  o.name = c.name;
  o.isError = !r.success;
  o.text = r.success ? r.output : r.error;
  o.told = r.code == nimbus::orch::kToolCodeAccountTold;
  o.account = o.told || r.code == nimbus::orch::kToolCodeAccount;
  if (o.account) o.others = r.success ? r.error : r.output;
  if (r.success) (void)agent::plain::deferredFromCode(r.code, o.deferred, o.deferredArg);
  return o;
}

}  // namespace nimbusd
