#include "nimbus/orch/tool_groups.h"

#include <algorithm>

#include "nimbus/orch/tool_registry.h"

#include <cstring>

using ArduinoJson::JsonArrayConst;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObjectConst;
using ArduinoJson::JsonPairConst;
using ArduinoJson::JsonVariantConst;

namespace nimbus {
namespace orch {

namespace {

using EC = EffectClass;

// The groups behind more, in tools-index order (PRD section 4). "memory" holds the old
// engine's memory administration, which engine 2 deletes; "connectors" is where a tool
// nobody declared lands (a connected server's remote tool).
const ToolGroup kGroups[] = {
    {"device", "device state, control, updates, self test, health, log"},
    {"agents", "sub-agent jobs"},
    {"files_admin", "file deletion, moves, downloads, sharing, stat, PDFs"},
    {"media", "images, speech, music"},
    {"code", "code in a sandbox"},   // E2-HAB1: a hosted instance alone registers a tool of it
    {"people", "who may use the device (admin only)"},
    {"models", "the providers' model lists"},
    {"docs", "the device's own documentation"},
    {"skills", "saved skills"},
    {"memory", "old-engine memory administration"},
    {ToolClass::kConnectorsGroup, "connected tool servers"},
};

// One row per tool: its group ("" always on) and its effect class. Taint is not here: it
// has one source, tool_taint.h. A lane registering a tool adds its row here (and its
// taint row there); a name with no row reads as connectors, outside, effect.
const ToolClassRow kRows[] = {
    // ---- engine 2, PRD section 4 (the plan; a row only lists once its tool registers) ----
    {"read_file", "", EC::Pure},
    {"write_file", "", EC::Effect},
    {"append_file", "", EC::Effect},
    {"edit_file", "", EC::Effect},
    {"list_files", "", EC::Pure},
    {"note", "", EC::Effect},
    {"search", "", EC::Pure},
    {"web_search", "", EC::Read},
    {"view", "", EC::Read},
    {"send", "", EC::Effect},
    {"schedule", "", EC::Effect},
    {"calc", "", EC::Pure},          // RB-REC8 registers it (ruling 42 item 3)
    {"agent_start", "", EC::Effect},  // always on in every pack; its jobs are behind more (agents)
    // Lane E2-C2: a found connector's tools and one read-only call (a changing tool is refused by its mark).
    {"connector_tools", "", EC::Read},
    {"connector_call", "", EC::Read},
    {"more", "", EC::Read},   // a router: callClass reads the class of the tool it reaches
    {"device_status", "device", EC::Read},
    {"device_control", "device", EC::Effect},
    {"ota_status", "device", EC::Read},
    {"system_health", "device", EC::Read},
    {"device_log", "device", EC::Read},
    {"agent_list", "agents", EC::Read},
    {"agent_stop", "agents", EC::Effect},
    {"delete_file", "files_admin", EC::Effect},
    {"fetch_url", "files_admin", EC::Effect},   // saves to path (Ruling 11)
    {"share_file", "files_admin", EC::Effect},
    {"file_stat", "files_admin", EC::Read},
    {"pdf_write", "files_admin", EC::Effect},
    {"image_generate", "media", EC::Effect},
    {"run_code", "code", EC::Effect},
    {"speak", "media", EC::Effect},
    {"media_play", "media", EC::Effect},    // E2-P-OUT2: the music player (src/sfx/music.cpp)
    {"media_pause", "media", EC::Effect},
    {"media_stop", "media", EC::Effect},
    {"media_list", "media", EC::Read},
    {"skill_list", "skills", EC::Read},
    {"skill_save", "skills", EC::Effect},
    {"skill_delete", "skills", EC::Effect},
    // ---- the old engine's registered tools, grouped by their PRD section 4 fate ----
    {"files.read", "", EC::Pure},
    {"files.list", "", EC::Pure},
    {"files.search", "", EC::Pure},
    {"files.append", "", EC::Effect},
    {"files.edit", "", EC::Effect},
    {"artifact.save", "", EC::Effect},
    {"files.send", "", EC::Effect},
    {"reply.telegram", "", EC::Effect},
    {"memory.write", "", EC::Effect},
    {"prefs.edit", "", EC::Effect},
    {"memory.search", "", EC::Pure},
    {"memory.episodic", "", EC::Pure},
    {"web.search", "", EC::Read},
    {"results.get", "", EC::Read},
    {"image.look", "", EC::Read},
    {"image.note", "", EC::Read},
    {"loop.create", "", EC::Effect},
    {"loop.cancel", "", EC::Effect},
    {"loop.list", "", EC::Read},
    {"wakeup.set", "", EC::Effect},
    {"device.status", "device", EC::Read},
    {"device.control", "device", EC::Effect},
    {"device.log", "device", EC::Read},
    {"device.selftest", "device", EC::Read},
    {"system.health", "device", EC::Read},
    {"ota.status", "device", EC::Read},
    {"session.spawn", "agents", EC::Effect},
    {"session.tell", "agents", EC::Effect},
    {"session.poll", "agents", EC::Read},
    {"session.terminate", "agents", EC::Effect},
    {"session.list", "agents", EC::Read},
    {"files.delete", "files_admin", EC::Effect},
    {"files.fetch", "files_admin", EC::Effect},
    {"files.share", "files_admin", EC::Effect},
    {"files.stat", "files_admin", EC::Read},
    {"files.pdf", "files_admin", EC::Effect},
    {"image.generate", "media", EC::Effect},
    {"reply.speak", "media", EC::Effect},
    {"media.list", "media", EC::Read},
    {"media.play", "media", EC::Effect},
    {"media.pause", "media", EC::Effect},
    {"media.stop", "media", EC::Effect},
    {"tenant.list", "people", EC::Read},
    {"tenant.set_role", "people", EC::Effect},
    {"tenant.set_quota", "people", EC::Effect},
    {"models.list", "models", EC::Read},
    {"docs.list", "docs", EC::Read},
    {"docs.online", "docs", EC::Read},
    {"docs.read", "docs", EC::Read},
    {"docs.search", "docs", EC::Read},
    {"skill.list", "skills", EC::Read},
    {"skill.get", "skills", EC::Read},
    {"skill.save", "skills", EC::Effect},
    {"skill.delete", "skills", EC::Effect},
    {"memory.update", "memory", EC::Effect},
    {"memory.pin", "memory", EC::Effect},
    {"memory.config", "memory", EC::Effect},
    {"memory.archive", "memory", EC::Effect},
    {"memory.scratchpad", "memory", EC::Effect},
    {"openq.edit", "memory", EC::Effect},
    {"memory.edit", "memory", EC::Effect},   // engine 2's one tool over memory.update/pin/delete/archive (E2-Z6)
    {"results.list", "memory", EC::Read},
};

constexpr size_t kDescMax = 240;   // a listed description (PRD section 4)
constexpr size_t kEchoMax = 64;    // a model-written name echoed in an error
constexpr size_t kSigMax = 200;    // one tool's signature (a connector's schema may be long)
// One argument's declared description in a listing (E2-OWN1). Engine 2's device.control action names every
// settings knob (450 B with the photo budget and the four spending figures, E2-PHO1 and E2-SPD1), so its
// listing would lose the led and lights shapes at 400; engine 1 keeps 400.
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
constexpr size_t kArgDescMax = 512;
#else
constexpr size_t kArgDescMax = 400;
#endif

}  // namespace

const char kMoreDescription[] = "List a group's tools with their arguments (group), or call one (name, args).";
const char kMoreSchema[] =
    R"({"type":"object","properties":{"group":{"type":"string"},"name":{"type":"string"},"args":{"type":"object"}}})";

const char* effectClassName(EffectClass e) {
  switch (e) {
    case EffectClass::Pure: return "pure";
    case EffectClass::Read: return "read";
    default:                return "effect";
  }
}

const ToolClassRow* toolClassRow(const std::string& name) {
  for (const ToolClassRow& r : kRows)
    if (name == r.name) return &r;
  return nullptr;
}

ToolClass toolClassFor(const std::string& name) {
  ToolClass c;
  c.taint = toolTaint(name);
  if (const ToolClassRow* r = toolClassRow(name)) {
    c.group = r->group;
    c.effect = r->effect;
  }
  return c;
}

const ToolClassRow* toolClassTable(size_t& count) {
  count = sizeof(kRows) / sizeof(kRows[0]);
  return kRows;
}

const ToolGroup* toolGroupTable(size_t& count) {
  count = sizeof(kGroups) / sizeof(kGroups[0]);
  return kGroups;
}

const char* toolGroupName(const char* name) {
  if (name && !name[0]) return "";
  for (const ToolGroup& g : kGroups)
    if (name && std::strcmp(name, g.name) == 0) return g.name;
  return ToolClass::kConnectorsGroup;
}

bool isToolGroup(const std::string& name) {
  for (const ToolGroup& g : kGroups)
    if (name == g.name) return true;
  return false;
}

std::string spelledFor(const Principal& who, const std::string& regName) {
  if (who.ns == kMcpNs) return regName;
  std::string out = regName;
  for (char& c : out)
    if (c == '.') c = '_';
  return out;
}

// ---- what a caller may reach -----------------------------------------------------------

namespace {

// Listed, and callable through more, for this caller in this turn: registered, not a router, its gate
// open, no policy refusal, not admin-only for a non-admin, and not refused by the access
// rules for a call with no arguments. A direct call checks all of these but admin-only
// (the handler refuses there), so more is never wider than a direct call.
bool reachable(const ToolRegistry& reg, const std::string& name, const Principal& who) { return reg.offeredTo(name, who, /*now=*/true); }

// The names of a list not read yet, and what a call reads that was written by the name alone.
const char kListUnread[] = "callable, arguments not read yet: ";
const char kUnfit[] = "Nothing was sent: this call was written before the tool's arguments were read. It takes ";

// Cut at most `max` bytes, never inside a UTF-8 character.
std::string clipUtf8(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
  return s.substr(0, n);
}

// One line of model-facing text: control characters (a connector's newline) become spaces,
// so a description can never forge another listing line.
std::string oneLine(std::string s) {
  for (char& c : s)
    if (static_cast<unsigned char>(c) < 0x20) c = ' ';
  return s;
}

// "name(path, limit?)": every argument with '?' on the optional ones, or with
// requiredOnly the required ones alone.
std::string signature(const std::string& spelled, const std::string& schemaJson, bool requiredOnly) {
  JsonDocument d;
  std::string out = spelled + "(";
  if (!deserializeJson(d, schemaJson)) {
    JsonArrayConst req = d["required"].as<JsonArrayConst>();
    auto required = [&req](const char* k) {
      for (JsonVariantConst v : req)
        if (v.is<const char*>() && std::string(v.as<const char*>()) == k) return true;
      return false;
    };
    bool first = true;
    for (JsonPairConst kv : d["properties"].as<JsonObjectConst>()) {
      const bool r = required(kv.key().c_str());
      if (requiredOnly && !r) continue;
      out += (first ? "" : ", ") + std::string(kv.key().c_str()) + (r ? "" : "?");
      first = false;
    }
  }
  if (out.size() > kSigMax) out = clipUtf8(out, kSigMax - 3) + "...";
  return oneLine(out) + ")";
}

// E2-OWN1 (B1a): every argument that is not a plain string, as " | name (type): description" in the schema's
// order (a type alone when it declares no description; each description clipped to kArgDescMax), so a listing
// shows an object argument's shape before the first call. Words come from the declaration itself.
std::string argDetails(const std::string& schemaJson) {
  JsonDocument d;
  std::string out;
  if (deserializeJson(d, schemaJson)) return out;
  for (JsonPairConst kv : d["properties"].as<JsonObjectConst>()) {
    JsonObjectConst p = kv.value().as<JsonObjectConst>();
    const char* type = p["type"] | "";
    if (!*type || std::strcmp(type, "string") == 0) continue;
    out += " | " + std::string(kv.key().c_str()) + " (" + type + ")";
    const char* desc = p["description"] | "";
    if (*desc) out += ": " + clipUtf8(oneLine(desc), kArgDescMax);
  }
  return out;
}

// Lines in order while they fit `cap` with room for a tail naming the rest; the tail is
// `tailLead` and the names that did not fit, itself clipped to the cap.
std::string fitLines(const std::vector<std::string>& lines, const std::vector<std::string>& names,
                     const std::string& tailLead, size_t cap) {
  std::string all;
  for (const std::string& l : lines) all += (all.empty() ? "" : "\n") + l;
  if (all.size() <= cap) return all;
  size_t reserve = tailLead.size() + 1;
  for (const std::string& n : names) reserve += n.size() + 2;
  if (reserve > cap / 2) reserve = cap / 2;
  std::string out, tail;
  for (size_t i = 0; i < lines.size(); i++) {
    if (tail.empty() && out.size() + lines[i].size() + 1 <= cap - reserve) {
      out += (out.empty() ? "" : "\n") + lines[i];
      continue;
    }
    tail += (tail.empty() ? tailLead : std::string(", ")) + names[i];
  }
  out += (out.empty() ? "" : "\n") + tail;
  return clipUtf8(out, cap);
}

const char* groupOf(const ToolRegistry& reg, const std::string& name) {
  const ToolClass c = reg.classOf(name);
  return c.group ? c.group : "";
}

// The tools of apps whose list is not read yet since the start (ToolRegistry::setUnread), as this caller spells them; "": none.
std::string unreadNames(const ToolRegistry& reg, const Principal& who, bool now) {
  std::string out;
  for (const std::string& n : reg.unreadFor(who, now)) out += (out.empty() ? "" : ", ") + spelledFor(who, n);
  return out;
}
// ... on the connectors' line of an index, behind what stands there.
void addUnread(std::string& line, const char* group, const ToolRegistry& reg, const Principal& who, bool now) {
  const std::string names = std::strcmp(group, ToolClass::kConnectorsGroup) == 0 ? unreadNames(reg, who, now) : std::string();
  if (!names.empty()) line += (line.empty() ? std::string(group) + ": " : std::string("; ")) + kListUnread + names;
}

// One tool as `more` lists it: "name(req, opt?): description" and its arguments.
std::string listingLine(const ToolRegistry& reg, const ToolRegistry::Spec& s, const Principal& who) {
  return signature(spelledFor(who, s.name), s.schemaJson, false) + ": " +
         clipUtf8(oneLine(who.owner ? s.description + reg.ownerNote(s.name) : s.description), kDescMax) +
         (reg.remoteSchema(s.name) ? std::string() : argDetails(s.schemaJson));
}

}  // namespace

std::string groupListing(const ToolRegistry& reg, const std::string& group, const Principal& who) {
  std::vector<std::string> lines, names;
  for (const ToolRegistry::Spec& s : reg.toolSpecs()) {
    if (group != groupOf(reg, s.name) || !reachable(reg, s.name, who)) continue;
    lines.push_back(listingLine(reg, s, who));
    names.push_back(spelledFor(who, s.name));
  }
  std::string unread = group == ToolClass::kConnectorsGroup ? unreadNames(reg, who, /*now=*/true) : std::string();
  if (!unread.empty()) lines.push_back(kListUnread + unread), names.push_back(unread);
  return fitLines(lines, names, "not shown: ", kMoreListMax);
}

namespace {
const char kAlsoBehind[] = "also behind more: ";   // the index's last line: the groups that did not fit
}  // namespace

std::string toolsIndex(const ToolRegistry& reg, const Principal& who) {
  const std::vector<ToolRegistry::Spec> specs = reg.toolSpecs();
  std::vector<std::string> lines, names;
  for (const ToolGroup& g : kGroups) {
    std::string line;
    for (const ToolRegistry::Spec& s : specs) {
      if (groupOf(reg, s.name) != std::string(g.name) || !reachable(reg, s.name, who)) continue;
      line += (line.empty() ? std::string(g.name) + ": " : std::string(", ")) +
              signature(spelledFor(who, s.name), s.schemaJson, true);
    }
    addUnread(line, g.name, reg, who, /*now=*/true);
    if (line.empty()) continue;
    lines.push_back(line);
    names.push_back(g.name);
  }
  return fitLines(lines, names, kAlsoBehind, kToolsIndexMax);
}

std::string groupsIndex(const ToolRegistry& reg, const Principal& who, const char* (*words)(const char* group), size_t room) {
  const std::vector<ToolRegistry::Spec> specs = reg.toolSpecs();
  std::vector<std::string> lines, names;
  for (const ToolGroup& g : kGroups) {
    // The connectors group holds the owner's own servers' tools, which no fixed words name: listed.
    const bool listed = std::strcmp(g.name, ToolClass::kConnectorsGroup) == 0;
    std::string line;
    for (const ToolRegistry::Spec& s : specs) {
      if (groupOf(reg, s.name) != std::string(g.name) || !reg.offeredTo(s.name, who)) continue;   // the index stands in the prefix
      if (!listed) {
        const char* w = words ? words(g.name) : nullptr;
        line = std::string(g.name) + ": " + (w && *w ? w : g.about);
        break;
      }
      line += (line.empty() ? std::string(g.name) + ": " : std::string(", ")) +
              signature(spelledFor(who, s.name), s.schemaJson, true);
    }
    addUnread(line, g.name, reg, who, /*now=*/false);
    if (line.empty()) continue;
    lines.push_back(line);
    names.push_back(g.name);
  }
  return fitLines(lines, names, kAlsoBehind, room);
}

// ---- more ---------------------------------------------------------------------------------

namespace {

std::string callableNames(const ToolRegistry& reg, const Principal& who) {
  std::string list;
  int more = 0;
  for (const ToolRegistry::Spec& s : reg.toolSpecs()) {
    if (!*groupOf(reg, s.name) || !reachable(reg, s.name, who)) continue;
    const std::string n = spelledFor(who, s.name);
    if (list.size() + n.size() + 2 > kMoreNamesMax) { more++; continue; }
    list += (list.empty() ? "" : ", ") + n;
  }
  const std::string unread = unreadNames(reg, who, /*now=*/true);
  if (!unread.empty() && list.size() + unread.size() + 2 <= kMoreNamesMax) list += (list.empty() ? "" : ", ") + unread;
  if (list.empty()) return "Nothing is behind more here.";
  return "Callable through more: " + list + (more ? " (+" + std::to_string(more) + " more)" : "") + ".";
}

std::string groupNames() {
  std::string out;
  for (const ToolGroup& g : kGroups) out += (out.empty() ? "" : ", ") + std::string(g.name);
  return out;
}

// The arguments more does not take, comma separated.
std::string strayKeys(JsonObjectConst args) {
  std::string out;
  for (JsonPairConst kv : args) {
    const std::string k = kv.key().c_str();
    if (k != "group" && k != "name" && k != "args") out += (out.empty() ? "" : ", ") + k;
  }
  return out;
}

// The registry name a reachable `name` stands for, or "" (unknown, hidden or a router).
std::string targetName(const ToolRegistry& reg, const std::string& spelled, const Principal& who) {
  const std::string reg_name = reg.resolveName(spelled);
  if (reg_name.empty() || reg.isRouter(reg_name)) return std::string();
  if (reg.isAdminOnly(reg_name) && !who.perms().manageTenants) return std::string();
  return reg_name;
}

std::string specSchema(const ToolRegistry& reg, const std::string& name) {
  for (const ToolRegistry::Spec& s : reg.toolSpecs())
    if (s.name == name) return s.schemaJson;
  return "{}";
}

ToolResult listFor(const ToolRegistry& reg, JsonVariantConst group, const Principal& who) {
  if (group.isNull()) {
    const std::string idx = toolsIndex(reg, who);
    return ToolResult::ok(idx.empty() ? std::string("Nothing is behind more here.") : idx);
  }
  if (!group.is<const char*>()) return ToolResult::fail("group must be a group name: " + groupNames() + ".");
  const std::string g = group.as<const char*>();
  if (!isToolGroup(g)) return ToolResult::fail("no group " + oneLine(clipUtf8(g, kEchoMax)) + ". Groups: " + groupNames() + ".");
  const std::string l = groupListing(reg, g, who);
  return ToolResult::ok(l.empty() ? "group " + g + ": nothing callable here." : l);
}

// One more call resolved without running anything: the registry name it calls, or an
// error. Listing leaves both empty. moreCall and moreTarget share it, so the class the
// rails see is the class of what really runs.
struct Resolved {
  std::string target;
  std::string error;
  bool lists = false;
};

Resolved resolveMore(const ToolRegistry& reg, JsonObjectConst args, const Principal& who) {
  Resolved r;
  const std::string stray = strayKeys(args);
  if (!stray.empty()) {
    r.error = "more takes group, name and args (the tool's arguments go in args); not read: " +
              oneLine(clipUtf8(stray, kEchoMax)) + ".";
    return r;
  }
  JsonVariantConst name = args["name"];
  if (name.isNull()) {
    r.lists = true;
    return r;
  }
  if (!name.is<const char*>()) {
    r.error = "name must be a tool name. " + callableNames(reg, who);
    return r;
  }
  const std::string spelled = name.as<const char*>();
  if (reg.isRouter(reg.resolveName(spelled))) {
    r.error = "more calls other tools, not itself.";
    return r;
  }
  r.target = targetName(reg, spelled, who);
  if (r.target.empty()) {
    r.error = "no tool " + oneLine(clipUtf8(spelled, kEchoMax)) + " behind more. " + callableNames(reg, who);
    return r;
  }
  JsonVariantConst inner = args["args"];
  if (!inner.isNull() && !inner.is<JsonObjectConst>()) {
    r.error = "args must be an object: " + signature(spelledFor(who, r.target), specSchema(reg, r.target), false) + ".";
    r.target.clear();
  }
  return r;
}

}  // namespace

ToolResult moreCall(const ToolRegistry& reg, JsonObjectConst args, const Principal& who) {
  const Resolved r = resolveMore(reg, args, who);
  if (!r.error.empty()) return ToolResult::fail(r.error);
  if (r.lists) return listFor(reg, args["group"], who);
  return reg.dispatch(r.target, args["args"].as<JsonObjectConst>(), who);
}

void registerMore(ToolRegistry& reg) {
  const ToolRegistry* r = &reg;
  reg.add(
      kMoreTool, kMoreDescription,
      [r](JsonObjectConst args, const Principal& who) { return moreCall(*r, args, who); }, kMoreSchema);
  reg.setRouter(kMoreTool);
}

namespace {
// Has `schema` every argument of the call, and the call every one it requires?
bool argsFit(JsonObjectConst schema, JsonObjectConst args) {
  for (JsonVariantConst v : schema["required"].as<JsonArrayConst>())
    if (args[v.as<const char*>() ? v.as<const char*>() : ""].isNull()) return false;
  const JsonObjectConst props = schema["properties"];
  for (JsonPairConst kv : args)
    if (!props.isNull() && props[kv.key()].isNull()) return false;
  return true;
}
Taint listingTaint(JsonVariantConst group) {
  if (group.is<const char*>() && std::string(group.as<const char*>()) != ToolClass::kConnectorsGroup)
    return Taint::Internal;
  return Taint::External;
}
}  // namespace

std::string argsUnfit(const ToolRegistry& reg, const std::string& name, JsonObjectConst args, const Principal& who) {
  JsonDocument schema;
  for (const ToolRegistry::Spec& s : reg.toolSpecs()) {
    if (s.name != name || deserializeJson(schema, s.schemaJson) || argsFit(schema.as<JsonObjectConst>(), args)) continue;
    return kUnfit + listingLine(reg, s, who);
  }
  return std::string();
}

MoreTarget moreTarget(const ToolRegistry& reg, JsonObjectConst args, const Principal& who) {
  const Resolved r = resolveMore(reg, args, who);
  MoreTarget t;
  t.lists = r.lists;
  // A listing changes nothing but is not suppressed (it follows gates and roles). It is
  // outside content when it can show a connector's own words: the connectors group, or
  // the index, which names every group.
  if (r.lists) t.cls = ToolClass{"", listingTaint(args["group"]), EffectClass::Read};
  else if (!r.target.empty()) t.cls = reg.classOf(t.name = r.target);
  return t;   // refused without running: the fail-closed class
}

ToolClass callClass(const ToolRegistry& reg, const std::string& name, JsonObjectConst args, const Principal& who) {
  const std::string regName = reg.resolveName(name);
  if (!regName.empty() && reg.isRouter(regName)) return moreTarget(reg, args, who).cls;
  return reg.classOf(regName.empty() ? name : regName);
}

}  // namespace orch
}  // namespace nimbus
