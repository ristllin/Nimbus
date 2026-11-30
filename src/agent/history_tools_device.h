#pragma once
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/memory_tools.h"   // MemoryContext
#include "nimbus/orch/tool_registry.h"

// history_tools_device - the device binding of engine 2's search and view (lane E2-SRCH,
// nimbus/harness/plain/history.h): the transcripts on the card (txdev::cardTxFiles), the earlier
// engine's day rows of a chat through memory::episodic() (newest first, a small read budget per store
// query so each card-lock hold stays short), the person's unpinned notes (notesdev::notebook) and the
// photo blobs the intake keeps (/mem/blobs/<ref>.jpg or .bin). Engine 2 only
// (tools/engine/engine2_only.txt). Turn task only: the tools run inside the turn like every other tool.
namespace agent::historydev {

// The declarations of search and view on `reg` (their registry handlers refuse: no turn). Lane E2-P-MEM:
// `mem` is the memory engine's context (memory::begin) the scope memories reads through engine 1's
// memory.search; the scope files reads through files::searchText.
void registerHistory(nimbus::orch::ToolRegistry& reg, const nimbus::orch::MemoryContext& mem);
// ChatBindingDeps::turnTool: search and view of the turn's own conversation, under the PSRAM-first
// scope; one log line per call with the card time, bytes, the poll task's free stack and the largest
// internal block after it.
bool answer(const agent::plain::ToolCall& call, const agent::plain::TurnCtx& turn, agent::plain::ToolOutput& out);
// Lane E2-Z8 (ruling 132 item 2): the LAN /mcp memory.search alias: engine 1's memory.search for `who` (the
// connection's own namespace), as the scope memories reads it; false with the handler's line on a refusal.
bool lanMemorySearch(const nimbus::orch::Principal& who, const std::string& query, std::string& out);
// E2-Z21 (G39): the LAN's files.search (engine 1's lines: path, score and snippet, the newest-scanned note) and
// its memory.episodic and memory.archive search and list (engine 1's handlers, `argsJson` as sent), for `who`.
bool lanFileSearch(const nimbus::orch::Principal& who, const std::string& query, const std::string& project,
                   std::string& out);
bool lanReadMemory(const nimbus::orch::Principal& who, const std::string& name, const std::string& argsJson,
                   std::string& out);

}  // namespace agent::historydev
