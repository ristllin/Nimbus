// The owner's /skill sub-commands and the owner-facing words for skill changes
// (portable, host-tested). The device's handleMessage only parses and delivers.
#include <algorithm>
#include <cctype>
#include <map>

#include "nimbus/harness/builtin_skills.h"
#include "nimbus/harness/skill_store.h"
#include "nimbus/orch/file_aids.h"   // askAdd
#include "nimbus/orch/place_words.h"

namespace agent {

const SkillCmdRow kSkillCmds[] = {
    {SkillCmd::List, "list", false},       {SkillCmd::Show, "show", true},
    {SkillCmd::Approve, "approve", true},  {SkillCmd::Deny, "deny", true},
    {SkillCmd::Delete, "delete", true},    {SkillCmd::Auto, "auto", true},
    {SkillCmd::Help, "help", false},
};
const size_t kSkillCmdCount = sizeof(kSkillCmds) / sizeof(kSkillCmds[0]);

namespace {

std::string trimmed(const std::string& s) {
  const size_t b = s.find_first_not_of(" \t\r\n");
  const size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}

std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// Lane E2-COPYB (the owner's copy pass of 15 Dec 2026): what the skill does for the owner, no revisions.
std::string statusWords(const SkillMeta& m) {
  if (m.builtin()) return "built in, in use";
  if (!m.approved) return "waiting for your OK, not in use yet";
  if (m.pendingEdit && m.nextStale)
    return "in use; an old suggested change is no longer needed (send /skill deny " + m.id + " to clear it)";
  if (m.pendingEdit) return "in use; a suggested change waits for your OK";
  return "in use";
}

const char* authorWords(const SkillMeta& m) {
  if (m.builtin()) return "built in";
  return m.origin == "agent" ? "written by the assistant" : "written by you";
}

// How many lines an edit adds or removes (a multiset difference: enough for "12
// lines changed" without a diff engine on the device).
int linesChanged(const std::string& a, const std::string& b) {
  std::map<std::string, int> count;
  size_t p = 0;
  auto each = [&p](const std::string& s, std::string& line) {
    if (p >= s.size()) return false;
    size_t e = s.find('\n', p);
    if (e == std::string::npos) e = s.size();
    line = s.substr(p, e - p);
    p = e + 1;
    return true;
  };
  std::string line;
  for (p = 0; each(a, line);) count[line]++;
  for (p = 0; each(b, line);) count[line]--;
  int n = 0;
  for (const auto& kv : count) n += kv.second < 0 ? -kv.second : kv.second;
  return n;
}

}  // namespace

SkillCmd parseSkillCmd(const std::string& args, std::string& arg) {
  const std::string a = trimmed(args);
  const size_t sp = a.find_first_of(" \t");
  const std::string word = lower(sp == std::string::npos ? a : a.substr(0, sp));
  arg = sp == std::string::npos ? std::string() : trimmed(a.substr(sp + 1));
  for (size_t i = 0; i < kSkillCmdCount; ++i) {
    if (word != kSkillCmds[i].word) continue;
    if (kSkillCmds[i].needsId && arg.empty()) return SkillCmd::Help;
    if (kSkillCmds[i].cmd == SkillCmd::Auto) arg = lower(arg);
    return kSkillCmds[i].cmd;
  }
  arg.clear();
  return SkillCmd::Help;
}

std::string skillCmdUsage() {
  return "Send /skill list to see the skills, or /skill show, approve, deny or delete with a skill's name, for example "
         "/skill show weather. /skill auto on or off decides whether the assistant asks you first.";
}

// The owner's words for a refusal, chosen by its code (never by the words of r.err, the model's text).
static std::string refusalText(const std::string& id, const SkillResult& r) {
  switch (r.refusal) {
    case SkillRefusal::NoSuch: return "There's no skill called " + id + ". Send /skill list to see them.";
    case SkillRefusal::Stale:
      return "The assistant's suggested change to " + id + " is out of date because the skill changed since. Send "
             "/skill deny " + id + " to decline it.";
    case SkillRefusal::NothingWaiting: return "Nothing is waiting for skill " + id + ".";
    case SkillRefusal::DropFailed:
      return "Couldn't remove the suggested change to " + id + ". Try again in a minute. (ref N02)";
    case SkillRefusal::InUse:
      return "Skill " + id + " is already in use and nothing is waiting. To remove it, send /skill delete " + id + ".";
    case SkillRefusal::Builtin: return id + " is built in and can't be deleted.";
    case SkillRefusal::DecideFailed: return "Couldn't change skill " + id + ". Try again in a minute. (ref N07)";
    case SkillRefusal::DeleteFailed: return "Couldn't delete skill " + id + ". Try again in a minute. (ref N06)";
    case SkillRefusal::Other: break;
  }
  return "Skill " + id + ": " + r.err;
}

std::string skillResultText(const std::string& id, const SkillResult& r) {
  if (!r.ok) return refusalText(id, r);
  switch (r.outcome) {
    case SkillOutcome::Approved: return "Done. Skill " + id + " is approved and in use.";
    case SkillOutcome::EditApplied: return "Done. The change to " + id + " is saved and in use.";
    case SkillOutcome::EditDiscarded: return "Done. The suggested change to " + id + " is declined; " + id + " stays as it was.";
    case SkillOutcome::Deleted: return "Done. Skill " + id + " is deleted.";
    case SkillOutcome::Unchanged: return "Skill " + id + " is already approved; nothing is waiting.";
    case SkillOutcome::Created:
    case SkillOutcome::Replaced: return "Done. Skill " + id + " is saved.";
    default: break;
  }
  return "Done.";
}

// Lane E2-FIX650: a Virtual Nimbus has no /skill command; there the step is its page's.
static bool onInstance() { return nimbus::orch::place() == nimbus::orch::Place::Instance; }
#define NIMBUS_SKILLS_PAGE " on your Nimbus page under Skills."

std::string skillSelfApproveNotice(const std::string& id, int rev, bool created) {
  (void)rev;
  const std::string said = std::string("The assistant ") + (created ? "added" : "changed") + " the skill \"" + id +
                           "\" and is using it (you let it change skills without asking). ";
  if (onInstance()) return said + "Read it" NIMBUS_SKILLS_PAGE;
  return said + "Reply /skill show " + id + " to read it, or /skill auto off to review changes first.";
}

std::string skillSaveNotes(const SkillResult& r) {
  std::string out;
  for (const std::string& w : r.warnings) out += " Note: " + w + ".";
  return out;
}

std::string skillProposalNotice(const std::string& id, const SkillResult& r) {
  const std::string tail = onInstance() ? std::string(" Read it and turn it on, or decline it," NIMBUS_SKILLS_PAGE)
                                        : " Reply /skill show " + id + " to read it, /skill approve " + id +
                                              " to turn it on, or /skill deny " + id + " to decline it.";
  if (r.outcome == SkillOutcome::EditProposed)
    return "The assistant wants to change the skill \"" + id + "\". It keeps using the current version until you "
           "decide." +
           (onInstance() ? std::string(" See the change and accept or refuse it" NIMBUS_SKILLS_PAGE)
                         : " Reply /skill show " + id + " to see the change, /skill approve " + id +
                               " to accept it, or /skill deny " + id + " to keep the current one.");
  if (r.outcome == SkillOutcome::Replaced)
    return "The assistant updated its new skill \"" + id + "\". It stays off until you approve it." + tail;
  return "The assistant saved a new skill (a how-to it learned), \"" + id + "\". It stays off until you approve it." +
         tail;
}

std::string skillShowText(SkillStore& st, const std::string& id) {
  SkillMeta m;
  if (!st.find(id, m)) return "There's no skill called " + id + ". Send /skill list to see them.";
  std::string out = id + " (" + statusWords(m) + ", " + authorWords(m) + ")\n";
  if (!m.desc.empty()) out += "Used when: " + m.desc + "\n";
  const std::string body = m.approved ? st.liveBody(id, SkillSide{}) : parseSkillMd(st.raw(id)).body;
  out += "\n" + skillUtf8Prefix(body, 600) + (body.size() > 600 ? "..." : "") + "\n";
  if (m.pendingEdit) {
    const SkillMd next = parseSkillMd(st.rawNext(id));
    const int changed = linesChanged(body, next.body);
    out += "\nSuggested change (" + std::to_string(changed) + (changed == 1 ? " line" : " lines") + " different)" +
           (m.nextStale ? ": the skill has changed since, so send /skill deny " + id + " to decline it" : "") +
           ":\n" + skillUtf8Prefix(next.body, 600) + (next.body.size() > 600 ? "..." : "") + "\n";
  }
  return out;
}

std::string skillListText(SkillStore& st, bool selfApprove, const std::function<uint32_t(const std::string& id)>& number) {
  std::string mine, builtins;
  for (const SkillMeta& m : st.list()) {
    if (m.builtin()) {
      builtins += (builtins.empty() ? "" : ", ") + m.id;
      continue;
    }
    const bool waits = number && (!m.approved || (m.pendingEdit && !m.nextStale));
    const uint32_t n = waits ? number(m.id) : 0;
    nimbus::orch::aids::detail::askAdd(mine, "- %s: %s{: send /skill approve %s} (%s)\n", m.id.c_str(), statusWords(m).c_str(),
                                       n ? std::to_string((unsigned long)n).c_str() : "", authorWords(m));
  }
  std::string out = mine.empty()
                        ? std::string("No saved skills yet. Ask the assistant to remember how you like something done.\n")
                        : "Skills (how-tos the assistant follows):\n" + mine;
  if (!builtins.empty()) out += "Built in: " + builtins + "\n";
  out += selfApprove ? "The assistant changes skills without asking. Send /skill auto off to review changes first."
                     : "The assistant asks you before changing a skill. Send /skill auto on to let it change them "
                       "without asking.";
  return out;
}

}  // namespace agent
