// tools_plain_skills.cpp - skills, /skill, /prefs and the held notes on engine 2 (lane E2-P-SKILL;
// tools_plain_skills.h). Binds engine 1's code: the shared skill store (skills.h), its owner
// commands and words, engine 1's /prefs, and the notes library's pending shelf.
#include "tools_plain_skills.h"

#include <ArduinoJson.h>

#include <vector>

#include "asks_device.h"                          // the desk of what waits for the owner (E2-ASK2)
#include "../net/web_prefs.h"                     // setPrefsPageRows - the held notes on the Rules page
#include "../sys/agent_log.h"
#include "memory_subsystem.h"                     // memory::Lock - the store's lock
#include "migrate_device.h"                       // importRulesOnce - the rules into the notes now
#include "nimbus/harness/plain/chat_commands.h"      // skillCommand, prefsCommandPlain, the held notes
#include "nimbus/harness/plain/chat_skill_tools.h"
#include "nimbus/harness/turn_memory.h"           // PsramFirstScope
#include "nimbus/orch/rbac.h"
#include "notes_device.h"                         // notesdev::notebook
#include "orchestrator.h"                         // firstAllowedChat
#include "device_notice.h"                        // E2-NTC1: the one route
#include "prefs_subsystem.h"                      // prefs::context - engine 1's /prefs
#include "skills.h"                               // the shared skill store
#include "telegram.h"                             // the owner's notice, as engine 1 sends it

namespace agent::tools::skillsplain {

namespace {

namespace notes = nimbus::orch::notes;

nimbus::orch::Principal owner() { return nimbus::orch::principalForRole("owner", nimbus::orch::Role::Admin); }

plain::SkillToolDeps s_deps;

plain::HeldNoteWeb s_web;   // the Rules page's rows and answers, run on tg_poll (the notes' only writer)

void tellOwner(const std::string& text) {
  // E2-NTC1: the one route; the line quotes the Rules page's answer: fenced.
  agent::notice::toOwner(String(text.c_str()), orchestrator::firstAllowedChat, /*block=*/false, /*outside=*/true);
}

// GET /api/prefs: each held note, the owner's and the members', as a pending row the page approves or removes.
void addRows(ArduinoJson::JsonArray items) {
  std::vector<plain::HeldMember> members;
  for (const nimbus::orch::Tenant& t : orchestrator::tenantSnapshot())
    if (t.role != nimbus::orch::Role::Admin) members.push_back({t.chatId, t.label});
  for (const plain::HeldRow& r : s_web.rows(notesdev::notebook(), owner(), members)) {
    ArduinoJson::JsonObject o = items.add<ArduinoJson::JsonObject>();
    o["id"] = r.id;
    o["text"] = r.text;
    o["state"] = "pending";
    o["origin"] = "note";
  }
  // The owner's own notes (lane E2-Z3, G36): what rides every request and the unpinned shelf, each removable.
  for (const plain::HeldRow& r : s_web.noteRows(notesdev::notebook(), owner())) {
    ArduinoJson::JsonObject o = items.add<ArduinoJson::JsonObject>();
    o["id"] = r.id;
    o["text"] = r.text;
    o["state"] = "active";
    o["origin"] = "note";
    o["edit"] = r.value;   // leftover a (E2-Z8): the page edits the value in place
  }
}

bool actOnRow(const std::string& action, const std::string& id, const std::string& text, std::string& message) {
  if (plain::HeldNoteWeb::isNoteRow(id)) {   // one of the owner's notes (G36): remove, or edit (leftover a, E2-Z8)
    const bool edit = action == "edit" && !text.empty();
    if (action != "remove" && !edit) {
      message = "A note can be edited or removed here.";
      return true;
    }
    message = s_web.queue(false, id, edit ? text : std::string())
                  ? "Sent. The device applies it on its next turn; the row shows its answer."
                  : "Too many answers are waiting. Try again in a moment.";
    return true;
  }
  if (!plain::HeldNoteWeb::isRow(id)) return false;
  if (action != "approve" && action != "remove") {
    message = "A held note can be approved or removed.";
    return true;
  }
  message = s_web.queue(action == "approve", id)
                ? "Sent. The device applies it on its next turn; the row shows its answer."
                : "Too many answers are waiting. Try again in a moment.";
  return true;
}

}  // namespace

void registerSkills(nimbus::orch::ToolRegistry& reg, notes::OriginFn origin) {
  s_deps.save = [](const std::string& id, const std::string& md, const SkillCaller& who) {
    const PsramFirstScope psram;
    return skills::save(id, md, who);
  };
  s_deps.remove = [](const std::string& id, const SkillCaller& who) { return skills::remove(id, who); };
  s_deps.list = [] { return skills::list(); };
  s_deps.unattended = [origin] { return origin && origin() == notes::Origin::Unattended; };
  s_deps.tainted = [origin] { return origin && origin() == notes::Origin::Tainted; };
  s_deps.tellOwner = tellOwner;
  s_deps.waits = asksdev::dirty;
  plain::registerSkillTools(reg, s_deps);
  nimbus::net::PrefsPageRows rows;
  rows.add = addRows;
  rows.act = actOnRow;
  nimbus::net::setPrefsPageRows(std::move(rows));
}

bool railHeld(const plain::TurnCtx& t, const plain::ToolCall& c, plain::Status& out) {
  if (c.name != "skill_save" || !t.who) return false;
  nimbus::orch::ToolResult r;
  (void)plain::skillSaveHeld(s_deps, c.name, c.argsJson, *t.who, r);
  out = r.success ? plain::Status::success()
                  : plain::Status::fail(nimbus::orch::tx::Err::InvalidArgument, "e2.rails.skill");
  if (!r.success) alogf("e2: a held skill_save was not kept: %s", r.error.c_str());
  return true;
}

String command(const std::string& verb, const std::string& args) {
  const PsramFirstScope psram;
  asksdev::look();   // the lists print the number of what waits (E2-ASK2)
  if (verb == "skill") {
    memory::Lock g;   // the store's read-modify-write, as skills.cpp holds it
    return String(plain::skillCommand(skills::store(), args, skills::selfApproveOn(), skills::setSelfApprove,
                                      [](const std::string& id) { return asksdev::number(plain::AskKind::Skill, id); }).c_str());
  }
  memory::Lock g;   // E2-Z15 item 6: /prefs answers write the notes' shelves; one writer at a time
  std::string reply = plain::prefsCommandPlain(prefs::context(), notesdev::notebook(), owner(), args,
                                               [](const std::string& id) { return asksdev::number(plain::AskKind::Note, id); }), line;
  migratedev::importRulesOnce(&line);   // a changed rule is in the notes before the next turn
  if (!line.empty()) reply += "\n" + line;
  return String(reply.c_str());
}

void pump() {
  std::vector<std::string> refused;
  {
    // E2-Z15 item 6: the card lock across the notes' read-modify-write, so the web task's held LAN note (taken
    // under its WebLock) never interleaves with it.
    memory::Lock lk;
    refused = s_web.pump(notesdev::notebook(), owner());
  }
  for (const std::string& line : refused) {
    alogf("e2: a held note answer from the Rules page was refused: %s", line.c_str());
    tellOwner(line);   // the page showed it sent: a refusal is told too
  }
}

}  // namespace agent::tools::skillsplain
