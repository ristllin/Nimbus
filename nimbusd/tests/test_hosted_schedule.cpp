// test_hosted_schedule - engine 2's schedule tool on the hosted process (lane RB-U1b; PRD sections 4
// and 6), through nimbusd/src/hosted_loops.h on a real POSIX volume and the plain rig.
//   (a) the head sets a reminder through `schedule`; the routines tick fires it at its time; the
//       owner's chat gets the text byte for byte, his transcript the routine note, and the scripted
//       provider sees no request after the turn that set it (no model call for a reminder);
//   (b) loops.json beside loops2.json: loops.json is v5.1.1's format (it loads in loadLoops and holds
//       no engine-2 field), the entry's kind is in loops2.json; a restarted instance lists it;
//   (c) a turn no person started may set a reminder and list, but not create a routine; a call
//       with no turn recorded reads as such a turn (fail closed);
//   (d) engine 1's four tools are still registered with their words (loop.create, wakeup.set);
//   (e) lane E2-SCHED: the daemon's engine-2 owner chat (Engine2Host) with the routines table bound:
//       the head sets a reminder and a routine through `schedule`; the tick fires the reminder through
//       Engine2Host::fire with its text and no request, and the routine isolated on the sub-agent model,
//       its output to the owner and its state file under <data>/mem/routines/.
// Offline: scripted provider, the test clock (NIMBUSD_TEST_CLOCK=1), UTC, no keys.
#include <ArduinoJson.h>

#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "../../test/support/tx_battery/mem_files.h"
#include "../../test/support/tx_battery/stub_wire.h"
#include "engine2_host.h"
#include <algorithm>

#include "hosted_loops.h"
#include "nimbus/harness/channel.h"
#include "nimbus/harness/plain/deliver.h"
#include "nimbus/harness/plain/unattended.h"
#include "nimbus/orch/loop_delivery.h"
#include "plain_rig.h"
#include "posix_fs.h"
#include "test_util.h"

namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace orch = nimbus::orch;
namespace sch = nimbus::orch::schedule;

namespace {

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

std::string freshRoot(const std::string& name) {
  const char* t = std::getenv("TMPDIR");
  const std::string root = std::string(t && *t ? t : "/tmp") + "/nimbusd-schedule-" + name + "-" + std::to_string(::getpid());
  ndtest::rmTree(root);
  nimbusd::fsutil::mkdirs(root);
  return root;
}

std::string fileAt(const std::string& path) {
  std::string out;
  return nimbusd::fsutil::readFile(path, out) ? out : std::string();
}

// "YYYY-MM-DD HH:MM" in UTC, `s` seconds from now on the test clock.
std::string whenIn(uint64_t s) {
  const time_t t = (time_t)(nimbusd::vclock::epoch() + s);
  struct tm g{};
  gmtime_r(&t, &g);
  char b[20];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min);
  return b;
}

// Lane E2-FIXT: the test clock is the host's real clock plus an offset, so what hour it reads depends on when the suite
// runs. A check that needs quiet hours (22:00 to 09:00 by default) must put the clock at a known time of day first.
// Moves the test clock forward to the next `hh:mm:00` UTC (today's if still ahead, else tomorrow's).
// NIMBUSD_TEST_SHIFT_HOURS (a test-only knob, default 0) first moves it that many hours, so a run can stand in for any
// hour of the real day.
void alignClockTo(int hh, int mm) {
  if (const char* sh = std::getenv("NIMBUSD_TEST_SHIFT_HOURS")) nimbusd::vclock::advance((uint64_t)std::atoll(sh) * 3600);
  const uint64_t now = nimbusd::vclock::epoch();
  const uint64_t want = (uint64_t)(hh * 3600 + mm * 60);
  const uint64_t have = now % 86400;
  nimbusd::vclock::advance(want >= have ? want - have : 86400 - (have - want));
}

std::string jsonStr(const std::string& s) {
  JsonDocument d;
  d.set(s);
  std::string out;
  serializeJson(d, out);
  return out;
}

// One hosted owner chat on engine 2 with the schedule tool attached and the routines table.
struct Host {
  explicit Host(const std::string& r) : root(r) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [] { return nimbusd::vclock::epoch(); };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
    channel.send = [this](const std::string& chat, const std::string& text) {
      delivered.push_back(chat + "|" + text);
      return true;
    };
    channel.isAllowed = [](const std::string&) { return true; };
    channel.firstAllowedChat = [] { return std::string("2001"); };
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return orch::deliveryWorld("tok", "2001", ""); };
    hooks.fire = [this](const orch::LoopFireRequest& req) { return loops.fireE2(req, binding()); };
    loops.begin(root, hooks);
    nimbusd::PlainRigBindings b{&platform, &model, &files, txb::batteryWire(plain::Dialect::AnthropicMessages), nullptr,
                                nullptr};
    b.dispatch = loops.scheduleDispatch();
    rig.reset(new nimbusd::PlainRig(config(), b));
    loops.attachSchedule(rig->registry());
    loops.registerTools(rig->registry());
    booted = rig->boot();
  }

  static nimbusd::PlainRigConfig config() {
    nimbusd::PlainRigConfig c;
    c.chatKey = "2001";
    c.key = [] { return std::string("sk-fake-schedule"); };
    c.noCompaction = "test_hosted_schedule: the schedule tool's own cases (the hosted compaction is RB-I2's)";
    return c;
  }

  sch::FireBinding binding() {
    sch::FireBinding b;
    b.owner.chatKey = "2001";
    b.owner.chatId = "2001";
    b.owner.deliver = [this](const plain::DeliverInput& in, plain::DeliverOutcome& out) {
      return plain::deliverTurn(plain::DeliverDeps{&channel, nullptr, nullptr}, in, out);
    };
    b.owner.append = [this](const std::string& note, uint64_t at) {
      notes.push_back(note);
      return plain::appendOwnerNote(*rig->engine(), note, at);
    };
    b.files = &files;
    b.run = [this](const plain::RoutineFire&, bool, plain::FireReport&) {
      ++routineRuns;
      return plain::Status::success();
    };
    return b;
  }

  std::string root;
  agent::Platform platform;
  uint32_t ms = 1000;
  sp::ScriptedProvider model;
  txb::MemFiles files;
  agent::Channel channel;
  nimbusd::HostedLoops loops;
  std::unique_ptr<nimbusd::PlainRig> rig;
  plain::Status booted;
  std::vector<std::string> delivered, notes;
  int routineRuns = 0;
};

// ---- (a) and (b) -------------------------------------------------------------------------------
void testReminderFiresWithNoModelCall(ndtest::Ctx& c) {
  std::printf("\n-- (a) a reminder set by the head fires its text with no model call\n");
  const std::string root = freshRoot("a");
  const std::string text = "Bring the blue folder (r\xc3\xa9sum\xc3\xa9) and the \xe2\x82\xac" "20 for the parking meter.";
  {
    Host h(root);
    c.ok(h.booted.ok(), "the rig boots with schedule attached");
    c.ok(h.rig->registry().has("schedule"), "schedule is registered");
    h.loops.tick(false, nullptr);   // the first sweep: nothing is due
    h.model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(600) +
                                          "\",\"text\":" + jsonStr(text) + "}"));
    h.model.push(sp::say("Set for ten minutes from now."));
    const nimbusd::PlainTurn t = h.rig->say("remind me in ten minutes about the folder and the parking money");
    c.eq(t.stated, "Set for ten minutes from now.", "the turn answers after the schedule call");
    c.ok(h.model.requests().size() == 2 && has(h.model.requests()[1].body, "stored lp"), "the model read the stored entry");
    const size_t before = h.model.requests().size();
    // (b) the files: loops.json in v5.1.1's format, the kind in loops2.json.
    std::vector<orch::LoopRecord> back;
    c.ok(orch::loadLoops(fileAt(root + "/loops.json"), back) && back.size() == 1, "loops.json loads in loadLoops");
    c.ok(!back.empty() && back[0].prompt == text, "the text is stored whole");
    c.ok(!has(fileAt(root + "/loops.json"), "\"kind\":\"reminder\""), "loops.json holds no engine-2 field");
    c.ok(has(fileAt(root + "/loops2.json"), "\"kind\":\"reminder\""), "loops2.json holds its kind");
    // Its time comes: the tick fires it.
    nimbusd::vclock::advance(700);
    h.loops.tick(false, nullptr);
    c.eqi((int)h.model.requests().size(), (int)before, "no provider request for the reminder's fire");
    c.eqi(h.routineRuns, 0, "no routine ran");
    std::string got;
    for (const std::string& d : h.delivered) got += d.substr(d.find('|') + 1);
    c.ok(h.delivered.size() == 1 && h.delivered[0].rfind("2001|", 0) == 0, "one message to the owner's chat");
    c.eq(got, text, "the owner gets the text byte for byte");
    c.ok(h.notes.size() == 1 && has(h.notes[0], "[routine ") && has(h.notes[0], text),
         "his transcript gets the routine note with the text");
    c.eqi((int)h.loops.count(), 0, "a fired reminder retires");
    std::string why;
    c.ok(h.model.verify(why), "the script was used exactly (" + why + ")");
  }
  ndtest::rmTree(root);
}

void testRestartKeepsTheEntry(ndtest::Ctx& c) {
  std::printf("\n-- (b) a restarted instance lists what engine 2 stored\n");
  const std::string root = freshRoot("b");
  std::string id;
  {
    Host h(root);
    h.model.push(sp::call("schedule", R"({"op":"create","kind":"routine","every":"weekly mon,thu 18:30","text":"tidy the downloads folder"})"));
    h.model.push(sp::say("Done."));
    h.rig->say("every Monday and Thursday evening, tidy my downloads");
    std::vector<orch::LoopRecord> back;
    c.ok(orch::loadLoops(fileAt(root + "/loops.json"), back) && back.size() == 1, "the routine is in loops.json");
    if (!back.empty()) id = back[0].id;
    c.ok(!back.empty() && !back[0].approved, "the assistant's routine waits for the owner's approval");
  }
  Host again(root);
  again.model.push(sp::call("schedule", R"({"op":"list"})"));
  again.model.push(sp::say("One routine."));
  again.rig->say("what is scheduled?");
  c.ok(again.model.requests().size() == 2 && has(again.model.requests()[1].body, id + " routine weekly mon,thu 18:30"),
       "the list after a restart names it with its kind and cadence");
  // Deleting it takes its state file with it (a later entry never inherits it).
  again.loops.setStateFiles(&again.files);
  const std::string state = sch::statePath(id);
  again.files.files[state] = "{\"at\":1,\"text\":\"old\"}\n";
  again.model.push(sp::call("schedule", "{\"op\":\"delete\",\"id\":\"" + id + "\"}"));
  again.model.push(sp::say("Deleted."));
  again.rig->say("stop the downloads routine");
  c.eqi((int)again.loops.count(), 0, "the routine is gone");
  c.ok(again.files.files.count(state) == 0, "its state file is gone");
  c.ok(!has(fileAt(root + "/loops2.json"), id), "its loops2.json entry is gone");
  ndtest::rmTree(root);
}

// ---- (c) origins ------------------------------------------------------------------------------------
void testOrigins(ndtest::Ctx& c) {
  std::printf("\n-- (c) a turn no person started sets reminders and lists only\n");
  const std::string root = freshRoot("c");
  Host h(root);
  const plain::ToolDispatchFn d = h.loops.scheduleDispatch();
  const orch::Principal owner = orch::principalForRole("2001", orch::Role::Admin);
  auto callAs = [&](plain::Trigger tr, const std::string& args) {
    plain::TurnCtx turn;
    turn.trigger = tr;
    turn.who = &owner;
    turn.chatId = "2001";
    plain::ToolCall call;
    call.id = "c1";
    call.name = "schedule";
    call.argsJson = args;
    return d(call, turn);
  };
  const std::string routine = R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})";
  const std::string reminder = "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(900) + "\",\"text\":\"stand up\"}";
  for (plain::Trigger tr : {plain::Trigger::Routine, plain::Trigger::AgentResult, plain::Trigger::Notice}) {
    c.ok(callAs(tr, routine).isError, "an unattended turn cannot create a routine");
    c.ok(!callAs(tr, R"({"op":"list"})").isError, "it may list");
  }
  c.ok(!callAs(plain::Trigger::Routine, reminder).isError, "it may set a reminder");
  c.ok(!callAs(plain::Trigger::Owner, routine).isError, "the owner's own turn creates a routine");
  // Only a person's message is ever resumed after a restart: it is his own (lane E2-CCH2, review F4).
  c.ok(!callAs(plain::Trigger::Resume, R"({"op":"create","kind":"routine","every":"daily 08:00","text":"news"})").isError,
       "and so does his message when it resumes");
  // No turn recorded (a registry call outside the dispatch binding): unattended, fail closed.
  JsonDocument a;
  deserializeJson(a, routine);
  c.ok(!h.rig->registry().dispatch("schedule", a.as<JsonObjectConst>(), owner).success,
       "a call with no turn recorded cannot create a routine");
  c.eqi((int)h.loops.count(), 3, "one reminder and the owner's two routines");
  ndtest::rmTree(root);
}

// ---- (d) engine 1's tools keep their words ---------------------------------------------------------
void testEngineOneToolsUnchanged(ndtest::Ctx& c) {
  std::printf("\n-- (d) loop.create and wakeup.set keep their words\n");
  nimbusd::HostedLoops loops;
  orch::ToolRegistry reg;
  loops.registerTools(reg);
  bool create = false, wake = false;
  for (const auto& t : reg.manifest()) {
    if (t.name == "loop.create") create = has(t.description, "Schedule a recurring or timed task ('local loop')");
    if (t.name == "wakeup.set") wake = has(t.description, "Schedule ONE future wakeup for yourself");
  }
  c.ok(create && wake, "both are registered with their engine-1 descriptions");
  c.ok(!reg.has("schedule"), "registerTools adds no engine-2 tool");
}

}  // namespace

// ---- (e) the daemon's engine-2 owner chat fires the entries (lane E2-SCHED) -------------------------
void testEngine2HostFires(ndtest::Ctx& c) {
  std::printf("\n-- (e) Engine2Host: a reminder with no request, a routine isolated on the sub model\n");
  const std::string root = freshRoot("e");
  // The quiet-hours step below needs the clock at night: from midnight UTC on (it read the wall clock, so the case
  // failed whenever the suite ran by day; lane E2-FIX9 found it at 11:25Z).
  nimbusd::vclock::advance(86400 - nimbusd::vclock::epoch() % 86400);
  orch::setHostedWebChatAlias(true);   // as the hosted composition sets it (rig.h): the web chat is a device channel
  nimbusd::PosixFiles files(root + "/mem/files");
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<std::string> sent;
  nimbusd::HostedLoops loops;
  std::unique_ptr<nimbusd::Engine2Host> host;
  nimbusd::HostedLoopHooks hooks;
  hooks.world = [] { return orch::deliveryWorld("", "", ""); };
  hooks.fire = [&host](const orch::LoopFireRequest& r) { return host->fire(r); };
  loops.begin(root, hooks);
  nimbusd::Engine2Options o;
  o.dataDir = root;
  o.files = &files;
  o.head = [] { return std::string("anthropic"); };
  o.model = [] { return std::string("claude-sonnet-5-5"); };
  o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
  o.key = [] { return std::string("sk-fake-e2sched"); };
  o.utcOffsetMin = [](uint32_t) { return 0; };
  o.deliver = [&sent](const std::string& chat, const std::string& text) { sent.push_back(chat + "|" + text); };
  o.transport = &model;
  o.loops = &loops;
  o.chatId = orch::kHostedWebChatId;
  std::vector<std::string> tags;   // lane E2-FIX7: what reaches the instance's ceiling
  bool paused = false;
  o.spend = [&tags](const orch::TurnSpend& s, const std::string& tag) {
    if (!s.empty()) tags.push_back(tag);
  };
  o.paused = [&paused] { return paused; };
  host.reset(new nimbusd::Engine2Host(o));
  c.eq(host->start(), "", "the engine-2 owner chat starts with the routines table bound");
  c.ok(host->running() && host->registry().has("schedule"), "schedule is on its registry");
  alignClockTo(23, 54);   // quiet hours (22:00 to 09:00) are on for the whole routine fire below, at any real hour
  const std::string text = "stretch your back";
  model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(300) +
                                      "\",\"text\":" + jsonStr(text) + "}"));
  model.push(sp::call("schedule", R"({"op":"create","kind":"routine","every":"every 5 min","text":"say the word ORBIT"})"));
  model.push(sp::say("Both set."));
  host->say(orch::kHostedWebChatId, "remind me to stretch in five minutes, and every five minutes say ORBIT", "web");
  std::vector<orch::LoopRecord> back;
  c.ok(orch::loadLoops(fileAt(root + "/loops.json"), back) && back.size() == 2, "both entries are in loops.json");
  std::string routineId;
  for (const orch::LoopRecord& l : back)
    if (l.sched.kind != orch::SchedKind::Once) routineId = l.id;
  c.ok(!routineId.empty() && loops.approve(routineId), "the owner approves the routine (/loop approve)");
  const size_t before = model.requests().size();
  sent.clear();
  loops.tick(false, nullptr);    // the first sweep: nothing is due
  nimbusd::vclock::advance(400);
  loops.tick(false, nullptr);    // one due fire per sweep: the earliest, the reminder
  c.eqi((int)model.requests().size(), (int)before, "the reminder's fire made no provider request");
  c.ok(sent.size() == 1 && sent[0] == std::string(orch::kHostedWebChatId) + "|" + text, "the owner chat gets the reminder's text exactly");
  model.push(sp::say("ORBIT"));
  nimbusd::vclock::advance(120);
  loops.tick(false, nullptr);
  c.eqi((int)model.requests().size(), (int)before + 1, "the routine's fire is one request");
  c.ok(model.requests().size() == before + 1 && has(model.requests()[before].body, "claude-haiku-5-5"),
       "...on the sub-agent model");
  c.ok(model.requests().size() == before + 1 && !has(model.requests()[before].body, "remind me to stretch"),
       "...with none of the owner's conversation");
  // The test clock reads 00:02:40 UTC (aligned above): quiet hours. The note waits in the outbox, then goes when they end.
  c.ok(sent.size() == 1, "in quiet hours nothing is sent yet");
  c.ok(has(fileAt(root + "/mem/routines/held-" + std::string(orch::kHostedWebChatId) + ".json"), "ORBIT"),
       "the output waits in the outbox on the volume");
  nimbusd::vclock::advance(9 * 3600);
  host->idle(false);
  c.ok(sent.size() == 2 && sent[1] == std::string(orch::kHostedWebChatId) + "|ORBIT",
       "after quiet hours the idle step sends the output to the owner chat");
  c.ok(has(fileAt(root + "/mem/routines/" + routineId + ".state"), "ORBIT"), "its state file holds the output");
  // Lane E2-FIX7 (M3, M4, M7; red on 88bfbe826): the routine's spend reaches the ceiling, and once it is reached no
  // engine-2 path makes a paid request: the routine waits, a Telegram turn gets the pause line, an idle step runs
  // no compaction.
  c.ok(std::count(tags.begin(), tags.end(), std::string("routine")) == 1, "the routine's spend is counted for the ceiling");
  paused = true;
  const size_t frozenAt = model.requests().size();
  nimbusd::vclock::advance(400);
  loops.tick(false, nullptr);
  c.eqi((int)model.requests().size(), (int)frozenAt, "paused: the due routine waits, no request");
  sent.clear();
  host->say("12345", "hello from telegram", "tg");
  c.eqi((int)model.requests().size(), (int)frozenAt, "paused: a Telegram turn sends no request");
  c.ok(sent.size() == 1 && sent[0] == std::string("12345|") + nimbusd::kPausedLine, "...and the person gets the pause line");
  c.ok(host->requestCompaction(), "a /compact is queued");
  host->idle(false);
  c.eqi((int)model.requests().size(), (int)frozenAt, "paused: the idle step runs no compaction");
  std::string why;
  c.ok(model.verify(why), "the script was used exactly (" + why + ")");
  host.reset();
  ndtest::rmTree(root);
}

// ---- (g) the monthly ceiling and the entries (lane E2-SML3, N8 and N9) -------------------------------
// The instance with a ceiling in tokens: an answered request is pending until its turn or fire commits, as main.cpp's.
struct Ceiling {
  std::string root;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::vector<std::string> sent, rows;
  nimbusd::HostedLoops loops;
  std::unique_ptr<nimbusd::Engine2Host> host;
  uint32_t pending = 0, spent = 0, limit = UINT32_MAX;
  std::string gone;   // a chat that lost its access
  static uint32_t tokens(const orch::TurnSpend& s) { return s.total().promptTokens + s.total().completionTokens; }

  Ceiling(ndtest::Ctx& c, const std::string& name, const std::vector<orch::LoopRecord>& stored = {}) : root(freshRoot(name)), files(root + "/mem/files") {
    if (!stored.empty()) nimbusd::fsutil::writeFileAtomic(root + "/loops.json", orch::dumpLoops(stored));
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return orch::deliveryWorld("bot-token-fake", "555,777", "555"); };
    hooks.chatAllowed = [](const std::string& chat) { return chat == "777" || chat == "888" || chat == "555"; };
    hooks.fire = [this](const orch::LoopFireRequest& r) { return host->fire(r); };
    loops.begin(root, hooks);
    nimbusd::Engine2Options o;
    o.dataDir = root;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-sonnet-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-ceiling"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.deliver = [this](const std::string& chat, const std::string& text) { sent.push_back(chat + "|" + text); };
    o.transport = &model;
    o.loops = &loops;
    o.chatId = orch::kHostedWebChatId;
    o.roleOf = [this](const std::string& chat) {
      return chat == gone ? orch::Role::Unknown : chat == "777" || chat == "888" ? orch::Role::User : orch::Role::Admin;
    };
    o.send.ownerChat = [] { return std::string("555"); };
    o.captureRow = [this](const std::string& chat, const char* role, const std::string& text, const std::string& tags) {
      rows.push_back(chat + "|" + role + "|" + text + "|" + tags);
      return std::string("m00000001");
    };
    o.pendingSpend = [this](const orch::TurnSpend& s) { pending += tokens(s); };
    o.spend = [this](const orch::TurnSpend& s, const std::string&) { spent += tokens(s), pending = 0; };
    o.paused = [this] { return spent + pending >= limit; };
    host.reset(new nimbusd::Engine2Host(o));
    c.eq(host->start(), "", name + ": the host starts");
  }
  ~Ceiling() {
    host.reset();
    ndtest::rmTree(root);
  }
  // The next answered request reaches the ceiling.
  void almostThere() { limit = spent + 1; }
  // A person's turn the ceiling stops midway: one request, then the pause line.
  void stoppedTurn(ndtest::Ctx& c, const std::string& what) {
    almostThere();
    sent.clear();
    const size_t asked = model.requests().size();
    model.push(sp::call("calc", R"({"expression":"2+2"})"));
    host->say(orch::kHostedWebChatId, "add things", "web");
    c.ok(model.requests().size() == asked + 1 && sent.size() == 1 && sent[0] == web(nimbusd::kPausedLine), what + "a turn is stopped midway");
    sent.clear();
  }
  static std::string web(const std::string& text) { return std::string(orch::kHostedWebChatId) + "|" + text; }
  std::string said() const {
    std::string all;
    for (const std::string& s : sent) all += s + "\n";
    return all;
  }
};

// A routine that crosses the ceiling stops before its next request, and the owner reads which one and why, in his web chat
// and his Telegram chat, whosever chat it is; it is kept as skipped, waits while the ceiling holds, and runs whole after.
void testRoutineAtTheCeiling(ndtest::Ctx& c) {
  std::printf("\n-- (g) the ceiling stops a routine too\n");
  for (const char* chat : {"", "777"}) {
    const std::string what = *chat ? "a member's: " : "the owner's: ";
    Ceiling h(c, *chat ? "g777" : "g");
    alignClockTo(12, 0);
    h.model.push(sp::call("schedule", std::string(R"({"op":"create","kind":"routine","every":"every 5 min","text":"count things")") +
                                          (*chat ? R"(,"chat":"777"})" : "}")));
    h.model.push(sp::say("Set."));
    h.host->say(orch::kHostedWebChatId, "every five minutes, count things", "web");
    std::vector<orch::LoopRecord> back;
    c.ok(orch::loadLoops(fileAt(h.root + "/loops.json"), back) && back.size() == 1 && h.loops.approve(back[0].id), what + "it is approved");
    h.loops.tick(false, nullptr);
    const auto fire = [&h] {
      h.sent.clear();
      h.rows.clear();
      nimbusd::vclock::advance(320);
      h.loops.tick(false, nullptr);
    };
    const auto last = [&h, &back] {
      back.clear();
      return orch::loadLoops(fileAt(h.root + "/loops.json"), back) && back.size() == 1 ? back[0].lastResult : orch::LastResult::None;
    };
    h.almostThere();
    const size_t asked = h.model.requests().size();
    h.model.push(sp::call("calc", R"({"expression":"1+1"})"));
    fire();
    c.eqi((int)h.model.requests().size(), (int)asked + 1, what + "one request, then the ceiling holds");
    const std::string line = "The routine \"count things\" stopped partway: this month's spending limit is reached. Raise it on the web page "
                             "under Assistant > Usage. This run isn't finished later; the routine runs again at its next time.";
    c.eq(h.said(), h.web(line) + "\n555|" + line + "\n", what + "the owner reads which and why, and no other chat a word");
    c.ok(h.rows.size() == 1 && h.rows[0] == h.web("system|" + line + "|e2"), what + "...and it stands in his web chat's history");
    c.ok(last() == orch::LastResult::Skipped && back[0].firesToday == 1 && back[0].tokensToday > 0, what + "kept as skipped, its fire and tokens counted");
    fire();
    c.ok(h.model.requests().size() == asked + 1 && h.sent.empty(), what + "the next one waits, and nothing is said again");
    h.limit = UINT32_MAX;
    h.model.push(sp::say("Two things."));
    fire();
    c.eq(h.said(), (*chat ? "777|" : std::string(orch::kHostedWebChatId) + "|") + std::string("Two things.\n"), what + "raised: it runs whole");
    c.ok(last() == orch::LastResult::Ok, what + "...and is kept as worked");
  }
}

// While the ceiling holds, what costs nothing still arrives: a reminder the assistant set, due after a turn the ceiling
// stopped midway; the owner's own, whose turn in the chat could not be paid; one while the head is held; a note kept for
// the end of quiet hours. Its words, with no request and no line about the ceiling beside them.
void testRemindersAtTheCeiling(ndtest::Ctx& c) {
  std::printf("\n-- (h) a reminder arrives while the ceiling holds\n");
  const std::string text = "take your pills";
  {
    Ceiling h(c, "h1");
    alignClockTo(12, 0);
    h.model.push(sp::call("schedule", "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(300) + "\",\"text\":" + jsonStr(text) + "}"));
    h.model.push(sp::say("Set."));
    h.host->say(orch::kHostedWebChatId, "remind me in five minutes", "web");
    h.stoppedTurn(c, "the assistant's: ");
    nimbusd::vclock::advance(400);
    h.loops.tick(false, nullptr);
    c.eq(h.said(), h.web(text) + "\n", "the assistant's reminder arrives after a stopped turn");
    c.eqi((int)h.loops.count(), 0, "...once");
  }
  for (const char* state : {"the ceiling holds", "the ceiling holds after a stopped turn", "the head is held", "nothing is in the way"}) {
    orch::LoopRecord l;
    l.id = "lp0000a1";
    l.name = l.prompt = text;
    l.chatId = orch::kHostedWebChatId;
    l.sched.kind = orch::SchedKind::Once;
    l.sched.intervalSec = 600;
    alignClockTo(12, 0);
    l.nextRun = nimbusd::vclock::epoch() + 300;
    l.enabled = l.approved = true;
    l.createdBy = orch::CreatedBy::Owner;
    const std::string what = std::string("the owner's own, ") + state + ": ", at = state;
    Ceiling h(c, "h2", {l});
    if (has(at, "stopped turn")) h.stoppedTurn(c, what);
    else if (has(at, "ceiling")) h.limit = 0;
    const bool clear = has(at, "nothing");
    if (clear) h.model.push(sp::say("Time for your pills."));
    if (has(at, "head")) orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
    const size_t asked = h.model.requests().size();
    nimbusd::vclock::advance(400);
    h.loops.tick(false, nullptr);
    orch::providerPark().resume("anthropic", orch::kPauseProviderLimit);
    c.eq(h.said(), h.web(clear ? "Time for your pills." : text) + "\n", what + "it arrives");
    c.eqi((int)h.model.requests().size(), (int)asked + clear, what + "a turn in the chat only where one can be paid");
    c.eqi((int)h.loops.count(), 0, what + "once");
  }
  Ceiling h(c, "h3");
  alignClockTo(23, 50);   // quiet hours
  h.model.push(sp::call("schedule", R"({"op":"create","kind":"routine","every":"every 5 min","text":"say ORBIT"})"));
  h.model.push(sp::say("Set."));
  h.host->say(orch::kHostedWebChatId, "every five minutes say ORBIT", "web");
  std::vector<orch::LoopRecord> back;
  c.ok(orch::loadLoops(fileAt(h.root + "/loops.json"), back) && back.size() == 1 && h.loops.approve(back[0].id), "the routine is approved");
  h.loops.tick(false, nullptr);
  h.model.push(sp::say("ORBIT"));
  nimbusd::vclock::advance(320);
  h.loops.tick(false, nullptr);
  h.stoppedTurn(c, "a held note: ");
  nimbusd::vclock::advance(10 * 3600);
  (void)h.host->idle(false);
  c.eq(h.said(), h.web("ORBIT") + "\n", "the note held for quiet hours arrives after a stopped turn");
}

// Lane E2-HST1 (item 54, U6): the owner's routine for a chat (`chat` "" = the web chat he writes in) runs in quiet hours: its
// note waits, and nobody is sent anything yet.
void holdNote(ndtest::Ctx& c, Ceiling& h, const std::string& chat, const std::string& word) {
  std::vector<orch::LoopRecord> before, back;
  (void)orch::loadLoops(fileAt(h.root + "/loops.json"), before);
  for (const orch::LoopRecord& l : before) (void)h.loops.setEnabled(l.id, false);
  h.model.push(sp::call("schedule", std::string(R"({"op":"create","kind":"routine","every":"every 5 min","text":"say )") + word + "\"" +
                                        (chat.empty() ? "}" : R"(,"chat":")" + chat + "\"}")));
  h.model.push(sp::say("Set."));
  h.host->say(orch::kHostedWebChatId, "a routine, please", "web");
  c.ok(orch::loadLoops(fileAt(h.root + "/loops.json"), back) && back.size() == before.size() + 1 && h.loops.approve(back.back().id),
       chat + ": the routine is approved");
  h.loops.tick(false, nullptr);
  h.sent.clear();
  h.model.push(sp::say(word));
  nimbusd::vclock::advance(320);
  h.loops.tick(false, nullptr);
  (void)h.loops.setEnabled(back.back().id, false);
  c.eq(h.said(), "", chat + ": in quiet hours nothing is sent");
}
void testHeldNotesGoToTheirOwnChat(ndtest::Ctx& c) {
  std::printf("\n-- (i) a note held in quiet hours reaches the chat it is for\n");
  for (const std::string chat : {"", "555", "777"}) {
    Ceiling h(c, "i" + chat);
    alignClockTo(23, 40);
    holdNote(c, h, chat, "ORBIT");
    if (chat == "777") {   // another member writes meanwhile: his conversation stays the resident one until the note is due
      h.model.push(sp::say("Hello."));
      h.host->say("888", "hi", "tg");
    }
    h.sent.clear();
    for (int i = 0; i < 3; ++i) (void)h.host->idle(false);
    c.eq(h.said(), "", chat + ": it still waits");
    if (chat == "777")
      c.ok(h.host->memberBinding() && h.host->memberBinding()->config().chatId == "888", "a waiting note changes no resident chat");
    nimbusd::vclock::advance(10 * 3600);
    const size_t asked = h.model.requests().size();
    for (int i = 0; i < 4; ++i) (void)h.host->idle(false);
    c.eq(h.said(), (chat.empty() ? std::string(orch::kHostedWebChatId) : chat) + "|ORBIT\n", chat + ": it arrives in its own chat, once");
    c.eqi((int)h.model.requests().size(), (int)asked, chat + ": with no request");
    h.sent.clear();
    h.model.push(sp::say("Yes."));
    h.host->say(chat.empty() ? orch::kHostedWebChatId : chat, "what was that?", chat.empty() ? "web" : "tg");
    c.ok(has(h.model.last().body, "ORBIT"), chat + ": that chat's conversation knows it");
    c.eq(h.said(), (chat.empty() ? std::string(orch::kHostedWebChatId) : chat) + "|Yes.\n", chat + ": the next answer goes where it belongs");
  }
  {
    Ceiling h(c, "iall");
    alignClockTo(23, 20);
    holdNote(c, h, "777", "ONE");
    holdNote(c, h, "", "TWO");
    holdNote(c, h, "555", "THREE");
    nimbusd::vclock::advance(10 * 3600);
    for (int i = 0; i < 6; ++i) (void)h.host->idle(false);
    std::sort(h.sent.begin(), h.sent.end());
    c.eq(h.said(), "555|THREE\n777|ONE\n" + h.web("TWO") + "\n", "three notes, three chats");
  }
  {
    Ceiling h(c, "igone");
    alignClockTo(23, 40);
    holdNote(c, h, "777", "ORBIT");
    h.gone = "777";
    nimbusd::vclock::advance(10 * 3600);
    for (int i = 0; i < 3; ++i) (void)h.host->idle(false);
    c.eq(h.said(), "", "a chat that lost its access gets nothing, and nobody else its note");
    h.gone.clear();
    (void)h.host->idle(false);
    c.eq(h.said(), "", "...also not later");
  }
  {   // a member's chat that cannot run now: the note waits for it, and the instance does not try it at every step
    Ceiling h(c, "iwait");
    alignClockTo(23, 40);
    holdNote(c, h, "777", "ORBIT");
    h.model.push(sp::say("Hello."));
    h.host->say("888", "hi", "tg");
    h.sent.clear();
    const std::string gen = h.root + "/mem/tx/777.gen";
    nimbusd::fsutil::writeFileAtomic(gen, "not a number");
    nimbusd::vclock::advance(10 * 3600);
    for (int i = 0; i < 3; ++i) (void)h.host->idle(false);
    c.eq(h.said(), "", "a member's chat that cannot run gets nothing yet");
    ::unlink(gen.c_str());
    (void)h.host->idle(false);
    c.eq(h.said(), "", "...the next try is a minute away");
    nimbusd::vclock::advance(61);
    (void)h.host->idle(false);
    c.eq(h.said(), "777|ORBIT\n", "...and then it arrives");
  }
}

// Lane E2-HST1 (item 54, U7): the owner's reminder for his phone (555) is a turn there; where the ceiling or the provider cuts
// it, its words follow on the phone, never in the web chat.
void testCutReminderStaysOnThePhone(ndtest::Ctx& c) {
  std::printf("\n-- (j) a cut reminder's words go to the chat it is for\n");
  for (const char* cut : {"the ceiling", "the provider"}) {
    orch::LoopRecord l;
    l.id = "lp0000a2";
    l.name = l.prompt = "take your pills";
    l.chatId = "555";
    l.sched.kind = orch::SchedKind::Once;
    l.sched.intervalSec = 600;
    alignClockTo(12, 0);
    l.nextRun = nimbusd::vclock::epoch() + 300;
    l.enabled = l.approved = true;
    l.createdBy = orch::CreatedBy::Owner;
    const std::string what = std::string("cut by ") + cut + ": ";
    Ceiling h(c, "j", {l});
    if (std::string(cut) == "the ceiling") {
      h.almostThere();
      h.model.push(sp::call("calc", R"({"expression":"1+1"})"));
    } else {
      h.model.push(sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"a fault"}})"));
    }
    nimbusd::vclock::advance(400);
    h.loops.tick(false, nullptr);
    c.ok(has(h.said(), "555|take your pills\n"), what + "its words reach the phone");
    c.ok(!has(h.said(), h.web("")), what + "the web chat reads none of it: " + h.said());
  }
}

// Lane E2-COPYB (third read, item 7): a one-shot that reached the owner and then failed retires with no message and
// one log line; one that failed twice before reaching anyone is said by who created it (ref L02).
void testOneShotRetirements(ndtest::Ctx& c) {
  std::printf("\n-- (f) a retired one-shot: logged when it reached the owner, said by its creator when dropped\n");
  struct Case {
    bool answered;
    orch::CreatedBy by;
    int fails;
    const char* alert;   // "" = none
  };
  const Case cases[] = {
      {true, orch::CreatedBy::Owner, 0, ""},
      {false, orch::CreatedBy::Owner, 1, "Your reminder \"tea\" couldn't be delivered, so it was cancelled."},
      {false, orch::CreatedBy::Agent, 1, "The assistant planned to get back to you about \"tea\""},
  };
  int n = 0;
  for (const Case& k : cases) {
    const std::string root = freshRoot("f" + std::to_string(n++));
    orch::LoopRecord l;
    l.id = "lp0000f1";
    l.name = "tea";
    l.prompt = "tea";
    l.chatId = "2001";
    l.sched.kind = orch::SchedKind::Once;
    l.sched.intervalSec = 600;
    l.nextRun = nimbusd::vclock::epoch() - 1;
    l.enabled = l.approved = true;
    l.createdBy = k.by;
    l.consecFails = k.fails;
    nimbusd::fsutil::writeFileAtomic(root + "/loops.json", orch::dumpLoops({l}));
    std::vector<std::string> alerts, logs;
    nimbusd::HostedLoops loops;
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return orch::deliveryWorld("tok", "2001", ""); };
    hooks.fire = [&k](const orch::LoopFireRequest&) {
      orch::FireOutcome o;
      o.answered = k.answered;
      o.error = "turn failed";
      return o;
    };
    hooks.alert = [&alerts](const std::string& t) { alerts.push_back(t); };
    hooks.log = [&logs](const std::string& t) { logs.push_back(t); };
    loops.begin(root, hooks);
    nimbusd::vclock::advance(60);
    loops.tick(false, nullptr);
    c.eqi((int)loops.count(), 0, "the one-shot retires");
    if (!*k.alert) {
      c.ok(alerts.empty(), "no message when it already reached the owner");
      bool logged = false;
      for (const std::string& t : logs) logged = logged || has(t, "failed after it reached the owner - retired, not repeated");
      c.ok(logged, "...and the retirement is logged");
    } else {
      c.ok(alerts.size() == 1 && has(alerts[0], k.alert) && has(alerts[0], "(ref L02)"), "one line by its creator");
    }
    ndtest::rmTree(root);
  }
}

// Lane E2-FIX650: a paused routine names a step that exists here. An instance refuses /loop (rig.h commandRoutines); its routines are
// switched on again on its page. Each way a routine is paused.
void testPausedRoutineNamesThePage(ndtest::Ctx& c) {
  std::printf("  a paused routine names the page, never /loop\n");
  const struct { const char* what; bool answered; uint32_t tokens; } cases[] = {
      {"it failed several times", false, 0}, {"its daily limit", true, 50000000}, {"the same answer each time", true, 0}};
  int n = 0;
  for (const auto& k : cases) {
    const std::string root = freshRoot("p" + std::to_string(n++));
    orch::LoopRecord l;
    l.id = "lp0000f2";
    l.name = "tea";
    l.prompt = "tea";
    l.chatId = "2001";
    l.sched.kind = orch::SchedKind::Interval;
    l.sched.intervalSec = 3600;
    l.nextRun = nimbusd::vclock::epoch() - 1;
    l.enabled = l.approved = true;
    nimbusd::fsutil::writeFileAtomic(root + "/loops.json", orch::dumpLoops({l}));
    std::vector<std::string> alerts;
    nimbusd::HostedLoops loops;
    nimbusd::HostedLoopHooks hooks;
    hooks.world = [] { return orch::deliveryWorld("tok", "2001", ""); };
    hooks.fire = [&k](const orch::LoopFireRequest&) {
      orch::FireOutcome o;
      o.ok = o.answered = k.answered;
      o.detail = "the same words";
      o.tokens.promptTokens = k.tokens;
      if (!k.answered) o.error = "turn failed";
      return o;
    };
    hooks.alert = [&alerts](const std::string& t) { alerts.push_back(t); };
    loops.begin(root, hooks);
    for (int i = 0; i < 14 && alerts.empty(); ++i) {
      nimbusd::vclock::advance(3700);
      loops.tick(false, nullptr);
    }
    c.ok(alerts.size() == 1 && !has(alerts[0], "/loop") && has(alerts[0], "on your Nimbus page under Assistant > Routines."),
         std::string(k.what) + ": " + (alerts.empty() ? std::string("no alert") : alerts[0]));
    ndtest::rmTree(root);
  }
}

// Lane E2-SAY1 (ruling 695): the table's own due entries, with the hooks a real instance gives it.
struct Due {
  explicit Due(const std::string& name) : root(freshRoot(name)) {
    hooks.world = [] { return orch::deliveryWorld("tok", "2001", ""); };
    hooks.fire = [this](const orch::LoopFireRequest& req) {
      fired.push_back(req.name);
      orch::FireOutcome o;
      o.ok = o.answered = true;
      o.detail = "run " + std::to_string(fired.size());   // the same answer five times would pause the routine
      return o;
    };
    hooks.alert = [this](const std::string& t) { alerts.push_back(t); };
    hooks.standingRules = [this] { return rules; };
    hooks.ruleId = [](const std::string&) { return 3u; };
    hooks.quietEnd = [this] { return quietEnd; };
    loops.begin(root, hooks);
    loops.attachSchedule(reg);
  }
  ~Due() { ndtest::rmTree(root); }
  std::string call(const std::string& args) {   // the owner's own turn
    const orch::Principal owner = orch::principalForRole("2001", orch::Role::Admin);
    plain::TurnCtx turn;
    turn.trigger = plain::Trigger::Owner;
    turn.who = &owner;
    turn.chatId = "2001";
    plain::ToolCall c;
    c.id = "c1";
    c.name = "schedule";
    c.argsJson = args;
    const std::string said = loops.scheduleDispatch()(c, turn).text;
    std::vector<orch::LoopRecord> v;   // the owner approves each routine the assistant set
    orch::loadLoops(fileAt(root + "/loops.json"), v);
    for (const orch::LoopRecord& l : v) loops.approve(l.id);
    alerts.clear();
    return said;
  }
  orch::LoopRecord entry(const std::string& name) {
    std::vector<orch::LoopRecord> v;
    orch::loadLoops(fileAt(root + "/loops.json"), v);
    for (const orch::LoopRecord& l : v)
      if (l.name == name) return l;
    return {};
  }
  void ticks(int n, uint64_t each) {
    for (int i = 0; i < n; ++i) nimbusd::vclock::advance(each), loops.tick(false, nullptr);
  }
  std::string root;
  nimbusd::HostedLoopHooks hooks;
  orch::ToolRegistry reg;
  std::vector<std::string> fired, alerts, rules;
  uint16_t quietEnd = 450;
  nimbusd::HostedLoops loops;
};

void testDueEntriesAndRules(ndtest::Ctx& c) {
  std::printf("\n-- (k) E2-SAY1: a reminder is stopped by nothing, a held routine is said once\n");
  alignClockTo(8, 0);
  {
    Due d("k1");
    d.rules = {"never talk about swimming"};
    d.call("{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(600) + "\",\"text\":\"swimming at ten\"}");
    const std::string said = d.call(R"({"op":"create","kind":"routine","every":"daily 09:00","text":"ask about swimming"})");
    c.ok(has(said, "a standing rule stops it"), "the answer to its creation says that a rule stops it: " + said);
    d.ticks(6, 300);
    c.ok(d.fired == std::vector<std::string>{"swimming at ten"}, "the reminder arrives, rule or not");
    c.ok(d.alerts.empty(), "and nothing is said about it");
    d.ticks(60, 1200);   // 20 hours: the whole day and the night
    c.eqi((int)d.fired.size(), 1, "the routine stays held");
    c.eqi((int)d.alerts.size(), 1, "the person hears it once in all those checks");
    c.ok(!d.alerts.empty() && has(d.alerts[0], "Your routine \"ask about swimming\" didn't run: your rule \"never talk about swimming\" stops it."),
         d.alerts.empty() ? "no line" : d.alerts[0]);
    c.ok(!d.alerts.empty() && has(d.alerts[0], "/prefs remove p3"), "the line names what removes the rule");
    c.eqi(d.entry("ask about swimming").firesToday, 0, "a held one counts as no run");
    c.ok(has(d.call(R"({"op":"list"})"), "last held by a standing rule"), "the list says so");
    d.rules.clear();
    d.ticks(100, 900);   // past the next 09:00
    c.ok(d.fired.size() >= 2 && d.fired[1] == "ask about swimming", "without the rule it runs again");
  }
  {
    Due d("k3");   // a rule that names days: the routine goes ahead by itself on the others, so nobody is told
    d.rules = {"stop the train brief on workdays"};
    const std::string said = d.call(R"({"op":"create","kind":"routine","every":"daily 13:00","text":"send the train brief"})");
    c.ok(has(said, "stops it on mon,tue,wed,thu,fri"), "the answer to its creation names the days: " + said);
    d.ticks(14 * 24, 3600);
    c.eqi((int)d.fired.size(), 4, "in two weeks it runs on the two weekends");
    c.ok(d.alerts.empty(), d.alerts.empty() ? "and no line comes" : d.alerts[0]);
    d.call(R"({"op":"create","kind":"routine","every":"weekly mon,wed 13:00","text":"read the train brief aloud"})");
    d.ticks(14 * 24, 3600);
    c.eqi((int)d.alerts.size(), 1, "one with no other day is told of, once");
    // One entry is held at each tick: this one's last try of a day came after midnight. It waited for its next slot all the same.
    c.eqi((int)std::count(d.fired.begin(), d.fired.end(), "read the train brief"), 0, "and never runs on a day that is not its own");
  }
  {
    Due d("k4");   // nothing is checked from Friday's last try to Saturday morning (a long turn, no network)
    d.rules = {"stop the train brief on workdays"};
    alignClockTo(12, 30);
    d.call(R"({"op":"create","kind":"routine","every":"daily 13:00","text":"send the train brief"})");
    const auto wday = [] { return (int)orch::civilFromDays((uint32_t)(nimbusd::vclock::epoch() / 86400)).wday; };
    while (wday() != 5) d.ticks(24, 3600);
    d.ticks(10, 3600);   // Friday 22:30
    const size_t before = d.fired.size();
    d.ticks(1, 34200);   // Saturday 08:00
    c.eqi((int)(d.fired.size() - before), 0, "Friday's held slot does not run on Saturday morning");
    d.ticks(11, 3600);   // Saturday 19:00
    c.eqi((int)(d.fired.size() - before), 1, "Saturday's own slot does, once");
  }
  {
    Due d("k2");   // the day's number of runs is used up by a routine: the reminder still arrives
    d.call(R"({"op":"create","kind":"routine","every":"every 5 min","text":"say hello"})");
    alignClockTo(8, 0);
    d.ticks(40, 300);
    const size_t runs = d.fired.size();
    c.eqi((int)runs, orch::kLoopMaxFiresPerDay, "the routine stops at the day's number");
    d.call("{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(600) + "\",\"text\":\"take them\"}");
    d.ticks(4, 300);
    c.ok(d.fired.size() == runs + 1 && d.fired.back() == "take them", "a reminder arrives after it");
  }
}

void testQuietEndAndZone(ndtest::Ctx& c) {
  std::printf("\n-- (l) E2-SAY1: quiet hours in the answer and in /api/wakeups; a moment stays when the zone moves\n");
  Due d("l1");
  alignClockTo(12, 0);
  const std::string night = d.call(R"({"op":"create","kind":"routine","every":"daily 06:00","text":"brief me early"})");
  c.ok(has(night, "quiet hours 22:00-07:30") && has(night, "07:30"), "a routine in quiet hours: when its answer comes: " + night);
  const std::string day = d.call(R"({"op":"create","kind":"routine","every":"daily 12:30","text":"brief me"})");
  c.ok(!has(day, "quiet hours"), "a routine by day: nothing about them: " + day);
  c.ok(has(d.loops.wakeupsJson(), "\"quietEnd\":450"), "the page reads their end");
  d.call("{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(7200) + "\",\"text\":\"call home\"}");
  const uint64_t call = d.entry("call home").nextRun, early = d.entry("brief me early").nextRun;
  setenv("TZ", "UTC-3", 1);   // three hours east
  tzset();
  d.loops.onTzChanged();
  c.ok(d.entry("call home").nextRun == call, "the reminder keeps its moment");
  c.ok(d.entry("brief me early").nextRun == early - 3 * 3600, "the daily one goes with the clock on the wall");
  setenv("TZ", "UTC", 1);
  tzset();
}

void testThePagesCreate(ndtest::Ctx& c) {
  std::printf("\n-- (m) E2-SAY1: the page's create refuses a text that does not fit, and never cuts one\n");
  Due d("m1");
  JsonDocument s;
  deserializeJson(s, R"({"kind":"daily","at":"08:00"})");
  const std::string fits((size_t)orch::kLoopPromptMax, 'a'), over = fits + "b";
  c.ok(has(d.loops.pageRefusal(over, s.as<JsonObjectConst>()), "too long"), "one byte over: refused in a person's words");
  c.ok(!d.loops.create("x", over, "2001", s.as<JsonObjectConst>(), false, false).ok, "...and not made");
  c.eq(d.loops.pageRefusal(fits, s.as<JsonObjectConst>()), "", "at the limit it may be made");
  c.ok(d.loops.create("y", fits, "2001", s.as<JsonObjectConst>(), false, false).ok && d.entry("y").prompt == fits, "whole");
}

int main() {
  setenv("TZ", "UTC", 1);
  tzset();
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  ndtest::Ctx c;
  std::printf("=== engine 2's schedule tool on the hosted process (lane RB-U1b, offline) ===\n");
  testReminderFiresWithNoModelCall(c);
  testRestartKeepsTheEntry(c);
  testOrigins(c);
  testEngineOneToolsUnchanged(c);
  testEngine2HostFires(c);
  testOneShotRetirements(c);
  testPausedRoutineNamesThePage(c);
  testRoutineAtTheCeiling(c);
  testRemindersAtTheCeiling(c);
  testHeldNotesGoToTheirOwnChat(c);
  testCutReminderStaysOnThePhone(c);
  testDueEntriesAndRules(c);
  testQuietEndAndZone(c);
  testThePagesCreate(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
