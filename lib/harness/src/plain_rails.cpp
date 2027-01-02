// The safety rails on the plain engine (plain/rails.h, lane RB-RL; PRD section 8.1).
#include "nimbus/harness/plain/rails.h"

#include <ArduinoJson.h>

#include <cstring>
#include <initializer_list>
#include <string>

#include "nimbus/harness/jobs.h"   // kOutsideContentOpen: the one fence (RB-Q2a)
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/action_rules.h"   // actionRuleRow
#include "nimbus/orch/notes.h"          // kApprovedElsewhere
#include "nimbus/orch/mcp_client.h"     // serverOf: a remote tool server's tool
#include "nimbus/orch/path_rules.h"
#include "nimbus/orch/schedule_tool.h"   // kOutsideEvent
#include "nimbus/orch/tool_groups.h"   // kMoreTool

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
namespace tx = nimbus::orch::tx;
using Use = orch::ToolUse;
using Verdict = RailVerdict;
using Args = RailArgs;

// THE table: what a turn that read outside content may still do. The class of a call is
// RB-Q2a's toolUseFor (one classification for both rails); the first row that matches decides;
// a call no row matches is refused. A row naming a tool comes before its class's catch-all row.
const RailRow kTaintExemptions[] = {
    // An app's tool (a tool server's) that only reads runs; one that changes something waits for the owner's tap (lane E2-ASK2,
    // the owner's ruling of 1 January 2027; until then every one ran, as on the released engine).
    {Use::Control, nullptr, Args::AppReads, Verdict::Allow},
    {Use::Control, nullptr, Args::Connector, Verdict::Pending},
    {Use::Read, orch::kMoreTool, Args::Listing, Verdict::Allow},    // a listing of a group's tools
    {Use::Read, orch::kMoreTool, Args::Any, Verdict::Refuse},       // a `more` call whose target is not known
    {Use::Read, nullptr, Args::Any, Verdict::Allow},                // reads change nothing
    {Use::Write, nullptr, Args::Any, Verdict::Allow},               // the owner's files; every write says what changed
    {Use::Spend, "agent_start", Args::ReportTurn, Verdict::Allow},  // a report turn's next wave: the run's caps bound it
    {Use::Spend, "agent_start", Args::Any, Verdict::Pending},       // a task written after outside text, run with the owner's connectors
    {Use::Spend, nullptr, Args::Any, Verdict::Allow},               // web search, an image
    {Use::Ambient, nullptr, Args::Any, Verdict::Allow},             // the light and speech on the device
    {Use::Send, nullptr, Args::ThisChat, Verdict::Allow},           // to this chat
    {Use::Send, "send", Args::OtherChat, Verdict::Pending},         // to another person
    {Use::Schedule, "schedule", Args::ScheduleList, Verdict::Allow},
    {Use::Schedule, "schedule", Args::FixedReminder, Verdict::Allow},     // 'look it up and remind me at 7'
    {Use::Schedule, "schedule", Args::ScheduleChange, Verdict::Pending},  // a routine create or update
    {Use::Memory, nullptr, Args::Any, Verdict::Pending},            // note
    {Use::Scratch, nullptr, Args::Any, Verdict::Pending},
    {Use::Control, "skill_save", Args::Any, Verdict::Pending},
    {Use::Control, "share_file", Args::Any, Verdict::Pending},      // a link that anyone can open
};
constexpr size_t kRowCount = sizeof(kTaintExemptions) / sizeof(kTaintExemptions[0]);

bool onlyKeys(ArduinoJson::JsonObjectConst a, std::initializer_list<const char*> keys) {
  for (ArduinoJson::JsonPairConst kv : a) {
    bool known = false;
    for (const char* k : keys) known = known || std::strcmp(kv.key().c_str(), k) == 0;
    if (!known) return false;
  }
  return true;
}

// Whose call it is: its turn, and what the rig knows (RailsDeps; null: nothing, as for a rig with none).
struct Asker {
  const TurnCtx& turn;
  const RailsDeps* rig;
  AppTool app;   // of the call, when it is an app's tool
};

// Another chat of the owner's own, named in a turn he wrote: what is shown there he reads here anyway.
bool hisOther(const std::string& id, const Asker& who) {
  return who.rig && who.rig->samePerson && who.turn.who && who.turn.who->owner && personTrigger(who.turn.trigger) &&
         who.rig->samePerson(who.turn.chatId, id);
}

// No chat named (absent or ""), the turn's own (a string or a number), or another chat of the owner's. The tools' argument is
// `chat`; `chat_id`, the released engine's name for it, names one too (no tool here reads it): neither may be anyone else's.
bool ownChat(ArduinoJson::JsonVariantConst c, const Asker& who) {
  if (c.isNull()) return true;
  std::string id;
  if (c.is<const char*>()) id = c.as<const char*>();
  else if (c.is<long long>()) id = std::to_string(c.as<long long>());
  else return false;
  return id.empty() || id == who.turn.chatId || hisOther(id, who);
}
bool thisChat(ArduinoJson::JsonObjectConst a, const Asker& who) {
  return ownChat(a["chat"], who) && ownChat(a["chat_id"], who);
}

const std::initializer_list<const char*> kSendKeys = {"kind", "path", "ref", "text", "caption", "ask", "chat", "chat_id"};
// Another chat in the argument the tool reads, and nothing the owner's card could show otherwise than it would be sent.
bool otherChat(ArduinoJson::JsonObjectConst a) {
  return a["chat_id"].isNull() && (a["chat"].is<const char*>() || a["chat"].is<long long>()) && onlyKeys(a, kSendKeys);
}

std::string field(ArduinoJson::JsonObjectConst a, const char* key) {
  const char* v = a[key] | "";
  return v;
}

// An absent op reads as create.
bool isCreate(ArduinoJson::JsonObjectConst a) { return a["op"].isNull() || field(a, "op") == "create"; }
bool changeOp(ArduinoJson::JsonObjectConst a) { return isCreate(a) || field(a, "op") == "update"; }

// A new reminder only: an update names an id whose entry the rail cannot see (it may be a routine).
bool fixedReminder(ArduinoJson::JsonObjectConst a, const Asker& who) {
  return isCreate(a) && field(a, "kind") == "reminder" && !field(a, "text").empty() && thisChat(a, who) &&
         onlyKeys(a, {"op", "kind", "when", "text", "chat", "chat_id"});
}

bool argsMatch(RailArgs rule, ArduinoJson::JsonObjectConst a, const Asker& who) {
  switch (rule) {
    case Args::Any: return true;
    case Args::Listing: return a["name"].isNull();
    case Args::ThisChat: return thisChat(a, who) && onlyKeys(a, kSendKeys);
    case Args::OtherChat: return otherChat(a);
    case Args::ScheduleList: return field(a, "op") == "list";
    case Args::FixedReminder: return fixedReminder(a, who);
    case Args::ScheduleChange: return changeOp(a) && thisChat(a, who);
    case Args::AppReads:
    case Args::Connector: return false;   // read by name in rowMatches
    case Args::ReportTurn: return who.turn.trigger == Trigger::AgentResult;
  }
  return false;   // not a RailArgs value
}

// A name no static table knows (a tool the device declared at runtime with setClass): toolUseFor
// read it as Control by default, and its header says such a name reads by its registration class.
bool unplaced(const std::string& name) {
  return !orch::actionRuleRow(name) && !orch::toolClassRow(name) && !orch::toolTaintRow(name);
}

bool rowMatches(const RailRow& r, Use use, const ToolCall& call, ArduinoJson::JsonObjectConst a, const Asker& who) {
  if (r.args == Args::Connector || r.args == Args::AppReads)   // mcp.<server>.<tool>
    return !orch::mcp::serverOf(call.name).empty() && (r.args == Args::Connector || who.app.reads || who.app.free);
  if (r.use != use || (r.tool && call.name != r.tool)) return false;
  return argsMatch(r.args, a, who);
}

}  // namespace

// The family of a store path's folder (its first segment, made valid as the store makes it).
bool outsideFolder(const std::string& path) {
  const size_t from = !path.empty() && path[0] == '/' ? 1 : 0;
  const size_t slash = path.find('/', from);
  const std::string first = path.substr(from, slash == std::string::npos ? std::string::npos : slash - from);
  if (first.empty()) return false;
  return orch::othersFolder(orch::validSegmentFor(first, orch::kStoreProjectMax));
}

namespace {

// A call's arguments as the engine reads them (viewOf's nesting limit); "" is no arguments.
bool parseArgs(const std::string& json, ArduinoJson::JsonDocument& doc) {
  if (json.empty()) return !deserializeJson(doc, "{}");
  return !deserializeJson(doc, json, ArduinoJson::DeserializationOption::NestingLimit(64)) &&
         doc.is<ArduinoJson::JsonObjectConst>();
}

}  // namespace

const char* railVerdictSlug(RailVerdict v) {
  switch (v) {
    case Verdict::Allow: return "allow";
    case Verdict::Pending: return "pending";
    case Verdict::Refuse: return "refuse";
  }
  return "refuse";   // not a RailVerdict value
}

const RailRow* taintExemptions(size_t& count) {
  count = kRowCount;
  return kTaintExemptions;
}

bool itemOutside(const tx::Item& it) {
  switch (it.kind) {
    case tx::ItemKind::Assistant:   // sent here from a conversation that held outside content (E2-SML3)
    case tx::ItemKind::Result: return it.cls == tx::ResultClass::Outside;
    case tx::ItemKind::DeviceNote:   // a sub-agent's report; a routine's reply or a device notice the device fenced as outside
      return it.note == tx::NoteClass::Agent || it.cls == tx::ResultClass::Outside ||   // or its turn opened under the rails
             ((it.note == tx::NoteClass::Routine || it.note == tx::NoteClass::Notice) &&   // Notice: lane E2-NTC1
              it.x.find(agent::kOutsideContentOpen) != std::string::npos);
    case tx::ItemKind::User: return inputOutside(Trigger::Owner, it.x, it.parts);
    default: return false;
  }
}

bool turnItemOutside(const tx::Item& it) {
  if (it.kind != tx::ItemKind::TurnEnd) return itemOutside(it);
  for (const std::string& e : it.end.events)   // a list cut short (plain_deliver.cpp) may have lost it: closed
    if (e == orch::schedule::store::kOutsideEvent || e == "events:cut") return true;
  return false;
}

bool holdsOutside(const tx::TxArena& arena, uint64_t q, bool results, tx::Item& it) {
  for (size_t i = 0; i < arena.count(); ++i) {
    tx::ArenaEntry e;
    if (!arena.header(i, e).ok() || e.q <= q) continue;
    const bool may = e.kind == tx::ItemKind::DeviceNote || e.kind == tx::ItemKind::User ||
                     e.kind == tx::ItemKind::Assistant ||
                     (results && (e.kind == tx::ItemKind::Result || e.kind == tx::ItemKind::TurnEnd));
    if (may && arena.get(i, it).ok() && turnItemOutside(it)) return true;
  }
  return false;
}

bool inputOutside(Trigger trigger, const std::string& text, const std::vector<tx::Part>& parts) {
  const auto fenced = [](const std::string& s) { return s.find(agent::kOutsideContentOpen) != std::string::npos; };
  if (trigger == Trigger::AgentResult || fenced(text)) return true;
  for (const tx::Part& p : parts)   // an imported photo's note holds the message it came with
    if (p.kind == tx::PartKind::File || fenced(p.note)) return true;
  return false;
}

bool readsOutsidePath(const std::string& tool, const std::string& argsJson) {
  ArduinoJson::JsonDocument doc;
  if (!parseArgs(argsJson, doc)) return true;   // what the rail cannot read, the tool may: outside
  // These four read nothing: their answers are counts, sizes and line numbers. A refused edit_file quotes the line it was
  // pointed at only from the caller's own file (EditRequest::noQuote, lane E2-ASK1), never from one others wrote.
  for (const char* writer : {"write_file", "append_file", "edit_file", "delete_file"})
    if (tool == writer) return false;
  const ArduinoJson::JsonObjectConst a = doc.as<ArduinoJson::JsonObjectConst>();
  return outsideFolder(orch::callPath(tool, a)) || outsideFolder(field(a, "prefix"));
}

// The engine also opens a report turn tainted (inputOutside); the trigger is read here too so a turn
// context built elsewhere (a test, a binding) cannot leave it out.
bool turnTainted(const TurnCtx& turn) { return turn.tainted || turn.trigger == Trigger::AgentResult; }
bool afterOutside(const TurnCtx& turn) { return turn.outsideBefore || turn.trigger == Trigger::AgentResult; }

namespace {
DispatchTaint::Of s_dispatch;   // the call being dispatched (DispatchTaint)
}  // namespace
bool dispatchTainted() { return s_dispatch.tainted; }
bool dispatchAfterOutside() { return s_dispatch.before; }
bool dispatchShowsOutside() {
  if (s_dispatch.tainted) return true;
  if (s_dispatch.summaries)
    for (const tx::DigestEntry& d : *s_dispatch.summaries)   // a summary frames what it took from outside content
      if (d.text.find(texts::summarizer::kFrameOpen) != std::string::npos) return true;
  if (!s_dispatch.shown) return false;
  tx::Item it;
  return holdsOutside(*s_dispatch.shown, 0, /*results=*/true, it);
}
DispatchTaint::DispatchTaint(bool tainted, const tx::TxArena* shown, const std::vector<tx::DigestEntry>* summaries, bool before)
    : prev_(s_dispatch) {
  s_dispatch.tainted = tainted;
  s_dispatch.before = before;
  s_dispatch.shown = shown;
  s_dispatch.summaries = summaries;
}
DispatchTaint::~DispatchTaint() { s_dispatch = prev_; }

namespace {
// A call that no outside text came before asks all the same: a change in an app that asked within the last hour, and after the
// owner dropped an action every app's and a message to another person.
bool asksAnyway(const Asker& who, const ToolCall& call) {
  if (!orch::mcp::serverOf(call.name).empty()) return who.app.asks && !who.app.reads && !who.app.free;
  if (call.name != "send" || !who.rig || !who.rig->dropped || !who.rig->dropped()) return false;
  ArduinoJson::JsonDocument doc;
  return !parseArgs(call.argsJson, doc) || !thisChat(doc.as<ArduinoJson::JsonObjectConst>(), who);
}

// railFor, with the call's arguments left in `doc` (read only for a call that may not simply run).
Status verdictFor(const Asker& who, const ToolCall& call, bool declaredEffect, ArduinoJson::JsonDocument& doc,
                  RailVerdict& out, size_t* row) {
  out = Verdict::Allow;
  if (row) *row = kRowCount;
  const bool marked = who.rig && who.rig->marked && who.rig->marked();
  if (!afterOutside(who.turn) && !marked && !asksAnyway(who, call)) return Status::success();
  out = Verdict::Refuse;   // fail closed from here on
  if (!parseArgs(call.argsJson, doc)) return Status::success();
  const ArduinoJson::JsonObjectConst a = doc.as<ArduinoJson::JsonObjectConst>();
  Use use = orch::toolUseFor(call.name, a);
  if (use == Use::Control && !declaredEffect && unplaced(call.name)) use = Use::Read;
  for (size_t i = 0; i < kRowCount; ++i) {
    if (!rowMatches(kTaintExemptions[i], use, call, a, who)) continue;
    out = kTaintExemptions[i].verdict;
    if (row) *row = i;
    break;
  }
  return Status::success();
}
}  // namespace

Status railFor(const TurnCtx& turn, const ToolCall& call, bool declaredEffect, RailVerdict& out, size_t* row, const AppTool& app) {
  ArduinoJson::JsonDocument doc;
  return verdictFor(Asker{turn, nullptr, app}, call, declaredEffect, doc, out, row);
}

namespace {

// Lane E2-CCH2: the access rules refuse the call in this turn, as its own dispatch would; `why` gets their words.
bool closedHere(const RailsDeps& deps, const TurnCtx& turn, const std::string& name, const ArduinoJson::JsonDocument& args,
                std::string& why) {
  if (!deps.registry || !turn.who) return false;
  auto access = deps.registry->accessFor(name, args.as<ArduinoJson::JsonObjectConst>(), *turn.who);
  if (access.kind == orch::ToolRegistry::Verdict::Allow) return false;
  if (!access.reason.empty()) why.swap(access.reason);
  return true;
}

// No yes of his would make it run: what its tool answers to it anyway ("": it may run). It makes no card.
std::string neverRuns(const RailsDeps& deps, const std::string& name, const ArduinoJson::JsonDocument& args) {
  const ArduinoJson::JsonObjectConst a = args.as<ArduinoJson::JsonObjectConst>();
  if (name == "send" && field(a, "kind") == "photo" && !field(a, "ref").empty()) return texts::tool_results::kSendNoChat;   // a photo of this chat stays in it
  return deps.registry ? deps.registry->wrongArgs(name, a) : std::string();
}

AppTool appToolOf(const RailsDeps& deps, const std::string& tool) {
  return deps.app && !orch::mcp::serverOf(tool).empty() ? deps.app(tool) : AppTool{};
}

void note(const RailsDeps& deps, const TurnCtx& turn, const ToolCall& call, bool kept) {
  if (deps.noted) deps.noted(turn, call, kept);
}

std::string s_notKept;   // notKeptFor, for the call in hand

// A call he may approve: kept for his yes, or why it is not (it can never run, or there is no room for it).
DispatchDecision kept(const RailsDeps& deps, const DispatchCtx& dc, const ToolCall& call, const ArduinoJson::JsonDocument& args) {
  DispatchDecision d;
  d.verdict = DispatchVerdict::Refuse;
  d.text = neverRuns(deps, call.name, args);
  const bool never = !d.text.empty();
  if (!never) d.text = texts::tool_results::kRailNoPending;
  s_notKept.clear();
  const bool waits = !never && deps.pending && deps.pending(*dc.turn, call).ok();
  note(deps, *dc.turn, call, waits);
  if (!s_notKept.empty()) d.text.swap(s_notKept);
  if (!waits) return d;
  d.verdict = DispatchVerdict::Answer;
  d.text = texts::tool_results::kRailPending;
  if (dc.turn->who && !dc.turn->who->owner) d.text += orch::notes::kApprovedElsewhere;   // lane E2-SML4
  return d;
}

// The tool of an app a call names, itself or through `more`, and that the registry has not. "": any other call.
std::string notHere(const orch::ToolRegistry& reg, const ToolCall& call) {
  std::string name = call.name;
  if (reg.isRouter(reg.resolveName(name))) {   // the engine found nothing behind it
    ArduinoJson::JsonDocument args;
    name = parseArgs(call.argsJson, args) ? args["name"] | "" : "";
  }
  return orch::mcp::spelledNamespaced(name) && reg.resolveName(name).empty() ? name : std::string();
}

// The call as one to the tool it names, which the rig just made known. False: there is none, or not with these arguments.
bool reached(const orch::ToolRegistry& reg, const TurnCtx& turn, const std::string& name, ToolCall& call) {
  if (call.name == name) {
    call.name = reg.resolveName(name);
    return !call.name.empty();
  }
  ArduinoJson::JsonDocument args;
  if (!parseArgs(call.argsJson, args)) return false;
  call.name = orch::moreTarget(reg, args.as<ArduinoJson::JsonObjectConst>(), turn.who ? *turn.who : orch::Principal()).name;
  call.argsJson = "{}";
  if (args["args"].is<ArduinoJson::JsonObjectConst>()) call.argsJson.clear(), serializeJson(args["args"], call.argsJson);
  return !call.name.empty();
}

// A call to an app's tool that is not here. After a restart the app's list may not be read yet: the rig reads it in this call
// (RailsDeps::app), and the call is judged as one to the tool it names (`there`). False: `d` is its answer, with no card: the
// app can't be reached, the call's arguments are not the tool's (it was written before anybody could read them), or the
// registry's own words for a tool that does not exist. Out of decide's frame: that read is deep.
__attribute__((noinline)) bool lookedFor(const RailsDeps& deps, const TurnCtx& turn, const std::string& name, ToolCall& there, DispatchDecision& d) {
  const ToolCall asked = there;
  std::string away = deps.app ? deps.app(name).away : std::string();
  if (away.empty() && reached(*deps.registry, turn, name, there)) {
    ArduinoJson::JsonDocument with;
    (void)parseArgs(there.argsJson, with);
    away = orch::argsUnfit(*deps.registry, there.name, with.as<ArduinoJson::JsonObjectConst>(), turn.who ? *turn.who : orch::Principal());
    if (away.empty()) return true;
  }
  d.verdict = DispatchVerdict::Refuse;
  d.text.swap(away);
  if (!d.text.empty()) return false;
  ArduinoJson::JsonDocument args;
  (void)parseArgs(asked.argsJson, args);
  d.text = deps.registry->dispatch(asked.name, args.as<ArduinoJson::JsonObjectConst>(), turn.who ? *turn.who : orch::Principal()).error;   // (it runs nothing: there is no such tool)
  return false;
}

DispatchDecision decide(const RailsDeps& deps, const DispatchCtx& dc, const ToolCall& call) {
  DispatchDecision d;
  d.verdict = DispatchVerdict::Refuse;
  d.text = texts::tool_results::kRailRefused;
  RailVerdict v = Verdict::Refuse;
  ArduinoJson::JsonDocument args;
  if (!verdictFor(Asker{*dc.turn, &deps, appToolOf(deps, call.name)}, call, dc.effect, args, v, nullptr).ok()) return d;
  if (v == Verdict::Allow) return DispatchDecision{};
  // An app's tool list is another one than he approved: every request holds it, so his next message could not run this either.
  if (deps.marked && deps.marked()) d.text = texts::tool_results::kRailNoPending;
  // The access rules are asked for a refused call too (lane E2-SML4): what they close anyway reads their words, for its next message
  // would not run it either. A refusal stays one whatever they say.
  if (closedHere(deps, *dc.turn, call.name, args, d.text) || v == Verdict::Refuse) {
    note(deps, *dc.turn, call, false);
    return d;
  }
  return kept(deps, dc, call, args);
}

}  // namespace

void notKeptFor(const std::string& why) { s_notKept = why; }

Status installRails(PlainHooks& hooks, const RailsDeps& deps) {
  return hooks.beforeDispatch(HookSlot::Rails, [deps](const DispatchCtx& dc) {
    DispatchDecision d;
    d.verdict = DispatchVerdict::Refuse;
    d.text = texts::tool_results::kRailRefused;
    if (!dc.turn || !dc.call) return d;   // the engine always passes both: anything else is refused
    const ToolCall& call = dc.target ? *dc.target : *dc.call;
    const std::string name = deps.registry ? notHere(*deps.registry, call) : std::string();
    if (name.empty()) return decide(deps, dc, call);
    ToolCall there = call;
    return lookedFor(deps, *dc.turn, name, there, d) ? decide(deps, dc, there) : d;
  });
}

}  // namespace plain
}  // namespace agent
