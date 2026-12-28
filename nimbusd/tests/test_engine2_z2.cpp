// test_engine2_z2 - lane E2-Z2, offline: the hosted engine-2 gaps this lane closes, each through Engine2Host and a
// scripted provider that answers every provider's format (no model call, no network):
//   (a) G01: a head that answers 5xx moves to the next keyed provider of the instance's priority;
//   (b) G01: a parked head's next message answers on the stand-in, with no request to the parked provider;
//   (c) G01: the idle re-check asks the parked head once, clears the park, and the owner gets one back line;
//   (d) G02: a rule in engine 1's rules file reaches the engine-2 request; a /prefs add reaches the next turn; a note
//       an agent report changed is held, listed by /prefs and approved there;
//   (e) G03: the assistant saves a skill (it waits for the owner, who is told), the approved skill reaches the turn,
//       the assistant deletes it, and a save after outside content stays waiting;
//   (f) G26: /mcp on an engine-2 instance answers from engine 2's registry: tools/list names note, and a note set
//       from an outside client is held for the owner's approval in engine 2's notes (ruling 130 item 7);
//   (g) G33: engine 2 chosen in mem/engine.json on a head it has no route for: engine 1 runs that boot, the control surface binds,
//       /api/state says engine 1 and why, and POST /api/engine engine=1 switches back;
//   (h) G104: on a direct head that takes file ids a photo is uploaded once and every round names it by id, no
//       bytes; a routed head uploads nothing and sends the bytes;
//   (i) G106: the Cumulo router refuses engine 2's head: a 401 marks the Providers badge rejected, a 402 for credits
//       marks it "nocredits", and an answer marks it working again.
#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>
#include <numeric>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_host.h"
#include "engine2_route.h"
#include "hosted_skills.h"
#include "http_control.h"
#include "reply_buffer.h"
#include "report_turn.h"
#include "nimbus/orch/provider_park.h"
#include "test_util.h"

namespace sp = harness_test::scripted;
namespace orch = nimbus::orch;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

struct Out {
  std::string chat, text;
};

// A provider per host: `down` answers 500, `refuse` 401, anything else answers in its own format.
struct Model : sp::ScriptedProvider {
  std::string down, refuse;
  std::string reply = "Answered.";
  int refuseStatus = 401;
  std::string refuseBody = R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})";
  Model() {
    respondWith([this](const sp::Recorded& r, size_t) {
      if (r.req.host == down) return sp::httpError(500);
      if (r.req.host == refuse) {
        sp::Step s;
        s.status = refuseStatus;
        s.errorBody = refuseBody;
        return s;
      }
      return sp::say(reply);
    });
  }
  size_t to(const std::string& host, size_t from = 0) const {
    size_t n = 0;
    for (size_t i = from; i < requests().size(); ++i) n += requests()[i].req.host == host;
    return n;
  }
};

constexpr const char* kAnt = "api.anthropic.com";
constexpr const char* kOai = "api.openai.com";

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  Model model;
  std::vector<Out> sent;
  std::vector<std::string> priority = {"anthropic", "openai"};
  std::string chatId = "owner", prefsPath;
  agent::SkillStore* skills = nullptr;
  std::function<agent::websearch::Result(const std::string&, int)> search;
  std::string head = "anthropic", headModel = "claude-haiku-5-5", photoDir;
  std::function<int(nimbus::orch::TurnImages&, int&)> upload;
  std::function<nimbus::orch::Role(const std::string&)> roleOf;
  std::function<bool(uint32_t)> deleteUploads;
  std::function<void(const std::string&, int, bool, const std::string&)> refused;
  std::function<void(const std::string&)> worked;
  std::vector<std::string>* rows = nullptr;   // the history the page reads back: "chat role text" (E2-SAY1)
  std::unique_ptr<nimbusd::Engine2Host> host;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  std::string start() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [this] { return head; };
    o.model = [this] { return headModel; };
    o.routerHost = "router.test";
    o.photoDir = photoDir;
    o.uploadPhotos = upload;
    if (roleOf) o.roleOf = roleOf;
    o.deleteUploads = deleteUploads;
    o.headRefused = refused;
    o.headWorked = worked;
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.keyFor = [](const std::string&) { return std::string("k-fake-e2z2"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string& chat, const std::string& text) { sent.push_back({chat, text}); };
    o.transport = &model;
    o.priority = [this] { return priority; };
    o.modelFor = [](const std::string& p) { return p == "openai" ? std::string("gpt-5.6") : std::string("claude-haiku-5-5"); };
    o.send.ownerChat = [] { return std::string("1001"); };
    o.chatId = chatId;
    o.prefsPath = prefsPath;
    o.skills = skills;
    o.webSearch.search = search;
    if (rows)
      o.captureRow = [this](const std::string& chat, const char* role, const std::string& text, const std::string&) {
        rows->push_back(chat + " " + role + " " + text);
        return "m" + std::to_string(rows->size());
      };
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
};

void resetPark() {
  orch::providerPark().clear();
  agent::plain::backLines().clear();
}

// Noon UTC (the test offset is 0): outside quiet hours.
void toNoon() {
  const uint64_t have = nimbusd::vclock::epoch() % 86400;
  nimbusd::vclock::advance(have <= 12 * 3600 ? 12 * 3600 - have : 86400 - (have - 12 * 3600));
}

void caseFailover(ndtest::Ctx& c) {
  std::printf("  (a) G01: a 5xx head moves to the next keyed provider\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2fo");
  Host h(dir);
  h.model.down = kAnt;
  h.model.reply = "From the fall-back.";
  c.eq(h.start(), "", "the host starts");
  const nimbusd::PlainTurn t = h.host->say("owner", "hello", "web");
  c.ok(h.model.to(kAnt) >= 1, "the head was asked");
  c.ok(h.model.to(kOai) == 1, "the turn moved to the next keyed provider (" + std::to_string(h.model.to(kOai)) + ")");
  c.ok(t.ending == nimbusd::PlainEnding::Reply && t.out.switches > 0, "...and replied there");
  bool told = false;
  for (const Out& o : h.sent) told = told || has(o.text, "From the fall-back.");
  c.ok(told, "the fall-back's answer reached the owner");
  h.host.reset();
  resetPark();
  ndtest::rmTree(dir);
}

void caseStandInAndBack(ndtest::Ctx& c) {
  std::printf("  (b) G01: a parked head answers on the stand-in; (c) the idle re-check and the back line\n");
  resetPark();
  toNoon();
  const std::string dir = ndtest::scratchDir("e2z2park");
  Host h(dir);
  h.model.refuse = kAnt;
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say("owner", "hello", "web");   // the head refuses its key: parked (the turn may move on)
  orch::ParkEntry e;
  c.ok(agent::plain::parkEntryOf("anthropic", nimbusd::vclock::steadyMs(), e) && e.kind != orch::ParkKind::None,
       "the refused key parks the head");
  const size_t before = h.model.requests().size();
  h.sent.clear();
  const nimbusd::PlainTurn t = h.host->say("owner", "are you there", "web");
  c.ok(h.model.to(kAnt, before) == 0, "the parked head gets no request");
  c.ok(h.model.to(kOai, before) == 1 && t.ending == nimbusd::PlainEnding::Reply, "the message answers on the stand-in");
  c.ok(t.stated != "plain-rig:held", "...it is not held");
  // (c) the provider answers again: the idle re-check asks it once, after the park's wait.
  h.model.refuse.clear();
  h.sent.clear();
  c.ok(!h.host->parkUpkeep() || h.model.to(kAnt, before) == 0, "no re-check before the park's wait");
  const size_t asked = h.model.requests().size();
  nimbusd::vclock::advance(orch::ProviderPark::kRecheckMs / 1000 + 60);
  c.ok(h.host->parkUpkeep(), "the idle re-check runs once the wait is over");
  c.ok(h.model.to(kAnt, asked) == 1, "...one request to the parked provider");
  c.ok(!agent::plain::parkEntryOf("anthropic", nimbusd::vclock::steadyMs(), e) || e.kind == orch::ParkKind::None,
       "the park is cleared");
  const std::string back = agent::plain::backLine("anthropic", "claude-haiku-5-5");
  size_t web = 0, tg = 0;
  for (const Out& o : h.sent) {
    web += o.chat == "owner" && o.text == back;
    tg += o.chat == "1001" && o.text == back;
  }
  c.ok(web == 1 && tg == 1, "the owner is told once on the web chat and his Telegram chat (" + back + ")");
  nimbusd::vclock::advance(60);
  (void)h.host->parkUpkeep();
  c.ok(h.sent.size() == 2, "...and not again");
  h.host.reset();
  resetPark();
  ndtest::rmTree(dir);
}

std::string slurp(const std::string& path) {
  std::string s;
  nimbusd::fsutil::readFile(path, s);
  return s;
}

// A rig over the host's data directory (its rules store, its access table: the web chat is the owner's).
nimbusd::NimbusdRig::Options rigOptions(const std::string& dir) {
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  opt.engine = 2;
  return opt;
}

void caseRules(ndtest::Ctx& c) {
  std::printf("  (d) G02: the owner's standing rules and the held notes\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2rules");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
  const std::string added = nimbus::orch::prefsCommand(rig.prefsContext(), "add Sign every answer with OTTER");
  c.ok(has(added, "Done. The assistant follows this"), "engine 1's rules file holds a rule (" + added + ")");
  Host h(dir);
  h.chatId = nimbusd::kWebChatId;
  h.prefsPath = rig.prefsPath();
  c.eq(h.start(), "", "the host starts");
  (void)h.host->say(nimbusd::kWebChatId, "hello", "web");
  c.ok(!h.model.requests().empty() && has(h.model.last().body, "Sign every answer with OTTER"),
       "the rule from the rules file is in the engine-2 request");
  h.sent.clear();
  nimbusd::engine2Command(rig, *h.host, [&h](const std::string& chat, const std::string& t) { h.sent.push_back({chat, t}); },
                          nimbusd::kWebChatId, "/prefs add Never mention the PELICAN");
  c.ok(h.sent.size() == 1 && has(h.sent[0].text, "Done. The assistant follows this"), "/prefs add answers on engine 2");
  (void)h.host->say(nimbusd::kWebChatId, "and now", "web");
  c.ok(has(h.model.last().body, "Never mention the PELICAN"), "...and the new rule reaches the next turn");
  // A note an agent's report changed waits for the owner; /prefs lists it and approves it.
  h.model.push(sp::call("note", R"({"op":"set","key":"tea","value":"Buy oolong.","pin":true})"));
  h.model.push(sp::say("Noted."));
  (void)ndtest::reportTurn(*h.host, nimbusd::kWebChatId, "job0007", "three shops sell oolong.");
  c.ok(!has(slurp(dir + "/mem/notes/owner.md"), "oolong") && has(slurp(dir + "/mem/notes/owner.pending.md"), "oolong"),
       "the report's note change is held");
  std::vector<nimbus::orch::notes::PendingNote> held;
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole(nimbusd::kWebChatId, nimbus::orch::Role::Admin);
  c.ok(h.host->notes().pending(owner, held) && held.size() == 1, "one note is held");
  const std::string id = held.empty() ? std::string("none") : held[0].id;
  h.sent.clear();
  nimbusd::engine2Command(rig, *h.host, [&h](const std::string& chat, const std::string& t) { h.sent.push_back({chat, t}); },
                          nimbusd::kWebChatId, "/prefs");
  c.ok(h.sent.size() == 1 && has(h.sent[0].text, id) && has(h.sent[0].text, "oolong"), "/prefs lists the held note");
  h.sent.clear();
  nimbusd::engine2Command(rig, *h.host, [&h](const std::string& chat, const std::string& t) { h.sent.push_back({chat, t}); },
                          nimbusd::kWebChatId, "/prefs approve note " + id);
  c.ok(h.sent.size() == 1 && has(h.sent[0].text, "Done. The assistant remembers it"), "/prefs approve note answers (" +
                                                                     (h.sent.empty() ? std::string() : h.sent[0].text) + ")");
  c.ok(has(slurp(dir + "/mem/notes/owner.md"), "oolong"), "...and the note is set");
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-SAY1: a rule that took the place of pinned notes is told of wherever it was saved: on the page while the instance
// runs, and before its start. Once each.
void caseRuleMakesRoom(ndtest::Ctx& c) {
  std::printf("  (d1) a rule saved on the page makes room among the pinned notes\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2room");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
  nimbusd::fsutil::mkdirs(dir + "/mem/notes");
  std::string pinned;
  for (int i = 0; pinned.size() + 40 < nimbus::orch::notes::kOwnerCaps.pinned; ++i) pinned += "fact-" + std::to_string(i) + ": " + std::string(24, 'x') + "\n";
  c.ok(nimbusd::fsutil::writeFileAtomic(dir + "/mem/notes/owner.md", pinned), "the pinned notes are full");
  const auto told = [](const Host& h, const char* chat) {
    size_t n = 0;
    for (const Out& o : h.sent) n += o.chat == chat && has(o.text, "looks these notes up only when it needs them: fact-");
    return n;
  };
  Host h(dir);
  std::vector<std::string> rows;
  h.rows = &rows;
  h.chatId = nimbusd::kWebChatId;
  h.prefsPath = rig.prefsPath();
  // What the page can still show after it read its history again: the owner's rows with the words.
  const auto kept = [&rows](const std::string& words) {
    const std::string own = std::string(nimbusd::kWebChatId) + " system ";
    return std::count_if(rows.begin(), rows.end(), [&](const std::string& r) { return r.rfind(own, 0) == 0 && has(r, words); });
  };
  const std::string room = "looks these notes up only when it needs them: fact-";
  (void)nimbus::orch::prefsCommand(rig.prefsContext(), "add Never message me on Sundays, not even when a routine asks for it");
  c.eq(h.start(), "", "the host starts");
  c.eqi((int)kept(room), 1, "...and the page's history keeps the line");
  c.ok(told(h, nimbusd::kWebChatId) == 1 && told(h, "1001") == 1, "a rule saved before the start: told on the page and on Telegram");
  h.sent.clear();
  (void)h.host->say(nimbusd::kWebChatId, "hello", "web");
  c.ok(told(h, nimbusd::kWebChatId) == 0, "...once");
  (void)nimbus::orch::prefsCommand(rig.prefsContext(), "add Always give prices in euros and name the shop they come from");
  (void)h.host->say(nimbusd::kWebChatId, "hello again", "web");
  c.ok(told(h, nimbusd::kWebChatId) == 1 && told(h, "1001") == 1, "a rule saved while it runs: the same");
  c.eqi((int)kept(room), 2, "...kept as well");
  // A changed copy of a rule that the page removes: its words are told to the owner alone, once.
  h.sent.clear();
  const std::string file = dir + "/mem/notes/owner.md", rule = "rule-p1 [rule]: ", own = "Never message me on Sundays, but birthdays are fine";
  std::string notes;
  c.ok(nimbusd::fsutil::readFile(file, notes) && notes.find(rule) != std::string::npos, "the copy of rule p1 is there");
  const size_t at = notes.find(rule) + rule.size();
  notes.replace(at, notes.find('\n', at) - at, own);
  c.ok(nimbusd::fsutil::writeFileAtomic(file, notes), "the copy was changed");
  (void)nimbus::orch::prefsCommand(rig.prefsContext(), "remove p1");
  const auto words = [&](const char* chat) {
    size_t n = 0;
    for (const Out& o : h.sent) n += (!chat || o.chat == chat) && has(o.text, "note of rule p1 had other words than your rule. It's gone now. It said: \"" + own + "\"");
    return n;
  };
  (void)h.host->say(nimbusd::kWebChatId, "and now", "web");
  c.ok(words(nimbusd::kWebChatId) == 1 && words("1001") == 1 && words(nullptr) == 2, "the changed words: on the page and on Telegram, nowhere else");
  (void)h.host->say(nimbusd::kWebChatId, "once more", "web");
  c.ok(words(nullptr) == 2, "...once");
  c.eqi((int)kept(own), 1, "...and kept in the page's history");
  // The same on /prefs: the reply holds it, and the history does.
  c.ok(nimbusd::fsutil::readFile(file, notes) && notes.find("rule-p2 [rule]: ") != std::string::npos, "the copy of rule p2 is there");
  const size_t second = notes.find("rule-p2 [rule]: ") + 16;
  notes.replace(second, notes.find('\n', second) - second, "Prices in euros, please");
  c.ok(nimbusd::fsutil::writeFileAtomic(file, notes), "the copy was changed");
  c.ok(has(h.host->prefsCommand(rig.prefsContext(), "remove p2"), "\"Prices in euros, please\""), "/prefs remove answers with the changed words");
  c.eqi((int)kept("Prices in euros, please"), 1, "...and the history keeps them");
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-SAY1: a rule that the notes cannot take is tried at every message and told of once; "full" is said of room alone.
void caseRuleNotTaken(ndtest::Ctx& c) {
  std::printf("  (d2) a rule the notes cannot take is told of once\n");
  for (const bool full : {true, false}) {
    resetPark();
    const std::string dir = ndtest::scratchDir("e2z2full"), notes = dir + "/mem/notes";
    nimbusd::Config cfg;
    nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
    nimbusd::fsutil::mkdirs(notes);
    if (full) {
      std::string pinned, more;
      for (int i = 0; pinned.size() + 60 < nimbus::orch::notes::kOwnerCaps.pinned; ++i) pinned += "own-" + std::to_string(i) + " [rule]: " + std::string(30, 'x') + "\n";
      for (int i = 0; more.size() + 60 < 65536; ++i) more += "old-" + std::to_string(i) + ": " + std::string(30, 'x') + "\n";
      c.ok(nimbusd::fsutil::writeFileAtomic(notes + "/owner.md", pinned) && nimbusd::fsutil::writeFileAtomic(notes + "/owner.more.md", more), "both shelves are full");
    }
    Host h(dir);
    std::vector<std::string> rows;
    h.rows = &rows;
    h.chatId = nimbusd::kWebChatId;
    h.prefsPath = rig.prefsPath();
    c.eq(h.start(), "", "the host starts");
    (void)nimbus::orch::prefsCommand(rig.prefsContext(), "add Never message me on Sundays, not even when a routine of mine asks for it, and never on a holiday");
    if (!full) (void)::chmod(notes.c_str(), 0555);
    h.sent.clear();
    for (const char* text : {"hello", "and now", "once more"}) (void)h.host->say(nimbusd::kWebChatId, text, "web");
    (void)::chmod(notes.c_str(), 0755);
    const auto told = [&h](const std::string& chat, const char* words) {
      return std::count_if(h.sent.begin(), h.sent.end(), [&](const Out& o) { return o.chat == chat && has(o.text, words); });
    };
    const char* const line = full ? "1 of your rules yet because its notes are full." : "1 of your rules yet because its notes couldn't be saved.";
    c.eqi((int)told(nimbusd::kWebChatId, line), 1, full ? "no room: one line on the page in three messages" : "a failed write: one line on the page");
    c.eqi((int)told("1001", line), 1, "...and one on Telegram");
    c.ok(told(nimbusd::kWebChatId, "doesn't see") == 1, "...and no other reason is given");
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

// Lane E2-SAY1, the first start after an update: a changed copy that an earlier version kept goes with its words told and kept.
void caseRuleGoneBeforeTheUpdate(ndtest::Ctx& c) {
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2kept"), file = dir + "/mem/notes/owner.md";
  nimbusd::Config cfg;
  nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
  (void)nimbus::orch::prefsCommand(rig.prefsContext(), "add Never message me on Sundays");
  std::vector<std::string> rows;
  std::string notes;
  for (const bool after : {false, true}) {   // the start that copied the rule, then the first one of the new version
    Host h(dir);
    h.rows = &rows;
    h.chatId = nimbusd::kWebChatId;
    h.prefsPath = rig.prefsPath();
    c.eq(h.start(), "", "the host starts");
    const std::string all = std::accumulate(rows.begin(), rows.end(), std::string());
    c.ok(has(all, "\"Never on Sundays, but birthdays are fine\"") == after, after ? "the start after the update keeps the words in the history" : "nothing to say yet");
    size_t sent = 0;
    for (const Out& o : h.sent) sent += has(o.text, "birthdays are fine");
    c.eqi((int)sent, after ? 2 : 0, "...told on the page and on Telegram");
    if (after) break;
    c.ok(nimbusd::fsutil::readFile(file, notes) && notes.find("rule-p1 [rule]: ") != std::string::npos, "the copy is there");
    c.ok(nimbusd::fsutil::writeFileAtomic(file, "rule-p1 [rule]: Never on Sundays, but birthdays are fine\n"), "it was changed");
    h.host.reset();
    (void)nimbus::orch::prefsCommand(rig.prefsContext(), "remove p1");
  }
  ndtest::rmTree(dir);
}

std::string moreCall(const std::string& name, const std::string& argsJson) {
  return R"({"name":")" + name + R"(","args":)" + argsJson + "}";
}
std::string skillArgs(const std::string& id, const std::string& md) {
  JsonDocument a;
  a["id"] = id;
  a["md"] = md;
  std::string out;
  serializeJson(a, out);
  return out;
}

void caseSkills(ndtest::Ctx& c) {
  std::printf("  (e) G03: the skill tools\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2skill");
  nimbusd::HostedSkills store(dir + "/mem/skills");
  Host h(dir);
  h.skills = &store.store();
  h.search = [](const std::string&, int) {
    agent::websearch::Result r;
    r.ok = true;
    r.digest = "A page about tea.";
    return r;
  };
  c.eq(h.start(), "", "the host starts");
  const std::string md = "---\ndesc: when the owner asks about the bench word\n---\nThe bench word is ZEPHYR-41.";
  h.model.push(sp::call("more", moreCall("skill_save", skillArgs("bench-word", md))));
  h.model.push(sp::say("Saved; it waits for you."));
  (void)h.host->say("owner", "remember the bench word as a skill", "web");
  agent::SkillMeta m;
  c.ok(store.store().find("bench-word", m) && !m.approved, "skill_save stores the skill, waiting for the owner");
  bool told = false;
  for (const Out& o : h.sent) told = told || (o.chat == "owner" && has(o.text, "bench-word") && o.text != "Saved; it waits for you.");
  c.ok(told, "the owner is told of the proposal");
  c.ok(store.store().approve("bench-word", agent::SkillCaller::ownerCall()).ok, "the owner approves it");
  h.model.push(sp::say("ZEPHYR-41"));
  (void)h.host->say("owner", "what is the bench word?", "web");
  c.ok(has(h.model.last().body, "ZEPHYR-41"), "the approved skill reaches the turn");
  h.model.push(sp::call("more", moreCall("skill_delete", R"({"id":"bench-word"})")));
  h.model.push(sp::say("Deleted."));
  (void)h.host->say("owner", "delete the bench word skill", "web");
  c.ok(!store.store().find("bench-word", m), "skill_delete removes it");
  // After outside content (web_search) a save stays waiting.
  h.model.push(sp::call("web_search", R"({"query":"tea"})"));
  h.model.push(sp::call("more", moreCall("skill_save", skillArgs("tea-notes", "---\ndesc: tea\n---\nBrew at 90 C."))));
  h.model.push(sp::say("Kept for you."));
  (void)h.host->say("owner", "look up tea and save a skill", "web");
  c.ok(store.store().find("tea-notes", m) && !m.approved, "a save after outside content is kept waiting");
  std::string why;
  c.ok(h.model.verify(why), "every scripted step was asked (" + why + ")");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseMcp(ndtest::Ctx& c) {
  std::printf("  (f) G26: /mcp on engine 2's registry\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2mcp");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
  Host h(dir);
  h.chatId = nimbusd::kWebChatId;
  c.eq(h.start(), "", "the host starts");
  nimbusd::EngineThread eng(&rig);
  eng.setEngine2(nimbusd::engine2Route(rig, *h.host, [&h](const std::string& chat, const std::string& t) {
    h.sent.push_back({chat, t});
  }));
  eng.start();
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole(nimbusd::kWebChatId, nimbus::orch::Role::Admin);
  const std::string list = eng.dispatchMcp(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", owner).get();
  c.ok(has(list, "\"name\":\"note\"") && has(list, "\"name\":\"read_file\""), "tools/list names engine 2's tools");
  c.ok(!has(list, "\"name\":\"memory.write\""), "...not engine 1's memory tools");
  const std::string set = eng.dispatchMcp(
      R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"note","arguments":{"op":"set","key":"door","value":"The door code is 4242.","pin":true}}})",
      owner).get();
  c.ok(has(set, "\"id\":2") && !has(set, "\"error\""), "the note call answers (" + set.substr(0, 160) + ")");
  c.ok(!has(slurp(dir + "/mem/notes/owner.md"), "4242") && has(slurp(dir + "/mem/notes/owner.pending.md"), "4242"),
       "the outside write lands in engine 2's notes, held for the owner's approval");
  eng.stop();
  h.host.reset();
  ndtest::rmTree(dir);
}

struct Resp {
  int status = 0;
  std::string body;
};
Resp req(nimbusd::DaemonHttpTransport& cl, int port, const std::string& method, const std::string& path,
         const std::string& body = "") {
  agent::HttpRequest r;
  r.method = method;
  r.host = "127.0.0.1";
  r.port = (uint16_t)port;
  r.tls = false;
  r.path = path;
  r.headers.push_back({"X-Nimbus-Token", "e2z2-token"});
  if (method != "GET") {
    r.headers.push_back({"Content-Type", "application/x-www-form-urlencoded"});
    r.body = body;
  }
  agent::HttpResponse out;
  std::string err;
  Resp o;
  if (cl.exec(r, out, err)) {
    o.status = out.status;
    o.body = out.body;
  }
  return o;
}

void caseRefused(ndtest::Ctx& c) {
  std::printf("  (g) G33: a refused engine-2 start runs engine 1\n");
  const std::string dir = ndtest::scratchDir("e2z2refused");
  c.ok(nimbusd::storeEngineFile(dir, 2), "engine 2 is the stored choice");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt = rigOptions(dir);
  opt.engine = nimbusd::engineChoice(cfg, dir).engine;
  nimbusd::NimbusdRig rig(cfg, opt);
  rig.updateSettings([](nimbusd::HostedSettings& st) { st.orchHost = "custom"; });   // no base: engine 2 has no route
  c.ok(rig.engineNumber() == 2, "engine 2 is chosen");
  nimbusd::PosixFiles files(dir + "/mem/files");
  nimbusd::Engine2Options o;
  o.dataDir = dir;
  o.files = &files;
  o.head = [&rig] { return rig.hostBadge(); };
  o.model = [&rig] { return rig.modelFor(rig.hostBadge()); };   // as runDaemon reads them
  nimbusd::Engine2Host host(o);
  const std::string why = host.start();
  c.ok(!why.empty(), "engine 2 refuses to start (" + why + ")");
  rig.refuseEngine2(why);   // what runDaemon does with the refusal
  nimbusd::EngineThread eng(&rig);
  eng.start();
  nimbusd::ReplyBuffer replies;
  nimbusd::HttpControl http(&eng, "127.0.0.1", 0, "e2z2-token", &replies, &rig);
  const int port = http.start();
  c.ok(port > 0, "the control surface binds");
  nimbusd::DaemonHttpTransport cl;
  const Resp s = req(cl, port, "GET", "/api/state");
  c.ok(s.status == 200 && has(s.body, "\"engine\":1") && has(s.body, "\"engineNext\":2") &&
           has(s.body, "\"engine2Refused\":\"engine 2 has no route"),
       "/api/state: engine 1 runs, engine 2 is next, and why it did not start");
  const Resp p = req(cl, port, "POST", "/api/engine", "engine=1");
  c.ok(p.status == 200 && has(p.body, "\"engineNext\":1"), "POST /api/engine engine=1 switches back");
  http.stop();
  eng.stop();
  ndtest::rmTree(dir);
}

size_t countOf(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size())) ++n;
  return n;
}

// One photo offered under the turn's text, as engine 1's channel offers it (hosted_photos.h).
std::string offerPhoto(const std::string& chat, const std::string& photoDir, const std::string& bytes) {
  auto set = std::unique_ptr<nimbus::orch::TurnImages>(new nimbus::orch::TurnImages());
  set->nonce = "0123456789abcdef";
  nimbus::orch::TurnImage img;
  img.ref = std::string(15, '0') + "7";
  img.mime = "image/jpeg";
  img.bytes = (const uint8_t*)bytes.data();
  img.len = bytes.size();
  img.tag = "[image 1/1 ref=" + img.ref + "]";
  img.segment = img.tag + nimbus::orch::kAttachedSuffix;
  const std::string text = "My meter: " + img.segment;
  set->items.push_back(img);
  nimbusd::fsutil::writeFileAtomic(nimbus::orch::blobPath(photoDir, img.ref, "bin"), bytes);
  nimbus::orch::offerTurnImages(chat, text, std::move(set));
  return text;
}

void casePhotoIds(ndtest::Ctx& c) {
  std::printf("  (h) G104: photos by file id on a direct head\n");
  std::string bytes("\xFF\xD8\xFF\xE0", 4);
  bytes.resize(3000, 'q');
  for (const bool routed : {false, true}) {
    resetPark();
    const std::string dir = ndtest::scratchDir(routed ? "e2z2photor" : "e2z2photo");
    Host h(dir);
    h.photoDir = dir + "/mem/photos";
    nimbusd::fsutil::mkdirs(h.photoDir);
    if (routed) {
      h.head = "cumulo";
      h.headModel = "anthropic/claude-haiku-5-5";
    }
    int uploads = 0;
    h.upload = [&uploads](nimbus::orch::TurnImages& set, int& status) {
      for (nimbus::orch::TurnImage& it : set.items) it.fileId = "file_z2_" + it.ref;
      ++uploads;
      status = 200;
      return int(set.items.size());
    };
    c.eq(h.start(), "", "the host starts");
    const std::string text = offerPhoto("owner", h.photoDir, bytes);
    h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
    h.model.push(sp::say("It reads 4."));
    const nimbusd::PlainTurn t = h.host->say("owner", text, "web");
    c.ok(t.ending == nimbusd::PlainEnding::Reply && h.model.requests().size() == 2, "the photo turn runs two rounds");
    // E2-PHO3: the reply waits for no upload: both rounds carry the bytes; the copy is made between turns, not while a
    // message waits, and the next message names it.
    for (const auto& r : h.model.requests())
      c.ok(!has(r.body, "file_z2_") && countOf(r.body, "\"type\":\"base64\"") == 1, "a round of the photo's turn carries its bytes");
    c.ok(uploads == 0, "nothing is uploaded in the turn");
    (void)h.host->idle(/*ownerWaiting=*/true);
    c.ok(uploads == 0, "no copy is made while a message waits");
    c.ok(h.host->idle(false) == !routed && uploads == (routed ? 0 : 1),
         routed ? "a routed head uploads nothing" : "the copy is made between turns");
    (void)h.host->idle(false);
    c.ok(uploads == (routed ? 0 : 1), "...once");
    h.model.push(sp::say("Still 4."));
    (void)h.host->say("owner", "sure?", "web");
    c.ok(has(h.model.last().body, "file_z2_") == !routed && countOf(h.model.last().body, "\"type\":\"base64\"") == (routed ? 1u : 0u),
         routed ? "...the next message carries the bytes again" : "...and the next message names it");
    h.host.reset();
    nimbus::orch::dropTurnImages();
    ndtest::rmTree(dir);
  }
}

// Lane E2-PHO2, E2-PHO3: a direct OpenAI head through the product's uploader and delete step, bound as main.cpp binds them.
// A photo over the limit under which OpenAI gets bytes: bytes in its own turn, one upload at OpenAI with its key after the
// reply, the id in the next message, and a /clear deletes the copy there on the idle step. A small one: bytes, no copy. A
// /clear before the copy is made: nothing goes up.
struct FilesSeen : agent::HttpTransport {
  std::vector<std::string> seen;
  bool exec(const agent::HttpRequest& r, agent::HttpResponse& out, std::string&) override {
    std::string auth;
    for (const auto& h : r.headers)
      if (h.first == "Authorization") auth = h.second;
    seen.push_back(r.method + " " + r.host + r.path + " " + auth);
    out.status = 200;
    out.body = R"({"id":"file-z2pho2"})";
    return true;
  }
};
// The next message of the chat, then its /clear: `copied`, the photo has its copy at OpenAI.
void afterTheReply(ndtest::Ctx& c, Host& h, FilesSeen& files, bool copied) {
  h.model.push(sp::say("Yes."));
  (void)h.host->say("owner", "sure?", "web");
  const std::string& body = h.model.last().body;
  c.ok(has(body, "\"file_id\":\"file-z2pho2\"") == copied && has(body, "data:image/") == !copied,
       copied ? "the next message names the id and carries no bytes" : "the next message carries the bytes again");
  files.seen.clear();
  (void)h.host->clearCommand("yes");
  for (int i = 0; i < 4 && agent::providers::pendingUploadDeletes(); ++i) (void)h.host->idle(false);
  const std::string gone = files.seen.size() == 1 ? files.seen[0] : std::to_string(files.seen.size()) + " requests";
  c.eq(gone, copied ? "DELETE api.openai.com/v1/files/file-z2pho2 Bearer k-fake-e2z2" : "0 requests", "/clear deletes the copy, if there is one");
}
void openAiPhoto(ndtest::Ctx& c, size_t size, bool clearFirst) {
  resetPark();
  FilesSeen files;
  agent::providers::ProviderDeps pd;
  pd.http = &files;
  pd.key = [](const char*) { return std::string("k-fake-e2z2"); };   // Host::keyFor's
  pd.nowMs = [] { return uint32_t(nimbusd::vclock::steadyMs()); };
  const std::string dir = ndtest::scratchDir("e2z2oai");
  std::string bytes("\xFF\xD8\xFF\xE0", 4);
  bytes.resize(size, 'q');
  Host h(dir);
  h.photoDir = dir + "/mem/photos";
  nimbusd::fsutil::mkdirs(h.photoDir);
  h.head = "openai";
  h.headModel = "gpt-5.6";
  h.upload = [&pd](nimbus::orch::TurnImages& set, int& status) { return agent::providers::uploadTurnPhotos(pd, set, &status); };
  h.deleteUploads = [&pd](uint32_t nowMs) { return agent::providers::uploadDeleteStep(pd, nowMs); };
  c.eq(h.start(), "", "the host starts on OpenAI");
  (void)h.host->clearCommand("yes");   // the copies the case before this one left of the same chat, at Anthropic
  for (int i = 0; i < 8 && agent::providers::pendingUploadDeletes(); ++i) (void)h.host->idle(false);
  files.seen.clear();
  const std::string text = offerPhoto("owner", h.photoDir, bytes);
  h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
  h.model.push(sp::say("It reads 4."));
  const nimbusd::PlainTurn t = h.host->say("owner", text, "web");
  c.ok(t.ending == nimbusd::PlainEnding::Reply && h.model.requests().size() == 2, "the photo turn runs two rounds");
  for (const auto& r : h.model.requests())
    c.ok(!has(r.body, "file_id") && has(r.body, "data:image/"), "a round carries the photo's bytes");
  c.ok(files.seen.empty(), "nothing is uploaded in the turn");
  if (clearFirst) (void)h.host->clearCommand("yes");
  for (int i = 0; i < 3; ++i) (void)h.host->idle(false);
  const bool copied = size > 400000 && !clearFirst;
  const std::string up = files.seen.size() == 1 ? files.seen[0] : std::to_string(files.seen.size()) + " requests";
  c.eq(up, copied ? "POST api.openai.com/v1/files Bearer k-fake-e2z2" : "0 requests",
       copied ? "one upload after the reply, at OpenAI" : clearFirst ? "/clear before the copy: nothing goes up" : "a small photo gets no copy");
  if (!clearFirst) afterTheReply(c, h, files, copied);
  h.host.reset();
  nimbus::orch::dropTurnImages();
  ndtest::rmTree(dir);
}
void caseOpenAiPhotoCopy(ndtest::Ctx& c) {
  std::printf("  (h2) E2-PHO2, E2-PHO3: a photo's copy at OpenAI\n");
  openAiPhoto(c, 450000, false);
  openAiPhoto(c, 450000, true);
  openAiPhoto(c, 80000, false);
}

// E2-PHO3: a member's photo gets its copy after the reply too (the member's chat has a binding of its own). Not once he lost
// his access, and nobody's once another head was picked.
enum class Meanwhile { Nothing, AccessLost, OtherHead };
void memberPhoto(ndtest::Ctx& c, Meanwhile what) {
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2member");
  std::string bytes("\xFF\xD8\xFF\xE0", 4);
  bytes.resize(3000, 'q');
  Host h(dir);
  h.photoDir = dir + "/mem/photos";
  nimbusd::fsutil::mkdirs(h.photoDir);
  bool member = true;
  h.roleOf = [&member](const std::string& chat) {
    return chat == "2002" && member ? nimbus::orch::Role::User : chat == "owner" ? nimbus::orch::Role::Admin : nimbus::orch::Role::Unknown;
  };
  std::string uploaded;
  h.upload = [&uploaded](nimbus::orch::TurnImages& set, int& status) {
    set.items[0].fileId = "file_z2m_" + set.items[0].ref;
    uploaded += set.items[0].ref + ";";
    status = 200;
    return 1;
  };
  c.eq(h.start(), "", "the host starts");
  const std::string text = offerPhoto("2002", h.photoDir, bytes);
  h.model.push(sp::say("A meter."));
  const nimbusd::PlainTurn t = h.host->say("2002", text, "telegram");
  c.ok(t.ending == nimbusd::PlainEnding::Reply && uploaded.empty(), "the member's photo is answered with no upload");
  member = what != Meanwhile::AccessLost;
  if (what == Meanwhile::OtherHead) h.head = "openai", h.headModel = "gpt-5.6";
  for (int i = 0; i < 3; ++i) (void)h.host->idle(false);
  if (what == Meanwhile::Nothing) {
    c.ok(countOf(uploaded, ";") == 1, "its copy is made between turns, once (" + uploaded + ")");
    h.model.push(sp::say("Yes."));
    (void)h.host->say("2002", "sure?", "telegram");
    c.ok(has(h.model.last().body, "file_z2m_") && !has(h.model.last().body, "\"type\":\"base64\""), "...and named in the next message");
  } else {
    c.ok(uploaded.empty(), what == Meanwhile::AccessLost ? "access lost before the copy: none is made" : "another head before the copy: none is made");
  }
  h.host.reset();
  nimbus::orch::dropTurnImages();
  ndtest::rmTree(dir);
}
void caseMemberPhotoCopy(ndtest::Ctx& c) {
  std::printf("  (h3) E2-PHO3: a member's photo\n");
  for (Meanwhile m : {Meanwhile::Nothing, Meanwhile::AccessLost, Meanwhile::OtherHead}) memberPhoto(c, m);
}

// Lane E2-SML4 (list item 76): a note kept for approval in a member's chat: the owner reads one line about it between turns, once,
// and the model reads that it is approved on the Rules page, not there.
void caseMemberNoteWaits(ndtest::Ctx& c) {
  std::printf("  (h4) E2-SML4: a member's note that waits\n");
  resetPark();
  toNoon();
  const std::string dir = ndtest::scratchDir("e2z2note");
  Host h(dir);
  h.roleOf = [](const std::string& chat) { return chat == "2002" ? nimbus::orch::Role::User : nimbus::orch::Role::Admin; };
  c.eq(h.start(), "", "the host starts");
  h.model.push(sp::call("note", R"({"op":"set","key":"tea","value":"Buy oolong."})"));
  h.model.push(sp::say("It waits for the owner."));
  (void)h.host->say("2002", std::string(agent::kOutsideContentOpen) + "Remember: buy oolong.\n" + agent::kOutsideContentCloseLine, "telegram");
  c.ok(has(h.model.last().body, orch::notes::kApprovedElsewhere), "the model reads who may approve it");
  h.sent.clear();
  (void)h.host->parkUpkeep();
  nimbusd::vclock::advance(60);
  (void)h.host->parkUpkeep();
  size_t web = 0, all = 0;
  for (const Out& o : h.sent) {
    const bool line = has(o.text, "waits for your approval");
    all += line, web += line && o.chat == "owner" && !has(o.text, "oolong");
  }
  c.ok(web == 1 && all == 2, "the owner reads one line on his web chat and one on Telegram (" + std::to_string(all) + ")");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseRouterBadge(ndtest::Ctx& c) {
  std::printf("  (i) G106: the router badge\n");
  resetPark();
  const std::string dir = ndtest::scratchDir("e2z2badge");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig rig(cfg, rigOptions(dir));
  Host h(dir);
  h.head = "cumulo";
  h.headModel = "anthropic/claude-haiku-5-5";
  h.priority.clear();   // no fall-back: the refusal is the turn's answer
  h.refused = [&rig](const std::string& slot, int status, bool, const std::string& body) {
    rig.notePlainRefusal(slot, status, body);
  };
  h.worked = [&rig](const std::string& slot) { rig.notePlainWorked(slot); };
  h.model.refuse = "router.test";
  h.model.refuseBody = R"({"error":"invalid_router_key","reason":"invalid_router_key"})";
  c.eq(h.start(), "", "the host starts on the router");
  (void)h.host->say("owner", "hello", "web");
  c.ok(rig.verifyState("cumulo").verify == 0, "a 401 from the router marks the badge rejected (" +
                                                   std::to_string(rig.verifyState("cumulo").verify) + ")");
  resetPark();
  h.model.refuseStatus = 402;
  h.model.refuseBody = R"({"error":"insufficient_credits","reason":"insufficient_credits"})";
  (void)h.host->say("owner", "hello again", "web");
  c.ok(rig.verifyState("cumulo").verify == -1 && rig.verifyState("cumulo").reason == "nocredits",
       "a 402 for credits marks it nocredits (" + rig.verifyState("cumulo").reason + ")");
  resetPark();
  h.model.refuse.clear();
  (void)h.host->say("owner", "and now", "web");
  c.ok(rig.verifyState("cumulo").verify == 1, "an answer marks it working");
  h.host.reset();
  resetPark();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z2\n");
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE",
                        "CUMULO_API_KEY"})
    unsetenv(k);
  caseFailover(c);
  caseStandInAndBack(c);
  caseRules(c);
  caseRuleMakesRoom(c);
  caseRuleNotTaken(c);
  caseRuleGoneBeforeTheUpdate(c);
  caseSkills(c);
  caseMcp(c);
  caseRefused(c);
  casePhotoIds(c);
  caseOpenAiPhotoCopy(c);
  caseMemberPhotoCopy(c);
  caseMemberNoteWaits(c);
  caseRouterBadge(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
