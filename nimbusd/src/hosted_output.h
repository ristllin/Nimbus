#pragma once
#include <ArduinoJson.h>

#include <string>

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
  o.unsure = r.unsure;
  o.account = o.told || r.code == nimbus::orch::kToolCodeAccount;
  if (o.account) o.others = r.success ? r.error : r.output;
  if (r.success) (void)agent::plain::deferredFromCode(r.code, o.deferred, o.deferredArg);
  return o;
}

// A call answered by `reg`, for every hosted dispatch (hosted_notes.h, hosted_loops.h). A name a head spells with '_'
// (device_status) is the registry's dotted one, as in ChatBinding::answerCall and through more. Arguments that are not a
// JSON object reach the handler as an empty object. No registry yet (null) knows no tool, in the registry's own words; a
// turn with no person reaches the tool as no person.
inline agent::plain::ToolOutput registryAnswer(const nimbus::orch::ToolRegistry* reg, const agent::plain::ToolCall& c,
                                               const agent::plain::TurnCtx& t) {
  static const nimbus::orch::ToolRegistry kNone;
  static const nimbus::orch::Principal kNobody;
  const nimbus::orch::ToolRegistry& tools = reg ? *reg : kNone;
  JsonDocument args;
  (void)deserializeJson(args, c.argsJson, DeserializationOption::NestingLimit(64));
  const std::string own = tools.resolveName(c.name);
  return toolOutputOf(c, tools.dispatch(own.empty() ? c.name : own, args.as<JsonObjectConst>(), t.who ? *t.who : kNobody));
}

}  // namespace nimbusd
