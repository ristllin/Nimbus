// The words and the digests of what waits for the owner, store by store (plain/ask_words.h, lane E2-ASK2).
#include "nimbus/harness/plain/ask_words.h"

#include <cctype>

#include "nimbus/fetch_link.h"
#include "nimbus/harness/plain/chat_commands.h"   // heldNoteAnswer
#include "nimbus/orch/file_aids.h"   // join, Num
#include "nimbus/orch/rbac.h"
#include "nimbus/orch/schedule_tool.h"   // everyText

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
using orch::aids::detail::join;
using orch::aids::detail::Num;
constexpr size_t kLineMax = 220;   // one quoted text on a card

std::string quoted(const std::string& s, size_t max = kLineMax) { return join({"\"", askLine(s, max), "\""}); }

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
    t.body = m.approved ? askFields({"edit", st.rawNext(m.id)}) : askFields({"new", st.raw(m.id)});
    t.text = join({m.approved ? "The assistant wants to change the skill " : "The assistant wants to use a new skill, ", quoted(m.id),
                   m.approved ? ". Until you answer, the version you know stays in use." : "."});
    if (!m.approved && !m.desc.empty()) t.text += join({"\nUsed when: ", askLine(m.desc, kLineMax)});
    t.buttons = nimbus::net::kTgYesNo | nimbus::net::kTgShow;
    out.push_back(std::move(t));
  }
}

AskThing routineAsk(const orch::LoopRecord& l) {
  AskThing t;
  t.kind = AskKind::Routine;
  t.id = l.id;
  const bool once = l.sched.kind == orch::SchedKind::Once;
  const std::string when = whenText(l), shown = askLine(l.prompt, kLineMax);
  const Num next(l.nextRun);
  t.body = askFields({l.name, l.prompt, l.chatId, when, once ? std::string_view(next) : std::string_view()});
  t.text = join({"The assistant wants to run a routine, ", quoted(l.name, 80), " (", when, ").\nIt will do this: ", shown});
  if (shown != l.prompt) t.buttons |= nimbus::net::kTgShow;
  return t;
}

std::string routineAskText(const orch::LoopRecord& l) { return join({l.name, " (", whenText(l), ")\n\n", l.prompt}); }

bool noteAsks(orch::notes::Notebook& nb, const orch::Principal& who, const std::string& chat, const std::string& label,
              std::vector<AskThing>& out) {
  std::vector<orch::notes::PendingNote> held;
  if (!nb.pending(who, held)) return false;
  for (const orch::notes::PendingNote& p : held) {
    AskThing t;
    t.kind = AskKind::Note;
    t.id = join({chat, chat.empty() ? "" : "/", p.id});
    t.body = askFields({p.remove ? "forget" : "keep", p.note.key, p.note.value, p.pin ? "1" : "0", orch::notes::formatLine(p.note)});
    const bool his = chat.empty();
    t.text = join({his ? "The" : "In the chat with ", his ? std::string() : askLine(label.empty() ? chat : label, 60), his ? "" : ", the", " assistant wants to ",
                   p.remove ? "forget " : "remember ", quoted(p.remove ? p.note.key : join({p.note.key, ": ", p.note.value}), 400), ". ",
                   p.why == "outside" ? "It read something from outside first, so it asks you." : "A routine wrote it, so it asks you."});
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
  t.id = join({Num(r.id)});
  t.body = askFields({r.url, r.project, r.name, r.requestedBy});
  t.text = join({"The assistant wants to download ", quoted(r.name, 120), " from ", nimbus::approvalLink(r.url), "."});
  return t;
}

AskThing serverAsk(const std::string& name, const std::string& url, const std::string& rest, const std::string& tools) {
  AskThing t;
  t.kind = AskKind::Server;
  t.id = name;
  t.body = askFields({name, url, rest, tools});
  t.text = join({"The service ", quoted(name, 80), " (", nimbus::approvalLink(url), ") ",
                 tools.empty() ? "waits for your OK before the assistant may use it."
                               : "offers other tools than when you approved it. Until you answer, the assistant asks you before every change."});
  return t;
}

bool carrySkill(SkillStore& st, const std::string& id, bool yes, std::string& line) {
  const SkillResult r = yes ? st.approve(id, SkillCaller::ownerCall()) : st.deny(id, SkillCaller::ownerCall());
  line = skillResultText(id, r);
  return r.ok;
}

bool carryNote(orch::notes::Notebook& nb, const orch::Principal& owner, const std::string& askId, bool yes, std::string& line) {
  bool refused = true;
  return heldNoteAnswer(nb, owner, join({yes ? "approve note " : "deny note ", askId}), line, &refused) && !refused;
}

std::string skillAskText(SkillStore& st, const std::string& id) {
  const std::string next = st.rawNext(id), now = st.raw(id);
  if (next.empty()) return now;
  return join({"The new version:\n\n", next, "\n\nThe version in use:\n\n", now});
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

bool askCommand(AskDesk& desk, const orch::Command& c, bool group, std::string& reply) {
  const auto answer = [&](const AskKind* kind, const std::string& arg, bool yes) {
    return group ? "That can't be answered in a group. Send it in your own chat with the assistant." : desk.answer(kind, arg, yes);
  };
  if (c.verb == "ok" || c.verb == "no") {
    reply = answer(nullptr, c.args, c.verb == "ok");
    return true;
  }
  size_t i = 0;
  while (i < size_t(AskKind::Call) && c.verb != askKindRow(AskKind(i)).command + 1) ++i;   // an action has no command of its own
  if (i == size_t(AskKind::Call)) return false;
  const AskKind kind = AskKind(i);
  std::string arg = c.args, rest = arg;
  const std::string word = wordOf(arg);
  const bool yes = word == "approve";
  if ((!yes && word != "deny") || arg.empty()) return false;
  if (kind == AskKind::Note) {   // "/prefs approve note p1"; "/prefs approve p3" is a rule's ID
    rest = arg;
    if (wordOf(rest) == "note") arg = rest;
    else if (arg.find_first_not_of("0123456789") != std::string::npos) return false;
  }
  reply = answer(&kind, arg, yes);
  // Lane E2-ASK2, the cure: an approval ends here whatever its spelling. The command's own code approves what the store holds now,
  // which nobody compared with what he was shown. But for a service he blocked himself: that waits nowhere, and he may allow it again.
  if (reply.empty() && yes && kind != AskKind::Server) reply = join({"Nothing is waiting under the name ", quoted(arg, 60), ", so nothing was approved."});
  return !reply.empty();
}

}  // namespace plain
}  // namespace agent
