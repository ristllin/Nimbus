// test_plain_chat_commands - where each owner command goes on an engine-2 device (lane E2-CHAT,
// nimbus/harness/plain/chat_commands.h). None reaches the model: every verb of the device's one
// command table (nimbus::orch::kCommandVerbs) has a route, and a verb added to the table with no
// route here fails the walk.
#include <unity.h>

#include <map>
#include <set>
#include <string>

#include "../support/tx_battery/mem_files.h"
#include "nimbus/harness/plain/chat_commands.h"

namespace plain = agent::plain;
using R = plain::ChatCommandRoute;

namespace {

R routeOf(const std::string& text) { return plain::chatCommandRoute(nimbus::orch::parseCommand(text)); }

struct Expect {
  const char* verb;
  R route;
};
// Every verb of the table and its route (a bare command).
constexpr Expect kExpected[] = {
    {"help", R::Shared},   {"start", R::Shared},   {"update", R::Shared},    {"loops", R::Shared},
    {"loop", R::Shared},   {"compact", R::Compact}, {"skill", R::Shared},    {"fetch", R::Shared},
    {"remind", R::Shared}, {"clear", R::Clear},     {"mcp", R::Shared},      {"play", R::Shared},
    {"prefs", R::Shared},  {"usage", R::Shared},    {"budget", R::BudgetView}, {"model", R::Shared},
    {"ota", R::Shared},    {"ok", R::Shared},       {"no", R::Shared},
};

}  // namespace

void setUp() {}
void tearDown() {}

static void test_every_verb_of_the_table_has_its_route() {
  TEST_ASSERT_EQUAL(nimbus::orch::kCommandVerbCount, sizeof(kExpected) / sizeof(kExpected[0]));
  for (const nimbus::orch::CommandVerb& v : nimbus::orch::kCommandVerbs) {
    const Expect* e = nullptr;
    for (const Expect& x : kExpected)
      if (std::string(x.verb) == v.verb) e = &x;
    TEST_ASSERT_NOT_NULL_MESSAGE(e, v.verb);   // a new verb needs its engine-2 route
    const R r = routeOf(std::string("/") + v.verb);
    TEST_ASSERT_TRUE_MESSAGE(r != R::Unknown, v.verb);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(plain::chatCommandRouteSlug(e->route), plain::chatCommandRouteSlug(r), v.verb);
  }
}

static void test_arguments_and_spellings() {
  TEST_ASSERT_TRUE(routeOf("/budget anthropic 30") == R::Shared);   // a limit change: lane BUD's handler
  TEST_ASSERT_TRUE(routeOf("/budget confirm") == R::Shared);
  TEST_ASSERT_TRUE(routeOf("  /budget  ") == R::BudgetView);
  TEST_ASSERT_TRUE(routeOf("/clear yes") == R::Clear);
  TEST_ASSERT_TRUE(routeOf("/Compact@NimbusBot") == R::Compact);
  TEST_ASSERT_TRUE(routeOf("/stop") == R::Unknown);     // not a command on either engine: "try /help"
  TEST_ASSERT_TRUE(routeOf("/updates") == R::Unknown);  // exact verbs only
  TEST_ASSERT_FALSE(nimbus::orch::parseCommand("clear the table").isCommand);   // plain text is a turn
}


// ---- /clear's generation file (lane E2-FIX2B, finding P7) ---------------------------------------
namespace {

// The card store with a read that answers nothing (a bad read, a refused allocation) and a listing
// that may fail as well.
struct FlakyFiles : txb::MemFiles {
  bool refuseReads = false, refuseList = false;
  bool readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) override {
    got = 0;
    if (refuseReads) return false;
    return txb::MemFiles::readAt(path, offset, buf, want, got);
  }
  bool list(const std::string& dir, std::vector<std::string>& names) override {
    names.clear();
    if (refuseList) return false;
    return txb::MemFiles::list(dir, names);
  }
};

}  // namespace

// Before: the number was rewritten in place and any failed read was generation 0, so a cut or one
// bad read reopened the oldest conversation and the next /clear reused a number. Now: written whole
// and renamed; a read that cannot tell is Unknown, never 0.
static void test_the_generation_survives_a_cut_and_a_bad_read_is_never_zero() {
  FlakyFiles f;
  uint32_t g = 7;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Absent, (int)plain::readGeneration(f, "web", g));   // never cleared
  TEST_ASSERT_EQUAL(0u, g);
  TEST_ASSERT_TRUE(plain::writeGeneration(f, "web", 3));
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(3u, g);
  // A cut inside the next write: the temp is torn, the number stays 3.
  f.files["/mem/tx/web.gen.tmp"] = "";
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(3u, g);
  // A cut between the temp's write and its rename (the target already removed): the temp is whole.
  f.files.erase("/mem/tx/web.gen");
  f.files["/mem/tx/web.gen.tmp"] = "4\n";
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(4u, g);
  // A read that answers nothing is Unknown (the file is listed), never 0.
  f.refuseReads = true;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Unknown, (int)plain::readGeneration(f, "web", g));
  f.refuseList = true;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Unknown, (int)plain::readGeneration(f, "voice", g));   // no proof of absence
  f.refuseReads = f.refuseList = false;
  // An empty file (an older build's cut in place) is Unknown, not 0.
  f.files["/mem/tx/tg.gen"] = "";
  TEST_ASSERT_EQUAL((int)plain::GenRead::Unknown, (int)plain::readGeneration(f, "tg", g));
}

// The neighbor: an older build's file ("1", no line end) still reads, and a write refused at the
// rename leaves a whole temp that the next read takes.
static void test_an_older_generation_file_reads_and_a_refused_rename_keeps_the_new_number() {
  FlakyFiles f;
  f.files["/mem/tx/web.gen"] = "1";
  uint32_t g = 0;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(1u, g);
  f.refuseRename = true;
  TEST_ASSERT_FALSE(plain::writeGeneration(f, "web", 2));
  f.refuseRename = false;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(2u, g);
  f.files["/mem/tx/x.gen"] = "12abc";
  TEST_ASSERT_EQUAL((int)plain::GenRead::Unknown, (int)plain::readGeneration(f, "x", g));
}

// ---- lane E2-FIX3 (findings R2 and R4) ------------------------------------------------------------
namespace {

constexpr const char* kTmp = "/mem/tx/web.gen.tmp";
constexpr const char* kMain = "/mem/tx/web.gen";

// What a cut, an older build or a bad card can leave in each of the two files. nullptr: absent.
constexpr const char* kTmpStates[] = {nullptr, "", "1", "12", "x\n", "9\n"};
constexpr const char* kMainStates[] = {nullptr, "", "4", "4\n", "abc", "4x\n"};

bool mainParses(const char* m) { return m && (std::string(m) == "4" || std::string(m) == "4\n"); }

}  // namespace

// Every pair of temp and main file a cut or an older build can leave: the next message is answered
// (a number is read) unless the main file itself does not read as a number; then /clear moves the
// chat to a number no transcript on the card holds, the number reads back, and the next message is
// answered. Before: a torn temp beside an absent main file refused every message, and /clear too.
static void test_every_torn_state_of_the_generation_files_lets_the_chat_go_on() {
  for (const char* t : kTmpStates)
    for (const char* m : kMainStates) {
      FlakyFiles f;
      if (t) f.files[kTmp] = t;
      if (m) f.files[kMain] = m;
      f.files["/mem/tx/web_c1/seg-00001.jsonl"] = "x\n";   // conversations already used
      f.files["/mem/tx/web_c4/seg-00001.jsonl"] = "x\n";
      f.files["/mem/tx/web_c5/seg-00001.jsonl"] = "x\n";
      const std::string what = std::string("tmp=") + (t ? t : "(none)") + " main=" + (m ? m : "(none)");
      uint32_t g = 77;
      const plain::GenRead r = plain::readGeneration(f, "web", g);
      const bool tmpWhole = t && std::string(t) == "9\n";
      if (tmpWhole) {
        TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)r, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(9u, g, what.c_str());
      } else if (mainParses(m)) {
        TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)r, what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(4u, g, what.c_str());
      } else if (!m) {
        TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Absent, (int)r, what.c_str());   // a chat never cleared
        TEST_ASSERT_EQUAL_MESSAGE(0u, g, what.c_str());
        TEST_ASSERT_TRUE_MESSAGE(f.files.find(kTmp) == f.files.end(), what.c_str());   // the leftover is cleared
      } else {
        TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Unknown, (int)r, what.c_str());   // the one "cannot tell"
      }
      // /clear: never a number a transcript holds, and above the number read.
      uint32_t next = 0;
      TEST_ASSERT_TRUE_MESSAGE(plain::freeGeneration(f, "web", r == plain::GenRead::Unknown ? 0 : g, next), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(next != 1 && next != 4 && next != 5, what.c_str());
      if (r != plain::GenRead::Unknown) TEST_ASSERT_TRUE_MESSAGE(next > g, what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(plain::storeGeneration(f, "web", next), what.c_str());
      uint32_t back = 0;
      TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", back), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(next, back, what.c_str());
    }
}

// A folder that cannot be listed cannot be ruled out: no number is handed out.
static void test_a_folder_that_cannot_be_told_hands_out_no_number() {
  FlakyFiles f;
  f.refuseList = true;
  uint32_t next = 0;
  TEST_ASSERT_FALSE(plain::freeGeneration(f, "web", 2, next));
  f.refuseList = false;
  TEST_ASSERT_TRUE(plain::freeGeneration(f, "web", 2, next));
  TEST_ASSERT_EQUAL(3u, next);
}

// R4: a /clear whose write the card refused did not happen: the card still holds the old number,
// so the device keeps it too. Before: the device moved to the next number in RAM only, and after a
// restart the same number was handed out again over the turns stored under it.
static void test_a_refused_clear_write_keeps_the_number() {
  FlakyFiles f;
  TEST_ASSERT_TRUE(plain::writeGeneration(f, "web", 2));
  f.refuseWholeWrites = true;
  TEST_ASSERT_FALSE(plain::storeGeneration(f, "web", 3));
  f.refuseWholeWrites = false;
  uint32_t g = 0;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(2u, g);
  // A torn temp (a cut inside the write) did not happen either.
  f.files[kTmp] = "3";
  f.refuseRename = true;
  f.refuseWholeWrites = true;
  TEST_ASSERT_FALSE(plain::storeGeneration(f, "web", 3));
  f.refuseWholeWrites = false;
  // A refused rename over a whole temp did happen: the temp is the number in force.
  TEST_ASSERT_TRUE(plain::storeGeneration(f, "web", 3));
  f.refuseRename = false;
  TEST_ASSERT_EQUAL((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g));
  TEST_ASSERT_EQUAL(3u, g);
}

// Lane E2-FIX5, finding L1: the newest whole number always wins. Every state a refused or cut rename
// can leave (the main file only; the whole temp only, after the card's rename removed the main file
// and then refused; the whole temp beside an older main file), then the next /clear's temp write cut
// at every length, or the next rename refused: the number read afterwards is the one in force before
// or the new one, never a lower one. Before: the temp-only state lost its number (Absent, 0) when the
// next temp write was cut, which would bring back the first conversation.
namespace {
struct CutFiles : FlakyFiles {
  long cutAt = -1;   // the next whole write lands this many bytes, then the power is cut (false)
  bool writeWhole(const std::string& path, const std::string& data) override {
    if (cutAt < 0) return FlakyFiles::writeWhole(path, data);
    files[path] = data.substr(0, (size_t)cutAt);
    cutAt = -1;
    return false;
  }
};
}  // namespace

static void test_the_newest_whole_generation_wins_after_any_cut_of_the_next_clear() {
  struct Start {
    const char* main;
    const char* tmp;
  };
  const Start starts[] = {{"5\n", nullptr}, {nullptr, "5\n"}, {"4\n", "5\n"}};
  for (const Start& st : starts)
    for (long cut = -2; cut <= 2; ++cut) {   // -2: the rename refused; -1: no fault; 0..2: a cut write
      CutFiles f;
      if (st.main) f.files[kMain] = st.main;
      if (st.tmp) f.files[kTmp] = st.tmp;
      const std::string what = std::string("main=") + (st.main ? st.main : "-") + " tmp=" + (st.tmp ? st.tmp : "-") +
                               " cut=" + std::to_string(cut);
      uint32_t g = 0;
      TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(5u, g, what.c_str());
      f.cutAt = cut >= 0 ? cut : -1;
      f.refuseRename = cut == -2;
      const bool stored = plain::storeGeneration(f, "web", 6);
      f.refuseRename = false;
      uint32_t back = 0;
      TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", back), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(stored ? 6u : 5u, back, what.c_str());
      // And the /clear after that (no fault) moves on from there.
      TEST_ASSERT_TRUE_MESSAGE(plain::storeGeneration(f, "web", back + 1), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE((int)plain::GenRead::Value, (int)plain::readGeneration(f, "web", g), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(back + 1, g, what.c_str());
    }
}

// Lane E2-Z3 (G103): engine 1's nightly upkeep record ("dream", kept in /data/loops.json for the way back)
// is hidden on engine 2: /loops, the web Loops tab and every /loop action pass it by as no routine.
static void test_the_upkeep_routine_is_hidden_on_engine_2() {
  TEST_ASSERT_TRUE(agent::plain::routineHidden("dream"));
  TEST_ASSERT_FALSE(agent::plain::routineHidden("lp00ab12"));
  TEST_ASSERT_FALSE(agent::plain::routineHidden(""));
  TEST_ASSERT_FALSE(agent::plain::routineHidden("dreamy"));
}

// Lane E2-Z3 (G99), then E2-COPYB (the owner's copy pass): /remind says the clock time, the span in words and how
// to cancel with the command /help names; a refusal is chosen from what the device knows before the schedule tool
// runs (the clock, the distance, the length, the count), never from the tool's words.
static void test_remind_replies_say_the_time_and_choose_a_refusal_by_fact() {
  TEST_ASSERT_EQUAL_STRING("Reminder set for 14:30 (in 30 min): take the cake out. To cancel it, send /loop delete lp00ab12.",
                           agent::plain::remindSetLine(1800, "14:30", "take the cake out", "lp00ab12").c_str());
  TEST_ASSERT_EQUAL_STRING("Reminder set for 16:05 (in 2 h 5 min): x. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(7500, "16:05", "x", "a").c_str());
  TEST_ASSERT_EQUAL_STRING("Reminder set for 17:00 (in 3 h): call Sam. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(10800, "17:00", "call Sam.", "a").c_str());
  TEST_ASSERT_EQUAL_STRING("Reminder set for 2026-12-17 09:00 (in 2 days): x. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(2 * 86400 + 60, "2026-12-17 09:00", "x", "a").c_str());
  TEST_ASSERT_EQUAL_STRING("Reminder set for 09:00 (in 1 day): x. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(86400, "09:00", "x", "a").c_str());
  // Third read copyb3-02: "/remind 30m" asked at second 10 (the moment 50 s further) says the asked 30 min; a moment
  // moved more than a minute (a clock change) says its own span.
  TEST_ASSERT_EQUAL(1800, agent::plain::remindSpanToSay(1800, 1850));
  TEST_ASSERT_EQUAL(1800, agent::plain::remindSpanToSay(1800, 1741));
  TEST_ASSERT_EQUAL(5400, agent::plain::remindSpanToSay(1800, 5400));
  TEST_ASSERT_EQUAL_STRING("Reminder set for 10:31 (in 30 min): tea. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(agent::plain::remindSpanToSay(1800, 1850), "10:31", "tea", "a").c_str());
  // Second read copyb2-03: "/remind 7d" is 7 days on every second of the minute (the moment is up to 59 s short).
  for (long short_by = 0; short_by < 60; short_by++)
    TEST_ASSERT_EQUAL_STRING("Reminder set for 2026-12-22 09:00 (in 7 days): x. To cancel it, send /loop delete a.",
                             agent::plain::remindSetLine(7 * 86400 - short_by, "2026-12-22 09:00", "x", "a").c_str());
  TEST_ASSERT_EQUAL_STRING("Reminder set for 21:00 (in 1 day 12 h): x. To cancel it, send /loop delete a.",
                           agent::plain::remindSetLine(36 * 3600, "21:00", "x", "a").c_str());
  using C = plain::RemindCheck;
  const long lo = 120, hi = 7 * 86400;
  auto check = [lo, hi](bool clk, long ahead, size_t bytes, int stored) {
    plain::RemindFacts f;
    f.clockValid = clk;
    f.aheadSecs = ahead;
    f.minSecs = lo;
    f.maxSecs = hi;
    f.textBytes = bytes;
    f.textMax = 2048;
    f.stored = stored;
    f.maxCount = 20;
    return plain::remindCheck(f);
  };
  TEST_ASSERT_TRUE(check(true, 1800, 10, 3) == C::Ok);
  TEST_ASSERT_TRUE(check(false, 1800, 10, 3) == C::NoClock);
  TEST_ASSERT_TRUE(check(true, 60, 10, 3) == C::Range);
  TEST_ASSERT_TRUE(check(true, hi + 60, 10, 3) == C::Range);
  TEST_ASSERT_TRUE(check(true, 1800, 2049, 3) == C::TooLong);
  TEST_ASSERT_TRUE(check(true, 1800, 10, 20) == C::Full);
  TEST_ASSERT_EQUAL_STRING("Couldn't set that reminder. Pick a time from 2 minutes to 7 days from now.",
                           plain::remindRefusalLine(C::Range, 20).c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't set that reminder yet: the device hasn't set its clock. Try again in a minute.",
                           plain::remindRefusalLine(C::NoClock, 20).c_str());
  TEST_ASSERT_EQUAL_STRING("That reminder is too long. Shorten it and try again.",
                           plain::remindRefusalLine(C::TooLong, 20).c_str());
  TEST_ASSERT_EQUAL_STRING(
      "You already have as many reminders and routines as the device holds (20). Delete one you no longer need first "
      "(see /loops).",
      plain::remindRefusalLine(C::Full, 20).c_str());
  TEST_ASSERT_EQUAL_STRING("Couldn't save that reminder. Try again in a minute; if it keeps happening, unplug the power "
                           "and any battery for ten seconds, then plug it back in; if it still fails, send /loops or "
                           "check the memory card on the Health page. (ref L03)",
                           plain::remindRefusalLine(C::Ok, 20).c_str());   // the tool refused anything else
}

// Lane E2-COPYB: the aliases the coordinator ruled. /routine is /loop (its route, owner gate and handler), "/ota test"
// is "/ota candidate"; the verb table and its machine words are unchanged. Each is named in /help.
static nimbus::orch::Command aliased(const std::string& text) {
  nimbus::orch::Command c = nimbus::orch::parseCommand(text);
  plain::applyCommandAlias(c);
  return c;
}
static void test_e2copyb_routine_and_ota_test_are_aliases() {
  TEST_ASSERT_EQUAL_STRING("loop", aliased("/routine off r3").verb.c_str());
  TEST_ASSERT_EQUAL_STRING("off r3", aliased("/routine off r3").args.c_str());
  TEST_ASSERT_EQUAL_STRING("loop", aliased("/Routine@NimbusBot").verb.c_str());
  TEST_ASSERT_TRUE(plain::chatCommandRoute(aliased("/routine on r3")) == R::Shared);
  TEST_ASSERT_TRUE(nimbus::orch::isOwnerVerb(aliased("/routine delete r3").verb));
  TEST_ASSERT_EQUAL_STRING("candidate", aliased("/ota test").args.c_str());
  TEST_ASSERT_EQUAL_STRING("candidate", aliased("/ota TEST").args.c_str());
  TEST_ASSERT_EQUAL_STRING("stable", aliased("/ota stable").args.c_str());
  TEST_ASSERT_EQUAL_STRING("test", aliased("/prefs test").args.c_str());     // only /ota's argument
  TEST_ASSERT_EQUAL_STRING("routines", aliased("/routines").verb.c_str());    // exact verb only
  TEST_ASSERT_FALSE(nimbus::orch::findCommandVerb("routine"));                // the table is unchanged
  const std::string help = plain::helpCommandLines();
  TEST_ASSERT_TRUE_MESSAGE(help.find("/routine works the same") != std::string::npos, help.c_str());
  TEST_ASSERT_TRUE_MESSAGE(help.find("/ota test - get new versions early") != std::string::npos, help.c_str());
  TEST_ASSERT_TRUE_MESSAGE(help.find("/prefs remove note") != std::string::npos, help.c_str());
}

// Lane E2-FIX14 (D4), then E2-Z3 (G51): "/loop grants on" answers engine 1's line, true on engine 2 since
// routines take the owner's connectors and may start sub-agents (plain_unattended.cpp, E2-P-CONN2); "off"
// keeps engine 1's line. The web page's "Erase memory" says nothing was erased (engine 2 keeps no assistant
// memory), never "Saved".
static void test_the_grants_and_erase_memory_lines_are_true_on_engine_2() {
  TEST_ASSERT_EQUAL_STRING("Done. Routines can now search the web, make pictures, start sub-agents and use your connected "
                           "services (for example your calendar or email) without asking each time. On a service you added by "
                           "its address they only read.",
                           agent::plain::routineGrantsLine(true));
  TEST_ASSERT_TRUE(std::string(agent::plain::routineGrantsLine(true, /*hosted=*/true)).find("also with tools that change something.") != std::string::npos);
  TEST_ASSERT_EQUAL_STRING("Done. Routines now just send you messages. They won't search the web, make pictures, start "
                           "sub-agents or use your connected services.",
                           agent::plain::routineGrantsLine(false));
  const std::string mem = agent::plain::kNoAssistantMemoryLine;
  TEST_ASSERT_TRUE(mem.find("Nothing to erase here.") == 0 && mem.find("/prefs") != std::string::npos &&
                   mem.find("Long-term memory") != std::string::npos);
}

namespace {
// One person's three shelves each, in memory (a member's notes are not the owner's).
class PerPersonNotes : public nimbus::orch::notes::NotesIo {
 public:
  std::map<std::string, std::string> files;
  std::string unread;   // whose files do not open now
  int readsLeft = -1;   // the card answers this many more reads (-1: all)
  bool available(const std::string& person) override { return !person.empty(); }
  bool read(const std::string& p, nimbus::orch::notes::Shelf s, std::string& out) override {
    if (p == unread || readsLeft == 0) return false;
    if (readsLeft > 0) --readsLeft;
    out = files[p + "/" + std::to_string((int)s)];
    return true;
  }
  bool write(const std::string& p, nimbus::orch::notes::Shelf s, const std::string& b) override {
    files[p + "/" + std::to_string((int)s)] = b;
    return true;
  }
  nimbus::orch::notes::Caps caps(const std::string&) override { return nimbus::orch::notes::kOwnerCaps; }
};
bool held(nimbus::orch::notes::Notebook& nb, const nimbus::orch::Principal& who, const char* key) {
  ArduinoJson::JsonDocument a;
  a["op"] = "set";
  a["key"] = key;
  a["value"] = "something held";
  return nb.keep(a.as<ArduinoJson::JsonObjectConst>(), who, nimbus::orch::notes::Origin::Tainted).success;
}
bool listed(const std::vector<plain::HeldRow>& rows, const std::string& id, const char* word) {
  for (const auto& r : rows)
    if (r.id == id) return r.text.find(word) != std::string::npos;
  return false;
}
}  // namespace

// E2-REP2: the Rules page lists members' held notes, and shows an answer as sent until the device has
// applied it (the note leaves the list), keeping a refusal's reason on the row.
static void test_the_rules_page_lists_members_notes_and_never_says_approved_before_the_device_did() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  const nimbus::orch::Principal member = nimbus::orch::principalForRole("2002", nimbus::orch::Role::User);
  TEST_ASSERT_TRUE(held(nb, owner, "tea"));
  TEST_ASSERT_TRUE(held(nb, member, "cake"));
  plain::HeldNoteWeb web;
  const std::vector<plain::HeldMember> members = {{"2002", "Ann"}};
  auto rows = web.rows(nb, owner, members);
  TEST_ASSERT_EQUAL(2, (int)rows.size());
  TEST_ASSERT_TRUE(listed(rows, "note-p1", "\"tea: something held\""));
  TEST_ASSERT_TRUE(listed(rows, "note-2002/p1", "from Ann"));
  // Answered on the page: still listed, and says only that the answer was sent.
  TEST_ASSERT_TRUE(web.queue(true, "note-2002/p1"));
  rows = web.rows(nb, owner, members);
  TEST_ASSERT_TRUE(listed(rows, "note-2002/p1", "your answer is on its way"));
  TEST_ASSERT_TRUE(web.pump(nb, owner).empty());
  rows = web.rows(nb, owner, members);
  TEST_ASSERT_EQUAL(1, (int)rows.size());   // applied: the member's note left the shelf
  // A refused answer is returned (the owner is told); a denied one leaves the list.
  TEST_ASSERT_TRUE(web.queue(true, "note-p9"));
  TEST_ASSERT_EQUAL(1, (int)web.pump(nb, owner).size());
  TEST_ASSERT_TRUE(web.queue(false, "note-p1"));
  TEST_ASSERT_TRUE(web.pump(nb, owner).empty());
  TEST_ASSERT_EQUAL(0, (int)web.rows(nb, owner, members).size());
}

// Lane E2-SML4 (list item 76): a note kept for approval in another person's chat. The owner gets one line about it, once, after his
// quiet hours, with none of the guest's words, and none when it no longer waits; his own are not told so (his chat showed it). What
// the model reads in the guest's chat says that it is not approved there. Red before: he heard nothing, and the model
// told the guest that he approves it.
static void test_the_owner_hears_once_of_a_note_kept_for_another_person() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  const nimbus::orch::Principal ann = nimbus::orch::principalForRole("2002", nimbus::orch::Role::User);
  const nimbus::orch::Principal ben = nimbus::orch::principalForRole("3003", nimbus::orch::Role::User);
  const std::string line = "A note from another person's chat waits for your approval. The Rules page shows every note that waits.";
  // What the owner is sent at one check of the hosts ("" none); a refused one was tried, and does not arrive.
  const auto check = [&](bool quiet = false, bool accepted = true) {
    std::string sent;
    plain::tellOthersNotes(quiet, [&](auto on) { on(nb); }, [&](const char* l) { return sent = l, accepted; });
    return sent;
  };
  TEST_ASSERT_TRUE(held(nb, owner, "tea"));
  TEST_ASSERT_TRUE(check().empty());
  TEST_ASSERT_TRUE(held(nb, ann, "cake"));
  TEST_ASSERT_TRUE(check(/*quiet=*/true).empty());   // it waits for the morning
  TEST_ASSERT_TRUE(check() == line);
  TEST_ASSERT_TRUE(check().empty());   // once
  TEST_ASSERT_TRUE(held(nb, ann, "gone"));
  for (const char* id : {"p1", "p2"}) TEST_ASSERT_TRUE(nb.reject(ann, id).success);
  TEST_ASSERT_TRUE(check().empty());   // answered on the page before the line went out
  for (int i = 0; i < 12; ++i) TEST_ASSERT_TRUE(held(nb, i ? ben : ann, ("k" + std::to_string(i)).c_str()));   // more at once: one line
  TEST_ASSERT_TRUE(nb.reject(ann, "p3").success);
  TEST_ASSERT_TRUE(check() == line);
  TEST_ASSERT_TRUE(check().empty());
  // Review S8. Red before: a card that did not answer at the one check, or a full reply queue, dropped the line for good.
  TEST_ASSERT_TRUE(held(nb, ann, "late"));
  io.unread = "2002";
  TEST_ASSERT_TRUE(check().empty());
  io.unread.clear();
  TEST_ASSERT_TRUE(check(false, /*accepted=*/false) == line);
  TEST_ASSERT_TRUE(check() == line);   // tried again
  TEST_ASSERT_TRUE(check().empty());
  TEST_ASSERT_TRUE(held(nb, ann, "one"));
  TEST_ASSERT_TRUE(held(nb, ben, "two"));
  io.unread = "2002";
  TEST_ASSERT_TRUE(check() == line);    // Ben's; Ann's list did not open
  TEST_ASSERT_TRUE(check().empty());
  io.unread.clear();
  TEST_ASSERT_TRUE(check() == line);
  TEST_ASSERT_TRUE(check().empty());
  for (const bool guest : {false, true})
    for (const auto why : {nimbus::orch::notes::Origin::Tainted, nimbus::orch::notes::Origin::Unattended}) {
      ArduinoJson::JsonDocument a;
      a["op"] = "set", a["key"] = "tea", a["value"] = "green";
      const nimbus::orch::ToolResult r = nb.call(a.as<ArduinoJson::JsonObjectConst>(), guest ? ann : owner, why);
      TEST_ASSERT_TRUE(r.success);
      TEST_ASSERT_EQUAL(guest, r.output.find(nimbus::orch::notes::kApprovedElsewhere) != std::string::npos);
    }
}

// Lane E2-SML4 (review S7): two waiting notes with the same text stand as two rows on the page, and he approves both. A fact and
// a pinned rule: both run, and the rule he approved stands. Two alike: the first one saves both, and the second is done, not
// refused. An answer to a note that never waited, or that he turned down first, is still told. Red before: the fact took the rule
// off the list, and he read "Not changed: there's nothing waiting with that ID".
static void test_two_waiting_notes_with_the_same_words_are_both_approved() {
  using nimbus::orch::notes::Origin;
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  const char* fact = R"({"op":"set","key":"tea","value":"green"})";
  const char* rule = R"({"op":"set","key":"tea","value":"green","kind":"rule","pin":true})";
  struct Answer {
    bool approve;
    const char* row;
  };
  struct Case {
    const char* second;
    std::vector<Answer> answers;
    int refused, left;
    const char* stands;
  };
  const Case cases[] = {{rule, {{true, "note-p1"}, {true, "note-p2"}}, 0, 0, "tea [rule]: green"},
                        {rule, {{true, "note-p1"}}, 0, 1, "tea: green"},
                        {fact, {{true, "note-p1"}, {true, "note-p2"}}, 0, 0, "tea: green"},
                        {fact, {{true, "note-p1"}, {true, "note-p1"}}, 0, 0, "tea: green"},
                        {fact, {{true, "note-p1"}, {true, "note-p9"}}, 1, 0, "tea: green"},
                        {rule, {{false, "note-p2"}, {true, "note-p2"}, {true, "note-p1"}}, 1, 0, "tea: green"}};
  for (const Case& c : cases)
    for (const std::string& chat : {std::string(), std::string("2002")}) {   // his own notes, and a member's
      PerPersonNotes io;
      nimbus::orch::notes::Notebook nb(io);
      const nimbus::orch::Principal who = chat.empty() ? owner : nimbus::orch::principalForRole(chat, nimbus::orch::Role::User);
      for (const char* args : {fact, c.second}) {
        ArduinoJson::JsonDocument a;
        (void)deserializeJson(a, args);
        TEST_ASSERT_TRUE(nb.keep(a.as<ArduinoJson::JsonObjectConst>(), who, Origin::Tainted).success);
      }
      plain::HeldNoteWeb web;
      for (const Answer& a : c.answers) TEST_ASSERT_TRUE(web.queue(a.approve, chat.empty() ? a.row : "note-" + chat + "/" + (a.row + 5)));
      TEST_ASSERT_EQUAL(c.refused, (int)web.pump(nb, owner).size());
      std::vector<nimbus::orch::notes::PendingNote> left;
      TEST_ASSERT_TRUE(nb.pending(who, left));
      TEST_ASSERT_EQUAL(c.left, (int)left.size());
      TEST_ASSERT_TRUE_MESSAGE(nb.pinnedBlock(who).find(c.stands) != std::string::npos, nb.pinnedBlock(who).c_str());
    }
  // The card stops answering at any read of the pass: a note that still waits after it was never called done.
  bool whole = false;
  for (int reads = 0; !whole; ++reads) {
    TEST_ASSERT_TRUE(reads < 60);
    PerPersonNotes io;
    nimbus::orch::notes::Notebook nb(io);
    ArduinoJson::JsonDocument a;
    (void)deserializeJson(a, fact);
    for (int i = 0; i < 2; ++i) TEST_ASSERT_TRUE(nb.keep(a.as<ArduinoJson::JsonObjectConst>(), owner, Origin::Tainted).success);
    plain::HeldNoteWeb web;
    TEST_ASSERT_TRUE(web.queue(true, "note-p1") && web.queue(true, "note-p2"));
    io.readsLeft = reads;
    const size_t refused = web.pump(nb, owner).size();
    whole = io.readsLeft > 0;
    io.readsLeft = -1;
    std::vector<nimbus::orch::notes::PendingNote> left;
    TEST_ASSERT_TRUE(nb.pending(owner, left));
    TEST_ASSERT_TRUE_MESSAGE(left.size() <= refused, std::to_string(reads).c_str());
  }
}

// Lane E2-Z3 (G36): the owner sees the notes engine 2 keeps (the pinned ones that ride every request and
// the unpinned shelf) in /prefs and on the Rules page, and removes one with "/prefs remove note <key>" or the
// page's remove (queued, applied on the notes' only writer); the pinned block no longer holds it after.
static void test_the_owner_lists_and_removes_his_notes() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  auto set = [&](const char* key, const char* value, bool pin) {
    ArduinoJson::JsonDocument a;
    a["op"] = "set";
    a["key"] = key;
    a["value"] = value;
    a["pin"] = pin;
    return nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended).success;
  };
  TEST_ASSERT_TRUE(set("tea", "green, no sugar", true));
  TEST_ASSERT_TRUE(set("bike", "the blue one", false));
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("tea") != std::string::npos);
  // /prefs lists both shelves and says how to remove one.
  const std::string text = plain::ownerNotesText(nb, owner);
  TEST_ASSERT_TRUE(text.find("tea: green, no sugar") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("bike: the blue one") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("send /prefs remove note and its name") != std::string::npos);
  TEST_ASSERT_TRUE(text.find("tea") < text.find("bike"));   // the pinned shelf first
  // The Rules page: one active row per note.
  plain::HeldNoteWeb web;
  auto rows = web.noteRows(nb, owner);
  TEST_ASSERT_EQUAL(2, (int)rows.size());
  TEST_ASSERT_TRUE(listed(rows, "pin-tea", "green, no sugar"));
  TEST_ASSERT_TRUE(listed(rows, "more-bike", "the blue one"));
  TEST_ASSERT_TRUE(plain::HeldNoteWeb::isNoteRow("pin-tea") && plain::HeldNoteWeb::isNoteRow("more-bike"));
  TEST_ASSERT_FALSE(plain::HeldNoteWeb::isNoteRow("note-p1"));
  // /prefs remove note: the pinned block no longer holds it.
  std::string reply;
  TEST_ASSERT_TRUE(plain::ownerNoteAnswer(nb, owner, "remove note tea", reply));
  TEST_ASSERT_EQUAL_STRING("Done. The assistant has forgotten \"tea\".", reply.c_str());
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("tea") == std::string::npos);
  bool refused = false;
  TEST_ASSERT_TRUE(plain::ownerNoteAnswer(nb, owner, "remove note tea", reply, &refused));
  TEST_ASSERT_TRUE(refused);   // the outcome, never the words (lane E2-COPYB)
  TEST_ASSERT_EQUAL_STRING("Couldn't find \"tea\". Send /prefs to see what the assistant remembers.", reply.c_str());
  TEST_ASSERT_FALSE(plain::ownerNoteAnswer(nb, owner, "add always tea", reply));
  // The page's remove: sent until the device applied it, then gone.
  TEST_ASSERT_TRUE(web.queue(false, "more-bike"));
  TEST_ASSERT_TRUE(listed(web.noteRows(nb, owner), "more-bike", "your answer is on its way"));
  TEST_ASSERT_TRUE(web.pump(nb, owner).empty());
  TEST_ASSERT_EQUAL(0, (int)web.noteRows(nb, owner).size());
  std::vector<nimbus::orch::notes::Note> more;
  TEST_ASSERT_TRUE(nb.unpinned(owner, more));
  TEST_ASSERT_EQUAL(0, (int)more.size());
  // Lane E2-Z11: the imported copy of a standing rule (rule-p<id>) belongs to the rules file. It is not
  // listed as a removable note, and its removal is refused with the command that removes the rule.
  {
    ArduinoJson::JsonDocument a;
    a["op"] = "set";
    a["key"] = "rule-p3";
    a["value"] = "never use em dashes";
    a["kind"] = "rule";
    a["pin"] = true;
    // Lane E2-SAY1: the assistant's own call changes no copy of a rule, in any kind of turn. There is no rule p3 here: what
    // the result says is true with and without one.
    const char* const way = "not changed: keys rule-p<number> are for the owner's standing rules, which /prefs or the Memory page changes";
    for (const char* op : {"set", "remove"})
      for (auto from : {nimbus::orch::notes::Origin::Attended, nimbus::orch::notes::Origin::Tainted, nimbus::orch::notes::Origin::Unattended}) {
        a["op"] = op;
        const nimbus::orch::ToolResult r = nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, from);
        TEST_ASSERT_FALSE(r.success);
        TEST_ASSERT_EQUAL_STRING(way, r.error.c_str());
      }
    TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("rule-p3") == std::string::npos);
    std::vector<nimbus::orch::notes::PendingNote> waits;
    TEST_ASSERT_TRUE(nb.pending(owner, waits) && waits.empty());
    a["op"] = "set";
    a["key"] = "rule-pet";   // a note of the person's own with a like name
    TEST_ASSERT_TRUE(nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended).success);
    a["op"] = "remove";
    TEST_ASSERT_TRUE(nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended).success);
    nimbus::orch::notes::Note rule;
    rule.key = "rule-p3";
    rule.value = "never use em dashes";
    std::vector<std::string> moved;
    bool pinned = false;
    TEST_ASSERT_TRUE(nb.addRule(rule, owner, moved, pinned).success && pinned);
  }
  TEST_ASSERT_TRUE(plain::ownerNotesText(nb, owner).find("rule-p3") == std::string::npos);
  for (const auto& r : web.noteRows(nb, owner)) TEST_ASSERT_TRUE(r.id.find("rule-p3") == std::string::npos);
  TEST_ASSERT_TRUE(plain::ownerNoteAnswer(nb, owner, "remove note rule-p3", reply));
  TEST_ASSERT_EQUAL_STRING("That's your rule \"never use em dashes\". To remove it, send /prefs remove p3.",
                           reply.c_str());
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("rule-p3") != std::string::npos);
  TEST_ASSERT_TRUE(web.queue(false, "pin-rule-p3"));
  TEST_ASSERT_EQUAL(1, (int)web.pump(nb, owner).size());   // the page's remove is refused too
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("rule-p3") != std::string::npos);
  // A refused page remove stays on the row and is returned (the owner is told).
  TEST_ASSERT_TRUE(web.queue(false, "pin-nosuch"));
  TEST_ASSERT_EQUAL(1, (int)web.pump(nb, owner).size());
}

// Leftover a (E2-Z8): the owner edits one of his notes from the Rules page: queued, applied on the notes' writer,
// the same key and pin with the new value.
static void test_the_owner_edits_a_note_from_the_rules_page() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  ArduinoJson::JsonDocument a;
  a["op"] = "set";
  a["key"] = "tea";
  a["value"] = "green, no sugar";
  a["pin"] = true;
  TEST_ASSERT_TRUE(nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended).success);
  plain::HeldNoteWeb web;
  auto rows = web.noteRows(nb, owner);
  TEST_ASSERT_EQUAL_STRING("green, no sugar", rows[0].value.c_str());
  TEST_ASSERT_TRUE(web.queue(false, "pin-tea", "black, one sugar"));
  TEST_ASSERT_TRUE(web.pump(nb, owner).empty());
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("tea: black, one sugar") != std::string::npos);
  TEST_ASSERT_TRUE(nb.pinnedBlock(owner).find("green") == std::string::npos);
  std::string reply;
  bool refused = false;
  TEST_ASSERT_TRUE(plain::ownerNoteEdit(nb, owner, "nothing", "x", reply, &refused));
  TEST_ASSERT_TRUE(refused);
  TEST_ASSERT_EQUAL_STRING("Couldn't find \"nothing\". It may have been removed already.", reply.c_str());
}

// E2-Z24 (review item 14): /compact staged for "web", then for the owner's chat: the owner's chat is staged too (not
// told the web chat's summary is its own); the same chat twice is "already"; the pump takes them in order.
static void test_a_second_chats_compact_waits_its_turn() {
  plain::CompactQueue q;
  TEST_ASSERT_TRUE(q.stage("web") == plain::CompactQueue::Stage::Staged);
  TEST_ASSERT_TRUE(q.stage("1001") == plain::CompactQueue::Stage::Staged);
  TEST_ASSERT_TRUE(q.stage("web") == plain::CompactQueue::Stage::Already);
  TEST_ASSERT_EQUAL_STRING("web", q.take().c_str());
  TEST_ASSERT_EQUAL_STRING("1001", q.take().c_str());
  TEST_ASSERT_TRUE(q.empty());
  for (size_t i = 0; i < plain::CompactQueue::kMax; ++i) TEST_ASSERT_TRUE(q.stage(std::to_string(i)) == plain::CompactQueue::Stage::Staged);
  TEST_ASSERT_TRUE(q.stage("one more") == plain::CompactQueue::Stage::Full);
}

// Lane E2-PAR1 rework (review par-rules-2): /help on engine 2, rendered: what /clear and /compact do there (the
// conversation stays stored; the chat's summary is updated), never engine 1's "forget" or "into memory". The
// device (commands_plain.cpp) and the hosted daemon (engine2Command) both answer from these lines.
static void test_e2par1_help_on_engine_2_says_what_clear_and_compact_do() {
  const std::string help = plain::helpCommandLines();
  TEST_ASSERT_TRUE_MESSAGE(help.find("/clear - start a new conversation (the current one stays saved)") != std::string::npos,
                           help.c_str());
  TEST_ASSERT_TRUE_MESSAGE(help.find("/compact - summarize older messages now") != std::string::npos, help.c_str());
  TEST_ASSERT_TRUE(help.find("forget this conversation") == std::string::npos);
  TEST_ASSERT_TRUE(help.find("into memory") == std::string::npos);
  TEST_ASSERT_TRUE(help.find("/update back") != std::string::npos);   // the rest of the table is there
  const std::string hosted = plain::hostedHelpText();
  TEST_ASSERT_TRUE(hosted.find(plain::kHelpClearLine) != std::string::npos);
  TEST_ASSERT_TRUE(hosted.find("/compact - summarize older messages now") != std::string::npos);
  TEST_ASSERT_TRUE(hosted.find("forget") == std::string::npos);
}

// Lane E2-COPYB: every /help line is a real example: no pipes, no angle brackets, no "rm" or "force", no em dash.
static void test_e2copyb_help_lines_are_examples_without_programmer_words() {
  for (const plain::HelpLine& l : plain::kHelpLines) {
    const std::string t = l.text;
    TEST_ASSERT_TRUE_MESSAGE(t.rfind("/", 0) == 0, l.text);
    for (const char* bad : {"|", "<", ">", " rm ", "force", "\xE2\x80\x94", "firmware", "provider", "loop -"})
      TEST_ASSERT_TRUE_MESSAGE(t.find(bad) == std::string::npos, l.text);
  }
  const std::string hosted = plain::hostedHelpText();
  TEST_ASSERT_TRUE(hosted.rfind("Commands:\n", 0) == 0);
  TEST_ASSERT_TRUE(hosted.find("To chat, just write your message.") != std::string::npos);
}

// Lane E2-COPYB: a held note's answer says what happened and reports the outcome as a flag (the Rules page keeps a
// refused row by the flag, never by the reply's words).
static void test_e2copyb_held_note_answers_report_the_outcome_not_words() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  TEST_ASSERT_TRUE(held(nb, owner, "tea"));
  const std::string list = plain::heldNotesText(nb, owner);
  TEST_ASSERT_TRUE_MESSAGE(list.find("p1: \"tea: something held\"") != std::string::npos, list.c_str());
  TEST_ASSERT_TRUE_MESSAGE(list.find("Send /prefs approve note p1 or /prefs deny note p1.") != std::string::npos, list.c_str());
  std::string reply;
  bool refused = true;
  TEST_ASSERT_TRUE(plain::heldNoteAnswer(nb, owner, "deny note p9", reply, &refused));
  TEST_ASSERT_TRUE(refused);
  TEST_ASSERT_EQUAL_STRING("Not changed: there's nothing waiting with that ID. Send /prefs to see them.", reply.c_str());
  TEST_ASSERT_TRUE(plain::heldNoteAnswer(nb, owner, "approve note p1", reply, &refused));
  TEST_ASSERT_FALSE(refused);
  TEST_ASSERT_EQUAL_STRING("Done. The assistant remembers it from your next message.", reply.c_str());
  TEST_ASSERT_TRUE(plain::heldNotesText(nb, owner).empty());
}

// Lane E2-COPYB (review copyb-02): a note change refused for want of room says what frees room (the tool's code,
// never its words); any other refusal is ref N05. An edit the note rules refuse is said before the tool runs.
static void test_e2copyb_a_full_notebook_says_what_frees_room() {
  PerPersonNotes io;
  nimbus::orch::notes::Notebook nb(io);
  const nimbus::orch::Principal owner = nimbus::orch::principalForRole("1001", nimbus::orch::Role::Admin);
  nimbus::orch::ToolResult last;
  for (int i = 0; i < 400 && (i == 0 || last.success); i++) {
    ArduinoJson::JsonDocument a;
    a["op"] = "set";
    a["key"] = "k" + std::to_string(i);
    a["value"] = std::string(290, 'v');
    a["pin"] = true;
    last = nb.call(a.as<ArduinoJson::JsonObjectConst>(), owner, nimbus::orch::notes::Origin::Attended);
  }
  TEST_ASSERT_FALSE(last.success);
  TEST_ASSERT_EQUAL_STRING(nimbus::orch::notes::kCodeNoRoom, last.code.c_str());
  const std::string full = plain::noteRefusedLine(last);
  TEST_ASSERT_TRUE_MESSAGE(full.find("notes are full") != std::string::npos, full.c_str());
  TEST_ASSERT_TRUE(full.find("/prefs remove note") != std::string::npos);
  TEST_ASSERT_TRUE(full.find("(ref") == std::string::npos);
  TEST_ASSERT_EQUAL_STRING("Couldn't change that. Try again in a minute. (ref N05)",
                           plain::noteRefusedLine(nimbus::orch::ToolResult::fail("x")).c_str());
  std::string reply;
  bool refused = false;
  TEST_ASSERT_TRUE(plain::ownerNoteEdit(nb, owner, "k0", "two\nlines", reply, &refused));
  TEST_ASSERT_TRUE(refused);
  TEST_ASSERT_TRUE_MESSAGE(reply.find("keep it to one line") != std::string::npos, reply.c_str());
}

// Lane E2-SAY1: the Routines page's create. Every refusal is a sentence for the person that names what to change, and an
// instruction is never cut: at the limit it goes, one byte over it is refused with both numbers.
static void test_e2say1_the_pages_refusal() {
  using nimbus::orch::kLoopPromptMax;
  nimbus::orch::LoopCaps caps;
  struct Row { const char* schedule; size_t text; size_t stored; const char* says; };
  const Row rows[] = {
      {R"({"kind":"daily","at":"08:00"})", 10, 0, ""},
      {R"({"kind":"daily","at":"08:00"})", (size_t)kLoopPromptMax, 0, ""},
      {R"({"kind":"daily","at":"08:00"})", (size_t)kLoopPromptMax + 1, 0, "The instruction is too long: 2049 bytes, and 2048 fit."},
      {R"({"kind":"daily","at":"08:00"})", 0, 0, "Say what the routine should do."},
      {R"({"kind":"daily","at":"08:00"})", 10, (size_t)caps.maxCount, "as many as fit"},
      {R"({"kind":"daily","at":"29:00"})", 10, 0, "Check the time and the days"},
      {R"({"kind":"interval","everySec":1})", 10, 0, "The shortest interval is 5 minutes."},
      {R"({"kind":"weekly","at":"08:00","days":[]})", 10, 0, "Check the time and the days."}};
  TEST_ASSERT_EQUAL(2048, kLoopPromptMax);
  for (const Row& r : rows) {
    ArduinoJson::JsonDocument d;
    TEST_ASSERT_FALSE((bool)ArduinoJson::deserializeJson(d, r.schedule));
    const std::string said = agent::plain::routineRefusalLine(d.as<ArduinoJson::JsonObjectConst>(), r.text, caps, r.stored);
    if (!*r.says) TEST_ASSERT_EQUAL_STRING_MESSAGE("", said.c_str(), r.schedule);
    else TEST_ASSERT_TRUE_MESSAGE(said.find(r.says) != std::string::npos, said.c_str());
    nimbus::orch::SchedSpec spec;
    std::string why;
    const bool fits = nimbus::orch::parseSpec(d.as<ArduinoJson::JsonObjectConst>(), caps, spec, why) && r.text &&
                      r.text <= (size_t)kLoopPromptMax && r.stored < (size_t)caps.maxCount;
    TEST_ASSERT_EQUAL_MESSAGE(fits, said.empty(), r.schedule);   // the create's own checks, no more and no fewer
  }
}

// Lane E2-SAY1: every way a download can end unsaved is a sentence for the person, by its class alone (the status for a
// site's error), with the file and the site in it.
static void test_e2say1_a_failed_download_is_told() {
  using W = nimbus::orch::FetchWhy;
  std::set<std::string> lines;
  for (int i = 0; i <= int(W::Storage); ++i) {
    nimbus::orch::FetchFail f;
    f.why = W(i);
    f.http = 404;
    const std::string line = agent::plain::fetchFailedLine("tone.mp3", "example.com", f);
    TEST_ASSERT_TRUE_MESSAGE(line.find("\"tone.mp3\"") != std::string::npos && line.back() == '.', line.c_str());
    TEST_ASSERT_TRUE_MESSAGE(W(i) == W::Denied || line.find("example.com") != std::string::npos, line.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(W(i) == W::Http, line.find("404") != std::string::npos, line.c_str());
    TEST_ASSERT_TRUE_MESSAGE(lines.insert(line).second, line.c_str());
    // A broken download may be the site, the way there or a chain of addresses; an unsaved one the card or a busy minute.
    if (W(i) == W::Network) TEST_ASSERT_TRUE_MESSAGE(line.find("didn't answer") == std::string::npos && line.find("didn't finish") != std::string::npos, line.c_str());
    if (W(i) == W::Storage) TEST_ASSERT_TRUE_MESSAGE(line.find("Try again in a minute.") < line.find("memory card"), line.c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_verb_of_the_table_has_its_route);
  RUN_TEST(test_arguments_and_spellings);
  RUN_TEST(test_the_generation_survives_a_cut_and_a_bad_read_is_never_zero);
  RUN_TEST(test_an_older_generation_file_reads_and_a_refused_rename_keeps_the_new_number);
  RUN_TEST(test_every_torn_state_of_the_generation_files_lets_the_chat_go_on);
  RUN_TEST(test_a_folder_that_cannot_be_told_hands_out_no_number);
  RUN_TEST(test_a_refused_clear_write_keeps_the_number);
  RUN_TEST(test_the_newest_whole_generation_wins_after_any_cut_of_the_next_clear);
  RUN_TEST(test_the_grants_and_erase_memory_lines_are_true_on_engine_2);
  RUN_TEST(test_remind_replies_say_the_time_and_choose_a_refusal_by_fact);
  RUN_TEST(test_e2copyb_routine_and_ota_test_are_aliases);
  RUN_TEST(test_e2copyb_help_lines_are_examples_without_programmer_words);
  RUN_TEST(test_e2copyb_held_note_answers_report_the_outcome_not_words);
  RUN_TEST(test_e2copyb_a_full_notebook_says_what_frees_room);
  RUN_TEST(test_the_upkeep_routine_is_hidden_on_engine_2);
  RUN_TEST(test_the_rules_page_lists_members_notes_and_never_says_approved_before_the_device_did);
  RUN_TEST(test_the_owner_hears_once_of_a_note_kept_for_another_person);
  RUN_TEST(test_two_waiting_notes_with_the_same_words_are_both_approved);
  RUN_TEST(test_the_owner_lists_and_removes_his_notes);
  RUN_TEST(test_the_owner_edits_a_note_from_the_rules_page);
  RUN_TEST(test_a_second_chats_compact_waits_its_turn);
  RUN_TEST(test_e2par1_help_on_engine_2_says_what_clear_and_compact_do);
  RUN_TEST(test_e2say1_the_pages_refusal);
  RUN_TEST(test_e2say1_a_failed_download_is_told);
  return UNITY_END();
}
