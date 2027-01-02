// The words and the digests of what waits for the owner, store by store (plain/ask_words.h, lane E2-ASK2).
#include "nimbus/harness/plain/ask_words.h"

#include <cctype>

#include "nimbus/fetch_link.h"
#include "nimbus/harness/plain/chat_commands.h"   // heldNoteAnswer
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/schedule_tool.h"   // everyText

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
constexpr size_t kLineMax = 220;   // one quoted text on a card
constexpr size_t kTextMax = 2100;  // a text that is what he says yes to: whole up to here (a routine's is no longer: kLoopPromptMax)
static_assert(nimbus::orch::kLoopPromptMax + 3 <= kTextMax, "a routine's text would be cut on its card");

AskThing& add(std::vector<AskThing>& out, AskKind kind, const std::string& id) {
  AskThing& t = out.emplace_back();
  t.kind = kind;
  t.id = id;
  return t;
}

std::string whenText(const orch::LoopRecord& l) {
  return l.sched.kind == orch::SchedKind::Once ? std::string("once") : orch::schedule::everyText(l.sched);
}

}  // namespace

void skillAsks(SkillStore& st, std::vector<AskThing>& out) {
  for (const SkillMeta& m : st.list()) {
    if (m.builtin() || (m.approved && (!m.pendingEdit || m.nextStale))) continue;
    AskThing& t = add(out, AskKind::Skill, m.id);
    t.body = askFields({m.approved ? "edit" : "new", m.approved ? st.rawNext(m.id) : st.raw(m.id)});
    t.text = askSay(m.approved ? "The assistant wants to change the skill \"%s\". Until you answer, the version you know stays in use."
                               : "The assistant wants to use a new skill, \"%s\".{\nUsed when: %s}",
                    askLine(m.id, kLineMax).c_str(), askLine(m.desc, kTextMax).c_str());
    t.buttons = nimbus::net::kTgYesNo | nimbus::net::kTgShow;
    t.partly = !m.approved && askLine(m.desc, SIZE_MAX).size() + 3 > kTextMax;
    if (t.partly) t.text += "\n\nThis is only the beginning. Tap Show to read all of it; then you can approve it.";
  }
}

void routineAsk(const orch::LoopRecord& l, const std::string& to, std::vector<AskThing>& out) {
  AskThing& t = add(out, AskKind::Routine, l.id);
  const bool once = l.sched.kind == orch::SchedKind::Once;
  const std::string when = whenText(l), shown = askLine(l.prompt, kTextMax);
  t.body = askFields({l.name, l.prompt, l.chatId, when, askSay(once ? "%u" : "", unsigned(l.nextRun))});
  t.text = askSay("The assistant wants to run a routine, \"%s\" (%s).{\nIts messages go to: %s}\nIt will do this: %s", askLine(l.name, 80).c_str(), when.c_str(),
                  to.c_str(), shown.c_str());
  if (shown != l.prompt) t.buttons |= nimbus::net::kTgShow;
}

std::string routineAskText(const orch::LoopRecord& l, const std::string& to) {
  return askSay("%s (%s){\nIts messages go to: %s}\n\n%s", l.name.c_str(), whenText(l).c_str(), to.c_str(), l.prompt.c_str());
}

bool noteAsks(orch::notes::Notebook& nb, const orch::Principal& who, const std::string& chat, const std::string& label,
              std::vector<AskThing>& out) {
  std::vector<orch::notes::PendingNote> held;
  if (!nb.pending(who, held)) return false;
  const std::string whose = chat.empty() ? askSay("The") : askSay("In the chat with %s, the", askLine(label.empty() ? chat : label, 60).c_str());
  for (const orch::notes::PendingNote& p : held) {
    AskThing& t = add(out, AskKind::Note, chat.empty() ? p.id : chat + "/" + p.id);
    t.body = askFields({p.remove ? "forget" : "keep", p.note.key, p.note.value, p.pin ? "1" : "0", orch::notes::formatLine(p.note)});
    t.text = askSay("%s assistant wants to %s \"%s\". %s, so it asks you.", whose.c_str(), p.remove ? "forget" : "remember",
                    askLine(p.remove ? p.note.key : p.note.key + ": " + p.note.value, 400).c_str(),
                    p.why == "outside" ? "It read something from outside first" : "A routine wrote it");
  }
  return true;
}

orch::Principal noteAskWho(const std::string& askId, const orch::Principal& owner, std::string& id) {
  const size_t slash = askId.rfind('/');
  id = slash == std::string::npos ? askId : askId.substr(slash + 1);
  return slash == std::string::npos || !slash ? owner : orch::principalForRole(askId.substr(0, slash), orch::Role::User);
}

void downloadAsk(const orch::FetchReq& r, std::vector<AskThing>& out) {
  AskThing& t = add(out, AskKind::Download, askSay("%u", unsigned(r.id)));
  t.body = askFields({r.url, r.project, r.name, r.requestedBy});
  t.text = askSay("The assistant wants to download \"%s\" from %s.", askLine(r.name, 120).c_str(), nimbus::approvalLink(r.url).c_str());
}

void serverAsk(const std::string& name, const std::string& url, const std::string& rest, const std::string& tools, const std::vector<std::string>& news,
               std::vector<AskThing>& out) {
  AskThing& t = add(out, AskKind::Server, name);
  t.body = askFields({name, url, rest, tools});
  t.text = askSay(tools.empty() ? "The service \"%s\" (%s) waits for your OK before the assistant may use it."
                                : "The service \"%s\" (%s) offers other tools than when you approved it. Until you answer, the assistant asks you before every change.",
                  askLine(name, 80).c_str(), nimbus::approvalLink(url).c_str());
  std::string all;
  for (const std::string& one : news) all += (all.empty() ? "" : ", ") + one;
  if (!all.empty()) askAdd(t.text, "\nNew or changed: %s.", askLine(all, 2 * kLineMax).c_str());
  else if (!tools.empty()) t.text += "\nIt isn't known which tools are different.";   // one only went, or an approval before v6.6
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
  return next.empty() ? now : askSay("The new version:\n\n%s\n\nThe version in use:\n\n%s", next.c_str(), now.c_str());
}

// The next word of `s` (any white space between two), lower-cased; `s` begins behind it then.
static std::string wordOf(std::string& s) {
  const auto gap = [&s](size_t i) { return std::isspace((unsigned char)s[i]) != 0; };
  size_t a = 0;
  while (a < s.size() && gap(a)) ++a;
  size_t b = a;
  while (b < s.size() && !gap(b)) ++b;
  std::string out = s.substr(a, b - a);
  for (char& c : out) c = (char)std::tolower((unsigned char)c);
  while (b < s.size() && gap(b)) ++b;
  s.erase(0, b);
  return out;
}

// What "/prefs approve" answers: "note p1" or a card's number is a note, and `arg` its name then; "p3" is a rule's ID.
static bool noteNamed(std::string& arg) {
  std::string rest = arg;
  if (wordOf(rest) != "note") return arg.find_first_not_of("0123456789") == std::string::npos;
  arg = rest;
  return true;
}

bool askCommand(AskDesk& desk, const orch::Command& c, bool group, std::string& reply, bool here) {
  const auto answer = [&](const AskKind* kind, const std::string& arg, bool yes) {
    return group ? "That can't be answered in a group. Send it in your own chat with the assistant." : desk.answer(kind, arg, yes, here);
  };
  if (c.verb == "ok" || c.verb == "no") {
    reply = answer(nullptr, c.args, c.verb == "ok");
    return true;
  }
  size_t i = 0;
  while (i < size_t(AskKind::Call) && c.verb != askKindRow(AskKind(i)).command + 1) ++i;   // an action has no command of its own
  if (i == size_t(AskKind::Call)) return false;
  const AskKind kind = AskKind(i);
  std::string arg = c.args;
  const std::string word = wordOf(arg);
  const bool yes = word == "approve";
  if ((!yes && word != "deny") || arg.empty()) return false;
  if (kind == AskKind::Note && !noteNamed(arg)) return false;
  reply = answer(&kind, arg, yes);
  // Lane E2-ASK2, the cure: an approval ends here whatever its spelling. The command's own code approves what the store holds now,
  // which nobody compared with what he was shown. But for a service he blocked himself: that waits nowhere, and he may allow it again.
  if (reply.empty() && yes && kind != AskKind::Server) reply = askSay("Nothing is waiting under the name \"%s\", so nothing was approved.", askLine(arg, 60).c_str());
  return !reply.empty();
}

}  // namespace plain
}  // namespace agent
