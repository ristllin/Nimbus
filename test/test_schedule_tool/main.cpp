// Engine 2's schedule tool, the loops2 sidecar and the fires (schedule_tool.h, lane RB-U1b; PRD
// sections 4 and 6).
//
// Class rules proven here, each over a generated class rather than one instance:
//   - loops.json stays v5.1.1's bytes: a v5.1.1 file round-trips byte for byte, every record the
//     tool writes carries exactly v5.1.1's fields, and the new fields live only in loops2.json;
//   - the sidecar round-trips; an orphan entry is ignored and dropped on the next write; an id with
//     no entry is an old record (default tools, no paths);
//   - write order: create and update write the sidecar first, delete loops.json first; a refused
//     write changes nothing that reads wrong;
//   - a reminder's fire delivers its text byte for byte with zero provider requests;
//   - the lifecycle (create, list, move to 08:15, one record, cancel) over 10 seeds: an update
//     changes only the named id and every other record stays byte-identical;
//   - the state file survives a cut at every step of its write;
//   - nothing the owner sent is cut: a text over 2,048 B is refused with the limit named;
//   - a turn no person started may list and set a reminder, nothing else;
//   - a routine fire runs with the routine's own ceiling, and a fire after outside content opens
//     the next one tainted while that output is in the state.
#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <map>
#include <new>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../test_unattended/rig.h"
#include "nimbus/harness/plain/chat_commands.h"   // /remind's plan (lane E2-COPYB)
#include "nimbus/harness/plain/request.h"   // toolDecl("schedule")
#include "nimbus/harness/schedule_fire.h"
#include "nimbus/orch/owner_prefs.h"        // standingBlocksFire (E2-SAY1)
#include "nimbus/orch/schedule_tool.h"
#include "nimbus/orch/self_wakeup.h"        // kQuietHoursStart (E2-SAY1)
#include "nimbus/orch/unattended_policy.h"  // the policy table (E2-SAY1)
#include "nimbus/utf8.h"

using namespace nimbus::orch;
namespace sch = nimbus::orch::schedule;
using Rig = ut::Rig;

void setUp() {}
void tearDown() {}

namespace {

constexpr uint64_t kNow = ut::kNoon;   // 2026-11-17 12:00 UTC, Tuesday (offset 0 in these tests)

bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

// The device's table and its two files, in memory, at UTC.
struct MemHost : sch::Host {
  std::vector<LoopRecord> loops;
  std::string loopsFile, sidecarFile;
  bool refuseLoops = false, refuseSidecar = false;
  std::vector<std::string> writes;   // "loops" | "loops2", in order
  sch::Clock clk{true, kNow};
  bool ask = false;
  int maxN = kLoopMaxCount;
  uint32_t ids = 0;
  std::set<std::string> reservedIds;
  std::vector<std::string> forgotten;
  std::vector<std::string> told;   // E2-PAR1: the records the owner was told wait for him ("<id> <name>")
  bool inTable = false;

  void withTable(const std::function<void(std::vector<LoopRecord>&)>& fn) override {
    struct In {
      bool& on;
      explicit In(bool& b) : on(b) { on = true; }
      ~In() { on = false; }
    } in(inTable);
    fn(loops);
  }
  void waitsForOwner(const LoopRecord& l) override {
    TEST_ASSERT_FALSE_MESSAGE(inTable, "told inside the table's lock");
    told.push_back(l.id + ' ' + l.name);
  }
  bool saveLoops(const std::vector<LoopRecord>& v) override {
    writes.push_back("loops");
    if (refuseLoops) return false;
    loopsFile = dumpLoops(v);
    return true;
  }
  bool throwOnRead = false;   // a refused allocation inside the call
  bool readSidecar(std::string& out) override {
    if (throwOnRead) throw std::bad_alloc();
    out = sidecarFile;
    return true;
  }
  bool writeSidecar(const std::string& json) override {
    writes.push_back("loops2");
    if (refuseSidecar) return false;
    sidecarFile = json;
    return true;
  }
  sch::Clock clock() override { return clk; }
  bool localToEpoch(const CivilTime& c, uint64_t& out) override {
    out = (uint64_t)daysFromCivil(c.year, (unsigned)c.month, (unsigned)c.day) * 86400ull + c.hour * 3600ull +
          c.min * 60ull + (uint64_t)c.sec;
    return true;
  }
  CivilTime epochToLocal(uint64_t e) override {
    CivilTime c = civilFromDays((uint32_t)(e / 86400ull));
    c.hour = (int)(e % 86400ull / 3600ull);
    c.min = (int)(e % 3600ull / 60ull);
    c.sec = (int)(e % 60ull);
    return c;
  }
  uint64_t nextRun(const LoopRecord& l, uint64_t now) override {
    if (l.sched.kind == SchedKind::Interval || l.sched.kind == SchedKind::Once) return nextIntervalEpoch(l.sched, now);
    uint64_t e = 0;
    localToEpoch(nextWallClockLocal(l.sched, epochToLocal(now)), e);
    return e;
  }
  std::string newId(const std::vector<LoopRecord>&) override {
    char b[10];
    snprintf(b, sizeof b, "lp%06x", (unsigned)(++ids * 0x1f3u & 0xFFFFFFu));
    return b;
  }
  bool askFirst() override { return ask; }
  bool reserved(const std::string& id) override { return reservedIds.count(id) > 0; }
  int maxCount() override { return maxN; }
  void forgetState(const std::string& id) override { forgotten.push_back(id); }
  sch::HostRules known;   // E2-SAY1: what the host does with a due entry
  sch::HostRules rules() override {
    TEST_ASSERT_FALSE_MESSAGE(inTable, "the rules are read inside the table's lock");
    return known;
  }

  std::vector<sch::Extra> extras() const {
    std::vector<sch::Extra> e;
    sch::loadSidecar(sidecarFile, e);
    return e;
  }
  const LoopRecord* find(const std::string& id) const {
    for (const auto& l : loops)
      if (l.id == id) return &l;
    return nullptr;
  }
};

ToolResult run(MemHost& h, const std::string& argsJson, notes::Origin o = notes::Origin::Attended,
               const std::string& chat = "1001") {
  JsonDocument d;
  deserializeJson(d, argsJson);
  sch::CallCtx ctx;
  ctx.origin = o;
  ctx.chatId = chat;
  return sch::call(h, d.as<JsonObjectConst>(), ctx);
}

// The id a create's result names (the first "lp" word).
std::string idIn(const ToolResult& r) {
  const size_t at = r.output.find("lp");
  return at == std::string::npos ? std::string() : r.output.substr(at, 8);
}

std::string recBytes(const LoopRecord& l) { return dumpLoops({l}); }

// A time `s` seconds after kNow, in the tool's when form.
std::string whenIn(MemHost& h, uint64_t s) {
  const CivilTime c = h.epochToLocal(kNow + s);
  char b[20];
  snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", c.year, c.month, c.day, c.hour, c.min);
  return b;
}

std::string jsonStr(const std::string& s) {
  JsonDocument d;
  d.set(s);
  std::string out;
  serializeJson(d, out);
  return out;
}

// Owner texts from several domains (ruling 41: no use case named in code; the corpus spans many).
const char* const kCorpus[] = {
    "summarize the overnight build failures and list the flaky suites",
    "check the train times to the coast and say if the 07:42 is late",
    "add up this week's grocery receipts in receipts.csv",
    "remind me to water the tomatoes",
    "look up the weather for the hike on Saturday",
    "review the training log and note the longest run",
    "pay the electricity bill",
    "draft three questions for the parent-teacher meeting",
    "Cafe\xcc\x81 au lait \xe2\x82\xac 3,20 bei der B\xc3\xa4" "ckerei",
    "\xe6\x98\x8e\xe5\xa4\xa9\xe3\x81\xae\xe4\xbc\x9a\xe8\xad\xb0\xe3\x81\xae\xe8\xb3\x87\xe6\x96\x99",
};
constexpr size_t kCorpusN = sizeof(kCorpus) / sizeof(kCorpus[0]);

// A v5.1.1 loops.json: two records, v5.1.1 dumpLoops field order (lastErr only when set).
const char kV511File[] =
    R"([{"id":"lp00a1b2","name":"morning brief","prompt":"summarize what came in overnight","chatId":"",)"
    R"("kind":1,"interval":21600,"minute":450,"weekMask":127,"createdBy":0,"enabled":true,"approved":true,)"
    R"("pauseReason":0,"nextRun":1794985800,"lastRun":1794899400,"lastResult":1,"firesToday":1,"tokensToday":5120,)"
    R"("lastSyncedDay":20774,"consecFails":0,"lastReplyHash":1234567890123,"repeatRun":0},)"
    R"({"id":"lp00c3d4","name":"reminder","prompt":"call the plumber","chatId":"1001","kind":3,"interval":3600,)"
    R"("minute":510,"weekMask":127,"createdBy":0,"enabled":true,"approved":true,"pauseReason":0,)"
    R"("nextRun":1794920400,"lastRun":0,"lastResult":0,"firesToday":0,"tokensToday":0,"lastSyncedDay":0,)"
    R"("consecFails":0,"lastReplyHash":0,"repeatRun":0,"lastErr":"provider timeout"}])";

std::vector<std::string> keysOf(JsonObjectConst o) {
  std::vector<std::string> k;
  for (JsonPairConst p : o) k.push_back(p.key().c_str());
  return k;
}

}  // namespace

// ---- D1: loops.json stays v5.1.1's ----------------------------------------------------------
void test_loops_json_written_by_the_tool_is_v511_bytes() {
  MemHost h;
  TEST_ASSERT_TRUE(loadLoops(kV511File, h.loops));
  TEST_ASSERT_EQUAL_STRING(kV511File, dumpLoops(h.loops).c_str());   // v5.1.1 bytes round-trip unchanged
  const std::string before0 = recBytes(h.loops[0]);
  // The owner's assistant adds a routine and moves the old reminder; the old routine is untouched.
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"weekly mon,thu 18:30","text":"tidy the downloads folder"})").success);
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"lp00c3d4\",\"when\":" + jsonStr(whenIn(h, 7200)) + "}").success);
  std::vector<LoopRecord> back;
  TEST_ASSERT_TRUE(loadLoops(h.loopsFile, back));   // v5.1.1's loader (orch_loops.cpp unchanged since v5.1.1)
  TEST_ASSERT_EQUAL(3, (int)back.size());
  TEST_ASSERT_EQUAL_STRING(before0.c_str(), recBytes(back[0]).c_str());
  TEST_ASSERT_EQUAL_STRING(h.loopsFile.c_str(), dumpLoops(back).c_str());
  // Every record carries exactly v5.1.1's keys, in its order (lastErr only when set).
  JsonDocument ref, now;
  deserializeJson(ref, kV511File);
  deserializeJson(now, h.loopsFile);
  const std::vector<std::string> v511 = keysOf(ref[1].as<JsonObjectConst>());
  for (JsonObjectConst o : now.as<JsonArrayConst>()) {
    std::vector<std::string> k = keysOf(o);
    if (k.size() + 1 == v511.size()) k.push_back("lastErr");
    TEST_ASSERT_TRUE_MESSAGE(k == v511, "a record holds exactly the v5.1.1 fields");
  }
  // The new fields live in loops2.json, by id.
  for (const char* f : {"\"tools\":", "\"paths\":", "\"holdS\":", "\"outsideAt\":", "\"kind\":\"r"})
    TEST_ASSERT_FALSE_MESSAGE(contains(h.loopsFile, f), f);
  const std::vector<sch::Extra> ex = h.extras();
  TEST_ASSERT_EQUAL(1, (int)ex.size());
  TEST_ASSERT_EQUAL((int)sch::Kind::Routine, (int)ex[0].kind);
  TEST_ASSERT_NOT_NULL(h.find(ex[0].id));
}

void test_sidecar_round_trip_and_orphans_are_dropped_on_the_next_write() {
  std::mt19937 r(7);
  for (int round = 0; round < 20; ++round) {
    std::vector<sch::Extra> in;
    const int n = (int)(r() % 6);
    for (int i = 0; i < n; ++i) {
      sch::Extra e;
      e.id = "lp" + ut::hexOf(r, 6);
      e.kind = r() % 2 ? sch::Kind::Reminder : sch::Kind::Routine;
      for (int t = (int)(r() % 3); t > 0; --t) e.tools.push_back(ut::wordsOf(r, 1));
      for (int p = (int)(r() % 3); p > 0; --p) e.paths.push_back("p/" + ut::textOf(r, 1 + r() % 12));
      e.holdS = r() % 2 ? (uint32_t)(r() % 86400) : 0;
      for (int o = (int)(r() % 3); o > 0; --o) e.outsideAt.push_back(kNow + r() % 100000);
      in.push_back(e);
    }
    std::vector<sch::Extra> out;
    TEST_ASSERT_TRUE(sch::loadSidecar(sch::dumpSidecar(in), out));
    TEST_ASSERT_EQUAL((int)in.size(), (int)out.size());
    for (size_t i = 0; i < in.size(); ++i) {
      TEST_ASSERT_EQUAL_STRING(in[i].id.c_str(), out[i].id.c_str());
      TEST_ASSERT_EQUAL((int)in[i].kind, (int)out[i].kind);
      TEST_ASSERT_TRUE(in[i].tools == out[i].tools);
      TEST_ASSERT_TRUE(in[i].paths == out[i].paths);
      TEST_ASSERT_EQUAL(in[i].holdS, out[i].holdS);
      TEST_ASSERT_TRUE(in[i].outsideAt == out[i].outsideAt);
    }
  }
  std::vector<sch::Extra> none;
  TEST_ASSERT_TRUE(sch::loadSidecar("", none));
  TEST_ASSERT_EQUAL(0, (int)none.size());
  TEST_ASSERT_FALSE(sch::loadSidecar("[1,2]", none));
  TEST_ASSERT_FALSE(sch::loadSidecar(R"({"v":2,"loops":[]})", none));
  // An orphan (its record is gone, for example a delete cut before the sidecar write) is ignored by
  // the listing and dropped by the next write; an entry whose record exists is kept.
  MemHost h;
  const ToolResult a = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"a"})");
  TEST_ASSERT_TRUE(a.success);
  sch::Extra orphan;
  orphan.id = "lpdeadbe";
  orphan.kind = sch::Kind::Routine;
  std::vector<sch::Extra> ex = h.extras();
  ex.push_back(orphan);
  h.sidecarFile = sch::dumpSidecar(ex);
  const ToolResult l = run(h, R"({"op":"list"})");
  TEST_ASSERT_TRUE(l.success);
  TEST_ASSERT_FALSE(contains(l.output, "lpdeadbe"));
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"reminder","when":")" + whenIn(h, 3600) + R"(","text":"b"})").success);
  TEST_ASSERT_FALSE(contains(h.sidecarFile, "lpdeadbe"));
  TEST_ASSERT_TRUE(contains(h.sidecarFile, idIn(a)));
}

void test_an_id_with_no_entry_is_an_old_record() {
  LoopRecord remind, wake, daily;
  remind.sched.kind = wake.sched.kind = SchedKind::Once;
  wake.createdBy = CreatedBy::Agent;
  daily.sched.kind = SchedKind::Daily;
  TEST_ASSERT_EQUAL((int)sch::Kind::Reminder, (int)sch::kindOf(remind, nullptr));
  TEST_ASSERT_EQUAL((int)sch::Kind::Routine, (int)sch::kindOf(wake, nullptr));
  TEST_ASSERT_EQUAL((int)sch::Kind::Routine, (int)sch::kindOf(daily, nullptr));
  daily.id = "lp000001";
  daily.name = "brief";
  daily.prompt = "summarize";
  const agent::plain::RoutineFire f = sch::routineFire(daily, nullptr, {}, kNow, false);
  TEST_ASSERT_EQUAL_STRING("lp000001", f.def.id.c_str());
  TEST_ASSERT_EQUAL_STRING("summarize", f.def.instruction.c_str());
  TEST_ASSERT_TRUE(f.def.tools.empty());   // empty: the default tools (runRoutine reads it so)
  TEST_ASSERT_TRUE(f.def.paths.empty());
  TEST_ASSERT_EQUAL(kNow, f.fireAt);
  // Counter: an entry names its own tools, paths and expiry; its kind wins over the record's shape.
  sch::Extra e;
  e.id = daily.id;
  e.kind = sch::Kind::Routine;
  e.tools = {"read_file"};
  e.paths = {"logs/"};
  e.holdS = 600;
  const agent::plain::RoutineFire g = sch::routineFire(daily, &e, {}, kNow, true);
  TEST_ASSERT_TRUE(g.def.tools == e.tools);
  TEST_ASSERT_TRUE(g.def.paths == e.paths);
  TEST_ASSERT_EQUAL(600u, g.def.holdS);
  TEST_ASSERT_TRUE(g.grants);
  e.kind = sch::Kind::Reminder;
  TEST_ASSERT_EQUAL((int)sch::Kind::Reminder, (int)sch::kindOf(daily, &e));
}

// ---- write order -----------------------------------------------------------------------------
void test_write_order_and_refused_writes() {
  MemHost h;
  const ToolResult c = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})");
  TEST_ASSERT_TRUE(c.success);
  TEST_ASSERT_TRUE((h.writes == std::vector<std::string>{"loops2", "loops"}));
  const std::string id = idIn(c);
  h.writes.clear();
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"every\":\"daily 08:15\"}").success);
  TEST_ASSERT_TRUE((h.writes == std::vector<std::string>{"loops2", "loops"}));
  h.writes.clear();
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"delete\",\"id\":\"" + id + "\"}").success);
  TEST_ASSERT_TRUE((h.writes == std::vector<std::string>{"loops", "loops2"}));
  TEST_ASSERT_TRUE(h.loops.empty());
  TEST_ASSERT_TRUE(h.extras().empty());
  // The sidecar refused: nothing is created, loops.json is not written.
  h.writes.clear();
  h.refuseSidecar = true;
  const std::string file0 = h.loopsFile;
  ToolResult r = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"x"})");
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_TRUE(h.loops.empty());
  TEST_ASSERT_EQUAL_STRING(file0.c_str(), h.loopsFile.c_str());
  TEST_ASSERT_TRUE((h.writes == std::vector<std::string>{"loops2"}));
  // loops.json refused after the sidecar landed: the table is unchanged and the entry is an orphan.
  h.refuseSidecar = false;
  h.refuseLoops = true;
  r = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"y"})");
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_TRUE(h.loops.empty());
  TEST_ASSERT_TRUE(run(h, R"({"op":"list"})").success);
  // A delete whose loops.json write is refused deletes nothing.
  h.refuseLoops = false;
  const ToolResult k = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"z"})");
  TEST_ASSERT_TRUE(k.success);
  TEST_ASSERT_EQUAL(1, (int)h.extras().size());   // the orphan from the refused create is gone
  h.refuseLoops = true;
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"delete\",\"id\":\"" + idIn(k) + "\"}").success);
  TEST_ASSERT_EQUAL(1, (int)h.loops.size());
  // Its sidecar refused after loops.json landed: the record is gone; the entry is an orphan, unlisted.
  h.refuseLoops = false;
  h.refuseSidecar = true;
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"delete\",\"id\":\"" + idIn(k) + "\"}").success);
  TEST_ASSERT_TRUE(h.loops.empty());
  h.refuseSidecar = false;
  TEST_ASSERT_FALSE(contains(run(h, R"({"op":"list"})").output, idIn(k)));
}

// ---- D2: a reminder's fire, no model call ------------------------------------------------------
void test_a_reminder_fire_delivers_its_text_byte_for_byte_with_no_provider_request() {
  std::mt19937 r(11);
  const size_t lens[] = {1, 7, 64, 300, 1000, 2047, 2048};
  for (size_t n : lens) {
    Rig rig;
    TEST_ASSERT_TRUE(rig.boot().ok());
    MemHost h;
    std::string text = ut::textOf(r, n);
    while (text.size() > n || !nimbus::utf8Valid(text)) text.pop_back();
    if (text.empty() || text.back() == ' ') text += "x";
    const ToolResult c = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) +
                                    "\",\"text\":" + jsonStr(text) + "}");
    TEST_ASSERT_TRUE_MESSAGE(c.success, c.error.c_str());
    TEST_ASSERT_EQUAL_STRING(text.c_str(), h.loops[0].prompt.c_str());
    sch::FireBinding b;
    b.owner = rig.sink();
    b.files = &rig.card;
    int routines = 0;
    b.run = [&](const agent::plain::RoutineFire&, bool, agent::plain::FireReport&) {
      ++routines;
      return agent::plain::Status::success();
    };
    LoopFireRequest req;
    req.id = h.loops[0].id;
    req.chatId = "1001";
    req.prompt = h.loops[0].prompt;
    const FireOutcome o = sch::fire(h, req, b, kNow + 600);
    TEST_ASSERT_TRUE(o.ok);
    TEST_ASSERT_TRUE(o.answered);
    TEST_ASSERT_EQUAL(0, routines);
    TEST_ASSERT_EQUAL(0, (int)rig.ownerModel.requests().size());
    TEST_ASSERT_EQUAL(0, (int)rig.routineModel.requests().size());
    std::string got;
    for (const ut::Sent& s : rig.sent) got += s.text;
    TEST_ASSERT_EQUAL_STRING(text.c_str(), got.c_str());
    TEST_ASSERT_EQUAL(1, (int)rig.ownerNotes().size());   // the routine note form, in his transcript
    TEST_ASSERT_TRUE(contains(rig.ownerNotes()[0], "[routine "));
    TEST_ASSERT_TRUE(contains(rig.ownerNotes()[0], text));
  }
}

// Counter: a routine's fire goes to the routine runner, with its state.
void test_counter_a_routine_fire_runs_the_routine() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})").success);
  txb::MemFiles card;
  sch::FireBinding b;
  b.files = &card;
  int routines = 0;
  b.run = [&](const agent::plain::RoutineFire& f, bool tainted, agent::plain::FireReport& rep) {
    ++routines;
    TEST_ASSERT_EQUAL_STRING("brief", f.def.instruction.c_str());
    TEST_ASSERT_FALSE(tainted);
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, "all quiet"};
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  const FireOutcome o = sch::fire(h, req, b, kNow);
  TEST_ASSERT_EQUAL(1, routines);
  TEST_ASSERT_TRUE(o.ok);
  TEST_ASSERT_EQUAL_STRING("all quiet", o.detail.c_str());
  std::vector<agent::plain::RoutineOutput> st;
  TEST_ASSERT_TRUE(sch::loadState(card, req.id, st));
  TEST_ASSERT_EQUAL(1, (int)st.size());
  TEST_ASSERT_EQUAL_STRING("all quiet", st[0].text.c_str());
  TEST_ASSERT_TRUE(card.files.count("/mem/routines/" + req.id + ".state") == 1);
}

// ---- D3: the lifecycle of refloop scenario 13, 10 seeds ------------------------------------------
void test_lifecycle_over_10_seeds_changes_only_the_named_id() {
  for (uint32_t seed = 0; seed < 10; ++seed) {
    std::mt19937 r(seed * 7919u + 1u);
    MemHost h;
    // Other entries first: reminders and routines from the corpus.
    const int others = 1 + (int)(r() % 5);
    for (int i = 0; i < others; ++i) {
      const std::string t = kCorpus[r() % kCorpusN];
      const bool rem = r() % 2;
      const std::string args =
          rem ? "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600 + 3600 * (r() % 48)) +
                    "\",\"text\":" + jsonStr(t) + "}"
              : "{\"op\":\"create\",\"kind\":\"routine\",\"every\":\"daily " + std::to_string(10 + r() % 10) +
                    ":30\",\"text\":" + jsonStr(t) + "}";
      TEST_ASSERT_TRUE_MESSAGE(run(h, args).success, args.c_str());
    }
    const std::string text = kCorpus[r() % kCorpusN];
    const ToolResult c = run(h, "{\"op\":\"create\",\"kind\":\"routine\",\"every\":\"daily 07:00\",\"text\":" +
                                    jsonStr(text) + "}");
    TEST_ASSERT_TRUE(c.success);
    const std::string id = idIn(c);
    TEST_ASSERT_NOT_NULL(h.find(id));
    std::map<std::string, std::string> before;
    for (const auto& l : h.loops)
      if (l.id != id) before[l.id] = recBytes(l);
    const std::string sideBefore = h.sidecarFile;
    // List: it is there once, with its cadence and its whole text.
    ToolResult l = run(h, R"({"op":"list"})");
    TEST_ASSERT_TRUE(l.success);
    TEST_ASSERT_TRUE(contains(l.output, id + " routine daily 07:00"));
    TEST_ASSERT_TRUE(contains(l.output, text));
    // Move it to 08:15: one record changes, the rest stay byte-identical.
    const ToolResult u = run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"every\":\"daily 08:15\"}");
    TEST_ASSERT_TRUE_MESSAGE(u.success, u.error.c_str());
    TEST_ASSERT_EQUAL(others + 1, (int)h.loops.size());
    int named = 0;
    for (const auto& rec : h.loops) {
      if (rec.id == id) {
        ++named;
        TEST_ASSERT_EQUAL(8 * 60 + 15, rec.sched.minuteOfDay);
        TEST_ASSERT_EQUAL_STRING(text.c_str(), rec.prompt.c_str());
        continue;
      }
      TEST_ASSERT_EQUAL_STRING(before[rec.id].c_str(), recBytes(rec).c_str());
    }
    TEST_ASSERT_EQUAL(1, named);
    TEST_ASSERT_EQUAL_STRING(sideBefore.c_str(), h.sidecarFile.c_str());
    l = run(h, R"({"op":"list"})");
    TEST_ASSERT_TRUE(contains(l.output, id + " routine daily 08:15"));
    TEST_ASSERT_FALSE(contains(l.output, id + " routine daily 07:00"));
    // Cancel it: gone from both files, the rest unchanged.
    TEST_ASSERT_TRUE(run(h, "{\"op\":\"delete\",\"id\":\"" + id + "\"}").success);
    TEST_ASSERT_NULL(h.find(id));
    TEST_ASSERT_NULL(sch::findExtra(h.extras(), id));
    for (const auto& rec : h.loops) TEST_ASSERT_EQUAL_STRING(before[rec.id].c_str(), recBytes(rec).c_str());
    TEST_ASSERT_FALSE(contains(run(h, R"({"op":"list"})").output, id));
    TEST_ASSERT_TRUE(std::find(h.forgotten.begin(), h.forgotten.end(), id) != h.forgotten.end());
  }
}

// ---- D4: the state file survives a cut ------------------------------------------------------------
void test_the_state_file_survives_a_torn_write() {
  using agent::plain::RoutineOutput;
  const std::string id = "lp0a0b0c";
  const std::vector<RoutineOutput> a = {{kNow, "first"}}, b = {{kNow, "first"}, {kNow + 86400, "second"}};
  txb::MemFiles card;
  TEST_ASSERT_TRUE(sch::saveState(card, id, a));
  std::vector<RoutineOutput> got;
  // A cut at the rename: the old state stays.
  card.killAtRename = (long)card.renames;
  bool killed = false;
  try {
    sch::saveState(card, id, b);
  } catch (const txb::Killed&) {
    killed = true;
  }
  TEST_ASSERT_TRUE(killed);
  card.clearFaults();
  TEST_ASSERT_TRUE(sch::loadState(card, id, got));
  TEST_ASSERT_EQUAL(1, (int)got.size());
  // A torn temp beside the state file: the state file wins.
  card.files[sch::statePath(id) + ".tmp"] = "{\"at\":1,\"te";
  TEST_ASSERT_TRUE(sch::loadState(card, id, got));
  TEST_ASSERT_EQUAL(1, (int)got.size());
  TEST_ASSERT_EQUAL_STRING("first", got[0].text.c_str());
  // A cut after the old file went and before the rename: the whole temp is read.
  card.files.erase(sch::statePath(id));
  card.files[sch::statePath(id) + ".tmp"] = agent::plain::encodeRoutineState(b);
  TEST_ASSERT_TRUE(sch::loadState(card, id, got));
  TEST_ASSERT_EQUAL(2, (int)got.size());
  // A refused write keeps the old file and says so.
  TEST_ASSERT_TRUE(sch::saveState(card, id, a));
  card.refuseWholeWrites = true;
  TEST_ASSERT_FALSE(sch::saveState(card, id, b));
  card.clearFaults();
  TEST_ASSERT_TRUE(sch::loadState(card, id, got));
  TEST_ASSERT_EQUAL(1, (int)got.size());
  // No file: an empty state.
  TEST_ASSERT_TRUE(sch::loadState(card, "lpffffff", got));
  TEST_ASSERT_TRUE(got.empty());
  TEST_ASSERT_EQUAL_STRING("/mem/routines/lp0a0b0c.state", sch::statePath(id).c_str());
}

// ---- D5: nothing the owner sent is cut ------------------------------------------------------------
void test_a_text_over_the_limit_is_refused_never_cut() {
  std::mt19937 r(5);
  for (int k = 0; k < 6; ++k) {
    MemHost h;
    std::string fits = ut::textOf(r, kLoopPromptMax);
    while (fits.size() > (size_t)kLoopPromptMax || !nimbus::utf8Valid(fits)) fits.pop_back();
    while (fits.size() < (size_t)kLoopPromptMax) fits += "a";
    const std::string over = fits + (k % 2 ? "\xc3\xa9" : "b");
    const bool rem = k % 2 == 0;
    const std::string head = rem ? "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 900) + "\",\"text\":"
                                 : std::string("{\"op\":\"create\",\"kind\":\"routine\",\"every\":\"daily 07:00\",\"text\":");
    const ToolResult no = run(h, head + jsonStr(over) + "}");
    TEST_ASSERT_FALSE(no.success);
    TEST_ASSERT_TRUE_MESSAGE(contains(no.error, "2048"), no.error.c_str());
    TEST_ASSERT_TRUE(h.loops.empty());
    const ToolResult yes = run(h, head + jsonStr(fits) + "}");
    TEST_ASSERT_TRUE_MESSAGE(yes.success, yes.error.c_str());
    TEST_ASSERT_EQUAL_STRING(fits.c_str(), h.loops[0].prompt.c_str());
    std::vector<LoopRecord> back;
    TEST_ASSERT_TRUE(loadLoops(h.loopsFile, back));
    TEST_ASSERT_EQUAL_STRING(fits.c_str(), back[0].prompt.c_str());   // whole through v5.1.1's loader
    const ToolResult up = run(h, "{\"op\":\"update\",\"id\":\"" + h.loops[0].id + "\",\"text\":" + jsonStr(over) + "}");
    TEST_ASSERT_FALSE(up.success);
    TEST_ASSERT_TRUE(contains(up.error, "2048"));
    TEST_ASSERT_EQUAL_STRING(fits.c_str(), h.loops[0].prompt.c_str());
  }
}

// ---- origins ------------------------------------------------------------------------------------
void test_a_turn_no_person_started_lists_and_sets_reminders_only() {
  for (notes::Origin o : {notes::Origin::Unattended, notes::Origin::Tainted}) {
    MemHost h;
    const ToolResult own = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})");
    TEST_ASSERT_TRUE(own.success);
    const std::string id = idIn(own);
    const std::string table = h.loopsFile, side = h.sidecarFile;
    TEST_ASSERT_TRUE(run(h, R"({"op":"list"})", o).success);
    TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"routine","every":"daily 09:00","text":"more"})", o).success);
    TEST_ASSERT_FALSE(run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"text\":\"other\"}", o).success);
    TEST_ASSERT_FALSE(run(h, "{\"op\":\"delete\",\"id\":\"" + id + "\"}", o).success);
    TEST_ASSERT_EQUAL_STRING(table.c_str(), h.loopsFile.c_str());
    TEST_ASSERT_EQUAL_STRING(side.c_str(), h.sidecarFile.c_str());
    const ToolResult rem = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) +
                                      "\",\"text\":\"the bus leaves in ten minutes\"}", o);
    TEST_ASSERT_TRUE_MESSAGE(rem.success, rem.error.c_str());
    TEST_ASSERT_EQUAL(2, (int)h.loops.size());
  }
}

void test_counter_an_attended_turn_does_all_four() {
  MemHost h;
  const ToolResult c = run(h, R"({"op":"create","kind":"routine","every":"every 30 min","text":"check the queue"})");
  TEST_ASSERT_TRUE(c.success);
  TEST_ASSERT_EQUAL(1800u, h.loops[0].sched.intervalSec);
  TEST_ASSERT_TRUE(run(h, R"({"op":"list"})").success);
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + idIn(c) + "\",\"every\":\"every 2 h\"}").success);
  TEST_ASSERT_EQUAL(7200u, h.loops[0].sched.intervalSec);
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"delete\",\"id\":\"" + idIn(c) + "\"}").success);
  TEST_ASSERT_TRUE(h.loops.empty());
}

// ---- update keeps the id and counters; a routine change waits for approval again ------------------
void test_update_keeps_id_and_counters_and_a_routine_change_needs_approval_again() {
  MemHost h;
  const ToolResult c = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})");
  TEST_ASSERT_TRUE(c.success);
  TEST_ASSERT_FALSE(h.loops[0].approved);   // the assistant's routine waits for the owner
  TEST_ASSERT_TRUE(contains(c.output, "approval"));
  LoopRecord& l = h.loops[0];
  l.approved = true;
  l.firesToday = 3;
  l.tokensToday = 4096;
  l.lastRun = kNow - 100;
  l.lastResult = LastResult::Ok;
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + l.id + "\",\"text\":\"brief, with the weather\"}").success);
  TEST_ASSERT_FALSE(h.loops[0].approved);
  TEST_ASSERT_EQUAL(3, h.loops[0].firesToday);
  TEST_ASSERT_EQUAL(4096u, h.loops[0].tokensToday);
  TEST_ASSERT_EQUAL(kNow - 100, h.loops[0].lastRun);
  TEST_ASSERT_EQUAL_STRING(idIn(c).c_str(), h.loops[0].id.c_str());
  // Counter: a reminder's update keeps its approval (one bounded fire, auto-approved by design).
  const ToolResult rem = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}");
  TEST_ASSERT_TRUE(rem.success);
  const LoopRecord* rr = h.find(idIn(rem));
  TEST_ASSERT_TRUE(rr->approved);
  TEST_ASSERT_EQUAL((int)CreatedBy::Agent, (int)rr->createdBy);
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + rr->id + "\",\"when\":\"" + whenIn(h, 1200) + "\"}").success);
  TEST_ASSERT_TRUE(h.find(idIn(rem))->approved);
  TEST_ASSERT_EQUAL(kNow + 1200, h.find(idIn(rem))->nextRun);
  // A kind that does not match the entry, an unknown id and a reserved id are refused.
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"update\",\"id\":\"" + rr->id + "\",\"kind\":\"routine\",\"text\":\"x\"}").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"update","id":"lp999999","text":"x"})").success);
  h.reservedIds.insert(rr->id);
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"delete\",\"id\":\"" + rr->id + "\"}").success);
  TEST_ASSERT_NOT_NULL(h.find(rr->id));
}

void test_ask_first_holds_a_reminder_for_approval() {
  MemHost h;
  h.ask = true;
  const ToolResult r = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}");
  TEST_ASSERT_TRUE(r.success);
  TEST_ASSERT_FALSE(h.loops[0].approved);
  TEST_ASSERT_TRUE(contains(r.output, "approval"));
}

// Lane E2-PAR1 item 2 (parity audit automation-pending-routine-alert): a record the assistant creates or changes that
// lands waiting for the owner's approval is told to the owner by the device (v5.2.1 loops::createLoop's alert), once
// per change and after the table's lock; an approved record, the owner's own, and an edit of one already waiting are not.
void test_e2par1_the_owner_is_told_when_a_record_waits_for_him() {
  MemHost h;
  const ToolResult c = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})");
  TEST_ASSERT_TRUE(c.success);
  TEST_ASSERT_EQUAL(1, (int)h.told.size());
  TEST_ASSERT_EQUAL_STRING((idIn(c) + " brief").c_str(), h.told[0].c_str());
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + idIn(c) + "\",\"text\":\"brief two\"}").success);
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)h.told.size(), "still waiting: told once");
  h.loops[0].approved = true;   // the owner approves
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + idIn(c) + "\",\"text\":\"brief three\"}").success);
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)h.told.size(), "an edit put it back to waiting");
  TEST_ASSERT_EQUAL_STRING((idIn(c) + " brief three").c_str(), h.told[1].c_str());
  // Counters: an auto-approved reminder, a list, and the owner's own /remind tell nothing.
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}").success);
  TEST_ASSERT_TRUE(run(h, R"({"op":"list"})").success);
  JsonDocument d;
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 08:00","text":"mine"})");
  sch::CallCtx own;
  own.origin = notes::Origin::Attended;
  own.chatId = "1001";
  own.owner = true;
  TEST_ASSERT_TRUE(sch::call(h, d.as<JsonObjectConst>(), own).success);
  TEST_ASSERT_EQUAL(2, (int)h.told.size());
  // "Wake-ups: ask me first": the assistant's wake-up waits, and the owner is told.
  h.ask = true;
  const ToolResult w = run(h, "{\"op\":\"create\",\"kind\":\"wakeup\",\"when\":\"" + whenIn(h, 900) + "\",\"text\":\"check the oven\"}");
  TEST_ASSERT_TRUE_MESSAGE(w.success, w.output.c_str());
  TEST_ASSERT_EQUAL(3, (int)h.told.size());
  // A refused write tells nothing.
  h.refuseLoops = true;
  TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"routine","every":"daily 09:00","text":"lost"})").success);
  TEST_ASSERT_EQUAL(3, (int)h.told.size());
}

// ---- bounds ---------------------------------------------------------------------------------------
void test_reminder_bounds_are_named_and_reminders_count_against_the_loop_cap() {
  MemHost h;
  const ToolResult soon = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 60) + "\",\"text\":\"a\"}");
  TEST_ASSERT_FALSE(soon.success);
  TEST_ASSERT_TRUE(contains(soon.error, "7 days"));
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 8 * 86400) + "\",\"text\":\"a\"}").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"reminder","when":"tomorrow 9am","text":"a"})").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"reminder","when":"2026-02-30 09:00","text":"a"})").success);
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"every\":\"daily 07:00\",\"text\":\"a\"}").success);
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"create\",\"kind\":\"routine\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"a\"}").success);
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\"}").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"routine","every":"every 2 min","text":"a"})").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"rename"})").success);
  TEST_ASSERT_FALSE(run(h, R"({"op":"create","kind":"alarm","text":"a"})").success);
  TEST_ASSERT_TRUE(h.loops.empty());
  // Eight reminders (more than engine 1's four armed wakeups), then the cap of eight entries.
  for (int i = 0; i < kLoopMaxCount; ++i) {
    const ToolResult ok = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600 + 60 * i) +
                                     "\",\"text\":\"r" + std::to_string(i) + "\"}");
    TEST_ASSERT_TRUE_MESSAGE(ok.success, ok.error.c_str());
  }
  const ToolResult full = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 9000) + "\",\"text\":\"x\"}");
  TEST_ASSERT_FALSE(full.success);
  TEST_ASSERT_TRUE(contains(full.error, "8"));
  // No clock: nothing is set for a time.
  MemHost n;
  n.clk.valid = false;
  TEST_ASSERT_FALSE(run(n, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(n, 600) + "\",\"text\":\"a\"}").success);
}

void test_parse_when_every_and_the_name() {
  CivilTime c;
  TEST_ASSERT_TRUE(sch::parseWhen("2026-11-23 07:05", c));
  TEST_ASSERT_EQUAL(2026, c.year);
  TEST_ASSERT_EQUAL(11, c.month);
  TEST_ASSERT_EQUAL(23, c.day);
  TEST_ASSERT_EQUAL(7, c.hour);
  TEST_ASSERT_EQUAL(5, c.min);
  TEST_ASSERT_TRUE(sch::parseWhen("2028-02-29 23:59", c));
  for (const char* bad : {"", "2026-11-23", "2026-11-23 7:05", "2026-13-01 07:00", "2026-11-31 07:00",
                          "2027-02-29 07:00", "2026-11-23 24:00", "2026-11-23 07:60", "2026-11-23 07:05 ",
                          "x2026-11-23 07:05", "2026/11/23 07:05"})
    TEST_ASSERT_FALSE_MESSAGE(sch::parseWhen(bad, c), bad);
  SchedSpec s;
  TEST_ASSERT_TRUE(sch::parseEvery("daily 07:00", 300, s));
  TEST_ASSERT_EQUAL((int)SchedKind::Daily, (int)s.kind);
  TEST_ASSERT_EQUAL(420, s.minuteOfDay);
  TEST_ASSERT_TRUE(sch::parseEvery("weekly mon,thu 18:30", 300, s));
  TEST_ASSERT_EQUAL((int)SchedKind::Weekly, (int)s.kind);
  TEST_ASSERT_EQUAL(0x12, s.weekMask);
  TEST_ASSERT_EQUAL_STRING("weekly mon,thu 18:30", sch::everyText(s).c_str());
  TEST_ASSERT_TRUE(sch::parseEvery("every 45 min", 300, s));
  TEST_ASSERT_EQUAL(2700u, s.intervalSec);
  TEST_ASSERT_EQUAL_STRING("every 45 min", sch::everyText(s).c_str());
  TEST_ASSERT_TRUE(sch::parseEvery("every 3 h", 300, s));
  TEST_ASSERT_EQUAL_STRING("every 3 h", sch::everyText(s).c_str());
  for (const char* bad : {"", "daily", "daily 7", "daily 25:00", "weekly 07:00", "weekly fun 07:00",
                          "every 4 min", "every 0 h", "every x min", "hourly", "every 5 days"})
    TEST_ASSERT_FALSE_MESSAGE(sch::parseEvery(bad, 300, s), bad);
  // The name: the first words, at most 24 B, valid UTF-8; the text itself is never cut.
  std::mt19937 r(3);
  for (int i = 0; i < 200; ++i) {
    const std::string t = i < (int)kCorpusN ? std::string(kCorpus[i]) : ut::textOf(r, 1 + r() % 80);
    const std::string n = sch::nameFor(t);
    TEST_ASSERT_TRUE(n.size() <= (size_t)kLoopNameMax);
    TEST_ASSERT_TRUE(nimbus::utf8Valid(n));
    std::string flat;   // the text with each run of spaces and line breaks as one space, none first
    for (char ch : t) {
      const bool sp = ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t';
      if (sp && (flat.empty() || flat.back() == ' ')) continue;
      flat += sp ? ' ' : ch;
    }
    TEST_ASSERT_TRUE(flat.rfind(n, 0) == 0);
    TEST_ASSERT_TRUE(n.find('\n') == std::string::npos);
    TEST_ASSERT_TRUE(t.empty() || !n.empty());
  }
  TEST_ASSERT_EQUAL_STRING("check the train times to", sch::nameFor(kCorpus[1]).c_str());
  TEST_ASSERT_EQUAL_STRING("call the vet", sch::nameFor("\n\n  call the vet\nabout Rex").substr(0, 12).c_str());
  TEST_ASSERT_FALSE(sch::nameFor("\ncall").empty());
}

// ---- the declaration -------------------------------------------------------------------------------
void test_the_schema_offers_exactly_the_arguments_read() {
  const auto* d = agent::plain::toolDecl("schedule");
  TEST_ASSERT_NOT_NULL(d);
  JsonDocument s;
  TEST_ASSERT_FALSE(deserializeJson(s, d->schema));
  std::set<std::string> keys;
  for (JsonPairConst p : s["properties"].as<JsonObjectConst>()) keys.insert(p.key().c_str());
  TEST_ASSERT_TRUE((keys == std::set<std::string>{"op", "kind", "id", "when", "text", "every", "chat"}));   // chat: G96
  // A key the schema does not offer changes nothing (chat_id is not read: the entry delivers where
  // the turn was asked).
  MemHost a, b;
  run(a, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})", notes::Origin::Attended, "77");
  run(b, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief","chat_id":"99","name":"x"})",
      notes::Origin::Attended, "77");
  TEST_ASSERT_EQUAL_STRING(a.loopsFile.c_str(), b.loopsFile.c_str());
  TEST_ASSERT_EQUAL_STRING("77", a.loops[0].chatId.c_str());
}

// ---- fires: the outside mark, no card, the ceiling ---------------------------------------------------
void test_a_fire_after_outside_content_opens_the_next_fire_tainted() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"news brief"})").success);
  txb::MemFiles card;
  sch::FireBinding b;
  b.files = &card;
  std::vector<bool> taint;
  bool outside = true;
  b.run = [&](const agent::plain::RoutineFire& f, bool tainted, agent::plain::FireReport& rep) {
    taint.push_back(tainted);
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, "brief " + std::to_string(taint.size())};
    if (outside) rep.outcome.end.events.push_back("change:outside");
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  uint64_t t = kNow;
  sch::fire(h, req, b, t);   // reads outside content
  outside = false;
  for (int i = 0; i < 4; ++i) sch::fire(h, req, b, t += 86400);
  // Fire 2 opens tainted (fire 1's output is in the state). Its output came from tainted input, so
  // it is marked too: the taint is never laundered by the outside output ageing out of the state.
  TEST_ASSERT_TRUE((taint == std::vector<bool>{false, true, true, true, true}));
  TEST_ASSERT_EQUAL(3, (int)sch::findExtra(h.extras(), req.id)->outsideAt.size());
  // Counter: a routine that never read outside content never opens tainted.
  MemHost clean;
  TEST_ASSERT_TRUE(run(clean, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"tidy"})").success);
  txb::MemFiles card3;
  b.files = &card3;
  taint.clear();
  b.run = [&](const agent::plain::RoutineFire& f, bool tainted, agent::plain::FireReport& rep) {
    taint.push_back(tainted);
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, "done"};
    return agent::plain::Status::success();
  };
  req.id = clean.loops[0].id;
  for (int i = 0; i < 4; ++i) sch::fire(clean, req, b, kNow + 86400ull * (uint64_t)i);
  TEST_ASSERT_TRUE((taint == std::vector<bool>{false, false, false, false}));
  TEST_ASSERT_TRUE(sch::findExtra(clean.extras(), req.id)->outsideAt.empty());
  // Counter: an outside fire with no text (silent) adds nothing to the state and taints nothing.
  MemHost q;
  TEST_ASSERT_TRUE(run(q, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"quiet"})").success);
  txb::MemFiles card2;
  b.files = &card2;
  taint.clear();
  b.run = [&](const agent::plain::RoutineFire&, bool tainted, agent::plain::FireReport& rep) {
    taint.push_back(tainted);
    rep.result = agent::plain::FireResult::Silent;
    rep.outcome.end.events.push_back("change:outside");
    return agent::plain::Status::success();
  };
  req.id = q.loops[0].id;
  b.files = &card2;
  sch::fire(q, req, b, kNow);
  sch::fire(q, req, b, kNow + 86400);
  TEST_ASSERT_TRUE((taint == std::vector<bool>{false, false}));
}


// Lane E2-FIX2B, finding P13: the state on the card holds an output from outside content and the
// next state's save is refused (or cut). Before: its mark was pruned against the state that never
// landed, so the next fire opened unmarked with that output in its input. Now the marks of the
// state on the card stay until the new one lands.
void test_a_refused_state_save_never_unmarks_an_outside_output() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"news brief"})").success);
  txb::MemFiles card;
  sch::FireBinding b;
  b.files = &card;
  std::vector<bool> taint;
  bool outside = true;
  b.run = [&](const agent::plain::RoutineFire& f, bool tainted, agent::plain::FireReport& rep) {
    taint.push_back(tainted);
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, "out " + std::to_string(taint.size())};
    if (outside) rep.outcome.end.events.push_back("change:outside");
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  sch::fire(h, req, b, kNow);   // A: read outside content, marked
  outside = false;
  // The state as an older run left it: A, then two outputs B and C with no mark.
  std::vector<agent::plain::RoutineOutput> st;
  TEST_ASSERT_TRUE(sch::loadState(card, req.id, st));
  TEST_ASSERT_EQUAL(1, (int)st.size());
  st.push_back(agent::plain::RoutineOutput{kNow + 3600, "B"});
  st.push_back(agent::plain::RoutineOutput{kNow + 7200, "C"});
  TEST_ASSERT_TRUE(sch::saveState(card, req.id, st));
  card.refuseWholeWrites = true;   // the next state is refused: A, B, C stay on the card
  sch::fire(h, req, b, kNow + 86400);
  card.refuseWholeWrites = false;
  sch::fire(h, req, b, kNow + 2 * 86400);
  TEST_ASSERT_TRUE((taint == std::vector<bool>{false, true, true}));
  // The neighbor: once the new state landed, marks are pruned to it (A's mark leaves with A).
  TEST_ASSERT_TRUE(sch::loadState(card, req.id, st));
  const std::vector<uint64_t> marks = sch::findExtra(h.extras(), req.id)->outsideAt;
  for (uint64_t at : marks) {
    bool inState = false;
    for (const agent::plain::RoutineOutput& o : st) inState = inState || o.at == at;
    TEST_ASSERT_TRUE(inState);
  }
  TEST_ASSERT_TRUE(std::find(marks.begin(), marks.end(), kNow) == marks.end());
}

void test_a_routine_with_no_card_is_skipped_and_a_reminder_still_goes() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})").success);
  sch::FireBinding b;   // no files: no card
  int routines = 0;
  b.run = [&](const agent::plain::RoutineFire&, bool, agent::plain::FireReport&) {
    ++routines;
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  const FireOutcome o = sch::fire(h, req, b, kNow);
  TEST_ASSERT_EQUAL(0, routines);
  TEST_ASSERT_TRUE(o.deferred);
  TEST_ASSERT_TRUE(o.retryAfterSec > 0);   // tried again soon, not at its next slot
  TEST_ASSERT_EQUAL((int)LastResult::Skipped, (int)h.loops[0].lastResult);
  TEST_ASSERT_EQUAL_STRING("no card", h.loops[0].lastErr.c_str());
  // Lane E2-FIX2B, finding P15: a card but no chat to run it (no Claude head): its own reason.
  txb::MemFiles card;
  sch::FireBinding nb;
  nb.files = &card;
  const FireOutcome n = sch::fire(h, req, nb, kNow + 60);
  TEST_ASSERT_TRUE(n.deferred);
  TEST_ASSERT_EQUAL_STRING("chat could not start", h.loops[0].lastErr.c_str());
  TEST_ASSERT_EQUAL_STRING("chat could not start", n.error.c_str());
  // Counter: a reminder needs no card.
  Rig rig;
  TEST_ASSERT_TRUE(rig.boot().ok());
  MemHost m;
  TEST_ASSERT_TRUE(run(m, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(m, 600) + "\",\"text\":\"stretch\"}").success);
  sch::FireBinding rb;
  rb.owner = rig.sink();
  req.id = m.loops[0].id;
  req.chatId = "1001";
  TEST_ASSERT_TRUE(sch::fire(m, req, rb, kNow + 600).ok);
  TEST_ASSERT_EQUAL(1, (int)rig.sent.size());
  TEST_ASSERT_EQUAL_STRING("stretch", rig.sent[0].text.c_str());
}

void test_a_routine_fire_keeps_the_routine_ceiling() {
  Rig rig;
  TEST_ASSERT_TRUE(rig.boot().ok());
  rig.routineModel.respondWith([](const harness_test::scripted::Recorded& req, size_t i) {
    harness_test::scripted::Step s =
        req.view.toolChoice == "none" ? harness_test::scripted::say("stopped")
                                      : harness_test::scripted::call("read_file", "{\"path\":\"p" + std::to_string(i) + ".md\"}");
    s.usage.input = 1000;
    s.usage.output = 50;
    return s;
  });
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"read every file"})").success);
  sch::FireBinding b;
  b.owner = rig.sink();
  b.files = &rig.card;
  b.run = [&](const agent::plain::RoutineFire& f, bool tainted, agent::plain::FireReport& rep) {
    agent::plain::RoutineDeps d = rig.routineDeps();
    d.head.tainted = tainted;
    return agent::plain::runRoutine(d, f, rep);
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  const FireOutcome o = sch::fire(h, req, b, rig.epoch);
  TEST_ASSERT_EQUAL(agent::plain::kRoutineDefaultRounds + 1, (int)rig.routineModel.requests().size());
  TEST_ASSERT_EQUAL(0, (int)rig.ownerModel.requests().size());
  TEST_ASSERT_TRUE(o.answered);
  // Its tokens are the fire's, for the daily ceilings.
  TEST_ASSERT_TRUE(o.tokens.total() > 0);
}

// ---- review fixes: an unreadable sidecar, an orphan's id, argument types, the outcome ------------
void test_an_unreadable_sidecar_is_never_rewritten_and_never_guessed_past() {
  MemHost h;
  const ToolResult c = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}");
  TEST_ASSERT_TRUE(c.success);
  h.sidecarFile = "{\"v\":1,\"loops\":[";   // torn by hand, or a newer version
  const std::string side = h.sidecarFile, table = h.loopsFile;
  const ToolResult r = run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"x"})");
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_TRUE(contains(r.error, "loops2.json"));
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"delete\",\"id\":\"" + idIn(c) + "\"}").success);
  TEST_ASSERT_EQUAL_STRING(side.c_str(), h.sidecarFile.c_str());
  TEST_ASSERT_EQUAL_STRING(table.c_str(), h.loopsFile.c_str());
  TEST_ASSERT_TRUE(run(h, R"({"op":"list"})").success);
  // Its fire: not run as a routine, not delivered, tried again soon.
  sch::FireBinding b;
  int routines = 0;
  b.run = [&](const agent::plain::RoutineFire&, bool, agent::plain::FireReport&) {
    ++routines;
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = idIn(c);
  const FireOutcome o = sch::fire(h, req, b, kNow + 600);
  TEST_ASSERT_EQUAL(0, routines);
  TEST_ASSERT_TRUE(o.deferred);
  TEST_ASSERT_TRUE(o.retryAfterSec > 0);
}

void test_a_new_entry_never_inherits_an_orphan_with_its_id() {
  MemHost h;
  char next[10];
  snprintf(next, sizeof next, "lp%06x", (unsigned)(1u * 0x1f3u & 0xFFFFFFu));   // MemHost's first id
  sch::Extra orphan;
  orphan.id = next;
  orphan.kind = sch::Kind::Routine;
  orphan.tools = {"write_file"};
  orphan.paths = {"secrets/"};
  orphan.outsideAt = {kNow};
  h.sidecarFile = sch::dumpSidecar({orphan});
  const ToolResult c = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}");
  TEST_ASSERT_TRUE(c.success);
  TEST_ASSERT_EQUAL_STRING(next, idIn(c).c_str());
  const std::vector<sch::Extra> ex = h.extras();
  TEST_ASSERT_EQUAL(1, (int)ex.size());
  TEST_ASSERT_EQUAL((int)sch::Kind::Reminder, (int)ex[0].kind);
  TEST_ASSERT_TRUE(ex[0].tools.empty() && ex[0].paths.empty() && ex[0].outsideAt.empty());
}

void test_update_arguments_of_the_wrong_type_or_word_are_refused() {
  MemHost h;
  const ToolResult c = run(h, "{\"op\":\"create\",\"kind\":\"reminder\",\"when\":\"" + whenIn(h, 600) + "\",\"text\":\"tea\"}");
  const std::string id = idIn(c);
  const std::string table = h.loopsFile;
  TEST_ASSERT_FALSE(run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"when\":1800,\"text\":\"coffee\"}").success);
  const ToolResult k = run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"kind\":\"alarm\",\"text\":\"coffee\"}");
  TEST_ASSERT_FALSE(k.success);
  TEST_ASSERT_TRUE(contains(k.error, "reminder|routine"));
  TEST_ASSERT_EQUAL_STRING(table.c_str(), h.loopsFile.c_str());
  // A moved reminder starts again with its one short retry.
  h.loops[0].consecFails = 1;
  TEST_ASSERT_TRUE(run(h, "{\"op\":\"update\",\"id\":\"" + id + "\",\"when\":\"" + whenIn(h, 1200) + "\"}").success);
  TEST_ASSERT_EQUAL(0, h.loops[0].consecFails);
}

void test_the_fire_outcome_reads_held_as_ok_and_silence_as_no_repeat() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})").success);
  txb::MemFiles card;
  sch::FireBinding b;
  b.files = &card;
  agent::plain::FireResult result = agent::plain::FireResult::Held;
  b.run = [&](const agent::plain::RoutineFire& f, bool, agent::plain::FireReport& rep) {
    rep.result = result;
    if (result == agent::plain::FireResult::Held) {
      rep.output = agent::plain::RoutineOutput{f.fireAt, "held text"};
      rep.status = agent::plain::Status::fail(nimbus::orch::tx::Err::Io, "plain::deliverHeld.send");
    }
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  const FireOutcome held = sch::fire(h, req, b, kNow);
  TEST_ASSERT_TRUE(held.ok);   // in the outbox: it goes when the channel takes it
  TEST_ASSERT_TRUE(held.answered);
  result = agent::plain::FireResult::Silent;
  const FireOutcome s1 = sch::fire(h, req, b, kNow + 86400), s2 = sch::fire(h, req, b, kNow + 2 * 86400);
  TEST_ASSERT_TRUE(s1.ok && s2.ok);
  TEST_ASSERT_FALSE(s1.answered);
  TEST_ASSERT_TRUE(fnv64(s1.detail) != fnv64(s2.detail));   // silence is never "the same result again"
  // Counter: the same text twice reads as the same result.
  result = agent::plain::FireResult::Sent;
  b.run = [&](const agent::plain::RoutineFire& f, bool, agent::plain::FireReport& rep) {
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, "same"};
    return agent::plain::Status::success();
  };
  TEST_ASSERT_EQUAL(fnv64(sch::fire(h, req, b, kNow + 3 * 86400).detail), fnv64(sch::fire(h, req, b, kNow + 4 * 86400).detail));
}

void test_an_outside_output_never_enters_the_state_unmarked() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"news"})").success);
  txb::MemFiles card;
  sch::FireBinding b;
  b.files = &card;
  bool outside = false;
  b.run = [&](const agent::plain::RoutineFire& f, bool, agent::plain::FireReport& rep) {
    rep.result = agent::plain::FireResult::Sent;
    rep.output = agent::plain::RoutineOutput{f.fireAt, outside ? "from the page" : "plain"};
    if (outside) rep.outcome.end.events.push_back("change:outside");
    return agent::plain::Status::success();
  };
  LoopFireRequest req;
  req.id = h.loops[0].id;
  sch::fire(h, req, b, kNow);   // a plain output in the state
  outside = true;
  h.refuseSidecar = true;       // the mark cannot be stored
  sch::fire(h, req, b, kNow + 86400);
  std::vector<agent::plain::RoutineOutput> st;
  TEST_ASSERT_TRUE(sch::loadState(card, req.id, st));
  TEST_ASSERT_EQUAL(1, (int)st.size());
  TEST_ASSERT_EQUAL_STRING("plain", st[0].text.c_str());
  // Counter: with the mark stored the output joins the state, marked.
  h.refuseSidecar = false;
  sch::fire(h, req, b, kNow + 2 * 86400);
  TEST_ASSERT_TRUE(sch::loadState(card, req.id, st));
  TEST_ASSERT_EQUAL(2, (int)st.size());
  TEST_ASSERT_TRUE(sch::opensTainted(sch::findExtra(h.extras(), req.id), st));
}

// ---- ruling 30: a refused allocation is an error result ------------------------------------------
void test_a_refused_allocation_is_an_error_result_and_changes_nothing() {
  MemHost h;
  TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief"})").success);
  const std::string table = h.loopsFile;
  h.throwOnRead = true;
  for (const char* op : {R"({"op":"list"})", R"({"op":"create","kind":"routine","every":"daily 09:00","text":"x"})"}) {
    const ToolResult r = run(h, op);
    TEST_ASSERT_FALSE(r.success);
    TEST_ASSERT_FALSE(r.error.empty());
  }
  TEST_ASSERT_EQUAL(1, (int)h.loops.size());
  TEST_ASSERT_EQUAL_STRING(table.c_str(), h.loopsFile.c_str());
}

// Lane E2-Z8 G96: the owner's own turn may aim an entry at another allowed chat; an unattended or a
// member's turn may not; a list shows the last result.
void test_an_entry_may_target_an_allowed_chat_on_the_owners_word_and_lists_its_last_result() {
  struct AllowHost : MemHost {
    bool chatAllowed(const std::string& c) override { return c == "2002"; }
  } h;
  JsonDocument d;
  sch::CallCtx ctx;
  ctx.origin = notes::Origin::Attended;
  ctx.chatId = "1001";
  ctx.owner = true;
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief","chat":"2002"})");
  const ToolResult ok = sch::call(h, d.as<JsonObjectConst>(), ctx);
  TEST_ASSERT_TRUE_MESSAGE(ok.success, ok.error.c_str());
  TEST_ASSERT_EQUAL_STRING("2002", h.loops[0].chatId.c_str());
  TEST_ASSERT_TRUE(contains(ok.output, "-> 2002"));
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 08:00","text":"brief","chat":"3003"})");
  TEST_ASSERT_FALSE(sch::call(h, d.as<JsonObjectConst>(), ctx).success);   // not allowed
  ctx.owner = false;
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 08:00","text":"brief","chat":"2002"})");
  TEST_ASSERT_FALSE(sch::call(h, d.as<JsonObjectConst>(), ctx).success);   // not the owner's word
  TEST_ASSERT_EQUAL(1, (int)h.loops.size());
  h.loops[0].lastResult = LastResult::Fail;
  h.loops[0].lastErr = "no card";
  const ToolResult list = run(h, R"({"op":"list"})");
  TEST_ASSERT_TRUE_MESSAGE(contains(list.output, "(last fail: no card)"), list.output.c_str());
}

// E2-Z15 item 8: on the device the owner's turn sets ownerTurn (not owner, which is /remind's): an other-chat
// create succeeds, and the routine the assistant made still waits for the owner's approval.
void test_the_owners_turn_aims_at_another_chat_and_the_routine_still_waits() {
  struct AllowHost : MemHost {
    bool chatAllowed(const std::string& c) override { return c == "2002"; }
  } h;
  JsonDocument d;
  sch::CallCtx ctx;
  ctx.origin = notes::Origin::Attended;
  ctx.chatId = "1001";
  ctx.ownerTurn = true;
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 07:00","text":"brief","chat":"2002"})");
  const ToolResult ok = sch::call(h, d.as<JsonObjectConst>(), ctx);
  TEST_ASSERT_TRUE_MESSAGE(ok.success, ok.error.c_str());
  TEST_ASSERT_EQUAL_STRING("2002", h.loops[0].chatId.c_str());
  TEST_ASSERT_FALSE(h.loops[0].approved);
  ctx.ownerTurn = false;
  deserializeJson(d, R"({"op":"create","kind":"routine","every":"daily 08:00","text":"brief","chat":"2002"})");
  TEST_ASSERT_FALSE(sch::call(h, d.as<JsonObjectConst>(), ctx).success);
}

// Lane E2-HST1 (item 54, U2): in a guarded turn (it read outside content) the owner's own message may aim a reminder at another
// chat of his own, as it may set one here. Nothing else opens: another person's chat, a member's turn, a turn nobody wrote and a
// chat that is not allowed stay refused, and so does every other chat on a host that never says two chats are one person's.
struct TwoChats : MemHost {
  bool everyone = false, phone = true;   // everyone: a host that says yes to any two chats
  std::vector<std::string> told;
  bool chatAllowed(const std::string& c) override { return c == "web" || c == "2002" || (phone && c == "1001"); }
  bool samePerson(const std::string& a, const std::string& b) override {
    const auto his = [](const std::string& c) { return c == "web" || c == "1001"; };
    return everyone || a == b || (his(a) && his(b));
  }
  void waitsForOwner(const LoopRecord& l) override { told.push_back(l.id); }
};
struct PlainHost : MemHost {   // the default samePerson
  bool chatAllowed(const std::string&) override { return true; }
};
static ToolResult guarded(sch::Host& h, const std::string& turnChat, const std::string& kind, const std::string& named, bool owners = true,
                          notes::Origin o = notes::Origin::Tainted) {
  JsonDocument d;
  d["op"] = "create";
  d["kind"] = kind;
  if (kind == "routine") d["every"] = "daily 07:00";
  else d["when"] = "2026-11-17 13:00";
  d["text"] = "pay the invoice";
  if (!named.empty()) d["chat"] = named;
  sch::CallCtx ctx;
  ctx.origin = o;
  ctx.chatId = turnChat;
  ctx.ownerTurn = owners;
  ctx.outside = true;
  return sch::call(h, d.as<JsonObjectConst>(), ctx);
}
void test_a_guarded_turn_of_the_owners_reaches_his_own_other_chat_alone() {
  const char kWords[] = "chat: only the owner's own message sets another chat";
  struct Case {
    const char *what, *turn, *named;
    bool owners, everyone;
    notes::Origin origin;
    bool ok;
  };
  const Case cases[] = {{"the page names the phone", "web", "1001", true, false, notes::Origin::Tainted, true},
                        {"the phone names the page", "1001", "web", true, false, notes::Origin::Tainted, true},
                        {"another person's chat", "web", "2002", true, false, notes::Origin::Tainted, false},
                        {"a member's turn", "2002", "1001", false, false, notes::Origin::Tainted, false},
                        {"a member's turn, a host that says yes to all", "2002", "1001", false, true, notes::Origin::Tainted, false},
                        {"a turn nobody wrote", "web", "1001", true, false, notes::Origin::Unattended, false}};
  for (const Case& k : cases) {
    TwoChats h;
    h.everyone = k.everyone;
    const ToolResult r = guarded(h, k.turn, "reminder", k.named, k.owners, k.origin);
    TEST_ASSERT_EQUAL_MESSAGE(k.ok, r.success, k.what);
    TEST_ASSERT_EQUAL_MESSAGE(k.ok ? 1 : 0, (int)h.loops.size(), k.what);
    if (k.ok) TEST_ASSERT_EQUAL_STRING_MESSAGE(k.named, h.loops[0].chatId.c_str(), k.what);
    else TEST_ASSERT_EQUAL_STRING_MESSAGE(kWords, r.error.c_str(), k.what);
  }
  TwoChats off;   // his phone is not on the allow-list: the host's word stands
  off.phone = false;
  TEST_ASSERT_FALSE(guarded(off, "web", "reminder", "1001").success);
  TEST_ASSERT_EQUAL(0, (int)off.loops.size());
  PlainHost plainHost;
  TEST_ASSERT_EQUAL_STRING(kWords, guarded(plainHost, "web", "reminder", "1001").error.c_str());
  TEST_ASSERT_TRUE(guarded(plainHost, "web", "reminder", "web").success);
}
// The same guarded order with his phone named and with no chat named: one record but for its id and its chat, with the same
// approval, the same mark, the same word to the owner. What a guarded turn may not set at all stays closed in both.
void test_a_guarded_entry_for_his_other_chat_has_the_marks_it_has_here() {
  for (const bool ask : {false, true})
    for (const char* kind : {"reminder", "wakeup", "routine"}) {
      const std::string what = std::string(kind) + (ask ? ", ask first" : "");
      TwoChats here, there;
      here.ask = there.ask = ask;
      const ToolResult a = guarded(here, "web", kind, ""), b = guarded(there, "web", kind, "1001");
      TEST_ASSERT_EQUAL_MESSAGE(a.success, b.success, what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(a.error.c_str(), b.error.c_str(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(std::string(kind) == "reminder", a.success, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(here.told.size(), there.told.size(), what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(here.sidecarFile.c_str(), there.sidecarFile.c_str(), what.c_str());
      if (!a.success) continue;
      TEST_ASSERT_EQUAL_STRING_MESSAGE("1001", there.loops[0].chatId.c_str(), what.c_str());
      there.loops[0].chatId = here.loops[0].chatId;
      TEST_ASSERT_EQUAL_STRING_MESSAGE(dumpLoops(here.loops).c_str(), dumpLoops(there.loops).c_str(), what.c_str());
    }
}

// Lane E2-COPYB (review copyb-03, copyb-11): /remind's own check (agent::plain::planReminder) agrees with the schedule
// tool on the same table and clock: at the two bounds of the span (on every second of the minute), at the text's
// length limit, one short of the table's count and at it, and with no clock. The moment it sends is accepted whenever
// the check passed.
static bool remindToolAccepts(MemHost& h, const agent::plain::RemindPlan& p, const std::string& text) {
  JsonDocument d;
  d["op"] = "create";
  d["kind"] = "reminder";
  d["when"] = p.when;
  d["text"] = text;
  sch::CallCtx ctx;
  ctx.origin = notes::Origin::Attended;
  ctx.chatId = "1001";
  ctx.owner = true;
  return sch::call(h, d.as<JsonObjectConst>(), ctx).success;
}
static void test_e2copyb_remind_plan_agrees_with_the_tool_at_every_bound() {
  using C = agent::plain::RemindCheck;
  struct Case {
    long secs;
    size_t bytes;
    int stored;
    bool clock;
  };
  const Case cases[] = {
      {(long)kWakeupMinSec, 10, 0, true},       {(long)kWakeupMaxSec, 10, 0, true}, {(long)kWakeupMinSec - 60, 10, 0, true},
      {(long)kWakeupMaxSec + 60, 10, 0, true},  {90, 10, 0, true},                  {1800, (size_t)kLoopPromptMax, 0, true},
      {1800, (size_t)kLoopPromptMax + 1, 0, true}, {1800, 10, kLoopMaxCount - 1, true}, {1800, 10, kLoopMaxCount, true},
      {1800, 10, 0, false},
  };
  for (const Case& k : cases) {
    for (uint64_t sec = 0; sec < 60; sec++) {
      MemHost h;
      h.clk = {k.clock, kNow + sec};
      for (int i = 0; i < k.stored; i++) {
        LoopRecord l;
        l.id = "lpfill" + std::to_string(i);
        h.loops.push_back(l);
      }
      const agent::plain::RemindPlan p = agent::plain::planReminder(h, k.secs, k.bytes, kNow + sec);
      const std::string text(k.bytes, 'x');
      const bool ok = p.check == C::Ok;
      // Second read copyb2-06: the tool reads its clock again a moment later (2 s here: the plan's slack), and it
      // accepts exactly what the plan accepts. One exception, by design: an asked span under 2 minutes whose
      // rounded moment lands past 2 minutes (90 s) is refused by the plan on the span the person asked for.
      h.clk.now += 2;
      const bool tool = remindToolAccepts(h, p, text);
      const bool spanOnly = k.secs < (long)kWakeupMinSec && p.aheadSecs >= (long)kWakeupMinSec;
      if (!spanOnly) TEST_ASSERT_EQUAL_MESSAGE(ok, tool, (std::to_string(k.secs) + " " + p.when + " second " + std::to_string(sec)).c_str());
      const bool inSpan = k.secs >= (long)kWakeupMinSec && k.secs <= (long)kWakeupMaxSec;
      const bool expect = k.clock && inSpan && k.bytes <= (size_t)kLoopPromptMax && k.stored < kLoopMaxCount;
      TEST_ASSERT_EQUAL_MESSAGE(expect, ok, (std::to_string(k.secs) + " at second " + std::to_string(sec)).c_str());
      if (ok) TEST_ASSERT_TRUE(p.aheadSecs >= (long)kWakeupMinSec && p.aheadSecs <= (long)kWakeupMaxSec);
    }
  }
  // The text a refusal at the tool's own check would have given is never needed: a 2-minute reminder asked on the
  // last second of a minute is still at least 2 minutes and 2 seconds ahead.
  MemHost h;
  h.clk = {true, kNow + 59};
  TEST_ASSERT_TRUE(agent::plain::planReminder(h, (long)kWakeupMinSec, 5, 0).aheadSecs >= (long)kWakeupMinSec + 2);
}

// ---- E2-SAY1: the answer says when an entry really comes, what is closed to it and how often it runs ----------------
namespace {

// The quiet hours by their definition, from 22:00 to `end`, minute by minute (the oracle of the table below).
bool quietAt(int minute, int end) {
  for (int m = kQuietHoursStart; m % 1440 != end; ++m)
    if (m % 1440 == minute) return true;
  return false;
}

std::string clockOf(int minute) {
  char b[8];
  snprintf(b, sizeof b, "%02d:%02d", minute / 60 % 24, minute % 60);
  return b;
}

// A create with `args` on a table of its own; the record and the answer.
ToolResult made(MemHost& h, const std::string& args, bool ownerTurn = false) {
  h.loops.clear();
  h.sidecarFile.clear();
  JsonDocument d;
  deserializeJson(d, args);
  sch::CallCtx ctx;
  ctx.origin = notes::Origin::Attended;
  ctx.chatId = "1001";
  ctx.ownerTurn = ownerTurn;
  const ToolResult r = sch::call(h, d.as<JsonObjectConst>(), ctx);
  TEST_ASSERT_TRUE_MESSAGE(r.success, (args + " -> " + r.error).c_str());
  return r;
}

// What an answer says of the quiet hours: the time it names after "at ", "" when it says nothing of them.
std::string saidQuiet(const std::string& out, int end) {
  const size_t at = out.find("\nquiet hours 22:00-" + clockOf(end) + ": ");
  if (at == std::string::npos) return std::string();
  const std::string l = out.substr(at + 1, out.find('\n', at + 1) - at - 1);
  return l.substr(l.size() - 5);
}

}  // namespace

// Every kind at every half hour of the day, for five ends of the quiet hours, on a host where a wake-up waits and on one
// where it does not: the answer names their end exactly when the delivery waits for it (plain::quietEndAfter, what the
// outbox and the wake-up's deferral go by), and says nothing otherwise.
void test_e2say1_the_answer_says_when_an_entry_in_quiet_hours_really_comes() {
  const int ends[] = {540, 0, 375, 1380, (int)kQuietHoursStart};
  for (int end : ends)
    for (int minute = 0; minute < 1440; minute += 30)
      for (bool waits : {true, false}) {
        MemHost h;
        h.known.quietEnd = end;
        h.known.wakeupsWait = waits;
        const bool quiet = quietAt(minute, end);
        const std::string at = clockOf(minute);
        const std::string where = at + " end " + clockOf(end);
        // The epoch of the next such minute, and when the outbox lets a note of that moment go.
        const uint64_t day = kNow / 86400 * 86400 + 86400;
        const uint64_t due = day + (uint64_t)minute * 60;
        const agent::plain::QuietHours q{true, (uint16_t)end};
        const uint64_t goes = agent::plain::quietEndAfter(q, due, 0);
        TEST_ASSERT_EQUAL_MESSAGE(quiet, goes != due, where.c_str());
        const std::string truth = quiet ? clockOf((int)(goes % 86400 / 60)) : std::string();
        ToolResult r = made(h, R"({"kind":"routine","every":"daily )" + at + R"(","text":"brief"})");
        TEST_ASSERT_EQUAL_STRING_MESSAGE(truth.c_str(), saidQuiet(r.output, end).c_str(), where.c_str());
        r = made(h, R"({"kind":"routine","every":"weekly mon,thu )" + at + R"(","text":"brief"})");
        TEST_ASSERT_EQUAL_STRING_MESSAGE(truth.c_str(), saidQuiet(r.output, end).c_str(), where.c_str());
        const CivilTime c = h.epochToLocal(due);
        char when[20];
        snprintf(when, sizeof when, "%04d-%02d-%02d %s", c.year, c.month, c.day, at.c_str());
        r = made(h, std::string(R"({"kind":"wakeup","when":")") + when + R"(","text":"look again"})");
        TEST_ASSERT_EQUAL_STRING_MESSAGE(waits ? truth.c_str() : "", saidQuiet(r.output, end).c_str(), where.c_str());
        // Ruling 695 c: a reminder comes at its time, so nothing is said of it.
        r = made(h, std::string(R"({"kind":"reminder","when":")") + when + R"(","text":"tea"})");
        TEST_ASSERT_TRUE_MESSAGE(contains(r.output, when), r.output.c_str());
        TEST_ASSERT_FALSE_MESSAGE(contains(r.output, "\n"), r.output.c_str());
        // An interval runs in them too, whenever there are any.
        r = made(h, R"({"kind":"routine","every":"every 3 h","text":"brief"})");
        TEST_ASSERT_EQUAL_MESSAGE(end != kQuietHoursStart, !saidQuiet(r.output, end).empty(), where.c_str());
      }
  // An update answers as a create does; a host that knows no quiet hours names none.
  MemHost h;
  h.known.quietEnd = 540;
  const std::string id = idIn(made(h, R"({"kind":"routine","every":"daily 10:00","text":"brief"})"));
  const ToolResult moved = run(h, R"({"op":"update","id":")" + id + R"(","every":"daily 07:00"})");
  TEST_ASSERT_EQUAL_STRING("09:00", saidQuiet(moved.output, 540).c_str());
  h.known.quietEnd = -1;
  TEST_ASSERT_FALSE(contains(run(h, R"({"op":"update","id":")" + id + R"(","every":"daily 06:00"})").output, "quiet"));
}

// What the policy table closes to a routine or a wake-up is named, what it opens is not: over every tool class, the
// switch on and off. A new class with no word here does not compile.
void test_e2say1_the_answer_names_exactly_what_the_policy_row_closes() {
  static_assert(kToolUseCount == 9, "a new tool class needs its word in the schedule tool's answer and here");
  const char* const word[kToolUseCount] = {nullptr,  "file changes", "notes",           "sending files", "web search",
                                           "schedule changes", "light and sound", "settings", "notes"};
  for (bool grants : {false, true})
    for (TurnClass cls : {TurnClass::Routine, TurnClass::Wakeup}) {
      MemHost h;
      h.known.grants = grants;
      const ToolResult r = cls == TurnClass::Wakeup
                               ? made(h, std::string(R"({"kind":"wakeup","text":"look","when":")") + whenIn(h, 3600) + "\"}")
                               : made(h, R"({"kind":"routine","every":"daily 12:00","text":"look"})");
      const size_t at = r.output.find("\nclosed to it: ");
      TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, r.output.c_str());
      const std::string l = r.output.substr(at);
      UnattendedFacts f;
      f.cls = cls;
      f.routineGrants = grants;
      for (int u = 0; u < kToolUseCount; ++u) {
        if (!word[u]) continue;
        const bool twin = u == (int)ToolUse::Scratch;   // the scratchpad and the notes share a word
        const bool closed = !unattendedGranted(f, (ToolUse)u) || (twin && !unattendedGranted(f, ToolUse::Memory));
        TEST_ASSERT_EQUAL_MESSAGE(closed, contains(l, word[u]), (l + " / " + word[u]).c_str());
        if (closed) TEST_ASSERT_EQUAL_MESSAGE(l.find(word[u]), l.rfind(word[u]), l.c_str());
      }
      // What the owner's switch opens is said to open with it, for a routine alone.
      TEST_ASSERT_EQUAL_MESSAGE(cls == TurnClass::Routine && !grants, contains(l, "/loop grants on"), l.c_str());
      for (const char* paid : {"sub-agents", "images", "connected services"})
        TEST_ASSERT_EQUAL_MESSAGE(!unattendedGranted(f, ToolUse::Spend), contains(l, paid), l.c_str());
    }
}

// An interval that asks for more runs than the daily number gives says so, with the number that really happens: a day
// of ticks through the shared rules, for several intervals and daily numbers.
void test_e2say1_the_answer_says_how_many_runs_a_day_an_interval_gets() {
  for (int cap : {24, 10, 1})
    for (int minutes : {5, 10, 45, 59, 60, 61, 144, 145, 720}) {
      MemHost h;
      h.known.runsPerDay = cap;
      const ToolResult r = made(h, R"({"kind":"routine","every":"every )" + std::to_string(minutes) + R"( min","text":"look"})");
      LoopCaps caps;
      caps.maxFiresPerDay = cap;
      caps.devTokensPerDay = caps.maxTokensPerDay = UINT32_MAX;
      LoopRecord l = h.loops[0];
      l.approved = true;
      DeviceCounters dev;
      const uint64_t midnight = kNow / 86400 * 86400;
      l.nextRun = midnight;
      int runs = 0;
      uint64_t blockedAt = 0;
      for (uint64_t t = midnight; t < midnight + 86400; t += 60) {
        dev.firesInWindow = 0;
        const FireDecision d = evaluate(l, dev, caps, t, true, true);
        if (d == FireDecision::BlockedLoopFires && !blockedAt) blockedAt = t;
        if (d != FireDecision::Fire) continue;
        ++runs;
        claimFire(l, dev, t, nextIntervalEpoch(l.sched, t));
      }
      const std::string said = "\nmax " + std::to_string(cap) + " runs a day: ";
      TEST_ASSERT_EQUAL_MESSAGE(blockedAt != 0, contains(r.output, said), r.output.c_str());
      if (!blockedAt) continue;
      TEST_ASSERT_EQUAL(cap, runs);
      const uint32_t after = (uint32_t)(blockedAt - midnight);
      const std::string span = after % 3600 ? std::to_string(after / 60) + " min" : std::to_string(after / 3600) + " h";
      TEST_ASSERT_TRUE_MESSAGE(contains(r.output, "used up after " + span + ", then none until midnight"), r.output.c_str());
    }
}

// A standing rule of the owner's that stops an entry is told when it is made: on which of its days, and in the owner's own
// words only in the owner's own turn. The days are the ones the gate itself blocks (standingBlocksFire).
void test_e2say1_the_answer_names_the_standing_rule_that_stops_an_entry() {
  const std::string everyDay = "never ask about duolingo", workdays = "stop the train brief on workdays";
  const char* const names[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
  struct Case {
    const char* args;
    const char* text;
    uint8_t mask;
  };
  const Case cases[] = {
      {R"({"kind":"routine","every":"daily 08:00","text":"check the Duolingo streak"})", "check the Duolingo streak", 0x7F},
      {R"({"kind":"routine","every":"daily 08:00","text":"send the train brief"})", "send the train brief", 0x7F},
      {R"({"kind":"routine","every":"weekly fri,sat 08:00","text":"send the train brief"})", "send the train brief", 0x60},
      {R"({"kind":"routine","every":"weekly sat,sun 08:00","text":"send the train brief"})", "send the train brief", 0x41},
      {R"({"kind":"routine","every":"every 3 h","text":"send the train brief"})", "send the train brief", 0x7F},
      {R"({"kind":"routine","every":"daily 08:00","text":"water the plants"})", "water the plants", 0x7F},
  };
  const std::vector<std::string> rules = {everyDay, workdays};
  for (const Case& c : cases)
    for (bool owner : {true, false}) {
      MemHost h;
      h.known.standing = rules;
      const ToolResult r = made(h, c.args, owner);
      std::string days, rule;
      int blocked = 0, all = 0;
      for (int i = 1; i <= 7; ++i) {   // Monday first, as the schedule's own words
        const int d = i % 7;
        if (!(c.mask & (1u << d))) continue;
        ++all;
        const StandingBlock b = standingBlocksFire(rules, c.text, sch::nameFor(c.text), d);
        if (!b.blocked) continue;
        ++blocked;
        rule = b.rule;
        days += (days.empty() ? "" : ",") + std::string(names[d]);
      }
      const bool said = contains(r.output, "\na standing rule stops it");
      TEST_ASSERT_EQUAL_MESSAGE(blocked > 0, said, r.output.c_str());
      if (!blocked) continue;
      TEST_ASSERT_EQUAL_MESSAGE(blocked < all, contains(r.output, "stops it on " + days), r.output.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(owner, contains(r.output, rule), r.output.c_str());
    }
  // A wake-up is one day; a reminder is the person's own words, so no rule stops it and none is named.
  MemHost h;
  h.known.standing = rules;
  const std::string when = whenIn(h, 3600);   // a Tuesday
  TEST_ASSERT_TRUE(contains(made(h, R"({"kind":"wakeup","when":")" + when + R"(","text":"send the train brief"})").output,
                            "\na standing rule stops it"));
  TEST_ASSERT_FALSE(contains(made(h, R"({"kind":"reminder","when":")" + when + R"(","text":"send the train brief"})").output,
                             "standing"));
}

// A wake-up that waits for the end of quiet hours runs on the day they end: the rule that names days is asked for that day.
// At every hour of a week, on a host where a wake-up waits and on one where it runs at its own time.
void test_e2say1_a_waiting_wakeup_is_judged_by_the_day_it_runs() {
  const std::string rule = "stop the train brief on workdays";
  for (bool waits : {true, false})
    for (int hour = 1; hour < 7 * 24; ++hour) {
      MemHost h;
      h.known.standing = {rule};
      h.known.quietEnd = 540;
      h.known.wakeupsWait = waits;
      const std::string when = whenIn(h, (uint64_t)hour * 3600);
      const uint64_t set = kNow + (uint64_t)hour * 3600;
      const uint64_t runs = waits ? agent::plain::quietEndAfter(agent::plain::QuietHours{true, 540}, set, 0) : set;
      const int day = civilFromDays((uint32_t)(runs / 86400)).wday;
      const ToolResult r = made(h, R"({"kind":"wakeup","when":")" + when + R"(","text":"send the train brief"})");
      TEST_ASSERT_EQUAL_MESSAGE(day >= 1 && day <= 5, contains(r.output, "\na standing rule stops it"), (when + r.output).c_str());
    }
}

// A record the host keeps for itself (the earlier engine's upkeep) takes no place from the person's own entries.
void test_e2say1_a_reserved_record_takes_no_place() {
  MemHost h;
  h.maxN = 3;
  h.reservedIds = {"dream"};
  LoopRecord dream;
  dream.id = "dream";
  h.loops.push_back(dream);
  for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE(run(h, R"({"op":"create","kind":"routine","every":"daily 10:00","text":"look"})").success);
  const ToolResult full = run(h, R"({"op":"create","kind":"routine","every":"daily 10:00","text":"look"})");
  TEST_ASSERT_EQUAL_STRING("max 3 entries", full.error.c_str());
}

// ---- E2-SAY1: a due entry on the loops tick ------------------------------------------------------------------------
// Ruling 695 c: what bounds the assistant's own runs never holds a reminder back; what would make it wrong still does.
void test_e2say1_only_the_bounds_on_the_assistants_own_runs_let_a_reminder_pass() {
  for (int i = 0; i <= (int)FireDecision::BlockedNoClock; ++i) {
    const FireDecision d = (FireDecision)i;
    const bool bound = d == FireDecision::BlockedLoopFires || d == FireDecision::BlockedLoopTokens ||
                       d == FireDecision::BlockedRateWindow || d == FireDecision::BlockedDeviceTokens;
    TEST_ASSERT_EQUAL_MESSAGE((int)(bound ? FireDecision::Fire : d), (int)sch::reminderDecision(d), fireReasonSlug(d));
  }
  // The claim of a reminder counts nowhere; a routine's counts in both, and both advance.
  LoopRecord l;
  DeviceCounters dev;
  l.firesToday = 3;
  dev.firesInWindow = 5;
  sch::claimDue(l, dev, kNow, kNow + 60, true);
  TEST_ASSERT_EQUAL(3, l.firesToday);
  TEST_ASSERT_EQUAL(5, dev.firesInWindow);
  TEST_ASSERT_EQUAL_UINT64(kNow, l.lastRun);
  TEST_ASSERT_EQUAL_UINT64(kNow + 60, l.nextRun);
  sch::claimDue(l, dev, kNow, kNow + 60, false);
  TEST_ASSERT_EQUAL(4, l.firesToday);
  TEST_ASSERT_EQUAL(6, dev.firesInWindow);
}

void test_e2say1_a_due_reminder_is_read_from_its_side_entry_and_only_then() {
  std::vector<sch::Extra> ex(2);
  ex[0].id = "lp000001";
  ex[0].kind = sch::Kind::Reminder;
  ex[1].id = "lp000002";
  ex[1].kind = sch::Kind::Wakeup;
  MemHost h;
  h.sidecarFile = sch::dumpSidecar(ex);
  h.throwOnRead = true;   // a read before a one-time entry is due fails the test
  const auto reminder = [&](const LoopRecord& e, uint64_t now) { return sch::dueReminder(h, e, now); };
  LoopRecord l;
  l.id = "lp000001";
  l.createdBy = CreatedBy::Agent;
  for (SchedKind k : {SchedKind::Interval, SchedKind::Daily, SchedKind::Weekly}) {
    l.sched.kind = k;
    l.nextRun = kNow - 1;
    TEST_ASSERT_FALSE(reminder(l, kNow));
  }
  l.sched.kind = SchedKind::Once;
  l.nextRun = kNow + 1;
  TEST_ASSERT_FALSE(reminder(l, kNow));
  h.throwOnRead = false;
  l.nextRun = kNow;
  TEST_ASSERT_TRUE(reminder(l, kNow));
  l.id = "lp000002";
  TEST_ASSERT_FALSE(reminder(l, kNow));
  // Unreadable: an old record's reading. The owner's own one-time entry is a reminder, the assistant's is not.
  h.sidecarFile = "{";
  TEST_ASSERT_FALSE(reminder(l, kNow));
  l.createdBy = CreatedBy::Owner;
  TEST_ASSERT_TRUE(reminder(l, kNow));
}

// An entry a standing rule holds back is told to the owner once: not again on the next try, nor after a restart; again
// after it ran, or with a new text. The list says it too.
void test_e2say1_an_entry_held_by_a_rule_is_told_once() {
  MemHost h;
  const std::string id = idIn(made(h, R"({"kind":"routine","every":"daily 08:00","text":"check the Duolingo streak"})"));
  LoopRecord& l = h.loops[0];
  l.approved = true;
  l.firesToday = 2;
  const std::vector<std::string> duolingo = {"never ask about duolingo"}, chess = {"never ask about chess"};
  TEST_ASSERT_TRUE(sch::holdByRule(l, kNow + 3600, duolingo));
  TEST_ASSERT_EQUAL_UINT64(kNow + 3600, l.nextRun);
  TEST_ASSERT_EQUAL(2, l.firesToday);
  TEST_ASSERT_FALSE(sch::holdByRule(l, kNow + 7200, duolingo));
  std::vector<LoopRecord> back;
  TEST_ASSERT_TRUE(loadLoops(dumpLoops(h.loops), back));   // a restart
  TEST_ASSERT_FALSE(sch::holdByRule(back[0], kNow + 7200, duolingo));
  TEST_ASSERT_TRUE(contains(run(h, R"({"op":"list"})").output, "(last held by a standing rule)"));   // said of the past
  // It ran: a later hold is a new one.
  onFireResult(back[0], true, TokenUsage{}, 7, kNow);
  noteFireError(back[0], true, "");
  TEST_ASSERT_TRUE(sch::holdByRule(back[0], kNow + 9000, duolingo));
  // A new text is a new entry to the rule; a new time alone is not.
  TEST_ASSERT_TRUE(run(h, R"({"op":"update","id":")" + id + R"(","every":"daily 09:00"})").success);
  TEST_ASSERT_FALSE(sch::holdByRule(h.loops[0], kNow + 9000, duolingo));
  TEST_ASSERT_TRUE(run(h, R"({"op":"update","id":")" + id + R"(","text":"check the chess streak"})").success);
  TEST_ASSERT_FALSE(contains(run(h, R"({"op":"list"})").output, "held"));
  TEST_ASSERT_TRUE(sch::holdByRule(h.loops[0], kNow + 9000, chess));
  // The owner's line names the entry and the rule, whole up to a length and cut on a character boundary after it.
  const std::string line = sch::heldByRuleLine(h.loops[0], "never ask about chess", 3);
  TEST_ASSERT_TRUE_MESSAGE(contains(line, "check the chess streak") && contains(line, "\"never ask about chess\""), line.c_str());
  TEST_ASSERT_TRUE_MESSAGE(contains(line, "send /prefs remove p3, or remove the rule under Standing rules on the Memory page."), line.c_str());
  std::string rule;
  while (rule.size() < 1000) rule += "\xe2\x82\xac";
  const std::string cut = sch::heldByRuleLine(h.loops[0], rule, 0);
  TEST_ASSERT_TRUE(nimbus::utf8Valid(cut));
  TEST_ASSERT_TRUE_MESSAGE(cut.size() < 500 && contains(cut, "...\""), cut.c_str());
  TEST_ASSERT_FALSE(contains(cut, "/prefs remove"));   // no number known: the page alone
}

// Nobody is told of an entry that goes ahead by itself: one with a day of the week that no rule names. For each kind of
// schedule and each day of a weekly one, against the rule function itself.
void test_e2say1_an_entry_with_a_free_day_is_not_told_of() {
  const std::vector<std::string> workdays = {"stop the train brief on workdays"};
  for (SchedKind k : {SchedKind::Interval, SchedKind::Daily, SchedKind::Once, SchedKind::Weekly})
    for (int mask = 1; mask < 128; ++mask) {
      LoopRecord l;
      l.name = l.prompt = "send the train brief";
      l.sched.kind = k;
      l.sched.weekMask = (uint8_t)mask;
      const bool weekend = k != SchedKind::Weekly || (mask & 0x41);
      TEST_ASSERT_EQUAL(!weekend, sch::holdByRule(l, kNow + 3600, workdays));
      TEST_ASSERT_EQUAL((int)LastResult::Skipped, (int)l.lastResult);   // held, and the list says so
    }
}

// A hold on some days only has a mark of its own: when the rules leave it no day later on, that first hold for good is told.
void test_e2say1_a_hold_for_good_is_told_after_a_hold_on_some_days() {
  const std::vector<std::string> workdays = {"stop the train brief on workdays"}, all = {"stop the train brief on workdays", "never mention the train brief"};
  MemHost h;
  const std::string id = idIn(made(h, R"({"kind":"routine","every":"daily 13:00","text":"send the train brief"})"));
  LoopRecord& l = h.loops[0];
  l.approved = true;
  TEST_ASSERT_FALSE(sch::holdByRule(l, kNow + 3600, workdays));
  TEST_ASSERT_TRUE(contains(run(h, R"({"op":"list"})").output, "(last held by a standing rule)"));
  std::vector<LoopRecord> back;
  TEST_ASSERT_TRUE(loadLoops(dumpLoops(h.loops), back));   // a restart
  TEST_ASSERT_TRUE(sch::holdByRule(back[0], kNow + 7200, all));
  TEST_ASSERT_FALSE(sch::holdByRule(back[0], kNow + 9000, all));
  // The mark of either kind goes with a new text and with the skip of a day's limit.
  for (const auto* rules : {&workdays, &all}) {
    (void)sch::holdByRule(l, kNow + 9000, *rules);
    LoopRecord skipped = l;
    (void)onCeilingSkip(skipped, kNow);
    TEST_ASSERT_EQUAL_STRING("", skipped.lastErr.c_str());
    TEST_ASSERT_TRUE(run(h, R"({"op":"update","id":")" + id + R"(","text":"send the train brief )" + std::to_string(rules->size()) + R"("})").success);
    TEST_ASSERT_FALSE(contains(run(h, R"({"op":"list"})").output, "held"));
  }
}

// Whether a rule holds a due entry: by the day it is, and for a daily or weekly one by its slot's day as well (nothing was
// checked over midnight). For every pair of days and each kind of schedule, against the rule function itself.
void test_e2say1_a_slot_is_held_by_the_rule_of_its_own_day() {
  const std::vector<std::string> workdays = {"stop the train brief on workdays"};
  const auto stops = [](int d) { return d < 0 || (d >= 1 && d <= 5); };
  for (SchedKind k : {SchedKind::Interval, SchedKind::Daily, SchedKind::Once, SchedKind::Weekly})
    for (int today = -1; today < 7; ++today)
      for (int slot = -1; slot < 7; ++slot) {
        LoopRecord l;
        l.name = l.prompt = "send the train brief";
        l.sched.kind = k;
        const bool wall = k == SchedKind::Daily || k == SchedKind::Weekly;
        const bool want = stops(today) || (wall && slot >= 0 && stops(slot));
        const StandingBlock b = sch::ruleHolds(l, workdays, today, slot);
        TEST_ASSERT_EQUAL_MESSAGE(want, b.blocked, (std::to_string((int)k) + " " + std::to_string(today) + " " + std::to_string(slot)).c_str());
        if (want) TEST_ASSERT_EQUAL_STRING(workdays[0].c_str(), b.rule.c_str());
      }
}

// Finding time-memory-settings 5's class: a change of the time zone moves wall-clock schedules alone, and never a due one.
void test_e2say1_a_time_zone_change_moves_wall_clock_schedules_alone() {
  for (SchedKind k : {SchedKind::Interval, SchedKind::Daily, SchedKind::Weekly, SchedKind::Once})
    for (int64_t off : {-60, 0, 60}) {
      LoopRecord l;
      l.sched.kind = k;
      l.nextRun = (uint64_t)((int64_t)kNow + off);
      const bool wall = k == SchedKind::Daily || k == SchedKind::Weekly;
      TEST_ASSERT_EQUAL(wall && off > 0, sch::movesWithTimeZone(l, kNow));
      l.nextRun = 0;   // not computed yet (the clock was not set)
      TEST_ASSERT_EQUAL(wall, sch::movesWithTimeZone(l, kNow));
    }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_e2copyb_remind_plan_agrees_with_the_tool_at_every_bound);
  RUN_TEST(test_e2say1_the_answer_says_when_an_entry_in_quiet_hours_really_comes);
  RUN_TEST(test_e2say1_the_answer_names_exactly_what_the_policy_row_closes);
  RUN_TEST(test_e2say1_the_answer_says_how_many_runs_a_day_an_interval_gets);
  RUN_TEST(test_e2say1_the_answer_names_the_standing_rule_that_stops_an_entry);
  RUN_TEST(test_e2say1_a_waiting_wakeup_is_judged_by_the_day_it_runs);
  RUN_TEST(test_e2say1_a_reserved_record_takes_no_place);
  RUN_TEST(test_e2say1_an_entry_with_a_free_day_is_not_told_of);
  RUN_TEST(test_e2say1_only_the_bounds_on_the_assistants_own_runs_let_a_reminder_pass);
  RUN_TEST(test_e2say1_a_due_reminder_is_read_from_its_side_entry_and_only_then);
  RUN_TEST(test_e2say1_an_entry_held_by_a_rule_is_told_once);
  RUN_TEST(test_e2say1_a_hold_for_good_is_told_after_a_hold_on_some_days);
  RUN_TEST(test_e2say1_a_slot_is_held_by_the_rule_of_its_own_day);
  RUN_TEST(test_e2say1_a_time_zone_change_moves_wall_clock_schedules_alone);
  RUN_TEST(test_loops_json_written_by_the_tool_is_v511_bytes);
  RUN_TEST(test_e2par1_the_owner_is_told_when_a_record_waits_for_him);
  RUN_TEST(test_sidecar_round_trip_and_orphans_are_dropped_on_the_next_write);
  RUN_TEST(test_an_id_with_no_entry_is_an_old_record);
  RUN_TEST(test_write_order_and_refused_writes);
  RUN_TEST(test_a_reminder_fire_delivers_its_text_byte_for_byte_with_no_provider_request);
  RUN_TEST(test_counter_a_routine_fire_runs_the_routine);
  RUN_TEST(test_lifecycle_over_10_seeds_changes_only_the_named_id);
  RUN_TEST(test_the_state_file_survives_a_torn_write);
  RUN_TEST(test_a_text_over_the_limit_is_refused_never_cut);
  RUN_TEST(test_a_turn_no_person_started_lists_and_sets_reminders_only);
  RUN_TEST(test_counter_an_attended_turn_does_all_four);
  RUN_TEST(test_update_keeps_id_and_counters_and_a_routine_change_needs_approval_again);
  RUN_TEST(test_ask_first_holds_a_reminder_for_approval);
  RUN_TEST(test_reminder_bounds_are_named_and_reminders_count_against_the_loop_cap);
  RUN_TEST(test_parse_when_every_and_the_name);
  RUN_TEST(test_the_schema_offers_exactly_the_arguments_read);
  RUN_TEST(test_a_fire_after_outside_content_opens_the_next_fire_tainted);
  RUN_TEST(test_a_refused_state_save_never_unmarks_an_outside_output);
  RUN_TEST(test_a_routine_with_no_card_is_skipped_and_a_reminder_still_goes);
  RUN_TEST(test_a_routine_fire_keeps_the_routine_ceiling);
  RUN_TEST(test_a_refused_allocation_is_an_error_result_and_changes_nothing);
  RUN_TEST(test_an_entry_may_target_an_allowed_chat_on_the_owners_word_and_lists_its_last_result);
  RUN_TEST(test_the_owners_turn_aims_at_another_chat_and_the_routine_still_waits);
  RUN_TEST(test_a_guarded_turn_of_the_owners_reaches_his_own_other_chat_alone);
  RUN_TEST(test_a_guarded_entry_for_his_other_chat_has_the_marks_it_has_here);
  RUN_TEST(test_an_unreadable_sidecar_is_never_rewritten_and_never_guessed_past);
  RUN_TEST(test_a_new_entry_never_inherits_an_orphan_with_its_id);
  RUN_TEST(test_update_arguments_of_the_wrong_type_or_word_are_refused);
  RUN_TEST(test_the_fire_outcome_reads_held_as_ok_and_silence_as_no_repeat);
  RUN_TEST(test_an_outside_output_never_enters_the_state_unmarked);
  return UNITY_END();
}
