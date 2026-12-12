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
    // E2-Z17 (G39, ruling 130 item 10): the rest of engine 1's LAN-open file names, each onto the engine-2 tool
    // that does the same (its own access row): project and name become path, find and replace old and new.
    {"files.append", "append_file",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"text":{"type":"string"}},"required":["project","name","text"]})"},
    {"files.edit", "edit_file",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"find":{"type":"string"},"replace":{"type":"string"},"all":{"type":"boolean"},"count":{"type":"integer"},"line":{"type":"integer"}},"required":["project","name","find"]})"},
    {"files.delete", "delete_file",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"}},"required":["project","name"]})"},
    {"files.stat", "file_stat",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"}},"required":["project","name"]})"},
    {"files.share", "share_file",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"share":{"type":"boolean"}},"required":["project","name"]})"},
    {"files.fetch", "fetch_url",
     R"({"type":"object","properties":{"url":{"type":"string"},"project":{"type":"string"},"name":{"type":"string"}},"required":["url","project","name"]})"},
    {"files.pdf", "pdf_write",
     R"({"type":"object","properties":{"project":{"type":"string"},"name":{"type":"string"},"title":{"type":"string"},"text":{"type":"string"}},"required":["project","name","text"]})"},
};

// E2-Z17 (G39): engine 1's LAN-open names the host answers (McpLocal); with no host answer for one, one line says
// it is not available, never "unknown tool".
const char* const kNotOnEngine2[] = {"files.search", "skill.get", "memory.update", "memory.pin", "memory.episodic",
                                     "memory.archive"};

// E2-Z21 (G39): the listing rows of the names the host answers, engine 1's arguments.
struct LocalRow {
  const char* name;
  const char* description;
  const char* schema;
};
const LocalRow kLocalRows[] = {
    {"memory.search", "Search your long-term memory for facts relevant to a query.",
     R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})"},
    {"files.search", "Search the content of saved text documents for words; optional project scopes it.",
     R"({"type":"object","properties":{"query":{"type":"string"},"project":{"type":"string"}},"required":["query"]})"},
    {"skill.get", "Read a skill by id.", R"({"type":"object","properties":{"id":{"type":"string"}},"required":["id"]})"},
    // E2-Z24 (review item 9): engine 1's own arguments, the ones its handler (doEpisodic) reads.
    {"memory.episodic", "Search the conversation history.",
     R"({"type":"object","properties":{"text":{"type":"string"},"session":{"type":"string"},"kind":{"type":"string"},"limit":{"type":"integer"},"since_hours":{"type":"number"},"before_hours":{"type":"number"},"before":{"type":"string"}}})"},
    {"memory.archive", "Search or list archived memories; a restore is held for the owner's approval.",
     R"({"type":"object","properties":{"action":{"type":"string","enum":["search","list","restore"]},"query":{"type":"string"},"id":{"type":"string"}}})"},
    {"memory.update", "Ask to change a memory by id; held for the owner's approval.",
     R"({"type":"object","properties":{"id":{"type":"string"},"content":{"type":"string"}},"required":["id","content"]})"},
    {"memory.pin", "Ask to pin, unpin or delete a memory by id; held for the owner's approval.",
     R"({"type":"object","properties":{"id":{"type":"string"},"action":{"type":"string","enum":["pin","unpin","delete"]}},"required":["id"]})"},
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
  } else {   // E2-Z17: project/name as path, the rest as they are (find, replace as old, new)
    out["path"] = projectPath(in["project"] | "", in["name"] | "");
    for (ArduinoJson::JsonPairConst kv : in) {
      const std::string k = kv.key().c_str();
      if (k == "project" || k == "name" || (k == "offset" && oldName != "files.read")) continue;
      out[k == "find" ? "old" : k == "replace" ? "new" : k.c_str()] = kv.value();
    }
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

// tools/list with the names the host answers added (engine 1's names and arguments): memory.search, and since
// E2-Z21 files.search, skill.get, memory.episodic, memory.archive, memory.update and memory.pin.
bool answered(const LocalRow& r, const McpLocal& l) {
  const std::string n = r.name;
  if (n == "memory.search") return (bool)l.search;
  if (n == "files.search") return (bool)l.fileSearch;
  if (n == "skill.get") return (bool)l.skillGet;
  if (n == "memory.update" || n == "memory.pin") return (bool)l.holdNote;
  return (bool)l.readMemory;   // memory.episodic, memory.archive
}

std::string withSearchRow(const std::string& resp, const McpLocal& local) {
  ArduinoJson::JsonDocument d;
  if (deserializeJson(d, resp) != ArduinoJson::DeserializationError::Ok) return resp;
  ArduinoJson::JsonArray tools = d["result"]["tools"].as<ArduinoJson::JsonArray>();
  if (tools.isNull()) return resp;
  for (const LocalRow& r : kLocalRows) {
    if (!answered(r, local)) continue;
    ArduinoJson::JsonObject o = tools.add<ArduinoJson::JsonObject>();
    o["name"] = r.name;
    o["description"] = r.description;
    ArduinoJson::JsonDocument sd;
    deserializeJson(sd, r.schema);
    o["inputSchema"] = sd;
  }
  std::string out;
  serializeJson(d, out);
  return out;
}

// E2-Z21 (G39): engine 1's read-only LAN names on what engine 2 has: files.search on the file search (its
// project scope), skill.get on the stored skill's text, memory.episodic and memory.archive's search and list on
// engine 1's own handlers. False: not one of them, or the host has no answer for it.
bool engine1Read(const std::string& name, ArduinoJson::JsonObjectConst a, const McpLocal& l, std::string& text,
                 bool& failed) {
  if (name == "files.search" && l.fileSearch) return text = l.fileSearch(a["query"] | "", a["project"] | "", failed), true;
  if (name == "skill.get" && l.skillGet) return text = l.skillGet(a["id"] | "", failed), true;
  const bool restore = std::string(a["action"] | "") == "restore";
  if ((name == "memory.episodic" || (name == "memory.archive" && !restore)) && l.readMemory) {
    std::string args;
    ArduinoJson::JsonDocument mapped;   // E2-Z24 (review item 9): the E2-Z21 listing's query and days, as engine 1's
    mapped.set(a);
    if (name == "memory.episodic" && a["query"].is<const char*>() && !a["text"].is<const char*>()) {
      mapped["text"] = a["query"];
      mapped.remove("query");
    }
    if (name == "memory.episodic" && a["days"].is<double>() && !a["since_hours"].is<double>()) {
      mapped["since_hours"] = a["days"].as<double>() * 24;
      mapped.remove("days");
    }
    serializeJson(mapped, args);
    return text = l.readMemory(name, args, failed), true;
  }
  return false;
}

// E2-Z21 (G39, ruling 132 item 2): engine 1's LAN memory changes (memory.update, memory.pin, memory.archive
// restore) become a note HELD for the owner's approval that names the change; an outside client never changes
// memory by itself.
bool heldChange(const std::string& name, ArduinoJson::JsonObjectConst a, const McpLocal& l, std::string& text,
                bool& failed) {
  if (!l.holdNote) return false;
  const std::string id = a["id"] | "";
  std::string change;
  if (name == "memory.update") change = "Change memory " + id + " to: " + std::string(a["content"] | "");
  else if (name == "memory.pin") change = std::string(a["action"] | "pin") + " memory " + id;
  else if (name == "memory.archive" && std::string(a["action"] | "") == "restore") change = "Restore archived memory " + id;
  else return false;
  if (id.empty()) return failed = true, text = name + ": an id is needed", true;
  return text = l.holdNote(keyOf(change), change, failed), true;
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
  std::string gone;
  if (mcpLocalAnswer(body, McpLocal{}, gone)) return gone;   // E2-Z17: a name engine 2 has no tool for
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
  std::string text;
  if (engine1Read(name, args, local, text, failed) || heldChange(name, args, local, text, failed))
    return out = localResult(req, text, failed), true;
  for (const char* gone : kNotOnEngine2)
    if (name == gone) return out = localResult(req, name + " is not available on this device's engine", true), true;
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

std::string mcpWithSearchRow(const std::string& resp, const McpLocal& local) { return withSearchRow(resp, local); }

std::string mcpWithAliases(const std::string& body, const McpRpc& rpc, const McpLocal& local) {
  std::string out;
  if (mcpLocalAnswer(body, local, out)) return out;
  bool listing = false;
  const std::string req = mcpAliasRequest(body, listing);
  out = mcpAliasResponse(rpc(req), listing);
  return listing ? withSearchRow(out, local) : out;
}

}  // namespace orch
}  // namespace nimbus
