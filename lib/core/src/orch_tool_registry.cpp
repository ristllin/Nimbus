#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/mcp_client.h"   // namespacedTool

#include <cstring>

#include "nimbus/orch/provider_slots.h"   // findProviderSlot - the provider label (CUM-538)
#include "nimbus/orch/wire_limits.h"     // kToolTextMax - the provider-bound text ceiling
#include "nimbus/utf8.h"                 // utf8Repair / utf8ClipNoted - the tool-result boundary

using ArduinoJson::DeserializationError;
using ArduinoJson::JsonArray;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonObjectConst;
using ArduinoJson::JsonVariantConst;

namespace nimbus {
namespace orch {

void ToolRegistry::add(const std::string& name, const std::string& description,
                       ToolHandler handler, const std::string& schemaJson, const char* ownerNote) {
  for (auto& t : tools_) {
    if (t.name == name) {  // replace in place (stable position)
      t.description = description;
      t.handler = std::move(handler);
      t.schemaJson = schemaJson;
      t.alsoReads.clear();
      t.ownerNote = ownerNote;
      return;
    }
  }
  tools_.push_back(Tool{name, description, schemaJson, std::move(handler)});
  tools_.back().ownerNote = ownerNote;
}

void ToolRegistry::setAdminOnly(const std::string& name, bool v) {
  for (auto& t : tools_)
    if (t.name == name) { t.adminOnly = v; return; }
  // Unknown name: no-op on purpose (see the header) - a renamed tool stays
  // advertised and handler-refused rather than disappearing everywhere.
}

bool ToolRegistry::isAdminOnly(const std::string& name) const {
  const Tool* t = find(name);
  return t && t->adminOnly;
}

void ToolRegistry::setClass(const std::string& name, const ToolClass& c) {
  for (auto& t : tools_)
    if (t.name == name) {
      t.hasClass = true;
      t.cls = c;
      t.cls.group = toolGroupName(c.group);   // never a caller's temporary
      return;
    }
}

ToolClass ToolRegistry::classOf(const std::string& name) const {
  const Tool* t = find(name);
  return (t && t->hasClass) ? t->cls : toolClassFor(name);
}

void ToolRegistry::setRouter(const std::string& name, bool v) {
  for (auto& t : tools_)
    if (t.name == name) { t.router = v; return; }
}

bool ToolRegistry::isRouter(const std::string& name) const {
  const Tool* t = find(name);
  return t && t->router;
}

void ToolRegistry::setRemoteSchema(const std::string& name, bool v) {
  for (auto& t : tools_)
    if (t.name == name) { t.remoteSchema = v; return; }
}

const char* ToolRegistry::ownerNote(const std::string& name) const {
  const Tool* t = find(name);
  return t && t->ownerNote ? t->ownerNote : "";
}

bool ToolRegistry::remoteSchema(const std::string& name) const {
  const Tool* t = find(name);
  return t && t->remoteSchema;
}

namespace {
// The head loop's spelling of a registry name: '.' -> '_'.
bool sameFolded(const std::string& reg, const std::string& spelled) {
  if (reg.size() != spelled.size()) return false;
  for (size_t i = 0; i < reg.size(); ++i)
    if ((reg[i] == '.' ? '_' : reg[i]) != spelled[i]) return false;
  return true;
}
}  // namespace

std::string ToolRegistry::resolveName(const std::string& spelled) const {
  if (spelled.empty()) return std::string();
  if (find(spelled)) return spelled;
  std::string hit;
  for (const auto& t : tools_) {
    if (!sameFolded(t.name, spelled)) continue;
    if (!hit.empty()) return std::string();   // two tools spell the same: neither is guessed
    hit = t.name;
  }
  return hit;
}

const Tool* ToolRegistry::find(const std::string& name) const {
  for (const auto& t : tools_) if (t.name == name) return &t;
  return nullptr;
}
bool ToolRegistry::has(const std::string& name) const { return find(name) != nullptr; }

bool ToolRegistry::remove(const std::string& name) {
  for (size_t i = 0; i < tools_.size(); ++i) {
    if (tools_[i].name == name) {
      tools_.erase(tools_.begin() + i);
      setPolicy(name, Verdict::allow());  // drop any lingering static policy
      return true;
    }
  }
  return false;
}

// Takes the names that begin with `prefix` out of setUnread's.
static void dropUnread(std::string& names, const std::string& prefix) {
  for (size_t at = 0; at < names.size();) {
    const size_t next = names.find('\n', at) + 1;
    if (names.compare(at, prefix.size(), prefix) == 0) names.erase(at, next - at);
    else at = next;
  }
}

int ToolRegistry::removeByPrefix(const std::string& prefix) {
  if (prefix.empty()) return 0;
  dropUnread(unread_, prefix);
  int removed = 0;
  for (size_t i = 0; i < tools_.size();) {
    if (tools_[i].name.rfind(prefix, 0) == 0) {
      std::string name = tools_[i].name;
      tools_.erase(tools_.begin() + i);
      setPolicy(name, Verdict::allow());
      ++removed;
    } else {
      ++i;
    }
  }
  return removed;
}

const ToolRegistry::GateEntry* ToolRegistry::gateFor(const std::string& name) const {
  for (const auto& g : gates_) if (g.name == name) return &g;
  return nullptr;
}

void ToolRegistry::setGate(const std::string& name, std::function<bool()> open,
                           const std::string& reason, const char* code) {
  for (size_t i = 0; i < gates_.size(); ++i) {
    if (gates_[i].name != name) continue;
    if (open) gates_[i] = GateEntry{name, std::move(open), reason, code};
    else gates_.erase(gates_.begin() + i);
    return;
  }
  if (open) gates_.push_back(GateEntry{name, std::move(open), reason, code});
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
void ToolRegistry::setGateLine(const std::string& name, std::function<std::string()> line) {
  for (GateEntry& g : gates_)
    if (g.name == name) g.line = std::move(line);
}
#endif

bool ToolRegistry::gateOpen(const std::string& name) const {
  const GateEntry* g = gateFor(name);
  return !g || g->open();
}

std::vector<ToolInfo> ToolRegistry::manifest() const {
  std::vector<ToolInfo> out;
  out.reserve(tools_.size());
  for (const auto& t : tools_)
    if (gateOpen(t.name)) out.push_back(ToolInfo{t.name, t.description});
  return out;
}

std::vector<ToolRegistry::Spec> ToolRegistry::toolSpecs() const {
  std::vector<Spec> out;
  out.reserve(tools_.size());
  // Carry the schema through (manifest() drops it): each adapter wraps these into
  // its provider's function-tool shape. Normalize an empty/blank schema to "{}" so
  // a consumer that parses it always gets a valid object schema.
  for (const auto& t : tools_) {
    if (!gateOpen(t.name)) continue;   // CUM-508: a closed gate is not advertised
    std::string schema = t.schemaJson.empty() ? "{}" : t.schemaJson;
    out.push_back(Spec{t.name, t.description, schema});
  }
  return out;
}

std::vector<ToolRegistry::Spec> ToolRegistry::toolSpecsFor(const Principal& who) const {
  const bool admin = who.perms().manageTenants;
  if (admin) return toolSpecs();
  std::vector<Spec> out;
  out.reserve(tools_.size());
  const JsonObjectConst noArgs;   // a call with no arguments (a null view, no allocation)
  for (const auto& t : tools_) {
    if (t.adminOnly) continue;   // not callable by this caller -> not advertised
    if (!gateOpen(t.name)) continue;   // prerequisite missing right now (CUM-508)
    if (accessFor(t.name, noArgs, who).kind != Verdict::Allow) continue;   // refused to this caller
    out.push_back(Spec{t.name, t.description, t.schemaJson.empty() ? "{}" : t.schemaJson});
  }
  return out;
}

void ToolRegistry::setPolicy(const std::string& name, Verdict v) {
  for (size_t i = 0; i < policies_.size(); ++i) {
    if (policies_[i].name == name) {
      if (v.kind == Verdict::Allow) policies_.erase(policies_.begin() + i);
      else                          policies_[i].verdict = std::move(v);
      return;
    }
  }
  if (v.kind != Verdict::Allow) policies_.push_back(PolicyEntry{name, std::move(v)});
}

ToolRegistry::Verdict ToolRegistry::policyFor(const std::string& name) const {
  for (const auto& p : policies_)
    if (p.name == name) return p.verdict;   // table entries are never Allow
  if (resolver_) {
    Verdict v = resolver_(name);
    if (v.kind != Verdict::Allow) return v;
  }
  return Verdict::allow();
}

ToolRegistry::Verdict ToolRegistry::accessFor(const std::string& name, JsonObjectConst args,
                                              const Principal& who) const {
  return access_ ? access_(name, args, who) : Verdict::allow();
}

bool ToolRegistry::offeredTo(const std::string& name, const Principal& who, bool now) const {
  const Tool* t = find(name);
  return t && !t->router && !(t->adminOnly && !who.perms().manageTenants) && mayOffer(name, who, now);
}

bool ToolRegistry::mayOffer(const std::string& name, const Principal& who, bool now) const {
  if (!gateOpen(name)) return false;
  if (now || !listing_) return policyFor(name).kind == Verdict::Allow && accessFor(name, JsonObjectConst(), who).kind == Verdict::Allow;
  for (const auto& p : policies_)
    if (p.name == name) return false;   // table entries are never Allow
  return listing_(name, who);
}

void ToolRegistry::setUnread(const std::string& server, const std::vector<std::string>& tools) {
  dropUnread(unread_, "mcp." + server + ".");
  for (const std::string& t : tools) unread_ += mcp::namespacedTool(server, t) + '\n';   // as registerServerTools names it
}

std::vector<std::string> ToolRegistry::unreadFor(const Principal& who, bool now) const {
  std::vector<std::string> out;
  for (size_t at = 0, end; listing_ && at < unread_.size(); at = end + 1) {
    end = unread_.find('\n', at);
    const std::string name = unread_.substr(at, end - at);
    if (!has(name) && mayOffer(name, who, now)) out.push_back(name);
  }
  return out;
}

namespace {
// Does this schema's top level name every argument its tool takes? External MCP tools
// register their server's inputSchema verbatim, so it may leave the list open by any JSON
// Schema means, and then an argument it does not name is not a wrong one.
bool schemaClosesArgs(JsonObjectConst schema) {
  if (!schema["properties"].is<JsonObjectConst>()) return false;
  JsonVariantConst more = schema["additionalProperties"];
  if (!more.isNull() && !(more.is<bool>() && !more.as<bool>())) return false;
  for (const char* widens : {"patternProperties", "anyOf", "oneOf", "allOf", "$ref", "$dynamicRef", "if",
                             "dependentSchemas", "unevaluatedProperties"})
    if (!schema[widens].isNull()) return false;
  return true;
}

bool namedIn(const std::string& csv, const char* name) {
  const std::string padded = "," + csv + ",";
  return padded.find("," + std::string(name) + ",") != std::string::npos;
}

// The call's argument names the tool neither lists nor reads, comma separated. A router
// checks its own arguments (ToolRegistry::setRouter).
std::string unknownArgs(const Tool& t, JsonObjectConst args) {
  if (t.router) return "";
  if (args.isNull() || args.size() == 0 || t.schemaJson.find("\"properties\"") == std::string::npos) return "";
  JsonDocument schema;
  if (deserializeJson(schema, t.schemaJson) || !schemaClosesArgs(schema.as<JsonObjectConst>())) return "";
  JsonObjectConst props = schema["properties"].as<JsonObjectConst>();
  std::string out;
  for (JsonPairConst kv : args)
    if (props[kv.key()].isNull() && !namedIn(t.alsoReads, kv.key().c_str()))
      out += (out.empty() ? "" : ", ") + std::string(kv.key().c_str());
  return out;
}
// E2-OWN1 (B1b): does `v` have the JSON type `type` names? An integer also accepts a whole number written with
// a fraction part; a type this check does not know passes.
bool hasJsonType(JsonVariantConst v, const char* type) {
  if (!std::strcmp(type, "string")) return v.is<const char*>();
  if (!std::strcmp(type, "boolean")) return v.is<bool>();
  if (!std::strcmp(type, "object")) return v.is<JsonObjectConst>();
  if (!std::strcmp(type, "array")) return v.is<ArduinoJson::JsonArrayConst>();
  if (!std::strcmp(type, "number")) return v.is<double>() && !v.is<bool>();
  if (!std::strcmp(type, "integer")) {
    if (v.is<bool>() || !v.is<double>()) return false;
    const double d = v.as<double>();
    // Inside the 64-bit range before the cast (review args-9): a larger number is not an integer the tools read.
    return d > -9.2e18 && d < 9.2e18 && d == (double)(long long)d;
  }
  return true;
}

// Does `value` have one of the types `type` declares (a name, or a list of names with "null" skipped)? `named`
// gets the declared type, or the allowed ones joined by '|'; a declaration with no type fits.
bool fitsDeclared(JsonVariantConst value, JsonVariantConst type, std::string& named) {
  if (type.is<const char*>()) {
    named = type.as<const char*>();
    return hasJsonType(value, named.c_str());
  }
  if (!type.is<ArduinoJson::JsonArrayConst>()) return true;
  bool fits = false;
  for (JsonVariantConst one : type.as<ArduinoJson::JsonArrayConst>()) {
    const char* n = one | "";
    if (!std::strcmp(n, "null")) continue;
    named += (named.empty() ? "" : "|") + std::string(n);
    fits = fits || hasJsonType(value, n);
  }
  return fits || named.empty();
}

// Every argument of the call whose type its schema does not allow, each answered by `text`, joined by "; " (a weak
// model fixes them all in one round); "" when every one fits (or the tool is a router, a remote server's, or declares
// no types).
std::string wrongTypeArg(const Tool& t, JsonObjectConst args, const ToolRegistry::ArgTypeText& text) {
  if (!text || t.router || t.remoteSchema || args.isNull() || args.size() == 0) return "";
  if (t.schemaJson.find("\"type\"") == std::string::npos) return "";
  JsonDocument schema;
  if (deserializeJson(schema, t.schemaJson)) return "";
  JsonObjectConst props = schema["properties"].as<JsonObjectConst>();
  std::string out;
  for (JsonPairConst kv : args) {
    JsonVariantConst decl = props[kv.key()];
    if (decl.isNull() || kv.value().isNull()) continue;
    std::string named;
    if (!fitsDeclared(kv.value(), decl["type"], named))
      out += (out.empty() ? "" : "; ") + text(kv.key().c_str(), named, decl["description"] | "");
  }
  return out;
}

// What stops a call at its handler: none registered, or an argument of another type (E2-OWN1); "" to run it.
std::string beforeHandler(const Tool& t, const std::string& name, JsonObjectConst args,
                          const ToolRegistry::ArgTypeText& text) {
  if (!t.handler) return "tool has no handler: " + name;
  return wrongTypeArg(t, args, text);
}

// The access verdict for a call: a router's own call is allowed here, because each tool
// it reaches is checked by name, arguments and caller on its own dispatch.
ToolRegistry::Verdict routerOrAccess(const ToolRegistry& reg, const Tool& t, JsonObjectConst args,
                                     const Principal& who) {
  return t.router ? ToolRegistry::Verdict::allow() : reg.accessFor(t.name, args, who);
}
}  // namespace

std::string ToolRegistry::wrongArgs(const std::string& name, JsonObjectConst args) const {
  const Tool* const t = find(name);
  return t ? wrongTypeArg(*t, args, argTypeText_) : std::string();
}

void ToolRegistry::alsoReads(const std::string& name, std::initializer_list<const char*> args) {
  for (auto& t : tools_) {
    if (t.name != name) continue;
    for (const char* a : args) t.alsoReads += (t.alsoReads.empty() ? "" : ",") + std::string(a);
    return;
  }
}

static void noteIgnored(ToolResult& res, const std::string& ignored);

ToolResult ToolRegistry::dispatch(const std::string& name, JsonObjectConst args,
                                  const Principal& who) const {
  // Policy gate FIRST - a denied/gated tool must never reach its handler, and
  // this single funnel covers both direct dispatch and handleRpc's tools/call.
  Verdict v = policyFor(name);
  if (v.kind == Verdict::Deny)
    return ToolResult::fail(v.reason.empty() ? ("tool denied by policy: " + name) : v.reason);
  if (v.kind == Verdict::Gated)
    return ToolResult::fail(v.reason.empty()
                                ? ("tool gated pending owner approval: " + name)
                                : v.reason);
  const Tool* t = find(name);
  if (!t) return ToolResult::fail(unknownToolText(name, who));
  // Who is calling (action_rules.h): a refused caller never reaches the handler
  // and learns nothing about the tool's live gate (a router: see routerOrAccess).
  const Verdict a = routerOrAccess(*this, *t, args, who);
  if (a.kind != Verdict::Allow)
    return ToolResult::fail(a.reason.empty() ? ("not allowed for this caller: " + name) : a.reason);
  // CUM-508: a gated tool whose prerequisite is missing right now refuses with
  // its honest reason, never reaching a handler that would need it.
  const GateEntry* g = gateFor(name);
  if (g && !g->open()) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    if (g->line) return ToolResult{false, "", g->line(), g->code};
#endif
    return ToolResult{false, "", g->reason.empty() ? unavailableText(name) : g->reason, g->code};
  }
  const std::string stop = beforeHandler(*t, name, args, argTypeText_);
  if (!stop.empty()) return ToolResult::fail(stop);
  ToolResult res = t->handler(args, who);
  // A tool argument never disappears in silence, on any provider (VNC gap pass, 1 Nov).
  noteIgnored(res, unknownArgs(*t, args));
  return res;
}

std::string ToolRegistry::unavailableText(const std::string& name) { return "tool unavailable: " + name; }

static void noteIgnored(ToolResult& res, const std::string& ignored) {
  if (ignored.empty()) return;
  std::string& text = res.success ? res.output : res.error;
  text += (text.empty() ? "" : "\n") + std::string("(not read: ") + ignored + ": this tool has no such argument)";
}

// ---- unknown-tool recovery (CUM-538) ------------------------------------------

namespace {

// One orch_turn reply field (or retired alias) a head model may mistake for a
// tool. `field` is the reply field to use instead; `how` says how, in one clause;
// `tool` names a registry tool that does the same thing NOW (rendered in the
// caller's spelling, mentioned only when registered); `spawns` adds the live
// spawn room to the text.
struct TurnFieldHint {
  const char* alias;
  const char* field;
  const char* how;
  const char* tool;
  bool spawns;
};

const char kSpawnHow[] =
    "add {\"op\":\"spawn\",\"provider\":\"<provider>\",\"task\":\"<the request>\"} "
    "to its JSON list (a list of objects, never a string; every item needs a "
    "non-empty task) and finish the turn with orch_turn; the sub-agent starts "
    "right after";
const char kResultsHow[] =
    "sub-agent results arrive by themselves in [FRESH RESULTS] on an automatic "
    "turn, so there is nothing to wait for or poll";

const TurnFieldHint kTurnFields[] = {
    {"session_ops", "session_ops", kSpawnHow, nullptr, true},
    {"spawn", "session_ops", kSpawnHow, nullptr, true},
    {"session_spawn", "session_ops", kSpawnHow, nullptr, true},
    {"spawn_agent", "session_ops", kSpawnHow, nullptr, true},
    {"spawn_session", "session_ops", kSpawnHow, nullptr, true},
    {"start_agent", "session_ops", kSpawnHow, nullptr, true},
    {"session_tell", "session_ops",
     "a running sub-agent cannot be messaged, so spawn a new one with the follow-up",
     nullptr, true},
    {"session_poll", "session_ops", kResultsHow, nullptr, false},
    {"await", "session_ops", kResultsHow, nullptr, false},
    {"mem_write", "mem_write",
     "add {\"content\":\"<the fact>\"} to store it after this turn", "memory.write", false},
    {"mem_query", "mem_query",
     "add a search string and the results arrive next turn", "memory.search", false},
    {"memory", "memory", "it carries your running notes to the next turn", nullptr, false},
    {"scratchpad", "scratchpad", "set active/short/mid/long to update your plan",
     nullptr, false},
    {"device", "device", "add the device action there to apply it after this turn",
     "device.control", false},
    {"reply", "reply", "put your answer to the owner there", nullptr, false},
    {"ask", "ask", "put your question for the owner there", nullptr, false},
};

// Lowercase, with '.', '-' and ' ' folded to '_': session.ops, Session-Ops and
// session_ops are one name.
std::string foldName(const std::string& n) {
  std::string out = n;
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    else if (c == '.' || c == '-' || c == ' ') c = '_';
  }
  return out;
}

const TurnFieldHint* turnFieldFor(const std::string& name) {
  const std::string f = foldName(name);
  for (const auto& h : kTurnFields)
    if (f == h.alias) return &h;
  return nullptr;
}

// Registry names in the spelling this caller can call: the LAN MCP endpoint
// (its own kMcpNs principal) uses them dotted; the head loop advertises them with
// '.' -> '_' (loopToolName), and a dotted call from it still resolves exactly.
std::string spellFor(const Principal& who, const std::string& callerName,
                     const std::string& regName) {
  if (who.ns == kMcpNs || callerName.find('.') != std::string::npos) return regName;
  std::string out = regName;
  for (char& c : out)
    if (c == '.') c = '_';
  return out;
}

}  // namespace

bool ToolRegistry::isTurnFieldName(const std::string& name) {
  return turnFieldFor(name) != nullptr;
}

const char* ToolRegistry::turnFieldTool(const std::string& name) {
  const TurnFieldHint* h = turnFieldFor(name);
  return h ? h->tool : nullptr;
}

bool ToolRegistry::isSpawnFieldName(const std::string& name) {
  const TurnFieldHint* h = turnFieldFor(name);
  return h && h->how == kSpawnHow;
}

std::string ToolRegistry::callableNamesText(const std::string& name, const Principal& who) const {
  std::string list;
  int more = 0;
  for (const auto& s : toolSpecsFor(who)) {
    // A registry tool that is ALSO a reply-field alias (session.spawn/tell/poll)
    // is hidden from the head loop; never offer it here as callable.
    if (isTurnFieldName(s.name)) continue;
    const std::string n = spellFor(who, name, s.name);
    if (list.size() + n.size() + 2 > kUnknownToolListMax) { more++; continue; }
    if (!list.empty()) list += ", ";
    list += n;
  }
  if (list.empty()) return "No tools are callable right now.";
  std::string out = "Callable tools: " + list;
  if (more) out += " (+" + std::to_string(more) + " more)";
  return out + ".";
}

std::string ToolRegistry::unknownToolText(const std::string& name, const Principal& who) const {
  const int room = hints_.spawnRoom ? hints_.spawnRoom() : -1;
  const std::string roomText =
      room < 0 ? std::string()
               : " You can start up to " + std::to_string(room) + " sub-agents this turn.";
  // 1. A field of the orch_turn reply, not a tool.
  if (const TurnFieldHint* h = turnFieldFor(name)) {
    std::string out = name + " is not a tool. ";
    out += (foldName(name) == h->field)
               ? std::string("It is a field of your orch_turn reply: ")
               : std::string("Use the ") + h->field + " field of your orch_turn reply: ";
    out += h->how;
    if (h->tool && has(h->tool)) out += std::string(", or call ") + spellFor(who, name, h->tool) + " now";
    out += ".";
    if (h->spawns) out += roomText;
    return out;
  }
  // 2. A configured connector: it runs inside sub-agent jobs, never as a tool.
  const std::string prov = hints_.connectorProvider ? hints_.connectorProvider(name) : std::string();
  if (!prov.empty()) {
    const ProviderSlot* slot = findProviderSlot(prov.c_str());
    const char* label = slot ? slot->label : nullptr;
    if (!label)   // "any" or an unknown slug: no provider to name
      return name + " is a connector attached to sub-agent jobs, not a tool. Spawn a "
             "sub-agent with the request: a session_ops item {\"op\":\"spawn\",\"task\":"
             "\"<the request>\"} in your orch_turn reply." + roomText;
    return name + " is a connector attached to " + label + " sub-agent jobs, not a tool. "
           "Spawn a " + prov + " job with the request: a session_ops item {\"op\":\"spawn\","
           "\"provider\":\"" + prov + "\",\"task\":\"<the request>\"} in your orch_turn reply." +
           roomText;
  }
  // 3. Anything else: name what IS callable (bounded).
  return "unknown tool: " + name + ". " + callableNamesText(name, who);
}

namespace {
// Build a JSON-RPC error response string. `idJson` is the already-serialized id
// value ("null", a number, or a quoted string) so we echo the caller's id type.
std::string rpcError(const std::string& idJson, int code, const char* message) {
  JsonDocument d;
  d["jsonrpc"] = "2.0";
  JsonObject err = d["error"].to<JsonObject>();
  err["code"] = code;
  err["message"] = message;
  std::string out;
  // Serialize then splice the raw id (ArduinoJson can't hold "raw" easily here).
  serializeJson(d, out);
  // out looks like {"jsonrpc":"2.0","error":{...}} - insert "id":<idJson>, after
  // the opening brace so the response carries the caller's id.
  out.insert(1, "\"id\":" + idJson + ",");
  return out;
}
}  // namespace

std::string ToolRegistry::handleRpc(const std::string& requestJson,
                                    const Principal& who) const {
  JsonDocument req;
  DeserializationError e = deserializeJson(req, requestJson);
  if (e) return rpcError("null", -32700, "parse error");
  if (!req.is<JsonObject>()) return rpcError("null", -32600, "invalid request");

  // Capture the id as a serialized token so we echo its exact JSON type. A
  // request with NO id (or an explicit null) is a notification -> no response.
  // Serialize the id THROUGH ArduinoJson rather than hand-splicing quotes: a
  // string id containing a '"', '\\', or control char must be escaped, or the
  // response is malformed JSON. This endpoint is externally reachable (Ph4 LAN),
  // so a crafted id must never be able to inject structure into the reply.
  bool isNotification = req["id"].isNull();  // absent or explicit null
  std::string idJson = "null";
  if (!isNotification) {
    JsonVariantConst id = req["id"];
    if (id.is<const char*>() || id.is<long long>() || id.is<double>()) {
      serializeJson(id, idJson);  // "a\"b" -> "\"a\\\"b\"" (escaped); 7 -> "7"
    } else {
      isNotification = true;  // unusual id type (object/array/bool) -> notification
    }
  }

  const char* method = req["method"].is<const char*>() ? req["method"].as<const char*>() : "";
  if (!method[0]) {
    return isNotification ? std::string() : rpcError(idJson, -32600, "missing method");
  }

  std::string result;  // serialized "result" object contents

  if (std::string(method) == "ping") {
    result = "{}";
  } else if (std::string(method) == "tools/list") {
    JsonDocument d;
    JsonArray arr = d["tools"].to<JsonArray>();
    for (const auto& t : tools_) {
      if (!gateOpen(t.name)) continue;   // CUM-508: same listing rule as toolSpecs
      JsonObject o = arr.add<JsonObject>();
      o["name"] = t.name;
      o["description"] = t.description;
      // inputSchema is an embedded JSON document - parse the stored schema string
      // so it nests as an object, not a quoted string.
      JsonDocument sd;
      if (deserializeJson(sd, t.schemaJson) == DeserializationError::Ok)
        o["inputSchema"] = sd;
      else
        o["inputSchema"].to<JsonObject>();
    }
    serializeJson(d, result);
  } else if (std::string(method) == "tools/call") {
    JsonObjectConst params = req["params"].as<JsonObjectConst>();
    const char* name = params["name"].is<const char*>() ? params["name"].as<const char*>() : "";
    if (!name[0]) {
      return isNotification ? std::string() : rpcError(idJson, -32602, "missing tool name");
    }
    JsonObjectConst args = params["arguments"].as<JsonObjectConst>();  // null-safe view
    ToolResult r = dispatch(name, args, who);
    JsonDocument d;
    JsonArray content = d["content"].to<JsonArray>();
    JsonObject block = content.add<JsonObject>();
    block["type"] = "text";
    // The tool-result boundary: EVERY registry tool's text leaves here valid UTF-8
    // and under the provider string ceiling, whatever the tool did inside. One
    // torn character (a byte-offset snippet) used to ride every later request of
    // the turn and fail it on all three providers with a 400; a result over 64 KB
    // used to serialize as null and read as an empty success. Repair, then clip
    // with a visible note.
    std::string text = r.success ? r.output : r.error;
    utf8Repair(text);
    utf8ClipNoted(text, kToolTextMax);
    block["text"] = text;
    d["isError"] = !r.success;
    serializeJson(d, result);
  } else {
    return isNotification ? std::string() : rpcError(idJson, -32601, "method not found");
  }

  if (isNotification) return std::string();

  std::string out = "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":" + result + "}";
  return out;
}

}  // namespace orch
}  // namespace nimbus
