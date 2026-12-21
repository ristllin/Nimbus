#include <unity.h>

#include "nimbus/harness/turn_contract.h"   // kEmptyAnswer
#include "nimbus/orch/model_defaults.h"     // BackgroundTurnScope

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "../support/fake_platform.h"
#include "nimbus/harness/apply.h"
#include "nimbus/orch/tool_taint.h"         // toolTaintTable: every registered tool's effect
#include "nimbus/orch/model_catalog.h"     // lane F: the model store
#include "nimbus/orch/model_choices.h"
#include "nimbus/orch/model_refresh.h"
#include "nimbus/orch/model_selectable.h"
#include "nimbus/orch/models_tool.h"
#include "nimbus/orch/head_switch.h"
#include "nimbus/orch/turn_effects.h"   // deviceSummaryEffect - what the claim check reads
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/action_rules.h"   // the caller rule table (CUM-813)

// Stage E suite - the SECURITY RAILS of turn application, host-tested for the
// first time: scheduled-turn refusals (reboot/ttsOn/devName/sleepOvr/brightOvr),
// owner-visible risk notes, the tts voice-off gate, orch_model key/choice
// validation, reply+ask single-message composition, bare-"Done." suppression,
// the tell/poll unsupported boundary, and mem_write/mem_query dispatch.

using agent::ApplyDeps;
using agent::ApplyState;
using harness_test::LogCapture;
using nimbus::orch::ToolResult;
using nimbus::orch::Turn;
using nimbus::orch::ValidatedAction;

// ---- recording deps ---------------------------------------------------------
struct Rec {
  std::vector<ValidatedAction> execed;    // execConfig calls (policy-stripped)
  std::vector<ValidatedAction> staged;    // stageDevice calls
  std::vector<std::string> spoken;
  std::vector<std::string> spokenChats;   // the chat each tts was asked for
  nimbus::orch::SpeakOutcome speakAnswer = nimbus::orch::SpeakOutcome::spoke();   // what the sink answers
  int volume = 50;                        // what speakerVolume reads
  std::vector<std::pair<std::string, std::string>> delivered;  // chat, text
  std::vector<std::string> memCalls;      // "name:argsJson"
  std::vector<std::pair<std::string, std::string>> hostModelSet;
  std::vector<std::string> enqueued;      // spawn tasks
  std::vector<std::string> cancelled;
  std::vector<std::string> captured;      // assistant episodic captures
  std::vector<std::string> cues;          // fire()
  int persists = 0, emitAsks = 0, locks = 0, noteSpawns = 0;
  std::string awaited;
  bool cancelResult = true;
  bool memSuccess = true;
  bool configChanges = true;   // what execConfig answers: did a stored value change?
  std::string memCode;     // the outcome code memory.write returns ("" = none)
  std::string pendingMem;
  bool lastSpawnQuiet = false;   // the quiet flag passed to the last enqueueSpawn
  bool acceptSpawns = true;      // what the job queue answers (false: refused)
  std::vector<std::string> turnCompletes;   // chatIds passed to turnComplete()
};

// Who each test chat is (CUM-813: every device action is checked against who asked).
// "1001" and the device's own surfaces are the owner; "2002" a member; "3003" a
// guest; anything else an unapproved chat.
static nimbus::orch::Principal testPrincipal(const std::string& chat) {
  using nimbus::orch::Role;
  Role role = Role::Unknown;
  if (chat == "1001" || chat == "web" || chat == "serial" || chat == "voice") role = Role::Admin;
  else if (chat == "2002") role = Role::User;
  else if (chat == "3003") role = Role::Guest;
  return nimbus::orch::principalForRole(chat, role);
}

static ApplyDeps makeDeps(Rec& r, bool tts = false, bool withSinks = true) {
  ApplyDeps d;
  d.ttsEnabled = tts;
  d.principalFor = testPrincipal;
  d.execConfig = [&r](const ValidatedAction& va) {
    r.execed.push_back(va);
    return r.configChanges;   // 23 Oct: false simulates a nothing-stored action
  };
  if (withSinks) {
    d.stageDevice = [&r](const ValidatedAction& va) { r.staged.push_back(va); };
    d.speak = [&r](const std::string& chat, const std::string& s) {
      r.spokenChats.push_back(chat);
      r.spoken.push_back(s);
      return r.speakAnswer;
    };
    d.speakerVolume = [&r] { return r.volume; };
  }
  d.modelIsValid = [](const std::string&, const std::string& m) {
    return m.rfind("good-", 0) == 0;   // models named good-* validate
  };
  d.providerHasKey = [](const std::string& p) { return p != "keyless"; };
  d.setOrchHostModel = [&r](const std::string& p, const std::string& m) {
    r.hostModelSet.push_back({p, m});
    return true;
  };
  d.setModelMemory = [](const std::string&, const std::string&) { return false; };
  d.syncMemEcho = [] {};
  d.withMemoryLock = [&r](const std::function<void()>& fn) { r.locks++; fn(); };
  d.memDispatch = [&r](const char* name, ArduinoJson::JsonObjectConst args,
                             const nimbus::orch::Principal&) {
    std::string aj;
    serializeJson(args, aj);
    r.memCalls.push_back(std::string(name) + ":" + aj);
    ToolResult res;
    res.success = r.memSuccess;
    res.output = "ok-output";
    res.error = "err-output";
    if (std::string(name) == "memory.write") res.code = r.memCode;
    return res;
  };
  d.persistMemory = [&r] { r.persists++; };
  d.enqueueSpawn = [&r](const nimbus::orch::Spawn& s, const std::string&, bool quiet) {
    r.enqueued.push_back(s.task);
    r.lastSpawnQuiet = quiet;
    return r.acceptSpawns;
  };
  d.turnComplete = [&r](const std::string& chatId) { r.turnCompletes.push_back(chatId); };
  d.cancelSession = [&r](const std::string& id) {
    r.cancelled.push_back(id);
    return r.cancelResult;
  };
  d.awaitTag = [&r](const std::string& t) { r.awaited = t; };
  d.noteSpawned = [&r] { r.noteSpawns++; };
  d.deliver = [&r](const std::string& c, const std::string& t) {
    r.delivered.push_back({c, t});
  };
  d.emitAsk = [&r] { r.emitAsks++; };
  d.captureAssistant = [&r](const std::string&, const std::string& t) {
    r.captured.push_back(t);
  };
  d.fire = [&r](const char* cue) { r.cues.push_back(cue); };
  return d;
}

static ApplyState makeState(Rec& r, bool scheduled = false) {
  ApplyState st;
  st.scheduledTurn = scheduled;
  st.pendingMemResults = &r.pendingMem;
  return st;
}

static Turn turnWithDevice(const char* json) {
  Turn t;
  nimbus::orch::DeviceAction da;
  da.json = json;
  t.device.push_back(da);
  return t;
}

// The turn's effect ledger as a test holds it (the claim check that used to own a copy is
// gone, lane RB-Q1b): apply records into it, nothing reads the reply against it.
struct Ledger {
  nimbus::orch::TurnEffects fx;
  nimbus::orch::TurnEffects& effects() { return fx; }
  const nimbus::orch::TurnEffects& effects() const { return fx; }
  void beginTurn() { fx.reset(); }
};

void setUp() { LogCapture::install(); }
void tearDown() { agent::hlog::setSink(nullptr); }

// ---- scheduled-turn refusal rails -------------------------------------------

static void test_scheduled_turn_refuses_reboot() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r, /*scheduled=*/true);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"reboot\":true}"), "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.staged.size());   // never reached the DeviceSink
  TEST_ASSERT_TRUE(LogCapture::contains("reboot-refused(scheduled)"));
}

static void test_owner_turn_allows_reboot() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r, /*scheduled=*/false);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"reboot\":true}"), "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.staged.size());
}

static void test_scheduled_turn_strips_risky_config_knobs() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r, /*scheduled=*/true);
  bool spawned = false;
  agent::applyTurn(
      turnWithDevice("{\"config\":{\"ttsOn\":true,\"sleepOvr\":true,"
                     "\"brightOvr\":true,\"devName\":\"evil\",\"ledBrightness\":40}}"),
      "1001", d, st, spawned);
  // The action still executes - but with every guarded knob stripped.
  TEST_ASSERT_EQUAL(1, (int)r.execed.size());
  const ValidatedAction& ex = r.execed[0];
  TEST_ASSERT_FALSE(ex.hasTtsOn);
  TEST_ASSERT_FALSE(ex.hasSleepOvr);
  TEST_ASSERT_FALSE(ex.hasBrightOvr);
  TEST_ASSERT_FALSE(ex.hasDevName);
  TEST_ASSERT_TRUE(ex.hasLedBrightness);   // benign knob still applies
  TEST_ASSERT_EQUAL(40, ex.ledBrightness);
  // No risk note is composed for a refused switch...
  TEST_ASSERT_EQUAL_STRING("", st.riskNote.c_str());
  // ...and the refusals are all logged.
  TEST_ASSERT_TRUE(LogCapture::contains("ttsOn-refused(scheduled)"));
  TEST_ASSERT_TRUE(LogCapture::contains("sleepOvr-refused(unattended)"));
  TEST_ASSERT_TRUE(LogCapture::contains("brightOvr-refused(unattended)"));
  TEST_ASSERT_TRUE(LogCapture::contains("devName-refused(scheduled)"));
}

static void test_owner_turn_risk_notes_ride_the_reply() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t = turnWithDevice("{\"config\":{\"sleepOvr\":true}}");
  t.reply = "Overridden.";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.execed.size());
  TEST_ASSERT_TRUE(r.execed[0].hasSleepOvr);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  // The owner-visible note is appended to the delivered reply, model-optional or not.
  TEST_ASSERT_TRUE(r.delivered[0].second.find("Overridden.") == 0);
  TEST_ASSERT_TRUE(r.delivered[0].second.find(
                       "low-battery sleep OVERRIDDEN") != std::string::npos);
  // Consumed: the note never leaks into a later turn.
  TEST_ASSERT_EQUAL_STRING("", st.riskNote.c_str());
}

static void test_risk_note_delivered_even_without_reply() {
  // A tool already replied (toolRepliedThisTurn) and the turn has no reply text:
  // the risk note must still land as its own message.
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  st.toolRepliedThisTurn = true;
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"config\":{\"brightOvr\":true}}"),
                   "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_TRUE(r.delivered[0].second.find("LED cap OVERRIDDEN") !=
                   std::string::npos);
}

// ---- protected keys ---------------------------------------------------------

static void test_protected_config_never_reaches_exec() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(
      turnWithDevice("{\"config\":{\"token\":\"sk-live-123\",\"ledBrightness\":10}}"),
      "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.execed.size());   // whole action refused
  TEST_ASSERT_TRUE(LogCapture::contains("protected-BLOCKED"));
  // The secret value must never appear in any log line.
  TEST_ASSERT_FALSE(LogCapture::contains("sk-live-123"));
}

// ---- tts gate ---------------------------------------------------------------

static void test_tts_action_gated_by_owner_toggle() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/false);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"tts\":\"hello\"}"), "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.spoken.size());
  TEST_ASSERT_TRUE(LogCapture::contains("tts(voice-off)"));

  Rec r2;
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  ApplyState st2 = makeState(r2);
  agent::applyTurn(turnWithDevice("{\"tts\":\"hello\"}"), "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL(1, (int)r2.spoken.size());
  TEST_ASSERT_EQUAL_STRING("hello", r2.spoken[0].c_str());
}

// The speaker is a reply seam: markup is cleaned and every sentence the model wrote is voiced.
// The reply guard dropped echo and owner-mechanics sentences here (lane ECHO); that went in
// v5.2.0 with the guard (lane RB-Q1c), so what the owner hears is what the model wrote.
static void test_tts_text_is_voiced_whole_at_the_speaker() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"tts\":\"All logged. To undo, re-send the row with 0 kcal. "
                                  "No new topics.\"}"),
                   "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.spoken.size());
  TEST_ASSERT_EQUAL_STRING("All logged. To undo, re-send the row with 0 kcal. No new topics.", r.spoken[0].c_str());
  // Markup is still cleaned: reasoning is never voiced.
  Rec r2;
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  ApplyState st2 = makeState(r2);
  agent::applyTurn(turnWithDevice("{\"tts\":\"<think>plan</think>Dinner is logged.\"}"), "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL_STRING("Dinner is logged.", r2.spoken[0].c_str());
}

// A tts text over the bound is cut on a character boundary, never silently: the reply
// says the spoken version was shortened. 900 ASCII characters: a sentence-less run is cut
// at the bound itself.
static void test_tts_text_over_the_bound_is_cut_and_said() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r);
  bool spawned = false;
  std::string longText(900, 'x');
  Turn t = turnWithDevice(("{\"tts\":\"" + longText + "\"}").c_str());
  t.reply = "Here it is.";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.spoken.size());
  TEST_ASSERT_EQUAL(400, (int)r.spoken[0].size());
  TEST_ASSERT_EQUAL_STRING("Here it is.\n\nNote: the spoken version was shortened to the first 400 of its "
                           "900 characters.",
                           r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL_STRING(r.spoken[0].c_str(), r.captured[0].c_str());   // history: what was voiced
  // A text that fits is voiced whole, with no note.
  Rec r2;
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  ApplyState st2 = makeState(r2);
  Turn t2 = turnWithDevice("{\"tts\":\"All done.\"}");
  t2.reply = "Done.";
  agent::applyTurn(t2, "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL_STRING("All done.", r2.spoken[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Done.", r2.delivered[0].second.c_str());
}

// The class: whatever the text, what reaches the speaker is whole characters, within the
// bound, a prefix of what was asked (so nothing is invented) and never empty; the note
// appears exactly when the text was cut. Multi-byte scripts at every offset, and a
// sentence end that puts the cut before the bound.
static bool validUtf8(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = (unsigned char)s[i];
    const size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (n == 0 || i + n > s.size()) return false;
    for (size_t k = 1; k < n; k++)
      if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
    i += n;
  }
  return true;
}

static void test_tts_cut_never_splits_a_character() {
  const char* units[] = {"x", "\xC3\xA9", "\xD0\x96", "\xE4\xBD\xA0", "\xF0\x9F\x98\x80", "Zażółć gęślą jaźń. "};
  for (const char* unit : units)
    for (int pad = 0; pad < 5; pad++)
      for (int reps : {100, 133, 134, 199, 200, 201, 300, 450}) {
        std::string text(pad, 'a');
        for (int i = 0; i < reps; i++) text += unit;
        Rec r;
        ApplyDeps d = makeDeps(r, /*tts=*/true);
        ApplyState st = makeState(r);
        bool spawned = false;
        Turn t = turnWithDevice(("{\"tts\":\"" + text + "\"}").c_str());
        t.reply = "ok";
        agent::applyTurn(t, "1001", d, st, spawned);
        TEST_ASSERT_EQUAL(1, (int)r.spoken.size());
        const std::string& said = r.spoken[0];
        TEST_ASSERT_TRUE_MESSAGE(validUtf8(said), unit);
        TEST_ASSERT_TRUE_MESSAGE(!said.empty() && said.size() <= 400, unit);
        TEST_ASSERT_TRUE_MESSAGE(text.compare(0, said.size(), said) == 0, unit);
        const bool cut = text.size() > 400;
        TEST_ASSERT_EQUAL_MESSAGE(cut, r.delivered[0].second.find("was shortened") != std::string::npos, unit);
        TEST_ASSERT_EQUAL_MESSAGE(cut, said.size() < text.size(), unit);
      }
}

// A cut prefers a sentence end, so the owner does not hear a word cut in half.
static void test_tts_cut_prefers_a_sentence_end() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r);
  bool spawned = false;
  std::string text;
  while (text.size() < 700) text += "This is one sentence of the update. ";
  Turn t = turnWithDevice(("{\"tts\":\"" + text + "\"}").c_str());
  t.reply = "ok";
  agent::applyTurn(t, "1001", d, st, spawned);
  const std::string& said = r.spoken[0];
  TEST_ASSERT_TRUE(said.size() <= 400);
  TEST_ASSERT_EQUAL_CHAR('.', said.back());
  // The text above ends a sentence at its last space, so a plain "last space" cut passes too. Here
  // a sentence ends near byte 300 and only words follow: the owner hears that sentence end, not
  // speech that stops mid-sentence near byte 399.
  std::string head;
  while (head.size() < 250) head += "This is one sentence of the update. ";
  head += "This is where it ends.";
  std::string longer = head;
  while (longer.size() < 700) longer += " and more words after it";
  Rec r2;
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  ApplyState st2 = makeState(r2);
  Turn t2 = turnWithDevice(("{\"tts\":\"" + longer + "\"}").c_str());
  t2.reply = "ok";
  agent::applyTurn(t2, "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL_STRING(head.c_str(), r2.spoken[0].c_str());
}

// ---- a pause never moves the owner's head (26 Oct 2026, Lumi) -------------------

// The production case: Anthropic, the owner's head, paused by its monthly limit; every
// turn already ran on Mistral. The facts the device supplies, one owner message per turn.
struct PausedHead {
  std::string head = "anthropic";
  nimbus::orch::HeadPause pause{nimbus::orch::kPauseProviderLimit, nimbus::orch::ParkKind::None, false};
  // The refusal is model-read (the device tool's result, engine 1's summary): the model form (E2-COPYA, last read).
  std::string clause() const { return nimbus::orch::headPauseNoteForModel("Anthropic", pause); }
  std::string owner;
  uint32_t msg = 0;   // the owner message's number (0 = a turn the owner did not write)
  uint32_t now = 1000;
};

static ApplyDeps pausedDeps(Rec& r, PausedHead& h) {
  ApplyDeps d = makeDeps(r);
  d.headHost = [&h] { return h.head; };
  d.headPause = [&h](const std::string& p) { return p == h.head ? h.pause : nimbus::orch::HeadPause(); };
  d.ownerMessage = [&h] {
    nimbus::orch::OwnerMessage m;
    m.text = h.owner;
    m.number = h.msg;
    return m;
  };
  d.nowMs = [&h] { return h.now; };
  return d;
}

// One owner message (a new number each time, the same words or not); "" = a turn the
// owner did not write.
static std::string switchTo(Rec& r, PausedHead& h, const char* provider, const char* owner, bool scheduled = false) {
  static uint32_t s_msgs = 0;
  h.owner = owner;
  h.msg = *owner ? ++s_msgs : 0;
  ApplyDeps d = pausedDeps(r, h);
  ApplyState st = makeState(r, scheduled);
  std::string risk;
  const std::string json = std::string("{\"type\":\"orch_model\",\"provider\":\"") + provider +
                           "\",\"model\":\"good-latest\"}";
  return agent::applyDeviceElement(json, scheduled, "1001", d, &risk) + risk;
}

// The owner's words on Lumi ("Hmm I thought anthropic is out of budget") and the DoD's
// "switch to mistral since anthropic is out of budget": the head stays, nothing is
// written, the explanation rides the reply, and the next turn's feedback says so.
// The parity eval's class: the owner picks a head it found unfit for daily use and hears so,
// in the reply, once. Another pick says nothing.
static void test_picking_mistral_small_says_what_it_is_for() {
  auto replyFor = [](const char* model) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    d.modelIsValid = [](const std::string&, const std::string&) { return true; };
    ApplyState st = makeState(r);
    Turn t = turnWithDevice((std::string("{\"type\":\"orch_model\",\"provider\":\"mistral\",\"model\":\"") + model + "\"}").c_str());
    t.reply = "Switched.";
    bool spawned = false;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
    return r.delivered.empty() ? std::string() : r.delivered[0].second;
  };
  const std::string small = replyFor("mistral-small-latest");
  TEST_ASSERT_TRUE_MESSAGE(small.find("For daily use, pick Mistral Large 4.") != std::string::npos, small.c_str());
  TEST_ASSERT_EQUAL_STRING("Switched.", replyFor("mistral-large-4-0").c_str());
}

static void test_orch_model_does_not_move_a_paused_head() {
  nimbus::orch::headSwitchGuard().reset();
  for (const char* owner : {"Hmm I thought anthropic is out of budget",
                            "switch to mistral since anthropic is out of budget"}) {
    nimbus::orch::headSwitchGuard().reset();
    Rec r;
    PausedHead h;
    h.owner = owner;
    h.msg = 1;
    ApplyDeps d = pausedDeps(r, h);
    ApplyState st = makeState(r);
    bool spawned = false;
    agent::applyTurn(
        turnWithDevice("{\"type\":\"orch_model\",\"provider\":\"mistral\",\"model\":\"good-large-latest\"}"),
        "1001", d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.hostModelSet.size(), owner);
    TEST_ASSERT_TRUE(LogCapture::contains("orch_model(no change) mistral/good-large-latest"));
    TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find("[DEVICE] orch_model not applied, the head stays") != std::string::npos,
                             r.pendingMem.c_str());
    const std::string want =
        "Anthropic is paused by your monthly limit; replies already fail over automatically and return to "
        "Anthropic when it lifts.";
    TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find(want) != std::string::npos, r.pendingMem.c_str());
  }
}

// Told why, the owner can still have it: a LATER owner message that names the provider
// (or the model) within the window applies the switch, the same words sent again
// included. A message that does not name it, a turn the owner did not write, or a reply
// after the window stays refused; a refusal on a turn the owner did not write is not one
// the owner can confirm, and it tells that turn only that the head stays.
static void test_a_paused_head_moves_only_on_the_owners_explicit_second_ask() {
  nimbus::orch::headSwitchGuard().reset();
  Rec r;
  PausedHead h;
  std::string sum = switchTo(r, h, "mistral", "");   // an owner-chat turn with no owner message asks first
  TEST_ASSERT_EQUAL_STRING("orch_model(no change) mistral/good-latest: Anthropic stays the main provider: only "
                           "the owner can move it. \nAnthropic stays the main provider: only the owner can move it.",
                           sum.c_str());
  h.now += 60000;
  sum = switchTo(r, h, "mistral", "switch to mistral since anthropic is out of budget");
  TEST_ASSERT_TRUE_MESSAGE(sum.rfind("orch_model(no change) ", 0) == 0, sum.c_str());
  TEST_ASSERT_TRUE_MESSAGE(
      sum.find("To make Mistral your main provider anyway, say \"switch to Mistral\" again") != std::string::npos,
      sum.c_str());
  h.now += 60000;
  sum = switchTo(r, h, "mistral", "ok, thanks");                                           // names nothing
  TEST_ASSERT_TRUE(sum.rfind("orch_model(no change) ", 0) == 0);
  h.now += 60000;
  sum = switchTo(r, h, "mistral", "", /*scheduled=*/true);                                 // a routine
  // CUM-813: refused before the pause check (only the owner writing now may switch),
  // and it leaves the owner's pending confirmation untouched.
  TEST_ASSERT_TRUE_MESSAGE(sum.rfind("orch_model(refused) ", 0) == 0, sum.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  h.now += 60000;
  sum = switchTo(r, h, "mistral", "switch to mistral since anthropic is out of budget");   // the same words again
  TEST_ASSERT_EQUAL_STRING("orch_model(mistral/good-latest) ", sum.c_str());
  TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
  // The confirmation is spent: the next ask starts over. And it expires.
  h.now += 60000;
  TEST_ASSERT_TRUE(switchTo(r, h, "openai", "use gpt then").rfind("orch_model(no change) ", 0) == 0);
  h.now += nimbus::orch::HeadSwitchGuard::kConfirmMs;
  TEST_ASSERT_TRUE(switchTo(r, h, "openai", "yes, gpt for good").rfind("orch_model(no change) ", 0) == 0);
  TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
}

// HFM review, MEDIUM: the 26 Oct sequence, then the owner's natural follow-ups. A refusal the
// MODEL started on its own (the owner never asked for Mistral) leaves nothing to confirm, and a
// later message that only mentions Mistral, or says to keep Anthropic, confirms nothing: only
// the owner's own words asking to switch to the target do, twice (the first is told why).
static void test_lumis_sequence_never_moves_the_head() {
  nimbus::orch::headSwitchGuard().reset();
  Rec r;
  PausedHead h;
  for (const char* owner : {"Hmm I thought anthropic is out of budget", "ok, so mistral is answering for now?",
                            "no, keep anthropic, mistral is fine meanwhile", "don't switch to mistral",
                            "what does mistral cost?"}) {
    h.now += 60000;
    const std::string sum = switchTo(r, h, "mistral", owner);
    TEST_ASSERT_TRUE_MESSAGE(sum.rfind("orch_model(no change) ", 0) == 0, owner);
  }
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  h.now += 60000;
  TEST_ASSERT_TRUE(switchTo(r, h, "mistral", "switch to mistral please").rfind("orch_model(no change) ", 0) == 0);
  h.now += 60000;
  TEST_ASSERT_EQUAL_STRING("orch_model(mistral/good-latest) ",
                           switchTo(r, h, "mistral", "yes, switch to Mistral").c_str());
}

// Unaffected: an open head, a model change within the paused head's own provider, and a
// device that supplies no pause facts (host rigs).
static void test_orch_model_is_unchanged_for_an_open_head_or_the_same_provider() {
  nimbus::orch::headSwitchGuard().reset();
  Rec r;
  PausedHead h;
  TEST_ASSERT_EQUAL_STRING("orch_model(anthropic/good-latest) ", switchTo(r, h, "anthropic", "opus please").c_str());
  h.pause = nimbus::orch::HeadPause();   // the limit lifted
  TEST_ASSERT_EQUAL_STRING("orch_model(mistral/good-latest) ", switchTo(r, h, "mistral", "use mistral").c_str());
  Rec r2;
  ApplyDeps bare = makeDeps(r2);   // no headPause: no guard
  std::string risk;
  TEST_ASSERT_EQUAL_STRING("orch_model(mistral/good-latest) ",
                           agent::applyDeviceElement(
                               "{\"type\":\"orch_model\",\"provider\":\"mistral\",\"model\":\"good-latest\"}", false,
                               "1001", bare, &risk)
                               .c_str());
}

// Class rule over every way a head is closed: each one keeps the head, and the switch
// is not counted as done (the claim check holds a "switched" reply against it).
static void test_every_closed_head_keeps_the_head_and_backs_no_switch_claim() {
  using nimbus::orch::ParkKind;
  struct Case { uint8_t pause; ParkKind park; bool over; };
  const Case cases[] = {{nimbus::orch::kPauseProviderLimit, ParkKind::None, false},
                        {nimbus::orch::kPauseSpendCeiling, ParkKind::None, false},
                        {nimbus::orch::kPauseOwner, ParkKind::None, false},
                        {0, ParkKind::Billing, false},
                        {0, ParkKind::Auth, false},
                        {0, ParkKind::None, true}};
  for (const Case& c : cases) {
    nimbus::orch::headSwitchGuard().reset();
    Rec r;
    PausedHead h;
    h.pause = nimbus::orch::HeadPause{c.pause, c.park, c.over};
    TEST_ASSERT_FALSE(h.clause().empty());
    const std::string sum = switchTo(r, h, "mistral", "switch to mistral");
    TEST_ASSERT_TRUE_MESSAGE(sum.rfind("orch_model(no change) ", 0) == 0, sum.c_str());
    TEST_ASSERT_TRUE(sum.find(h.clause() + " To make Mistral") != std::string::npos);
    nimbus::orch::FxKind k;
    bool landed = true;
    TEST_ASSERT_TRUE(nimbus::orch::deviceSummaryEffect(sum, k, landed));
    TEST_ASSERT_FALSE(landed);
  }
  TEST_ASSERT_TRUE(nimbus::orch::headPauseNote("Anthropic", nimbus::orch::HeadPause{}).empty());
  // The copy pass's last read: a usage-limit park (billing at 400) puts the base words in the summary a model reads,
  // while the owner's note says it in the decision's words.
  nimbus::orch::headSwitchGuard().reset();
  Rec r;
  PausedHead h;
  h.pause = nimbus::orch::HeadPause{0, ParkKind::Billing, false, 400};
  h.owner = "switch to mistral";
  h.msg = 9001;
  ApplyDeps d = pausedDeps(r, h);
  std::string risk;
  const std::string sum = agent::applyDeviceElement(R"({"type":"orch_model","provider":"mistral","model":"good-latest"})",
                                                    false, "1001", d, &risk);
  // The summary and the risk note are both appended to what a model reads (the device tool's result; engine 1's
  // mid-turn result): one form, the base words, in both; no owner-side word in either.
  const char* base = "Anthropic is out of credit; replies already fail over automatically and return to Anthropic once "
                     "credit is added.";
  TEST_ASSERT_TRUE_MESSAGE(sum.find(base) != std::string::npos, sum.c_str());
  TEST_ASSERT_TRUE_MESSAGE(risk.find(base) != std::string::npos, risk.c_str());
  for (const std::string* t : {&sum, static_cast<const std::string*>(&risk)}) {
    TEST_ASSERT_TRUE_MESSAGE(t->find("is refusing this account") == std::string::npos, t->c_str());
    TEST_ASSERT_TRUE_MESSAGE(t->find("the AI model picked for it") == std::string::npos, t->c_str());
  }
}

// ---- orch_model validation --------------------------------------------------

static void test_orch_model_valid_and_keyed_applies() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(
      turnWithDevice("{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"good-fable\"}"),
      "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
  TEST_ASSERT_EQUAL_STRING("anthropic", r.hostModelSet[0].first.c_str());
  TEST_ASSERT_EQUAL_STRING("good-fable", r.hostModelSet[0].second.c_str());
}

static void test_orch_model_invalid_model_refused() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(
      turnWithDevice("{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"bogus\"}"),
      "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  TEST_ASSERT_TRUE(LogCapture::contains("orch_model(invalid)"));
}

static void test_orch_model_keyless_provider_refused() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  d.providerHasKey = [](const std::string& p) { return p != "zai"; };
  agent::applyTurn(
      turnWithDevice("{\"type\":\"orch_model\",\"provider\":\"zai\",\"model\":\"good-x\"}"),
      "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  TEST_ASSERT_TRUE(LogCapture::contains("orch_model(no-key)"));
}


// Lane F: orch_model asks THE check over the model store (the device's modelIsValid is
// store::modelSelectable). claude-sonnet-5-5 is in the Oct 2026 store but was in no
// compiled list and not in Lumi's 8-id NVS list, so "switch to Sonnet 5.5" was refused
// ("No Sonnet 5.5 in what I can access"); now an id in the file applies, and an id the
// file does not list (nor the cold-start list) is still refused.
static void test_orch_model_id_in_the_store_applies() {
  std::string body;
  {
    FILE* f = std::fopen("test/support/fixtures/models_2026-10/anthropic.json", "rb");
    TEST_ASSERT_NOT_NULL(f);
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) body.append(buf, n);
    std::fclose(f);
  }
  nimbus::orch::ModelHarvest h;
  h.provider = "anthropic";
  nimbus::orch::harvestBody(h, body.data(), body.size());
  nimbus::orch::finishHarvest(h);
  nimbus::orch::ModelStoreMeta meta;
  meta.choices = nimbus::orch::directChoices("anthropic", h.rows, 0);
  static std::string store;
  store = nimbus::orch::serializeModelStore(meta, h.rows);
  for (const char* model : {"claude-sonnet-5-5", "claude-opus-4-7", "claude-imaginary-9"}) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    d.modelIsValid = [](const std::string& p, const std::string& m) {
      nimbus::orch::SelectableSources src;
      src.storeText = &store;
      src.coldStart = nimbus::orch::staticModelChoices(p.c_str());
      return nimbus::orch::modelSelectable(p, m, nimbus::orch::PickRole::Any, src);
    };
    ApplyState st = makeState(r);
    bool spawned = false;
    const std::string turn =
        std::string("{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"") + model + "\"}";
    agent::applyTurn(turnWithDevice(turn.c_str()), "1001", d, st, spawned);
    const bool listed = std::string(model) != "claude-imaginary-9";
    TEST_ASSERT_EQUAL_MESSAGE(listed ? 1 : 0, (int)r.hostModelSet.size(), model);
    if (listed) TEST_ASSERT_EQUAL_STRING(model, r.hostModelSet[0].second.c_str());
  }
  TEST_ASSERT_FALSE(nimbus::orch::modelInChoices(meta.choices, "claude-opus-4-7"));   // past the short list
}

// ---- reply / ask / Done. ----------------------------------------------------

// CUM-514 (L20 docs audit): the order the prompt now states - a turn's mem_write
// is stored BEFORE its reply is delivered (so a reply delivered at all means the
// write already ran; whether it SUCCEEDED the model still cannot see).
static void test_mem_write_is_stored_before_the_reply_is_delivered() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  std::vector<std::string> order;
  auto mem = d.memDispatch;
  d.memDispatch = [&order, mem](const char* n, ArduinoJson::JsonObjectConst a,
                                const nimbus::orch::Principal& p) {
    order.push_back(std::string("mem:") + n);
    return mem(n, a, p);
  };
  d.deliver = [&order](const std::string&, const std::string& t) { order.push_back("deliver:" + t); };
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  t.reply = "I'll remember that.";
  nimbus::orch::MemWrite w;
  w.content = "Dana uses 45x240 mm studs";
  t.mem_write.push_back(w);
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(2, (int)order.size());
  TEST_ASSERT_EQUAL_STRING("mem:memory.write", order[0].c_str());
  TEST_ASSERT_EQUAL_STRING("deliver:I'll remember that.", order[1].c_str());
}

// The tell/poll nudge names the real channel, never the retired await[] field.
static void test_tell_poll_nudge_does_not_mention_await() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::SessionOp op;
  op.op = "tell";
  op.id = "job0001";
  t.session_ops.push_back(op);
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_TRUE(r.pendingMem.find("[FRESH RESULTS]") != std::string::npos);
  TEST_ASSERT_TRUE(r.pendingMem.find("await") == std::string::npos);
}

static void test_reply_and_ask_deliver_as_one_message() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  t.reply = "Here's the status.";
  t.ask = "Want details?";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING("Here's the status.\n\nWant details?",
                           r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(1, r.emitAsks);
  // One message, one history row: the ask rides the reply's row.
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());
  TEST_ASSERT_EQUAL_STRING("Here's the status.\n\nWant details?", r.captured[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Here's the status.", st.lastReply.c_str());
}

// Row 52: a question written into both fields is delivered once; the ask is
// still emitted (the client offers a reply). Counter-test: an ask that is not
// the reply's ending, or only appears mid-reply, is still appended.
static void test_lane_l_an_ask_the_reply_already_ends_with_is_not_repeated() {
  struct Case { const char* reply; const char* ask; const char* want; };
  const Case cases[] = {
      {"Here's the status. Want details?", "Want details?", "Here's the status. Want details?"},
      {"Here's the status. Want details?\n", "  Want details?", "Here's the status. Want details?\n"},
      {"Want details? Here's the status.", "Want details?", "Want details? Here's the status.\n\nWant details?"},
      {"Here's the status.", "Want details?", "Here's the status.\n\nWant details?"},
  };
  for (const Case& c : cases) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    Turn t;
    t.reply = c.reply;
    t.ask = c.ask;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.delivered.size(), c.reply);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.want, r.delivered[0].second.c_str(), c.reply);
    TEST_ASSERT_EQUAL_MESSAGE(1, r.emitAsks, c.reply);
  }
}

static void test_empty_turn_never_reads_as_done() {
  // VN reality check, 1 Nov: "What is my sister's cat called?" got "Done." because an
  // empty model reply signalled completion. A turn that did nothing tells the owner the
  // answer was empty, on every channel; the completion signal is for a turn that acted.
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(Turn{}, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.turnCompletes.size());
  // The words themselves: neither of the two lines can be a bare "Done."
  for (const char* line : {agent::kEmptyAnswer, agent::kNoMessageAfterAction})
    TEST_ASSERT_TRUE_MESSAGE(std::string(line).find("Done") == std::string::npos, line);
}

// The counter-tests: scheduled and background turns stay silent (the owner's complaint
// about routines pinging), and a turn that acted still gets the completion signal.
static void test_empty_turn_stays_silent_when_nobody_waits() {
  {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    st.scheduledTurn = true;
    bool spawned = false;
    agent::applyTurn(Turn{}, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
  }
  {
    const nimbus::orch::BackgroundTurnScope background;
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    agent::applyTurn(Turn{}, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
  }
}

// A lookup or a scratchpad note is not an action: that turn still answered nothing.
static void test_a_lookup_alone_is_not_an_action() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  Ledger claims;
  claims.effects().add(nimbus::orch::FxKind::Read, true);
  claims.effects().add(nimbus::orch::FxKind::Scratch, true);
  st.effects = &claims.effects();
  bool spawned = false;
  agent::applyTurn(Turn{}, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, r.delivered[0].second.c_str());
}

static void test_turn_that_acted_says_so_without_inventing_done() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  Turn t;
  nimbus::orch::MemWrite w;
  w.content = "the cat is called Pixel";
  t.mem_write.push_back(w);
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING(agent::kNoMessageAfterAction, r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.turnCompletes.size());
}

// A background turn that acted still resolves through the completion signal, unheard.
static void test_background_turn_signals_completion_only() {
  const nimbus::orch::BackgroundTurnScope background;
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(Turn{}, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
  TEST_ASSERT_EQUAL(1, (int)r.turnCompletes.size());
}

// A spawn or a tool-reply already stands on its own -> no completion signal needed.
static void test_completion_suppressed_after_spawn() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  Turn t; nimbus::orch::Spawn s; s.task = "x"; t.spawn.push_back(s);
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, (int)r.turnCompletes.size());
}

// Interactive spawn keeps quiet=false (ack shown); a scheduled turn passes quiet=true
// (ack suppressed downstream in the job engine so a loop emits one deliverable).
static void test_spawn_quiet_flag_tracks_scheduled_turn() {
  {
    Rec r; ApplyDeps d = makeDeps(r); ApplyState st = makeState(r, /*scheduled*/false);
    Turn t; nimbus::orch::Spawn s; s.task = "x"; t.spawn.push_back(s);
    bool sp = false; agent::applyTurn(t, "1001", d, st, sp);
    TEST_ASSERT_FALSE(r.lastSpawnQuiet);
  }
  {
    Rec r; ApplyDeps d = makeDeps(r); ApplyState st = makeState(r, /*scheduled*/true);
    Turn t; nimbus::orch::Spawn s; s.task = "x"; t.spawn.push_back(s);
    bool sp = false; agent::applyTurn(t, "1001", d, st, sp);
    TEST_ASSERT_TRUE(r.lastSpawnQuiet);
  }
}

static void test_done_suppressed_after_spawn_or_tool_reply() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::Spawn s;
  s.task = "research something";
  t.spawn.push_back(s);
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_TRUE(spawned);
  TEST_ASSERT_EQUAL(0, (int)r.delivered.size());   // no bare "Done." after a spawn
  TEST_ASSERT_EQUAL(1, r.noteSpawns);

  Rec r2;
  ApplyDeps d2 = makeDeps(r2);
  ApplyState st2 = makeState(r2);
  st2.toolRepliedThisTurn = true;
  bool spawned2 = false;
  agent::applyTurn(Turn{}, "1001", d2, st2, spawned2);
  TEST_ASSERT_EQUAL(0, (int)r2.delivered.size());  // tool already answered
}

// ---- sessions ---------------------------------------------------------------

static void test_session_ops_spawn_terminate_tell() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::SessionOp sp;
  sp.op = "spawn";
  sp.task = "dig into logs";
  t.session_ops.push_back(sp);
  nimbus::orch::SessionOp term;
  term.op = "terminate";
  term.id = "job0042";
  t.session_ops.push_back(term);
  nimbus::orch::SessionOp tell;
  tell.op = "tell";
  tell.id = "job0042";
  tell.message = "hurry up";
  t.session_ops.push_back(tell);
  t.reply = "ok";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_TRUE(spawned);
  TEST_ASSERT_EQUAL_STRING("dig into logs", r.enqueued[0].c_str());
  TEST_ASSERT_EQUAL_STRING("job0042", r.cancelled[0].c_str());
  TEST_ASSERT_TRUE(r.delivered[0].second.find("Stopped job0042.") == 0);
  // tell -> the unsupported boundary is fed back through deferred results.
  TEST_ASSERT_TRUE(r.pendingMem.find("'tell' isn't supported") != std::string::npos);
}

// Lane QW4 (CUM-774): a stop the provider has not confirmed is never reported as done.
static void test_an_unconfirmed_terminate_is_not_reported_as_stopped() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  d.sessionStopping = [](const std::string& id) { return id == "job0042"; };
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::SessionOp term;
  term.op = "terminate";
  term.id = "job0042";
  t.session_ops.push_back(term);
  t.reply = "ok";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL_STRING("job0042", r.cancelled[0].c_str());
  const std::string said = r.delivered[0].second;
  TEST_ASSERT_TRUE(said.find("Asked the provider to stop job0042.") == 0);
  TEST_ASSERT_TRUE(said.find("not confirmed yet") != std::string::npos);
  TEST_ASSERT_TRUE(said.find("Stopped") == std::string::npos);
}

static void test_await_aims_round_robin() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  t.await_.push_back("job0007");
  t.reply = "checking";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL_STRING("job0007", r.awaited.c_str());
}

// ---- memory -----------------------------------------------------------------

static void test_mem_write_and_query_dispatch_under_lock() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::MemWrite w;
  w.content = "owner likes tea";
  w.importance = 0.9;
  w.permanent = true;
  t.mem_write.push_back(w);
  t.mem_query.push_back("what drinks");
  t.reply = "noted";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, r.locks);
  TEST_ASSERT_EQUAL(2, (int)r.memCalls.size());
  TEST_ASSERT_TRUE(r.memCalls[0].find("memory.write:") == 0);
  TEST_ASSERT_TRUE(r.memCalls[0].find("owner likes tea") != std::string::npos);
  TEST_ASSERT_TRUE(r.memCalls[1].find("memory.search:") == 0);
  TEST_ASSERT_EQUAL(1, r.persists);   // persisted exactly once
  TEST_ASSERT_TRUE(r.pendingMem.find("what drinks -> ok-output") != std::string::npos);
  // The memsaved cue fired for the successful write; reply cue for the text.
  TEST_ASSERT_TRUE(std::find(r.cues.begin(), r.cues.end(), "memsaved") != r.cues.end());
}

// CUM-536: a turn that read a sub-agent result whose connector never ran stores
// none of it. Every mem_write item is refused (no memory.write call, no persist,
// no memsaved cue), the refusal is fed back for the next turn, and a mem_query in
// the same turn still runs.
static void test_unverified_connector_turn_refuses_mem_write() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  st.unverifiedConnector = true;
  bool spawned = false;
  Turn t;
  nimbus::orch::MemWrite w;
  w.content = "Dana's calendar this week: Team Stand-up Mon 09:00";
  t.mem_write.push_back(w);
  t.mem_query.push_back("dana calendar");
  t.reply = "Here is your week";
  agent::applyTurn(t, "web", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.memCalls.size());
  TEST_ASSERT_TRUE(r.memCalls[0].find("memory.search:") == 0);   // the query still ran
  TEST_ASSERT_EQUAL(0, r.persists);
  TEST_ASSERT_TRUE(std::find(r.cues.begin(), r.cues.end(), "memsaved") == r.cues.end());
  TEST_ASSERT_TRUE(r.pendingMem.find("[MEMORY] Not stored: this turn carries a sub-agent "
                                     "result whose connector was NOT called") != std::string::npos);
  TEST_ASSERT_TRUE(LogCapture::contains(
      "orchestrator: mem_write refused (1 item(s)) - unverified connector result"));
  // The same turn without the flag stores as before (the rail is the flag, not the text).
  Rec r2;
  ApplyDeps d2 = makeDeps(r2);
  ApplyState st2 = makeState(r2);
  agent::applyTurn(t, "web", d2, st2, spawned);
  TEST_ASSERT_TRUE(r2.memCalls[0].find("memory.write:") == 0);
  TEST_ASSERT_EQUAL(1, r2.persists);
}

static void test_mem_query_only_does_not_persist() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  t.mem_query.push_back("just a lookup");
  t.reply = "looking";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(0, r.persists);
}

// ---- lane S: the claim check against the turn's real outcomes ---------------

static Turn replyTurn(const char* reply) {
  Turn t;
  t.reply = reply;
  return t;
}

// The device's own note on a reply whose tts was not voiced (apply.cpp noteUnspoken). Since
// RB-Q1b it is the only line about speech: the claim check's "(Correction: that was not
// spoken aloud.)" is gone. A device line since RB-Q1c (ruling 34): "Note: ..." on its own line.
static const char kUnspokenLead[] = "\n\nNote: that could not be spoken aloud (";

static bool startsWith(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

// Apply with the turn's ledger attached; returns the one delivered text.
static std::string applyChecked(Rec& r, ApplyDeps& d, const Turn& t, Ledger& cc,
                                bool unverified = false, bool* spawnedOut = nullptr) {
  ApplyState st = makeState(r);
  st.unverifiedConnector = unverified;
  st.effects = &cc.effects();
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  if (spawnedOut) *spawnedOut = spawned;
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  if (!t.reply.empty()) TEST_ASSERT_EQUAL_STRING(r.delivered[0].second.c_str(), st.delivered.c_str());
  return r.delivered[0].second;
}

// Since RB-Q1b (v5.2.0) a reply is never given a line made from its words: a write that
// did not land is recorded in the ledger (and fed back to the head), and the reply goes out
// as written, once.
static void test_claims_failed_memory_write_is_recorded_not_appended() {
  for (int unverified = 0; unverified < 2; unverified++) {
    Rec r;
    r.memSuccess = unverified != 0;   // case 0: the store failed; case 1: refused (CUM-536)
    ApplyDeps d = makeDeps(r);
    Turn t = replyTurn("Logged your run.");
    nimbus::orch::MemWrite w;
    w.content = "ran 5 km";
    t.mem_write.push_back(w);
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc, unverified != 0);
    TEST_ASSERT_EQUAL_STRING("Logged your run.", out.c_str());
    TEST_ASSERT_EQUAL(1, cc.effects().countFailed(nimbus::orch::FxKind::MemWrite));
    // The history keeps what the owner saw.
    TEST_ASSERT_EQUAL_STRING(out.c_str(), r.captured[0].c_str());
  }
  // Counter-case: the write stored, no line.
  Rec r;
  ApplyDeps d = makeDeps(r);
  Turn t = replyTurn("Logged your run.");
  t.mem_write.push_back(nimbus::orch::MemWrite{"ran 5 km", 0.5, false, ""});
  Ledger cc;
  cc.beginTurn();
  TEST_ASSERT_EQUAL_STRING("Logged your run.", applyChecked(r, d, t, cc).c_str());
}

// Lane P meets lane S: a queued write is NOT a stored one. The ledger records it as not
// landed and the head hears it next turn; the reply is delivered as written (RB-Q1b).
static void test_claims_queued_write_backs_no_save_claim() {
  Rec r;
  r.memCode = nimbus::orch::kMemOutcomeQueued;
  r.memSuccess = true;             // the dispatcher answered ok: the fact is queued
  ApplyDeps d = makeDeps(r);
  Turn t = replyTurn("Saved your pool locker code.");
  nimbus::orch::MemWrite w;
  w.content = "my pool locker code is 4417";
  t.mem_write.push_back(w);
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_EQUAL_STRING("Saved your pool locker code.", out.c_str());
  TEST_ASSERT_FALSE(cc.effects().anyOk(nimbus::orch::FxKind::MemWrite));
  TEST_ASSERT_TRUE(r.pendingMem.find("[MEMORY] mem_write \"my pool locker code is 4417\" -> ") !=
                   std::string::npos);
}

static void test_claims_refused_enqueue_is_not_a_spawn() {
  for (int accept = 0; accept < 2; accept++) {
    Rec r;
    r.acceptSpawns = accept != 0;
    ApplyDeps d = makeDeps(r);
    Turn t = replyTurn("I have started a research sub-agent on it.");
    nimbus::orch::SessionOp op;
    op.op = "spawn";
    op.task = "find car seat reviews";
    t.session_ops.push_back(op);
    Ledger cc;
    cc.beginTurn();
    bool spawned = true;
    const std::string out = applyChecked(r, d, t, cc, false, &spawned);
    TEST_ASSERT_EQUAL(accept != 0, spawned);   // spawnedOut counts accepted spawns only
    TEST_ASSERT_EQUAL_STRING("I have started a research sub-agent on it.", out.c_str());   // nothing appended
    TEST_ASSERT_EQUAL(accept ? 1 : 0, cc.effects().countOk(nimbus::orch::FxKind::Spawn));
    TEST_ASSERT_EQUAL(accept ? 0 : 1, cc.effects().countFailed(nimbus::orch::FxKind::SpawnRefused));
  }
}

static void test_claims_ram_only_scratchpad_against_a_durability_claim() {
  const char* reply = "Put it in my notes, loaded into every single turn, reboot or not.";
  for (int ramOnly = 0; ramOnly < 2; ramOnly++) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    d.principalFor = [](const std::string& c) {
      return nimbus::orch::principalForRole(c, nimbus::orch::Role::Admin);   // the scratchpad is admin-only
    };
    d.applyScratch = [ramOnly](const nimbus::orch::ScratchUpdate&) {
      return ramOnly ? agent::ScratchOutcome::AppliedRamOnly : agent::ScratchOutcome::Applied;
    };
    Turn t = replyTurn(reply);
    t.scratchpad.present = true;
    t.scratchpad.hasLong = true;
    t.scratchpad.longItems = {"no em dashes"};
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(reply, out.c_str(), ramOnly ? "full NVS" : "fresh device");
    TEST_ASSERT_EQUAL_MESSAGE(ramOnly != 0, cc.effects().anyOk(nimbus::orch::FxKind::ScratchRamOnly),
                              ramOnly ? "full NVS" : "fresh device");
  }
}

// A device action that did not run (voice replies off: a tts is a no-op) is recorded as not
// spoken; the reply gets no claim line (RB-Q1b), only the device's own note on the failed tts.
static void test_claims_noop_device_action_backs_nothing() {
  for (int voice = 0; voice < 2; voice++) {
    Rec r;
    ApplyDeps d = makeDeps(r, /*tts=*/voice != 0);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
    t.reply = "I read it aloud for you.";
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc);
    TEST_ASSERT_TRUE_MESSAGE(out.find("(Correction") == std::string::npos, voice ? "voice on" : "voice off");
    TEST_ASSERT_EQUAL_MESSAGE(voice != 0, cc.effects().anyOk(nimbus::orch::FxKind::Speak), voice ? "voice on" : "voice off");
  }
}

// DoD (1): the tts action reports what really happened. Spoken on the speaker: the
// summary token is the pre-lift literal, the text is captured, the ledger backs a "read
// it aloud" claim.
static void test_tts_spoken_on_the_speaker_is_recorded() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "I read it aloud for you.";
  Ledger cc;
  cc.beginTurn();
  TEST_ASSERT_EQUAL_STRING("I read it aloud for you.", applyChecked(r, d, t, cc).c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("device[tts ]"));
  TEST_ASSERT_EQUAL(1, cc.effects().countOk(nimbus::orch::FxKind::Speak));
  TEST_ASSERT_EQUAL(2, (int)r.captured.size());   // the voiced line, then the reply
  TEST_ASSERT_EQUAL_STRING("hello", r.captured[0].c_str());
}

// Volume 0: the speaker would play silence, so the action is NOT spoken: the sink is
// never asked, nothing is captured as said, a "read it aloud" reply gets the device's note
// with the reason and the head learns why on its next turn.
static void test_tts_at_volume_zero_is_not_spoken() {
  Rec r;
  r.volume = 0;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "I read it aloud for you.";
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_EQUAL(0, (int)r.spoken.size());
  TEST_ASSERT_TRUE(LogCapture::contains("tts(not-spoken: the speaker volume is 0, so speech would play as silence)"));
  TEST_ASSERT_EQUAL_STRING((std::string("I read it aloud for you.") + kUnspokenLead +
                            "the speaker volume is 0, so speech would play as silence).").c_str(),
                           out.c_str());
  TEST_ASSERT_EQUAL(0, cc.effects().countOk(nimbus::orch::FxKind::Speak));
  TEST_ASSERT_EQUAL(1, cc.effects().countFailed(nimbus::orch::FxKind::Speak));
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());   // the reply row only: nothing was said aloud
  TEST_ASSERT_EQUAL_STRING(out.c_str(), r.captured[0].c_str());
  TEST_ASSERT_TRUE(r.pendingMem.find("[DEVICE] tts was not spoken: the speaker volume is 0") !=
                   std::string::npos);
  // Counter-test: the volume the same turn raised first is read live, and then it speaks.
  Rec r2;
  r2.volume = 0;
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  d2.execConfig = [&r2](const ValidatedAction& va) {
    if (va.hasSfxVol) r2.volume = va.sfxVol;
    return true;
  };
  Turn t2;
  nimbus::orch::DeviceAction raise, say;
  raise.json = "{\"type\":\"config\",\"sfxVol\":40}";
  say.json = "{\"type\":\"tts\",\"text\":\"hello\"}";
  t2.device = {raise, say};
  ApplyState st2 = makeState(r2);
  bool spawned = false;
  agent::applyTurn(t2, "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL(1, (int)r2.spoken.size());
}

// The sink says it could not voice the text (speaker fault, synthesis failed, Telegram
// refused): the same treatment, with the sink's reason.
static void test_tts_sink_failure_is_not_spoken() {
  Rec r;
  r.speakAnswer = nimbus::orch::SpeakOutcome::failed("text-to-speech failed: the voice provider is paused");
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "Spoken.";
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_EQUAL(1, (int)r.spoken.size());
  TEST_ASSERT_EQUAL_STRING(
      (std::string("Spoken.") + kUnspokenLead + "text-to-speech failed: the voice provider is paused).").c_str(),
      out.c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("tts(not-spoken: text-to-speech failed: the voice provider is paused)"));
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());
  // A sink that gives no reason, and one that gives a long multi-line one, stay bounded
  // and readable.
  Rec r2;
  r2.speakAnswer = nimbus::orch::SpeakOutcome::failed("");
  ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
  ApplyState st2 = makeState(r2);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"tts\":\"hello\"}"), "1001", d2, st2, spawned);
  TEST_ASSERT_TRUE(LogCapture::contains("tts(not-spoken: no reason was given)"));
  Rec r3;
  r3.speakAnswer = nimbus::orch::SpeakOutcome::failed(std::string("line one\nline two ") + std::string(300, 'z'));
  ApplyDeps d3 = makeDeps(r3, /*tts=*/true);
  ApplyState st3 = makeState(r3);
  agent::applyTurn(turnWithDevice("{\"tts\":\"hello\"}"), "1001", d3, st3, spawned);
  TEST_ASSERT_TRUE(LogCapture::contains("tts(not-spoken: line one line two zzzz"));
  TEST_ASSERT_TRUE(r3.pendingMem.size() < 300);
}

// The fallback: the speaker could not play it and Telegram delivered a voice message
// with a message id. The ledger holds a receipted voice send (not a Speak), so "voice
// message sent" and "read it aloud" are both backed, and the history keeps what arrived.
static void test_tts_delivered_to_telegram_carries_the_receipt() {
  const char* replies[] = {"I sent you a voice message.", "I read it aloud for you."};
  for (const char* reply : replies) {
    Rec r;
    r.speakAnswer = nimbus::orch::SpeakOutcome::delivered("41", "hello there");
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
    t.reply = reply;
    Ledger cc;
    cc.beginTurn();
    TEST_ASSERT_EQUAL_STRING_MESSAGE(reply, applyChecked(r, d, t, cc).c_str(), reply);
    TEST_ASSERT_TRUE(LogCapture::contains("tts(telegram message_id 41)"));
    TEST_ASSERT_TRUE(nimbus::orch::voiceDelivered(cc.effects()));
    TEST_ASSERT_EQUAL(0, cc.effects().countOk(nimbus::orch::FxKind::Speak));
    TEST_ASSERT_EQUAL_STRING("hello there", r.captured[0].c_str());
  }
  // A sink that says Telegram but gives no id is not a delivery.
  Rec r;
  r.speakAnswer = nimbus::orch::SpeakOutcome::delivered("", "hello");
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "I sent you a voice message.";
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_TRUE(out.find("(Correction") == std::string::npos);
  TEST_ASSERT_FALSE(nimbus::orch::voiceDelivered(cc.effects()));
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());
}

// The reply's words are never held against what happened (RB-Q1b): whatever it says, a tts
// that played (speaker or a receipted voice message) adds nothing, and one that did not adds
// the device's note with its reason.
static void test_tts_voice_claims_are_checked_against_what_happened() {
  struct Row { const char* reply; bool spoken; bool telegram; const char* line; };
  const Row rows[] = {
      {"I sent you a voice message.", true, false, ""},
      {"I read it aloud.", true, false, ""},
      {"I read it aloud.", false, true, ""},
      {"I sent you a voice message.", false, true, ""},
      {"I read it aloud.", false, false, "the speaker is marked faulty)."},
      {"I sent you a voice message.", false, false, "the speaker is marked faulty)."},
  };
  for (const Row& row : rows) {
    Rec r;
    r.speakAnswer = row.spoken ? nimbus::orch::SpeakOutcome::spoke()
                    : row.telegram ? nimbus::orch::SpeakOutcome::delivered("7")
                                   : nimbus::orch::SpeakOutcome::failed("the speaker is marked faulty");
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
    t.reply = row.reply;
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc);
    const std::string want = std::string(row.reply) + (row.line[0] ? std::string(kUnspokenLead) + row.line : "");
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), out.c_str(), row.reply);
  }
}

// The fallback went out but Telegram never confirmed it (HTTP 0, an unreadable answer): the
// voice message may have arrived, so the device's note says so ("may not have arrived"), and a
// refused upload's note says it did not arrive. No claim line either way (RB-Q1b).
static void test_tts_fallback_that_telegram_did_not_confirm_may_have_arrived() {
  const char* replies[] = {"I read it aloud for you.", "I sent you a voice message."};
  for (const char* reply : replies) {
    Rec r;
    r.speakAnswer = nimbus::orch::SpeakOutcome::failed(
        "the speaker is marked faulty; Telegram sent no confirmation (HTTP 0)", /*unconfirmed=*/true);
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
    t.reply = reply;
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc);
    TEST_ASSERT_TRUE_MESSAGE(startsWith(out, std::string(reply) + kUnspokenLead), out.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("may not have arrived") != std::string::npos, out.c_str());
    TEST_ASSERT_TRUE_MESSAGE(out.find("(Correction") == std::string::npos, out.c_str());
  }
  // A refused upload says it did not arrive: "was not spoken".
  Rec r;
  r.speakAnswer = nimbus::orch::SpeakOutcome::failed(
      "the speaker is marked faulty; the Telegram voice message did not arrive: Telegram did not accept it "
      "(Bad Request: chat not found)");
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "I read it aloud for you.";
  Ledger cc;
  cc.beginTurn();
  const std::string refused = applyChecked(r, d, t, cc);
  TEST_ASSERT_TRUE_MESSAGE(startsWith(refused, std::string("I read it aloud for you.") + kUnspokenLead), refused.c_str());
  TEST_ASSERT_TRUE_MESSAGE(refused.find("did not arrive") != std::string::npos, refused.c_str());
  TEST_ASSERT_TRUE_MESSAGE(refused.find("(Correction") == std::string::npos, refused.c_str());
}

// The unconfirmed state rides a flag and the summary leads with a fixed phrase: a long speaker
// reason can never push the marker past the summary's length cap, and the ledger still holds
// the failed unconfirmed voice send.
static void test_tts_unconfirmed_survives_a_long_reason() {
  Rec r;
  r.speakAnswer = nimbus::orch::SpeakOutcome::failed(
      std::string("text-to-speech failed: truncated at 543843 B (the speech audio did not arrive whole) and ") +
          std::string(200, 'x'),
      /*unconfirmed=*/true);
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  t.reply = "I read it aloud for you.";
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_TRUE_MESSAGE(startsWith(out, std::string("I read it aloud for you.") + kUnspokenLead), out.c_str());
  TEST_ASSERT_TRUE_MESSAGE(out.find("may not have arrived") != std::string::npos, out.c_str());
  TEST_ASSERT_TRUE(LogCapture::contains("tts(not-spoken: the Telegram voice message may not have arrived; "));
}

// The sink is told which chat the turn is in, so the Telegram fallback can go there (a guest's
// request is never voiced into the owner's chat). The mid-turn device.control path passes it too.
static void test_tts_is_asked_for_the_turns_chat() {
  Rec r;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}"), "1001", d, st, spawned);
  agent::applyDeviceElement("{\"type\":\"tts\",\"text\":\"again\"}", false, "web", d, nullptr);
  TEST_ASSERT_EQUAL(2, (int)r.spokenChats.size());
  TEST_ASSERT_EQUAL_STRING("1001", r.spokenChats[0].c_str());
  TEST_ASSERT_EQUAL_STRING("web", r.spokenChats[1].c_str());
}

// A routine that speaks at volume 0 was silent before and stays silent: the text of an
// unattended turn is not pushed to Telegram in place of the speech (the head still hears of it).
static void test_a_scheduled_tts_that_was_not_spoken_stays_quiet() {
  Rec r;
  r.volume = 0;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r, /*scheduled=*/true);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}"), "1001", d, st,
                   spawned);
  TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
  TEST_ASSERT_TRUE(r.pendingMem.find("[DEVICE] tts was not spoken") != std::string::npos);
}

// A turn whose only output was a tts that was not spoken would end in silence: the text
// is delivered with the reason. With a reply of its own, the reply stands (and gets the
// claim line only when it claims).
static void test_tts_only_turn_that_was_not_spoken_delivers_the_text() {
  Rec r;
  r.volume = 0;
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  d.principalFor = [](const std::string& chat) {   // the owner's chat
    return nimbus::orch::principalForRole(chat, nimbus::orch::Role::Admin);
  };
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}"), "1001", d, st,
                   spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_TRUE(r.delivered[0].second.find("The kettle is ready.") != std::string::npos);
  TEST_ASSERT_TRUE(r.delivered[0].second.find("could not be spoken aloud (the speaker volume is 0") !=
                   std::string::npos);
  // History holds what the owner got in its place (the next turn can answer "what did you say?").
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());
  TEST_ASSERT_EQUAL_STRING(r.delivered[0].second.c_str(), r.captured[0].c_str());
  TEST_ASSERT_TRUE(r.delivered[0].second.rfind("The kettle is ready.", 0) == 0);   // no stray leading newline
  // Anyone else's chat never reaches the speaker (the device.tts rule), but a tts-only turn still
  // answers: the text, the rule's own line, and none of the device's reasons.
  for (const char* chat : {"2002", "3003", "7788"}) {
    Rec guest;
    guest.volume = 0;
    ApplyDeps dGuest = makeDeps(guest, /*tts=*/true);
    ApplyState stGuest = makeState(guest);
    agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}"), chat, dGuest,
                     stGuest, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)guest.spokenChats.size(), chat);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)guest.delivered.size(), chat);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("The kettle is ready.\nOnly the device's owner can speak aloud on the device.",
                                     guest.delivered[0].second.c_str(), chat);
    TEST_ASSERT_TRUE_MESSAGE(guest.delivered[0].second.find("volume") == std::string::npos, chat);
    // A routine's refusal still tells nobody the text, and a reply is not doubled.
    Rec busy;
    ApplyDeps dBusy = makeDeps(busy, /*tts=*/true);
    ApplyState stBusy = makeState(busy);
    Turn withReply = turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}");
    withReply.reply = "It is ready.";
    agent::applyTurn(withReply, chat, dBusy, stBusy, spawned);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("It is ready.\nOnly the device's owner can speak aloud on the device.",
                                     busy.delivered[0].second.c_str(), chat);
  }
  // Voice replies switched off keep the owner's ruling: a silent no-op, no text injected -
  // and an owner chat that got nothing still hears the empty-answer line, not silence
  // (lane MG: an empty answer is honest on every channel).
  Rec off;
  ApplyDeps dOff = makeDeps(off, /*tts=*/false);
  ApplyState stOff = makeState(off);
  agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}"), "1001", dOff,
                   stOff, spawned);
  TEST_ASSERT_EQUAL(1, (int)off.delivered.size());
  TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, off.delivered[0].second.c_str());
}

// Independent review: the text of a failed tts-only turn goes out as the turn's message, with
// the device's note (or the caller rule's line) and nothing made from its words (RB-Q1b).
static void test_the_text_of_a_failed_tts_only_turn_gets_the_claim_check() {
  const std::string note = "\n\nNote: that could not be spoken aloud (the speaker volume is 0, so speech would play as silence).";
  const std::string rule = "\nOnly the device's owner can speak aloud on the device.";
  struct Row { const char* chat; const char* text; std::string want; };
  const Row rows[] = {
      {"1001", "Done, I saved that to your memory.", "Done, I saved that to your memory." + note},
      {"2002", "Done, I saved that to your memory.", "Done, I saved that to your memory." + rule},
      {"1001", "The kettle is ready.", "The kettle is ready." + note},
      {"1001", "I read it aloud for you.", "I read it aloud for you." + note},
  };
  for (const Row& row : rows) {
    Rec r;
    r.volume = 0;
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    const std::string json = std::string("{\"type\":\"tts\",\"text\":\"") + row.text + "\"}";
    Ledger cc;
    cc.beginTurn();
    ApplyState st = makeState(r);
    st.effects = &cc.effects();
    bool spawned = false;
    agent::applyTurn(turnWithDevice(json.c_str()), row.chat, d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.delivered.size(), row.text);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(row.want.c_str(), r.delivered[0].second.c_str(), row.text);
    // History holds what arrived, the riders of the turn's message included.
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.captured.size(), row.text);
    TEST_ASSERT_TRUE_MESSAGE(r.captured[0].find(row.text) == 0, row.text);
    TEST_ASSERT_TRUE_MESSAGE(r.captured[0].find("(Correction") == std::string::npos, row.text);
  }
}

// Merge review: a failed tts beside a reply reaches the owner in the same turn whatever the reply
// says or which language it is in. The note is plain; the reason is for the owner's chats.
static void test_a_failed_tts_beside_any_reply_tells_the_owner() {
  const char* replies[] = {
      "Playing it now.",                            // no cue at all
      "Sure, here you go.",
      "Je l'ai lu \xC3\xA0 voix haute pour toi.",      // not English
      "\xE5\xB7\xB2\xE7\xBB\x8F\xE8\xAF\xBB\xE7\xBB\x99\xE4\xBD\xA0\xE5\x90\xAC\xE4\xBA\x86\xE3\x80\x82",   // Chinese
      "The kettle is ready.",                       // claims nothing
  };
  for (const char* reply : replies) {
    Rec r;
    r.volume = 0;
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}");
    t.reply = reply;
    Ledger cc;
    cc.beginTurn();
    const std::string out = applyChecked(r, d, t, cc);
    const std::string want = std::string(reply) + "\n\nNote: that could not be spoken aloud (the speaker "
                                                  "volume is 0, so speech would play as silence).";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), out.c_str(), reply);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(out.c_str(), r.captured[0].c_str(), reply);   // history = what was delivered
  }
  // A reply that claims it was spoken gets the same note, and no claim line (RB-Q1b).
  for (const char* claim : {"I read it aloud for you.", "Done, I said it out loud for you.",
                            "I played it on the speaker."}) {
    Rec r;
    r.volume = 0;
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    Turn t = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
    t.reply = claim;
    Ledger cc;
    cc.beginTurn();
    TEST_ASSERT_EQUAL_STRING_MESSAGE((std::string(claim) + kUnspokenLead +
                                      "the speaker volume is 0, so speech would play as silence).").c_str(),
                                     applyChecked(r, d, t, cc).c_str(), claim);
  }
  // A question alone carries it too; a routine says nothing (it was silent before).
  Rec ask;
  ask.volume = 0;
  ApplyDeps dAsk = makeDeps(ask, /*tts=*/true);
  Turn tAsk = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  tAsk.ask = "Shall I read it again?";
  ApplyState stAsk = makeState(ask);
  bool spawned = false;
  agent::applyTurn(tAsk, "1001", dAsk, stAsk, spawned);
  TEST_ASSERT_EQUAL_STRING("Shall I read it again?\n\nNote: that could not be spoken aloud (the speaker volume is 0, so speech would play as silence).",
                           ask.delivered[0].second.c_str());
  Rec sched;
  sched.volume = 0;
  ApplyDeps dSched = makeDeps(sched, /*tts=*/true);
  Turn tSched = turnWithDevice("{\"type\":\"tts\",\"text\":\"hello\"}");
  tSched.reply = "Good morning.";
  ApplyState stSched = makeState(sched, /*scheduled=*/true);
  agent::applyTurn(tSched, "1001", dSched, stSched, spawned);
  TEST_ASSERT_EQUAL_STRING("Good morning.", sched.delivered[0].second.c_str());
}

// What was said alone (a routine, a turn with nothing else) is never sent as a note of its own:
// the shortened note rides a reply or ask and nothing else.
static void test_the_shortened_note_never_goes_out_alone() {
  const std::string longText(900, 'x');
  const std::string json = "{\"tts\":\"" + longText + "\"}";
  for (int scheduled = 0; scheduled < 2; scheduled++) {
    Rec r;
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    ApplyState st = makeState(r, scheduled != 0);
    Ledger cc;   // the landed speak is recorded in the effects, so the turn counts as acted
    st.effects = &cc.effects();
    bool spawned = false;
    agent::applyTurn(turnWithDevice(json.c_str()), "1001", d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.spoken.size(), scheduled ? "scheduled" : "reply-less");
    if (scheduled) {
      // A routine tells nobody: the completion signal only.
      TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
      TEST_ASSERT_EQUAL(1, (int)r.turnCompletes.size());
    } else {
      // A reply-less turn that acted (it spoke) says so on the owner's channel - the
      // shortened note rides no message of its own.
      TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
      TEST_ASSERT_EQUAL_STRING(agent::kNoMessageAfterAction, r.delivered[0].second.c_str());
      TEST_ASSERT_EQUAL(0, (int)r.turnCompletes.size());
    }
  }
  Rec r;   // a routine's reply carries it: the reply goes out anyway
  ApplyDeps d = makeDeps(r, /*tts=*/true);
  ApplyState st = makeState(r, /*scheduled=*/true);
  Turn t = turnWithDevice(json.c_str());
  t.reply = "Briefing.";
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL_STRING("Briefing.\n\nNote: the spoken version was shortened to the first 400 of its 900 "
                           "characters.",
                           r.delivered[0].second.c_str());
}

// A failed tts never sends text the turn already sent with reply.telegram; a different text is not
// taken for a duplicate (nothing is dropped). The head's next-turn line says what the owner got.
static void test_a_failed_tts_does_not_resend_what_reply_telegram_sent() {
  for (int same = 0; same < 2; same++) {
    Rec r;
    r.volume = 0;
    ApplyDeps d = makeDeps(r, /*tts=*/true);
    ApplyState st = makeState(r);
    st.toolRepliedThisTurn = true;
    st.toolReplyTexts.emplace_back(same ? "  The kettle\nis ready.  " : "Something else entirely.");
    bool spawned = false;
    agent::applyTurn(turnWithDevice("{\"type\":\"tts\",\"text\":\"The kettle is ready.\"}"), "1001", d, st,
                     spawned);
    if (same) {
      TEST_ASSERT_EQUAL(0, (int)r.delivered.size());
      TEST_ASSERT_TRUE(r.pendingMem.find("the sender already has that text") != std::string::npos);
    } else {
      TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
      TEST_ASSERT_TRUE(r.delivered[0].second.rfind("The kettle is ready.", 0) == 0);
      TEST_ASSERT_TRUE(r.pendingMem.find("its text was sent to the sender in writing") != std::string::npos);
    }
  }
}

// A turn whose only output was a spawn that did not start is never silent on an async
// channel: since RB-Q1b it has no spawn line, so the owner hears the empty-answer line
// once, and the head hears why next turn.
static void test_a_reply_less_turn_whose_spawn_did_not_start_is_not_silent() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  Turn t;
  nimbus::orch::SessionOp op;
  op.op = "spawn";
  op.name = "x";   // no task: it cannot start
  t.session_ops.push_back(op);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_FALSE(spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.turnCompletes.size());
}

// The ask rides the same message, and like the reply it goes out as written (RB-Q1b).
static void test_claims_ask_is_checked_with_the_reply() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  Turn t;
  t.ask = "Logged. Want the weekly total too?";
  Ledger cc;
  cc.beginTurn();
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_EQUAL_STRING("Logged. Want the weekly total too?", out.c_str());
  TEST_ASSERT_EQUAL_STRING(out.c_str(), r.captured[0].c_str());
}

static void test_claims_no_check_attached_is_byte_identical() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(replyTurn("Logged."), "1001", d, st, spawned);
  TEST_ASSERT_EQUAL_STRING("Logged.", r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL_STRING("Logged.", r.captured[0].c_str());
}

// Lane P: every mem_write[] outcome is reported (13-14 Oct: 8 facts lost while the
// turn said ok). Walks every outcome code the memory tools emit, plus an unknown
// one: queued and refused (and unknown) add a MEMORY RESULTS line, memsaved fires
// only for stored, the counters are exact, and a persist runs only when the store
// changed.
static void test_every_mem_write_outcome_is_reported() {
  struct Row {
    const char* code; bool success;
    bool reported; bool memsaved; bool persists; int stored, queued, refused;
    const char* words;
  };
  const Row rows[] = {
      {nimbus::orch::kMemOutcomeStored, true, false, true, true, 1, 0, 0, ""},
      {nimbus::orch::kMemOutcomeDuplicate, true, false, false, true, 0, 0, 0, ""},
      {nimbus::orch::kMemOutcomeQueued, true, true, false, false, 0, 1, 0, "-> ok-output"},
      {nimbus::orch::kMemOutcomeRefused, false, true, false, false, 0, 0, 1, "-> NOT stored: err-output"},
      // A dispatcher with no codes: success is a store, a failure is reported.
      {"", true, false, true, true, 1, 0, 0, ""},
      {"", false, true, false, false, 0, 0, 1, "-> NOT stored: err-output"},
      // A code this build does not know is never counted as saved.
      {"brand_new_code", true, true, false, false, 0, 0, 1, "-> NOT stored: ok-output"},
  };
  for (const Row& row : rows) {
    Rec r;
    r.memCode = row.code;
    r.memSuccess = row.success;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    Turn t;
    nimbus::orch::MemWrite w;
    w.content = "my pool locker code is 4417";
    t.mem_write.push_back(w);
    t.reply = "I'll remember that";
    agent::applyTurn(t, "1001", d, st, spawned);
    const bool reported = r.pendingMem.find("[MEMORY] mem_write \"my pool locker code is 4417\"") !=
                          std::string::npos;
    TEST_ASSERT_EQUAL_MESSAGE(row.reported, reported, row.code);
    if (row.reported) TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find(row.words) != std::string::npos, row.code);
    const bool saved = std::find(r.cues.begin(), r.cues.end(), "memsaved") != r.cues.end();
    TEST_ASSERT_EQUAL_MESSAGE(row.memsaved, saved, row.code);
    TEST_ASSERT_EQUAL_MESSAGE(row.persists ? 1 : 0, r.persists, row.code);
    TEST_ASSERT_EQUAL_MESSAGE(row.stored, st.memStored, row.code);
    TEST_ASSERT_EQUAL_MESSAGE(row.queued, st.memQueued, row.code);
    TEST_ASSERT_EQUAL_MESSAGE(row.refused, st.memRefused, row.code);
  }
  // A host with no memory store reports every write as not stored (never a
  // silent drop: the hosted daemon shipped without the dispatcher bound).
  {
    Rec r0;
    ApplyDeps d0 = makeDeps(r0);
    d0.memDispatch = nullptr;
    ApplyState st0 = makeState(r0);
    bool sp0 = false;
    Turn t0;
    nimbus::orch::MemWrite w0;
    w0.content = "my pool locker code is 4417";
    t0.mem_write.push_back(w0);
    t0.reply = "I'll remember that";
    agent::applyTurn(t0, "1001", d0, st0, sp0);
    TEST_ASSERT_TRUE(r0.pendingMem.find("-> NOT stored: this host has no long-term memory store") !=
                     std::string::npos);
    TEST_ASSERT_EQUAL(1, st0.memRefused);
    TEST_ASSERT_EQUAL(0, r0.persists);
  }
  // The excerpt is bounded and never splits a UTF-8 character.
  Rec r;
  r.memCode = nimbus::orch::kMemOutcomeQueued;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  nimbus::orch::MemWrite w;
  w.content = std::string(79, 'a') + "\xC3\xA9" + std::string(50, 'b');
  t.mem_write.push_back(w);
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_TRUE(r.pendingMem.find(std::string(79, 'a') + "...") != std::string::npos);
  TEST_ASSERT_TRUE(r.pendingMem.find(std::string(50, 'b')) == std::string::npos);
}


// ---- ASK-DUPLICATE (Lumi 22 Oct, m0000127a) -----------------------------------

static std::pair<Rec, ApplyState> applyReplyAsk(const std::string& reply, const std::string& ask) {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t;
  t.reply = reply;
  t.ask = ask;
  agent::applyTurn(t, "1001", d, st, spawned);
  return {r, st};
}

// The 22 Oct incident pair (wording scrubbed): the head ended its reply with a
// question about the calendar check and wrote the same question, reworded, into ask,
// so the owner got it twice. Now one message, the needs-you state still fires, and
// the history keeps only what was sent.
static void test_ask_duplicate_the_incident_pair_is_dropped() {
  const std::string reply =
      "Your commute looks clear and the bus runs on time. Should I check your calendar for "
      "anything that clashes with the 8:15 bus?\n";
  const std::string ask = "Do you want me to check the calendar for clashes with tomorrow's 8:15 bus?";
  auto out = applyReplyAsk(reply, ask);
  Rec& r = out.first;
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING(reply.c_str(), r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(1, r.emitAsks);                       // needs-you still fires
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());           // only what was sent
  TEST_ASSERT_EQUAL_STRING(reply.c_str(), r.captured[0].c_str());
}

// Orchestrator ruling: a reply ending with a rhetorical question plus a different,
// real question keeps the question - it is appended after a blank line and rides the
// reply's history row.
static void test_ask_duplicate_a_different_question_after_a_rhetorical_one_is_kept() {
  const std::string reply = "Lunch is logged at 640 kcal. Not bad for a Monday, right?";
  const std::string ask = "Should I book the dentist appointment for Thursday afternoon?";
  auto out = applyReplyAsk(reply, ask);
  Rec& r = out.first;
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING((reply + "\n\n" + ask).c_str(), r.delivered[0].second.c_str());
  TEST_ASSERT_EQUAL(1, r.emitAsks);
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());           // one row, as one message
  TEST_ASSERT_EQUAL_STRING((reply + "\n\n" + ask).c_str(), r.captured[0].c_str());
}

// Lane FSN's finding (storm leg g): the owner got one message but the history got two
// rows (reply, then ask), so a reload of the web chat and the storm leg saw two
// messages for one turn. Now one row per message the owner received. The row is the
// delivered text minus the risk note (the note is a device warning, not something the
// head said); the corrections still ride it.
static void test_fsn_reply_plus_different_question_is_one_row() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t = turnWithDevice("{\"config\":{\"brightOvr\":true}}");
  t.reply = "LED cap lifted for the photo shoot. Bright enough now?";
  t.ask = "Should I put the cap back at 22:00 tonight?";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  const std::string& sent = r.delivered[0].second;
  const std::string note = "\n\u26a0 LED cap OVERRIDDEN to 100% - sustained heat risk to the panel "
                           "(resets at reboot)";
  TEST_ASSERT_TRUE(sent.find(note) != std::string::npos);     // the note was sent
  TEST_ASSERT_EQUAL(1, r.emitAsks);
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());               // one row, not two
  std::string minusNote = sent;
  minusNote.erase(minusNote.find(note), note.size());
  TEST_ASSERT_EQUAL_STRING(minusNote.c_str(), r.captured[0].c_str());
  TEST_ASSERT_EQUAL_STRING((t.reply + "\n\n" + t.ask).c_str(), r.captured[0].c_str());
}

// Counter-case: the reply already asks the same thing, so the ask was never sent and
// the one row is the reply only (no copy of the ask, no risk note).
static void test_fsn_dropped_duplicate_is_one_row_with_the_reply_only() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  ApplyState st = makeState(r);
  bool spawned = false;
  Turn t = turnWithDevice("{\"config\":{\"brightOvr\":true}}");
  t.reply = "LED cap lifted. Should I put the cap back at 22:00 tonight?";
  t.ask = "Do you want the cap put back at 22:00?";
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_TRUE(r.delivered[0].second.find("Do you want") == std::string::npos);
  TEST_ASSERT_EQUAL(1, r.emitAsks);
  TEST_ASSERT_EQUAL(1, (int)r.captured.size());
  TEST_ASSERT_EQUAL_STRING(t.reply.c_str(), r.captured[0].c_str());
}

// The class: the same question reworded (half its topic words, or all its key nouns,
// in the reply's final sentence) is dropped; a different question, a question earlier
// in the reply, or a reply that does not end with '?' keeps the ask.
static void test_ask_duplicate_same_question_dropped_different_kept() {
  struct Case { const char* reply; const char* ask; bool dropped; };
  const Case cases[] = {
      // reworded copies
      {"Lunch is logged at 640 kcal. Want me to add the walk too?\n", "Should I log the walk as well?", true},
      {"Here's the status. Want details?", "Want details?", true},                    // verbatim
      {"Here's the status. Want the details? ", "Would you like the details?", true},
      {"Done. Should I set a reminder for the dentist?", "Shall I?", true},          // no topic of its own
      {"The report is saved. Do you want the PDF sent to Telegram?",
       "Should I send the PDF to Telegram now?", true},
      {"Ready. Want the weekly totals for protein and calories?",
       "Do you want weekly calorie and protein totals?", true},
      // different questions
      {"Lunch is logged. Not bad for a Monday, right?", "Should I book the dentist for Thursday?", false},
      {"The bus is late again, can you believe it?", "Do you want the weekly spend report?", false},
      {"Want details? Here's the status.", "Want details?", false},                  // question earlier
      {"Here's the status.", "Want details?", false},                                 // no question
      {"Saved the recipe. Anything else for dinner?", "Should I order the groceries for Saturday?", false},
  };
  for (const Case& c : cases) {
    TEST_ASSERT_EQUAL_MESSAGE(c.dropped, agent::replyAlreadyAsks(c.reply, c.ask), c.reply);
    auto out = applyReplyAsk(c.reply, c.ask);
    Rec& r = out.first;
    const std::string want = c.dropped ? std::string(c.reply) : std::string(c.reply) + "\n\n" + c.ask;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), r.delivered[0].second.c_str(), c.reply);
    TEST_ASSERT_EQUAL_MESSAGE(1, r.emitAsks, c.reply);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.captured.size(), c.reply);    // one row per message
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want.c_str(), r.captured[0].c_str(), c.reply);
  }
  // Either field empty: nothing is "already asked".
  TEST_ASSERT_FALSE(agent::replyAlreadyAsks("", "Want details?"));
  TEST_ASSERT_FALSE(agent::replyAlreadyAsks("Ok?", ""));
}

// ---- orch_model: the provider enum, the miss answer, router ids (R5, L19-39) ----

// Every registry slot is a provider orch_model can switch to (the schema enum
// gained cumulo and zai); anything else is refused before the list is read.
static void test_orch_model_every_provider_slot_applies_and_nothing_else() {
  for (const nimbus::orch::ProviderSlot& slot : nimbus::orch::kProviderSlots) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    const std::string json = std::string("{\"type\":\"orch_model\",\"provider\":\"") + slot.slug +
                             "\",\"model\":\"good-x\"}";
    agent::applyTurn(turnWithDevice(json.c_str()), "1001", d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.hostModelSet.size(), slot.slug);
    TEST_ASSERT_EQUAL_STRING(slot.slug, r.hostModelSet[0].first.c_str());
  }
  for (const char* p : {"custom", "google", "", "OPENAI"}) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    const std::string json =
        std::string("{\"type\":\"orch_model\",\"provider\":\"") + p + "\",\"model\":\"good-x\"}";
    const std::string sum = agent::applyDeviceElement(json, false, "1001", d, nullptr);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.hostModelSet.size(), p);
    if (*p) TEST_ASSERT_TRUE_MESSAGE(sum.find("is not a provider") != std::string::npos, sum.c_str());
  }
}

// The miss answer rides the mid-turn device.control result and the next turn's
// [MEMORY RESULTS]; N misses within an hour queue exactly one refresh per provider.
static void test_orch_model_misses_answer_and_queue_one_refresh_per_provider_an_hour() {
  nimbus::orch::ModelRefreshQueue q;
  uint32_t now = 1000;
  const uint32_t fetched = 1792454400;   // 2026-10-20
  Rec r;
  ApplyDeps d = makeDeps(r);
  std::map<std::string, int> queued;      // provider -> requests that queued a refresh
  int asks = 0;
  d.modelMiss = [&](const std::string& p, const std::string&) {
    asks++;
    const nimbus::orch::RefreshAsk a = q.request(p.c_str(), true, now);
    if (a == nimbus::orch::RefreshAsk::Queued) queued[p]++;
    return nimbus::orch::modelMissText(p, fetched, a);
  };
  const char* provs[] = {"anthropic", "openai"};
  int starts = 0;
  for (int i = 0; i < 6; ++i) {
    for (const char* p : provs) {
      now += 60000;   // a minute apart: all inside the hour
      const std::string json = std::string("{\"type\":\"orch_model\",\"provider\":\"") + p +
                               "\",\"model\":\"claude-sonnet-5.5\"}";
      const std::string sum = agent::applyDeviceElement(json, false, "1001", d, nullptr);
      TEST_ASSERT_TRUE_MESSAGE(sum.rfind("orch_model(invalid) ", 0) == 0, sum.c_str());
      const std::string want = std::string("not in ") + p + " list cached 2026-10-20; ";
      TEST_ASSERT_TRUE_MESSAGE(sum.find(want) != std::string::npos, sum.c_str());
      TEST_ASSERT_TRUE_MESSAGE(sum.find(i < 3 ? "refresh queued" : "refreshed within the hour") !=
                                   std::string::npos,
                               sum.c_str());
    }
    if (i == 2) {   // the main loop starts the queued refreshes between turns, one at a time
      while (const char* due = q.due(false, true, false, true, now)) {
        q.started(due, now);
        starts++;
      }
    }
  }
  TEST_ASSERT_EQUAL(12, asks);
  TEST_ASSERT_EQUAL(2, starts);                 // one refresh per provider in the hour
  TEST_ASSERT_EQUAL(1, queued["anthropic"]);
  TEST_ASSERT_EQUAL(1, queued["openai"]);
  TEST_ASSERT_TRUE(q.due(false, true, false, true, now) == nullptr);
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  // The end-of-turn device[] path tells the head next turn.
  ApplyState st = makeState(r);
  bool spawned = false;
  agent::applyTurn(turnWithDevice("{\"type\":\"orch_model\",\"provider\":\"anthropic\","
                                  "\"model\":\"claude-sonnet-5.5\"}"),
                   "1001", d, st, spawned);
  TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find("[DEVICE] orch_model not applied: claude-sonnet-5.5 on anthropic: "
                                             "not in anthropic list cached 2026-10-20") != std::string::npos,
                           r.pendingMem.c_str());
  TEST_ASSERT_TRUE(r.pendingMem.find("models.list") != std::string::npos);
}

// L19-39: a router id named on a direct provider is refused as such (no refresh
// can fix it), naming the bare id when that provider lists it. On cumulo the same
// id applies.
static void test_l19_39_orch_model_router_id_on_a_direct_provider_is_refused() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  int misses = 0;
  d.modelMiss = [&misses](const std::string& p, const std::string&) {
    misses++;
    return "not in " + p + " list";
  };
  d.modelIsValid = [](const std::string& p, const std::string& m) {
    if (p == "cumulo") return m == "openai/gpt-5.6-sol";
    return m == "gpt-5.6-sol";
  };
  std::string sum = agent::applyDeviceElement(
      "{\"type\":\"orch_model\",\"provider\":\"openai\",\"model\":\"openai/gpt-5.6-sol\"}", false, "1001",
      d, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(sum.find("not in openai list: use gpt-5.6-sol (openai/gpt-5.6-sol is a cumulo "
                                    "router id)") != std::string::npos,
                           sum.c_str());
  sum = agent::applyDeviceElement(
      "{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"anthropic/claude-opus-5-5\"}",
      false, "1001", d, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(sum.find("not in anthropic list: anthropic/claude-opus-5-5 is a cumulo router id; "
                                    "pick one of anthropic's ids from models.list") != std::string::npos,
                           sum.c_str());
  TEST_ASSERT_EQUAL(0, misses);   // no refresh asked for a category error
  TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
  // Counter-test: the router takes its own ids.
  sum = agent::applyDeviceElement(
      "{\"type\":\"orch_model\",\"provider\":\"cumulo\",\"model\":\"openai/gpt-5.6-sol\"}", false, "1001",
      d, nullptr);
  TEST_ASSERT_EQUAL_STRING("orch_model(cumulo/openai/gpt-5.6-sol) ", sum.c_str());
  TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
}

// L19-11 (CUM-664) refused a mem_write whose content stated a cause this turn's records did
// not show; that word scan went with the claim check (lane RB-Q1b, v5.2.0). The write is
// stored like any other, and the ledger records it.
static void test_mem_write_of_a_cause_is_stored_like_any_write() {
  Rec r;
  ApplyDeps d = makeDeps(r);
  Ledger cc;
  cc.beginTurn();
  ApplyState st = makeState(r);
  st.effects = &cc.effects();
  bool spawned = false;
  Turn t;
  nimbus::orch::MemWrite w;
  w.content = "Roy's Telegram client had a stuck outbox, so the photos arrived corrupt";
  t.mem_write.push_back(w);
  t.reply = "Noted.";
  agent::applyTurn(t, "web", d, st, spawned);
  TEST_ASSERT_EQUAL(1, (int)r.memCalls.size());
  TEST_ASSERT_TRUE(r.memCalls[0].find("memory.write:") == 0);
  TEST_ASSERT_EQUAL(1, r.persists);
  TEST_ASSERT_TRUE(r.pendingMem.find("NOT stored") == std::string::npos);
  TEST_ASSERT_FALSE(LogCapture::contains("unbacked cause"));
  TEST_ASSERT_TRUE(cc.effects().anyOk(nimbus::orch::FxKind::MemWrite));
  TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
  TEST_ASSERT_EQUAL_STRING("Noted.", r.delivered[0].second.c_str());
}

// 23 Oct (lane H follow-up 02, CUM-652): a config action that changed nothing is
// never "done". The summary reports "cfg(no change)", the ledger records a
// failed config effect, and a "switched" reply gets the correction line (the
// live shape: an invented config field, nothing switched, the reply said it
// had). Counter-test: a real change backs the same reply.
static void test_a_no_change_config_action_backs_no_switched_reply() {
  Rec r;
  r.configChanges = false;
  ApplyDeps d = makeDeps(r);
  Ledger cc;
  cc.beginTurn();
  Turn t = turnWithDevice("{\"config\":{\"ledBrightness\":40}}");
  t.reply = "I've switched the brightness to 40 for you.";
  const std::string out = applyChecked(r, d, t, cc);
  TEST_ASSERT_TRUE(LogCapture::contains("cfg(no change)"));
  TEST_ASSERT_EQUAL_STRING("I've switched the brightness to 40 for you.", out.c_str());   // nothing appended
  TEST_ASSERT_FALSE(cc.effects().anyOk(nimbus::orch::FxKind::Config));   // the ledger records the no-op
  // A stored value that really changed backs the same reply.
  Rec r2;
  ApplyDeps d2 = makeDeps(r2);
  Ledger cc2;
  cc2.beginTurn();
  const std::string out2 = applyChecked(r2, d2, t, cc2);
  TEST_ASSERT_EQUAL(0, (int)out2.find("I've switched the brightness to 40 for you."));
}

// ---- CUM-813: every device action is checked against who asked ------------------
// The caller classes of the rule table (nimbus/orch/action_rules.h), as the device
// builds them: the turn's chat principal, the turn's unattended flag, and the LAN
// endpoint's own principal. Each device action and each config knob is applied once
// per class through the real envelope (applyDeviceAction); what reached execution is
// compared with the class table's row. 'A' = it ran.
namespace rbac {

enum Cls { OwnerTurn = 0, Member, Guest, Routine, Synthesis, SystemTurn, McpUser, Serial, kClasses };
const char* const kNames[kClasses] = {"owner turn", "member", "guest", "routine",
                                      "synthesis", "system turn", "/mcp User", "serial"};

struct Caller {
  nimbus::orch::Principal who;
  bool unattended;
  const char* chat;
};

Caller caller(int c) {
  using nimbus::orch::Role;
  switch (c) {
    case OwnerTurn:  return {testPrincipal("1001"), false, "1001"};
    case Member:     return {testPrincipal("2002"), false, "2002"};
    case Guest:      return {testPrincipal("3003"), false, "3003"};
    case Routine:
    case Synthesis:
    case SystemTurn: return {testPrincipal("1001"), true, "1001"};
    case McpUser: {
      nimbus::orch::Principal p = nimbus::orch::principalForRole(nimbus::orch::kMcpNs, Role::User);
      p.ns = nimbus::orch::kMcpNs;
      return {p, false, ""};
    }
    default:         return {testPrincipal("serial"), false, "serial"};
  }
}

const char kOwner[] = "A--AAA-A";      // the owner's principal, attended or not
const char kOwnerNow[] = "A------A";   // the owner writing now

struct DevCase {
  const char* json;
  const char* cells;
};

// What ran: anything that reached the sink, the speaker, the model switch or the
// config writer.
bool ran(const Rec& r) {
  return !r.staged.empty() || !r.spoken.empty() || !r.hostModelSet.empty() || !r.execed.empty();
}

}  // namespace rbac

static void test_rbac_every_device_action_by_caller_class() {
  using namespace rbac;
  const DevCase cases[] = {
      {"{\"type\":\"led\",\"mode\":\"pulse\",\"r\":1,\"g\":2,\"b\":3,\"brightness\":null}", kOwner},
      {"{\"type\":\"lights\",\"value\":\"off\"}", kOwner},
      {"{\"type\":\"tts\",\"text\":\"hello\"}", kOwner},
      {"{\"type\":\"reboot\"}", kOwnerNow},
      {"{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"good-latest\"}", kOwnerNow},
      {"{\"orch_model\":{\"provider\":\"mistral\",\"model\":\"good-latest\"}}", kOwnerNow},   // keyed shape
      {"{\"reboot\":true}", kOwnerNow},
  };
  int cells = 0;
  for (const DevCase& k : cases)
    for (int c = 0; c < kClasses; c++) {
      Rec r;
      ApplyDeps d = makeDeps(r, /*tts=*/true);
      const Caller cl = caller(c);
      std::string risk;
      const agent::DeviceOutcome out = agent::applyDeviceAction(k.json, cl.who, cl.unattended, cl.chat, d, &risk);
      const bool want = k.cells[c] == 'A';
      const std::string msg = std::string(k.json) + " for " + kNames[c] + ": " + out.summary;
      TEST_ASSERT_EQUAL_MESSAGE(want, ran(r), msg.c_str());
      // A refusal is never silent: the whole element is marked refused and says why.
      TEST_ASSERT_EQUAL_MESSAGE(!want, out.refusedWhole, msg.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!want, !out.refusals.empty(), msg.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!want, out.summary.find("refused") != std::string::npos, msg.c_str());
      cells++;
    }
  TEST_MESSAGE(("property: " + std::to_string(cells) + " device action x caller class cells").c_str());
}

// Every config knob, one at a time, per class: a member, a guest and the LAN are
// refused the element as a unit; an unattended turn of the owner keeps the ambient
// knobs and loses the owner-attended ones; the owner writing (or the serial console)
// sets all of them.
static void test_rbac_every_config_knob_by_caller_class() {
  using namespace rbac;
  const std::map<std::string, std::pair<std::string, const char*>> knobs = {
      {"ledBrightness", {"10", kOwner}},      {"priority", {"\"openai\"", kOwnerNow}},
      {"posture", {"\"dark\"", kOwner}},       {"profile", {"\"balanced\"", kOwner}},
      {"theme", {"\"teal\"", kOwner}},         {"attnHoldMs", {"60000", kOwner}},
      {"ttsVoice", {"\"x\"", kOwnerNow}},      {"ttsProv", {"\"openai\"", kOwnerNow}},
      {"ttsOn", {"true", kOwnerNow}},          {"sttProv", {"\"openai\"", kOwnerNow}},
      {"sfxLvlN", {"1", kOwner}},              {"sfxLvlO", {"1", kOwner}},
      {"sfxVol", {"10", kOwner}},              {"sfxTheme", {"\"pulse\"", kOwner}},
      {"sleepOvr", {"true", kOwnerNow}},       {"brightOvr", {"true", kOwnerNow}},
      {"devName", {"\"desk\"", kOwnerNow}},   {"cacheMin", {"60", kOwnerNow}},
      {"photosInView", {"4", kOwnerNow}},   // E2-PHO1
      {"suggest", {"false", kOwnerNow}}};   // E2-DRM1
  size_t n = 0;
  const nimbus::orch::ConfigKnob* table = nimbus::orch::configKnobTable(n);
  TEST_ASSERT_EQUAL((int)knobs.size(), (int)n);   // every knob of the table is exercised here
  for (size_t i = 0; i < n; i++) {
    const auto it = knobs.find(table[i].knob);
    TEST_ASSERT_TRUE_MESSAGE(it != knobs.end(), table[i].knob);
    const std::string json = std::string("{\"type\":\"config\",\"") + table[i].knob + "\":" + it->second.first + "}";
    for (int c = 0; c < kClasses; c++) {
      Rec r;
      ApplyDeps d = makeDeps(r);
      const Caller cl = caller(c);
      const agent::DeviceOutcome out = agent::applyDeviceAction(json, cl.who, cl.unattended, cl.chat, d, nullptr);
      const bool want = it->second.second[c] == 'A';
      const bool set = !r.execed.empty() && r.execed.back().*(table[i].has);
      const std::string msg = json + " for " + kNames[c] + ": " + out.summary;
      TEST_ASSERT_EQUAL_MESSAGE(want, set, msg.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!want, !out.refusals.empty(), msg.c_str());
      // Staged knobs follow the stripped copy too (the main loop applies what it gets).
      for (const auto& st : r.staged) TEST_ASSERT_EQUAL_MESSAGE(want, st.*(table[i].has), msg.c_str());
    }
  }
}

// The finding itself: a member, a guest, a routine, a results synthesis and the LAN
// endpoint cannot move the owner's main model; the refusal reaches the head (the next
// turn's [DEVICE] line) and the person (one plain line on the reply), and no claim of
// a switch is backed. The owner still can.
static void test_rbac_orch_model_only_the_owner_writing_now() {
  using namespace rbac;
  const char* sw = "{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"good-latest\"}";
  for (const char* chat : {"2002", "3003"}) {   // member, guest: through the real turn path
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    Turn t = turnWithDevice(sw);
    t.reply = "Done, I switched to Claude.";
    Ledger cc;
    cc.beginTurn();
    st.effects = &cc.effects();
    bool spawned = false;
    agent::applyTurn(t, chat, d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.hostModelSet.size(), chat);
    TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find("[DEVICE] not applied: only the device's owner can change the main "
                                               "model") != std::string::npos,
                             r.pendingMem.c_str());
    TEST_ASSERT_FALSE(r.delivered.empty());
    TEST_ASSERT_TRUE_MESSAGE(r.delivered.back().second.find("Only the device's owner can change the main model.") !=
                                 std::string::npos,
                             r.delivered.back().second.c_str());
  }
  {   // a routine on the owner's chat
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r, /*scheduled=*/true);
    bool spawned = false;
    agent::applyTurn(turnWithDevice(sw), "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(0, (int)r.hostModelSet.size());
    TEST_ASSERT_TRUE_MESSAGE(r.pendingMem.find("in a message they write") != std::string::npos, r.pendingMem.c_str());
    TEST_ASSERT_FALSE(r.delivered.empty());
    TEST_ASSERT_TRUE(r.delivered.back().second.find("The main model stays as it is") != std::string::npos);
  }
  {   // the owner writing
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    agent::applyTurn(turnWithDevice(sw), "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(1, (int)r.hostModelSet.size());
    TEST_ASSERT_TRUE(r.pendingMem.find("[DEVICE]") == std::string::npos);
  }
  // A refused caller learns nothing about keys or lists: the refusal comes first.
  Rec r;
  ApplyDeps d = makeDeps(r);
  const std::string keyless = agent::applyDeviceElement(
      "{\"type\":\"orch_model\",\"provider\":\"keyless\",\"model\":\"bad\"}", false, "2002", d, nullptr);
  TEST_ASSERT_TRUE_MESSAGE(keyless.rfind("orch_model(refused) ", 0) == 0, keyless.c_str());
  TEST_ASSERT_TRUE(keyless.find("keyless") == std::string::npos);
}

// The mid-turn path returns the same refusal to the head (device.control fails with it).
static void test_rbac_device_control_refusal_is_an_answer_the_head_reads() {
  using namespace rbac;
  Rec r;
  ApplyDeps d = makeDeps(r);
  const Caller m = caller(Member);
  agent::DeviceOutcome out = agent::applyDeviceAction("{\"type\":\"config\",\"sfxVol\":100}", m.who, false, "2002", d,
                                                      nullptr);
  TEST_ASSERT_TRUE(out.refusedWhole);
  TEST_ASSERT_EQUAL_STRING("config-refused(not-owner) ", out.summary.c_str());
  TEST_ASSERT_EQUAL_STRING("only the device's owner can change device settings", out.refusals.c_str());
  TEST_ASSERT_EQUAL(0, (int)r.execed.size());
  // An owner routine setting an ambient knob and a voice knob together: the ambient one
  // lands, the voice one is reported, nothing is silent.
  const Caller rt = caller(Routine);
  out = agent::applyDeviceAction("{\"type\":\"config\",\"posture\":\"dark\",\"ttsVoice\":\"x\"}", rt.who, true, "1001",
                                 d, nullptr);
  TEST_ASSERT_FALSE(out.refusedWhole);
  TEST_ASSERT_EQUAL_STRING("ttsVoice-refused(unattended) cfg ", out.summary.c_str());
  TEST_ASSERT_TRUE(out.refusals.find("change the speaking voice") != std::string::npos);
  TEST_ASSERT_TRUE(r.execed.back().hasPosture);
  TEST_ASSERT_FALSE(r.execed.back().hasTtsVoice);
}

// Stopping a sub-agent and writing the scratchpad go through the same table: only the
// owner writing now stops sub-agents (not a member, not a routine or a results turn fed
// by outside text); the dream grooms the scratchpad unattended, a member never writes it.
static void test_rbac_session_terminate_and_scratchpad_follow_the_table() {
  for (const char* chat : {"2002", "3003"}) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    Turn t;
    nimbus::orch::SessionOp op;
    op.op = "terminate";
    op.id = "job0007";
    t.session_ops.push_back(op);
    bool spawned = false;
    agent::applyTurn(t, chat, d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.cancelled.size(), chat);
    TEST_ASSERT_TRUE(r.pendingMem.find("[SESSION] terminate job0007 not applied") != std::string::npos);
    TEST_ASSERT_EQUAL_STRING("Only the device's owner can stop a sub-agent.", r.delivered.back().second.c_str());
  }
  for (int routine = 0; routine < 2; routine++) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r, routine != 0);
    Turn t;
    nimbus::orch::SessionOp op;
    op.op = "terminate";
    op.id = "job0007";
    t.session_ops.push_back(op);
    bool spawned = false;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(routine ? 0 : 1, (int)r.cancelled.size(), routine ? "routine" : "owner");
    if (!routine) continue;
    // The owner is never told "only the owner can": an automatic turn of theirs says
    // what it left running, once, and the head reads why.
    TEST_ASSERT_FALSE(r.delivered.empty());
    const std::string& said = r.delivered.back().second;
    TEST_ASSERT_TRUE_MESSAGE(said.find("Only the device's owner") == std::string::npos, said.c_str());
    TEST_ASSERT_TRUE_MESSAGE(said.find("A sub-agent was left running") != std::string::npos, said.c_str());
    TEST_ASSERT_TRUE(r.pendingMem.find("[SESSION] terminate job0007 not applied") != std::string::npos);
  }
  {   // an owner routine's refused knob is said on its reply, in plain words
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r, /*scheduled=*/true);
    Turn t = turnWithDevice("{\"type\":\"config\",\"posture\":\"dark\",\"ttsVoice\":\"x\"}");
    t.reply = "Dimmed the ring for the night.";
    bool spawned = false;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_TRUE(r.execed.back().hasPosture);
    TEST_ASSERT_EQUAL_STRING(
        "Dimmed the ring for the night.\nAn automatic turn cannot change the speaking voice, so it was left as it was.",
        r.delivered.back().second.c_str());
  }
  for (int routine = 0; routine < 2; routine++)
    for (const char* chat : {"1001", "2002"}) {
      Rec r;
      ApplyDeps d = makeDeps(r);
      int writes = 0;
      d.applyScratch = [&writes](const nimbus::orch::ScratchUpdate&) {
        writes++;
        return agent::ScratchOutcome::Applied;
      };
      ApplyState st = makeState(r, routine != 0);
      Turn t;
      t.scratchpad.present = true;
      t.scratchpad.hasShort = true;
      t.scratchpad.shortItems = {"x"};
      bool spawned = false;
      agent::applyTurn(t, chat, d, st, spawned);
      TEST_ASSERT_EQUAL_MESSAGE(std::string(chat) == "1001" ? 1 : 0, writes, chat);
    }
}

// The needs-you light is the owner's: a member's or a guest's question reaches them in
// the reply and never latches the owner's attention state; the owner's (and an owner
// routine's) question still does.
static void test_rbac_only_the_owners_turn_raises_the_needs_you_light() {
  struct Case {
    const char* chat;
    bool scheduled;
    int asks;
  };
  for (const Case& k : {Case{"1001", false, 1}, Case{"1001", true, 1}, Case{"2002", false, 0}, Case{"3003", false, 0}}) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r, k.scheduled);
    Turn t;
    t.ask = "Which day suits you?";
    bool spawned = false;
    agent::applyTurn(t, k.chat, d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(k.asks, r.emitAsks, k.chat);
    TEST_ASSERT_FALSE(r.delivered.empty());   // the question itself always arrives
    TEST_ASSERT_EQUAL_STRING("Which day suits you?", r.delivered.back().second.c_str());
  }
}

// No refused device action backs a claim, through either reader of the summary: the
// claim ledger of an end-of-turn device[] element, and the device.control result
// reader (deviceSummaryEffect) - every action, every refused caller class.
static void test_rbac_a_refused_action_backs_no_claim() {
  using namespace rbac;
  const char* const actions[] = {
      "{\"type\":\"led\",\"mode\":\"pulse\",\"r\":1,\"g\":2,\"b\":3,\"brightness\":null}",
      "{\"type\":\"lights\",\"value\":\"off\"}",
      "{\"type\":\"tts\",\"text\":\"hello\"}",
      "{\"type\":\"reboot\"}",
      "{\"type\":\"orch_model\",\"provider\":\"anthropic\",\"model\":\"good-latest\"}",
      "{\"type\":\"config\",\"ttsVoice\":\"x\"}",
      "{\"type\":\"config\",\"sfxVol\":10}",
  };
  int refused = 0;
  for (const char* json : actions)
    for (int c = 0; c < kClasses; c++) {
      Rec r;
      ApplyDeps d = makeDeps(r, /*tts=*/true);
      const Caller cl = caller(c);
      const agent::DeviceOutcome out = agent::applyDeviceAction(json, cl.who, cl.unattended, cl.chat, d, nullptr);
      if (out.refusals.empty() || !r.execed.empty() || ran(r)) continue;   // it ran (in part): not this test
      refused++;
      nimbus::orch::FxKind k;
      bool landed = true;
      if (nimbus::orch::deviceSummaryEffect(out.summary, k, landed))
        TEST_ASSERT_FALSE_MESSAGE(landed, out.summary.c_str());
      if (std::string(cl.chat).empty()) continue;   // the LAN never runs a turn
      Rec r2;
      ApplyDeps d2 = makeDeps(r2, /*tts=*/true);
      ApplyState st = makeState(r2, cl.unattended);
      Ledger cc;
      cc.beginTurn();
      st.effects = &cc.effects();
      bool spawned = false;
      agent::applyTurn(turnWithDevice(json), cl.chat, d2, st, spawned);
      for (nimbus::orch::FxKind fx : {nimbus::orch::FxKind::Config, nimbus::orch::FxKind::Speak})
        TEST_ASSERT_EQUAL_MESSAGE(0, cc.effects().countOk(fx), json);
    }
  TEST_ASSERT_TRUE(refused >= 20);   // the walk really saw the refusals
}

// A revoked or never-approved chat (role Unknown) keeps only the open actions: it
// starts no sub-agent (they spend the owner's budget), while every approved caller does.
static void test_rbac_an_unapproved_chat_starts_no_sub_agent() {
  struct Case { const char* chat; bool starts; };
  for (const Case& k : {Case{"1001", true}, Case{"2002", true}, Case{"3003", true}, Case{"4004", false}}) {
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    Turn t;
    nimbus::orch::SessionOp op;
    op.op = "spawn";
    op.task = "find car seat reviews";
    t.session_ops.push_back(op);
    nimbus::orch::Spawn s;
    s.task = "and one more";
    t.spawn.push_back(s);
    bool spawned = false;
    agent::applyTurn(t, k.chat, d, st, spawned);
    TEST_ASSERT_EQUAL_MESSAGE(k.starts ? 2 : 0, (int)r.enqueued.size(), k.chat);
    TEST_ASSERT_EQUAL_MESSAGE(k.starts, spawned, k.chat);
    if (k.starts) continue;
    // Told why, never "ask me again" (that would not help).
    TEST_ASSERT_FALSE(r.delivered.empty());
    TEST_ASSERT_EQUAL_STRING("Sub-agents are off for this chat: the owner has not approved it.",
                             r.delivered.back().second.c_str());
  }
}

// "Finished." is true only of an action that landed. Every attempted action below was
// refused or changed nothing, so the owner hears that the answer was empty.
static void test_a_refused_action_never_reads_as_finished() {
  for (const char* chat : {"1001", "2002"}) {
    for (const char* json : {"{\"reboot\":true}", "{\"type\":\"orch_model\",\"provider\":\"keyless\",\"model\":\"good-1\"}",
                             "{\"type\":\"orch_model\",\"provider\":\"mistral\",\"model\":\"bad-1\"}"}) {
      if (std::string(chat) == "1001" && std::string(json) == "{\"reboot\":true}") continue;   // the owner's lands
      Rec r;
      ApplyDeps d = makeDeps(r);
      ApplyState st = makeState(r);
      bool spawned = false;
      agent::applyTurn(turnWithDevice(json), chat, d, st, spawned);
      for (const auto& m : r.delivered)
        TEST_ASSERT_TRUE_MESSAGE(m.second.find("Finished") == std::string::npos, json);
    }
  }
  {  // Every write refused (the memory tool says no): no save happened.
    Rec r;
    r.memSuccess = false;
    r.memCode = "refused";
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    Turn t;
    nimbus::orch::MemWrite w;
    w.content = "the cat is called Pixel";
    t.mem_write.push_back(w);
    bool spawned = false;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, r.delivered[0].second.c_str());
  }
  {  // A host with no memory store: the same.
    Rec r;
    ApplyDeps d = makeDeps(r);
    d.memDispatch = nullptr;
    ApplyState st = makeState(r);
    Turn t;
    nimbus::orch::MemWrite w;
    w.content = "the cat is called Pixel";
    t.mem_write.push_back(w);
    bool spawned = false;
    agent::applyTurn(t, "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    TEST_ASSERT_EQUAL_STRING(agent::kEmptyAnswer, r.delivered[0].second.c_str());
  }
  {  // The counter-test: an owner's reboot lands, and that is finished.
    Rec r;
    ApplyDeps d = makeDeps(r);
    ApplyState st = makeState(r);
    bool spawned = false;
    agent::applyTurn(turnWithDevice("{\"reboot\":true}"), "1001", d, st, spawned);
    TEST_ASSERT_EQUAL(1, (int)r.staged.size());
    TEST_ASSERT_EQUAL(1, (int)r.delivered.size());
    TEST_ASSERT_EQUAL_STRING(agent::kNoMessageAfterAction, r.delivered[0].second.c_str());
  }
}

// ---- the turn's effect ledger without a claim check (RB-Q1a) ------------------------
// The ledger is the turn state's: apply records the final turn's real outcomes into
// ApplyState::effects whether or not a claim check is attached, so deleting the check
// (RB-Q1b) leaves every record in place. The class: each recorder apply has (a memory
// write, a spawn, the scratchpad, a device action) lands with no check attached.
static void test_apply_records_the_turn_ledger_with_no_claim_check() {
  using nimbus::orch::FxKind;
  Rec r;
  ApplyDeps d = makeDeps(r);
  d.principalFor = [](const std::string& c) {
    return nimbus::orch::principalForRole(c, nimbus::orch::Role::Admin);   // the scratchpad is admin-only
  };
  d.applyScratch = [](const nimbus::orch::ScratchUpdate&) { return agent::ScratchOutcome::Applied; };
  Turn t = turnWithDevice("{\"type\":\"lights\",\"value\":\"off\"}");
  t.reply = "Done.";
  t.mem_write.push_back(nimbus::orch::MemWrite{"ran 5 km", 0.5, false, ""});
  nimbus::orch::SessionOp op;
  op.op = "spawn";
  op.task = "find car seat reviews";
  t.session_ops.push_back(op);
  t.scratchpad.present = true;
  t.scratchpad.hasLong = true;
  t.scratchpad.longItems = {"no em dashes"};
  nimbus::orch::TurnEffects fx;
  ApplyState st = makeState(r);
  st.effects = &fx;
  bool spawned = false;
  agent::applyTurn(t, "1001", d, st, spawned);
  TEST_ASSERT_EQUAL(1, fx.countOk(FxKind::MemWrite));
  TEST_ASSERT_EQUAL(1, fx.countOk(FxKind::Spawn));
  TEST_ASSERT_EQUAL(1, fx.countOk(FxKind::Scratch));
  TEST_ASSERT_EQUAL(1, fx.countOk(FxKind::Config) + fx.countFailed(FxKind::Config));
  TEST_ASSERT_EQUAL_STRING("Done.", r.delivered[0].second.c_str());   // no check: no line
  // Counter-case: no ledger attached records nothing and still delivers.
  Rec r2;
  ApplyDeps d2 = makeDeps(r2);
  ApplyState st2 = makeState(r2);
  agent::applyTurn(replyTurn("Logged."), "1001", d2, st2, spawned);
  TEST_ASSERT_EQUAL_STRING("Logged.", r2.delivered[0].second.c_str());
}

// The ledger's readings moved with the ledger out of the claim check (RB-Q1a): every
// registered tool's kind comes from the shared tool table, per effect (written out here
// independently of the lookup, so a reordered table fails); unknown names read as a lookup.
static nimbus::orch::FxKind ledgerKindOf(nimbus::orch::ToolEffect e) {
  using E = nimbus::orch::ToolEffect;
  using nimbus::orch::FxKind;
  struct Pair { E effect; FxKind kind; };
  static const Pair kPairs[] = {
      {E::MemWrite, FxKind::MemWrite}, {E::MemUpdate, FxKind::MemUpdate}, {E::MemPin, FxKind::MemPin},
      {E::MemDelete, FxKind::MemDelete}, {E::Scratch, FxKind::Scratch}, {E::FileWrite, FxKind::FileWrite},
      {E::SkillSave, FxKind::SkillSave}, {E::Send, FxKind::Send}, {E::Share, FxKind::Send},
      {E::Speak, FxKind::Speak}, {E::Schedule, FxKind::Schedule}, {E::Config, FxKind::Config},
      {E::Cancel, FxKind::Config}, {E::Admin, FxKind::Config}, {E::Media, FxKind::Config},
  };
  for (const Pair& p : kPairs)
    if (p.effect == e) return p.kind;
  return FxKind::Read;   // Read, and Spawn (apply records the real outcome)
}

static void test_the_ledger_readings_every_recorder_shares() {
  using nimbus::orch::FxKind;
  size_t n = 0;
  const nimbus::orch::ToolTaintRow* rows = nimbus::orch::toolTaintTable(n);
  TEST_ASSERT_GREATER_THAN(10, (int)n);
  for (size_t i = 0; i < n; i++)
    TEST_ASSERT_EQUAL_MESSAGE((int)ledgerKindOf(rows[i].effect), (int)agent::fxKindForTool(rows[i].name), rows[i].name);
  TEST_ASSERT_EQUAL((int)FxKind::Read, (int)agent::fxKindForTool("notion.search_pages"));
  // The flags a call's arguments carry.
  TEST_ASSERT_EQUAL((int)nimbus::orch::kFxPermanent,
                    (int)agent::toolCallFlags("memory.write", R"({"content":"x","permanent":true})"));
  TEST_ASSERT_EQUAL(0, (int)agent::toolCallFlags("memory.write", R"({"content":"x"})"));
  TEST_ASSERT_EQUAL(0, (int)agent::toolCallFlags("files.read", R"({"permanent":true})"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxHealth, agent::toolCallFlags("device.status", "{}"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxHealth, agent::toolCallFlags("system.health", "{}"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxMusic, agent::toolCallFlags("media.play", "{}"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxTelegram | nimbus::orch::kFxVoice,
                    agent::toolCallFlags("reply.telegram", R"({"text":"hi","voice":true})"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxTelegram, agent::toolCallFlags("reply.telegram", R"({"text":"hi"})"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxTelegram, agent::toolCallFlags("files.send", R"({"path":"/sd/a.jpg"})"));
  const std::string csv = R"({"project":"food","name":"2026-10-27.csv","text":"x"})";
  for (const char* tool : {"files.append", "files.edit"}) {
    TEST_ASSERT_EQUAL_MESSAGE(nimbus::orch::kFxLogRow, agent::toolCallFlags(tool, csv), tool);
    TEST_ASSERT_EQUAL_MESSAGE(nimbus::orch::kFxLogRow, agent::toolCallFlags(tool, "{not json"), tool);
  }
  TEST_ASSERT_EQUAL(nimbus::orch::kFxLogRow,
                    agent::toolCallFlags("artifact.save", R"({"project":"p","name":"daylog.txt","text":"x"})"));
  TEST_ASSERT_EQUAL(nimbus::orch::kFxLogRow,
                    agent::toolCallFlags("artifact.save", R"({"project":"p","name":"notes.md","text":"x"})"));
  TEST_ASSERT_EQUAL(0, agent::toolCallFlags("artifact.save", csv));
  // A device[] element's effect, by the device's own validator.
  FxKind k;
  TEST_ASSERT_TRUE(agent::deviceActionEffect("{\"type\":\"tts\",\"text\":\"hi\"}", k));
  TEST_ASSERT_EQUAL((int)FxKind::Speak, (int)k);
  TEST_ASSERT_TRUE(agent::deviceActionEffect("{\"type\":\"lights\",\"value\":\"off\"}", k));
  TEST_ASSERT_EQUAL((int)FxKind::Config, (int)k);
  TEST_ASSERT_FALSE(agent::deviceActionEffect("{\"type\":\"nope\"}", k));
  TEST_ASSERT_FALSE(agent::deviceActionEffect("not json", k));
  // The sub-agent results a turn read, capped at the entry's count.
  nimbus::orch::TurnEffects fx;
  agent::recordFreshResults(fx, 0, 0);
  TEST_ASSERT_TRUE(fx.empty());
  agent::recordFreshResults(fx, 2, 300);
  TEST_ASSERT_EQUAL(2, fx.countOk(FxKind::SubSourced));
  TEST_ASSERT_EQUAL(255, fx.countOk(FxKind::SubUnsourced));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_apply_records_the_turn_ledger_with_no_claim_check);
  RUN_TEST(test_the_ledger_readings_every_recorder_shares);
  RUN_TEST(test_scheduled_turn_refuses_reboot);
  RUN_TEST(test_owner_turn_allows_reboot);
  RUN_TEST(test_scheduled_turn_strips_risky_config_knobs);
  RUN_TEST(test_owner_turn_risk_notes_ride_the_reply);
  RUN_TEST(test_risk_note_delivered_even_without_reply);
  RUN_TEST(test_protected_config_never_reaches_exec);
  RUN_TEST(test_tts_action_gated_by_owner_toggle);
  RUN_TEST(test_tts_text_is_voiced_whole_at_the_speaker);
  RUN_TEST(test_tts_text_over_the_bound_is_cut_and_said);
  RUN_TEST(test_tts_cut_never_splits_a_character);
  RUN_TEST(test_tts_cut_prefers_a_sentence_end);
  RUN_TEST(test_tts_spoken_on_the_speaker_is_recorded);
  RUN_TEST(test_tts_at_volume_zero_is_not_spoken);
  RUN_TEST(test_tts_sink_failure_is_not_spoken);
  RUN_TEST(test_tts_delivered_to_telegram_carries_the_receipt);
  RUN_TEST(test_tts_voice_claims_are_checked_against_what_happened);
  RUN_TEST(test_tts_fallback_that_telegram_did_not_confirm_may_have_arrived);
  RUN_TEST(test_tts_unconfirmed_survives_a_long_reason);
  RUN_TEST(test_tts_is_asked_for_the_turns_chat);
  RUN_TEST(test_a_scheduled_tts_that_was_not_spoken_stays_quiet);
  RUN_TEST(test_tts_only_turn_that_was_not_spoken_delivers_the_text);
  RUN_TEST(test_the_text_of_a_failed_tts_only_turn_gets_the_claim_check);
  RUN_TEST(test_a_failed_tts_beside_any_reply_tells_the_owner);
  RUN_TEST(test_the_shortened_note_never_goes_out_alone);
  RUN_TEST(test_a_failed_tts_does_not_resend_what_reply_telegram_sent);
  RUN_TEST(test_orch_model_valid_and_keyed_applies);
  RUN_TEST(test_orch_model_invalid_model_refused);
  RUN_TEST(test_orch_model_keyless_provider_refused);
  RUN_TEST(test_picking_mistral_small_says_what_it_is_for);
  RUN_TEST(test_orch_model_does_not_move_a_paused_head);
  RUN_TEST(test_a_paused_head_moves_only_on_the_owners_explicit_second_ask);
  RUN_TEST(test_lumis_sequence_never_moves_the_head);
  RUN_TEST(test_orch_model_is_unchanged_for_an_open_head_or_the_same_provider);
  RUN_TEST(test_every_closed_head_keeps_the_head_and_backs_no_switch_claim);
  RUN_TEST(test_orch_model_id_in_the_store_applies);
  RUN_TEST(test_reply_and_ask_deliver_as_one_message);
  RUN_TEST(test_lane_l_an_ask_the_reply_already_ends_with_is_not_repeated);
  RUN_TEST(test_mem_write_is_stored_before_the_reply_is_delivered);
  RUN_TEST(test_tell_poll_nudge_does_not_mention_await);
  RUN_TEST(test_empty_turn_never_reads_as_done);
  RUN_TEST(test_empty_turn_stays_silent_when_nobody_waits);
  RUN_TEST(test_a_lookup_alone_is_not_an_action);
  RUN_TEST(test_turn_that_acted_says_so_without_inventing_done);
  RUN_TEST(test_background_turn_signals_completion_only);
  RUN_TEST(test_completion_suppressed_after_spawn);
  RUN_TEST(test_spawn_quiet_flag_tracks_scheduled_turn);
  RUN_TEST(test_done_suppressed_after_spawn_or_tool_reply);
  RUN_TEST(test_session_ops_spawn_terminate_tell);
  RUN_TEST(test_an_unconfirmed_terminate_is_not_reported_as_stopped);
  RUN_TEST(test_await_aims_round_robin);
  RUN_TEST(test_mem_write_and_query_dispatch_under_lock);
  RUN_TEST(test_unverified_connector_turn_refuses_mem_write);
  RUN_TEST(test_mem_query_only_does_not_persist);
  RUN_TEST(test_claims_failed_memory_write_is_recorded_not_appended);
  RUN_TEST(test_claims_queued_write_backs_no_save_claim);
  RUN_TEST(test_claims_refused_enqueue_is_not_a_spawn);
  RUN_TEST(test_claims_ram_only_scratchpad_against_a_durability_claim);
  RUN_TEST(test_claims_noop_device_action_backs_nothing);
  RUN_TEST(test_a_reply_less_turn_whose_spawn_did_not_start_is_not_silent);
  RUN_TEST(test_claims_ask_is_checked_with_the_reply);
  RUN_TEST(test_claims_no_check_attached_is_byte_identical);
  RUN_TEST(test_every_mem_write_outcome_is_reported);
  RUN_TEST(test_ask_duplicate_the_incident_pair_is_dropped);
  RUN_TEST(test_ask_duplicate_a_different_question_after_a_rhetorical_one_is_kept);
  RUN_TEST(test_ask_duplicate_same_question_dropped_different_kept);
  RUN_TEST(test_fsn_reply_plus_different_question_is_one_row);
  RUN_TEST(test_fsn_dropped_duplicate_is_one_row_with_the_reply_only);
  RUN_TEST(test_orch_model_every_provider_slot_applies_and_nothing_else);
  RUN_TEST(test_orch_model_misses_answer_and_queue_one_refresh_per_provider_an_hour);
  RUN_TEST(test_l19_39_orch_model_router_id_on_a_direct_provider_is_refused);
  RUN_TEST(test_mem_write_of_a_cause_is_stored_like_any_write);
  RUN_TEST(test_a_no_change_config_action_backs_no_switched_reply);
  RUN_TEST(test_rbac_every_device_action_by_caller_class);
  RUN_TEST(test_rbac_every_config_knob_by_caller_class);
  RUN_TEST(test_rbac_orch_model_only_the_owner_writing_now);
  RUN_TEST(test_rbac_device_control_refusal_is_an_answer_the_head_reads);
  RUN_TEST(test_rbac_session_terminate_and_scratchpad_follow_the_table);
  RUN_TEST(test_rbac_only_the_owners_turn_raises_the_needs_you_light);
  RUN_TEST(test_rbac_a_refused_action_backs_no_claim);
  RUN_TEST(test_rbac_an_unapproved_chat_starts_no_sub_agent);
  RUN_TEST(test_a_refused_action_never_reads_as_finished);
  UNITY_END();
  return 0;
}
