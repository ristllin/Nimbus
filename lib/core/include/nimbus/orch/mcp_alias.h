#pragma once
// mcp_alias - lane E2-Z7 (G39, ruling 130 item 10): engine 1's tool names on engine 2's LAN /mcp endpoint, so an
// existing outside MCP client keeps working for a release. Only the /mcp JSON-RPC surface sees them; they are
// never registered, so no model request on the device lists them.
//
//   memory.write {content}           -> note {op:set, key from the content's first words, value: content}
//   files.read {project,name,offset} -> read_file {path: project/name, offset}
//   files.list {project}             -> list_files {prefix: project/}
//   skill.list                       -> skill_list
//
// tools/list adds each alias whose engine-2 tool is listed, with the engine-2 tool's own description and
// engine 1's arguments. Every alias call is an ordinary call of the engine-2 tool: the access rows, the
// handler's own line and the result are that tool's. Notes are kept per person, and the LAN connection is
// none, so a LAN memory.write gets the note tool's own refusal line; memory.search, session.* and results.*
// have no engine-2 tool the LAN may call and stay unknown (docs/mcp.md).
// Portable, host-tested (test_mcp_alias).
#include <functional>
#include <string>

namespace nimbus {
namespace orch {

using McpRpc = std::function<std::string(const std::string& body)>;

// One /mcp request with engine 1's names read as engine 2's: `rpc` answers the (rewritten) request.
std::string mcpWithAliases(const std::string& body, const McpRpc& rpc);
// The same in two steps, for a caller that dispatches the request itself in its own scope (the device's /mcp
// route, under its WebLock, lane E2-Z14): the request as engine 2 takes it (`listing`: a tools/list), then the
// answer with the alias rows added to a listing.
std::string mcpAliasRequest(const std::string& body, bool& listing);
std::string mcpAliasResponse(const std::string& resp, bool listing);

}  // namespace orch
}  // namespace nimbus
