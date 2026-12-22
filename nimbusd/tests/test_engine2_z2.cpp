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
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_host.h"
#include "engine2_route.h"
#include "hosted_skills.h"
#include "http_control.h"
#include "reply_buffer.h"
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
  std::function<int(nimbus::orch::TurnImages&)> upload;
  std::function<bool(uint32_t)> deleteUploads;
  std::function<void(const std::string&, int, bool, const std::string&)> refused;
  std::function<void(const std::string&)> worked;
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
  (void)h.host->reportTurn(nimbusd::kWebChatId, "Agent tea-shops finished: three shops sell oolong.");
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
    h.upload = [&uploads](nimbus::orch::TurnImages& set) {
      int n = 0;
      for (nimbus::orch::TurnImage& it : set.items) {
        it.fileId = "file_z2_" + it.ref;
        it.fileHost = "anthropic";
        ++n;
      }
      ++uploads;
      return n;
    };
    c.eq(h.start(), "", "the host starts");
    const std::string text = offerPhoto("owner", h.photoDir, bytes);
    h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
    h.model.push(sp::say("It reads 4."));
    const nimbusd::PlainTurn t = h.host->say("owner", text, "web");
    c.ok(t.ending == nimbusd::PlainEnding::Reply && h.model.requests().size() == 2, "the photo turn runs two rounds");
    const std::string& second = h.model.last().body;
    if (!routed) {
      c.ok(uploads == 1, "the photo is uploaded once (" + std::to_string(uploads) + ")");
      c.ok(has(second, "file_z2_") && countOf(second, "\"type\":\"base64\"") == 0,
           "the second round names it by file id and carries no bytes");
    } else {
      c.ok(uploads == 0, "a routed head uploads nothing");
      c.ok(!has(second, "file_z2_") && countOf(second, "\"type\":\"base64\"") == 1, "...and sends the bytes inline");
    }
    h.host.reset();
    nimbus::orch::dropTurnImages();
    ndtest::rmTree(dir);
  }
}

// Lane E2-PHO2: a direct OpenAI head through the product's uploader and delete step, bound as main.cpp binds them: one
// upload at OpenAI with its key, both rounds by id, and a /clear deletes the copy there on the idle step.
void caseOpenAiPhotoCopy(ndtest::Ctx& c) {
  std::printf("  (h2) E2-PHO2: a photo's copy at OpenAI\n");
  resetPark();
  struct Files : agent::HttpTransport {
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
  } files;
  agent::providers::ProviderDeps pd;
  pd.http = &files;
  pd.key = [](const char* slug) { return "k-" + std::string(slug); };
  pd.nowMs = [] { return uint32_t(nimbusd::vclock::steadyMs()); };
  const std::string dir = ndtest::scratchDir("e2z2oai");
  std::string bytes("\xFF\xD8\xFF\xE0", 4);
  bytes.resize(3000, 'q');
  Host h(dir);
  h.photoDir = dir + "/mem/photos";
  nimbusd::fsutil::mkdirs(h.photoDir);
  h.head = "openai";
  h.headModel = "gpt-5.6";
  h.upload = [&pd](nimbus::orch::TurnImages& set) { return agent::providers::uploadTurnPhotos(pd, set); };
  h.deleteUploads = [&pd](uint32_t nowMs) { return agent::providers::uploadDeleteStep(pd, nowMs); };
  c.eq(h.start(), "", "the host starts on OpenAI");
  const std::string text = offerPhoto("owner", h.photoDir, bytes);
  h.model.push(sp::call("calc", R"({"expression":"2+2"})"));
  h.model.push(sp::say("It reads 4."));
  const nimbusd::PlainTurn t = h.host->say("owner", text, "web");
  c.ok(t.ending == nimbusd::PlainEnding::Reply && h.model.requests().size() == 2, "the photo turn runs two rounds");
  for (const auto& r : h.model.requests())
    c.ok(has(r.body, "\"file_id\":\"file-z2pho2\"") && !has(r.body, "data:image/"), "a round names the id and carries no bytes");
  c.ok(files.seen.size() == 1 && files.seen[0] == "POST api.openai.com/v1/files Bearer k-openai", "one upload, at OpenAI");
  (void)h.host->clearCommand("yes");
  for (int i = 0; i < 4 && agent::providers::pendingUploadDeletes(); ++i) (void)h.host->idle(false);
  // The case before this one left the same chat a copy at Anthropic: that one is deleted there, this one at OpenAI.
  std::vector<std::string> gone(files.seen.begin() + 1, files.seen.end());
  std::sort(gone.begin(), gone.end());
  c.ok(gone.size() == 2 && has(gone[0], "DELETE api.anthropic.com/v1/files/") &&
           gone[1] == "DELETE api.openai.com/v1/files/file-z2pho2 Bearer k-openai",
       "/clear deletes each copy at its own home");
  h.host.reset();
  nimbus::orch::dropTurnImages();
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
  caseSkills(c);
  caseMcp(c);
  caseRefused(c);
  casePhotoIds(c);
  caseOpenAiPhotoCopy(c);
  caseRouterBadge(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
