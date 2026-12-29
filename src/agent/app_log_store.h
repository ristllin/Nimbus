#pragma once
#include <string>
#include <vector>

#include "nimbus/orch/mcp_client.h"   // ToolDef

// app_log_store - the device's one AppLog (nimbus/orch/app_log.h, lane E2-ASK1): the checksum of each connected tool
// server's list, what each server says of its tools, and how often a tool that changes something, or does not say, ran
// after the turn had read outside content.
//
// In RAM (PSRAM) behind its own mutex; the file is /data/app_log.txt on the internal flash, read once at the first use. A
// call only counts in RAM. The file is written once, whole, when a turn that changed something has ended and its reply is
// out (writeOwed): the page's two routes may wait for that one write, nothing else can. So a power cut or a restart in the
// middle of a reply loses that reply's counts, no more.
// Engine 2 only (tools/engine/engine2_only.txt).
namespace agent::applog {

// A server's tool list was just read, as it came (the turn task, no lock held).
void listRead(const char* server, const std::vector<nimbus::orch::mcp::ToolDef>& tools);
// The connectors as they were stored and as they are now (store::setConnectorsJson, whoever changed them): an approval that
// was taken back, given, or whose address is another one now has no list, until known() has it read again.
void approvals(const char* before, const char* after);
bool known(const char* server);

// A call that went out to `server` after outside content: counted unless the server says the tool only reads.
void ran(const char* server, const std::string& tool);
// The same of a call the AI provider ran itself, "<connector>__<tool>": what that tool does is not said there.
void ranAtProvider(const std::string& name);
void writeOwed();   // after the reply; nothing is written when nothing changed

std::string counts();   // AppLog::text, for the Safety page
std::string says();     // AppLog::says, for the cards

}  // namespace agent::applog
