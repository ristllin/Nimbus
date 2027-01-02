// test_move_in - lane E2-MOV1, offline (scripted provider, no model call, no network): the first start of an instance on
// data an older hosted release wrote. kDay1 and kDay2 are the bytes nimbusd b6f9802 itself wrote for a made-up
// conversation (tools/vn_move runs it): no row has a number, and engine 2 took none of them. kDay2Mixed and kDay3Mixed
// are what v4.5.13 wrote on after it: numbers that start at 2 beside rows without one.
//   (a) b6f9802's conversation is in the first request, whole and in its order; one start more changes nothing;
//   (b) the mixed conversation too, in the order the old release shows;
//   (c) killed between any two files, or in the middle of the safety copy: the next start ends in the same bytes;
//   (d) rows something refers to by number are not renumbered: nothing changes, and the start says why;
//   (e) no room for the safety copy: nothing changes, and the start says why;
//   (f) rows b6f9802 wrote on a way back come in at the next start, numbered on past the newest;
//   (g) a line a kill cut short stays as it is; a stream whose rows all have numbers is not touched;
//   (h) the earlier engine's scratchpad and open questions go once into project export-pre-v2;
//   (i) a service an AI provider ran, whose tools this instance cannot read: its owner is told once what to look at (E2-CURC).
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "move_in.h"
#include "old_chats.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

const char kDay1[] = R"JSON({"id":"","sid":"owner","ts":499335,"role":"user","kind":"message","text":"My sister lives in Porto.","tags":"from:Owner"}
{"id":"","sid":"owner","ts":499335,"role":"assistant","kind":"message","text":"Understood."}
{"id":"","sid":"owner","ts":499335,"role":"user","kind":"message","text":"The blue folder holds the lease.","tags":"from:Owner"}
{"id":"","sid":"owner","ts":499335,"role":"assistant","kind":"message","text":"Understood."}
)JSON";
const char kDay2[] = R"JSON({"id":"","sid":"owner","ts":499359,"role":"user","kind":"message","text":"My car is \"green\".","tags":"from:Owner"}
{"id":"","sid":"owner","ts":499359,"role":"assistant","kind":"message","text":"Understood."}
{"id":"","sid":"555","ts":499359,"role":"user","kind":"message","text":"The spare key is under the pot.","tags":"from:Owner"}
{"id":"","sid":"555","ts":499359,"role":"assistant","kind":"message","text":"Understood."}
)JSON";
const char kDay2Mixed[] = R"JSON({"id":"m00000002","sid":"owner","ts":499359,"role":"user","kind":"message","text":"The meter reads 4711.","tags":"from:Owner"}
{"id":"m00000003","sid":"owner","ts":499359,"role":"assistant","kind":"message","text":"Understood."}
)JSON";
const char kDay3Mixed[] = R"JSON({"id":"m00000005","sid":"owner","ts":499383,"role":"user","kind":"message","text":"Lunch is at noon.","tags":"from:Owner"}
{"id":"m00000006","sid":"owner","ts":499383,"role":"assistant","kind":"message","text":"Understood."}
{"id":"m00000007","sid":"555","ts":499383,"role":"user","kind":"message","text":"The bins go out on Friday.","tags":"from:Owner"}
{"id":"m00000008","sid":"555","ts":499383,"role":"assistant","kind":"message","text":"Understood."}
)JSON";
const char kTg[] = "555";

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
std::string slurp(const std::string& path) {
  std::string s;
  (void)nimbusd::fsutil::readFile(path, s);
  return s;
}
bool there(const std::string& path) { return ::access(path.c_str(), F_OK) == 0; }

// One data folder; `day` is a day's stream by its date.
struct Data {
  std::string dir;
  explicit Data(const std::string& tag) : dir(ndtest::scratchDir("movein-" + tag)) { ndtest::rmTree(dir); }
  ~Data() { ndtest::rmTree(dir); }
  std::string path(const std::string& day) const { return dir + "/mem/episodic/" + day + ".jsonl"; }
  void put(const std::string& day, const std::string& bytes) const { nimbusd::fsutil::writeFileAtomic(path(day), bytes); }
  std::string get(const std::string& day) const { return slurp(path(day)); }
  std::string aside(const std::string& day) const { return slurp(dir + "/before-v6/episodic/" + day + ".jsonl"); }
  std::string days() const {   // the whole history
    std::string all;
    for (const std::string& n : nimbusd::PosixEpiFs().list(dir + "/mem/episodic")) all += slurp(dir + "/mem/episodic/" + n);
    return all;
  }
};
const char kD1[] = "2026-12-18", kD2[] = "2026-12-19", kD3[] = "2026-12-20";

void oldest(const Data& d) {
  d.put(kD1, kDay1);
  d.put(kD2, kDay2);
}
void mixed(const Data& d) {
  d.put(kD1, kDay1);
  d.put(kD2, std::string(kDay2) + kDay2Mixed);
  d.put(kD3, kDay3Mixed);
}

// The instance on engine 2 as main.cpp starts it, for the parts the import reads.
struct Instance {
  nimbusd::Config cfg;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::Engine2Route route;

  // `atStart`: what the model answers when the start resumes a turn.
  explicit Instance(const std::string& dir, const std::string& atStart = std::string()) {
    if (!atStart.empty()) model.push(sp::say(atStart));
    setenv("NIMBUSD_TG_CHAT_ID", kTg, 1);   // the owner's Telegram chat, as b6f9802's config names it
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    rig.reset(new nimbusd::NimbusdRig(cfg, opt));
    nimbusd::keepAssistantModel(*rig, dir);
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &rig->files();
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = o.model;
    o.key = [] { return std::string("sk-fake-e2mov1"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.transport = &model;
    o.chatId = nimbusd::kWebChatId;
    nimbusd::NimbusdRig* r = rig.get();
    nimbusd::bindOldOwnerChats(*r, o);
    o.roleOf = [r](const std::string& chat) { return r->telegramAccess().roleOf(chat); };
    o.captureRow = [r](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      return r->captureEngine2Row(chat, role, text, tags);
    };
    o.deliver = [](const std::string&, const std::string&) {};
    host.reset(new nimbusd::Engine2Host(o));
    refused = host->start();
    route = nimbusd::engine2Route(*rig, *host, [](const std::string&, const std::string&) {});
  }
  long imported() { return host->binding() ? (long)host->binding()->migration().imported : -1; }
  std::string request(const std::string& text) {
    model.push(sp::say("Fine."));
    route.say(nimbusd::kWebChatId, text, {});
    return model.last().body;
  }
  std::string refused;
};

// Every text stands in `body`, each after the one before it.
void inOrder(ndtest::Ctx& c, const std::string& body, const std::vector<std::string>& texts, const char* what) {
  size_t at = 0;
  bool ok = true;
  for (const std::string& t : texts) {
    const size_t p = body.find(t, at);
    if (p == std::string::npos) {
      std::printf("         not there, or out of order: %s\n", t.c_str());
      ok = false;
      break;
    }
    at = p + t.size();
  }
  c.ok(ok, what);
}

void caseOldest(ndtest::Ctx& c) {
  std::printf("  (a) a conversation b6f9802 wrote\n");
  Data d("oldest");
  oldest(d);
  {
    Instance in(d.dir);
    c.eq(in.refused, "", "engine 2 starts");
    c.eqi(in.imported(), 8, "all 8 rows of the 4 turns are imported");
    inOrder(c, in.request("what do you know?"),
            {"My sister lives in Porto.", "The blue folder holds the lease.", "My car is", "The spare key is under the pot.",
             "what do you know?"},
            "the first request holds every turn in its order, the Telegram one too");
  }
  c.eq(d.aside(kD1) + d.aside(kD2), std::string(kDay1) + kDay2, "the old bytes are kept aside, unchanged");
  const std::string after1 = d.get(kD1), after2 = d.get(kD2);
  c.eqi((long)after1.find(R"({"id":"m00000001","sid":"owner")"), 0, "the first row is number 1");
  nimbusd::moveInBeforeHydrate(d.dir);
  c.ok(d.get(kD1) == after1 && d.get(kD2) == after2, "one start more changes nothing");
}

void caseMixed(ndtest::Ctx& c) {
  std::printf("  (b) b6f9802, then v4.5.13\n");
  Data d("mixed");
  mixed(d);
  Instance in(d.dir);
  c.eq(in.refused, "", "engine 2 starts");
  c.eqi(in.imported(), 14, "all 14 rows of the 7 turns are imported");
  inOrder(c, in.request("what do you know?"),
          {"My sister lives in Porto.", "The blue folder holds the lease.", "My car is", "The spare key is under the pot.",
           "The meter reads 4711.", "Lunch is at noon.", "The bins go out on Friday.", "what do you know?"},
          "the first request holds every turn in its order");
}

void caseKilled(ndtest::Ctx& c) {
  std::printf("  (c) killed between two files\n");
  Data whole("whole");
  mixed(whole);
  nimbusd::moveInBeforeHydrate(whole.dir);
  const std::vector<std::string> days = {kD1, kD2, kD3};   // written newest first
  for (size_t done = 0; done <= days.size(); ++done) {
    Data d("killed");
    mixed(d);
    for (size_t i = 0; i < done; ++i) d.put(days[days.size() - 1 - i], whole.get(days[days.size() - 1 - i]));
    nimbusd::fsutil::writeFileAtomic(d.dir + "/before-v6.part/episodic/" + kD1 + ".jsonl", "half a co");
    nimbusd::moveInBeforeHydrate(d.dir);
    bool same = true;
    for (const std::string& day : days) same = same && d.get(day) == whole.get(day);
    c.ok(same && has(whole.get(kD3), "\"m0000000e\""), "after " + std::to_string(done) + " written files: the same bytes");
    c.ok(done > 0 || d.aside(kD1) == kDay1, "...and a whole safety copy");
  }
}

void unchanged(ndtest::Ctx& c, const Data& d, const char* needle) {
  c.ok(d.get(kD1) == kDay1 && d.get(kD2) == std::string(kDay2) + kDay2Mixed && d.get(kD3) == kDay3Mixed, "no row changes");
  c.ok(!there(d.dir + "/before-v6"), "no copy is left behind");
  c.ok(has(nimbusd::moveInRefusal(), needle), "the start says why: " + nimbusd::moveInRefusal());
}

void caseReferred(ndtest::Ctx& c) {
  std::printf("  (d) something names a row by its number\n");
  struct Mark { const char* file; const char* bytes; };
  for (const Mark& m : {Mark{"/mem/chatsum.txt", "owner\x1f" "9\x1f" "2\x1f" "1797616800;m00000006\x1f" "0\x1f" "0\x1f" "0\x1f" "1. Lunch.\x1e"},
                        Mark{"/mem/rowtext.txt", "{\"id\":\"m00000007\",\"text\":\"a jar\"}\n"}, Mark{"/mem/tx/owner/seg-000001.jsonl", "{}\n"}}) {
    Data d("referred");
    mixed(d);
    nimbusd::fsutil::writeFileAtomic(d.dir + m.file, m.bytes);
    nimbusd::moveInBeforeHydrate(d.dir);
    unchanged(c, d, "referred to");
  }
  Data d("tagged");
  mixed(d);
  const std::string tagged = std::string(kDay3Mixed) +
      R"({"id":"m0000000a","sid":"owner","ts":499384,"role":"assistant","kind":"message","text":"Yes.","tags":"out:reply,turn:m00000009"})" "\n";
  d.put(kD3, tagged);
  nimbusd::moveInBeforeHydrate(d.dir);
  c.ok(d.get(kD3) == tagged && d.get(kD1) == kDay1 && !nimbusd::moveInRefusal().empty(), "a row's turn tag counts too");
  Data plain("plainref");   // no row's number would change: a summary is no reason to stop
  oldest(plain);
  nimbusd::fsutil::writeFileAtomic(plain.dir + "/mem/chatsum.txt", "owner\t1;\n");
  nimbusd::moveInBeforeHydrate(plain.dir);
  c.ok(nimbusd::moveInRefusal().empty() && has(plain.get(kD1), "m00000001"), "rows with no number at all always move");
}

void caseNoRoom(ndtest::Ctx& c) {
  std::printf("  (e) no room for the safety copy\n");
  Data d("noroom");
  mixed(d);
  nimbusd::MoveIn small(d.dir, [](const std::string&) { return (uint64_t)1000; });
  c.ok(!small.run().empty(), "it is refused");
  c.ok(d.get(kD1) == kDay1 && d.get(kD3) == kDay3Mixed && !there(d.dir + "/before-v6"), "nothing is written");
  c.ok(has(small.run(), "room"), "the line names the room: " + small.run());
}

void caseWayBack(ndtest::Ctx& c) {
  std::printf("  (f) back to b6f9802, and forward again\n");
  Data d("back");
  oldest(d);
  {
    Instance in(d.dir);
    (void)in.request("The new lamp is brass.");
  }
  const std::string tail = R"({"id":"","sid":"owner","ts":499384,"role":"user","kind":"message","text":"The gate code is 9921.","tags":"from:Owner"})" "\n"
                           R"({"id":"","sid":"owner","ts":499384,"role":"assistant","kind":"message","text":"Understood."})" "\n";
  const std::string newest = "2099-01-01";   // after the rows this test's clock wrote
  d.put(newest, tail);
  Instance in(d.dir);
  c.eq(in.refused, "", "engine 2 starts again");
  c.eqi(in.imported(), 2, "the turn made in between comes in, and only that one");
  inOrder(c, in.request("and now?"),
          {"My sister lives in Porto.", "The new lamp is brass.", "The gate code is 9921.", "and now?"}, "in its order");
}

void caseLeftAlone(ndtest::Ctx& c) {
  std::printf("  (g) a line cut short, and a stream with numbers\n");
  Data d("torn");
  const std::string torn = R"({"id":"","sid":"owner","ts":499359,"role":"us)";
  d.put(kD1, std::string(kDay1) + torn);
  d.put(kD2, kDay2);
  nimbusd::moveInBeforeHydrate(d.dir);
  c.ok(has(d.get(kD1), "\n" + torn), "the cut line stays as it was");
  c.ok(has(d.get(kD2), R"({"id":"m00000005","sid")") && has(d.get(kD2), R"({"id":"m00000008","sid")"),
       "the rows after it go on with the next number");
  Data n("numbered");
  n.put(kD3, kDay3Mixed);
  nimbusd::moveInBeforeHydrate(n.dir);
  c.ok(n.get(kD3) == kDay3Mixed && !there(n.dir + "/before-v6"), "rows with numbers are not touched, and nothing is copied");
  Data none("none");
  nimbusd::moveInBeforeHydrate(none.dir);
  c.ok(nimbusd::moveInRefusal().empty() && !there(none.dir + "/before-v6"), "an instance with no conversation is left alone");
}

void caseExport(ndtest::Ctx& c) {
  std::printf("  (h) the scratchpad and the open questions\n");
  Data d("export");
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = d.dir;
  opt.embeddings = false;
  opt.embedDims = 64;
  nimbusd::NimbusdRig rig(cfg, opt);
  rig.scratchpad().setActiveTask("pack the kitchen");
  std::vector<nimbus::orch::OpenQEntry> open;
  (void)rig.openQContext().withOpenQ([&open](nimbus::orch::OpenQuestions& q) {
    (void)q.add("which van to rent", 499335, nullptr);
    open = q.entries();
  });
  nimbusd::exportEarlierNotes(d.dir, rig.files(), rig.scratchpad(), open);
  std::string sp, oq;
  c.ok(rig.files().fetch("export-pre-v2", "scratchpad.md", sp) && has(sp, "pack the kitchen"), "the scratchpad is a file");
  c.ok(rig.files().fetch("export-pre-v2", "open-questions.md", oq) && has(oq, "which van to rent"), "the open questions too");
  rig.files().remove("export-pre-v2", "scratchpad.md");
  nimbusd::exportEarlierNotes(d.dir, rig.files(), rig.scratchpad(), open);
  c.ok(!rig.files().fetch("export-pre-v2", "scratchpad.md", sp), "once: a file the owner deleted does not come back");
}

void caseUnreadService(ndtest::Ctx& c) {
  std::printf("  (i) a service whose tools cannot be read\n");
  Data d("service");
  setenv("TELEGRAM_BOT_TOKEN", "1:TEST", 1);
  setenv("ANTHROPIC_API_KEY", "sk-fake-e2mov1", 1);
  std::vector<std::string> said;   // "<chat> <words>"
  const auto tick = [&said](nimbusd::NimbusdRig& rig) {
    said.clear();
    rig.setDeliver([&said](const std::string& chat, const std::string& t) { said.push_back(chat + " " + t); });
    rig.spendTick();
    return said;
  };
  {
    Instance in(d.dir);
    in.rig->appUnread("GitHub", true);
    const std::vector<std::string> first = tick(*in.rig);
    const std::string line = nimbusd::unreadAppLine("GitHub");
    c.ok(first == std::vector<std::string>({std::string(nimbusd::kWebChatId) + " " + line, std::string(kTg) + " " + line}), "told on the page and on his Telegram, in the next pause");
    c.ok(has(line, "GitHub") && has(line, "open Connected apps"), line);
    in.rig->appUnread("GitHub", true);
    c.ok(tick(*in.rig).empty(), "once");
  }
  Instance in(d.dir);
  in.rig->appUnread("GitHub", true);
  c.ok(tick(*in.rig).empty(), "not again after a restart");
  in.rig->appUnread("Notes", true);
  in.rig->appUnread("Notes", false);
  c.ok(tick(*in.rig).empty(), "one that works after all: nothing");
  in.rig->appUnread("GitHub", false);
  c.ok(!has(slurp(d.dir + "/mem/settings.json"), "appsTold"), "when it works again nothing is left of it");
  in.rig->appUnread("GitHub", true);
  c.eqi((long)tick(*in.rig).size(), 2, "...and a later time it is said again");

  JsonDocument when;
  when["kind"] = "daily";
  when["at"] = "09:00";
  nimbus::orch::ConnectorInfo mail;
  mail.name = "Mail";
  mail.kind = "mcp";
  mail.url = "https://mail.example.com/mcp";
  mail.prov = "anthropic";
  mail.enabled = true;
  in.rig->appChanges(mail);
  const std::string id = in.rig->routines().create("bins", "Put the bins out", "", when.as<JsonObjectConst>(), true, false).id;   // the assistant's: it waits
  in.rig->routines().setRoutineGrants(true);
  in.rig->appChanges(mail);
  c.ok(tick(*in.rig).empty(), "routines that only read there: nothing to say without one that runs and may use his services");
  (void)in.rig->routines().approve(id);
  mail.prov = "openai";
  in.rig->appChanges(mail);
  c.ok(tick(*in.rig).empty(), "...nor of a service his AI provider never ran");
  mail.prov = "anthropic";
  in.rig->appChanges(mail);
  c.eqi((long)tick(*in.rig).size(), 2, "with one it is said, on the page and on his Telegram");
  c.ok(has(said.at(0), "Your routines can now only read with Mail") && has(said.at(0), "ask your assistant in the chat"), said.at(0));
  in.rig->appUnread("Mail", false);
  in.rig->appChanges(mail);
  c.ok(tick(*in.rig).empty() && has(slurp(d.dir + "/mem/settings.json"), ",Mail!,") == false && has(slurp(d.dir + "/mem/settings.json"), "mail!,"), "once, whatever else is heard of it");
  unsetenv("TELEGRAM_BOT_TOKEN");
  unsetenv("ANTHROPIC_API_KEY");
}

void caseSettingsWayBack(ndtest::Ctx& c) {
  std::printf("  (i2) an earlier release saves the settings on the way back\n");
  Data d("settings");
  const std::string path = d.dir + "/mem/settings.json";
  nimbusd::SettingsStore here;
  here.init(path, {});
  c.ok(here.update([](nimbusd::HostedSettings& s) { s.devName = "Attic", s.quietEnd = "08:00", s.codeOn = false, s.codeTold = 5, s.abil = 77, s.appsTold = ",wiki,"; }), "saved");
  const auto earlier = [&path](const char* name) {   // as v5.2.1 writes the file: its own nine fields, all of them
    (void)nimbusd::fsutil::writeFileAtomic(path, std::string(R"({"orchHost":"","provPrio":"","subPrio":"","devTz":"Europe/Paris","day_starts":"","directive":"","devName":")") + name + R"(","toolLoop":true,"trace":true})");
  };
  earlier("Cellar");
  nimbusd::SettingsStore again;
  again.init(path, {});
  const nimbusd::HostedSettings s = again.get();
  c.ok(!s.codeOn && s.codeTold == 5 && s.abil == 77 && s.appsTold == ",wiki," && s.quietEnd == "08:00", "what it does not know is still there: no code runs, and nothing is told twice");
  c.ok(s.devName == "Cellar" && s.devTz == "Europe/Paris", "what was changed there stands");
  (void)again.update([](nimbusd::HostedSettings& x) { x.codeOn = true; });
  nimbusd::SettingsStore last;
  last.init(path, {});
  c.ok(last.get().codeOn, "a choice taken back here is not brought again by the copy");
  std::remove((path + ".own").c_str());
  earlier("Cellar");
  nimbusd::SettingsStore fresh;
  fresh.init(path, {});
  c.ok(fresh.get().codeOn && fresh.get().codeTold < 0, "without a copy it is as at a first start");
}

}  // namespace

#include "move_in_review.h"
#include "move_in_again.h"

int main() {
  ndtest::Ctx c;
  std::printf("test_move_in\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseOldest(c);
  caseMixed(c);
  caseKilled(c);
  caseReferred(c);
  caseNoRoom(c);
  caseWayBack(c);
  caseLeftAlone(c);
  caseExport(c);
  caseUnreadService(c);
  caseSettingsWayBack(c);
  reviewCases(c);
  againCases(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
