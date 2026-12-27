// Sub-agents on engine 2 (plain/agents.h), lane E2-P-SUB: the model's agent tools and the report
// turn over the kept JobEngine.
#include "nimbus/harness/plain/agents.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <set>
#include <utility>

#include "nimbus/harness/plain/notices.h"   // kFireRowTag
#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema
#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/day_start.h"   // formatStart
#include "nimbus/mem_cap.h"   // utf8CapLen - a brief row cut on a character boundary
#include "nimbus/orch/file_aids.h"   // join
#include "nimbus/orch/tx/old_engine.h"   // kOutsideTag
#include "nimbus/orch/vector_memory.h"   // kMcpNs - the LAN principal sees no job (engine 1's sessionVisible)

namespace agent {
namespace plain {

namespace {

namespace orch = nimbus::orch;
namespace tr = texts::tool_results;
namespace dn = texts::stubs;
using Err = orch::tx::Err;
using orch::aids::detail::join;

constexpr size_t kNameMax = 24;

// A file-name segment of a-z0-9- from `in` (other characters become '-', runs of '-' fold).
std::string segment(const std::string& in, size_t max) {
  std::string out;
  for (char c : in) {
    if (out.size() >= max) break;
    const unsigned char u = (unsigned char)c;
    const char lc = (char)std::tolower(u);
    if (std::isalnum(u) && u < 0x80) out += lc;
    else if (!out.empty() && out.back() != '-') out += '-';
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out;
}

std::string str(ArduinoJson::JsonObjectConst a, const char* key) {
  const char* v = a[key].is<const char*>() ? a[key].as<const char*>() : nullptr;
  return v ? std::string(v) : std::string();
}

// Every key of `a` is one of `allowed`.
bool onlyKeys(ArduinoJson::JsonObjectConst a, std::initializer_list<const char*> allowed) {
  for (ArduinoJson::JsonPairConst kv : a) {
    bool ok = false;
    for (const char* k : allowed) ok = ok || kv.key() == k;
    if (!ok) return false;
  }
  return true;
}

// The journal record of `idOrJob` (its tag or its provider job id), false when none.
bool findRecord(const orch::Journal* j, const std::string& idOrJob, orch::JobRecord& out) {
  if (!j || idOrJob.empty()) return false;
  for (int i = 0; i < j->count(); ++i)
    if (j->get(i, out) && (idOrJob == out.tag || idOrJob == out.jobId)) return true;
  return false;
}

std::set<std::string> openTags(const orch::Journal* j) {
  std::set<std::string> tags;
  orch::JobRecord r;
  for (int i = 0; j && i < j->count(); ++i)
    if (j->get(i, r)) tags.insert(r.tag);
  return tags;
}

// A skill by the name the request lists it under ("skills/trip-style.md", chat_skills.h skillPath) or by its id.
std::string skillId(const std::string& named) {
  const std::string lead = "skills/", end = ".md";
  if (named.rfind(lead, 0) != 0 || named.size() <= lead.size() + end.size()) return named;
  const size_t at = named.size() - end.size();
  return named.compare(at, end.size(), end) ? named : named.substr(lead.size(), at - lead.size());
}

struct Tools {
  AgentsDeps d;
  const orch::Journal* journal() const { return d.jobs ? d.jobs->journal() : nullptr; }
  std::string chat() const { return d.chat ? d.chat() : std::string(); }

  // G43, G46: the provider, the kind and the skill slot of agent_start; false when they conflict.
  bool choicesOf(ArduinoJson::JsonObjectConst a, orch::Spawn& s) const {
    // A connector of the owner's the task needs: engine 1's spawn skill, so the JobEngine runs the job on
    // the connector's provider (a Mistral Studio connector: a Mistral sub on Conversations, which attaches
    // it) under engine 1's refusals (keyless, router, someone else's turn). Lane E2-REP5, PC-0275.
    // G46: or a saved skill the JobEngine puts in front of the brief (resolveSkill); one slot, so not both.
    const std::string skill = str(a, "skill"), connector = str(a, "connector");
    if (!skill.empty() && !connector.empty()) return false;
    s.skill = skill.empty() ? connector : skillId(skill);
    // G43: the head may name the provider (engine 1's spawn op: the explicit hint wins, lowercased); a
    // binding held to one backend refuses another.
    std::string provider = str(a, "provider");
    for (char& c : provider) c = (char)std::tolower((unsigned char)c);
    if (!d.backend.empty() && !provider.empty() && provider != d.backend) return false;
    s.provider = d.backend.empty() ? provider : d.backend;
    const std::string category = str(a, "category");
    s.category = category == "code" || category == "ops" ? category : std::string("research");
    return true;
  }

  // The brief's files; false when it is no list of names.
  static bool filesOf(ArduinoJson::JsonVariantConst v, orch::Spawn& s) {
    if (v.isNull()) return true;
    ArduinoJson::JsonArrayConst files = v.as<ArduinoJson::JsonArrayConst>();
    if (files.isNull()) return false;
    for (ArduinoJson::JsonVariantConst f : files) {
      const char* p = f.is<const char*>() ? f.as<const char*>() : nullptr;
      if (!p || !*p) return false;
      s.attach.push_back(p);
    }
    return true;
  }

  // agent_start's arguments as a spawn; false when one is not valid.
  bool spawnOf(ArduinoJson::JsonObjectConst a, orch::Spawn& s) const {
    if (!onlyKeys(a, {"name", "task", "files", "provider", "model", "category", "skill", "connector", "fresh"})) return false;
    if (!a["fresh"].isNull() && !a["fresh"].is<bool>()) return false;
    s.fresh = a["fresh"] | false;
    s.name = str(a, "name");
    s.task = str(a, "task");
    s.model = str(a, "model");
    s.project = kAgentsProject;
    if (s.name.empty() || s.task.empty() || !choicesOf(a, s)) return false;
    return filesOf(a["files"], s);
  }

  // A start in hand. Not on the turn task's stack: the whole request goes out below start(), whose frame stays small, with the
  // texts and records in frames of their own (check_tg_poll_stack.py measures it: "a sub-agent started in a turn").
  struct Start {
    orch::Spawn s;
    HelperStart plan;               // what the helper gets
    std::set<std::string> before;   // the open jobs, before it
    uint32_t lines = 0;             // linesSent(), before it
  };

  __attribute__((noinline)) orch::ToolResult start(ArduinoJson::JsonObjectConst a) {
    const std::string chatId = chat();
    const std::unique_ptr<Start> n(new Start());
    orch::ToolResult no;
    if (!queued(a, chatId, *n, no)) return no;
    const bool noFiles = d.jobs->spawnsUnattended() && !n->s.attach.empty();   // E2-RPT2 (item 91)
    if (d.dispatchNow) {
      d.jobs->noteSpawned();
      d.dispatchNow();
    }
    no = answered(chatId, *n, noFiles ? tr::kAgentNoFiles : "");
    if (no.success && d.reportWait) no.output += d.reportWait(d.jobs->spawnsUnattended());   // E2-SAY1: quiet hours
    return no;
  }

  // The call as a start in the job engine's queue; false with the answer when it is none.
  __attribute__((noinline)) bool queued(ArduinoJson::JsonObjectConst a, const std::string& chatId, Start& n, orch::ToolResult& no) {
    const auto refuse = [&no](const std::string& why) { return no = orch::ToolResult::fail(why), false; };
    if (chatId.empty()) return refuse(tr::kAgentNotStarted);
    if (!spawnOf(a, n.s)) return refuse(tr::kAgentArgs);
    const size_t files = n.s.attach.size();
    if (files > kAgentMaxFiles) return refuse(join({tr::kAgentNotStarted, std::to_string(files), tr::kHelperFiles, std::to_string(kAgentMaxFiles)}));
    n.plan = d.jobs->planStart(n.s, chatId);   // lane E2-SUB1: nothing is queued that cannot go whole
    if (!n.plan.closed.empty())   // the owner's chat; any other would read what stands behind it
      return no = orch::ToolResult::failAccount(tr::kAgentNotStarted + n.plan.whyNot(), tr::kAgentNotStarted + n.plan.cannot), false;
    if (!n.plan.cannot.empty()) return refuse(tr::kAgentNotStarted + n.plan.cannot);
    n.before = openTags(journal());
    n.lines = d.jobs->linesSent();
    (void)d.jobs->takeSpawnNotes(chatId);   // older ones: told when they came, a line to the person or that start's answer
    if (d.jobs->enqueueSpawn(n.s, chatId, /*quiet=*/true)) return true;
    return no = notStarted(d.jobs->takeSpawnNotes(chatId), n.lines), false;
  }

  // What became of it.
  __attribute__((noinline)) orch::ToolResult answered(const std::string& chatId, const Start& n, const char* without) const {
    // Lane E2-SML4 (review S1): a new one goes to the back and only the front one is sent, so it waits exactly while any does. The
    // journal's new record and the notes are then an older one's.
    if (d.jobs->pendingCount())
      return orch::ToolResult::ok(join({tr::kAgentQueued, runner(tr::kAgentFor, n.plan.runsOn, n.s), without, given(n.plan, tr::kAgentGets, n.plan.runsOn)}));
    orch::JobRecord r;
    const orch::Journal* j = journal();
    for (int i = 0; j && i < j->count(); ++i)
      if (j->get(i, r) && !n.before.count(r.tag) && chatId == r.chatId)
        return orch::ToolResult::ok(join({tr::kAgentStarted, r.tag, tr::kAgentJob, r.jobId, runner(tr::kAgentOn, join({r.backend, "/", r.model}), n.s),
                                         without, given(n.plan, tr::kAgentGot, r.backend)}));
    return notStarted(d.jobs->takeSpawnNotes(chatId), n.lines);
  }

  // Lane E2-SUB1: the provider and model that run it, and the named ones when they are not those.
  std::string runner(const char* lead, const std::string& runsOn, const orch::Spawn& s) const {
    return d.jobs->checksStarts() ? runnerText(lead, runsOn, s.provider, s.model) : std::string();
  }

  // Lane E2-SUB1: what the helper of a start got (`lead`: got, or gets once a place is free), and the provider's own tool that
  // it was named for and does not have there: those three get plain chat requests (openai_compat.cpp, custom.cpp).
  std::string given(const HelperStart& plan, const char* lead, const std::string& runsOn) const {
    if (!d.jobs->checksStarts()) return std::string();
    const std::string at = runsOn.substr(0, runsOn.find('/'));
    const bool bare = at == "zai" || at == "cumulo" || at == "custom";
    std::string out = lead + gotText(plan);
    if (bare && JobEngine::isProvidersOwn(plan.skillId)) out += join({tr::kHelperOn, at, tr::kHelperHasNo, plan.skillId, tr::kHelperTool});
    return out;
  }

  // E2-FIX610: the job engine's reason is a key, a credit or a limit of the owner's in most of its refusals. E2-SML2: it
  // chose the words for this chat already (JobEngine::accountWhy); the mark keeps them off a receipt. `lines`: linesSent() before the start: a line since is the device's own about it.
  orch::ToolResult notStarted(const std::string& notes, uint32_t lines) const {
    const std::string text = tr::kAgentNotStarted + notes;
    orch::ToolResult r = orch::ToolResult::failAccount(text, text);
    if (d.jobs->linesSent() != lines) r.code = orch::kToolCodeAccountTold;
    return r;
  }

  orch::ToolResult list(const orch::Principal& who) {
    const std::string chatId = who.ns == orch::kMcpNs ? std::string() : chat();   // E2-Z7 G08: never the LAN
    if (chatId.empty()) return orch::ToolResult::ok(tr::kAgentNone);
    std::string ledger = d.jobs->spawnLedgerText(chatId);
    const size_t nl = ledger.find('\n');   // the ledger's head line is the old engine's framing
    std::string out = nl == std::string::npos ? std::string() : ledger.substr(nl + 1);
    orch::JobRecord r;
    const orch::Journal* j = journal();
    for (int i = 0; j && i < j->count(); ++i) {   // a job a restart left open has no ledger line
      if (!j->get(i, r) || chatId != r.chatId || out.find(std::string("(") + r.tag + ",") != std::string::npos) continue;
      out += join({"- ", r.name[0] ? r.name : r.tag, " (", r.tag, ", ", r.backend, "/", r.model, ")", tr::kAgentOpen});
    }
    return orch::ToolResult::ok(out.empty() ? std::string(tr::kAgentNone) : out);
  }

  orch::ToolResult stop(ArduinoJson::JsonObjectConst a, const orch::Principal& who) {
    const std::string chatId = chat();
    if (chatId.empty()) return orch::ToolResult::fail(tr::kAgentNoJob);
    const std::string id = str(a, "id");
    if (id.empty() || !onlyKeys(a, {"id"})) return orch::ToolResult::fail(tr::kAgentArgs);
    orch::JobRecord r;
    const bool open = findRecord(journal(), id, r);
    const bool mine = open && (chatId == r.chatId || who.owner);
    if (mine ? d.jobs->cancel(r.tag)
             : (!open && (d.jobs->stopping(id.c_str()) || d.jobs->cancelQueued(chatId, id))))
      return orch::ToolResult::ok(std::string(tr::kAgentStopping) + (open ? r.tag : id.c_str()));
    return orch::ToolResult::fail(std::string(tr::kAgentNoJob) + id);
  }
};

}  // namespace

Status agentReportPath(const std::string& id, const std::string& name, std::string& out) {
  const std::string sid = segment(id, kNameMax);
  if (sid.empty() || sid != id) return Status::fail(Err::InvalidArgument, "plain::agentReportPath");
  std::string n = segment(name, kNameMax);
  if (n.empty()) n = "report";
  out = std::string(kAgentsProject) + "/" + sid + "-" + n + ".md";
  return Status::success();
}

std::string agentReportFile(const std::string& text) {
  return text.empty() || text.back() == '\n' ? text : text + '\n';
}

void WhoIsThere::wrote(const std::string& chat, uint64_t now) {
  at_.erase(std::remove_if(at_.begin(), at_.end(),
                           [&](const std::pair<std::string, uint64_t>& e) { return e.first == chat || e.second + kForS <= now; }),
            at_.end());
  at_.emplace_back(chat, now);
}

bool WhoIsThere::there(const std::string& chat, uint64_t now) const {
  return std::any_of(at_.begin(), at_.end(),
                     [&](const std::pair<std::string, uint64_t>& e) { return e.first == chat && now < e.second + kForS; });
}

std::string reportWaitText(const QuietHours& q, uint64_t now, int16_t tzMinutes, bool unattended) {
  if (!now) return std::string();   // no clock: no time to name
  if (!inQuiet(q, now, tzMinutes) && !inQuiet(q, now + WhoIsThere::kForS, tzMinutes)) return std::string();
  char at[6];
  orch::day::formatStart(q.endMinute, at);
  return std::string(unattended ? tr::kAgentQuietAlone : tr::kAgentQuietPerson) + at;
}

Status registerAgentTools(orch::ToolRegistry& reg, const AgentsDeps& d) {
  if (!d.jobs || !d.chat) return Status::fail(Err::InvalidArgument, "plain::registerAgentTools");
  auto tools = std::make_shared<Tools>();
  tools->d = d;
  const auto add = [&reg](const char* name, orch::ToolHandler h) {
    const auto* decl = toolDecl(name);
    if (decl) reg.add(decl->name, decl->description, std::move(h), declSchema(*decl, false));
    return decl != nullptr;
  };
  const bool ok =
      add("agent_start", [tools](ArduinoJson::JsonObjectConst a, const orch::Principal&) { return tools->start(a); }) &&
      add("agent_list", [tools](ArduinoJson::JsonObjectConst, const orch::Principal& who) { return tools->list(who); }) &&
      add("agent_stop", [tools](ArduinoJson::JsonObjectConst a, const orch::Principal& who) { return tools->stop(a, who); });
  return ok ? Status::success() : Status::fail(Err::NotFound, "plain::registerAgentTools.decl");
}

std::string agentReportNote(const JobEngine::FreshResult& f, size_t room) {
  // The name is the assistant's: it can neither end the line nor pose as the id behind it (ChatBinding::noteOf reads that; review R9).
  std::string name = f.model.empty() ? f.tag : f.model;
  std::string ran = f.ran;
  for (std::string* named : {&name, &ran})
    for (char& c : *named)
      if ((unsigned char)c < 0x20 || c == 0x7f || c == '=') c = ' ';
  std::string head = dn::kAgentReport + name + dn::kAgentId + f.tag;
  if (f.failed) head += dn::kAgentFailed;
  for (size_t i = 0; i < f.saved.size(); ++i) head.append(i || !f.whole ? dn::kAgentFile : dn::kAgentSaved).append(f.saved[i]);
  return head + ran + "\n" + fenceOutsideContent(f.shown(room) + f.hint + f.provenance);
}

size_t noteShown(const orch::tx::Item& note, uint64_t closedThrough) {
  const size_t whole = note.x.size();
  if (note.note != orch::tx::NoteClass::Agent || note.q > closedThrough) return whole;
  // A close of the fence with a line behind it: a note an older version joined from several reports, each with its own first line.
  if (note.x.find(kOutsideContentCloseLine) != std::string::npos) return whole;
  // The words stand right behind the job's tag: neither its name nor a file's can pose as them (review W11).
  const size_t head = note.x.find('\n'), at = note.x.find(' ', note.x.find(dn::kAgentId) + sizeof dn::kAgentId - 1);
  return head != std::string::npos && at < head && note.x.compare(at, sizeof dn::kAgentSaved - 1, dn::kAgentSaved) == 0 ? head : whole;
}

namespace {

// The chat a result reports to: the one that started it, else the arrival's.
const std::string& reportChat(const JobEngine::FreshResult& f, const std::string& chatId) {
  return f.chatId.empty() ? chatId : f.chatId;
}

}  // namespace

// Lane E2-Z41: a result the quiet-hours hold keeps (on hosted a routine's only) waits: out of `taken`. The others run now.
static std::vector<JobEngine::FreshResult> heldOf(const JobEngine& jobs, std::vector<JobEngine::FreshResult>& taken) {
  std::vector<JobEngine::FreshResult> kept;
  for (auto it = taken.begin(); it != taken.end();)
    if (jobs.reportHeld(*it)) kept.push_back(std::move(*it)), it = taken.erase(it);
    else ++it;
  return kept;
}

// Lane E2-UNA2 (list item 81): a report turn that said nothing sends its results as they are. Where the model itself chose to say
// nothing, not those of a helper that a routine started: "tell me only when something changed" is a normal order, and its silence
// is the answer. Lane E2-RPT2: one the turn did not take goes out too, one told before never.
static bool goesOutRaw(const Status& ranAs, const JobEngine::FreshResult& f) {
  using Fate = JobEngine::FreshResult::Fate;
  if (f.fate != Fate::InTurn) return f.fate == Fate::Raw;
  return ranAs.err == Err::Untold || (ranAs.err == Err::NotFound && !f.routine);
}

Status deliverReports(JobEngine& jobs, const std::string& chatId, const ReportTurnFn& turn, int& ran) {
  ran = 0;
  if (!turn) return Status::fail(Err::InvalidArgument, "plain::deliverReports");
  const JobEngine::FreshScope scope = jobs.freshScopeFor(chatId);
  std::vector<JobEngine::FreshResult> taken = jobs.takeResults(&scope);   // consumed here, put back below if not run
  jobs.restoreFresh(heldOf(jobs, taken));
  const uint32_t run = jobs.takenRun();   // read once: what goes out raw below takes results too (review U12)
  while (!taken.empty()) {   // one turn per chat, in the order each chat's first result came (results kept in their order)
    const std::string chat = reportChat(taken.front(), chatId);
    std::vector<JobEngine::FreshResult> mine, rest;
    for (JobEngine::FreshResult& f : taken) (reportChat(f, chatId) == chat ? mine : rest).push_back(std::move(f));
    jobs.setSpawnOrigin(JobEngine::SpawnOrigin{true, true, false, run});   // one wave of the run
    const Status st = turn(chat, mine);
    jobs.setSpawnOrigin(JobEngine::SpawnOrigin{});
    taken = std::move(rest);
    const bool waits = st.err == Err::Busy;
    mine.erase(std::remove_if(mine.begin(), mine.end(), [&](const JobEngine::FreshResult& f) {
      const bool done = !waits || f.fate == JobEngine::FreshResult::Fate::Told;   // one told before does not wait with the others (review R1)
      const bool raw = !waits && goesOutRaw(st, f);   // marked where it goes out (deliverOwnerFallback): held back it waits on (review W1)
      if (done) ++ran;
      if (done && !raw) jobs.markReported(f.tag);
      return done && !raw;
    }), mine.end());
    if (waits) {   // put back: this chat's, then the next ones'
      jobs.restoreFresh(std::move(taken));
      jobs.restoreFresh(std::move(mine));
      return st;
    }
    if (!mine.empty()) jobs.deliverRaw(std::move(mine));   // lane E2-UNA2: they go out as they are
  }
  return Status::success();
}

// Engine 1's /clear boundary row, or engine 2's /clear cutoff (the newest row of the closed conversation).
static bool clearBoundary(const orch::EpisodicMessage& m, const std::string& clearedThru) {
  if (("," + m.tags + ",").find(",ev:clear,") != std::string::npos) return true;
  return !clearedThru.empty() && m.id == clearedThru;
}

// A row a sub-agent's brief may hold: a person's or the assistant's words. E2-NTC1: a device notice's row (ev:ntc) is no
// one's words and may carry outside text unfenced: never in a brief. E2-SML2: nor a scheduled message's row (fire:<id>):
// the brief is what it was before such rows were kept.
static bool briefRow(const orch::EpisodicMessage& m) {
  if ((m.role != "user" && m.role != "assistant") || isJobDelivery(m.tags) || m.text.empty()) return false;
  return ("," + m.tags + ",").find(",ev:ntc,") == std::string::npos && m.tags.rfind(kFireRowTag, 0) != 0;
}

static bool markedRow(const orch::EpisodicMessage& m) {
  return ("," + m.tags + ",").find("," + std::string(orch::tx::kOutsideTag) + ",") != std::string::npos;
}

// The bytes of a line break at t[i], 0 for none: a message must not open a line of its own, so NEL, LS and PS count too.
static size_t breakAt(const std::string& t, size_t i) {
  const auto at = [&t](size_t k) { return k < t.size() ? (unsigned char)t[k] : 0; };
  const unsigned char c = at(i);
  if (c == '\n' || c == '\r' || c == '\v' || c == '\f' || (c >= 0x1C && c <= 0x1E)) return 1;
  if (c == 0xC2 && at(i + 1) == 0x85) return 2;
  return c == 0xE2 && at(i + 1) == 0x80 && (at(i + 2) == 0xA8 || at(i + 2) == 0xA9) ? 3 : 0;
}

static std::string onOneLine(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();) {
    const size_t br = breakAt(text, i);
    if (br) out += ' ';
    else out += text[i];
    i += br ? br : 1;
  }
  return out;
}

// A message's words for a brief: whole, or cut between words with what is missing.
static std::string briefWords(const std::string& text) {
  if (text.size() <= kBriefRowMax) return text;
  size_t end = (size_t)nimbus::utf8CapLen(text.data(), (int)text.size(), (int)kBriefRowMax);
  const size_t gap = text.find_last_of(" \t\n\r", end);
  if (gap != std::string::npos && gap >= kBriefRowMin) end = gap;   // a word longer than the room between is cut
  return text.substr(0, end) + tr::kBriefCut + std::to_string(text.size() - end) + tr::kBriefCutMore;
}

std::string briefContext(const std::vector<orch::EpisodicMessage>& newestFirst, const std::string& clearedThru) {
  std::vector<std::string> lines;   // newest first
  for (const orch::EpisodicMessage& m : newestFirst) {
    if (lines.size() >= kBriefRows || clearBoundary(m, clearedThru)) break;
    if (!briefRow(m)) continue;
    const std::string words = briefWords(m.text);
    lines.push_back(m.role + ": " + onOneLine(markedRow(m) ? fenceOutsideContent(words) : words) + "\n");
  }
  if (lines.empty()) return std::string();
  std::string out = tr::kBriefContext;
  for (auto it = lines.rbegin(); it != lines.rend(); ++it) out += *it;
  return out;
}

void beginPersonRun(JobEngine& jobs, const std::string& chatId) {
  jobs.setSpawnOrigin(JobEngine::SpawnOrigin{false, false, false, jobs.beginRun(chatId)});
}

orch::UnattendedFacts reportTurnFacts() {
  orch::UnattendedFacts f;
  f.cls = orch::TurnClass::SubagentReport;
  f.outside = true;
  return f;
}

}  // namespace plain
}  // namespace agent
