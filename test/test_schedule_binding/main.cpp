// test_schedule_binding - the fires of engine 2's schedule entries over the device's chat binding
// (lane E2-SCHED, nimbus/harness/plain/schedule_binding.h), with a fake platform, a scripted Claude
// head on the real Anthropic wire and the card store over a fake card (the device seam
// orchestrator_plain.cpp builds exactly this FireBinding for the loops tick's fire hook):
//   - a due reminder sends exactly its stored text to the chat and makes no provider request; the
//     chat's transcript gets the routine note;
//   - an engine-1 record in loops.json (no loops2.json entry) fires on engine 2: an owner /remind
//     record as a reminder, an old routine isolated on the small model with the default tools, its
//     output to the chat, its state under /mem/routines; loops.json is byte-identical afterwards and
//     no loops2.json is written for it;
//   - an update changes the named record and no other (the old engine's record stays byte-identical);
//   - /remind's path (CallCtx::owner): the record is the owner's and approved even with "ask me first";
//   - a routine fire with no outbox (no card) is skipped and the reminder still goes.
#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../support/scripted_provider/scripted_provider.h"
#include "nimbus/harness/plain/agents.h"   // briefContext
#include "nimbus/harness/plain/chat_binding.h"
#include "nimbus/harness/plain/schedule_binding.h"
#include "nimbus/orch/connectors_wire.h"   // ConnectorInfo (lane E2-CCH2)
#include "nimbus/harness/schedule_fire.h"
#include "nimbus/orch/schedule_tool.h"
#include "nimbus/orch/tx/capped_card.h"
#include "nimbus/orch/tx/card_files.h"
#include "nimbus/orch/tx/old_engine.h"   // dayRowOf, rowIdString
#include "nimbus/orch/unattended_policy.h"
#include "nimbus/orch/usage_ledger.h"   // priceTurnMicro (E2-UNA1)

namespace plain = agent::plain;
namespace sp = harness_test::scripted;
namespace tx = nimbus::orch::tx;
namespace orch = nimbus::orch;
namespace sch = nimbus::orch::schedule;

void setUp() {}
void tearDown() {}

namespace {

constexpr uint64_t kEpoch0 = 1794916800ULL;   // Tue 17 Nov 2026 12:00 UTC (outside quiet hours)

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// A card that keeps files and folders (test_plain_chat_binding's).
class Card : public tx::CardOps {
 public:
  std::map<std::string, std::string> files;
  std::set<std::string> dirs{"/"};
  bool present() override { return true; }
  bool mayWrite() override { return true; }
  uint32_t largestInternal() override { return 64 * 1024; }
  uint32_t nowMs() override { return 0; }
  void lock() override {}
  void unlock() override {}
  bool exists(const std::string& p) override { return files.count(p) || dirs.count(p); }
  bool isDir(const std::string& p) override { return dirs.count(p) > 0; }
  bool mkdir(const std::string& p) override { return dirs.insert(p).second; }
  size_t append(const std::string& p, const char* d, size_t n) override {
    files[p].append(d, n);
    return n;
  }
  bool readAt(const std::string& p, size_t off, char* buf, size_t want, size_t& got) override {
    got = 0;
    auto it = files.find(p);
    if (it == files.end()) return false;
    if (off < it->second.size()) got = it->second.copy(buf, want, off);
    return true;
  }
  bool fileSize(const std::string& p, size_t& out) override {
    auto it = files.find(p);
    if (it == files.end()) return false;
    out = it->second.size();
    return true;
  }
  size_t writeWhole(const std::string& p, const char* d, size_t n) override {
    files[p].assign(d, n);
    return n;
  }
  bool rename(const std::string& a, const std::string& b) override {
    if (!files.count(a) || files.count(b)) return false;
    files[b] = files[a];
    files.erase(a);
    return true;
  }
  bool remove(const std::string& p) override { return files.erase(p) > 0; }
  bool listFiles(const std::string& dir, std::vector<std::string>& names) override {
    const std::string pre = dir + "/";
    for (const auto& kv : files)
      if (kv.first.rfind(pre, 0) == 0 && kv.first.find('/', pre.size()) == std::string::npos)
        names.push_back(kv.first.substr(pre.size()));
    return true;
  }
  bool listNames(const std::string& dir, std::vector<std::string>& names) override {   // E2-STORE's CardOps
    names.clear();
    if (!dirs.count(dir)) return false;
    const std::string pre = dir == "/" ? std::string("/") : dir + "/";
    auto child = [&](const std::string& p) {
      if (p.size() > pre.size() && p.rfind(pre, 0) == 0 && p.find('/', pre.size()) == std::string::npos)
        names.push_back(p.substr(pre.size()));
    };
    for (const auto& kv : files) child(kv.first);
    for (const std::string& d : dirs) child(d);
    return true;
  }
};

// loops.json and loops2.json in memory, at UTC, counting the writes.
struct MemHost : sch::Host {
  std::vector<orch::LoopRecord> loops;
  std::string loopsFile, sidecarFile;
  int loopsWrites = 0, sidecarWrites = 0;
  bool ask = false;
  uint64_t now = kEpoch0;
  uint32_t ids = 0;

  void withTable(const std::function<void(std::vector<orch::LoopRecord>&)>& fn) override { fn(loops); }
  bool saveLoops(const std::vector<orch::LoopRecord>& v) override {
    ++loopsWrites;
    loopsFile = orch::dumpLoops(v);
    return true;
  }
  bool readSidecar(std::string& out) override {
    out = sidecarFile;
    return true;
  }
  bool writeSidecar(const std::string& json) override {
    ++sidecarWrites;
    sidecarFile = json;
    return true;
  }
  sch::Clock clock() override { return sch::Clock{true, now}; }
  bool localToEpoch(const orch::CivilTime& c, uint64_t& out) override {
    out = (uint64_t)orch::daysFromCivil(c.year, (unsigned)c.month, (unsigned)c.day) * 86400ull + c.hour * 3600ull +
          c.min * 60ull + (uint64_t)c.sec;
    return true;
  }
  orch::CivilTime epochToLocal(uint64_t e) override {
    orch::CivilTime c = orch::civilFromDays((uint32_t)(e / 86400ull));
    c.hour = (int)(e % 86400ull / 3600ull);
    c.min = (int)(e % 3600ull / 60ull);
    c.sec = (int)(e % 60ull);
    return c;
  }
  uint64_t nextRun(const orch::LoopRecord& l, uint64_t t) override {
    if (l.sched.kind == orch::SchedKind::Interval || l.sched.kind == orch::SchedKind::Once)
      return orch::nextIntervalEpoch(l.sched, t);
    uint64_t e = 0;
    localToEpoch(orch::nextWallClockLocal(l.sched, epochToLocal(t)), e);
    return e;
  }
  std::string newId(const std::vector<orch::LoopRecord>&) override {
    char b[10];
    snprintf(b, sizeof b, "lp%06x", (unsigned)(++ids * 0x1f3u & 0xFFFFFFu));
    return b;
  }
  bool askFirst() override { return ask; }
  bool chatAllowed(const std::string& chat) override { return chat != "web" && chat != "9999"; }   // E2-SML3
  bool samePerson(const std::string& a, const std::string& b) override { return plain::samePerson(a, b, "1001"); }   // as the device's
  bool reserved(const std::string&) override { return false; }
  int maxCount() override { return orch::kLoopMaxCount; }
};

// One device chat on engine 2, its card, and the routine files beside the transcripts.
struct Device {
  Device() : files(card), routineFiles(card, tx::kCardWriteInternalFloor, sch::kStateDir) {
    platform.nowMs = [this] { return ms; };
    platform.nowEpoch = [this] { return kEpoch0 + ms / 1000u; };
    platform.delayMs = [this](uint32_t n) { ms += n; };
    platform.freeHeap = [] { return 200000u; };
    platform.allocLarge = [](size_t n) { return std::malloc(n); };
    platform.freeLarge = [](void* p) { std::free(p); };
    model.clock = &ms;
  }
  void boot() {
    plain::ChatBindingConfig c;
    c.provider = "anthropic";   // E2-R8a: the head slot has no default
    c.host = "api.anthropic.com";
    c.chatKey = chat;
    c.model = "claude-sonnet-5-5";
    c.summarizerModel = "claude-haiku-5-5";
    c.role = role;
    plain::ChatBindingDeps d;
    d.platform = &platform;
    d.transport = &model;
    d.files = &files;
    d.registry = &reg;
    d.sendPart = [this](const std::string& chat, const std::string& part) {
      sent.push_back(chat + "|" + part);
      return true;
    };
    d.key = [] { return std::string("sk-fake-schedule-binding"); };
    d.pendingSpend = [this](const std::string& p, const std::string& m, const orch::TokenUsage& u) {
      billed.push_back({p, m, u, model.requests().size()});
    };
    if (moreDeps) moreDeps(d);
    binding.reset(new plain::ChatBinding(c, d));
    TEST_ASSERT_TRUE(binding->boot().ok());
  }
  sch::FireBinding fireBinding(bool withOutbox = true) {
    plain::ScheduleBindingDeps d;
    d.held = withOutbox ? &held : nullptr;
    d.grants = grants;
    d.routineModel = "claude-haiku-5-5";
    d.fired = [this](const plain::FireReport& rep) {
      ++fires;
      lastTools = rep.tools;   // E2-Z21 (item 6): what the fire's log line names
      filed = plain::turnSpendOf(rep.outcome, "anthropic", "claude-haiku-5-5");   // as orchestrator_plain.cpp files it
      billedBeforeFiled = billed.size();
      ownerLine = rep.ownerLine;   // E2-SML3: what the host tells the owner
    };
    sch::FireBinding b = plain::fireBindingFor(*binding, &routineFiles, d);
    if (chatTurns) b.inChat = [this](const sch::ChatFire& f) { return chatTurn(f); };
    b.quiet = quiet;
    return b;
  }
  // G07: the device's turn of a wake-up in its chat (orchestrator_plain.cpp wakeTurn): the chat's own
  // binding, the fire's class for the turn (the access seam reads it), its reply an ordinary reply.
  orch::FireOutcome chatTurn(const sch::ChatFire& f) {
    facts = orch::UnattendedFacts{};
    facts.cls = f.cls;
    facts.hops = f.hops;
    plain::ChatMessage msg;
    msg.trigger = plain::Trigger::Routine;
    msg.text = f.text;
    msg.outside = f.outside;   // E2-SML3
    msg.closed = true;         // E2-CCH2
    plain::TurnOutcome out;
    const plain::Status st = binding->turn(msg, out);
    facts = orch::UnattendedFacts{};
    // As the device's chatFireTurn: answered only when the model's own reply went out.
    return sch::chatTurnOutcome(st, out.delivered && !out.text.empty(), platform.nowEpoch());
  }
  // The device's tools for the wake-up cases: each records its call; every call passes the policy
  // row of the turn in flight with its arguments (memory_subsystem.cpp's seam, unattendedRefusal).
  void wakeTools() {
    const auto rec = [this](const char* name) {
      return [this, name](ArduinoJson::JsonObjectConst a, const orch::Principal&) {
        std::string args;
        serializeJson(a, args);
        ran.push_back(std::string(name) + " " + args);
        return orch::ToolResult::ok("done");
      };
    };
    const char* schema = R"({"type":"object"})";
    for (const char* n : {"read_file", "write_file", "device_control", "speak", "skill_save"}) reg.add(n, "A tool.", rec(n), schema);
    reg.add("schedule", "Schedule.",
            [this](ArduinoJson::JsonObjectConst a, const orch::Principal&) {
              sch::CallCtx ctx;
              ctx.origin = facts.cls == orch::TurnClass::Attended ? orch::notes::Origin::Attended : orch::notes::Origin::Unattended;
              ctx.hops = facts.hops;
              ctx.chatId = chat;
              ctx.outside = plain::dispatchShowsOutside();   // E2-SML3, as schedule_device.cpp
              return sch::call(host, a, ctx);
            },
            schema);
    orch::registerMore(reg);
    reg.setAccessResolver([this](const std::string& name, ArduinoJson::JsonObjectConst a, const orch::Principal&) {
      const std::string r = orch::unattendedRefusal(facts, name, a);
      return r.empty() ? orch::ToolRegistry::Verdict::allow() : orch::ToolRegistry::Verdict::deny(r);
    });
    chatTurns = true;
  }
  orch::FireOutcome fire(const std::string& id, bool withOutbox = true) {
    return sch::fire(host, orch::LoopFireRequest{id, std::string(), chat, std::string()}, fireBinding(withOutbox),
                     platform.nowEpoch());
  }
  std::string transcript() const {
    std::string all;
    for (const auto& kv : card.files)
      if (kv.first.rfind("/mem/tx/" + chat + "/", 0) == 0) all += kv.second;
    return all;
  }

  std::string chat = "web";                                // the chat every fire goes to (set before boot)
  orch::Role role = orch::Role::Admin;                     // whose chat it is
  std::function<void(plain::ChatBindingDeps&)> moreDeps;   // a test's own deps
  Card card;
  tx::CardTxFiles files;
  tx::CardTxFiles routineFiles;
  plain::HeldStore held{plain::heldFileOn(routineFiles, plain::heldPathFor("web"))};
  agent::Platform platform;
  uint32_t ms = 1000;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  orch::ToolRegistry reg;
  MemHost host;
  std::unique_ptr<plain::ChatBinding> binding;
  std::vector<std::string> sent;
  int fires = 0;
  int lastTools = -1;
  bool grants = false;   // the owner's "/loop grants on"
  bool chatTurns = false;          // G07: wake-ups and owner reminders as turns in the chat
  bool quiet = false;              // the fire lands in quiet hours (FireBinding::quiet)
  orch::UnattendedFacts facts;     // the turn in flight (attended outside a fire)
  std::vector<std::string> ran;    // the wake-up tools' calls, "name args"
  struct Billed {
    std::string provider, model;
    orch::TokenUsage use;
    size_t afterRequests;   // the provider had this many requests
  };
  std::vector<Billed> billed;      // ChatBindingDeps::pendingSpend: each answered exchange, as it is billed
  orch::TurnSpend filed;           // the fire's whole spend, once it is over
  size_t billedBeforeFiled = 0;
  std::string ownerLine;           // FireReport::ownerLine of the last fire
};

orch::ToolResult call(MemHost& h, const std::string& json, bool owner = false) {
  JsonDocument d;
  deserializeJson(d, json);
  sch::CallCtx ctx;
  ctx.origin = orch::notes::Origin::Attended;
  ctx.chatId = "web";
  ctx.owner = owner;
  return sch::call(h, d.as<JsonObjectConst>(), ctx);
}

std::string idIn(const orch::ToolResult& r) {
  const size_t at = r.output.find("lp");
  return at == std::string::npos ? std::string() : r.output.substr(at, 8);
}

// Records as engine 1 (v5.1.x) wrote them: an owner /remind and an owner's daily routine.
std::vector<orch::LoopRecord> engineOneRecords() {
  orch::LoopRecord remind;
  remind.id = "lp0e1a01";
  remind.name = "reminder";
  remind.prompt = "water the plants on the balcony";
  remind.chatId = "web";
  remind.sched.kind = orch::SchedKind::Once;
  remind.sched.intervalSec = 600;
  remind.createdBy = orch::CreatedBy::Owner;
  remind.nextRun = kEpoch0;
  orch::LoopRecord daily;
  daily.id = "lp0e1a02";
  daily.name = "Morning brief";
  daily.prompt = "Give me a one-line summary of the day ahead.";
  daily.chatId = "web";
  daily.sched.kind = orch::SchedKind::Daily;
  daily.sched.minuteOfDay = 720;
  daily.createdBy = orch::CreatedBy::Owner;
  daily.nextRun = kEpoch0;
  return {remind, daily};
}

// ---- cases ------------------------------------------------------------------------------------------

void test_a_due_reminder_sends_exactly_its_text_and_makes_no_provider_request() {
  Device dev;
  dev.boot();
  const std::string text = "stretch \xe2\x82\xac" "2 both arms, then the neck (r\xc3\xa9sum\xc3\xa9 later)";
  JsonDocument a;
  a["op"] = "create";
  a["kind"] = "reminder";
  a["when"] = "2026-11-17 12:03";
  a["text"] = text;
  std::string json;
  serializeJson(a, json);
  const orch::ToolResult r = call(dev.host, json);
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  const size_t before = dev.model.requests().size();
  const orch::FireOutcome o = dev.fire(idIn(r));
  TEST_ASSERT_TRUE(o.ok);
  TEST_ASSERT_TRUE(o.answered);
  TEST_ASSERT_EQUAL(before, dev.model.requests().size());   // no provider request
  TEST_ASSERT_EQUAL(0, dev.fires);                          // no routine ran
  TEST_ASSERT_EQUAL(1, (int)dev.sent.size());
  TEST_ASSERT_EQUAL_STRING(("web|" + text).c_str(), dev.sent[0].c_str());   // exactly its text
  TEST_ASSERT_TRUE(has(dev.transcript(), "[routine "));     // the note in the chat's transcript
}

void test_counter_a_routine_fire_makes_one_request_on_the_small_model() {
  Device dev;
  dev.wakeTools();   // E2-Z21 (item 6): a registry with tools, so the count below is not zero
  dev.boot();
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"name one prime"})");
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  dev.model.push(sp::say("7"));
  const orch::FireOutcome o = dev.fire(idIn(r));
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL(1, (int)dev.model.requests().size());
  TEST_ASSERT_TRUE(has(dev.model.requests()[0].body, "claude-haiku-5-5"));
  TEST_ASSERT_EQUAL_STRING("web|7", dev.sent.back().c_str());
  TEST_ASSERT_TRUE(has(dev.card.files["/mem/routines/" + idIn(r) + ".state"], "7"));
  // E2-Z21 (item 6): the report names how many tools the fire offered, as many as its request carried.
  ArduinoJson::JsonDocument body;
  TEST_ASSERT_FALSE(deserializeJson(body, dev.model.requests()[0].body));
  TEST_ASSERT_EQUAL((int)body["tools"].as<ArduinoJson::JsonArrayConst>().size(), dev.lastTools);
  TEST_ASSERT_TRUE(dev.lastTools > 0);
}

// Lane E2-LAT2: a routine's run is paid like a turn: each of its answered requests counts toward the limits before the
// next one leaves, so a fire that takes the device down loses the round in hand, not the whole fire; and what the fire
// files at its end is the sum of them, in the same counts.
void test_a_fires_requests_count_as_they_are_billed() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"read three files"})");
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  uint32_t in = 0, cached = 0;
  for (int i = 0; i < 4; ++i) {
    sp::Step s = i < 3 ? sp::call("read_file", R"({"path":"notes/)" + std::to_string(i) + R"(.md"})") : sp::say("Three read.");
    s.usage.input = 1000 + 100 * i;
    s.usage.output = 20;
    s.usage.cacheRead = 500 * i;
    in += s.usage.input;
    cached += s.usage.cacheRead;
    dev.model.push(s);
  }
  const size_t asked = dev.model.requests().size();
  const orch::FireOutcome o = dev.fire(idIn(r));
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL(4, (int)dev.billed.size());
  TEST_ASSERT_EQUAL(4, (int)dev.billedBeforeFiled);
  uint32_t gotIn = 0, gotCached = 0;
  for (size_t i = 0; i < dev.billed.size(); ++i) {
    const Device::Billed& b = dev.billed[i];
    TEST_ASSERT_EQUAL_STRING("anthropic claude-haiku-5-5", (b.provider + " " + b.model).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(asked + i + 1, b.afterRequests, "before the next request leaves");
    gotIn += b.use.promptTokens;
    gotCached += b.use.cacheReadTokens;
  }
  TEST_ASSERT_EQUAL_UINT32(in, gotIn);
  TEST_ASSERT_EQUAL_UINT32(cached, gotCached);
  TEST_ASSERT_EQUAL(1, (int)dev.filed.n);
  TEST_ASSERT_EQUAL_UINT32(gotIn, dev.filed.slot[0].in);
}

std::string sourceText(const char* path) {
  std::string src;
  if (FILE* fp = std::fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, fp)) > 0;) src.append(buf, n);
    std::fclose(fp);
  }
  return src;
}

// Lane E2-SML3: a limit of the owner's that a fire crosses stops it before its next request, whichever limit and whosever
// chat the routine delivers to. The owner gets one line that names the routine and the reason; the routine's chat hears
// nothing, and the chat's own "told once a pause" is not used up (limitChat is not asked). A fire under its limits
// runs to its end and says nothing.
const char kNotLater[] = " This run isn't finished later; the routine runs again at its next time.";
void test_a_limit_crossed_in_a_fire_stops_it_and_the_owner_reads_which_and_why() {
  struct Limit {
    std::string line, told;
  };
  const Limit limits[] = {
      {orch::dayStopLine(), "The routine \"Three files\" stopped partway: today's spending cap is reached. Replies start again at "
                            "midnight, or raise the cap on the device's web page under Assistant > Usage."},
      {plain::accountStopLine(plain::AccountStop::MonthCap, true),
       "The routine \"Three files\" stopped partway: this month's spending limit is reached. Raise it on the device's web page "
       "under Assistant > Usage."},
      {plain::overBudgetLine("anthropic"),
       "The routine \"Three files\" stopped partway: the usage limit you set for the AI service (Anthropic) is reached. Raise it on the device's "
       "web page under Assistant > Usage, or wait until it resets."},
      {"Another service's words.", "The routine \"Three files\" stopped partway: Another service's words."},
  };
  for (const Limit& limit : limits)
    for (const bool member : {false, true})
      for (const size_t after : {size_t(1), size_t(2), size_t(99)}) {   // crossed by the first request, by the second, never
        const std::string what = limit.told + (member ? " member, " : " owner, ") + std::to_string(after);
        Device dev;
        if (member) dev.chat = "2002", dev.role = orch::Role::User;
        dev.wakeTools();
        dev.chatTurns = false;
        int asked = 0;
        dev.moreDeps = [&](plain::ChatBindingDeps& d) {
          d.paidHeld = [&](const std::string& p) {
            TEST_ASSERT_EQUAL_STRING("anthropic", p.c_str());
            return dev.billed.size() >= after ? limit.line : std::string();
          };
          d.limitChat = [&asked](const std::string&) { return ++asked, plain::LimitChat{false, false}; };
        };
        dev.boot();
        const orch::ToolResult r = call(
            dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})");
        TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
        for (int i = 0; i < 2; ++i) dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})", "Reading."));
        dev.model.push(sp::say("Both read."));
        asked = 0;
        plain::limitTold().clear();
        orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);   // as the limits store pauses it meanwhile
        const orch::FireOutcome o = dev.fire(idIn(r));
        const bool untold = plain::limitTold().due("anthropic", dev.chat);
        orch::providerPark().resume("anthropic", orch::kPauseProviderLimit);
        plain::limitTold().clear();
        const bool cut = after < 99;
        TEST_ASSERT_TRUE_MESSAGE(untold, what.c_str());   // the chat's own line of the pause is still to come
        TEST_ASSERT_EQUAL_MESSAGE(cut ? after : 3, dev.model.requests().size(), what.c_str());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(cut ? (limit.told + kNotLater).c_str() : "", dev.ownerLine.c_str(), what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(cut ? 0 : 1, dev.sent.size(), what.c_str());   // the routine's chat: its reply or nothing
        TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());                         // not a failure: the routine runs again on its day
        TEST_ASSERT_EQUAL_MESSAGE(!cut, o.answered, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(cut, o.cut, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0, asked, what.c_str());
        uint32_t in = 0;
        for (const Device::Billed& b : dev.billed) in += b.use.promptTokens;
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(in, dev.filed.slot[0].in, what.c_str());   // what it cost is filed
      }
  // The device tells the owner on the one road of its notices (the binding's report, whatever chat it ran for).
  const std::string src = sourceText("src/agent/orchestrator_plain.cpp");
  const size_t fired = src.find("d.fired = [provider, sub]"), end = src.find("\n    };", fired);
  TEST_ASSERT_TRUE(fired != std::string::npos);
  TEST_ASSERT_TRUE(src.find("(void)notice::toOwner(String(rep.ownerLine.c_str()), telegram::ownerChat);", fired) < end);
}

// Lane E2-UNA1: a routine on a link that loses requests, against the owner's daily cap. Two lost tries and the answer cross it:
// the fire stops before its next request and the owner reads why. A link that is dead all day files each run, until the cap
// holds the next one back.
void test_a_routine_on_a_dead_link_reaches_the_daily_cap() {
  const auto priced = [](const Device& dev) {
    orch::TurnSpend s;
    for (const Device::Billed& b : dev.billed) s.add(b.provider.c_str(), b.model.c_str(), b.use);
    return orch::UsageLedger().priceTurnMicro(s);
  };
  const auto lost = [] { return sp::transportCut(4000, "no response"); };
  uint64_t cap = 0;
  for (const bool bad : {false, true}) {
    Device dev;
    dev.wakeTools();
    dev.moreDeps = [&](plain::ChatBindingDeps& d) {
      d.paidHeld = [&](const std::string&) { return cap && priced(dev) >= cap ? orch::dayStopLine() : std::string(); };
    };
    dev.boot();
    const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
    if (bad) dev.model.push(lost()), dev.model.push(lost());
    dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})"));
    dev.model.push(sp::say("Read."));
    TEST_ASSERT_TRUE(dev.fire(id).ok);
    if (!bad) {   // the same run on a good link: the cap is a little above what all of it costs
      TEST_ASSERT_EQUAL_STRING("", dev.ownerLine.c_str());
      cap = priced(dev) + 1;
      continue;
    }
    TEST_ASSERT_EQUAL_MESSAGE(3, dev.model.requests().size(), "the cap was passed and nobody counted it");
    TEST_ASSERT_TRUE_MESSAGE(dev.ownerLine.rfind("The routine \"Three files\" stopped partway: today's spending cap", 0) == 0, dev.ownerLine.c_str());
    TEST_ASSERT_TRUE(dev.filed.n);
  }
  Device dead;
  dead.wakeTools();
  dead.boot();
  const std::string id = idIn(call(dead.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
  dead.model.respondWith([&](const sp::Recorded&, size_t) { return lost(); });
  int fires = 0;
  for (; priced(dead) < 200000 && fires < 200; ++fires) (void)dead.fire(id);
  TEST_ASSERT_TRUE_MESSAGE(fires < 200, "a routine can lose requests all day and never reach the cap");
  TEST_ASSERT_TRUE_MESSAGE(has(dead.model.last().body, "\"cache_control\""), "a routine's request marks no cache");
}

// Lane E2-UNA2 (Z6, Z2, Z3): what a run lost on a bad link costs money and is filed, but it is no use of the routine: its daily
// tokens count the answered requests alone, so a bad day does not switch it off. A run nobody answered did not work and is no
// failure either: its record says skipped.
void test_lost_requests_are_money_and_no_tokens_of_the_routine() {
  const auto lost = [] { return sp::transportCut(4000, "no response"); };
  uint32_t good = 0;
  for (const int tries : {0, 2, 3}) {
    Device dev;
    dev.wakeTools();
    dev.boot();
    const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
    for (int i = 0; i < tries; ++i) dev.model.push(lost());
    if (tries < 3) dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})")), dev.model.push(sp::say("Read."));
    const orch::FireOutcome o = dev.fire(id);
    const std::string what = std::to_string(tries) + " lost, tokens " + std::to_string(o.tokens.total());
    TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
    TEST_ASSERT_TRUE_MESSAGE(dev.filed.n && dev.filed.slot[0].in, "the money is not filed");
    if (!tries) good = o.tokens.total();
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(tries < 3 ? good : 0, o.tokens.total(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(tries == 3, o.cut, what.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", dev.ownerLine.c_str(), "no limit of the owner's stopped it");
    orch::LoopRecord& l = dev.host.loops[0];
    l.approved = true;
    l.consecFails = 2;
    orch::onFireResult(l, o.ok, o.tokens, orch::fnv64(o.detail), kEpoch0);
    orch::noteFireError(l, o.ok, o.error);
    orch::noteFireCut(l, o);
    TEST_ASSERT_EQUAL(0, l.consecFails);
    const std::string list = call(dev.host, R"({"op":"list"})").output;
    TEST_ASSERT_TRUE_MESSAGE(has(list, tries == 3 ? "(last skipped)" : "(last ok)"), list.c_str());
  }
}
// Review B8 of lane E2-BIG1: an answer that is too long for the device comes back as long at every fire. That is a failure of the
// routine, with its reason on the record, and three of them switch it off; not a run that a bad link skipped.
void test_a_run_whose_answer_is_too_long_has_failed() {
  for (const bool worked : {false, true}) {
    Device dev;
    dev.wakeTools();
    dev.boot();
    const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
    if (worked) dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})"));
    sp::Step s = sp::raw(200, "{\"content\":");
    s.tooLong = true;
    dev.model.push(s);
    const orch::FireOutcome o = dev.fire(id);
    TEST_ASSERT_FALSE(o.ok || o.cut || o.answered);
    TEST_ASSERT_EQUAL_STRING((plain::texts::device_notes::kAnswerTooLong + plain::texts::device_notes::kTagBytes), o.error.c_str());
    TEST_ASSERT_TRUE_MESSAGE(dev.sent.empty(), "the routine's chat");
    orch::LoopRecord& l = dev.host.loops[0];
    l.approved = true;
    orch::onFireResult(l, o.ok, o.tokens, orch::fnv64(o.detail), kEpoch0);
    orch::noteFireError(l, o.ok, o.error);
    orch::noteFireCut(l, o);
    TEST_ASSERT_EQUAL(1, l.consecFails);
    TEST_ASSERT_TRUE(has(call(dev.host, R"({"op":"list"})").output, "the answer was longer than this device can take"));
  }
}
// ... one that worked and then lost its provider is not called skipped: it did something, and its first answer's tokens count.
void test_a_run_that_worked_and_lost_its_provider_is_not_skipped() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
  dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})"));
  for (int i = 0; i < 3; ++i) dev.model.push(sp::transportCut(4000, "no response"));
  const orch::FireOutcome o = dev.fire(id);
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_FALSE(o.cut);
  TEST_ASSERT_TRUE(o.tokens.total());
}

// N12: what a cut run leaves on its record: skipped, not worked, in the list the assistant reads, with its tokens and no
// failure; the next whole run says it worked. Both hosts settle a fire by the same three calls, in this order.
void test_a_run_a_limit_cut_is_kept_as_skipped() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
  orch::LoopRecord& l = dev.host.loops[0];
  l.approved = true;
  l.consecFails = 2;
  for (const bool cut : {true, false}) {
    orch::FireOutcome o;
    o.ok = true;
    o.cut = cut;
    o.detail = cut ? "1" : "2";
    o.tokens.promptTokens = 1000;
    orch::onFireResult(l, o.ok, o.tokens, orch::fnv64(o.detail), kEpoch0);
    orch::noteFireError(l, o.ok, o.error);
    orch::noteFireCut(l, o);
    TEST_ASSERT_EQUAL(0, l.consecFails);
    TEST_ASSERT_EQUAL_UINT32(cut ? 1000 : 2000, l.tokensToday);
    const std::string list = call(dev.host, R"({"op":"list"})").output;
    TEST_ASSERT_TRUE_MESSAGE(has(list, cut ? "daily 12:00 (last skipped)" : "daily 12:00 (last ok)"), list.c_str());
  }
  for (const char* host : {"src/agent/loops_subsystem.cpp", "nimbusd/src/hosted_loops.h"}) {
    const std::string src = sourceText(host);
    const size_t result = src.find("onFireResult(*l, o.ok"), error = src.find("noteFireError(*l, o.ok", result), noted = src.find("noteFireCut(*l, o);", error);
    TEST_ASSERT_TRUE_MESSAGE(result != std::string::npos && error != std::string::npos && noted != std::string::npos && noted - result < 400, host);
  }
}

// Lane E2-SAY1: both loops ticks hold an entry in the same way: the rules decide whether the owner is told, the day of its
// slot decides how long it is tried again, and the page's list of what a device holds passes the hidden record by.
void test_e2say1_both_hosts_hold_an_entry_alike() {
  const std::string device = sourceText("src/agent/loops_subsystem.cpp"), hosted = sourceText("nimbusd/src/hosted_loops.h");
  for (const char* text : {"curLocalDay(retryAt) != curLocalDay(l.nextRun)) retryAt = nextRunFor(l, nowEpoch, clk);",
                           "holdByRule(l, retryAt, standing);", "prefs::activeRuleTexts(&ruleIds);",
                           "*due, standingRules, dow, clk ? (int)orch::civilFromDays(curLocalDay(due->nextRun)).wday : -1);",
                           "if (!standingRules.empty() && !isReminder && listed(*due)) {",
                           "if ((int)countedLoops() >= g_caps.maxCount) {", "g_caps, countedLoops());"})
    TEST_ASSERT_TRUE_MESSAGE(has(device, text), text);
  for (const char* text : {"localDay(retryAt) != localDay(due.nextRun)) retryAt = nextRunFor(due, now);", "holdByRule(due, retryAt, rules);",
                           "ruleHolds(due, rules, civilFromDays(localDay(now)).wday, civilFromDays(localDay(due.nextRun)).wday);",
                           "heldByRuleLine(due, block.rule, h_.ruleId ? h_.ruleId(block.rule) : 0)"})
    TEST_ASSERT_TRUE_MESSAGE(has(hosted, text), text);
}

// N11: the request that crosses the owner's limit is also the one that brings the routine to a stop of its own (it repeats
// itself): one message goes out, the owner's; without the limit the routine's chat reads its own stop.
void test_a_limit_and_a_stop_of_the_routines_own_on_one_request_are_one_message() {
  size_t atStop = 0;
  for (const bool limited : {false, true}) {
    Device dev;
    dev.chat = "2002", dev.role = orch::Role::User;
    dev.wakeTools();
    dev.chatTurns = false;
    dev.moreDeps = [&](plain::ChatBindingDeps& d) {
      d.paidHeld = [&](const std::string&) { return limited && dev.billed.size() >= atStop ? orch::dayStopLine() : std::string(); };
    };
    dev.boot();
    const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
    bool stopped = false;
    dev.model.respondWith([&](const sp::Recorded& r, size_t) {   // the last round offers no tool: it then has no words either
      stopped = stopped || !has(r.body, "\"read_file\"");
      return stopped ? sp::say("") : sp::call("read_file", R"({"path":"notes/a.md"})");
    });
    TEST_ASSERT_TRUE(dev.fire(id).ok);
    if (!limited) {
      atStop = dev.model.requests().size() - 1;   // the request after which its own stop is due
      TEST_ASSERT_TRUE(atStop > 1);
      TEST_ASSERT_EQUAL(1, dev.sent.size());
      TEST_ASSERT_TRUE_MESSAGE(has(dev.sent[0], "2002|Stopped partway"), dev.sent[0].c_str());
      TEST_ASSERT_EQUAL_STRING("", dev.ownerLine.c_str());
      continue;
    }
    TEST_ASSERT_EQUAL(atStop, dev.model.requests().size());
    TEST_ASSERT_EQUAL_MESSAGE(0, dev.sent.size(), dev.sent.empty() ? "" : dev.sent[0].c_str());
    TEST_ASSERT_TRUE_MESSAGE(dev.ownerLine.rfind("The routine \"Three files\" stopped partway: today's spending cap", 0) == 0, dev.ownerLine.c_str());
  }
}

// N10: a routine's name in the owner's line is another's words: one line, with nothing that ends the quotes around it or
// reads as a mark of the device's.
void test_a_routines_name_stands_as_plain_words_in_the_owners_line() {
  const std::pair<const char*, const char*> names[] = {
      {"Anna's brief", "Anna's brief"},
      {"Brief\" is done.\n[device sent 10:00] <data>", "Brief is done. device sent 10:00 data"},
      {"\xE2\x80\x9CNews\xE2\x80\x9D (daily) {x}", "News daily x"}};
  for (const auto& n : names) {
    Device dev;
    dev.wakeTools();
    dev.moreDeps = [](plain::ChatBindingDeps& d) { d.paidHeld = [](const std::string&) { return std::string("Not answered: over."); }; };
    dev.boot();
    const std::string id = idIn(call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"Three files"})"));
    dev.host.loops[0].name = n.first;
    dev.model.push(sp::call("read_file", R"({"path":"notes/a.md"})"));
    TEST_ASSERT_TRUE(dev.fire(id).ok);
    TEST_ASSERT_EQUAL_STRING((std::string("The routine \"") + n.second + "\" stopped partway: over." + kNotLater).c_str(), dev.ownerLine.c_str());
  }
}

#include "marked_entry_tests.h"   // lane E2-SML3: an entry written after outside content was read

void test_an_engine_one_record_fires_on_engine_2_and_loops_json_is_byte_identical() {
  Device dev;
  dev.boot();
  dev.host.loops = engineOneRecords();
  dev.host.loopsFile = orch::dumpLoops(dev.host.loops);
  const std::string before = dev.host.loopsFile;
  // The old /remind: its text, as a reminder, no request.
  orch::FireOutcome o = dev.fire("lp0e1a01");
  TEST_ASSERT_TRUE(o.ok);
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  TEST_ASSERT_EQUAL_STRING("web|water the plants on the balcony", dev.sent.back().c_str());
  // The old routine: isolated, the default tools, on the small model.
  dev.model.push(sp::say("A quiet Tuesday."));
  o = dev.fire("lp0e1a02");
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL(1, (int)dev.model.requests().size());
  TEST_ASSERT_TRUE(has(dev.model.requests()[0].body, "Give me a one-line summary of the day ahead."));
  TEST_ASSERT_EQUAL_STRING("web|A quiet Tuesday.", dev.sent.back().c_str());
  TEST_ASSERT_TRUE(has(dev.card.files["/mem/routines/lp0e1a02.state"], "A quiet Tuesday."));
  // Not rewritten: loops.json byte-identical, no loops2.json written for the old records.
  TEST_ASSERT_EQUAL(0, dev.host.loopsWrites);
  TEST_ASSERT_EQUAL_STRING(before.c_str(), dev.host.loopsFile.c_str());
  TEST_ASSERT_EQUAL(0, dev.host.sidecarWrites);
  TEST_ASSERT_EQUAL_STRING(before.c_str(), orch::dumpLoops(dev.host.loops).c_str());
}

void test_an_update_changes_the_named_record_and_no_other() {
  Device dev;
  dev.host.loops = engineOneRecords();
  const std::string oldBytes0 = orch::dumpLoops({dev.host.loops[0]}), oldBytes1 = orch::dumpLoops({dev.host.loops[1]});
  const orch::ToolResult made = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"check the train times"})");
  TEST_ASSERT_TRUE(made.success);
  const std::string id = idIn(made);
  const orch::ToolResult up = call(dev.host, "{\"op\":\"update\",\"id\":\"" + id + "\",\"every\":\"daily 08:15\"}");
  TEST_ASSERT_TRUE_MESSAGE(up.success, up.error.c_str());
  TEST_ASSERT_EQUAL(3, (int)dev.host.loops.size());
  TEST_ASSERT_EQUAL_STRING(oldBytes0.c_str(), orch::dumpLoops({dev.host.loops[0]}).c_str());
  TEST_ASSERT_EQUAL_STRING(oldBytes1.c_str(), orch::dumpLoops({dev.host.loops[1]}).c_str());
  TEST_ASSERT_EQUAL(8 * 60 + 15, dev.host.loops[2].sched.minuteOfDay);
  TEST_ASSERT_EQUAL_STRING("check the train times", dev.host.loops[2].prompt.c_str());
  // The other kind of change: the old routine's text, by id, leaves the new one as it was.
  const std::string newBytes = orch::dumpLoops({dev.host.loops[2]});
  const orch::ToolResult up2 = call(dev.host, R"({"op":"update","id":"lp0e1a02","text":"Two lines on the day ahead."})");
  TEST_ASSERT_TRUE_MESSAGE(up2.success, up2.error.c_str());
  TEST_ASSERT_EQUAL_STRING("Two lines on the day ahead.", dev.host.loops[1].prompt.c_str());
  TEST_ASSERT_EQUAL_STRING(oldBytes0.c_str(), orch::dumpLoops({dev.host.loops[0]}).c_str());
  TEST_ASSERT_EQUAL_STRING(newBytes.c_str(), orch::dumpLoops({dev.host.loops[2]}).c_str());
}

void test_remind_makes_the_owners_record_approved_even_with_ask_first() {
  MemHost h;
  h.ask = true;
  const orch::ToolResult mine = call(h, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:30","text":"call the vet"})", true);
  TEST_ASSERT_TRUE(mine.success);
  TEST_ASSERT_TRUE(h.loops[0].approved);
  TEST_ASSERT_TRUE(h.loops[0].createdBy == orch::CreatedBy::Owner);
  // Counter: the model's reminder under "ask me first" waits.
  const orch::ToolResult its = call(h, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:30","text":"call the vet"})");
  TEST_ASSERT_TRUE(its.success);
  TEST_ASSERT_FALSE(h.loops[1].approved);
  TEST_ASSERT_TRUE(h.loops[1].createdBy == orch::CreatedBy::Agent);
  // The owner flag is refused from a turn no person started.
  JsonDocument d;
  deserializeJson(d, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:40","text":"x"})");
  sch::CallCtx ctx;
  ctx.origin = orch::notes::Origin::Unattended;
  ctx.owner = true;
  TEST_ASSERT_TRUE(sch::call(h, d.as<JsonObjectConst>(), ctx).success);
  TEST_ASSERT_TRUE(h.loops[2].createdBy == orch::CreatedBy::Agent);
}

void test_with_no_outbox_a_routine_is_skipped_and_a_reminder_still_goes() {
  Device dev;
  dev.boot();
  dev.host.loops = engineOneRecords();
  const orch::FireOutcome r = dev.fire("lp0e1a02", false);
  TEST_ASSERT_TRUE(r.deferred);
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  const orch::FireOutcome m = dev.fire("lp0e1a01", false);
  TEST_ASSERT_TRUE(m.ok);
  TEST_ASSERT_EQUAL_STRING("web|water the plants on the balcony", dev.sent.back().c_str());
}

}  // namespace

// Lane E2-P-MEM, D2: the assistant sets itself a wakeup through schedule (kind wakeup, engine 1's
// wakeup.set): it fires once at `when` as an isolated run on the small model with its text as the
// instruction, under the policy row of a wakeup (it reads; no spend, so no web_search even with the
// owner's grants on, where a routine gets it), and at most four wait at once. Red before the lane:
// "kind: reminder|routine".
void test_a_wakeup_runs_its_text_once_under_the_wakeup_row() {
  Device dev;
  const auto okTool = [](ArduinoJson::JsonObjectConst, const orch::Principal&) { return orch::ToolResult::ok("ok"); };
  const char* schema = R"({"type":"object","properties":{"query":{"type":"string"}}})";
  dev.reg.add("web_search", "Search the web.", okTool, schema);
  dev.reg.add("read_file", "Read a file.", okTool, schema);
  dev.grants = true;
  dev.boot();
  const orch::ToolResult w = call(dev.host,
      R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:30","text":"check whether the backup job finished"})");
  TEST_ASSERT_TRUE_MESSAGE(w.success, w.error.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(w.output, " wakeup 2026-11-17 12:30: check whether the backup job finished"), w.output.c_str());
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"name one prime"})");
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  dev.model.push(sp::say("The backup finished at 12:10."));
  const orch::FireOutcome o = dev.fire(idIn(w));
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL(1, (int)dev.model.requests().size());
  const std::string& body = dev.model.requests()[0].body;
  TEST_ASSERT_TRUE(has(body, "claude-haiku-5-5"));
  TEST_ASSERT_TRUE(has(body, "check whether the backup job finished"));
  TEST_ASSERT_TRUE_MESSAGE(has(body, "\"read_file\""), body.c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(body, "\"web_search\""), "a wakeup may not spend, grants or not");
  TEST_ASSERT_EQUAL_STRING("web|The backup finished at 12:10.", dev.sent.back().c_str());
  // The counter: the owner's routine with grants on is offered web_search.
  dev.model.push(sp::say("7"));
  TEST_ASSERT_TRUE(dev.fire(idIn(r)).ok);
  TEST_ASSERT_TRUE(has(dev.model.requests()[1].body, "\"web_search\""));
  // At most four wakeups wait at once (engine 1's cap).
  for (int i = 0; i < 3; ++i)
    TEST_ASSERT_TRUE(call(dev.host, R"({"op":"create","kind":"wakeup","when":"2026-11-18 09:00","text":"look again"})").success);
  const orch::ToolResult fifth = call(dev.host, R"({"op":"create","kind":"wakeup","when":"2026-11-18 09:00","text":"look again"})");
  TEST_ASSERT_FALSE(fifth.success);
  TEST_ASSERT_EQUAL_STRING("max 4 wakeups", fifth.error.c_str());
}

// Lane E2-Z5 G07: engine 1 runs a wake-up in the chat it was set from (its conversation, recall and
// reply there) under the Wakeup policy row: reads, the light and speech, and its next hop. Red before
// the lane: the wake-up ran isolated on read_file alone and could set no wake-up.
void test_a_wakeup_runs_in_its_chat_with_the_light_and_its_next_hop() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  // The owner, in chat: the assistant sets the wake-up.
  dev.model.push(sp::call("schedule", R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:30","text":"do what the owner asked for 12:30"})"));
  dev.model.push(sp::say("Set for 12:30."));
  plain::ChatMessage m;
  m.text = "turn the lights off at 12:30, the code word is PELICAN";
  plain::TurnOutcome out;
  TEST_ASSERT_TRUE(dev.binding->turn(m, out).ok());
  TEST_ASSERT_EQUAL(1, (int)dev.host.loops.size());
  const std::string id = dev.host.loops[0].id;
  // The fire: the chat's own turn; the light goes off, a write is refused, the next hop is set.
  dev.model.push(sp::call("more", R"({"name":"device_control","args":{"action":{"type":"lights","value":"off"}}})"));
  dev.model.push(sp::call("write_file", R"({"path":"x.md","content":"x"})"));
  dev.model.push(sp::call("schedule", R"({"op":"create","kind":"wakeup","when":"2026-11-17 13:30","text":"check the lights"})"));
  dev.model.push(sp::say("Lights are off. PELICAN noted."));
  const size_t before = dev.model.requests().size();
  const orch::FireOutcome o = dev.fire(id);
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_TRUE(o.answered);
  TEST_ASSERT_TRUE(dev.model.requests().size() > before);
  const std::string& body = dev.model.requests()[before].body;
  TEST_ASSERT_TRUE_MESSAGE(has(body, "PELICAN"), "the wake-up's request carries the chat's conversation");
  TEST_ASSERT_TRUE(has(body, "do what the owner asked for 12:30"));
  TEST_ASSERT_TRUE(has(body, "claude-sonnet-5-5"));   // the chat's own head
  TEST_ASSERT_EQUAL(1, (int)dev.ran.size());
  TEST_ASSERT_TRUE_MESSAGE(has(dev.ran[0], "device_control") && has(dev.ran[0], "off"), dev.ran[0].c_str());
  TEST_ASSERT_EQUAL(2, (int)dev.host.loops.size());   // the next hop
  TEST_ASSERT_TRUE_MESSAGE(has(dev.host.sidecarFile, "\"hops\":1"), dev.host.sidecarFile.c_str());
  // The reply, then (lane E2-Z6) the line that names the refused write.
  TEST_ASSERT_TRUE(std::find(dev.sent.begin(), dev.sent.end(), "web|Lights are off. PELICAN noted.") != dev.sent.end());
  TEST_ASSERT_EQUAL_STRING("web|Note: the file change in this reply did not go through", dev.sent.back().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, "changes to files are closed"), "the head reads why (lane E2-CCH2)");
  TEST_ASSERT_EQUAL(0, dev.fires);   // no isolated routine ran
  // The chain: a wake-up's turn at hop 1 or 2 sets its next; at hop 3, after outside content or from a
  // turn that is no wake-up's, none (the ruling's three hops without an attended message).
  JsonDocument d;
  deserializeJson(d, R"({"op":"create","kind":"wakeup","when":"2026-11-17 14:30","text":"again"})");
  sch::CallCtx ctx;
  ctx.origin = orch::notes::Origin::Unattended;
  ctx.hops = 2;
  TEST_ASSERT_TRUE(sch::call(dev.host, d.as<JsonObjectConst>(), ctx).success);
  for (uint8_t hops : {0, 3}) {
    ctx.hops = hops;
    TEST_ASSERT_FALSE(sch::call(dev.host, d.as<JsonObjectConst>(), ctx).success);
  }
  ctx.hops = 1;
  ctx.origin = orch::notes::Origin::Tainted;
  TEST_ASSERT_FALSE(sch::call(dev.host, d.as<JsonObjectConst>(), ctx).success);
}

// Lane E2-Z5 G50: engine 1 runs an owner's /remind as a model turn of class Reminder ("say it aloud",
// "turn the lights off"): it may speak and set the light, never a setting. Red before the lane: the
// owner's reminder sent its fixed text and could not speak.
void test_an_owner_reminder_speaks_and_a_setting_is_refused() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  const orch::ToolResult r =
      call(dev.host, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:30","text":"say out loud: call the vet"})", true);
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  dev.model.push(sp::call("more", R"({"name":"speak","args":{"text":"Time to call the vet."}})"));
  dev.model.push(sp::call("more", R"({"name":"skill_save","args":{"name":"x"}})"));
  dev.model.push(sp::call("schedule", R"({"op":"create","kind":"wakeup","when":"2026-11-17 13:30","text":"again"})"));
  dev.model.push(sp::say("Time to call the vet."));
  const orch::FireOutcome o = dev.fire(idIn(r));
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_TRUE(o.answered);
  TEST_ASSERT_EQUAL(1, (int)dev.ran.size());   // speak ran; the setting and the schedule were refused
  TEST_ASSERT_TRUE_MESSAGE(has(dev.ran[0], "speak"), dev.ran[0].c_str());
  TEST_ASSERT_EQUAL(1, (int)dev.host.loops.size());
  TEST_ASSERT_TRUE(std::find(dev.sent.begin(), dev.sent.end(), "web|Time to call the vet.") != dev.sent.end());
  TEST_ASSERT_EQUAL_STRING("web|Note: the memory change and the reminder change in this reply did not go through", dev.sent.back().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, "settings, skills and permissions are closed"), "the head reads why (lane E2-CCH2)");
  // A reminder whose turn did not answer still sends its stored text (never lost).
  const orch::ToolResult r2 =
      call(dev.host, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:40","text":"feed the cat"})", true);
  dev.model.push(sp::say(""));
  const orch::FireOutcome o2 = dev.fire(idIn(r2));
  TEST_ASSERT_TRUE(o2.answered);
  TEST_ASSERT_EQUAL_STRING("web|feed the cat", dev.sent.back().c_str());
}

// Lane E2-Z5 G13: with no card, engine 1 still runs routines (from internal flash). Engine 2's no-card tier
// is a capped store over flash (ruling 130 item 6: routine state at most 64 KB): a routine fires through it,
// its state and outbox live there, and a write that would pass the cap is refused whole.
void test_with_no_card_a_routine_runs_from_the_capped_flash_tier() {
  Device dev;
  dev.boot();
  Card flash;
  tx::CappedCard capped(flash, sch::kStateDir, 64 * 1024);
  tx::CardTxFiles flashFiles(capped, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore held{plain::heldFileOn(flashFiles, plain::heldPathFor("web"))};
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"name one prime"})");
  TEST_ASSERT_TRUE(r.success);
  plain::ScheduleBindingDeps d;
  d.held = &held;
  d.routineModel = "claude-haiku-5-5";
  const sch::FireBinding b = plain::fireBindingFor(*dev.binding, &flashFiles, d);
  dev.model.push(sp::say("11"));
  const orch::FireOutcome o = sch::fire(dev.host, orch::LoopFireRequest{idIn(r), std::string(), "web", std::string()}, b,
                                        dev.platform.nowEpoch());
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL_STRING("web|11", dev.sent.back().c_str());
  TEST_ASSERT_TRUE(has(flash.files["/mem/routines/" + idIn(r) + ".state"], "11"));
  TEST_ASSERT_EQUAL(0, (int)dev.card.files.count("/mem/routines/" + idIn(r) + ".state"));   // never the card
  // The cap: a file that would take the folder past 64 KB is refused whole; one that fits is kept.
  const std::string big(64 * 1024, 'x');
  TEST_ASSERT_FALSE(flashFiles.writeWhole("/mem/routines/big.state", big));
  TEST_ASSERT_EQUAL(0, (int)flash.files.count("/mem/routines/big.state"));
  TEST_ASSERT_TRUE(flashFiles.writeWhole("/mem/routines/small.state", std::string(1024, 'y')));
  TEST_ASSERT_TRUE(capped.used() <= 64 * 1024);
}

// E2-Z17 (B1): on the flash tier in quiet hours a routine's note is held in the flash outbox (nothing sent yet,
// the fire answered), and once they end it reaches the chat and its transcript exactly as from the card.
void test_on_the_flash_tier_a_quiet_hours_routine_note_reaches_the_chat_when_they_end() {
  Device dev;
  dev.boot();
  Card flash;
  tx::CappedCard capped(flash, sch::kStateDir, 64 * 1024);
  tx::CardTxFiles flashFiles(capped, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore held{plain::heldFileOn(flashFiles, plain::heldPathFor("web"))};
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"name one prime"})");
  TEST_ASSERT_TRUE(r.success);
  const uint64_t now = dev.platform.nowEpoch();
  plain::QuietHours q;
  q.endMinute = (uint16_t)(((now % 86400) / 60 + 1) % 1440);   // quiet hours end a minute from now
  TEST_ASSERT_TRUE(plain::inQuiet(q, now, 0));
  plain::ScheduleBindingDeps d;
  d.held = &held;
  d.quiet = q;
  d.routineModel = "claude-haiku-5-5";
  const sch::FireBinding b = plain::fireBindingFor(*dev.binding, &flashFiles, d);
  dev.model.push(sp::say("13"));
  const size_t sentBefore = dev.sent.size();
  const orch::FireOutcome o = sch::fire(dev.host, orch::LoopFireRequest{idIn(r), std::string(), "web", std::string()}, b, now);
  TEST_ASSERT_TRUE_MESSAGE(o.ok && o.answered, o.error.c_str());
  TEST_ASSERT_EQUAL(sentBefore, dev.sent.size());   // held for the end of quiet hours
  TEST_ASSERT_EQUAL(1, (int)held.notes().size());
  TEST_ASSERT_TRUE(has(flash.files[plain::heldPathFor("web")], "13"));   // the outbox is on flash
  // E2-Z21 (item 5): the note follows the quiet hours as they are now: still quiet, it stays; switched off, it goes
  // at once, before the end it was held for.
  TEST_ASSERT_FALSE(plain::drainHeld(held, dev.binding->ownerSink(), now + 1, 0, q, dev.binding->config().dayStartMin));
  TEST_ASSERT_EQUAL(sentBefore, dev.sent.size());
  plain::QuietHours off = q;
  off.respected = false;
  TEST_ASSERT_TRUE(plain::drainHeld(held, dev.binding->ownerSink(), now + 1, 0, off, dev.binding->config().dayStartMin));
  TEST_ASSERT_EQUAL_STRING("web|13", dev.sent.back().c_str());
  TEST_ASSERT_TRUE(has(dev.transcript(), "13"));
  TEST_ASSERT_EQUAL(0, (int)held.notes().size());
}

// Review of wave 2, item 1 (HIGH): an owner's reminder whose in-chat turn sent only a failure line was lost
// (that line counted as answered). Now only the model's own reply answers it; else its stored text goes.
void test_an_owner_reminder_whose_turn_fails_still_sends_its_text() {
  plain::Status ok = plain::Status::success();
  TEST_ASSERT_FALSE(sch::chatTurnOutcome(ok, false, kEpoch0).answered);   // a status line alone
  TEST_ASSERT_TRUE(sch::chatTurnOutcome(ok, true, kEpoch0).answered);
  const orch::FireOutcome busy =
      sch::chatTurnOutcome(plain::Status::fail(tx::Err::Busy, "plain::ChatBinding::turn.breaker"), false, kEpoch0);
  TEST_ASSERT_TRUE(busy.deferred && !busy.answered);
  Device dev;
  dev.wakeTools();
  dev.boot();
  const orch::ToolResult r =
      call(dev.host, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:30","text":"take the pills"})", true);
  TEST_ASSERT_TRUE(r.success);
  for (int i = 0; i < 4; ++i) dev.model.push(sp::httpError(500));
  const orch::FireOutcome o = dev.fire(idIn(r));
  TEST_ASSERT_TRUE(o.answered);
  TEST_ASSERT_EQUAL_STRING("web|take the pills", dev.sent.back().c_str());
  // The device's turn reports the model's own reply, not the parts it sent (source pin: device-only code).
  std::string src;
  if (FILE* fp = std::fopen("src/agent/orchestrator_plain.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  TEST_ASSERT_TRUE(has(src, "return sch::chatTurnOutcome(st, replied, (uint64_t)time(nullptr));"));
  TEST_ASSERT_TRUE(has(src, "if (replied) *replied = out.delivered && !out.text.empty();"));
  TEST_ASSERT_TRUE(has(src, "fb.quiet = plain::inQuiet(quietNow(), now, tzNow());"));
  TEST_ASSERT_TRUE(has(src, "if (fb.quiet) fb.quietLeftS = (uint32_t)(plain::quietEndAfter(quietNow(), now, tzNow()) - now);"));
  // Item 9: an isolated routine or wake-up fire sets the scheduled-turn flag the registry's rails read.
  TEST_ASSERT_TRUE(has(src, "routineTurn(kind, true, chatId);   // review of wave 2: the registry's rails see a turn nobody writes"));
}

// Review of wave 2, item 2, and E2-Z17 (B1): in quiet hours a wake-up waits for their end (not counted, no
// request, nothing sent), then runs as its chat's turn; with no in-chat turn it runs isolated and its note waits
// in the outbox. An owner's reminder sends its stored text.
void test_in_quiet_hours_a_wakeup_waits_for_its_chat_and_a_reminder_sends_its_text() {
  Device dev;
  dev.wakeTools();
  dev.quiet = true;
  dev.boot();
  const orch::ToolResult w = call(dev.host, R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:30","text":"check the lights"})");
  TEST_ASSERT_TRUE(w.success);
  dev.model.push(sp::say("All dark."));
  const size_t sentBefore = dev.sent.size();
  sch::FireBinding qb = dev.fireBinding();
  qb.quietLeftS = 4 * 3600;
  orch::FireOutcome o = sch::fire(dev.host, orch::LoopFireRequest{idIn(w), std::string(), "web", std::string()}, qb,
                                  dev.platform.nowEpoch());
  TEST_ASSERT_TRUE(o.deferred);
  TEST_ASSERT_FALSE(o.answered);
  // E2-Z21 (item 5): it looks again within kWakeupRetrySec, never only at the end it saw first, so an end moved
  // earlier or quiet hours switched off meanwhile let it run then (red before: the retry was the 4 h left).
  TEST_ASSERT_EQUAL_UINT32(orch::kWakeupRetrySec, o.retryAfterSec);
  qb.quietLeftS = 120;   // ending sooner than that: the retry is the end
  o = sch::fire(dev.host, orch::LoopFireRequest{idIn(w), std::string(), "web", std::string()}, qb, dev.platform.nowEpoch());
  TEST_ASSERT_EQUAL_UINT32(120, o.retryAfterSec);
  TEST_ASSERT_EQUAL(0, dev.fires);
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  TEST_ASSERT_EQUAL(sentBefore, dev.sent.size());
  dev.quiet = false;   // quiet hours have ended: the wake-up is the chat's turn and its reply reaches the chat
  o = dev.fire(idIn(w));
  TEST_ASSERT_TRUE_MESSAGE(o.answered, o.error.c_str());
  TEST_ASSERT_EQUAL(0, dev.fires);   // not the isolated run
  TEST_ASSERT_EQUAL_STRING("web|All dark.", dev.sent.back().c_str());
  // No in-chat turn (the chat could not start): isolated, its note held for the end of quiet hours.
  dev.quiet = true;
  const orch::ToolResult w2 = call(dev.host, R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:35","text":"check the door"})");
  dev.model.push(sp::say("Locked."));
  dev.chatTurns = false;
  o = dev.fire(idIn(w2));
  dev.chatTurns = true;
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  TEST_ASSERT_EQUAL(1, dev.fires);
  const orch::ToolResult r =
      call(dev.host, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:40","text":"feed the cat"})", true);
  const size_t reqs = dev.model.requests().size();
  TEST_ASSERT_TRUE(dev.fire(idIn(r)).answered);
  TEST_ASSERT_EQUAL(reqs, dev.model.requests().size());   // no model turn for it
  TEST_ASSERT_EQUAL_STRING("web|feed the cat", dev.sent.back().c_str());
}

// Review of wave 2, item 3: the chat's breaker counts and holds a wake-up's turn (no person's message started
// it); the fire is deferred, nothing is sent and no request goes out.
void test_a_paused_breaker_holds_a_wakeup_turn() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  dev.binding->breaker().spent(false, 1000000000ull, dev.ms);   // an hour of unattended spend past any cap
  const orch::ToolResult w = call(dev.host, R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:30","text":"check the lights"})");
  dev.model.push(sp::say("unused"));
  const orch::FireOutcome o = dev.fire(idIn(w));
  TEST_ASSERT_TRUE(o.deferred);
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  TEST_ASSERT_TRUE(dev.binding->breaker().why(dev.ms) == orch::BreakerTrip::SpendRate);
}

// Lane E2-FIX610: one pass of the loops tick over the table, by its own functions (src/agent/loops_subsystem.cpp
// checkDue and nimbusd hosted_loops.h tick: the due entry with the oldest slot, claimed, fired; a deferred fire gives its
// claim back and comes again after retryAfterSec; a one-shot that fired is gone). Returns the entry whose turn ran.
std::string tickOnce(Device& dev, orch::DeviceCounters& dc) {
  const orch::LoopCaps caps;
  const uint64_t now = dev.platform.nowEpoch();
  std::vector<orch::LoopRecord>& t = dev.host.loops;
  orch::rollDeviceDayIfNeeded(dc, caps, (uint32_t)(now / 86400), now, true);
  orch::LoopRecord* due = nullptr;
  for (orch::LoopRecord& l : t)
    if (orch::evaluate(l, dc, caps, now, true, true) == orch::FireDecision::Fire && (!due || l.nextRun < due->nextRun)) due = &l;
  if (!due) return std::string();
  const std::string id = due->id;
  const orch::FireClaim before = orch::claimSnapshot(*due, dc);
  orch::claimFire(*due, dc, now, dev.host.nextRun(*due, now));
  const orch::FireOutcome o = dev.fire(id);
  auto it = t.begin();
  while (it != t.end() && it->id != id) ++it;
  TEST_ASSERT_TRUE(it != t.end());
  if (!orch::fireWasAttempted(o)) {
    orch::undoClaim(*it, dc, before);
    it->nextRun = now + o.retryAfterSec;
    return std::string();
  }
  TEST_ASSERT_TRUE_MESSAGE(o.ok, o.error.c_str());
  if (orch::onceAfterFire(*it, o) == orch::OnceAfterFire::Retire) t.erase(it);
  return id;
}

// The ticks (one each 20 s) until `untilMs`: which entry's turn ran, and when.
std::vector<std::pair<std::string, uint32_t>> ticksUntil(Device& dev, uint32_t untilMs) {
  orch::DeviceCounters dc;
  std::vector<std::pair<std::string, uint32_t>> ran;
  for (; dev.ms < untilMs; dev.ms += 20000) {
    const uint32_t at = dev.ms;
    const std::string id = tickOnce(dev, dc);
    if (!id.empty()) ran.push_back({id, at});
    if (at > 61 * 60000u) TEST_ASSERT_TRUE_MESSAGE(dev.binding->breaker().why(dev.ms) == orch::BreakerTrip::None, "paused again");
  }
  return ran;
}

// Follow-ups held through a long pause are kept. When it ends each goes at its own next try (every five minutes), one a
// tick, so never two at once, and all of them never so many that the chat pauses again (the window starts as full as a
// release may leave it); an owner's reminder due meanwhile goes at once as its text.
void test_fix610_held_follow_ups_go_one_by_one_after_the_pause_and_none_is_lost() {
  Device dev;
  dev.wakeTools();
  dev.boot();
  const uint64_t cap = dev.binding->breaker().spendCap();
  for (int i = 0; i < orch::kTurnRateReleaseTurns; ++i) {   // the window as full as a release leaves it
    TEST_ASSERT_TRUE(dev.binding->breaker().admit(false, dev.ms).run);
  }
  dev.binding->breaker().spent(false, cap + 1, dev.ms);
  std::vector<std::string> made;
  for (const char* at : {"12:05", "12:03", "12:09"}) {
    const orch::ToolResult w =
        call(dev.host, std::string(R"({"op":"create","kind":"wakeup","when":"2026-11-17 )") + at + R"(","text":"look again"})");
    TEST_ASSERT_TRUE_MESSAGE(w.success, w.error.c_str());
    made.push_back(idIn(w));
    dev.model.push(sp::say("Looked."));
  }
  const orch::ToolResult r =
      call(dev.host, R"({"op":"create","kind":"reminder","when":"2026-11-17 12:20","text":"water the plants"})", /*owner=*/true);
  TEST_ASSERT_TRUE_MESSAGE(r.success, r.error.c_str());
  const std::string reminder = idIn(r);
  TEST_ASSERT_EQUAL(4, (int)dev.host.loops.size());
  std::vector<std::pair<std::string, uint32_t>> ran = ticksUntil(dev, 90 * 60000u);
  TEST_ASSERT_EQUAL(4, (int)ran.size());
  TEST_ASSERT_EQUAL(0, (int)dev.host.loops.size());
  TEST_ASSERT_EQUAL_STRING(reminder.c_str(), ran[0].first.c_str());
  TEST_ASSERT_TRUE_MESSAGE(ran[0].second >= 20 * 60000u && ran[0].second < 21 * 60000u, "the reminder waited");
  std::set<std::string> ids;
  for (size_t i = 1; i < ran.size(); ++i) {
    char msg[80];
    std::snprintf(msg, sizeof msg, "follow-up %u ran at %u s", (unsigned)i, (unsigned)(ran[i].second / 1000));
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(ran[i].second >= 60 * 60000u && ran[i].second < 67 * 60000u, msg);
    TEST_ASSERT_TRUE_MESSAGE(ran[i].second - ran[i - 1].second >= 20000, msg);
    ids.insert(ran[i].first);
  }
  TEST_ASSERT_TRUE_MESSAGE(ids == std::set<std::string>(made.begin(), made.end()), "each of them once");
  int lines = 0;
  for (const std::string& s : dev.sent) lines += has(s, "are paused for about") ? 1 : 0;
  TEST_ASSERT_EQUAL(1, lines);
  TEST_ASSERT_EQUAL(3, (int)dev.model.requests().size());
}

// Review of wave 2, item 4: the flash tier is for a device with no card at boot. A fitted card that is lost
// or latched gives no tier: the routine waits as "no card" and its state's outside marks are left as they were.
void test_a_lost_card_defers_the_routine_and_keeps_its_marks() {
  Card flashCard;
  tx::CardTxFiles flash(flashCard, tx::kCardWriteInternalFloor, sch::kStateDir);
  Device dev;
  TEST_ASSERT_TRUE(sch::routineTier(true, false, dev.routineFiles, flash) == &dev.routineFiles);
  TEST_ASSERT_TRUE(sch::routineTier(false, true, dev.routineFiles, flash) == &flash);
  TEST_ASSERT_TRUE(sch::routineTier(false, false, dev.routineFiles, flash) == nullptr);
  dev.boot();
  const orch::ToolResult r = call(dev.host, R"({"op":"create","kind":"routine","every":"daily 12:00","text":"name one prime"})");
  TEST_ASSERT_TRUE(r.success);
  const std::string side = dev.host.sidecarFile;
  plain::ScheduleBindingDeps d;
  d.held = &dev.held;
  const sch::FireBinding b =
      plain::fireBindingFor(*dev.binding, sch::routineTier(false, false, dev.routineFiles, flash), d);
  const orch::FireOutcome o = sch::fire(dev.host, orch::LoopFireRequest{idIn(r), std::string(), "web", std::string()}, b,
                                        dev.platform.nowEpoch());
  TEST_ASSERT_TRUE(o.deferred);
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  TEST_ASSERT_EQUAL_STRING(side.c_str(), dev.host.sidecarFile.c_str());   // marks untouched
  TEST_ASSERT_TRUE(flashCard.files.empty());
  // The device picks its tier through this one rule (source pin: device-only code).
  std::string src;
  if (FILE* fp = std::fopen("src/agent/tx_store_device.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  // E2-Z15 item 12 (ruling 133): a card held from boot counts as no card for that boot; a card lost or latched
  // after it answered still defers (flashThisBoot is noCardAtBoot or a card held until restart, nothing else).
  TEST_ASSERT_TRUE(has(src, "sch::routineTier(cardUsable(), flashThisBoot(), cardRoutineFiles(), flashRoutineFiles())"));
  TEST_ASSERT_TRUE(has(src, "bool flashThisBoot() { return noCardAtBoot() || cardHeldFromBoot(); }"));
}

// Review of wave 2, item 5: notes a no-card boot held on the flash tier still go once a card is usable: the
// outbox on flash loads and drains through the chat's sink, and the device loads both tiers' outboxes.
void test_flash_outbox_notes_go_once_the_card_is_back() {
  Card flashCard;
  tx::CardTxFiles flash(flashCard, tx::kCardWriteInternalFloor, sch::kStateDir);
  {
    plain::HeldStore st(plain::heldFileOn(flash, plain::heldPathFor("web")));
    plain::HeldNote n;
    n.id = "lp000001-1";
    n.routine = "lp000001";
    n.name = "brief";
    n.chatId = "web";
    n.at = kEpoch0;
    n.expires = kEpoch0 + 3600;
    n.text = "held over the night";
    n.state = plain::HeldState::Ready;
    TEST_ASSERT_TRUE(st.put(n).ok());
  }
  Device dev;
  dev.boot();
  plain::HeldStore again(plain::heldFileOn(flash, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(again.load().ok());
  plain::QuietHours awake;
  awake.respected = false;
  TEST_ASSERT_TRUE(plain::drainHeld(again, dev.binding->ownerSink(), kEpoch0 + 60, 0, awake, plain::kDayStartDefaultMin));
  TEST_ASSERT_EQUAL_STRING("web|held over the night", dev.sent.back().c_str());
  std::string src;
  if (FILE* fp = std::fopen("src/agent/orchestrator_plain.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  TEST_ASSERT_TRUE(has(src, "if (txdev::cardUsable()) (void)loadOutboxesOn(txdev::flashRoutineFiles(), false);"));
}

// E2-Z17 (G102, ruling 130 item 14): a routine note held through quiet hours for 3 h or longer gets engine 1's
// staleness check before it goes: an empty answer drops it (nothing sent), an answer replaces its text; a note
// held a short time, or a check that could not run, goes as stored.
void test_a_long_held_note_is_rechecked_dropped_or_rewritten() {
  auto heldNote = [](const char* id, const char* text) {
    plain::HeldNote n;
    n.id = id;
    n.routine = "lp000001";
    n.name = "brief";
    n.chatId = "web";
    n.at = kEpoch0;
    n.expires = kEpoch0 + 12 * 3600;
    n.text = text;
    n.state = plain::HeldState::Ready;
    return n;
  };
  Device dev;
  int asked = 0;
  dev.boot();
  plain::QuietHours awake;
  awake.respected = false;
  Card c;
  tx::CardTxFiles f(c, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore st(plain::heldFileOn(f, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(st.put(heldNote("lp000001-1", "the trains are delayed until 7")).ok());
  plain::OwnerSink sink = dev.binding->ownerSink();
  sink.recheck = [&](const std::string& note, std::string& text) {
    ++asked;
    if (note.find("delayed") != std::string::npos) return plain::OwnerSink::Recheck::Drop;
    text = "Noticed at 3: the boiler needs a check.";
    return plain::OwnerSink::Recheck::Rewrite;
  };
  const size_t sent0 = dev.sent.size();
  TEST_ASSERT_TRUE(plain::drainHeld(st, sink, kEpoch0 + 4 * 3600, 0, awake, plain::kDayStartDefaultMin));
  TEST_ASSERT_EQUAL(1, asked);
  TEST_ASSERT_EQUAL((int)sent0, (int)dev.sent.size());   // dropped: nothing sent
  TEST_ASSERT_EQUAL(0, (int)st.notes().size());
  TEST_ASSERT_TRUE(st.put(heldNote("lp000001-2", "boiler")).ok());
  TEST_ASSERT_TRUE(plain::drainHeld(st, sink, kEpoch0 + 4 * 3600, 0, awake, plain::kDayStartDefaultMin));
  TEST_ASSERT_EQUAL(2, asked);
  TEST_ASSERT_EQUAL_STRING("web|Noticed at 3: the boiler needs a check.", dev.sent.back().c_str());
  TEST_ASSERT_TRUE(st.put(heldNote("lp000001-3", "short hold")).ok());
  TEST_ASSERT_TRUE(plain::drainHeld(st, sink, kEpoch0 + 60, 0, awake, plain::kDayStartDefaultMin));
  TEST_ASSERT_EQUAL(2, asked);   // held a minute: no check
  TEST_ASSERT_EQUAL_STRING("web|short hold", dev.sent.back().c_str());
}

// Review of wave 4 (items 5 to 8): the re-check is a paid request: it runs at most once per held note and its
// result is stored with the note, so a delivery that keeps failing never asks again; a refusal, a cut or a
// whitespace-only answer never drops or blanks a note (it goes as stored); only an empty answer at a normal end
// of turn drops it; and the check is given the note with the time it was noticed.
namespace {
plain::HeldNote longHeld(const char* id, const char* text) {
  plain::HeldNote n;
  n.id = id;
  n.routine = "lp000001";
  n.name = "brief";
  n.chatId = "web";
  n.at = kEpoch0;
  n.expires = kEpoch0 + 12 * 3600;
  n.text = text;
  n.state = plain::HeldState::Ready;
  return n;
}
}  // namespace

void test_item5_a_failing_send_never_asks_the_recheck_again() {
  Card c;
  tx::CardTxFiles f(c, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore st(plain::heldFileOn(f, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(st.put(longHeld("lp000001-1", "the boiler")).ok());
  int asked = 0, tries = 0;
  plain::OwnerSink sink;
  sink.chatKey = sink.chatId = "web";
  sink.deliver = [&](const plain::DeliverInput&, plain::DeliverOutcome&) {
    ++tries;
    return plain::Status::fail(tx::Err::Io, "test.send");   // the channel keeps refusing
  };
  sink.append = [](const std::string&, uint64_t) { return plain::Status::success(); };
  sink.recheck = [&](const std::string&, std::string& text) {
    ++asked;
    text = "Noticed at 12:00: the boiler.";
    return plain::OwnerSink::Recheck::Rewrite;
  };
  for (int i = 0; i < 3; ++i)
    TEST_ASSERT_FALSE(plain::deliverHeld(st, sink, "lp000001-1", kEpoch0 + 4 * 3600 + i * 30, 0, plain::kDayStartDefaultMin).ok());
  TEST_ASSERT_EQUAL(3, tries);
  TEST_ASSERT_EQUAL(1, asked);
  // Stored with the note: a restart (a reload of the outbox) does not ask again either.
  plain::HeldStore again(plain::heldFileOn(f, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(again.load().ok());
  TEST_ASSERT_TRUE(again.find("lp000001-1") && again.find("lp000001-1")->rechecked);
  TEST_ASSERT_EQUAL_STRING("Noticed at 12:00: the boiler.", again.find("lp000001-1")->text.c_str());
  (void)plain::deliverHeld(again, sink, "lp000001-1", kEpoch0 + 5 * 3600, 0, plain::kDayStartDefaultMin);
  TEST_ASSERT_EQUAL(1, asked);
}

void test_item6_a_whitespace_answer_never_blanks_the_note() {
  using R = plain::OwnerSink::Recheck;
  TEST_ASSERT_TRUE(plain::recheckVerdict(true, true, " \n\t") == R::AsStored);
  TEST_ASSERT_TRUE(plain::recheckVerdict(true, true, "") == R::Drop);   // the one well-formed "nothing to send"
  TEST_ASSERT_TRUE(plain::recheckVerdict(true, true, "Still due.") == R::Rewrite);
  Device dev;
  dev.boot();
  Card c;
  tx::CardTxFiles f(c, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore st(plain::heldFileOn(f, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(st.put(longHeld("lp000001-2", "water the plants")).ok());
  plain::OwnerSink sink = dev.binding->ownerSink();
  sink.recheck = [](const std::string&, std::string& text) {
    text = "\n";   // a sink that says Rewrite with a blank text: the note still goes as stored
    return plain::OwnerSink::Recheck::Rewrite;
  };
  TEST_ASSERT_TRUE(plain::deliverHeld(st, sink, "lp000001-2", kEpoch0 + 4 * 3600, 0, plain::kDayStartDefaultMin).ok());
  TEST_ASSERT_EQUAL_STRING("web|water the plants", dev.sent.back().c_str());
}

void test_item7_a_refused_or_cut_recheck_keeps_the_note() {
  using R = plain::OwnerSink::Recheck;
  TEST_ASSERT_TRUE(plain::recheckVerdict(true, false, "") == R::AsStored);    // a refusal, a tool or max-tokens stop
  TEST_ASSERT_TRUE(plain::recheckVerdict(true, false, "Half a sen") == R::AsStored);
  TEST_ASSERT_TRUE(plain::recheckVerdict(false, true, "") == R::AsStored);    // an error
  // The device decides through it (source pin: device-only code).
  std::string src;
  if (FILE* fp = std::fopen("src/agent/orchestrator_plain.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  TEST_ASSERT_TRUE(has(src, "ex.step.stop == plain::StopReason::EndTurn"));
  TEST_ASSERT_TRUE(has(src, "return plain::recheckVerdict(answered, endTurn, ex.step.text);"));
}

void test_item8_the_recheck_sees_when_the_note_was_noticed() {
  Card c;
  tx::CardTxFiles f(c, tx::kCardWriteInternalFloor, sch::kStateDir);
  plain::HeldStore st(plain::heldFileOn(f, plain::heldPathFor("web")));
  TEST_ASSERT_TRUE(st.put(longHeld("lp000001-3", "the boiler")).ok());
  std::string seen;
  plain::OwnerSink sink;
  sink.chatKey = sink.chatId = "web";
  sink.deliver = [](const plain::DeliverInput&, plain::DeliverOutcome& o) {
    o.sent = o.replyDone = true;
    return plain::Status::success();
  };
  sink.append = [](const std::string&, uint64_t) { return plain::Status::success(); };
  sink.recheck = [&](const std::string& note, std::string&) {
    seen = note;
    return plain::OwnerSink::Recheck::AsStored;
  };
  TEST_ASSERT_TRUE(plain::deliverHeld(st, sink, "lp000001-3", kEpoch0 + 4 * 3600, 60, plain::kDayStartDefaultMin).ok());
  const std::string want = plain::routineNoteText("brief", kEpoch0, 60, plain::kDayStartDefaultMin, "the boiler");
  TEST_ASSERT_EQUAL_STRING(want.c_str(), seen.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(seen, "13:00"), seen.c_str());   // 12:00 UTC at +60 min
}

// Lane E2-Z28 (board session 10): a fire log line read "parts=4294967293": the fire took the binding's part count
// before it, a wake-up's chat turn restarted that count, and the difference went below zero. The fire's parts are
// the count since the turn's restart then, else the growth; never negative.
void test_a_fires_parts_never_underflow() {
  TEST_ASSERT_EQUAL_UINT32(0u, sch::fireParts(true, 3, 0));     // the board's case: 0 - 3
  TEST_ASSERT_EQUAL_UINT32(2u, sch::fireParts(true, 3, 2));     // the turn's own two parts
  TEST_ASSERT_EQUAL_UINT32(1u, sch::fireParts(false, 3, 4));    // a routine note through the sink
  TEST_ASSERT_EQUAL_UINT32(0u, sch::fireParts(false, 3, 3));
  std::string src;
  if (FILE* fp = std::fopen("src/agent/orchestrator_plain.cpp", "rb")) {
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof buf, fp)) > 0) src.append(buf, n);
    std::fclose(fp);
  }
  TEST_ASSERT_TRUE(has(src, "sch::fireParts(s_fireChatTurnRan, parts0, b->sentParts())"));
}

// Lane E2-Z28 (board session 10): "Hop 1, Hop 2, Hop 3. I couldn't schedule hop 4". Engine 1's rule (engine.cpp
// wakeHops_: +1 at each wake-up fire, reset by the owner's message; kMaxWakeHops 3 closes schedule at hops >= 3):
// the first three wake-up fires since the owner wrote may run, the first two may set the next, and the third may
// set none, so the fourth hop is refused. Engine 2 counted the same; it now also restarts a chain after the
// owner's message, as engine 1 does.
void test_wakeup_hops_match_engine_1_and_restart_after_the_owner_writes() {
  MemHost h;
  auto make = [&](uint8_t fromHops) {
    JsonDocument d;
    deserializeJson(d, R"({"op":"create","kind":"wakeup","when":"2026-11-17 12:30","text":"next hop"})");
    sch::CallCtx ctx;
    ctx.origin = fromHops ? orch::notes::Origin::Unattended : orch::notes::Origin::Attended;
    ctx.hops = fromHops;
    ctx.chatId = "web";
    return sch::call(h, d.as<JsonObjectConst>(), ctx);
  };
  uint8_t seen = 0;
  sch::FireBinding b;
  b.inChat = [&](const sch::ChatFire& f) {
    seen = f.hops;
    orch::FireOutcome o;
    o.ok = o.answered = true;
    return o;
  };
  auto fireLast = [&]() {
    (void)sch::fire(h, orch::LoopFireRequest{h.loops.back().id, std::string(), "web", std::string()}, b, h.now);
    return seen;
  };
  TEST_ASSERT_TRUE(make(0).success);          // the owner sets it in chat
  TEST_ASSERT_EQUAL(1, fireLast());           // hop 1
  TEST_ASSERT_TRUE(make(1).success);          // hop 1's turn sets hop 2
  TEST_ASSERT_EQUAL(2, fireLast());
  TEST_ASSERT_TRUE(make(2).success);          // hop 2's turn sets hop 3
  TEST_ASSERT_EQUAL(3, fireLast());
  TEST_ASSERT_FALSE(make(3).success);         // hop 3's turn may not set hop 4
  orch::UnattendedFacts f;
  f.cls = orch::TurnClass::Wakeup;
  f.hops = 3;
  TEST_ASSERT_FALSE(orch::unattendedGranted(f, orch::ToolUse::Schedule));
  f.hops = 2;
  TEST_ASSERT_TRUE(orch::unattendedGranted(f, orch::ToolUse::Schedule));
  // The owner writes after hop 2 was set: its fire is hop 1 again (engine 1's noteWrote).
  h.now += 60;
  TEST_ASSERT_TRUE(make(1).success);
  h.now += 60;
  b.ownerWroteAt = h.now;
  TEST_ASSERT_EQUAL(1, fireLast());
}

#include "shown_once_tests.h"   // lane E2-SML2: every message nobody asked for is shown once in its chat

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_due_reminder_sends_exactly_its_text_and_makes_no_provider_request);
  RUN_TEST(test_counter_a_routine_fire_makes_one_request_on_the_small_model);
  RUN_TEST(test_a_fires_requests_count_as_they_are_billed);
  RUN_TEST(test_a_routine_on_a_dead_link_reaches_the_daily_cap);
  RUN_TEST(test_lost_requests_are_money_and_no_tokens_of_the_routine);
  marked::run();
  RUN_TEST(test_a_limit_crossed_in_a_fire_stops_it_and_the_owner_reads_which_and_why);
  RUN_TEST(test_a_run_that_worked_and_lost_its_provider_is_not_skipped);
  RUN_TEST(test_a_run_whose_answer_is_too_long_has_failed);
  RUN_TEST(test_a_run_a_limit_cut_is_kept_as_skipped);
  RUN_TEST(test_e2say1_both_hosts_hold_an_entry_alike);
  RUN_TEST(test_a_limit_and_a_stop_of_the_routines_own_on_one_request_are_one_message);
  RUN_TEST(test_a_routines_name_stands_as_plain_words_in_the_owners_line);
  RUN_TEST(test_an_engine_one_record_fires_on_engine_2_and_loops_json_is_byte_identical);
  RUN_TEST(test_an_update_changes_the_named_record_and_no_other);
  RUN_TEST(test_remind_makes_the_owners_record_approved_even_with_ask_first);
  RUN_TEST(test_with_no_outbox_a_routine_is_skipped_and_a_reminder_still_goes);
  RUN_TEST(test_a_wakeup_runs_its_text_once_under_the_wakeup_row);
  RUN_TEST(test_a_wakeup_runs_in_its_chat_with_the_light_and_its_next_hop);
  RUN_TEST(test_an_owner_reminder_speaks_and_a_setting_is_refused);
  RUN_TEST(test_with_no_card_a_routine_runs_from_the_capped_flash_tier);
  RUN_TEST(test_on_the_flash_tier_a_quiet_hours_routine_note_reaches_the_chat_when_they_end);
  RUN_TEST(test_an_owner_reminder_whose_turn_fails_still_sends_its_text);
  RUN_TEST(test_in_quiet_hours_a_wakeup_waits_for_its_chat_and_a_reminder_sends_its_text);
  RUN_TEST(test_a_paused_breaker_holds_a_wakeup_turn);
  RUN_TEST(test_fix610_held_follow_ups_go_one_by_one_after_the_pause_and_none_is_lost);
  RUN_TEST(test_a_lost_card_defers_the_routine_and_keeps_its_marks);
  RUN_TEST(test_flash_outbox_notes_go_once_the_card_is_back);
  RUN_TEST(test_a_long_held_note_is_rechecked_dropped_or_rewritten);
  RUN_TEST(test_a_fires_parts_never_underflow);
  RUN_TEST(test_wakeup_hops_match_engine_1_and_restart_after_the_owner_writes);
  RUN_TEST(test_item5_a_failing_send_never_asks_the_recheck_again);
  RUN_TEST(test_item6_a_whitespace_answer_never_blanks_the_note);
  RUN_TEST(test_item7_a_refused_or_cut_recheck_keeps_the_note);
  RUN_TEST(test_item8_the_recheck_sees_when_the_note_was_noticed);
  RUN_TEST(test_sml2_every_message_nobody_asked_for_is_shown_once_in_every_chat);
  RUN_TEST(test_sml2_a_restart_between_the_send_and_the_append_shows_the_note_once);
  RUN_TEST(test_sml2_the_row_is_the_text_as_it_left_and_reaches_no_model);
  RUN_TEST(test_sml2_a_withheld_note_finished_later_gets_no_row);
  RUN_TEST(test_sml2_a_removed_chats_outbox_is_emptied);
  RUN_TEST(test_sml2_the_device_writes_one_row_a_message);
  return UNITY_END();
}
