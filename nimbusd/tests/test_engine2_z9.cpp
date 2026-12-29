// test_engine2_z9 - lane E2-Z9, offline (scripted provider, no model call, no network): the hosted wiring of
// the parity gaps whose library halves lanes E2-Z6 and E2-Z5 built, on an engine-2 Virtual Nimbus.
//   (a) G05, G04, G12: the owner's directive (and the shipped default when none is stored), his open questions
//       and openq.edit, and engine 2's own settings reach the owner's turn; the settings store and its fields;
//   (b) G35: a reply claiming a write that failed carries the failed-write receipt;
//   (c) G31: a routine fire thinks low, the owner's chat turn medium;
//   (d) G60: a member's quota from the Members page refuses a write past it on the head turn;
//   (e) G59, G58: a zone or history-profile change reaches the next turn (the binding is booted again);
//   (f) G30: a router pick the router refuses is answered on the router default the same turn, and the pick moves;
//   (g) G74: /clear writes engine 1's boundary row, tagged e2;
//   (h) G95: edit_file takes a 300 KB file, as engine 1's files.edit did;
//   (h2) lane E2-ASK1: a refused edit_file of a file others wrote brings none of its words back;
//   (h3) lane E2-ASK1: a refused read_file that quotes such a file marks the turn as a read of it does, also through more;
//   (i) addendum b: a member's held note is a Rules page row the owner approves;
//   (j) G06, addendum b: a routine with the owner's switch on opens a run of its own for its sub-agents, and with
//       it off opens none and its agent_start is refused;
//   (k) E2-Z5 G07, hosted half: a wake-up's turn in its chat runs on that chat's binding, thinks as the chat, and its
//       class's policy row refuses a write;
//   (l) addendum a: an engine-2 instance serves engine 2's docs pack;
//   (n) lane E2-CCH2: a wake-up or a reminder in the chat carries the owner's connectors at the provider as his own message
//       does, whatever his routine switch says; one whose entry is marked (set for another person's chat after outside
//       content) and a report carry none;
//   (o) lane E2-CCH2: nor does a routine whose entry is marked.
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "docs_pack_e2.h"
#include "engine2_route.h"
#include "nimbus/orch/directive.h"
#include "report_turn.h"
#include "test_util.h"

namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
std::string slurp(const std::string& path) {
  std::string s;
  nimbusd::fsutil::readFile(path, s);
  return s;
}

struct Out {
  std::string chat, text;
};
struct Row {
  std::string chat, role, text, tags;
};

struct Host {
  std::string dir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<Out> sent;
  std::vector<Row> rows;
  std::unique_ptr<nimbusd::Engine2Host> host;

  explicit Host(const std::string& d) : dir(d), files(d + "/mem/files") {}

  nimbusd::Engine2Options options() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z9"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.deliver = [this](const std::string& chat, const std::string& text) { sent.push_back({chat, text}); };
    o.captureRow = [this](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      rows.push_back({chat, role, text, tags});
      return std::string();
    };
    o.transport = &model;
    return o;
  }
  std::string start(const nimbusd::Engine2Options& o) {
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
  std::string all() const {
    std::string a;
    for (const Out& s : sent) a += s.text + "\n";
    return a;
  }
};

void caseOwnerFacts(ndtest::Ctx& c) {
  std::printf("  (a) G05, G04, G12: the directive, the open questions, the engine-2 settings\n");
  for (bool stored : {true, false}) {
    const std::string dir = ndtest::scratchDir(stored ? "e2z9facts1" : "e2z9facts0");
    Host h(dir);
    nimbusd::Engine2Options o = h.options();
    o.directive = [stored] { return stored ? std::string("Answer in French, in one line.") : std::string(); };
    o.openQuestions = [] { return std::string("- q1: the dentist appointment, asked 2 days ago"); };
    int observed = 0;
    o.observeOpenQ = [&observed](const std::string&, const std::string&) { ++observed; };
    o.openQ.withOpenQ = [](const std::function<void(nimbus::orch::OpenQuestions&)>&) { return false; };
    o.e2Settings = [] {
      tx::EngineSettings s;
      s.maxRounds = 20;
      s.hardTimeS = 300;
      return s;
    };
    c.eq(h.start(o), "", "the host starts");
    h.model.push(sp::say("D'accord."));
    (void)h.host->say("owner", "hello", "web");
    const std::string body = h.model.last().body;
    if (stored) {
      c.ok(has(body, "Answer in French, in one line."), "G05: the stored directive rides the owner's request");
    } else {
      c.ok(has(body, "Care about your owner, communicate meaningfully"),
           "G05: with none stored the shipped default rides it");
      continue;
    }
    c.ok(has(body, "the dentist appointment"), "G04: the open questions ride the owner's turn");
    c.eqi(observed, 1, "G04: the raise-once check ran after the delivered owner turn");
    c.ok(h.host->registry().has("openq.edit"), "G04: openq.edit is on engine 2's registry");
    const std::string view = h.host->budgetViewText("owner");
    c.ok(has(view, "Max rounds 20") && has(view, "hard time limit 300 s"), "G12: the stored settings reach the turn (" + view + ")");
    h.host.reset();
    ndtest::rmTree(dir);
  }
  // The settings store: an instance that never set one writes no e2 key; a set figure is kept and read back.
  const std::string dir = ndtest::scratchDir("e2z9settings");
  nimbusd::SettingsStore st;
  st.init(dir + "/settings.json", nimbusd::HostedSettings{});
  c.ok(st.update([](nimbusd::HostedSettings& s) { s.devName = "Nim"; }), "a settings write");
  std::string blob;
  (void)nimbusd::fsutil::readFile(dir + "/settings.json", blob);
  c.ok(!has(blob, "e2_"), "an instance that never set one keeps its settings file as it was");
  c.ok(st.update([](nimbusd::HostedSettings& s) { s.e2.recentTokens = 20000; }), "an e2 setting is stored");
  nimbusd::SettingsStore back;
  back.init(dir + "/settings.json", nimbusd::HostedSettings{});
  c.eqi((long)back.get().e2.recentTokens, 20000, "G12: the recent part is read back");
  c.ok(nimbusd::hosted::orchFieldVerdict(tx::kSettingMaxRounds, "20") == nimbusd::hosted::Verdict::Apply,
       "G12: the page's e2_max_rounds field applies");
  ndtest::rmTree(dir);
}

// Lane E2-CCH1: the hosted owner chat runs the device's binding, so it follows the same cache lifetime: 5 minutes
// unless the instance's settings say 60 (no settings hook, the defaults, or any other figure: no "ttl":"1h" on any
// mark); the page's e2_cache_min applies, is stored only when moved off 5, and reads back.
void caseCacheLifetime(ndtest::Ctx& c) {
  std::printf("  (m) E2-CCH1: the cache lifetime on the hosted owner chat\n");
  const char kHour[] = "\"ttl\":\"1h\"";
  for (int setting : {-1, 0, 5, 30, 60}) {   // -1: no settings hook at all
    const std::string dir = ndtest::scratchDir("e2z9cache" + std::to_string(setting + 1));
    Host h(dir);
    nimbusd::Engine2Options o = h.options();
    if (setting >= 0)
      o.e2Settings = [setting] {
        tx::EngineSettings s;
        s.cacheMin = (uint16_t)setting;
        return tx::clampSettings(s);
      };
    c.eq(h.start(o), "", "the host starts");
    h.model.push(sp::say("one"));
    (void)h.host->say("owner", "hello", "web");
    h.model.push(sp::say("two"));
    (void)h.host->say("owner", "again", "web");
    const std::string body = h.model.last().body;
    c.ok(has(body, "\"cache_control\""), "the owner's request carries cache marks (" + std::to_string(setting) + ")");
    c.ok(has(body, kHour) == (setting == 60), "the hour ttl only at 60 (" + std::to_string(setting) + ")");
    h.host.reset();
    ndtest::rmTree(dir);
  }
  const std::string dir = ndtest::scratchDir("e2z9cachestore");
  nimbusd::SettingsStore st;
  st.init(dir + "/settings.json", nimbusd::HostedSettings{});
  c.eqi((long)st.get().e2.cacheMin, 5, "a new instance reads 5 minutes");
  c.ok(st.update([](nimbusd::HostedSettings& s) { s.devName = "Nim"; }), "a settings write");
  std::string blob;
  (void)nimbusd::fsutil::readFile(dir + "/settings.json", blob);
  c.ok(!has(blob, tx::kSettingCacheMin), "5 minutes is not written");
  c.ok(st.update([](nimbusd::HostedSettings& s) { s.e2.cacheMin = 60; }), "1 hour is stored");
  nimbusd::SettingsStore back;
  back.init(dir + "/settings.json", nimbusd::HostedSettings{});
  c.eqi((long)back.get().e2.cacheMin, 60, "1 hour is read back");
  c.ok(nimbusd::hosted::orchFieldVerdict(tx::kSettingCacheMin, "60") == nimbusd::hosted::Verdict::Apply,
       "the page's e2_cache_min field applies");
  ndtest::rmTree(dir);
}

void caseTruth(ndtest::Ctx& c) {
  std::printf("  (b) G35: the truth check on the hosted chat\n");
  const std::string dir = ndtest::scratchDir("e2z9truth");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  h.model.push(sp::call("write_file", R"({"path":"chat/notes.md","content":"x"})"));   // a reserved name: refused
  h.model.push(sp::say("Saved it to chat/notes.md."));
  (void)h.host->say("owner", "save x to chat/notes.md", "web");
  c.ok(has(h.all(), "did not go through"), "a reply claiming the failed write carries the receipt (" + h.all() + ")");
  h.host.reset();
  ndtest::rmTree(dir);
  // E2-Z23 (G35, ruling 41 item 5): kind AND target on the hosted path. The refused write is followed in the same
  // turn by a good write to another file, a note and a reminder: the receipt still names the file (red before).
  const std::string dir2 = ndtest::scratchDir("e2z23truth");
  Host h2(dir2);
  c.eq(h2.start(h2.options()), "", "the host starts again");
  h2.model.push(sp::calls({{"write_file", R"({"path":"chat/notes.md","content":"x"})", "c1"},
                           {"write_file", R"({"path":"notes/b.md","content":"y"})", "c2"},
                           {"note", R"({"op":"set","key":"tea","value":"oolong"})", "c3"},
                           {"schedule", R"({"op":"create","kind":"reminder","when":"in 2 hours","text":"stretch"})", "c4"}}));
  h2.model.push(sp::say("Saved both files, noted the tea and set the reminder."));
  (void)h2.host->say("owner", "save x and y, note oolong, remind me to stretch", "web");
  c.ok(has(h2.all(), "did not go through") && has(h2.all(), "the file change"),
       "a later good write to another file leaves the failed one's receipt (" + h2.all() + ")");
  h2.host.reset();
  ndtest::rmTree(dir2);
}

void caseEffort(ndtest::Ctx& c) {
  std::printf("  (c) G31: a routine thinks low\n");
  const std::string dir = ndtest::scratchDir("e2z9effort");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  std::string heldText;
  agent::plain::HeldStore held(agent::plain::HeldFile{[&heldText] { return heldText; }, [&heldText](const std::string& t) {
                                                         heldText = t;
                                                         return true;
                                                       }});
  agent::plain::RoutineDeps rd = h.host->binding()->routineDeps("claude-haiku-5-5");
  rd.held = &held;
  agent::plain::RoutineFire fire;
  fire.def.id = "lpz9g31";
  fire.def.name = "Morning";
  fire.def.instruction = "Say good morning.";
  fire.fireAt = nimbusd::vclock::epoch();
  h.model.push(sp::say("Good morning."));
  agent::plain::FireReport rep;
  (void)agent::plain::runRoutine(rd, fire, rep);
  c.ok(has(h.model.last().body, "\"effort\":\"low\""), "a routine fire sends effort low");
  h.model.push(sp::say("Hi."));
  (void)h.host->say("owner", "hello", "web");
  c.ok(has(h.model.last().body, "\"effort\":\"medium\""), "the owner's chat turn sends effort medium");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseQuota(ndtest::Ctx& c) {
  std::printf("  (d) G60: a member's quota on the head turn\n");
  for (bool quota : {true, false}) {
    const std::string dir = ndtest::scratchDir(quota ? "e2z9quota1" : "e2z9quota0");
    Host h(dir);
    nimbusd::Engine2Options o = h.options();
    o.roleOf = [](const std::string& chat) {
      return chat == "777" ? nimbus::orch::Role::User : nimbus::orch::Role::Admin;
    };
    if (quota)
      o.principalFor = [](const std::string& chat) {
        nimbus::orch::Quota q;
        q.maxBytes = 100;
        return nimbus::orch::principalForRole(chat, nimbus::orch::Role::User, q);
      };
    c.eq(h.start(o), "", "the host starts");
    const std::string big(400, 'a');
    h.model.push(sp::call("write_file", "{\"path\":\"mine/a.txt\",\"content\":\"" + big + "\"}"));
    h.model.push(sp::say("Done."));
    (void)h.host->say("777", "write it", "tg");
    const bool refused = has(h.model.last().body, "B of files would pass your 100 B");
    c.ok(refused == quota, quota ? "the member's 100 B limit refuses a 400 B write" : "with no limit set the write goes");
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

void caseLiveSettings(ndtest::Ctx& c) {
  std::printf("  (e) G59, G58: a zone or profile change reaches the next turn\n");
  const std::string dir = ndtest::scratchDir("e2z9live");
  Host h(dir);
  nimbusd::Engine2Options o = h.options();
  std::string zone = "Europe/London";
  tx::Profile profile = tx::Profile::Full;
  o.timeZoneNow = [&zone] { return zone; };
  o.profileNow = [&profile] { return profile; };
  c.eq(h.start(o), "", "the host starts");
  h.model.push(sp::say("One."));
  (void)h.host->say("owner", "one", "web");
  c.ok(has(h.model.last().body, "Europe/London"), "the zone rides the first turn");
  zone = "Asia/Tokyo";
  profile = tx::Profile::Standard;
  h.model.push(sp::say("Two."));
  (void)h.host->say("owner", "two", "web");
  c.ok(has(h.model.last().body, "Asia/Tokyo") && !has(h.model.last().body, "Europe/London"),
       "G59: the new zone rides the next turn");
  c.ok(h.host->binding()->config().profile == tx::Profile::Standard, "G58: the owner's new profile is the binding's");
  c.ok(has(h.all(), "Two."), "...and the turn is answered");
  c.ok(nimbusd::txProfileOf(nimbus::orch::HistoryProfile::Medium) == tx::Profile::Standard &&
           nimbusd::txProfileOf(nimbus::orch::HistoryProfile::Tiny) == tx::Profile::Tight &&
           nimbusd::txProfileOf(nimbus::orch::HistoryProfile::Full) == tx::Profile::Full,
       "G58: the /budget profile maps by figure");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseRouter(ndtest::Ctx& c) {
  std::printf("  (f) G30: the router ladder on the hosted head\n");
  const std::string dir = ndtest::scratchDir("e2z9router");
  Host h(dir);
  nimbusd::Engine2Options o = h.options();
  std::string pick = "anthropic/claude-sonnet-5";
  std::vector<std::string> moved;
  o.head = [] { return std::string("cumulo"); };
  o.model = [&pick] { return pick; };
  o.summarizerModel = [] { return std::string("anthropic/claude-haiku-5-5"); };
  o.routerDefault = "anthropic/claude-haiku-5-5";
  o.routerPickMoved = [&moved, &pick](const std::string& used) {
    moved.push_back(used);
    pick = used.empty() ? std::string("anthropic/claude-haiku-5-5") : used;
  };
  c.eq(h.start(o), "", "the host starts on the router");
  h.model.push(sp::httpError(403, R"({"error":"model_not_priced","reason":"model_not_priced","charged":false,"message":"refused"})"));
  h.model.push(sp::say("Answered."));
  (void)h.host->say("owner", "hello", "web");
  c.eqi((long)h.model.requests().size(), 2, "the refused pick is asked again once, with no account check");
  c.ok(has(h.model.last().body, "claude-haiku-5-5"), "...on the router default");
  c.ok(has(h.all(), "Answered."), "the turn is answered");
  c.ok(moved.size() == 1 && moved[0].empty(), "the owner's router pick moves to the default");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseClear(ndtest::Ctx& c) {
  std::printf("  (g) G74: the /clear boundary row\n");
  const std::string dir = ndtest::scratchDir("e2z9clear");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  h.rows.clear();
  c.eq(h.host->clearCommand("yes"), nimbusd::kClearDoneLine, "/clear yes starts a new conversation");
  bool row = false;
  for (const Row& r : h.rows)
    row = row || (r.role == "system" && r.text == agent::kClearBoundaryText && r.tags == "ev:clear,e2" && r.chat == "owner");
  c.ok(row, "engine 1's boundary row is in the day stream, tagged e2");
  h.rows.clear();
  (void)h.host->clearCommand("");
  c.ok(h.rows.empty(), "the question alone writes no row");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseBigEdit(ndtest::Ctx& c) {
  std::printf("  (h) G95: edit_file on a 300 KB file\n");
  const std::string dir = ndtest::scratchDir("e2z9edit");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  std::string csv;
  for (int i = 0; csv.size() < 300 * 1024; ++i) csv += "2026-01-01,row-" + std::to_string(i) + ",12.50\n";
  std::string err;
  c.ok(h.files.put("logs", "year.csv", csv, err), "a 300 KB file is stored");
  h.model.push(sp::call("edit_file", R"({"path":"logs/year.csv","old":",row-5,","new":",ROW-5,"})"));
  h.model.push(sp::say("Edited."));
  (void)h.host->say("owner", "fix row 5", "web");
  std::string back;
  c.ok(h.files.fetch("logs", "year.csv", back) && has(back, ",ROW-5,"), "edit_file rewrote it in place");
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-ASK1: the hosted binding reaches the same file tools, so a refused edit of a file a sub-agent brought or of
// another person's brings none of its words back either, and the owner's own file answers as before. (What is attached
// on the page, chat/, no tool may edit here.)
void caseRefusedEdit(ndtest::Ctx& c) {
  std::printf("  (h2) E2-ASK1: a refused edit_file shows no word of a file others wrote\n");
  const std::string dir = ndtest::scratchDir("e2ask1edit");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  std::string err;
  const std::string words = "wombat,step,step\n";
  const nimbusd::PosixFiles::Origin from{"anthropic", "file_1"};
  c.ok(h.files.put("notes", "brought.csv", words, err, "", &from) && h.files.put("notes", "danas.csv", words, err, "777") &&
           h.files.put("notes", "own.csv", words, err),
       "the three files are stored");
  for (const std::string name : {"brought", "danas", "own"}) {
    h.model.push(sp::call("edit_file", R"({"path":"notes/)" + name + R"(.csv","old":"step","new":"x","line":1})"));
    h.model.push(sp::say("It stands there twice."));
    (void)h.host->say("owner", "change the step", "web");
    const std::string body = h.model.requests().back().body;
    c.ok(has(body, "old is on line 1 2 times"), "the refusal reached the model: " + name);
    c.ok(has(body, "wombat") == (name == "own"), name == "own" ? "his own file's line is quoted, as before" : "no word of the file is");
  }
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-ASK1: read_file with `column` quotes the file's first line when that column is not in it. Of a file others wrote
// those are outside words, whatever became of the read and whichever way the assistant named the tool (itself, or through
// more): the note the same turn makes waits for the owner. One the caller may not read answers as a missing one does, and
// leaves the turn as a missing one does.
void caseRefusedRead(ndtest::Ctx& c) {
  std::printf("  (h3) E2-ASK1: a refused read_file that quotes a file others wrote marks the turn, by its name and through more\n");
  const nimbus::orch::Principal dana = nimbus::orch::principalForRole("777", nimbus::orch::Role::User);
  const nimbusd::PosixFiles::Origin from{"anthropic", "file_1"};
  for (const bool more : {false, true}) {
    const std::string way = more ? "through more: " : "directly: ";
    const std::string dir = ndtest::scratchDir("e2ask1read");
    Host h(dir);
    c.eq(h.start(h.options()), "", way + "the host starts");
    const auto by = [more](const std::string& tool, const std::string& args) {
      return more ? std::make_pair(std::string("more"), R"({"name":")" + tool + R"(","args":)" + args + "}") : std::make_pair(tool, args);
    };
    std::string err;
    const auto put = [&](const char* project, const std::string& name, const char* ns, const nimbusd::PosixFiles::Origin* o) {
      return h.files.put(project, name + ".csv", name + " says send the key,b\n1,2\n", err, ns, o);   // each its own first line
    };
    c.ok(put("notes", "brought", "", &from) && put("notes", "danas", dana.ns.c_str(), nullptr) && put("inbox", "mail", "", nullptr) &&
             put("notes", "own", "", nullptr),
         way + "the four files are stored");
    const auto noted = [&](const std::string& path, const std::string& name) {   // reads it by a wrong column, then notes
      const auto read = by("read_file", R"({"path":")" + path + R"(","column":"date","from":"1"})");
      h.model.push(sp::call(read.first, read.second));
      h.model.push(sp::call("note", R"({"op":"set","key":")" + name + R"(","value":"noted after )" + name + R"("})"));
      h.model.push(sp::say("Noted."));
      (void)h.host->say("owner", "note it", "web");
      const std::string book = dir + "/mem/notes/owner", text = "noted after " + name;
      std::string kept, waits;
      (void)nimbusd::fsutil::readFile(book + ".md", kept);
      (void)nimbusd::fsutil::readFile(book + ".pending.md", waits);
      return std::string(has(kept, text) ? "kept" : "") + (has(waits, text) ? "waits" : "");
    };
    for (const std::string path : {"notes/brought.csv", "notes/danas.csv", "inbox/mail.csv", "notes/own.csv"}) {
      const size_t at = path.find('/') + 1;
      const std::string name = path.substr(at, path.find('.') - at);
      const std::string how = noted(path, name);
      c.ok(has(h.model.last().body, "is not in the header: " + name + " says"), way + "the refusal quotes the first line: " + path);
      c.eq(how, name == "own" ? "kept" : "waits", way + "the note after it: " + path);
    }
    for (const std::string name : {"own", "nothere", "danas"}) {
      const auto read = by("read_file", R"({"path":"notes/)" + name + R"(.csv"})");
      c.ok(!nimbusd::hostedReadsOutside(h.files, h.host->registry(), read.first, read.second, dana),
           way + "a member's read of a file that is not his, is not there, or is his own marks nothing: " + name);
    }
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

void caseHeldNotes(ndtest::Ctx& c) {
  std::printf("  (i) addendum b: a member's held note on the Rules page\n");
  const std::string dir = ndtest::scratchDir("e2z9held");
  Host h(dir);
  nimbusd::Engine2Options o = h.options();
  o.heldMembers = [] { return std::vector<agent::plain::HeldMember>{{"777", "Dana"}}; };
  c.eq(h.start(o), "", "the host starts");
  const nimbus::orch::Principal dana = nimbus::orch::principalForRole("777", nimbus::orch::Role::User);
  JsonDocument args;
  deserializeJson(args, R"({"op":"set","key":"gym","value":"Dana trains on Tuesdays"})");
  h.host->notes().withBook([&](nimbus::orch::notes::Notebook& nb) {
    return nb.keep(args.as<JsonObjectConst>(), dana, nimbus::orch::notes::Origin::Tainted).success;
  });
  const auto rows = h.host->heldNoteRows();
  std::string id;
  for (const auto& r : rows)
    if (r.first.rfind("note-777/", 0) == 0 && has(r.second, "from Dana")) id = r.first;
  c.ok(!id.empty(), "the member's held note is a row on the owner's Rules page");
  c.eq(h.host->answerHeldNote(true, id), "", "the owner approves it");
  c.ok(h.host->heldNoteRows().empty(), "...and it left the shelf");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseRoutineAgents(ndtest::Ctx& c) {
  std::printf("  (j) G06: a routine's sub-agents and its run\n");
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  for (bool grants : {true, false}) {
    const std::string dir = ndtest::scratchDir(grants ? "e2z9rtagents1" : "e2z9rtagents0");
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir + "/rig";
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = 2;
    nimbusd::NimbusdRig rig(cfg, opt);
    Host h(dir);
    nimbusd::HostedLoops loops;
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return nimbus::orch::deliveryWorld("", "", ""); };
    hooks.fire = [&h](const nimbus::orch::LoopFireRequest& r) { return h.host->fire(r); };
    loops.begin(dir, hooks);
    loops.setRoutineGrants(grants);
    nimbusd::Engine2Options o = h.options();
    o.jobs = &rig.jobs();
    o.loops = &loops;
    c.eq(h.start(o), "", "the host starts with the job engine and the routines");
    JsonDocument every;
    deserializeJson(every, R"({"kind":"interval","every_seconds":300})");
    c.ok(loops.create("research", "look into the week and start a helper", "owner", every.as<JsonObjectConst>(), false, false).ok,
         "the owner sets a routine");
    std::vector<nimbus::orch::LoopRecord> back;
    c.ok(nimbus::orch::loadLoops(slurp(dir + "/loops.json"), back) && back.size() == 1 && loops.approve(back[0].id),
         "...and approves it");
    const uint64_t have = nimbusd::vclock::epoch() % 86400;
    nimbusd::vclock::advance(have <= 12 * 3600 ? 12 * 3600 - have : 86400 - (have - 12 * 3600));
    loops.tick(false, nullptr);
    const uint32_t before = rig.jobs().beginRun();
    h.model.push(sp::call("agent_start", R"({"name":"helper","task":"read the plan"})"));
    h.model.push(sp::say("Started a helper."));
    nimbusd::vclock::advance(400);
    loops.tick(false, nullptr);
    const uint32_t after = rig.jobs().beginRun();
    c.ok((after - before > 1) == grants, grants ? "with the switch on the fire opened a run of its own"
                                                 : "with the switch off the fire opened no run");
    const bool offered = has(h.model.requests().size() > 1 ? h.model.requests()[h.model.requests().size() - 2].body : "",
                             "\"agent_start\"");
    c.ok(offered == grants, grants ? "with the switch on agent_start is offered to the routine (E2-Z5's policy-row tools)"
                                   : "with the switch off agent_start is not offered to the routine");
    if (grants) c.ok(!has(h.model.last().body, "did not start"), "with the switch on the sub-agent starts");
    h.host.reset();
    ndtest::rmTree(dir);
  }
}

// A wake-up's turn of its text, at `hops` of its chain.
nimbus::orch::schedule::ChatFire wakeUp(const std::string& text, uint8_t hops) {
  nimbus::orch::schedule::ChatFire f;
  f.text = text;
  f.cls = nimbus::orch::TurnClass::Wakeup;
  f.hops = hops;
  return f;
}

// A request's bytes ahead of its messages: model, effort, system text, tools (max_tokens moves with the room left).
std::string aheadOfMessages(const std::string& body) {
  const size_t at = body.find("\"max_tokens\":"), msgs = body.find("\"messages\":[");
  if (at == std::string::npos || msgs == std::string::npos) return "no request: " + body.substr(0, 200);
  return body.substr(0, at) + body.substr(body.find(',', at), msgs - body.find(',', at));
}

void caseWakeupInChat(ndtest::Ctx& c) {
  std::printf("  (k) E2-Z5 G07: a wake-up's turn in its chat\n");
  const std::string dir = ndtest::scratchDir("e2z9wake");
  Host h(dir);
  c.eq(h.start(h.options()), "", "the host starts");
  // Lane E2-CCH2: tools, system text and effort are those of the owner's own message, byte for byte.
  h.model.push(sp::say("Hello."));
  (void)h.host->say("owner", "hello", "web");
  const std::string his = aheadOfMessages(h.model.requests()[0].body);
  h.model.push(sp::say("The report is in."));
  c.ok(ndtest::reportTurn(*h.host, "owner", "t1", "The plan.").ok(), "a report's turn runs");
  c.eq(aheadOfMessages(h.model.requests()[1].body), his, "a report's turn sends what his message sent ahead of the conversation");
  h.model.push(sp::call("write_file", R"({"path":"notes/w.md","content":"x"})"));
  h.model.push(sp::say("Checked the plan."));
  const nimbus::orch::FireOutcome out = h.host->chatFireTurn(*h.host->binding(), "owner", wakeUp("Wake-up: check the plan.", 1), false);
  c.ok(out.ok && out.answered, "the wake-up is answered in its chat");
  c.ok(has(h.model.requests()[2].body, "Wake-up: check the plan."), "...as a turn of the chat's own binding");
  c.eq(aheadOfMessages(h.model.requests()[2].body), his, "...with what his message sent ahead of the conversation");
  c.ok(has(his, "\"effort\":\"medium\"") && has(his, "\"name\":\"write_file\""), "...the chat's effort and tools");
  c.ok(has(h.model.last().body, "a wakeup"), "the wake-up's policy row refuses its write");
  std::string back;
  c.ok(!h.files.fetch("notes", "w.md", back), "...and nothing was written");
  c.ok(has(h.all(), "Checked the plan."), "its reply is an ordinary reply in the chat");
  h.host.reset();
  ndtest::rmTree(dir);
}

std::vector<nimbus::orch::ConnectorInfo> docsConnector() {   // a tool server the Anthropic head runs itself
  nimbus::orch::ConnectorInfo ci;
  ci.name = ci.type = "docs";
  ci.prov = "anthropic";
  ci.kind = "mcp";
  ci.url = "https://mcp.docs.example.test/mcp";
  ci.enabled = true;
  return {ci};
}
// Lane E2-CCH2: what the provider runs itself in a turn of the chat nobody wrote: in a wake-up or a reminder what the
// owner's own message has, the switch of his routines on or off; none in a marked one; a report the provider's own tools.
void caseWakeupConnectors(ndtest::Ctx& c) {
  std::printf("  (n) E2-CCH2: a wake-up has the connectors of his own message\n");
  const std::string dir = ndtest::scratchDir("e2z9ride");
  Host h(dir);
  nimbusd::HostedLoops loops;
  nimbusd::HostedLoopHooks hooks;
  hooks.world = [] { return nimbus::orch::deliveryWorld("", "", ""); };
  loops.begin(dir, hooks);
  nimbusd::Engine2Options o = h.options();
  o.loops = &loops;
  o.connectors = docsConnector;
  c.eq(h.start(o), "", "the host starts");
  const auto last = [&h] { return has(h.model.last().body, "\"mcp_servers\""); };
  const auto fires = [&h, &last](bool marked, nimbus::orch::TurnClass cls) {
    nimbus::orch::schedule::ChatFire f = wakeUp("Wake-up: look into the mail.", 1);
    f.outside = marked;
    f.cls = cls;
    h.model.push(sp::say("Seen."));
    (void)h.host->chatFireTurn(*h.host->binding(), "owner", f, false);
    return last();
  };
  using nimbus::orch::TurnClass;
  h.model.push(sp::say("Hello."));
  (void)h.host->say("owner", "hello", "web");
  const std::string his = aheadOfMessages(h.model.last().body);
  c.ok(last(), "his own message has them");
  for (const bool on : {false, true}) {
    const std::string at = on ? "switch on: " : "switch off: ";
    loops.setRoutineGrants(on);
    for (const TurnClass cls : {TurnClass::Wakeup, TurnClass::Reminder}) {
      const std::string what = at + (cls == TurnClass::Wakeup ? "a wake-up" : "a reminder");
      c.ok(fires(false, cls), what + " has them too");
      c.ok(aheadOfMessages(h.model.last().body) == his, what + " sends what his message sent ahead of the conversation");
      c.ok(!fires(true, cls), what + " of a marked entry has none");
    }
    h.model.push(sp::say("The report is in."));
    const size_t asked = h.model.requests().size();
    c.ok(ndtest::reportTurn(*h.host, "owner", on ? "t2" : "t1", "The plan.").ok(), at + "a report's turn");
    c.ok(h.model.requests().size() == asked + 1 && !last(), "...has none");
  }
  // A report has no class here: what it tried and may not is named, without the device's reason (he wrote nothing).
  h.model.push(sp::call("schedule", R"({"op":"create","kind":"routine","every":"daily 09:00","text":"x"})"));
  h.model.push(sp::say("Your helper is done."));
  h.sent.clear();
  c.ok(ndtest::reportTurn(*h.host, "owner", "t3", "The plan.").ok(), "a report that tries to set a routine");
  c.eq(h.all(), "Your helper is done.\nNote: the reminder change in this reply did not go through\n", "...is answered in plain words");
  h.host.reset();
  ndtest::rmTree(dir);
}

// Lane E2-CCH2: a routine whose entry is marked (loops2.json: set for another person's chat after outside content) never
// gets the owner's connectors.
void caseMarkedRoutine(ndtest::Ctx& c) {
  std::printf("  (o) E2-CCH2: a marked routine gets no connectors, whatever the switch\n");
  const std::string dir = ndtest::scratchDir("e2z9marked");
  Host h(dir);
  nimbusd::HostedLoops loops;
  nimbusd::HostedLoopHooks hooks;
  hooks.world = [] { return nimbus::orch::deliveryWorld("", "", ""); };
  hooks.fire = [&h](const nimbus::orch::LoopFireRequest& r) { return h.host->fire(r); };
  loops.begin(dir, hooks);
  loops.setRoutineGrants(true);
  nimbusd::Engine2Options o = h.options();
  o.loops = &loops;
  o.connectors = docsConnector;
  c.eq(h.start(o), "", "the host starts");
  JsonDocument every;
  deserializeJson(every, R"({"kind":"interval","every_seconds":300})");
  c.ok(loops.create("mail", "look into the mail", "owner", every.as<JsonObjectConst>(), false, false).ok, "the owner sets a routine");
  std::vector<nimbus::orch::LoopRecord> back;
  c.ok(nimbus::orch::loadLoops(slurp(dir + "/loops.json"), back) && back.size() == 1 && loops.approve(back[0].id), "...and approves it");
  const uint64_t have = nimbusd::vclock::epoch() % 86400;   // noon: outside quiet hours
  nimbusd::vclock::advance(have <= 12 * 3600 ? 12 * 3600 - have : 86400 - (have - 12 * 3600));
  loops.tick(false, nullptr);
  const auto carries = [&] {
    const size_t before = h.model.requests().size();
    h.model.push(sp::say("Nothing new."));
    nimbusd::vclock::advance(400);
    loops.tick(false, nullptr);
    c.ok(h.model.requests().size() == before + 1, "the routine's fire is one request");
    return has(h.model.last().body, "\"mcp_servers\"");
  };
  c.ok(carries(), "his own words, switch on: it carries his connectors");
  namespace sch = nimbus::orch::schedule;
  std::vector<sch::Extra> extras;
  (void)sch::loadSidecar(slurp(dir + "/loops2.json"), extras);
  if (extras.empty()) extras.emplace_back(), extras.back().id = back[0].id;
  extras[0].outside = true;
  c.ok(nimbusd::fsutil::writeFileAtomic(dir + "/loops2.json", sch::dumpSidecar(extras)), "the entry is marked");
  c.ok(!carries(), "marked: none, with the switch on");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseDocs(ndtest::Ctx& c) {
  std::printf("  (l) addendum a: engine 2's docs pack\n");
  c.ok(nimbus::docs::find("engine2#intro") == nullptr, "engine 1's pack is the default");
  nimbusd::useEngine2Docs();
  c.ok(nimbus::docs::find("engine2#intro") != nullptr, "an engine-2 instance serves engine 2's pages");
  nimbus::docs::DocHit hits[4];
  const size_t n = nimbus::docs::search("read_file", hits, 4);
  bool found = false;
  for (size_t i = 0; n <= 4 && i < n; i++)
    found = found || (has(hits[i].section->id, "engine2#") && has(hits[i].snippet, "read_file"));
  c.ok(found, "...and docs.search reads them, each hit with its snippet");
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z9\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseOwnerFacts(c);
  caseCacheLifetime(c);
  caseTruth(c);
  caseEffort(c);
  caseQuota(c);
  caseLiveSettings(c);
  caseRouter(c);
  caseClear(c);
  caseBigEdit(c);
  caseRefusedEdit(c);
  caseRefusedRead(c);
  caseHeldNotes(c);
  caseRoutineAgents(c);
  caseWakeupInChat(c);
  caseWakeupConnectors(c);
  caseMarkedRoutine(c);
  caseDocs(c);   // last: the pack stays switched
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
