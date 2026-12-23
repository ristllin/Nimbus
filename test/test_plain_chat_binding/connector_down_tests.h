// Lane E2-CON1 (plain/connector_watch.h): a connector whose server cannot be reached makes the provider refuse every request
// that carries it. The assistant answers all the same, without that connector; the owner reads once which one was left out and
// what he can do, and the assistant knows it too. The refusal is the board's (23 Dec 2026,
// bench/evidence/v6.3.0-board/benchA.log). Included by main.cpp.
#pragma once

namespace con1 {

constexpr uint32_t kHalfHour = plain::ConnectorWatch::kTryAgainMs;

std::string between(const std::string& s, const char* from, const char* to) {
  const size_t a = s.find(from), b = a == std::string::npos ? a : s.find(to, a);
  return b == std::string::npos ? std::string() : s.substr(a, b - a);
}

// The provider: it refuses a request that names a connector which is down, in its own words, and answers any other. `log` has
// one word a request: the connectors it carried ("a+b", "-" for none; "account": the small request without tools that asks
// whether the account is refused), with "!" when it was refused.
struct Provider {
  std::vector<std::string> names, down;
  std::string log;
  int status = 400;
  std::function<bool(const std::string& body)> alsoRefuses;   // for another reason
  std::function<sp::Step()> answer = [] { return sp::say("Here is the answer."); };
  bool carries(const std::string& body, const std::string& name) const {
    return has(body, "\"mcp_server_name\":\"" + name + "\"") || has(body, "\"server_label\":\"" + name + "\"");
  }
  sp::Step operator()(const sp::Recorded& r) {
    std::string word, bad;
    for (const std::string& n : names)
      if (carries(r.body, n)) word += (word.empty() ? "" : "+") + n;
    for (const std::string& n : down)
      if (carries(r.body, n)) bad = n;
    const bool other = alsoRefuses && alsoRefuses(r.body);
    log += (log.empty() ? "" : " ") + (!has(r.body, "\"tools\"") ? "account" : word.empty() ? "-" : word) + (other || !bad.empty() ? "!" : "");
    const std::string why = !bad.empty() ? "mcp_servers(0) '" + bad + "': Connection error while communicating with MCP server. "
                                           "The server may be unavailable or unresponsive."
                                         : std::string("messages.1: another fault");
    if (other || !bad.empty())
      return sp::httpError(status, R"({"type":"error","error":{"type":"invalid_request_error","message":")" + why + R"("}})");
    return answer();
  }
};

nimbus::orch::ConnectorInfo server(const std::string& name, const char* prov) {
  nimbus::orch::ConnectorInfo c;
  c.name = c.type = name;
  c.prov = prov, c.kind = "mcp", c.url = "https://" + name + ".example.test/mcp";
  c.enabled = true;
  return c;
}

struct Rig;
Rig* s_rig = nullptr;
// The device with the owner's connectors of these names, and its one watch, whose text outlives a restart.
struct Rig {
  Device dev;
  Provider p;
  std::vector<nimbus::orch::ConnectorInfo> list;
  std::string file, token;
  int saves = 0;
  std::string model = "claude-sonnet-5-5";

  explicit Rig(const std::vector<std::string>& names, const char* prov = "anthropic") {
    p.names = names;
    for (const std::string& n : names) list.push_back(server(n, prov));
    dev.provider = prov;
    dev.connectors = [this] { return list; };
    dev.bearer = [this](const nimbus::orch::ConnectorInfo&) { return token; };
    addReadFile(dev.reg);   // a request with tools carries the provider's tools too
    dev.model.respondWith([this](const sp::Recorded& r, size_t) { return p(r); });
    freshWatch();
    dev.parkHead = true;   // as the device: a refusal nothing explains asks the account with one small paid request
    nimbus::orch::providerPark().clear();
    plain::accountChecks().clear();
  }
  ~Rig() {
    plain::connectorWatch = plain::ConnectorWatch();
    nimbus::orch::providerPark().clear();
    plain::accountChecks().clear();
  }
  void freshWatch() {
    plain::connectorWatch = plain::ConnectorWatch();
    s_rig = this;
    plain::connectorWatch.load = [] { return s_rig->file; };
    plain::connectorWatch.save = [](const std::string& b) { return s_rig->file = b, ++s_rig->saves > 0; };
  }
  void boot(const std::string& chat = "1001") { TEST_ASSERT_TRUE(dev.boot(model, chat).ok()); }
  void restart() {
    freshWatch();
    dev.binding.reset();
    boot();
  }
  // One message: what its requests carried, and the device's lines after the answer.
  void turn(const char* carried, const std::vector<std::string>& lines = {}, bool answered = true, int line = __builtin_LINE()) {
    char at[16];
    std::snprintf(at, sizeof at, "line %d", line);
    p.log.clear();
    const size_t before = dev.sent.size();
    TEST_ASSERT_TRUE_MESSAGE(dev.say("A message.").ok(), at);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(carried, p.log.c_str(), at);
    std::string said;
    for (size_t i = before + 1; i < dev.sent.size(); ++i) said += dev.sent[i].substr(dev.sent[i].find('|') + 1) + "\n";
    std::string expected;
    for (const std::string& l : lines) expected += l + "\n";
    TEST_ASSERT_EQUAL_STRING_MESSAGE(expected.c_str(), said.c_str(), at);
    if (answered) TEST_ASSERT_TRUE_MESSAGE(has(dev.sent.at(before), "Here is the answer."), dev.sent.at(before).c_str());
  }
  std::string tools() const { return between(dev.model.last().body, "\"tools\":[", "\"tool_choice\""); }
};
std::string gone(const std::string& name) {
  return "The connector \"" + name + "\" can't be reached, so answers go on without it. It is tried again in about 30 minutes. "
         "Check it under Assistant > Connectors, or switch it off there.";
}
std::string back(const std::string& name) { return "The connector \"" + name + "\" works again."; }
const char kFact[] = " Connectors left out for now, because a request with them failed (server down or sign-in refused; the device "
                     "tries again): benchtools";

// One connector, its server down, no second provider: every message is answered, at one refused request in all; the owner reads
// one line, and the assistant has the fact from the resend on.
void test_a_connector_that_cannot_be_reached_does_not_take_the_assistant_away() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  const auto& asked = r.dev.model.requests();
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)asked.size(), "no account check, no other request");
  TEST_ASSERT_FALSE(has(asked[0].body, "left out for now"));
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(asked[1].body, kFact), "the assistant knows it in that very turn");
  r.dev.oweRows();   // as the device hands a chat the lines it was sent
  r.turn("-");
  r.turn("-");
  TEST_ASSERT_EQUAL(1, (int)count(r.dev.model.last().body, kFact));
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.model.last().body, "benchtools\\\" can't be reached"), "the line stands in the conversation");
}

// Tried again after half an hour. Still down: one refused request, nothing said, and the request that follows has the very tools
// of the one before (the cached part is found again). Up again: it rides, and the owner reads that it works, once.
void test_a_connector_left_out_is_tried_again_and_its_return_is_told_once() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  const std::string without = r.tools();
  r.dev.ms += kHalfHour - 60000;
  r.turn("-");
  r.dev.ms += 60000;
  r.turn("benchtools! -");
  TEST_ASSERT_EQUAL_STRING_MESSAGE(without.c_str(), r.tools().c_str(), "a refused try leaves the cached prefix as it was");
  r.turn("-");
  r.p.down.clear();
  r.turn("-");
  r.dev.ms += kHalfHour;
  r.turn("benchtools", {back("benchtools")});
  TEST_ASSERT_FALSE(has(r.tools(), "left out for now"));
  const std::string with = r.tools();
  r.turn("benchtools");
  TEST_ASSERT_EQUAL_STRING(with.c_str(), r.tools().c_str());
  r.p.down = {"benchtools"};   // the next outage is told again
  r.turn("benchtools! -", {gone("benchtools")});
}

// The same after a restart: still out, not told again, tried half an hour later. The file is written when the state changes,
// not at each message or at a try that finds nothing new.
void test_a_restart_changes_nothing_for_a_connector_left_out() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  const int saves = r.saves;
  r.restart();
  r.turn("-");
  r.dev.ms += kHalfHour;
  r.turn("benchtools! -");
  r.turn("-");
  TEST_ASSERT_EQUAL_MESSAGE(saves, r.saves, "nothing has changed");
  r.restart();
  r.p.down.clear();
  r.turn("-");
  r.dev.ms += kHalfHour;
  r.turn("benchtools", {back("benchtools")});
  TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
  for (const char* torn : {"zz", "0123456", "0123456789abcdefA", "0123456789abcdef"}) {   // a file that holds nothing known: none out
    r.file = torn;
    r.restart();
    r.turn("benchtools");
  }
}

// Several: all go for one turn, then one a message comes back, the first in the list first. The dead one is found and named.
void test_of_several_connectors_only_the_dead_one_stays_out() {
  Rig r({"docs", "benchtools", "wiki"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("docs+benchtools+wiki! -");
  TEST_ASSERT_TRUE(has(r.tools(), "tries again): docs, benchtools, wiki\""));
  bool tool = true;   // a turn of two requests: only its first one tries a connector
  r.p.answer = [&tool] {
    const bool now = tool;
    tool = false;
    return now ? sp::call("read_file", R"({"path":"notes.txt"})") : sp::say("Here is the answer.");
  };
  r.turn("docs docs");
  r.turn("docs+benchtools! docs", {gone("benchtools")});
  r.turn("docs+wiki");
  r.turn("docs+wiki");
  TEST_ASSERT_TRUE(has(r.tools(), "tries again): benchtools\""));
}

// Two dead at once: each is found by its own try, told once, and the good one between them comes back.
void test_two_dead_connectors_are_each_found_and_told() {
  Rig r({"benchtools", "docs", "wiki"});
  r.p.down = {"benchtools", "wiki"};
  r.boot();
  r.turn("benchtools+docs+wiki! -");
  r.turn("benchtools! -", {gone("benchtools")});
  r.turn("docs");
  r.turn("docs+wiki! docs", {gone("wiki")});
  r.turn("docs");
  r.dev.ms += kHalfHour;
  r.p.down = {"wiki"};   // the first one is up again: tried one a message, the longest without a try first
  r.turn("benchtools+docs", {back("benchtools")});
  r.turn("benchtools+docs+wiki! benchtools+docs");
  r.turn("benchtools+docs");
}

// The server goes down inside a tool turn, with a connector beside it that works. Claude's thinking is bound to the tools it was
// made under (the rig refuses it under others, as accounts made since 31 Aug 2026 do), so it is left out alone first, then the
// connectors: the turn ends with its answer, its tool result is not lost, and the thinking is not blamed on a connector.
void test_a_connector_that_dies_inside_a_tool_turn_does_not_end_it() {
  struct Case {
    bool dies;
    int status;
  };
  for (const Case& c : {Case{true, 400}, Case{true, 422}, Case{false, 400}}) {
    const bool dies = c.dies;
    Rig r({"benchtools"});
    r.p.status = c.status;
    r.boot();
    std::string madeUnder;
    r.p.answer = [&] {
      if (dies) r.p.down = {"benchtools"};
      return sp::raw(200, R"({"id":"msg_1","type":"message","role":"assistant","model":"claude-sonnet-5-5","content":[)"
                          R"({"type":"thinking","thinking":"Read it first.","signature":"c2lnbmVk"},)"
                          R"({"type":"tool_use","id":"toolu_1","name":"read_file","input":{"path":"notes.txt"}}],)"
                          R"("stop_reason":"tool_use","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})");
    };
    r.p.alsoRefuses = [&](const std::string& body) {
      const std::string now = between(body, "\"tools\":[", "\"tool_choice\"");
      if (madeUnder.empty()) madeUnder = now;
      if (!has(body, "\"tool_result\"")) return false;
      r.p.answer = [] { return sp::say("Here is the answer."); };
      return has(body, "\"signature\"") && (now != madeUnder || !dies);   // !dies: the thinking itself is refused
    };
    if (dies) {
      // A refusal of the thinking is always a 400: with another status it goes with the connectors, not alone before them.
      r.turn(c.status == 400 ? "benchtools benchtools! benchtools! -" : "benchtools benchtools! -", {gone("benchtools")});
    } else {
      r.turn("benchtools benchtools! benchtools");
    }
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(r.dev.model.last().body, "\"type\":\"tool_result\""), "the turn's tool result is kept");
    r.turn(dies ? "-" : "benchtools");
  }
}

// A refusal with another cause: asked once more without the connectors, they come back in the same turn, and nothing is said of
// them. The photo it was about goes as its line; a request that is refused whatever it holds ends as before.
void test_another_cause_costs_one_refused_request_and_no_connector() {
  {
    Rig r({"docs", "benchtools"});
    nimbus::orch::TurnImages set;
    onePhoto(set);
    r.boot();
    r.dev.photos = &set;
    r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"type\":\"image\""); };
    r.turn("docs+benchtools! -! docs+benchtools");
    r.dev.photos = nullptr;
    r.turn("docs+benchtools");
    TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
  }
  Rig r({"docs", "benchtools"});
  r.boot();
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"tools\""); };
  r.turn("docs+benchtools! -! account", {}, /*answered=*/false);
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent.back(), "Couldn't get an answer"), r.dev.sent.back().c_str());
  r.p.alsoRefuses = nullptr;
  r.turn("docs+benchtools");
}

// A try that is refused for another reason keeps what is known: the one left out stays out and is told once.
void test_a_try_refused_for_another_cause_changes_nothing() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  r.dev.ms += kHalfHour;
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"tools\""); };
  r.turn("benchtools! -! account", {}, /*answered=*/false);
  r.p.alsoRefuses = nullptr;
  r.turn("benchtools! -");
  r.turn("-");
}

// Only the owner's own chat reads of it: not a member's (which carries no connector), not a group he writes in. What was found
// there is told at his next message in his chat.
void test_only_the_owners_chat_reads_of_a_connector() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.dev.role = nimbus::orch::Role::User;
  r.boot("2002");
  r.turn("-");
  TEST_ASSERT_FALSE(has(r.dev.model.last().body, "benchtools"));
  r.dev.role = nimbus::orch::Role::Admin;
  r.boot("-100500");
  r.turn("benchtools! -");
  r.boot("2002");
  r.dev.role = nimbus::orch::Role::User;
  r.boot("2002");
  r.turn("-");
  TEST_ASSERT_FALSE(has(r.dev.model.last().body, "benchtools"));
  r.dev.role = nimbus::orch::Role::Admin;
  r.boot();
  r.turn("-", {gone("benchtools")});
  r.turn("-");
}

// The owner acts. Switched off: forgotten, nothing said. A new address or token: tried at the next message, not half an hour
// later; still dead, he reads it again; alive, he reads that it works.
void test_what_the_owner_changes_is_tried_at_the_next_message() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  r.token = "tok-new";
  r.turn("benchtools! -", {gone("benchtools")});
  r.turn("-");
  r.list[0].url = "https://moved.example.test/mcp";
  r.p.down.clear();
  r.turn("benchtools", {back("benchtools")});
  r.p.down = {"benchtools"};
  r.turn("benchtools! -", {gone("benchtools")});
  r.list[0].enabled = false;
  r.turn("-");
  TEST_ASSERT_FALSE(has(r.tools(), "left out for now"));
  r.p.down.clear();
  r.list[0].enabled = true;
  r.turn("benchtools");
}

// A token that is minted anew by itself is no change of the owner's: no try before its time.
void test_a_token_that_renews_itself_is_no_change() {
  Rig r({"benchtools"});
  r.list[0].hasOauth = true;
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  r.token = "tok-hour-two";
  r.turn("-");
}

// OpenAI says it with another status: 424 (no recorded answer: the operator's proof), or a 422. Its code sandbox is no server of
// the owner's: it stays, and a request with the sandbox alone asks nothing twice.
void test_openai_the_same_and_the_sandbox_stays() {
  for (int status : {400, 422, 424}) {
    Rig r({"benchtools"}, "openai");
    r.model = "gpt-5.6-luna";
    nimbus::orch::applyCodeSandbox(r.list, true);
    r.p.status = status;
    r.p.down = {"benchtools"};
    r.boot();
    r.turn("benchtools! -", {gone("benchtools")});
    TEST_ASSERT_TRUE(has(r.dev.model.last().body, "\"code_interpreter\""));
    TEST_ASSERT_EQUAL(1, (int)count(r.dev.model.last().body, kFact));
    r.turn("-");
  }
}
// Any other refusal is no connector's: a missing right, a gone model, a limit.
void test_a_status_that_is_no_connectors_asks_nothing_twice() {
  for (int status : {401, 403, 404, 413}) {
    Rig r({"benchtools"});
    r.p.status = status;
    r.p.down = {"benchtools"};
    r.boot();
    (void)r.dev.say("A message.");
    TEST_ASSERT_TRUE_MESSAGE(r.p.log == "benchtools!" || r.p.log == "benchtools! account", r.p.log.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", r.file.c_str(), "no connector is blamed");
  }
}

// One of OpenAI's own connectors without a sign-in is never attached, so it is never taken for the cause.
void test_a_connector_that_never_rode_is_not_blamed() {
  Rig r({"gmail", "benchtools"}, "openai");
  r.model = "gpt-5.6-luna";
  r.list[0].kind = "connector", r.list[0].url.clear(), r.list[0].connectorId = "connector_gmail", r.list[0].auth = 2;
  r.p.status = 424;
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  TEST_ASSERT_TRUE(has(r.tools().empty() ? r.dev.model.last().body : r.tools(), kFact));
}

// The owner's turn ends with the verdict open (the resend got no answer). A member's tool turn after it decides nothing: at the
// owner's next message the connector is asked for again, and only then found.
void test_an_open_verdict_is_not_settled_by_another_turn() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.p.answer = [] { return sp::httpError(500, R"({"type":"error","error":{"type":"api_error","message":"Internal server error"}})"); };
  r.boot();
  (void)r.dev.say("A message.");
  TEST_ASSERT_TRUE_MESSAGE(r.p.log.rfind("benchtools! -", 0) == 0, r.p.log.c_str());
  TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
  nimbus::orch::providerPark().clear();
  r.dev.role = nimbus::orch::Role::User;
  r.boot("2002");
  int asked = 0;
  r.p.answer = [&asked] { return asked++ ? sp::say("Here is the answer.") : sp::call("read_file", R"({"path":"notes.txt"})"); };
  r.turn("- -");
  TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
  r.dev.role = nimbus::orch::Role::Admin;
  r.boot();
  r.p.down.clear();
  r.turn("benchtools");   // it is up again: nobody was told, nothing is said
}

// With a second provider the head answers itself: a dead connector is no reason to leave it.
void test_the_head_is_not_left_for_a_dead_connector() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  r.boot();
  r.turn("benchtools! -", {gone("benchtools")});
  TEST_ASSERT_EQUAL_STRING("api.anthropic.com", r.dev.model.last().req.host.c_str());
}

// The head falls over while the verdict is open: the fall-back head carries no connector, so its answer says nothing of one.
void test_another_heads_answer_is_no_verdict() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  bool busy = true;
  r.p.answer = [&] {
    if (busy && r.dev.model.last().req.host == "api.anthropic.com")
      return sp::httpError(529, R"({"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}})");
    return sp::say("Here is the answer.");
  };
  r.boot();
  TEST_ASSERT_TRUE(r.dev.say("A message.").ok());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.dev.model.last().req.host.c_str());
  TEST_ASSERT_TRUE_MESSAGE(r.p.log.rfind("benchtools! -", 0) == 0, r.p.log.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", r.file.c_str(), "no verdict");
  busy = false;
  nimbus::orch::providerPark().clear();
  r.turn("benchtools! -", {gone("benchtools")});
}

// The line is owed until the channel took it.
void test_the_line_is_owed_until_it_was_sent() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  bool refuses = true;
  r.dev.moreDeps = [&](plain::ChatBindingDeps& d) {
    const auto send = d.sendPart;
    d.sendPart = [&refuses, send](const std::string& chat, const std::string& part) {
      return !(refuses && has(part, "The connector \"")) && send(chat, part);
    };
  };
  r.boot();
  r.turn("benchtools! -");
  r.turn("-");
  refuses = false;
  r.turn("-", {gone("benchtools")});
  r.turn("-");
}

// A routine that may use the connectors finds it dead: its report is made without it, and the owner reads the line at his next
// message.
void test_a_routine_is_not_lost_to_a_dead_connector() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  std::string heldText;
  plain::HeldStore held(plain::HeldFile{[&heldText] { return heldText; }, [&heldText](const std::string& t) {
                                          heldText = t;
                                          return true;
                                        }});
  plain::RoutineDeps rd = r.dev.binding->routineDeps(r.model);
  rd.held = &held;
  plain::RoutineFire fire;
  fire.def.id = "lp00c1";
  fire.def.name = "Morning";
  fire.def.instruction = "Say good morning.";
  fire.def.tools = {"read_file"};
  fire.grants = true;
  fire.fireAt = kEpoch0 + r.dev.ms / 1000u;
  plain::FireReport rep;
  TEST_ASSERT_TRUE(plain::runRoutine(rd, fire, rep).ok());
  TEST_ASSERT_EQUAL_STRING("benchtools! -", r.p.log.c_str());
  TEST_ASSERT_TRUE(has(r.dev.model.last().body, kFact));
  r.turn("-", {gone("benchtools")});
}

void run() {
  RUN_TEST(test_a_connector_that_cannot_be_reached_does_not_take_the_assistant_away);
  RUN_TEST(test_a_connector_left_out_is_tried_again_and_its_return_is_told_once);
  RUN_TEST(test_a_restart_changes_nothing_for_a_connector_left_out);
  RUN_TEST(test_of_several_connectors_only_the_dead_one_stays_out);
  RUN_TEST(test_two_dead_connectors_are_each_found_and_told);
  RUN_TEST(test_a_connector_that_dies_inside_a_tool_turn_does_not_end_it);
  RUN_TEST(test_another_cause_costs_one_refused_request_and_no_connector);
  RUN_TEST(test_a_try_refused_for_another_cause_changes_nothing);
  RUN_TEST(test_only_the_owners_chat_reads_of_a_connector);
  RUN_TEST(test_what_the_owner_changes_is_tried_at_the_next_message);
  RUN_TEST(test_a_token_that_renews_itself_is_no_change);
  RUN_TEST(test_openai_the_same_and_the_sandbox_stays);
  RUN_TEST(test_a_status_that_is_no_connectors_asks_nothing_twice);
  RUN_TEST(test_a_connector_that_never_rode_is_not_blamed);
  RUN_TEST(test_an_open_verdict_is_not_settled_by_another_turn);
  RUN_TEST(test_the_head_is_not_left_for_a_dead_connector);
  RUN_TEST(test_another_heads_answer_is_no_verdict);
  RUN_TEST(test_the_line_is_owed_until_it_was_sent);
  RUN_TEST(test_a_routine_is_not_lost_to_a_dead_connector);
}
}  // namespace con1
