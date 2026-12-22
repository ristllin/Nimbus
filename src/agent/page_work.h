#pragma once
#include <cstdint>

// Engine 2 only (lane E2-LAT2; defined in orchestrator_plain.cpp): something a web page staged waits for the turn
// task's next pass (pollJobs): the question of the Turn anatomy, last turn or summary page, Summarize now, Clear
// conversation. It ends an idle wait as a routine change from the page does, so the page has its
// answer in about a second, not at the end of an open long poll (30 s). Every item is taken by the next pass, run or
// refused, so none can end the waits again and again. Any task.
namespace agent::orchestrator {
bool pageWorkWaiting();

// Lane E2-TLS1, turn task: how long until pollJobs asks a running agent again; UINT32_MAX when none runs. The long poll
// beside running agents lasts no longer (nimbus/net/tg_poll_sched.h tgPollBesideAgentsS).
uint32_t msToNextAgentLook();
}  // namespace agent::orchestrator
