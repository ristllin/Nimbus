#pragma once
#include <functional>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/harness/fabric.h"
#include "nimbus/harness/rate_limit.h"

// FakeAdapter - a scripted ManagedAgentAdapter for host tests. dispatch()
// returns "<backend>:job-N"; poll() walks a scripted JobState sequence per
// job (repeating the last state once exhausted). Records every Directive.
namespace harness_test {

struct FakeAdapter : agent::ManagedAgentAdapter {
  std::string backend = "fake";
  agent::FabricErr dispatchErr = agent::FabricErr::Ok;
  // The quota window a failing dispatch writes back through Directive::rateLimit
  // (nullopt: names none, like an adapter that cannot tell).
  std::optional<agent::RateLimit> dispatchWindow;
  agent::FabricErr pollErr = agent::FabricErr::Ok;

  struct SeenDirective {
    std::string category, instruction, chatId, tag, model, skill, task;
  };
  std::vector<SeenDirective> dispatched;

  // Script: states each successive poll() reports (applies to every job).
  std::vector<agent::JobState> pollScript{agent::JobState::Running,
                                          agent::JobState::Done};
  std::function<agent::JobState(const char* jobId)> pollBy;   // set: the state of each job at this very poll, not the script's
  std::string doneReply = "fake result";
  uint32_t reportAt = 0;   // where the report begins in it (ResultEnvelope::reportAt)
  std::string errorText;   // the service's words on the Error poll (E2-SML2; "" none)
  // Optional scripted sub-session usage, reported on every poll (real adapters
  // fill it only when the provider returns a usage object - e.g. OpenAI).
  uint32_t usageIn = 0, usageOut = 0;
  // Optional scripted connector provenance (CUM-536), reported on the Done poll.
  uint16_t connectorCalls = 0;
  std::string connectorAsked;
  // Optional scripted tool-run counts (the provider's own record), on the Done poll.
  uint16_t toolRuns = 0, webRuns = 0;
  // Optional scripted tool names with counts (CUM-824), on the Done or Error poll.
  std::string toolNames;
  // Optional scripted produced files (file id, file name), on the Done poll (a code sandbox's PDF).
  std::vector<std::pair<std::string, std::string>> doneFiles;
  int pollCount = 0;
  std::function<void()> onPoll;   // runs at every poll, one that fails too (the time it takes)

  const char* backendId() const override { return backend.c_str(); }
  agent::Capabilities capabilities() const override { return {}; }

  agent::FabricErr dispatch(const agent::Directive& d, char outJobId[72]) override {
    if (dispatchErr != agent::FabricErr::Ok) {
      if (dispatchWindow && d.rateLimit) *d.rateLimit = *dispatchWindow;
      return dispatchErr;
    }
    SeenDirective s;
    s.category    = d.category    ? d.category    : "";
    s.instruction = d.instruction ? d.instruction : "";
    s.chatId      = d.chatId      ? d.chatId      : "";
    s.tag         = d.tag         ? d.tag         : "";
    s.model       = d.model       ? d.model       : "";
    s.skill       = d.skill       ? d.skill       : "";
    s.task        = d.task        ? d.task        : "";
    dispatched.push_back(s);
    snprintf(outJobId, 72, "%s:job-%d", backend.c_str(), (int)dispatched.size());
    return agent::FabricErr::Ok;
  }

  agent::FabricErr poll(const char* jobId, agent::ResultEnvelope& env) override {
    if (onPoll) onPoll();
    if (pollErr != agent::FabricErr::Ok) return pollErr;
    size_t i = (size_t)pollCount < pollScript.size() ? pollCount
                                                     : pollScript.size() - 1;
    pollCount++;
    env.state = pollBy ? pollBy(jobId) : pollScript.empty() ? agent::JobState::Running : pollScript[i];
    env.promptTokens = usageIn;
    env.completionTokens = usageOut;
    if (env.state == agent::JobState::Error) strncpy(env.error, errorText.c_str(), sizeof(env.error) - 1);
    if (env.state == agent::JobState::Done) {
      strncpy(env.reply, doneReply.c_str(), sizeof(env.reply) - 1);
      env.reportAt = reportAt;
      env.connectorCalls = connectorCalls;
      env.toolRuns = toolRuns;
      env.webRuns = webRuns;
      strncpy(env.connectorAsked, connectorAsked.c_str(), sizeof(env.connectorAsked) - 1);
      for (const auto& f : doneFiles) {
        if (env.artifactCount >= nimbus::orch::kMaxArtifacts) break;
        nimbus::orch::Artifact& a = env.artifacts[env.artifactCount++];
        strncpy(a.type, "file", sizeof(a.type) - 1);
        strncpy(a.url, f.first.c_str(), sizeof(a.url) - 1);
        strncpy(a.label, f.second.c_str(), sizeof(a.label) - 1);
      }
    }
    if (env.state == agent::JobState::Done || env.state == agent::JobState::Error)
      strncpy(env.toolNames, toolNames.c_str(), sizeof(env.toolNames) - 1);
    return agent::FabricErr::Ok;
  }

  // Lane QW4 (CUM-774): what each cancel answers, in order (the last repeats); empty =
  // always Ok. `cancels` counts the calls.
  std::vector<agent::FabricErr> cancelScript;
  int cancels = 0;
  agent::FabricErr cancel(const char*) override {
    const size_t i = (size_t)cancels < cancelScript.size() ? (size_t)cancels : cancelScript.size() - 1;
    ++cancels;
    return cancelScript.empty() ? agent::FabricErr::Ok : cancelScript[i];
  }
};

}  // namespace harness_test
