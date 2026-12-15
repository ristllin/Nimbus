#include "nimbus/orch/prefs_tools.h"

#include <ArduinoJson.h>

#include <algorithm>

#include "nimbus/orch/memory_tools.h"   // kMemOutcome* codes for the standing route

namespace nimbus {
namespace orch {

namespace {

std::string strArg(ArduinoJson::JsonObjectConst a, const char* k) {
  return a[k].is<const char*>() ? std::string(a[k].as<const char*>()) : std::string();
}

bool scheduled(const PrefsToolContext& c) { return c.inScheduledTurn && c.inScheduledTurn(); }
bool tainted(const PrefsToolContext& c) { return c.externalContentSeen && c.externalContentSeen(); }
uint32_t now(const PrefsToolContext& c) { return c.nowHours ? c.nowHours() : 0; }

void notify(const PrefsToolContext& c, const std::string& text) {
  if (c.notify) c.notify(text);
}

constexpr const char kUnavailable[] = "the standing rules are unavailable right now (storage not ready)";
constexpr const char kOwnerOnly[] =
    "standing rules belong to the device's owner; only the owner can see or change them";

// "(p3) text" plus what the device does about it, and (lane CTX) how old it is.
std::string ruleLine(const PrefEntry& e, uint32_t nowH) {
  std::string out = "(" + e.idStr() + ") " + e.text;
  const std::string age = prefAgeText(e.createdHours, nowH);
  if (!age.empty()) out += " [" + age + "]";
  if (e.pending) out += " [waits for the owner's approval]";
  if (e.filters & kPrefFilterNoDash) out += " [em dashes are also removed from replies]";
  return out;
}

// The rules' lines, each ending in a newline ("" when there are none).
std::string ruleLines(const OwnerPrefs& p, uint32_t nowH) {
  std::string out;
  for (const PrefEntry& e : p.entries())
    if (!e.moved && !e.evicted) out += ruleLine(e, nowH) + "\n";
  return out;
}

// (Lane CTX) the dated facts that were moved to memory, under their heading and
// each with the way back ("" when there are none).
std::string movedLines(const OwnerPrefs& p) {
  if (!p.movedCount()) return std::string();
  std::string out = "Moved to memory (dated facts, not rules):\n";
  for (const PrefEntry& e : p.entries())
    if (e.moved) out += "(" + e.idStr() + ") " + e.text + " [restore: /prefs restore " + e.idStr() + "]\n";
  return out;
}

// (Lane POL2) the rules retired to make room, each with the way back.
std::string evictedLines(const OwnerPrefs& p) {
  if (!p.evictedCount()) return std::string();
  std::string out = "Retired to make room for new rules:\n";
  for (const PrefEntry& e : p.entries())
    if (e.evicted)
      out += "(" + e.idStr() + ") " + e.text + " [restore: /prefs restore " + e.idStr() + "]\n";
  return out;
}

// The rules, then the moved facts (the model's list).
std::string listText(const OwnerPrefs& p, uint32_t nowH) {
  std::string out = ruleLines(p, nowH);
  if (out.empty()) out = "no standing rules yet\n";
  out += movedLines(p);
  out += evictedLines(p);
  out.pop_back();
  return out;
}

// One add from the model (prefs.edit add, or a standing:true mem_write).
struct ModelAdd {
  PrefErr     err = PrefErr::PersistFailed;
  std::string id;
  std::string text;
  bool        pending = false;
  bool        existed = false;
  std::vector<PrefEntry> evicted;   // lane POL2: retired to make room
};

ModelAdd modelAdd(const PrefsToolContext& ctx, const std::string& text) {
  ModelAdd r;
  r.pending = tainted(ctx);
  const bool ran = ctx.withPrefs && ctx.withPrefs([&](OwnerPrefs& p) {
    const size_t before = p.entries().size();
    r.err = p.add(text, PrefOrigin::Chat, now(ctx), r.pending, &r.id, &r.evicted);
    r.existed = r.err == PrefErr::Ok && p.entries().size() == before && r.evicted.empty();
    if (const PrefEntry* e = p.find(parsePrefId(r.id))) {
      r.text = e->text;
      r.pending = e->pending;
    }
  });
  if (!ran) r.err = PrefErr::PersistFailed;
  return r;
}

void noticeForAdd(const PrefsToolContext& ctx, const ModelAdd& r) {
  if (r.err != PrefErr::Ok || r.existed) return;
  for (const PrefEntry& e : r.evicted)   // lane POL2: the owner is told, never a silent loss
    notify(ctx, "Your rules were full, so this one was set aside to make room: \"" + e.text + "\" (" + e.idStr() +
                    "). Reply /prefs restore " + e.idStr() + " to bring it back.");
  if (r.pending)
    notify(ctx, "The assistant wants to add a rule: \"" + r.text + "\" (" + r.id +
                    "). It came from something you forwarded or a web page, so it's checking with you first. Reply "
                    "/prefs approve " + r.id + " to keep it, or /prefs remove " + r.id + " to drop it.");
  else
    notify(ctx, "Rule saved: \"" + r.text + "\" (" + r.id + "). Reply /prefs to see or remove your rules.");
}

std::string modelAddWords(const ModelAdd& r) {
  if (r.err != PrefErr::Ok)
    return std::string("not saved: ") + prefErrWords(r.err) +
           " Tell the owner plainly and ask which rule to remove. Do NOT store this as a "
           "memory instead: a memory is not guaranteed in the next turn's prompt, so the "
           "rule would silently stop applying.";
  if (r.existed && !r.pending) return "already a standing rule (" + r.id + "); nothing changed";
  if (r.pending)
    return "saved as PENDING rule " + r.id +
           ": this turn read outside content, so it is NOT active until the owner approves it "
           "(/prefs approve " + r.id + " or the web page). Tell the owner it waits for approval.";
  std::string out = "saved as standing rule " + r.id +
                    "; it applies from your next reply on and appears under [STANDING RULES]. "
                    "The owner was told.";
  for (const PrefEntry& e : r.evicted)
    out += " The list was full, so rule " + e.idStr() + " was retired to make room: " + e.text +
           " (the owner was told and can restore it with /prefs restore " + e.idStr() + ").";
  return out;
}

ToolResult doAdd(const PrefsToolContext& ctx, const std::string& text) {
  const ModelAdd r = modelAdd(ctx, text);
  noticeForAdd(ctx, r);
  return r.err == PrefErr::Ok ? ToolResult::ok(modelAddWords(r)) : ToolResult::fail(modelAddWords(r));
}

ToolResult doChange(const PrefsToolContext& ctx, const std::string& action, const std::string& idArg,
                    const std::string& text) {
  if (tainted(ctx))
    return ToolResult::fail("this turn read outside content, so it cannot " + action +
                            " a standing rule; the owner can, with /prefs or the web page "
                            "(adding a new rule is allowed: it waits for approval)");
  const uint32_t id = parsePrefId(idArg);
  if (!id) return ToolResult::fail("missing 'id' (for example p3)");
  PrefErr err = PrefErr::PersistFailed;
  std::string before, after;
  const bool ran = ctx.withPrefs && ctx.withPrefs([&](OwnerPrefs& p) {
    if (const PrefEntry* e = p.find(id)) before = e->text;
    err = action == "remove" ? p.remove(id) : p.replace(id, text, PrefOrigin::Chat, now(ctx));
    if (const PrefEntry* e = p.find(id)) after = e->text;
  });
  if (!ran) return ToolResult::fail(kUnavailable);
  if (err != PrefErr::Ok) return ToolResult::fail(std::string("not changed: ") + prefErrWords(err));
  const std::string pid = "p" + std::to_string(id);
  if (action == "remove") {
    notify(ctx, "Rule removed: \"" + before + "\" (" + pid + ").");
    return ToolResult::ok("removed standing rule " + pid + "; the owner was told");
  }
  notify(ctx, "Rule changed: \"" + (after.empty() ? text : after) + "\" (" + pid + ").");
  return ToolResult::ok("changed standing rule " + pid + "; the owner was told");
}

ToolResult doPrefsEdit(const PrefsToolContext& ctx, ArduinoJson::JsonObjectConst a, const Principal& who) {
  if (!who.owner || !who.perms().manageTenants) return ToolResult::fail(kOwnerOnly);
  const std::string action = strArg(a, "action");
  if (action == "list") {
    std::string out;
    const bool ran = ctx.withPrefs && ctx.withPrefs([&](OwnerPrefs& p) { out = listText(p, now(ctx)); });
    return ran ? ToolResult::ok(out) : ToolResult::fail(kUnavailable);
  }
  if (action != "add" && action != "replace" && action != "remove")
    return ToolResult::fail("action must be add, replace, remove or list");
  if (scheduled(ctx)) return ToolResult::fail("a scheduled turn cannot change standing rules");
  if (action == "add") return doAdd(ctx, strArg(a, "text"));
  return doChange(ctx, action, strArg(a, "id"), strArg(a, "text"));
}

// ---- /prefs ------------------------------------------------------------------

// The first word (lowercased) and the trimmed rest.
std::string firstWord(const std::string& s, std::string& rest) {
  const size_t b = s.find_first_not_of(' ');
  rest.clear();
  if (b == std::string::npos) return std::string();
  const size_t e = std::min(s.find(' ', b), s.size());
  std::string w = s.substr(b, e - b);
  const size_t r = s.find_first_not_of(' ', e);
  if (r != std::string::npos) rest = s.substr(r);
  while (!rest.empty() && rest.back() == ' ') rest.pop_back();
  for (char& c : w)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return w;
}

// ---- the owner's words (lane E2-COPYB, the owner's copy pass of 15 Dec 2026) -------------------
// /prefs answers the person: rules by their text, the way back on each line, no ages or internal words.
// The model's list (listText) and results above keep their own words.
constexpr const char kUsage[] =
    "Rules are things the assistant always follows. /prefs lists them. /prefs add Keep answers short saves one. "
    "/prefs remove p3 removes rule p3. /prefs approve p3 turns on a rule waiting for your OK. /prefs restore p3 "
    "brings back a rule that was set aside. /prefs clear yes removes them all.";
constexpr const char kCmdUnavailable[] = "Your rules can't be read right now. Send /prefs again in a minute. (ref N04)";

std::string quotedRule(const PrefEntry* e, const std::string& fallback) {
  return "\"" + (e ? e->text : fallback) + "\"";
}

// The moved facts and the rules set aside, each with its way back ("" when there are none).
std::string setAsideLines(const OwnerPrefs& p) {
  std::string moved, evicted;
  for (const PrefEntry& e : p.entries()) {
    if (e.moved) moved += "(" + e.idStr() + ") " + e.text + " [to make it a rule again: /prefs restore " + e.idStr() + "]\n";
    if (e.evicted) evicted += "(" + e.idStr() + ") " + e.text + " [to bring it back: /prefs restore " + e.idStr() + "]\n";
  }
  return (moved.empty() ? std::string() : "Saved as things to remember instead (one-time facts, not rules):\n" + moved) +
         (evicted.empty() ? std::string() : "Not in use because the list was full:\n" + evicted);
}

std::string commandList(const OwnerPrefs& p, uint32_t nowH) {
  if (p.entries().empty()) return "No rules yet. To add one, send for example /prefs add Keep answers short.";
  const size_t rules = p.entries().size() - p.movedCount() - p.evictedCount();
  std::string out = rules ? "Rules the assistant always follows (" + std::to_string(rules) + "):\n"
                          : std::string("No rules in use yet.\n");
  std::string first;
  for (const PrefEntry& e : p.entries()) {
    if (e.moved || e.evicted) continue;
    if (first.empty()) first = e.idStr();
    out += "(" + e.idStr() + ") " + e.text;
    const std::string age = prefAgeText(e.createdHours, nowH);   // lane CTX: each rule's age
    if (!age.empty()) out += " [" + age + "]";
    if (e.pending) out += " [waiting for your OK: /prefs approve " + e.idStr() + "]";
    if (e.filters & kPrefFilterNoDash) out += " [the device also removes long dashes from replies]";
    out += "\n";
  }
  return out + setAsideLines(p) + "To add one, send /prefs add; to remove one, send /prefs remove " + (first.empty() ? "p1" : first) + ".";
}

std::string commandAct(OwnerPrefs& p, const std::string& verb, const std::string& rest, uint32_t nowH) {
  std::string id;
  if (verb == "add") {
    std::vector<PrefEntry> evicted;
    const PrefErr e = p.add(rest, PrefOrigin::Command, nowH, /*pending=*/false, &id, &evicted);
    if (e != PrefErr::Ok) return std::string("Not saved: ") + prefErrWords(e) + ".";
    std::string out = "Done. The assistant follows this from your next message: " +
                      quotedRule(p.find(parsePrefId(id)), rest) + " (rule " + id + ").";
    for (const PrefEntry& ev : evicted)
      out += "\nThe list was full, so the rule \"" + ev.text + "\" (" + ev.idStr() +
             ") was set aside. Bring it back with /prefs restore " + ev.idStr() + ".";
    return out;
  }
  const uint32_t n = parsePrefId(rest);
  if (!n) return kUsage;
  const std::string pid = "p" + std::to_string(n);
  const std::string before = quotedRule(p.find(n), pid);
  if (verb == "approve") {
    const PrefErr e = p.approve(n);
    return e == PrefErr::Ok ? "Done. From your next message the assistant follows: " + before + "."
                            : std::string("Not changed: ") + prefErrWords(e) + ".";
  }
  if (verb == "restore") {
    const PrefErr e = p.restore(n);
    return e == PrefErr::Ok ? "Done. " + before + " is a rule again from your next message."
                            : std::string("Not changed: ") + prefErrWords(e) + ".";
  }
  const PrefErr e = p.remove(n);
  return e == PrefErr::Ok ? "Removed: " + before + "." : std::string("Not changed: ") + prefErrWords(e) + ".";
}

}  // namespace

void registerPrefsTools(ToolRegistry& reg, const PrefsToolContext& ctx) {
  reg.add("prefs.edit",
          std::string("Your owner's STANDING RULES: always/never rules and standing defaults they want in "
                      "EVERY reply whatever the topic (punctuation, tone, length, format, language, units, "
                      "how to address them, how to log or read their numbers), shown to you every turn "
                      "under [STANDING RULES]. ") +
              kStandingRuleTest +
              " Then add it here, only when the owner asks in their own words; facts and one-off "
              "details go to memory (a dated one-off fact is refused here). add {text} | "
              "replace {id,text} | remove {id} | list.",
          [ctx](ArduinoJson::JsonObjectConst a, const Principal& who) { return doPrefsEdit(ctx, a, who); },
          R"({"type":"object","properties":{"action":{"type":"string",)"
          R"("enum":["add","replace","remove","list"]},"id":{"type":"string"},)"
          R"("text":{"type":"string"}},"required":["action"]})");
  // Owner-only: never advertised to a member or guest turn (the handler refuses too).
  reg.setAdminOnly("prefs.edit");
}

ToolResult prefsSaveStanding(const PrefsToolContext& ctx, const std::string& text, const Principal& who,
                             bool& handled) {
  // Lane CTX: a dated one-off fact marked standing is a fact: it is stored as an
  // ordinary memory (the caller's route).
  handled = who.owner && who.perms().manageTenants && !scheduled(ctx) &&
            datedKindOf(text) != DatedKind::Fact;
  if (!handled) return ToolResult::fail("not a standing rule here");
  const ModelAdd r = modelAdd(ctx, text);
  noticeForAdd(ctx, r);
  ToolResult out = r.err == PrefErr::Ok ? ToolResult::ok(modelAddWords(r)) : ToolResult::fail(modelAddWords(r));
  out.code = r.err != PrefErr::Ok ? kMemOutcomeRefused : (r.pending ? kMemOutcomeQueued : kMemOutcomeStored);
  return out;
}

// The clear verb (its confirm gate keeps it out of prefsCommand's body).
std::string commandClear(const PrefsToolContext& ctx, const std::string& rest) {
  if (rest != "yes") return "This removes every rule. Send /prefs clear yes to go ahead.";
  std::string reply = kCmdUnavailable;
  const bool ran = ctx.withPrefs && ctx.withPrefs([&](OwnerPrefs& p) {
    const PrefErr e = p.clear();
    reply = e == PrefErr::Ok ? "Done. All rules are removed." : std::string("Not changed: ") + prefErrWords(e) + ".";
  });
  return ran ? reply : kCmdUnavailable;
}

// The verb a /prefs word means ("rm", "delete" and "del" all remove), or "".
std::string canonicalVerb(const std::string& word) {
  static const char* const kVerbs[][2] = {{"", "list"},        {"list", "list"},       {"clear", "clear"},
                                          {"add", "add"},      {"approve", "approve"}, {"restore", "restore"},
                                          {"rm", "remove"},    {"remove", "remove"},   {"delete", "remove"},
                                          {"del", "remove"}};
  for (const auto& v : kVerbs)
    if (word == v[0]) return v[1];
  return std::string();
}

std::string prefsCommand(const PrefsToolContext& ctx, const std::string& args) {
  std::string rest;
  const std::string verb = canonicalVerb(firstWord(args, rest));
  if (verb == "clear") return commandClear(ctx, rest);
  if (verb.empty() || (verb != "list" && rest.empty())) return kUsage;
  std::string reply = kCmdUnavailable;
  const auto fn = [&](OwnerPrefs& p) {
    reply = verb == "list" ? commandList(p, now(ctx)) : commandAct(p, verb, rest, now(ctx));
  };
  if (ctx.withPrefs) ctx.withPrefs(fn);
  return reply;
}

std::string prefsJson(const OwnerPrefs& p, uint32_t nowHours) {
  JsonDocument d;
  JsonArray items = d["items"].to<JsonArray>();
  for (const PrefEntry& e : p.entries()) {
    JsonObject o = items.add<JsonObject>();
    o["id"] = e.idStr();
    o["text"] = e.text;
    o["state"] = e.moved ? "moved" : e.evicted ? "retired" : e.pending ? "pending" : "active";
    o["created"] = e.createdHours;
    const std::string age = prefAgeText(e.createdHours, nowHours);
    if (!age.empty()) o["age"] = age;
    o["origin"] = prefOriginSlug(e.origin);
    o["nodash"] = (e.filters & kPrefFilterNoDash) != 0;
  }
  JsonObject max = d["max"].to<JsonObject>();
  max["items"] = kPrefsMaxItems;
  max["itemBytes"] = kPrefItemMax;
  max["totalBytes"] = kPrefsMaxBytes;
  max["pending"] = kPrefsPendingMax;
  d["bytes"] = p.activeBytes();
  std::string out;
  serializeJson(d, out);
  return out;
}

PrefErr prefsWebAction(OwnerPrefs& p, const std::string& action, const std::string& id,
                       const std::string& text, uint32_t nowHours, WebActionOut* out) {
  std::string idOut;
  std::vector<PrefEntry>* evicted = out ? &out->evicted : nullptr;
  PrefErr e;
  if (action == "add" || action == "import")
    e = p.add(text, action == "add" ? PrefOrigin::Web : PrefOrigin::Import, nowHours, false,
              &idOut, evicted);
  else if (action == "clear") e = p.clear();
  else {
    const uint32_t n = parsePrefId(id);
    if (!n) return PrefErr::NotFound;
    idOut = "p" + std::to_string(n);
    if (action == "replace")            e = p.replace(n, text, PrefOrigin::Web, nowHours);
    else if (action == "remove")        e = p.remove(n);
    else if (action == "approve")       e = p.approve(n);
    else if (action == "restore")       e = p.restore(n);
    else                                return PrefErr::NotFound;
  }
  if (out) out->id = idOut;
  return e;
}

int prefErrHttpStatus(PrefErr e) {
  switch (e) {
    case PrefErr::Ok:            return 200;
    case PrefErr::Empty:
    case PrefErr::TooLong:
    case PrefErr::DatedFact:     return 400;
    case PrefErr::NotFound:      return 404;
    case PrefErr::Full:
    case PrefErr::PendingFull:
    case PrefErr::NotPending:
    case PrefErr::NotMoved:      return 409;
    case PrefErr::PersistFailed: return 507;
  }
  return 500;
}

}  // namespace orch
}  // namespace nimbus
