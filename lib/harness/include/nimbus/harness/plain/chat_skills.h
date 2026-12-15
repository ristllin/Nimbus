#pragma once
#include <algorithm>
#include <string>
#include <vector>

#include "nimbus/harness/skill_md.h"

// plain/chat_skills.h - the owner's skills on engine 2 (lane E2-CHAT), from the SKILL.md files the
// old engine's store keeps on the card (/mem/skills/<id>/SKILL.md, parsed with skill_md: the format
// is engine-neutral; the store, its approvals and its index text stay engine 1's).
//   - Only approved skills count (an assistant-made skill waits for the owner on engine 1).
//   - inject: context (or both): the skill rides every request in its own room after the pinned
//     notes (E2-OWN1: 4,096 B, contextFit), as the line "skills/<id>.md:" and the body's lines, whole;
//     one that does not fit is listed in the index instead and read when needed (never cut).
//   - Every other approved skill is one index line "skills/<id>.md: <when to use>" (PRD section 4),
//     read with read_file when the model needs it (FileToolsIo::skillBody: skillBody() below).
// The two forms the model reads (the block's first line and the index line) are PC-0179
// (coverage/PROMPT-CHANGES.md). Header only, host-tested in test_plain_chat_binding.
namespace agent {
namespace plain {

struct SkillFile {
  std::string id;   // the folder name
  std::string md;   // SKILL.md as stored
};

struct ContextSkill {
  std::string id;
  std::string block;       // "skills/<id>.md:" and the body's lines, as the pinned block shows them
  std::string indexLine;   // its index line, for when it does not fit
};

struct ChatSkills {
  std::string index;                   // one line per skill read on demand
  std::vector<ContextSkill> context;   // in id order
};

// The skill store's id rule (SkillStore::validId): letters, digits, '-' and '_', at most 23.
inline bool chatSkillIdOk(const std::string& id) {
  if (id.empty() || id.size() > 23) return false;
  for (char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

// The lines of `text` as the request's notes section keeps them (plain_request.cpp linesOf):
// a control character reads as a space, a line holding only spaces is left out.
inline std::string pinnedLines(const std::string& text) {
  std::string out, line;
  auto flush = [&] {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    for (char& ch : line) {
      const unsigned char c = static_cast<unsigned char>(ch);
      if (c < 0x20 || c == 0x7F) ch = ' ';
    }
    if (line.find_first_not_of(' ') != std::string::npos) out += (out.empty() ? "" : "\n") + line;
    line.clear();
  };
  for (char ch : text) {
    if (ch == '\n') flush();
    else line += ch;
  }
  flush();
  return out;
}

inline std::string skillPath(const std::string& id) { return "skills/" + id + ".md"; }

inline ChatSkills chatSkillsOf(std::vector<SkillFile> files) {
  std::sort(files.begin(), files.end(), [](const SkillFile& a, const SkillFile& b) { return a.id < b.id; });
  ChatSkills out;
  for (const SkillFile& f : files) {
    if (!chatSkillIdOk(f.id)) continue;
    const SkillMd s = parseSkillMd(f.md);
    if (!s.approved) continue;
    std::string when = pinnedLines(s.desc.empty() ? (s.title.empty() ? f.id : s.title) : s.desc);
    std::replace(when.begin(), when.end(), '\n', ' ');
    const std::string line = skillPath(f.id) + ": " + skillUtf8Prefix(when, kSkillIndexDescCap);
    const std::string body = pinnedLines(s.body);
    if ((s.inject == "context" || s.inject == "both") && !body.empty()) {
      out.context.push_back(ContextSkill{f.id, skillPath(f.id) + ":\n" + body, line});
      continue;
    }
    out.index += (out.index.empty() ? "" : "\n") + line;
  }
  return out;
}

// The approved body of skill `id` among `files` (read_file on skills/<id>.md); false when none.
inline bool skillBody(const std::vector<SkillFile>& files, const std::string& id, std::string& out) {
  for (const SkillFile& f : files) {
    if (f.id != id || !chatSkillIdOk(id)) continue;
    const SkillMd s = parseSkillMd(f.md);
    if (!s.approved) return false;
    out = s.body;
    return true;
  }
  return false;
}

// E2-OWN1 (B3): the context skills' own room in the request, 4,096 B (request.h kContextSkillsCeiling): whole skills
// in id order while they fit (the join between two counts); one that does not fit is listed in the index and read
// when needed. Nobody is told in the chat: the Skills page shows which of the two each skill is (skillAttach).
inline constexpr size_t kContextSkillsRoom = 4096;
// The paragraph join that puts the block after the notes (plain_request.cpp addPara): inside the room, so the system
// part (core, index and notes within 8,192 B, then this) is never over 12,288 B (review skills-6).
inline constexpr size_t kContextJoin = 2;
inline std::vector<bool> contextFit(const ChatSkills& s) {
  std::vector<bool> rides;
  size_t used = 0;
  for (const ContextSkill& c : s.context) {
    const size_t n = (used ? 1 : 0) + c.block.size();
    const bool fits = used + n + kContextJoin <= kContextSkillsRoom;   // the room holds the block's own join too
    if (fits) used += n;
    rides.push_back(fits);
  }
  return rides;
}

// The bytes the riding skills take in the request (their blocks and the joins between them), from the skills alone.
inline size_t ridingBytes(const ChatSkills& s) {
  const std::vector<bool> fit = contextFit(s);
  size_t n = 0;
  for (size_t i = 0; i < s.context.size(); ++i)
    if (fit[i]) n += (n ? 1 : 0) + s.context[i].block.size();
  return n;
}

// One approved skill as the requests carry it, for the Skills page: it rides every message (its block's bytes), or
// it is listed and read when needed (its body's bytes).
struct SkillAttach {
  std::string id;
  bool rides = false;
  size_t bytes = 0;
};
inline std::vector<SkillAttach> skillAttach(const std::vector<SkillFile>& files) {
  const ChatSkills cs = chatSkillsOf(files);
  const std::vector<bool> fit = contextFit(cs);
  std::vector<SkillAttach> out;
  for (size_t i = 0; i < cs.context.size(); ++i) out.push_back({cs.context[i].id, fit[i], cs.context[i].block.size()});
  for (const SkillFile& f : files) {
    if (!chatSkillIdOk(f.id)) continue;
    bool context = false;
    for (const ContextSkill& c : cs.context) context = context || c.id == f.id;
    const SkillMd m = parseSkillMd(f.md);
    const bool riding = m.inject == "context" || m.inject == "both";
    if (!context && m.approved && !(riding && pinnedLines(m.body).empty()))   // an empty riding skill shows nothing
      out.push_back({f.id, false, pinnedLines(m.body).size()});
  }
  return out;
}

}  // namespace plain
}  // namespace agent
