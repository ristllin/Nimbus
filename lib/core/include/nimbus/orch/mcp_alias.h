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
// none, so a LAN memory.write gets the note tool's own refusal line, unless the host answers it (McpLocal below:
// a held note, ruling 132 item 2); memory.search likewise; session.* and results.* stay unknown (docs/mcp.md).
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

// Lane E2-Z8 (ruling 132 item 2): two names the host answers itself. memory.search {query}: engine 2's search
// as the LAN connection may read it (the device: the earlier engine's memories of the connection's own
// namespace, as engine 1's LAN search read them; it has no conversation and no notes). memory.write {content}:
// a note HELD for the owner's approval (never one that takes effect by itself). Each returns the result text;
// `failed` set on a refusal. Null: the alias above (memory.write) or unknown (memory.search).
// E2-Z21 (G39): the rest of engine 1's LAN names. files.search {query, project}: the file search; skill.get {id}:
// the stored skill's text; memory.episodic and memory.archive (search, list): engine 1's own read-only handlers,
// `argsJson` as the client sent it. memory.update, memory.pin and memory.archive restore go through holdNote as
// a note naming the change, held for the owner's approval. A null hook: that name says it is not available.
struct McpLocal {
  std::function<std::string(const std::string& query, bool& failed)> search;
  std::function<std::string(const std::string& key, const std::string& content, bool& failed)> holdNote;
  std::function<std::string(const std::string& query, const std::string& project, bool& failed)> fileSearch;
  std::function<std::string(const std::string& id, bool& failed)> skillGet;
  std::function<std::string(const std::string& name, const std::string& argsJson, bool& failed)> readMemory;
};
std::string mcpWithAliases(const std::string& body, const McpRpc& rpc, const McpLocal& local);
// The same for a route that dispatches in its own scope (E2-Z14): true with `out` when the host answered;
// a tools/list answer gets the memory.search row with mcpWithSearchRow.
bool mcpLocalAnswer(const std::string& body, const McpLocal& local, std::string& out);
std::string mcpWithSearchRow(const std::string& resp, const McpLocal& local);   // the rows of the hooks set

}  // namespace orch
}  // namespace nimbus
