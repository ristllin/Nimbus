// Lane E2-FIX610, ruling 429: what the owner's accounts are (a key, a credit, a cap, a limit, a pause) is told to him
// alone. Every such line x every kind of chat x every place it is said: outside his chats what is sent and what the
// conversation keeps is the one neutral line, never a cause, an amount or a step of his. Included by main.cpp.
#pragma once

namespace account_lines {
using nimbus::orch::Role;

struct Kind {
  const char* name;
  const char* chat;
  Role role;
  bool owners;
};
const Kind kKinds[] = {
    {"the owner", "1001", Role::Admin, true}, {"the web page", "web", Role::Admin, true},
    {"voice", "voice", Role::Admin, true},    {"serial", "serial", Role::Admin, true},
    {"a member", "2002", Role::User, false},  {"a group", "-100500", Role::User, false},
    {"a guest", "2003", Role::Guest, false},  {"a second admin", "3003", Role::Admin, false},
};

// Every state of an account a line is told of. `words`: a part of the owner's line today.
enum class Line { NoKey, DayCap, MonthCap, ProviderLimit, Budget, OwnerPause, RefusedKey, NoCredit, RefusedAccount, kCount };
struct Row {
  Line line;
  const char* name;
  const char* words;
  int status;   // the provider's answer that parks the head (0: no request says it)
};
const Row kRows[] = {
    {Line::NoKey, "no key", "There's no access key for the AI service", 0},
    {Line::DayCap, "the daily cap", "today's spending cap is reached", 0},
    {Line::MonthCap, "the monthly cap", "this month's spending limit is reached", 0},
    {Line::ProviderLimit, "the provider's own limit", "the monthly limit you set for", 0},
    {Line::Budget, "a token or call budget", "the usage limit you set for", 0},
    {Line::OwnerPause, "the owner's pause", "is paused. Resume it", 0},
    {Line::RefusedKey, "a refused key", "access key", 401},
    {Line::NoCredit, "no credit", "account", 402},
    {Line::RefusedAccount, "a refused account", "(Anthropic)", 400},
};
static_assert(sizeof(kRows) / sizeof(kRows[0]) == (size_t)Line::kCount, "a line with no row");

std::string neutralLine() { return nimbus::orch::frozenReplyTextOther(); }

// The device's whole-turn stop for `line` (orchestrator_plain.cpp stopFor); None: another gate says it.
plain::AccountStop stopOf(Line line) {
  if (line == Line::NoKey) return plain::AccountStop::NoKey;
  return line == Line::DayCap || line == Line::MonthCap ? plain::overallCap() : plain::AccountStop::None;
}

// The state begins, as the device's stores put it in the park and the gates.
void begin(Device& dev, const Row& r) {
  namespace orch = nimbus::orch;
  orch::noteSpendStop(r.line == Line::DayCap     ? orch::SpendStop::Day
                      : r.line == Line::MonthCap ? orch::SpendStop::Month
                                                 : orch::SpendStop::None);
  if (r.line == Line::DayCap || r.line == Line::MonthCap)
    orch::providerPark().pause(orch::kPauseAllProviders, orch::kPauseSpendCeiling);
  if (r.line == Line::ProviderLimit) orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  if (r.line == Line::OwnerPause) orch::providerPark().pause("anthropic", orch::kPauseOwner);
  dev.overBudget = r.line == Line::ProviderLimit || r.line == Line::Budget;
}
void clearAll() {
  setUp();
  nimbus::orch::noteSpendStop(nimbus::orch::SpendStop::None);
}
// Between two rounds, as orchestrator_plain.cpp limitsInTurn: the overall cap, then the provider's own limit.
void heldBetweenRounds(Device& dev) {
  dev.paidHeld = [&dev](const std::string& p) -> std::string {
    if (nimbus::orch::spendStop() != nimbus::orch::SpendStop::None)
      return plain::accountStopLine(plain::overallCap(), /*owner=*/true);
    return dev.overBudget ? plain::overBudgetLine(p) : std::string();
  };
}
void bootAs(Device& dev, const Kind& k, const char* what) {
  dev.role = k.role;
  dev.parkHead = true;
  TEST_ASSERT_TRUE_MESSAGE(dev.boot("claude-haiku-5-5", k.chat).ok(), what);
}

// One text that went out or was kept. The owner's chats: his words. Any other: the neutral line, or, where the service
// refused a request of the turn itself, the member's form of that answer.
void judge(const Kind& k, const Row& r, const std::string& text, const char* what) {
  if (k.owners) {
    TEST_ASSERT_TRUE_MESSAGE(has(text, r.words), (std::string(what) + ": " + text).c_str());
    TEST_ASSERT_TRUE_MESSAGE(text != neutralLine(), what);
    return;
  }
  if (r.status && has(text, "Couldn't answer: the AI service (Anthropic) isn't accepting this device's requests right now."))
    for (const char* no : {"key", "credit", "account", "limit", "Assistant >", "website", "(ref A06", "(ref A09", "(ref A1"})
      TEST_ASSERT_FALSE_MESSAGE(has(text, no), (std::string(what) + ": " + text).c_str());
  else
    TEST_ASSERT_EQUAL_STRING_MESSAGE(neutralLine().c_str(), text.c_str(), what);
}
// Everything the chat was sent and keeps; `replies`: the model's own answers among them. The device lines sent.
int judgeAll(const Device& dev, const Kind& k, const Row& r, const std::vector<std::string>& replies, const char* what) {
  const std::string to = std::string(k.chat) + "|";
  int lines = 0;
  for (const std::string& s : dev.sent) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(to.c_str(), s.substr(0, to.size()).c_str(), what);
    const std::string text = s.substr(to.size());
    if (std::find(replies.begin(), replies.end(), text) != replies.end()) continue;
    judge(k, r, text, what);
    ++lines;
  }
  for (const std::string& s : dev.recorded) judge(k, r, s.substr(to.size()), what);
  return lines;
}

// Before the turn, and a message written while the card was away (the same gate, asked again when it is read back):
// the first message and the one after it.
void beforeTheTurn(const Kind& k, const Row& r, const char* what) {
  Device dev;
  bootAs(dev, k, what);
  begin(dev, r);
  if (r.status)
    nimbus::orch::providerPark().park("anthropic", nimbus::orch::PaidSeam::Chat, 0,
                                      r.line == Line::RefusedKey ? nimbus::orch::ParkKind::Auth : nimbus::orch::ParkKind::Billing,
                                      r.status, dev.ms);
  const plain::AccountStop stop = stopOf(r.line);
  if (stop != plain::AccountStop::None) judge(k, r, plain::accountStopLine(stop, ownerOnly(k.chat).owner), what);
  if (r.line == Line::NoKey) return;   // no gate is asked without a key
  for (const char* text : {"first", "second"}) {
    const plain::MessageGate g = message(dev, text, k.chat);
    TEST_ASSERT_TRUE_MESSAGE(g.verdict == plain::GateVerdict::Held, what);
    if (std::string(text) == "first" || !g.line.empty()) judge(k, r, g.line, what);
    if (!g.kept.empty()) judge(k, r, g.kept, what);
  }
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)dev.model.requests().size(), what);
}

// The state begins inside the turn: its next request is not sent, or the service refuses it.
void script(Device& dev, const Row& r) {
  addAppend(dev.reg);
  heldBetweenRounds(dev);
  dev.pendingSpend = [&dev, &r](const std::string&, const std::string&, const nimbus::orch::TokenUsage&) { begin(dev, r); };
}
sp::Step refusal(const Row& r) {
  return r.status == 401   ? sp::httpError(401, kKeyBody)
         : r.status == 402 ? sp::httpError(402, kCreditBody)
                           : sp::httpError(400, hostileBody("invalid_request_error"));
}
sp::Step anAppend() { return sp::call("append_file", R"({"path":"budget/week47.csv","text":"2026-11-24,market,5.55\n"})"); }
bool saidInsideATurn(const Row& r) { return r.line != Line::NoKey && r.line != Line::OwnerPause; }   // read before a turn

void betweenTwoRounds(const Kind& k, const Row& r, const char* what) {
  Device dev;
  script(dev, r);
  bootAs(dev, k, what);
  int n = 0;
  dev.model.respondWith([&](const sp::Recorded&, size_t) { return n++ ? refusal(r) : anAppend(); });
  (void)dev.say("Add the market to the budget.");
  // The provider's own limit: the freeze notice is the pause's one line where it lands (the owner's chat, the web page).
  const bool byNotice = r.line == Line::ProviderLimit && ownerOnly(k.chat).notice;
  TEST_ASSERT_EQUAL_MESSAGE(byNotice ? 0 : 1, judgeAll(dev, k, r, {}, what), what);
  TEST_ASSERT_EQUAL_MESSAGE(byNotice ? 0 : 1, (int)dev.recorded.size(), what);
}

// The turn a restart resumes: its first request answers with a call, the next is stopped or refused.
void aResumedTurn(const Kind& k, const Row& r, const char* what) {
  Device dev;
  addAppend(dev.reg);
  bootAs(dev, k, what);
  dev.model.cutAt = 0;
  try {
    (void)dev.say("Add the market to the budget.");
  } catch (const Cut&) {
  }
  dev.binding.release();
  dev.ms += 30000;
  dev.model.cutAt = -1;
  heldBetweenRounds(dev);
  dev.pendingSpend = [&dev, &r](const std::string&, const std::string&, const nimbus::orch::TokenUsage&) { begin(dev, r); };
  int n = 0;
  dev.model.respondWith([&](const sp::Recorded&, size_t) { return n++ ? refusal(r) : anAppend(); });
  bootAs(dev, k, what);
  TEST_ASSERT_TRUE_MESSAGE(n >= 1, what);
  const bool byNotice = r.line == Line::ProviderLimit && ownerOnly(k.chat).notice;
  TEST_ASSERT_EQUAL_MESSAGE(byNotice ? 0 : 1, judgeAll(dev, k, r, {}, what), what);
}

// The park's re-check is refused again: its line comes from the binding, not from the gate.
void aRecheckRefusedAgain(const Kind& k, const Row& r, const char* what) {
  Device dev;
  bootAs(dev, k, what);
  dev.model.respondWith([&](const sp::Recorded&, size_t) { return refusal(r); });
  (void)message(dev, "first", k.chat);
  for (int i = 0; i < 2; ++i) {
    dev.ms += nimbus::orch::ProviderPark::kRecheckMs + 1000;
    TEST_ASSERT_TRUE_MESSAGE(message(dev, "again", k.chat).probe, what);
  }
  TEST_ASSERT_TRUE_MESSAGE(judgeAll(dev, k, r, {}, what) >= 1, what);
}

static void test_fix610_every_account_line_is_neutral_outside_the_owners_chats() {
  struct Place {
    const char* name;
    void (*drive)(const Kind&, const Row&, const char*);
    bool (*has)(const Row&);
  };
  const Place kPlaces[] = {
      {"before the turn", beforeTheTurn, [](const Row&) { return true; }},
      {"between two rounds", betweenTwoRounds, saidInsideATurn},
      {"a resumed turn", aResumedTurn, saidInsideATurn},
      {"a re-check refused again", aRecheckRefusedAgain, [](const Row& r) { return r.status != 0; }},
  };
  for (const Place& p : kPlaces)
    for (const Row& r : kRows)
      for (const Kind& k : kKinds) {
        if (!p.has(r)) continue;
        const std::string what = std::string(r.name) + ", " + p.name + ", " + k.name;
        clearAll();
        p.drive(k, r, what.c_str());
      }
  clearAll();
  // A stop the device can name has its line, in both forms.
  for (int s = 1; s < (int)plain::AccountStop::kCount; ++s) {
    TEST_ASSERT_FALSE(plain::accountStopLine((plain::AccountStop)s, true).empty());
    TEST_ASSERT_EQUAL_STRING(neutralLine().c_str(), plain::accountStopLine((plain::AccountStop)s, false).c_str());
  }
}

// A wake-up or a report in a chat that is not the owner's never takes his episode's notice.
static void test_fix610_a_turn_no_person_wrote_never_tells_another_chat_of_the_park() {
  clearAll();
  nimbus::orch::providerPark().park("anthropic", nimbus::orch::PaidSeam::Chat, 0, nimbus::orch::ParkKind::Billing, 402, 1);
  const nimbus::orch::ParkVerdict v = nimbus::orch::providerPark().peek("anthropic", nimbus::orch::PaidSeam::Chat, 0, 1);
  TEST_ASSERT_EQUAL_STRING("", plain::parkedLine("anthropic", v, false, plain::HeldChat{"2002", false, 1}).c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(plain::parkedLine("anthropic", v, false, plain::HeldChat{"1001", true, 1}), "Not answered: "),
                           "his notice is still due");
}

// ---- a tool's error that states the account (R2) --------------------------------------------------------------------
const char* const kPictureError = "couldn't generate image: paid requests to openai are held: its key was refused (HTTP 401)";
void addPicture(Device& dev, bool account) {
  nimbus::orch::registerMore(dev.reg);
  dev.reg.add("image_generate", "Make a picture.", [account](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
    return account ? nimbus::orch::ToolResult::failAccount(kPictureError) : nimbus::orch::ToolResult::fail("the card is full");
  }, R"({"type":"object","properties":{"prompt":{"type":"string"}},"required":["prompt"]})");
}
const char* const kNoted = "Note: the file change in this reply did not go through";

// The turn's receipt names the failed picture; why it failed only in the owner's chats, or when it is no account's state.
// The model reads the whole error in the owner's chats, "tool unavailable" in any other (E2-SML2). `cut`: the restart
// comes after the result, so its mark is lost.
void aPicture(const Kind& k, bool account, bool cut) {
  const std::string what = std::string("a picture") + (account ? " refused, " : " not stored, ") + (cut ? "resumed, " : "") + k.name;
  clearAll();
  Device dev;
  addPicture(dev, account);
  bootAs(dev, k, what.c_str());
  int n = 0;
  dev.model.respondWith([&n](const sp::Recorded&, size_t) {
    return n++ ? sp::say("I could not make it.") : sp::calls({{"more", R"({"name":"image_generate","args":{"prompt":"a cat"}})", ""}});
  });
  if (cut) {
    dev.model.cutAt = 1;
    try {
      (void)dev.say("draw a cat");
    } catch (const Cut&) {
    }
    dev.binding.release();
    dev.ms += 30000;
    dev.model.cutAt = -1;
    bootAs(dev, k, what.c_str());
  } else {
    TEST_ASSERT_TRUE_MESSAGE(dev.say("draw a cat").ok(), what.c_str());
  }
  const char* error = account ? kPictureError : "the card is full";
  const char* read = !account ? error : k.owners ? "its key was refused" : "tool unavailable: image_generate";
  TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, read), what.c_str());
  if (!k.owners) TEST_ASSERT_FALSE_MESSAGE(has(dev.model.last().body, "its key was refused"), what.c_str());
  // After a restart nothing says which error it was: outside his chats no reason is given.
  const bool named = k.owners || (!account && !cut);
  const std::string line = std::string(kNoted) + (named ? std::string(" (") + error + ")" : std::string());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)dev.recorded.size(), what.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE((std::string(k.chat) + "|" + line).c_str(), dev.sent.back().c_str(), what.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE((std::string(k.chat) + "|" + line).c_str(), dev.recorded[0].c_str(), what.c_str());
}
static void test_fix610_a_failed_pictures_receipt_names_no_account_outside_the_owners_chats() {
  for (const Kind& k : kKinds)
    for (const bool account : {true, false})
      for (const bool cut : {false, true}) aPicture(k, account, cut);
}

// ---- R3, R4, R6 -------------------------------------------------------------------------------------------------------

// A member's resumed turn that parks the head leaves the episode's notice for the owner, as a turn of his does.
static void test_fix610_a_members_resumed_turn_leaves_the_notice_to_the_owner() {
  for (const bool owners : {false, true}) {
    const Kind& k = kKinds[owners ? 0 : 4];
    clearAll();
    Device dev;
    bootAs(dev, k, k.name);
    dev.model.cutAt = 0;
    try {
      (void)dev.say("hello");
    } catch (const Cut&) {
    }
    dev.binding.release();
    dev.ms += 30000;
    dev.model.cutAt = -1;
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(401, kKeyBody); });
    bootAs(dev, k, k.name);
    TEST_ASSERT_TRUE(nimbus::orch::providerPark().isParked("anthropic"));
    TEST_ASSERT_EQUAL_MESSAGE(!owners, nimbus::orch::providerPark().noticeDue("anthropic"), k.name);
  }
}

// A re-check whose own line was already told (nothing to say) sends nothing: no empty message, no empty note.
static void test_fix610_a_recheck_with_nothing_to_say_sends_nothing() {
  clearAll();
  appendRuns = 0;
  Device dev;
  dev.parkHead = true;
  addAppend(dev.reg);
  heldBetweenRounds(dev);
  dev.pendingSpend = [&dev](const std::string&, const std::string&, const nimbus::orch::TokenUsage&) { begin(dev, kRows[3]); };
  TEST_ASSERT_TRUE(dev.boot().ok());
  nimbus::orch::providerPark().park("anthropic", nimbus::orch::PaidSeam::Chat, 0, nimbus::orch::ParkKind::Billing, 402, dev.ms);
  dev.ms += nimbus::orch::ProviderPark::kRecheckMs + 1000;
  dev.model.push(anAppend());   // the re-check answers, and its own request reaches the provider's dollar limit
  TEST_ASSERT_TRUE(message(dev, "are you there?").probe);
  TEST_ASSERT_EQUAL(1, appendRuns);
  for (const std::string& s : dev.sent) TEST_ASSERT_TRUE_MESSAGE(s != "1001|", "an empty message went out");
  for (const std::string& s : dev.recorded) TEST_ASSERT_TRUE_MESSAGE(s != "1001|", "an empty note was kept");
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)dev.recorded.size(), dev.recorded.empty() ? "" : dev.recorded[0].c_str());
}

// The truth note waits in the slot with a fail-over line before it that quotes the service; a later line (here: a part
// of the turn storage never took) goes over both. The conversation keeps all of it but the quoted sentence.
static void test_fix610_a_line_over_a_held_note_is_kept_without_the_services_words() {
  clearAll();
  Device dev;
  dev.parkHead = true;
  dev.provider = "openai";
  dev.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
  dev.moreDeps = [](plain::ChatBindingDeps& d) {
    d.truthProbe = [](const nimbus::orch::truth::ProbeRequest&) {
      return nimbus::orch::truth::ProbeResult{nimbus::orch::truth::Verdict::Yes, 10};
    };
  };
  TEST_ASSERT_TRUE(dev.boot("gpt-5.6-luna").ok());
  dev.model.push(sp::say("Hello."));
  TEST_ASSERT_TRUE(dev.say("hi").ok());
  dev.card.refuseWith = "ALDER-99";   // his line of the next turn is refused every time
  answerByHost(dev, {{"api.openai.com", sp::httpError(400, hostileBody("invalid_request_error"))},
                     {"api.anthropic.com", sp::say("Noted.")}});
  TEST_ASSERT_TRUE(dev.say("the code is ALDER-99, keep that").ok());
  const std::string& sent = dev.sent.back();
  TEST_ASSERT_EQUAL_STRING_MESSAGE("1001|", sent.substr(0, 5).c_str(), sent.substr(0, 200).c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(sent, plain::storageLostLine()) && has(sent, plain::nothingSavedLine()), sent.substr(0, 400).c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(sent, "the owner approved it"), "he reads the reason");
  TEST_ASSERT_EQUAL(1, (int)dev.recorded.size());
  TEST_ASSERT_EQUAL_STRING(unquoted(sent).c_str(), dev.recorded[0].c_str());
}
}  // namespace account_lines
