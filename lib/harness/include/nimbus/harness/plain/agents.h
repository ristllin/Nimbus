#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/jobs.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/harness/plain/unattended.h"   // QuietHours
#include "nimbus/orch/episodic.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/unattended_policy.h"

// plain/agents.h - sub-agents on engine 2 (PRD section 6) over the kept job fabric (jobs.cpp,
// fabric.cpp), lane E2-P-SUB. Nothing here is a second copy of the job machinery: the JobEngine
// queues, dispatches, polls, journals (a job survives a restart), meters and stops; this file is
// the model's three tools over it and the arrival of a report as its own turn.
//   - agent_start({name, task, files up to 8, provider?, model?, category?, skill? or connector?}): the
//     job is queued in the JobEngine, which
//     picks its provider as on engine 1 (a connector's provider, the file route, else the first
//     keyed provider of the owner's sub-agent order: the provider slots), with the files as attachments and the agents project as its
//     result's home; `dispatchNow` lets a remote-job backend start inside the turn, so the result
//     is 'started id=<tag> job=<provider id>', the refusal's own reason, or 'queued' when the
//     dispatch waits for a free slot. A brief carries the task, the files and, when a person's message started it, the
//     chat's last messages (briefContext below: at most kBriefRows, long ones cut). It never carries tool results or the
//     whole conversation.
//   - agent_list: the chat's jobs from the ledger, then any open journal job a restart left.
//   - agent_stop({id}): JobEngine::cancel; a job still queued is stopped by its name.
//   - arrival: the JobEngine's synthesis seam names a chat with parked results; the results of
//     that chat's scope become one report turn per chat (Trigger::AgentResult: each result is stored as its own
//     agent device note, outside content, and the turn's writes go through the rails). A turn
//     that could not start puts the rest back (JobEngine::restoreFresh): never lost; the
//     JobEngine's stuck fallback still delivers them raw after its 60 s.
// The whole report is saved by the JobEngine's persistResult seam before the job is marked seen;
// agentReportPath names that file: agents/<id>-<name>.md.
namespace agent {
namespace plain {

// The project every report is saved in.
inline constexpr char kAgentsProject[] = "agents";
inline constexpr size_t kAgentMaxFiles = 8;

// "agents/<id>-<name>.md" for job `id` named `name` (name made a valid segment: a-z0-9-, at most
// 24; an empty or wholly invalid name is "report"). InvalidArgument for an empty or invalid id.
Status agentReportPath(const std::string& id, const std::string& name, std::string& out);
// What that file holds: the report, with a line end. A file without one reads as one whose writing may have been cut short
// (orch/file_aids.h endsTorn), and a model's text has none.
std::string agentReportFile(const std::string& text);

// Lane E2-SAY1 (ruling 695 a): who is there. A person counts as there for an hour after a message of theirs in that chat;
// a report they asked for then reaches them in quiet hours too. One task (tg_poll; the instance's engine thread).
class WhoIsThere {
 public:
  static constexpr uint64_t kForS = 3600;
  void wrote(const std::string& chat, uint64_t now);
  bool there(const std::string& chat, uint64_t now) const;

 private:
  std::vector<std::pair<std::string, uint64_t>> at_;   // those of the last hour
};
// What agent_start adds in quiet hours, or within the hour before them: when a report comes ("" at any other time).
std::string reportWaitText(const QuietHours& q, uint64_t now, int16_t tzMinutes, bool unattended);

struct AgentsDeps {
  JobEngine* jobs = nullptr;
  std::string backend;   // a provider every job is held to; "" (the products): the JobEngine's routing
  std::function<std::string()> chat;            // the running turn's chat ("" outside a turn)
  // JobEngine::dispatchQueued, so a queued job is dispatched inside the turn (one request on the
  // same task, never concurrent; no poll and no report turn inside it). Null: the next pump.
  std::function<void()> dispatchNow;
  std::function<std::string(bool unattended)> reportWait;   // reportWaitText with the host's quiet hours; null: none
};

// agent_start (always on), agent_list and agent_stop (the agents group behind more) on `reg`,
// with their texts.h declarations. InvalidArgument without jobs or chat.
Status registerAgentTools(nimbus::orch::ToolRegistry& reg, const AgentsDeps& d);
// Lane E2-Z28 (board session 10): the chat a spawn belongs to. A person's or report turn: its chat. A routine or
// wake-up fire runs outside any turn: its own chat (the one its note goes to), so a routine with the owner's
// switch on starts its sub-agent in its own run and the report comes back there. "" otherwise: none starts.
inline std::string agentChat(bool inTurn, const std::string& turnChat, bool inFire, const std::string& fireChat) {
  if (inTurn) return turnChat;
  return inFire ? fireChat : std::string();
}

// The device note a report turn stores for one result: its header line (name, id, the file it was saved to,
// failed or not), then the report inside the outside-content fence.
std::string agentReportNote(const JobEngine::FreshResult& f, size_t room = 0);

// Runs one report turn in `chatId` with `results` (ChatMessage::reports: the binding says of each what became of it). Busy: the
// turn did not start (nothing was stored) and the results are put back. NotFound, Untold: it ran and told nobody, so the report
// goes out as it is (plain::reportTurnEnd has all of them); with NotFound the model chose to say nothing, and the helper of a routine stays silent.
// Any other status: the turn ran.
using ReportTurnFn = std::function<Status(const std::string& chatId, std::vector<JobEngine::FreshResult>& results)>;

// The arrival: every parked result of `chatId`'s scope, oldest first, as ONE report turn per chat
// that started them (engine 1's one synthesis, the owner design of 2026-08-10: never a message per
// result), with one note for each result. Its spawns are one
// wave of the results' run (JobEngine::setSpawnOrigin, report and unattended: runAdmits bounds them).
// `ran` counts the results reported; each one's job is marked reported (JobEngine::markReported), so
// a restart never reports it again. A turn that did not start stops the arrival and puts its results
// and the rest back, in order; its status is returned.
Status deliverReports(JobEngine& jobs, const std::string& chatId, const ReportTurnFn& turn, int& ran);

// G45, lane E2-SUB1: the block of the spawning chat's last messages that a sub-agent's brief carries: texts::tool_results::
// kBriefContext, then the last kBriefRows person and assistant rows, oldest first, one line each ("user: ..."). A row goes whole
// up to kBriefRowMax bytes; a longer one is cut between words, at 1,000 bytes or later, and says how much is missing. Job
// deliveries, notices and system rows are left out, and so is everything before engine 1's /clear boundary, at or before the row
// `clearedThru` (engine 2's /clear: the newest row of the conversation it closed; "" none). "" when no row. A row tagged ev:out
// stands inside the one fence, as data (lane E2-SML3 N6).
inline constexpr size_t kBriefRows = 12, kBriefRowMin = 1000, kBriefRowMax = 1100;
inline constexpr int kBriefRowsRead = 30;   // rows a host reads for them: notices and job deliveries stand between
std::string briefContext(const std::vector<nimbus::orch::EpisodicMessage>& newestFirst,
                         const std::string& clearedThru = std::string());

// Engine 1's spawn origin of a person's turn (engine.cpp noteWrote and runTurn, ruling 80 item 1): the
// message starts a new run of its chat, and the turn's spawns are attended ones in it.
void beginPersonRun(JobEngine& jobs, const std::string& chatId);

// The unattended facts of a report turn (ruling 76, the SubagentReport row): outside content was seen, and no file is
// named, so every send is refused (lane E2-CCH2: the request offers send now; the turn's reply is what reaches the chat).
nimbus::orch::UnattendedFacts reportTurnFacts();

}  // namespace plain
}  // namespace agent
