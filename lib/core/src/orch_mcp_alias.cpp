#include "nimbus/orch/mcp_alias.h"

#include <ArduinoJson.h>

#include <cctype>
#include <cstring>
#include <vector>

namespace nimbus {
namespace orch {

namespace {

// One alias: engine 1's name, engine 2's tool and engine 1's arguments (its schema as an outside client knows it).
struct Alias {
  const char* oldName;
  const char* tool;
  const char* schema;
};

const Alias kAliases[] = {
    {"memory.write", "note", R"({"type":"object","properties":{"content":{"type":"string"}},"required":["content"]})"},
    {"files.read", "read_file",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"offset":{"type":"integer"}},"required":["project","name"]})"},
    {"files.list", "list_files", R"({"type":"object","properties":{"project":{"type":"string"}}})"},
    {"skill.list", "skill_list", R"({"type":"object","properties":{}})"},
};

const Alias* aliasFor(const std::string& name) {
  for (const Alias& a : kAliases)
    if (name == a.oldName) return &a;
  return nullptr;
}

// A note key from the content's first words: a-z0-9 runs joined by '-', at most 32 bytes ("note" when none).
std::string keyOf(const std::string& content) {
  std::string key;
  bool gap = false;
  for (char ch : content) {
    const char c = char(std::tolower((unsigned char)ch));
    const bool word = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (!word) {
      gap = !key.empty();
      continue;
    }
    if (gap && key.size() + 2 > 32) break;
    if (gap) key += '-';
    gap = false;
    if (key.size() >= 32) break;
    key += c;
  }
  return key.empty() ? std::string("note") : key;
}

std::string projectPath(const char* project, const char* name) {
  return std::string(project) + "/" + name;
}

// engine 1's arguments as engine 2's tool takes them.
void mapArgs(const std::string& oldName, ArduinoJson::JsonObjectConst in, ArduinoJson::JsonObject out) {
  if (oldName == "memory.write") {
    const std::string content = in["content"] | "";
    out["op"] = "set";
    out["key"] = keyOf(content);
    out["value"] = content;
  } else if (oldName == "files.read") {
    out["path"] = projectPath(in["project"] | "", in["name"] | "");
    if (in["offset"].is<int>()) out["offset"] = in["offset"].as<int>();
  } else if (oldName == "files.list") {
    const std::string project = in["project"] | "";
    if (!project.empty()) out["prefix"] = project + "/";
  }
}

// tools/list: each alias whose engine-2 tool is listed, under engine 1's name and arguments.
std::string withAliasRows(const std::string& resp) {
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, resp) != ArduinoJson::DeserializationError::Ok) return resp;
  ArduinoJson::JsonArray tools = d["result"]["tools"].as<ArduinoJson::JsonArray>();
  if (tools.isNull()) return resp;
  std::vector<std::pair<const Alias*, std::string>> add;
  for (ArduinoJson::JsonObject t : tools)
    for (const Alias& a : kAliases)
      if (std::strcmp(t["name"] | "", a.tool) == 0) add.emplace_back(&a, std::string(t["description"] | ""));
  for (const auto& r : add) {
    ArduinoJson::JsonObject o = tools.add<ArduinoJson::JsonObject>();
    o["name"] = r.first->oldName;
    o["description"] = r.second;
    ArduinoJson::JsonDocument sd;
    deserializeJson(sd, r.first->schema);
    o["inputSchema"] = sd;
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

// One tools/call answered here, in the registry's shape (handleRpc): one text block and isError.
std::string localResult(const ArduinoJson::JsonDocument& req, const std::string& text, bool failed) {
  ArduinoJson::JsonDocument d;
  d["jsonrpc"] = "2.0";
  d["id"] = req["id"];
  ArduinoJson::JsonObject block = d["result"]["content"].to<ArduinoJson::JsonArray>().add<ArduinoJson::JsonObject>();
  block["type"] = "text";
  block["text"] = text;
  d["result"]["isError"] = failed;
  std::string out;
  serializeJson(d, out);
  return out;
}

// tools/list with memory.search added (engine 1's name, description and arguments) when the host answers it.
std::string withSearchRow(const std::string& resp) {
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, resp) != ArduinoJson::DeserializationError::Ok) return resp;
  ArduinoJson::JsonArray tools = d["result"]["tools"].as<ArduinoJson::JsonArray>();
  if (tools.isNull()) return resp;
  ArduinoJson::JsonObject o = tools.add<ArduinoJson::JsonObject>();
  o["name"] = "memory.search";
  o["description"] = "Search your long-term memory for facts relevant to a query.";
  ArduinoJson::JsonDocument sd;
  deserializeJson(sd, R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})");
  o["inputSchema"] = sd;
  std::string out;
  serializeJson(d, out);
  return out;
}

}  // namespace

std::string mcpAliasRequest(const std::string& body, bool& listing) {
  listing = false;
  ArduinoJson::JsonDocument req;
  if (deserializeJson(req, body) != ArduinoJson::DeserializationError::Ok) return body;
  const std::string method = req["method"] | "";
  listing = method == "tools/list";
  if (method != "tools/call") return body;
  const Alias* a = aliasFor(req["params"]["name"] | "");
  if (!a) return body;
  ArduinoJson::JsonObjectConst args = req["params"]["arguments"].as<ArduinoJson::JsonObjectConst>();
  ArduinoJson::JsonDocument call;
  call["jsonrpc"] = "2.0";
  call["id"] = req["id"];
  call["method"] = "tools/call";
  call["params"]["name"] = a->tool;
  mapArgs(a->oldName, args, call["params"]["arguments"].to<ArduinoJson::JsonObject>());
  std::string out;
  serializeJson(call, out);
  return out;
}

std::string mcpAliasResponse(const std::string& resp, bool listing) { return listing ? withAliasRows(resp) : resp; }

std::string mcpWithAliases(const std::string& body, const McpRpc& rpc) {
  bool listing = false;
  const std::string req = mcpAliasRequest(body, listing);
  return mcpAliasResponse(rpc(req), listing);
}

// Lane E2-Z8 (ruling 132 item 2): memory.search and memory.write answered by the host itself, in the
// registry's shape. False: not one of them (the caller dispatches the request).
bool mcpLocalAnswer(const std::string& body, const McpLocal& local, std::string& out) {
  ArduinoJson::JsonDocument req;
  if (deserializeJson(req, body) != ArduinoJson::DeserializationError::Ok) return false;
  if (std::string(req["method"] | "") != "tools/call") return false;
  const std::string name = req["params"]["name"] | "";
  ArduinoJson::JsonObjectConst args = req["params"]["arguments"].as<ArduinoJson::JsonObjectConst>();
  bool failed = false;
  if (name == "memory.search" && local.search) {
    out = localResult(req, local.search(args["query"] | "", failed), failed);
    return true;
  }
  if (name == "memory.write" && local.holdNote) {
    const std::string content = args["content"] | "";
    out = localResult(req, local.holdNote(keyOf(content), content, failed), failed);
    return true;
  }
  return false;
}

std::string mcpWithSearchRow(const std::string& resp) { return withSearchRow(resp); }

std::string mcpWithAliases(const std::string& body, const McpRpc& rpc, const McpLocal& local) {
  std::string out;
  if (mcpLocalAnswer(body, local, out)) return out;
  bool listing = false;
  const std::string req = mcpAliasRequest(body, listing);
  out = mcpAliasResponse(rpc(req), listing);
  return listing && local.search ? withSearchRow(out) : out;
}

}  // namespace orch
}  // namespace nimbus
