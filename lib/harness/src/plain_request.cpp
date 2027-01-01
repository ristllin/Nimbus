// Request composition (plain/request.h, PRD section 4): the system text in its three
// cache blocks and the always-on tool manifest. Every model-facing word comes from
// plain/texts.h; this file only joins, clips and measures. A pure function of its
// facts: the same facts give the same bytes (test_plain_request).
#include "nimbus/harness/plain/request.h"

#include <cstring>
#include <new>
#include <set>

#include "nimbus/orch/notes.h"         // parseLine: a pinned rule (E2-BFIX4)
#include "nimbus/orch/tool_groups.h"
#include "nimbus/orch/tool_registry.h"

namespace agent {
namespace plain {

namespace {

namespace core = texts::core;
namespace td = texts::tool_descriptions;
using nimbus::orch::Principal;
using nimbus::orch::ToolRegistry;

constexpr char kPara[] = "\n\n";
constexpr char kLine[] = "\n";

// Cut at most `max` bytes, never inside a UTF-8 character.
std::string clipUtf8(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t n = max;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
  return s.substr(0, n);
}

// A device-supplied value shown inside a line (a time zone, a model id, one note): one
// line, clipped, so it can never open a line or paragraph of its own. Control bytes
// (CR, DEL included) and the Unicode line breaks (NEL, U+2028, U+2029) become spaces.
std::string oneLine(const std::string& s, size_t max) {
  std::string in = clipUtf8(s, max), out;
  for (size_t i = 0; i < in.size(); i++) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == 0xC2 && i + 1 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0x85) {
      out += ' ';
      i += 1;
    } else if (c == 0xE2 && i + 2 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0x80 &&
               (static_cast<unsigned char>(in[i + 2]) | 1) == 0xA9) {
      out += ' ';
      i += 2;
    } else {
      out += (c < 0x20 || c == 0x7F) ? ' ' : in[i];
    }
  }
  return out;
}

bool blank(const std::string& s) { return s.find_first_not_of(' ') == std::string::npos; }

// The lines of a block that hold something, each made one line (oneLine).
std::vector<std::string> linesOf(const std::string& block) {
  std::vector<std::string> out;
  size_t at = 0;
  while (at < block.size()) {
    size_t end = block.find('\n', at);
    if (end == std::string::npos) end = block.size();
    size_t stop = end;
    if (stop > at && block[stop - 1] == '\r') stop--;
    const std::string line = oneLine(block.substr(at, stop - at), stop - at);
    if (!blank(line)) out.push_back(line);
    at = end + 1;
  }
  return out;
}

// A device-built block shown whole (digests, recent files): its lines joined again, so a
// stray control byte or blank line cannot open structure of its own. Its size is its
// builder's (tx::digestBlock, tx::recentFilesList).
std::string blockOf(const std::string& block) {
  std::string out;
  for (const std::string& l : linesOf(block)) out += (out.empty() ? "" : "\n") + l;
  return out;
}

void addPara(std::string& out, const std::string& para) {
  if (para.empty()) return;
  if (!out.empty()) out += kPara;
  out += para;
}

// `more` is a router: it is offered when registered and not refused by policy or gate. Any other tool: what the caller
// may ever call, whoever caused the turn (ToolRegistry::offeredTo, lane E2-CCH2).
bool offered(const ToolRegistry& reg, const std::string& name, const Principal& who) {
  if (reg.has(name) && reg.isRouter(name))
    return reg.gateOpen(name) && reg.policyFor(name).kind == ToolRegistry::Verdict::Allow;
  return reg.offeredTo(name, who);
}

// A declared tool is in the array only while the registry keeps it always on: one a
// binding moved into a group is listed there by the tools index instead, so no tool is
// shown twice.
bool alwaysOn(const ToolRegistry& reg, const char* name) { return reg.classOf(name).alwaysOn(); }

bool moreOffered(const std::vector<ToolSpec>& tools) {
  return !tools.empty() && tools.back().name == nimbus::orch::kMoreTool;
}

// Sentences joined into one paragraph; a sentence naming a tool this caller cannot call
// is left out (uncallableNames), so the text never offers what the caller cannot do.
struct Para {
  const RequestFacts& f;
  const std::vector<ToolSpec>& tools;
  std::string text;
  void add(const std::string& sentence) {
    if (sentence.empty() || !uncallableNames(sentence, tools, *f.reg, *f.turn->who).empty()) return;
    if (!text.empty()) text += ' ';
    text += sentence;
  }
};

// A group's few words in the tools index (texts.h core::kGroupWords); null: the table's own.
const char* groupWords(const char* group) {
  for (const core::GroupWords& g : core::kGroupWords)
    if (std::strcmp(g.group, group) == 0) return g.words;
  return nullptr;
}
// Lane E2-ALB1: the owner's, where the assistant can change settings. By whose turn it is, never by what the turn may
// call: a wake-up in his chat may not change one, and a line that changed with it would write the whole conversation's
// cache again (plain/prefix.h).
const char* ownerGroupWords(const char* group) {
  return std::strcmp(group, "device") == 0 ? core::kDeviceWordsOwner : groupWords(group);
}
const char* hostedGroupWords(const char* group) {   // by what is registered, like the owner's
  if (std::strcmp(group, "device") == 0) return core::kDeviceWordsHosted;
  if (std::strcmp(group, "code") == 0) return core::kCodeWordsHosted;
  return std::strcmp(group, "media") == 0 ? core::kMediaWordsHosted : groupWords(group);
}
std::string groupsLines(const RequestFacts& f) {
  const char* (*words)(const char* group) = groupWords;
  if (!f.reg->has("device.selftest")) words = hostedGroupWords;
  else if (f.turn->who->owner && f.reg->has("device.control")) words = ownerGroupWords;
  // The settings' words take none of the other groups' room.
  const size_t added = words == ownerGroupWords ? std::strlen(core::kDeviceWordsOwner) - std::strlen(groupWords("device")) : 0;
  return nimbus::orch::groupsIndex(*f.reg, *f.turn->who, words, nimbus::orch::kToolsIndexMax + added);
}

const char* voiceOnWords(const nimbus::orch::ToolRegistry& reg) {   // a hosted Nimbus has no speaker
  return reg.has("speak") ? core::kVoiceOn : core::kVoiceOnNotes;
}

// The servers the owner has not approved yet, in his own request; "" for anybody else.
std::string serversWaiting(const RequestFacts& f) {
  if (!f.turn->who->owner || f.toolServersWaiting.empty()) return std::string();
  std::string names;
  for (const std::string& n : f.toolServersWaiting) names += (names.empty() ? " " : ", ") + oneLine(n, 40);
  return std::string(core::kServersWaiting) + names + ". " + core::kServersApprove;
}
// Which version runs; "" where nobody said it.
std::string versionLine(const RequestFacts& f) {
  return f.version.empty() ? std::string() : core::kDocsVersion + oneLine(f.version, 24) + ".";
}

std::string coreText(const RequestFacts& f, const std::vector<ToolSpec>& tools) {
  std::string out;
  auto para = [&](std::initializer_list<std::string> sentences) {
    Para p{f, tools, std::string()};
    for (const std::string& s : sentences) p.add(s);
    addPara(out, p.text);
  };
  // Fixed whatever the turn's channel (E2-Z13): a channel's own form rides its message as a device note.
  para({f.admin && f.turn->who->owner ? std::string(core::kIdentityOwner) + core::kOwnerOverTelegram
                                      : std::string(core::kIdentityMember) + core::kMemberOverTelegram,
        core::kReplyForm});
  if (f.voice == RequestFacts::Voice::On) para({voiceOnWords(*f.reg)});   // G52: each sentence only when callable
  if (f.voice == RequestFacts::Voice::Off) para({core::kVoiceOff, core::kVoiceSwitch});
  std::string tz;
  if (!f.timeZone.empty()) tz = core::kTimeZone + oneLine(f.timeZone, kTimeZoneMax) + ".";
  para({tz, core::kStamped});
  para({core::kHowToWork, core::kNoLater, core::kOneQuestion, core::kNoPlumbing});
  para({core::kStubs, core::kOlderDays, core::kDeviceLines});
  para({core::kOutside});
  para({core::kRecall});
  if (f.reg->has("docs.search") && moreOffered(tools)) para({core::kDocsFirst, versionLine(f), core::kDocsNewest});
  if (!f.turn->model.empty()) para({core::kModel + oneLine(f.turn->model, kModelNameMax) + "."});
  const std::string idx = moreOffered(tools) ? groupsLines(f) : "";
  if (!idx.empty()) addPara(out, std::string(core::kToolsIndex) + kLine + idx);
  const std::string waiting = serversWaiting(f);
  if (!waiting.empty()) addPara(out, waiting);
  if (f.turn->who->owner && !f.notHere.empty()) addPara(out, f.notHere);   // E2-HAB1
  return out;
}

// The skills index: whole lines newest used first while they fit kSkillsIndexCeiling
// with the header, and a true count of the rest.
std::string skillsSection(const std::string& index, const RequestFacts& f, const std::vector<ToolSpec>& tools) {
  const std::vector<std::string> lines = linesOf(index);
  auto callable = [&](const std::string& t) { return uncallableNames(t, tools, *f.reg, *f.turn->who).empty(); };
  if (lines.empty() || !callable(core::kSkills)) return std::string();
  const std::string more = callable(core::kSkillsMore) ? core::kSkillsMore : "";
  std::string out = core::kSkills;
  size_t shown = 0;
  for (const std::string& l : lines) {
    const size_t left = lines.size() - shown - 1;
    const std::string tail = left ? std::string(kLine) + "+" + std::to_string(left) + more : "";
    if (out.size() + 1 + l.size() + tail.size() > kSkillsIndexCeiling) break;
    out += kLine + l;
    shown++;
  }
  if (shown < lines.size()) out += std::string(kLine) + "+" + std::to_string(lines.size() - shown) + more;
  return out;
}

// A pinned note of kind rule ("key [rule]: value", notes::formatLine).
bool ruleLine(const std::string& l) {
  nimbus::orch::notes::Note n;
  return nimbus::orch::notes::parseLine(l, n) && n.kind == nimbus::orch::notes::Kind::Rule;
}

// Pinned notes: whole lines in order while the notes stay within `budget` bytes. The rules come
// first under their own header (E2-BFIX4), whose bytes come out of the budget.
std::string notesSection(const std::string& notes, size_t budget) {
  std::vector<std::string> rules, rest;
  for (const std::string& l : linesOf(notes)) (ruleLine(l) ? rules : rest).push_back(l);
  const size_t head = std::strlen(core::kRules) + 2 * std::strlen(kLine);   // its header, its line, the join
  if (!rules.empty()) budget = budget > head ? budget - head : 0;
  std::string ruleBody, body;
  size_t used = 0;
  auto add = [&](std::string& to, const std::string& l) {
    const size_t n = (to.empty() ? 0 : 1) + l.size();
    if (used + n > budget) return;   // too long here: the rest still fit
    to += (to.empty() ? "" : kLine) + l;
    used += n;
  };
  for (const std::string& l : rules) add(ruleBody, l);
  for (const std::string& l : rest) add(body, l);
  std::string out = ruleBody.empty() ? ruleBody : std::string(core::kRules) + kLine + ruleBody;
  if (!body.empty()) out += (out.empty() ? "" : kLine) + std::string(core::kNotes) + kLine + body;
  return out;
}

// E2-Z6 G05: the owner's directive, his lines as he wrote them (each made one line), clipped at kDirectiveMax.
std::string directiveSection(const std::string& directive) {
  std::string body;
  for (const std::string& l : linesOf(clipUtf8(directive, kDirectiveMax))) body += (body.empty() ? "" : kLine) + l;
  return body.empty() ? body : std::string(core::kOwnerPrefs) + kLine + body;
}

// E2-Z6 G04: the owner's open questions, whole lines while they fit kOpenQuestionsMax, after the band's words.
std::string openQSection(const RequestFacts& f, const std::vector<ToolSpec>& tools) {
  std::string body;
  for (const std::string& l : linesOf(f.openQuestions))
    if (body.size() + 1 + l.size() <= kOpenQuestionsMax) body += (body.empty() ? "" : kLine) + l;
  if (body.empty() || !f.turn->who->owner) return std::string();
  Para p{f, tools, std::string()};
  p.add(core::kOpenQ);
  p.add(core::kOpenQRemove);
  return p.text + kLine + body;
}

bool validFacts(const RequestFacts& f) { return f.turn && f.turn->who && f.reg; }

void jsonString(std::string& out, const std::string& s) {
  static const char kHex[] = "0123456789abcdef";
  out += '"';
  for (char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += ch;
    } else if (c < 0x20) {
      out += "\\u00";
      out += kHex[c >> 4];
      out += kHex[c & 0xF];
    } else {
      out += ch;
    }
  }
  out += '"';
}

// Words are scanned with capitals so "Search" is one word; a tool name has none.
bool wordChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
bool lowerName(const std::string& w) {
  for (char c : w)
    if (c >= 'A' && c <= 'Z') return false;
  return !w.empty() && w[0] >= 'a' && w[0] <= 'z';
}

// Ruling 30: a refused allocation is a designed state, never an abort. The body's outputs
// are cleared and the call answers TooLarge (tx::digestBlock's rule), so the caller ends the
// turn with its device line and no partial request leaves. Every build of this file has
// exceptions on (host, nimbusd, the engine-2 device envs); a build without them would
// restart on a refusal instead, which loses nothing here (composition stores nothing:
// ruling 30's addendum accepts that, written down).
template <class Body, class Clear>
Status guarded(const char* where, Body&& body, Clear&& clear) {
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS)
  try {
    return body();
  } catch (const std::bad_alloc&) {
    clear();
    return Status::fail(Err::TooLarge, where);
  }
#else
  (void)where;
  (void)clear;
  return body();
#endif
}

Status composeBody(const RequestFacts& facts, SystemBlocks& out) {
  out = SystemBlocks{};
  if (!validFacts(facts)) return Status::fail(Err::InvalidArgument, "plain::composeSystem");
  std::vector<ToolSpec> tools;
  const Status st = toolManifest(facts, tools);
  if (!st.ok()) return Status::fail(st.err, "plain::composeSystem");
  const std::string coreBlock = coreText(facts, tools);
  if (coreBlock.size() > kCoreCeiling) return Status::fail(Err::TooLarge, "plain::composeSystem");

  const std::string skills = skillsSection(facts.skillsIndex, facts, tools);
  // What is left of the system ceiling for the notes' lines, after the core, the skills
  // index, the notes header and the joins between them.
  // A wire that joins the blocks puts kPara between them: counted.
  size_t used = coreBlock.size() + std::strlen(kPara) + skills.size() + std::strlen(core::kNotes) + 1;
  if (!skills.empty()) used += std::strlen(kPara);
  // The notes stay within the system part every chat carries (tx::kSystemCeiling, 8,192 B); the context skills' room
  // (review skills-6) is on top, held by ChatBinding's contextFit to kSystemBytesCeiling in all.
  const size_t room = used < nimbus::orch::tx::kSystemCeiling ? nimbus::orch::tx::kSystemCeiling - used : 0;
  const std::string notes = notesSection(facts.pinnedNotes, room < kPinnedNotesCeiling ? room : kPinnedNotesCeiling);

  out.core = coreBlock;
  addPara(out.notes, directiveSection(facts.directive));   // its own allowance, ahead of the rest (ruling 130 item 2)
  addPara(out.notes, skills);
  addPara(out.notes, notes);
  // E2-OWN1 (B3): the context skills in their own room after the notes, whole skills only (ChatBinding's contextFit).
  if (facts.contextSkills.size() + kContextJoin <= kContextSkillsCeiling) addPara(out.notes, facts.contextSkills);
  addPara(out.notes, openQSection(facts, tools));   // G04: last, it moves when an item is raised
  const std::string digests = blockOf(facts.digestBlock), files = blockOf(facts.recentFiles);
  if (!digests.empty()) addPara(out.digests, std::string(core::kDigests) + kLine + digests);
  if (!files.empty()) addPara(out.digests, std::string(core::kRecentFiles) + kLine + files);
  return Status::success();
}

bool listed(const std::vector<ToolSpec>& tools, const char* name) {
  for (const ToolSpec& t : tools)
    if (t.name == name) return true;
  return false;
}

// E2-Z32: the connectors the owner can still set up, after more's description (in his chats only; "" when none).
// Lane E2-C2: then the one line naming the connectors the device knows and how each is reached.
std::string connectorsLine(const RequestFacts& f, const std::vector<ToolSpec>& tools) {
  if (!f.turn->who->owner) return std::string();
  const bool callable = listed(tools, kConnectorToolsName) && listed(tools, kConnectorCallName);
  const std::string known = connectorLine(f.connectors, callable, listed(tools, "agent_start"));
  if (f.connectorsToAdd.empty()) return known;
  std::string names;
  for (const std::string& n : f.connectorsToAdd) {
    const std::string one = oneLine(n, 32);
    if (names.size() + one.size() > kConnectorNamesMax) break;
    names += (names.empty() ? " " : ", ") + one;
  }
  return std::string(td::kMoreConnectors) + names + "." + known;
}

// Lane E2-C2: the two connector tools are offered in the owner's chats only, while a registry holds an account; a call in
// a turn he did not write is refused (ConnectorTools::ownerTurn).
bool connectorToolShown(const RequestFacts& f, const char* name) {
  const bool conn = std::strcmp(name, kConnectorToolsName) == 0 || std::strcmp(name, kConnectorCallName) == 0;
  return !conn || (f.turn->who->owner && f.connectors.hasAccount());
}

Status manifestBody(const RequestFacts& facts, std::vector<ToolSpec>& out) {
  out.clear();
  if (!validFacts(facts)) return Status::fail(Err::InvalidArgument, "plain::toolManifest");
  for (const td::ToolDecl& d : td::kTools) {
    if (!alwaysOn(*facts.reg, d.name) || !offered(*facts.reg, d.name, *facts.turn->who)) continue;
    if (!connectorToolShown(facts, d.name)) continue;
    out.push_back(ToolSpec{d.name, d.description, declSchema(d, facts.shortHost)});
    if (std::strcmp(d.name, nimbus::orch::kMoreTool) == 0) out.back().description += connectorsLine(facts, out);
  }
  const size_t slots = kMaxAlwaysOnTools + (listed(out, kConnectorToolsName) ? 1 : 0) + (listed(out, kConnectorCallName) ? 1 : 0);
  if (out.size() > slots || toolsBytes(out) > kToolsBytesCeiling) {
    out.clear();
    return Status::fail(Err::TooLarge, "plain::toolManifest");
  }
  return Status::success();
}

}  // namespace

Status composeSystem(const RequestFacts& facts, SystemBlocks& out) {
  return guarded("plain::composeSystem", [&] { return composeBody(facts, out); }, [&] { out = SystemBlocks{}; });
}

Status toolManifest(const RequestFacts& facts, std::vector<ToolSpec>& out) {
  return guarded("plain::toolManifest", [&] { return manifestBody(facts, out); }, [&] { out.clear(); });
}

const td::ToolDecl* toolDecl(const std::string& name) {
  for (const td::ToolDecl& d : td::kTools)
    if (name == d.name) return &d;
  for (const td::ToolDecl& d : td::kBehindMore)
    if (name == d.name) return &d;
  return nullptr;
}

std::string declSchema(const td::ToolDecl& d, bool shortHost) {
  std::string s = d.schema;
  if (d.schemaTail) s += std::to_string(shortHost ? kWriteContentMaxShort : kWriteContentMax) + d.schemaTail;
  return s;
}

size_t toolsBytes(const std::vector<ToolSpec>& tools) {
  std::string out = "[";
  for (size_t i = 0; i < tools.size(); i++) {
    if (i) out += ',';
    out += "{\"name\":";
    jsonString(out, tools[i].name);
    out += ",\"description\":";
    jsonString(out, tools[i].description);
    out += ",\"input_schema\":";
    out += tools[i].schemaJson;
    out += '}';
  }
  out += ']';
  return out.size();
}

namespace {

// Every name a tool goes by for this caller: the class table (planned and old names) and
// whatever the registry holds.
std::set<std::string> knownToolNames(const ToolRegistry& reg, const Principal& who) {
  std::set<std::string> known;
  size_t n = 0;
  const nimbus::orch::ToolClassRow* rows = nimbus::orch::toolClassTable(n);
  for (size_t i = 0; i < n; i++) known.insert(nimbus::orch::spelledFor(who, rows[i].name));
  for (const ToolRegistry::Spec& s : reg.toolSpecs()) known.insert(nimbus::orch::spelledFor(who, s.name));
  return known;
}

// The next whole word at or after `at` that does not continue a word or a file
// extension; `at` moves past it. False at the end of the text.
bool nextWord(const std::string& text, size_t& at, std::string& word, bool& call) {
  while (at < text.size()) {
    const size_t i = at;
    size_t j = i;
    while (j < text.size() && wordChar(text[j])) j++;
    at = j > i ? j : i + 1;
    if (j == i || (i > 0 && text[i - 1] == '.')) continue;
    word = text.substr(i, j - i);
    call = j < text.size() && text[j] == '(';
    return true;
  }
  return false;
}

}  // namespace

std::vector<std::string> uncallableNames(const std::string& text, const std::vector<ToolSpec>& tools,
                                         const ToolRegistry& reg, const Principal& who) {
  const std::set<std::string> known = knownToolNames(reg, who);
  std::set<std::string> callable, bad;
  for (const ToolSpec& t : tools) callable.insert(t.name);
  std::vector<std::string> out;
  std::string word;
  bool call = false;
  for (size_t at = 0; nextWord(text, at, word, call);) {
    if (!lowerName(word) || (!call && !known.count(word)) || callable.count(word)) continue;
    const std::string regName = reg.resolveName(word);
    if (moreOffered(tools) && !reg.classOf(regName).alwaysOn() && reg.offeredTo(regName, who)) continue;
    if (bad.insert(word).second) out.push_back(word);
  }
  return out;
}

nimbus::orch::tx::BoundTools boundTools(const nimbus::orch::ToolRegistry* reg) {
  nimbus::orch::tx::BoundTools b;
  b.search = reg && reg->has("search");
  b.view = reg && reg->has("view");
  return b;
}

}  // namespace plain
}  // namespace agent
