// The words and the digests of what waits for the owner, store by store (plain/ask_words.h, lane E2-ASK2).
#include "nimbus/harness/plain/ask_words.h"

#include <cctype>
#include <initializer_list>

#include "nimbus/fetch_link.h"
#include "nimbus/harness/plain/chat_commands.h"   // heldNoteAnswer
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/schedule_tool.h"   // everyText

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
constexpr size_t kLineMax = 220;   // one quoted text on a card

// Several fields as one body: each with its length, so no two sets of fields read the same.
std::string sealed(std::initializer_list<std::string> parts) {
  std::string out;
  for (const std::string& p : parts) out += std::to_string((unsigned long)p.size()) + ":" + p;
  return out;
}

std::string quoted(const std::string& s, size_t max = kLineMax) { return "\"" + askLine(s, max) + "\""; }

std::string whenText(const orch::LoopRecord& l) {
  return l.sched.kind == orch::SchedKind::Once ? std::string("once") : orch::schedule::everyText(l.sched);
}

}  // namespace

void skillAsks(SkillStore& st, std::vector<AskThing>& out) {
  for (const SkillMeta& m : st.list()) {
    if (m.builtin() || (m.approved && (!m.pendingEdit || m.nextStale))) continue;
    AskThing t;
    t.kind = AskKind::Skill;
    t.id = m.id;
    t.body = m.approved ? sealed({"edit", st.rawNext(m.id)}) : sealed({"new", st.raw(m.id)});
    t.text = m.approved ? "The assistant wants to change the skill " + quoted(m.id) + ". Until you answer, the version you know stays in use."
                        : "The assistant wants to use a new skill, " + quoted(m.id) + ".";
    if (!m.approved && !m.desc.empty()) t.text += "\nUsed when: " + askLine(m.desc, kLineMax);
    t.buttons = nimbus::net::kTgYesNo | nimbus::net::kTgShow;
    out.push_back(std::move(t));
  }
}

AskThing routineAsk(const orch::LoopRecord& l) {
  AskThing t;
  t.kind = AskKind::Routine;
  t.id = l.id;
  const bool once = l.sched.kind == orch::SchedKind::Once;
  t.body = sealed({l.name, l.prompt, l.chatId, whenText(l), once ? std::to_string((unsigned long long)l.nextRun) : std::string()});
  const std::string shown = askLine(l.prompt, kLineMax);
  t.text = "The assistant wants to run a routine, " + quoted(l.name, 80) + " (" + whenText(l) + ").\nIt will do this: " + shown;
  if (shown != l.prompt) t.buttons |= nimbus::net::kTgShow;
  return t;
}

std::string routineAskText(const orch::LoopRecord& l) { return l.name + " (" + whenText(l) + ")\n\n" + l.prompt; }

bool noteAsks(orch::notes::Notebook& nb, const orch::Principal& who, const std::string& chat, const std::string& label,
              std::vector<AskThing>& out) {
  std::vector<orch::notes::PendingNote> held;
  if (!nb.pending(who, held)) return false;
  for (const orch::notes::PendingNote& p : held) {
    AskThing t;
    t.kind = AskKind::Note;
    t.id = chat.empty() ? p.id : chat + "/" + p.id;
    t.body = sealed({p.remove ? "forget" : "keep", p.note.key, p.note.value, std::to_string(p.pin), orch::notes::formatLine(p.note)});
    t.text = (chat.empty() ? std::string("The assistant wants to ") : "In the chat with " + askLine(label.empty() ? chat : label, 60) + ", the assistant wants to ") +
             (p.remove ? "forget " + quoted(p.note.key) : "remember " + quoted(p.note.key + ": " + p.note.value, 400)) + ". " +
             (p.why == "outside" ? "It read something from outside first, so it asks you." : "A routine wrote it, so it asks you.");
    out.push_back(std::move(t));
  }
  return true;
}

orch::Principal noteAskWho(const std::string& askId, const orch::Principal& owner, std::string& id) {
  const size_t slash = askId.rfind('/');
  id = slash == std::string::npos ? askId : askId.substr(slash + 1);
  return slash == std::string::npos || !slash ? owner : orch::principalForRole(askId.substr(0, slash), orch::Role::User);
}

AskThing downloadAsk(const orch::FetchReq& r) {
  AskThing t;
  t.kind = AskKind::Download;
  t.id = std::to_string((unsigned long)r.id);
  t.body = sealed({r.url, r.project, r.name, r.requestedBy});
  t.text = "The assistant wants to download " + quoted(r.name, 120) + " from " + nimbus::approvalLink(r.url) + ".";
  return t;
}

AskThing serverAsk(const std::string& name, const std::string& url, const std::string& rest, const std::string& tools) {
  AskThing t;
  t.kind = AskKind::Server;
  t.id = name;
  t.body = sealed({name, url, rest, tools});
  t.text = "The service " + quoted(name, 80) + " (" + nimbus::approvalLink(url) + ") " +
           (tools.empty() ? "waits for your OK before the assistant may use it."
                          : "offers other tools than when you approved it. Until you answer, the assistant asks you before every change.");
  return t;
}

bool carrySkill(SkillStore& st, const std::string& id, bool yes, std::string& line) {
  const SkillResult r = yes ? st.approve(id, SkillCaller::ownerCall()) : st.deny(id, SkillCaller::ownerCall());
  line = skillResultText(id, r);
  return r.ok;
}

bool carryNote(orch::notes::Notebook& nb, const orch::Principal& owner, const std::string& askId, bool yes, std::string& line) {
  bool refused = true;
  return heldNoteAnswer(nb, owner, (yes ? "approve note " : "deny note ") + askId, line, &refused) && !refused;
}

std::string skillAskText(SkillStore& st, const std::string& id) {
  const std::string next = st.rawNext(id), now = st.raw(id);
  if (next.empty()) return now;
  return "The new version:\n\n" + next + "\n\nThe version in use:\n\n" + now;
}

bool askCommand(AskDesk& desk, const orch::Command& c, std::string& reply) {
  if (c.verb == "ok" || c.verb == "no") {
    reply = desk.answer(nullptr, c.args, c.verb == "ok");
    return true;
  }
  for (size_t i = 0; i < kAskKinds; ++i) {
    const AskKind kind = AskKind(i);
    const AskKindRow& row = askKindRow(kind);
    if (!*row.command || c.verb != row.command + 1) continue;
    const size_t sp = c.args.find(' ');
    if (sp == std::string::npos) return false;
    std::string word = c.args.substr(0, sp), arg = c.args.substr(c.args.find_first_not_of(' ', sp));
    for (char& ch : word) ch = (char)std::tolower((unsigned char)ch);
    if (word != "approve" && word != "deny") return false;
    const bool named = *row.object && arg.rfind(row.object, 0) == 0;
    if (named) arg.erase(0, std::char_traits<char>::length(row.object));
    else if (*row.object && arg.find_first_not_of("0123456789") != std::string::npos) return false;   // "/prefs approve p3": a rule's ID
    reply = desk.answer(&kind, arg, word == "approve");
    return !reply.empty();
  }
  return false;
}

}  // namespace plain
}  // namespace agent
