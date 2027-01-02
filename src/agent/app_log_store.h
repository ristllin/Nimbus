#pragma once
#include <string>
#include <vector>

#include "nimbus/orch/mcp_client.h"   // ToolDef

// app_log_store - the device's one AppLog (nimbus/orch/app_log.h, lane E2-ASK1): the checksum of each connected tool
// server's list, what each server says of its tools, and how often a tool that changes something, or does not say, ran
// after the turn had read outside content.
//
// In RAM (PSRAM) behind its own mutex; the file is /data/app_log.txt on the internal flash, read once at the first use. What
// each server said of its tools is in /data/app_tools.txt beside it, written only when a list is another than before; it can go
// at any time (the lists are read anew). A file that is there and could not be read is never written over.
// A call only counts in RAM. The file is written whole, at most 8 KB, at two moments: once when a turn that changed something
// has ended and its reply is out (writeOwed), and at once when an approval goes (approvals: on the web task, or on the task
// that answers /mcp deny). So a power cut or a restart in the middle of a reply loses that reply's counts, no more.
// Who can wait for that one write: the page's two routes, and the turn task, which also asks known() while it holds the
// card lock (connectors.cpp reconcileAndPick). Nothing under this mutex takes the card lock.
// Engine 2 only (tools/engine/engine2_only.txt).
namespace agent::applog {

// A server's tool list was just read, as it came (the turn task, no lock held).
void listRead(const char* server, const std::vector<nimbus::orch::mcp::ToolDef>& tools);
// The connectors as they are stored now (store::setConnectorsJson, whoever changed them): what was kept of an approval that is
// gone goes with it. Given anew, it starts with the list its server has then: known() is false until that is read.
void approvals(const char* connectors);
bool known(const char* server);
// Lane E2-ASK2: AppLog::accept, sum, news, changed, mark, reads, lets, reading.
void accept(const char* server);
std::string listSum(const char* server);
std::vector<std::string> news(const char* server);
bool listChanged(const char* server);
bool anyChanged();
std::string otherList(const char* server);
char mark(const char* server, const char* tool);
bool reads(const char* server, const char* tool);
bool lets(const char* server, const char* tool, const std::vector<std::string>& ticked);
bool reading(const char* server, std::vector<std::string>& tools);
std::vector<std::string> named(const char* server, bool given);   // E2-CURH: AppLog::named

// A call that went out to `server` after outside content: counted unless the server says the tool only reads.
void ran(const char* server, const std::string& tool);
// The same of a call the AI provider ran itself, "<connector>__<tool>": what that tool does is not said there.
void ranAtProvider(const std::string& name);
void writeOwed();   // after the reply, and in approvals(); nothing is written when nothing changed

std::string counts();   // AppLog::text, for the Safety page
std::string says();     // AppLog::says, for the cards

}  // namespace agent::applog
