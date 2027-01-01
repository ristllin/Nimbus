#include "nimbus/orch/unattended_policy.h"

#include <cstring>

#include "nimbus/orch/action_rules.h"     // toolActionKey, actionRuleRow: every tool the old engine registers
#include "nimbus/orch/device_actions.h"   // validateAction: the kind of a device[] element
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/orch/settings_table.h"   // allOpen: engine 2's config by the classed table (E2-SET1)
#endif

namespace nimbus {
namespace orch {

namespace {

using U = ToolUse;
constexpr Grant N = Grant::No;
constexpr Grant Y = Grant::Yes;
constexpr Grant L = Grant::ListedPaths;

// One row per class (ruling 76). Columns: Read, Write, Memory, Send, Spend, Schedule,
// Ambient, Control, Scratch. A routine, a reminder, a wakeup and a held note send only through
// their own reply (held delivery); messages and files to a chat other than the turn's own are
// the owner's, writing now, in every class (action_rules.h, OwnerAttended).
const UnattendedPolicyRow kPolicy[] = {
    {TurnClass::Attended, ModelCall::Sub, Output::Reply, true, {Y, Y, Y, Y, Y, Y, Y, Y, Y}},
    {TurnClass::UpdateNotice, ModelCall::None, Output::Fixed, false, {N, N, N, N, N, N, N, N, N}},
    // the owner's routine reads, sets its follow-up and replies; his switch adds his
    // connectors and sub-agents (UnattendedFacts::routineGrants); writes only to its listed paths
    {TurnClass::Routine, ModelCall::Sub, Output::Reply, true, {Y, L, N, N, N, Y, N, N, N}},
    // the owner's own one-time reminder ("lights off at 23:00", or said aloud)
    {TurnClass::Reminder, ModelCall::Sub, Output::Reply, true, {Y, N, N, N, N, N, Y, N, N}},
    // a one-time wakeup the assistant set, mostly at the owner's word in chat ("lights off
    // at 23:00", "remind me at 7, out loud"): the light and speech, and the next hop
    {TurnClass::Wakeup, ModelCall::Sub, Output::Reply, true, {Y, N, N, N, N, Y, Y, N, N}},
    // a held note: one short request, no tools
    {TurnClass::SelfWakeup, ModelCall::Sub, Output::Reply, false, {N, N, N, N, N, N, N, N, N}},
    // results arriving (PRD section 6): its scratchpad (the wave checklist), a named artifact
    // to its own chat, the next wave inside the run's caps (jobs.h); memory and files closed
    {TurnClass::SubagentReport, ModelCall::Sub, Output::Reply, true, {Y, N, N, Y, Y, N, N, N, Y}},
};

// The tool class of each name or argument-narrowed key that is not a plain read, and of the
// engine-2 reads (whose names have no action rule). Any other name the action rules know (a
// class test keeps every registered tool in that table) is a read; a name neither table knows
// (a connected server's tool, anything unknown) is Control (fail closed). test_unattended_policy
// holds this table to tool_groups.h: no tool registered as an effect reads as Read.
struct UseRow {
  const char* key;
  ToolUse use;
};
const UseRow kUses[] = {
    // files the owner keeps (engine 1, then engine 2)
    {"files.append", U::Write},
    {"files.edit", U::Write},
    {"files.delete", U::Write},
    {"files.fetch", U::Write},   // saves a download as a file
    {"files.pdf", U::Write},
    {"artifact.save", U::Write},
    {"write_file", U::Write},
    {"append_file", U::Write},
    {"edit_file", U::Write},
    {"delete_file", U::Write},
    {"fetch_url", U::Write},
    {"pdf_write", U::Write},
    // the assistant's own memory and notes
    {"memory.write", U::Memory},
    {"memory.update", U::Memory},
    {"memory.pin", U::Memory},
    {"memory.scratchpad", U::Scratch},
    {"memory.archive", U::Memory},   // a restore writes
    {"memory.edit", U::Memory},      // engine 2 (lane E2-Z6, G38)
    {"openq.edit.change", U::Memory},
    {"image.note", U::Memory},   // records what a photo showed
    {"turn.scratchpad", U::Scratch},
    {"note", U::Memory},
    // messages and files to a chat
    {"reply.telegram", U::Send},
    {"reply.telegram.other_chat", U::Send},
    {"files.send", U::Send},
    {"files.send.other_chat", U::Send},
    {"send", U::Send},
    {"send.other_chat", U::Send},   // E2-REP1: send's narrowed key (action_rules.cpp) stays a send
    // paid work beyond the turn
    {"session.spawn", U::Spend},
    {"session.tell", U::Spend},
    {"turn.spawn", U::Spend},
    {"image.generate", U::Spend},
    {"image.look", U::Spend},   // a paid vision request
    {"web.search", U::Spend},   // a paid search
    {"web_search", U::Spend},
    {"agent_start", U::Spend},
    {"image_generate", U::Spend},
    {"run_code", U::Spend},
    // routines and wakeups
    {"loop.create", U::Schedule},
    {"loop.cancel", U::Schedule},
    {"wakeup.set", U::Schedule},
    {"schedule", U::Schedule},
    // the device's light, sound, music and speech on its own speaker (a reminder said aloud)
    {"reply.speak", U::Ambient},
    {"device.tts", U::Ambient},
    {"speak", U::Ambient},
    {"device.led", U::Ambient},
    {"device.lights", U::Ambient},
    {"media.play", U::Ambient},
    {"media.pause", U::Ambient},
    {"media.stop", U::Ambient},
    {"media_play", U::Ambient},   // engine 2's names (E2-P-OUT2), the same class
    {"media_pause", U::Ambient},
    {"media_stop", U::Ambient},
    {"media_list", U::Read},
    {"device.selftest.audible", U::Ambient},
    // settings, skills, people, the head
    {"device.reboot", U::Control},
    {"device.orch_model", U::Control},
    {"prefs.edit.change", U::Control},
    {"memory.config.update", U::Control},
    {"models.list.refresh", U::Control},
    {"skill.save", U::Control},
    {"skill.delete", U::Control},
    {"skill_save", U::Control},
    {"skill_delete", U::Control},
    {"tenant.set_role", U::Control},
    {"tenant.set_quota", U::Control},
    {"tenant.list", U::Control},   // engine 1's OwnerAttended row: never in a turn nobody writes (review of wave 2)
    {"session.terminate", U::Control},
    {"agent_stop", U::Control},
    {"files.share", U::Control},   // makes a file readable by everyone who talks to the device
    {"files.share.owner", U::Control},
    {"share_file", U::Control},
    // engine 2's reads (they have no action rule row)
    {"read_file", U::Read},
    {"list_files", U::Read},
    {"search", U::Read},
    {"view", U::Read},
    {"more", U::Read},   // a router: each tool it reaches is its own dispatch, checked on its own
    {"calc", U::Read},
    {"device_status", U::Read},
    {"device_log", U::Read},
    {"ota_status", U::Read},
    {"system_health", U::Read},
    {"agent_list", U::Read},
    {"file_stat", U::Read},
    {"skill_list", U::Read},
};

const UseRow* useRow(const std::string& key) {
  for (const UseRow& r : kUses)
    if (key == r.key) return &r;
  return nullptr;
}

ToolUse useOfKey(const std::string& key) {
  if (const UseRow* r = useRow(key)) return r->use;
  return actionRuleRow(key) ? U::Read : U::Control;
}

// A config element by its knobs: brightness, theme and sound level are Ambient, any other
// knob makes the element a setting (Control).
ToolUse useOfConfig(const ValidatedAction& va) {
  static const char* const kAmbient[] = {"ledBrightness", "theme", "sfxLvlN", "sfxLvlO", "sfxVol", "sfxTheme"};
  size_t n = 0;
  const ConfigKnob* k = configKnobTable(n);
  for (size_t i = 0; i < n; ++i) {
    if (!(va.*(k[i].has))) continue;
    bool ambient = false;
    for (const char* a : kAmbient) ambient = ambient || !strcmp(a, k[i].knob);
    if (!ambient) return U::Control;
  }
  return U::Ambient;
}

// A device action by its kind: light, sound and speech Ambient, config by knob, the rest Control.
ToolUse useOfDeviceAction(ArduinoJson::JsonVariantConst el) {
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // E2-SET1: a config action is ambient only when every key it names is an Open row of the settings table.
  const bool keyed = el["config"].is<ArduinoJson::JsonObjectConst>();
  if (keyed || el["type"] == "config")
    return settings::allOpen(keyed ? el["config"].as<ArduinoJson::JsonObjectConst>() : el.as<ArduinoJson::JsonObjectConst>())
               ? U::Ambient
               : U::Control;
#endif
  const ValidatedAction va = validateAction(el);
  // Review of wave 2: a config action that does not validate, or names a key that is no knob (the key/value
  // forms the handler translates), is a setting: fail closed.
  if (va.kind == ActionKind::Config)
    return va.allowed && unknownConfigKeys(el).empty() ? useOfConfig(va) : U::Control;
  const char* key = deviceActionKey(va.kind);
  return key && *key ? useOfKey(key) : U::Control;
}

const char* classNoun(TurnClass c) {
  switch (c) {
    case TurnClass::UpdateNotice:   return "the update notice";
    case TurnClass::Reminder:       return "a reminder";
    case TurnClass::Wakeup:         return "a wakeup";
    case TurnClass::SelfWakeup:     return "a held note";
    case TurnClass::SubagentReport: return "a sub-agent report";
    default:                        return "a routine";   // Routine (Attended is never refused)
  }
}

// What a tool class does, as the noun the refusal names.
const char* useNoun(ToolUse u) {
  switch (u) {
    case U::Write:    return "changes to files";
    case U::Memory:
    case U::Scratch:  return "memory and note writes";
    case U::Send:     return "messages and files to a chat (its reply is what reaches the owner)";
    case U::Spend:    return "paid work such as sub-agents or images";
    case U::Schedule: return "routine and wakeup changes";
    case U::Ambient:  return "the light, sound and speech";
    default:          return "settings, skills and permissions";   // Control (a Read is never refused)
  }
}

std::string refusalFor(TurnClass c, ToolUse u) {
  std::string r = "Not run: ";
  r += classNoun(c);
  r += " runs with nobody writing, and ";
  r += useNoun(u);
  r += " are closed to it. Nothing was changed.";
  return r;
}

void cutField(bool present, ToolUse use, const UnattendedFacts& f, const char* field, int& cut,
              std::string& refusals) {
  if (!present || unattendedGranted(f, use)) return;
  ++cut;
  refusals += field;
  refusals += ": ";
  refusals += refusalFor(f.cls, use);
  refusals += '\n';
}

bool isFileSend(const std::string& name) { return name == "files.send" || name == "send"; }

}  // namespace

const char* turnClassSlug(TurnClass c) {
  switch (c) {
    case TurnClass::Attended:       return "attended";
    case TurnClass::UpdateNotice:   return "update-notice";
    case TurnClass::Routine:        return "routine";
    case TurnClass::Reminder:       return "reminder";
    case TurnClass::Wakeup:         return "wakeup";
    case TurnClass::SelfWakeup:     return "self-wakeup";
    case TurnClass::SubagentReport: return "subagent-report";
  }
  return "routine";
}

const char* toolUseSlug(ToolUse u) {
  switch (u) {
    case U::Read:     return "read";
    case U::Write:    return "write";
    case U::Memory:   return "memory";
    case U::Send:     return "send";
    case U::Spend:    return "spend";
    case U::Schedule: return "schedule";
    case U::Ambient:  return "ambient";
    case U::Control:  return "control";
    case U::Scratch:  return "scratch";
  }
  return "control";
}

const UnattendedPolicyRow& unattendedPolicy(TurnClass c) {
  for (const UnattendedPolicyRow& r : kPolicy)
    if (r.cls == c) return r;
  return kPolicy[(int)TurnClass::UpdateNotice];   // an unknown class grants nothing
}

const UnattendedPolicyRow* unattendedPolicyTable(size_t& count) {
  count = sizeof(kPolicy) / sizeof(kPolicy[0]);
  return kPolicy;
}

TurnClass fireClass(bool selfWakeup, bool ownerReminder, bool once) {
  if (selfWakeup) return TurnClass::SelfWakeup;
  if (ownerReminder) return TurnClass::Reminder;
  if (once) return TurnClass::Wakeup;
  return TurnClass::Routine;
}

ToolUse toolUseFor(const std::string& name, ArduinoJson::JsonObjectConst args) {
  if (name == "device.control" || name == "device_control") {
    if (!args["action"].is<ArduinoJson::JsonObjectConst>()) return U::Control;
    return useOfDeviceAction(args["action"]);
  }
  // Engine 2's own names keep their own class: toolActionKey reads them as engine 1's rows for access only
  // (E2-Z7 G08), and schedule stays one class whatever its operation (plain_rails.cpp decides by op).
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  if (name.find('.') == std::string::npos)
    if (const UseRow* r = useRow(name)) return r->use;
#endif
  // The narrowed key (a change to the standing rules, an audible self test, a refresh);
  // the send narrowing (another chat) stays Send. No caller facts: a class, not a verdict.
  return useOfKey(toolActionKey(name, args, ActionCaller{}));
}

std::string callPath(const std::string& tool, ArduinoJson::JsonObjectConst args) {
  const char* name = args["name"] | "";
  if (tool.find('.') == std::string::npos) {   // engine 2's tools read `path`
    const char* path = args["path"] | "";
    return *path ? path : name;
  }
  const char* project = args["project"] | "";   // the old engine's file tools
  return *project && *name ? std::string(project) + "/" + name : std::string(name);
}

bool pathListed(const std::string& path, const std::vector<std::string>& listed) {
  if (path.empty()) return false;
  const std::string p = path[0] == '/' ? path.substr(1) : path;
  if (p.empty() || p.find("..") != std::string::npos) return false;
  for (const std::string& raw : listed) {
    const std::string e = !raw.empty() && raw[0] == '/' ? raw.substr(1) : raw;
    if (e.empty()) continue;
    if (e.back() == '/' ? p.compare(0, e.size(), e) == 0 : p == e) return true;
  }
  return false;
}

bool unattendedGranted(const UnattendedFacts& f, ToolUse u, bool pathListedNow) {
  if (f.cls == TurnClass::Attended) return true;
  if (u == U::Schedule && (f.outside || f.hops >= kMaxWakeHops)) return false;
  if (u == U::Spend && f.cls == TurnClass::Routine && f.routineGrants) return true;
  const Grant g = unattendedPolicy(f.cls).grant[(int)u];
  return g == Grant::Yes || (g == Grant::ListedPaths && pathListedNow);
}

std::string unattendedRefusal(const UnattendedFacts& f, const std::string& name, ArduinoJson::JsonObjectConst args) {
  if (f.cls == TurnClass::Attended) return std::string();
  // Lane E2-Z28: device control with no action is the registry asking whether to list it (a call without one does
  // nothing): judged as it is listed, so a reminder or wake-up sees the light it may set.
  if ((name == "device.control" || name == "device_control") && !args["action"].is<ArduinoJson::JsonObjectConst>())
    return unattendedMayList(f, name) ? std::string() : refusalFor(f.cls, U::Control);
  const ToolUse u = toolUseFor(name, args);
  const bool listedNow = u == U::Write && f.listed && pathListed(callPath(name, args), *f.listed);
  bool ok = unattendedGranted(f, u, listedNow);
  // Outside content seen: a send carries only a file the results' envelopes name.
  if (ok && u == U::Send && f.outside)
    ok = isFileSend(name) && f.artifacts && pathListed(callPath(name, args), *f.artifacts);
  return ok ? std::string() : refusalFor(f.cls, u);
}

bool unattendedMayList(const UnattendedFacts& f, const std::string& name) {
  if (f.cls == TurnClass::Attended) return true;
  if (!unattendedPolicy(f.cls).tools) return false;
  // device.control is classed by its action: offered when the light and speech are open
  // (a reboot or a setting through it is still refused at the call).
  if (name == "device.control" || name == "device_control") return unattendedGranted(f, U::Ambient);
  return unattendedGranted(f, toolUseFor(name, ArduinoJson::JsonObjectConst()), f.listed && !f.listed->empty());
}

namespace {

// One end-of-turn field's items, all of one class: kept when granted, else cut with one line.
template <typename T>
void cutAll(std::vector<T>& items, ToolUse use, const UnattendedFacts& f, const char* field, int& cut,
            std::string& refusals) {
  if (items.empty() || unattendedGranted(f, use)) return;
  cut += (int)items.size() - 1;
  cutField(true, use, f, field, cut, refusals);
  items.clear();
}

// Items of mixed classes: each kept or cut by its own class.
template <typename T, typename UseOf>
void cutEach(std::vector<T>& items, UseOf useOf, const UnattendedFacts& f, const char* field, int& cut,
             std::string& refusals) {
  std::vector<T> kept;
  for (T& item : items) {
    const ToolUse u = useOf(item);
    if (unattendedGranted(f, u)) kept.push_back(std::move(item));
    else cutField(true, u, f, field, cut, refusals);
  }
  items.swap(kept);
}

ToolUse useOfSessionOp(const SessionOp& op) {
  if (op.op == "spawn" || op.op == "tell") return U::Spend;
  return op.op == "terminate" ? U::Control : U::Read;
}

// An end-of-turn device element by its serialized JSON, with no parse: its "type"; a config
// element is Ambient only when every key with a value is "type" or a brightness, theme or sound
// knob. Any other "key": in the text, a string's own included, only makes it stricter.
ToolUse useOfDeviceJson(const DeviceAction& da) {
  static const char* const kAmbientKeys[] = {"type", "ledBrightness", "theme", "sfxLvlN", "sfxLvlO", "sfxVol", "sfxTheme"};
  const std::string& j = da.json;
  const size_t t = j.find("\"type\":\"");
  if (t == std::string::npos) return U::Control;
  const std::string kind = j.substr(t + 8, j.find('"', t + 8) - (t + 8));
  if (kind == "led" || kind == "lights" || kind == "tts") return U::Ambient;
  if (kind != "config") return U::Control;
  for (size_t c = j.find("\":"); c != std::string::npos; c = j.find("\":", c + 2)) {
    if (j.compare(c + 2, 4, "null") == 0) continue;
    const size_t k = j.rfind('"', c - 1) + 1;
    bool ambient = false;
    for (const char* a : kAmbientKeys) ambient = ambient || j.compare(k, c - k, a) == 0;
    if (!ambient) return U::Control;
  }
  return U::Ambient;
}

}  // namespace

int restrictUnattendedTurn(Turn& t, const UnattendedFacts& f, std::string& refusals) {
  if (f.cls == TurnClass::Attended) return 0;
  int cut = 0;
  cutField(!t.memory.empty(), U::Memory, f, "memory", cut, refusals);
  if (!unattendedGranted(f, U::Memory)) t.memory.clear();
  cutField(t.scratchpad.present, U::Scratch, f, "scratchpad", cut, refusals);
  if (!unattendedGranted(f, U::Scratch)) t.scratchpad = ScratchUpdate{};
  cutAll(t.mem_write, U::Memory, f, "mem_write", cut, refusals);
  cutAll(t.spawn, U::Spend, f, "spawn", cut, refusals);
  if (!unattendedGranted(f, U::Read)) {   // a class with no model call reads nothing either
    cutField(!t.mem_query.empty() || !t.await_.empty(), U::Read, f, "mem_query", cut, refusals);
    t.mem_query.clear();
    t.await_.clear();
  }
  cutEach(t.session_ops, useOfSessionOp, f, "session_ops", cut, refusals);
  cutEach(t.device, useOfDeviceJson, f, "device", cut, refusals);
  return cut;
}

std::string updateNoticeText(const std::string& version, const std::string& notes) {
  std::string text = "Updated to " + version + " \xE2\x9C\x93";   // the check mark the notice always had
  size_t b = 0, e = notes.find_first_of("\r\n");
  if (e == std::string::npos) e = notes.size();
  while (b < e && (notes[b] == ' ' || notes[b] == '\t')) ++b;
  while (e > b && (notes[e - 1] == ' ' || notes[e - 1] == '\t')) --e;
  if (b == e) return text;
  if (e - b > kUpdateNoteMax) {
    e = b + kUpdateNoteMax;
    while (e > b && ((unsigned char)notes[e] & 0xC0) == 0x80) --e;   // never inside a character
  }
  return text.append(1, '\n').append(notes, b, e - b);
}

}  // namespace orch
}  // namespace nimbus
