// Lane E2-CON1 (plain/connector_watch.h): a connector whose server cannot be reached makes the provider refuse every request
// that carries it. The assistant answers all the same, without that connector; the owner reads once which one was left out and
// what he can do, and the assistant knows it too. The refusal is the board's (23 Dec 2026,
// bench/evidence/v6.3.0-board/benchA.log). Included by main.cpp.
#pragma once

namespace con1 {

constexpr uint32_t kHalfHour = plain::ConnectorWatch::kRestMs, kTwoHours = plain::ConnectorWatch::kQuietS * 1000;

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
  // Dead: its first refusal is nobody's business yet, its second one is told and starts its rest.
  void found(const std::string& carried, const std::string& name, int line = __builtin_LINE());
  std::string tools() const { return between(dev.model.last().body, "\"tools\":[", "\"tool_choice\""); }
};
std::string gone(const std::string& name) {
  return "The connector \"" + name + "\" can't be reached, so answers go on without it. It is tried again in about 30 minutes. "
         "Check it under Connected apps on the web page, or switch it off there.";
}
int naming(const std::vector<std::string>& lines, const std::string& word) {
  int n = 0;
  for (const std::string& l : lines) n += has(l, word);
  return n;
}
std::string back(const std::string& name) { return "The connector \"" + name + "\" works again."; }
void Rig::found(const std::string& carried, const std::string& name, int line) {
  turn((carried + "! -").c_str(), {}, true, line);
  turn((carried + "! -").c_str(), {gone(name)}, true, line);
}
const char kFact[] = " Connectors left out for now, because a request with them failed (server down or sign-in refused; the device "
                     "tries again): benchtools";

// One connector, its server down, no second provider: every message is answered, at two refused requests in all; the owner reads
// one line, and the assistant has the fact from the first resend on.
void test_a_connector_that_cannot_be_reached_does_not_take_the_assistant_away() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.turn("benchtools! -");
  const auto& asked = r.dev.model.requests();
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)asked.size(), "no account check, no other request");
  TEST_ASSERT_FALSE(has(asked[0].body, "left out for now"));
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(asked[1].body, kFact), "the assistant knows it in that very turn");
  r.turn("benchtools! -", {gone("benchtools")});   // asked once more at the next message: a hiccup is no outage
  TEST_ASSERT_EQUAL(4, (int)asked.size());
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
  r.found("benchtools", "benchtools");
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
  r.turn("benchtools");   // an hour after the line that it is gone: he hears of it two hours after that line
  TEST_ASSERT_FALSE(has(r.tools(), "left out for now"));
  const std::string with = r.tools();
  r.turn("benchtools");
  TEST_ASSERT_EQUAL_STRING(with.c_str(), r.tools().c_str());
  r.dev.ms += kHalfHour * 2;
  r.turn("benchtools", {back("benchtools")});
  r.turn("benchtools");
  r.p.down = {"benchtools"};
  r.turn("benchtools! -");
  r.turn("benchtools! -");   // out for good since he heard that it works: the next line says so, in its time
  r.dev.ms += kTwoHours;
  r.turn("benchtools! -", {gone("benchtools")});
}

// One that comes and goes between two lines is no news: he last heard that it is gone, and it is.
void test_what_he_heard_last_and_is_so_is_not_said_again() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  r.p.down.clear();
  r.dev.ms += kHalfHour;
  r.turn("benchtools");
  r.p.down = {"benchtools"};
  r.turn("benchtools! -");   // back a moment ago: no second chance
  r.dev.ms += kTwoHours;
  r.turn("benchtools! -");
  r.turn("-");
}

// The same after a restart: still out, not told again; its first message is a try, as nobody knows how long the device was off. The
// file is written when the state changes, not at each message or at a try that finds nothing new.
void test_a_restart_tries_at_once_and_tells_nothing_twice() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  const int saves = r.saves;
  r.restart();
  r.turn("benchtools! -");
  r.turn("-");
  r.dev.ms += kHalfHour;
  r.turn("benchtools! -");
  r.turn("-");
  TEST_ASSERT_EQUAL_MESSAGE(saves, r.saves, "nothing has changed");
  r.restart();
  r.p.down.clear();
  r.turn("benchtools");   // a restart does not shorten the two hours
  r.dev.ms += kTwoHours;
  r.restart();
  r.turn("benchtools", {back("benchtools")});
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
  r.turn("benchtools+docs");
  r.turn("benchtools+docs+wiki! benchtools+docs");
  r.dev.ms += kTwoHours;
  r.turn("benchtools+docs+wiki! benchtools+docs", {back("benchtools")});   // each has its own time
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
      r.turn(c.status == 400 ? "benchtools benchtools! benchtools! -" : "benchtools benchtools! -");
    } else {
      r.turn("benchtools benchtools! benchtools");
    }
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(r.dev.model.last().body, "\"type\":\"tool_result\""), "the turn's tool result is kept");
    if (dies) r.turn("benchtools! -", {gone("benchtools")});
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
  r.found("benchtools", "benchtools");
  r.dev.ms += kHalfHour;
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"tools\""); };
  r.turn("benchtools! -! account", {}, /*answered=*/false);
  r.p.alsoRefuses = nullptr;
  r.turn("benchtools! -");
  r.turn("-");
}

// Only the owner's own chat reads of it, in a line and in the assistant's fact: not a member's (which carries no connector), not a
// group he writes in, not a second admin's. What was found there is told at his next message in his chat.
void test_only_the_owners_chat_reads_of_a_connector() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  const auto chat = [&r](const char* id, nimbus::orch::Role role, const char* carried) {
    r.dev.role = role;
    r.boot(id);
    r.turn(carried);
    TEST_ASSERT_FALSE_MESSAGE(has(r.dev.model.last().body, "benchtools") || has(r.dev.model.last().body, "left out for now"), id);
  };
  chat("2002", nimbus::orch::Role::User, "-");
  chat("-100500", nimbus::orch::Role::Admin, "benchtools! -");
  chat("3003", nimbus::orch::Role::Admin, "benchtools! -");
  chat("2002", nimbus::orch::Role::User, "-");
  r.dev.role = nimbus::orch::Role::Admin;
  r.boot();
  r.turn("-", {gone("benchtools")});
  TEST_ASSERT_TRUE(has(r.dev.model.last().body, kFact));
  r.turn("-");
  // A member's turn when a try is due carries nothing, so it says nothing of the connector, and a refusal of it is no connector's:
  // the owner's next one is the try.
  r.dev.ms += kTwoHours;
  chat("2002", nimbus::orch::Role::User, "-");
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"tools\""); };
  r.turn("-! account", {}, /*answered=*/false);
  r.p.alsoRefuses = nullptr;
  r.dev.role = nimbus::orch::Role::Admin;
  r.boot();
  r.turn("benchtools! -");
  r.turn("-");
}
// The watch learns from requests that carried his connectors alone. A report and a marked wake-up in his chat carry none (lane
// E2-CCH2, connectorRide): refused, they blame no connector, answered they clear none, and they are no try. A wake-up of his own is
// as his message. Each of them has the fact in its request, as his own have (test_e2_cache_prefix compares the bytes).
void test_a_turn_that_carries_none_teaches_the_watch_nothing() {
  Rig r({"benchtools", "docs"});
  r.boot();
  const auto nobodys = [&r](plain::Trigger t, bool marked, const char* carried) {
    plain::ChatMessage m;
    m.trigger = t, m.outside = marked, m.text = "[device] look into it";
    r.p.log.clear();
    (void)r.dev.binding->turn(m, r.dev.out);
    TEST_ASSERT_EQUAL_STRING(carried, r.p.log.c_str());
  };
  using T = plain::Trigger;
  r.turn("benchtools+docs");
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"tools\""); };
  nobodys(T::AgentResult, false, "-! account");
  nobodys(T::Routine, true, "-!");   // (the account was asked a moment ago)
  r.p.alsoRefuses = nullptr;
  r.p.down = {"benchtools"};
  r.turn("benchtools+docs! -");
  for (const bool marked : {false, true}) {
    nobodys(marked ? T::Routine : T::AgentResult, marked, "-");
    TEST_ASSERT_TRUE_MESSAGE(has(r.dev.model.last().body, (std::string(kFact) + ", docs").c_str()), marked ? "marked" : "report");
  }
  nobodys(T::Routine, false, "benchtools! -");
  r.turn("docs");
}
// Nor that Mistral refused his key.
void test_a_refused_key_is_read_in_the_owners_chat_alone() {
  for (const char* id : {"1001", "3003", "-100500"}) {
    Rig r({"docs"});
    r.dev.reg.add("more", "More tools.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) { return nimbus::orch::ToolResult::ok("x"); });
    r.dev.moreDeps = [](plain::ChatBindingDeps& d) {
      d.connectorFacts = [] {
        plain::ConnectorFacts f;
        f.state = plain::FoundState::KeyRefused;
        return f;
      };
    };
    r.boot(id);
    r.turn("docs");
    TEST_ASSERT_EQUAL_MESSAGE(std::string(id) == "1001", has(r.tools(), "Mistral refused the key"), id);
  }
}

// The owner acts. Switched off: forgotten, nothing said. A new address or token: tried at the next message, not half an hour
// later; still dead, he reads it again; alive, he reads that it works.
void test_what_the_owner_changes_is_tried_at_the_next_message() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  r.token = "tok-new";
  r.turn("benchtools! -", {gone("benchtools")});   // he changed it and looks for the answer: no two hours
  r.turn("-");
  r.list[0].url = "https://moved.example.test/mcp";
  r.p.down.clear();
  r.turn("benchtools", {back("benchtools")});
  r.p.down = {"benchtools"};
  r.turn("benchtools! -");
  r.token = "tok-newer";
  r.turn("benchtools! -");   // three lines today: no fourth, whatever he does
  r.dev.ms += 12 * kTwoHours;
  r.turn("benchtools! -", {gone("benchtools")});
  r.list[0].enabled = false;
  r.turn("-");
  TEST_ASSERT_FALSE(has(r.tools(), "left out for now"));
  r.p.down.clear();
  r.list[0].enabled = true;
  r.turn("benchtools");
}

// Review J2-3: his last word of it is true in the end, though a line about his change could not go out: three were read that day, or
// another admin's message found it still dead.
void test_works_again_is_not_lost_behind_his_change() {
  for (const bool full : {true, false}) {
    Rig r({"benchtools"});
    r.p.down = {"benchtools"};
    r.boot();
    r.found("benchtools", "benchtools");
    if (full) {
      for (const char* t : {"tok-2", "tok-3"}) r.token = t, r.turn("benchtools! -", {gone("benchtools")});
      r.token = "tok-4";
      r.turn("benchtools! -");
    } else {
      r.token = "tok-2";
      r.dev.role = nimbus::orch::Role::Admin;
      r.boot("3003");
      r.turn("benchtools! -");
      r.boot();
    }
    r.token = "tok-good";
    r.p.down.clear();
    if (full) r.turn("benchtools"), r.dev.ms += 12 * kTwoHours;
    r.turn("benchtools", {back("benchtools")});
  }
}
// One he repaired is the first to be tried, and nobody says that it is dead before that.
void test_the_one_he_changed_is_tried_first() {
  Rig r({"alpha", "wiki"});
  r.p.down = {"alpha", "wiki"};
  r.boot();
  r.turn("alpha+wiki! -");
  r.turn("alpha! -", {gone("alpha")});
  r.turn("wiki! -", {gone("wiki")});
  r.dev.ms += kTwoHours;
  r.list[1].url = "https://moved.example.test/mcp";
  r.p.down = {"alpha"};
  r.turn("wiki", {back("wiki")});
  r.turn("alpha+wiki! wiki");
}

// A token that is minted anew by itself is no change of the owner's: no try before its time.
void test_a_token_that_renews_itself_is_no_change() {
  Rig r({"benchtools"});
  r.list[0].hasOauth = true;
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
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
    r.found("benchtools", "benchtools");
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
  r.found("benchtools", "benchtools");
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
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", r.file.c_str(), "answered with it: nothing is wrong");
}

// With a second provider the head answers itself: a dead connector is no reason to leave it.
void test_the_head_is_not_left_for_a_dead_connector() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  r.boot();
  r.found("benchtools", "benchtools");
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
  r.found("benchtools", "benchtools");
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
  r.turn("benchtools! -", {gone("benchtools")});
  r.turn("-");
}

// ---- the review of 668ae4f36 (analysis-2026-12-21/review-con1.md) -----------------------------------------------------

// D1: a dead connector and a photo the provider refuses, in one message. Each is found: the photo goes as its line, the connector is
// out, the message is answered, and so are the next ones.
void test_a_refused_photo_beside_a_dead_connector_hides_neither() {
  Rig r({"benchtools"});
  nimbus::orch::TurnImages set;
  onePhoto(set);
  r.p.down = {"benchtools"};
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"type\":\"image\""); };
  r.boot();
  r.dev.photos = &set;
  r.turn("benchtools! -! benchtools! -");
  r.dev.photos = nullptr, r.dev.stored = &set;
  r.turn("benchtools! -", {gone("benchtools")});
  for (int i = 0; i < 8; ++i) r.dev.ms += 5 * 60000 / 2, r.turn("-");
}
// A photo the provider refuses after a tool round, with a connector that works: it is back in the request that is answered.
void test_a_photo_refused_inside_a_turn_costs_no_connector() {
  Rig r({"docs"});
  nimbus::orch::TurnImages set;
  onePhoto(set);
  bool tool = true;
  r.p.answer = [&tool] {
    const bool now = tool;
    tool = false;
    return now ? sp::call("read_file", R"({"path":"notes.txt"})") : sp::say("Here is the answer.");
  };
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"type\":\"image\"") && has(body, "\"tool_result\""); };
  r.boot();
  r.dev.photos = &set;
  r.turn("docs docs! -! docs");
  TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
}
// ... and the other way round: refused photos in view do not keep a connector out that works again.
void test_photos_in_view_that_are_refused_do_not_keep_a_connector_out() {
  Rig r({"benchtools"});
  nimbus::orch::TurnImages set;
  for (int i = 0; i < 2; ++i) onePhoto(set);
  set.items[1].ref = "fedcba9876543210";
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  r.p.down.clear();
  r.p.alsoRefuses = [](const std::string& body) { return has(body, "\"type\":\"image\""); };
  r.dev.photos = &set;
  r.turn("-! -");   // no connector rides: the photos go as their lines
  r.dev.photos = nullptr, r.dev.stored = &set;
  r.dev.ms += kTwoHours;
  r.p.log.clear();
  TEST_ASSERT_TRUE(r.dev.say("A message.").ok());
  TEST_ASSERT_TRUE_MESSAGE(r.p.log.size() >= 10 && r.p.log.compare(r.p.log.size() - 10, 10, "benchtools") == 0, r.p.log.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent.back(), "works again"), r.dev.sent.back().c_str());
}

// D2 to D5, the watch over time. One message every five minutes; `down(i)`: who is dead at message i. What it costs and what the
// owner gets: how often the tools changed (each time the conversation is written to the cache anew), the messages a connector
// rode in, the refused requests, his lines.
struct Hours {
  int changes = 0, refused = 0, lines = 0, most = 0;
  std::map<std::string, int> rode, told;     // told: his lines of that one
  std::map<std::string, int> later;          // rode, from the third message on
  std::vector<uint32_t> at;                  // when they came (ms), of `flappy`
  std::string say() const {
    std::string out = std::to_string(changes) + " changes, " + std::to_string(refused) + " refused (at most " + std::to_string(most) + " a message), " +
                      std::to_string(lines) + " lines";
    for (const auto& r : later) out += ", " + r.first + " in " + std::to_string(r.second);
    return out;
  }
};
Hours over(Rig& r, int messages, uint32_t stepMs, const std::function<std::vector<std::string>(int)>& down) {
  Hours h;
  std::string before;
  for (int i = 0; i < messages; ++i) {
    r.p.down = down(i);
    r.p.log.clear();
    const size_t sent = r.dev.sent.size();
    TEST_ASSERT_TRUE(r.dev.say("A message.").ok());
    TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent.at(sent), "Here is the answer."), (std::to_string(i) + ": " + r.p.log).c_str());
    h.lines += (int)(r.dev.sent.size() - sent) - 1;
    for (size_t l = sent + 1; l < r.dev.sent.size(); ++l)
      for (const std::string& n : r.p.names)
        if (has(r.dev.sent[l], "\"" + n + "\"")) ++h.told[n], n == "flappy" ? h.at.push_back(r.dev.ms) : void();
    const int refused = (int)count(r.p.log, "!");
    h.refused += refused, h.most = std::max(h.most, refused);
    h.changes += !before.empty() && before != r.tools();
    before = r.tools();
    for (const std::string& n : r.p.names) {
      const bool in = r.p.carries(r.dev.model.last().body, n);
      h.rode[n] += in, h.later[n] += in && i >= 2;
    }
    r.dev.ms += stepMs;
  }
  return h;
}
void test_over_three_hours_the_tools_change_seldom() {
  struct Case {
    std::vector<std::string> names;
    int every;   // `flappy` fails at one message in so many, by a fixed drawing
  };
  Hours worst;
  int docs = 36;
  for (const Case& c : {Case{{"docs", "flappy"}, 2}, Case{{"docs", "flappy"}, 3}, Case{{"docs", "flappy"}, 10}, Case{{"flappy"}, 3},
                        Case{{"dead", "docs", "flappy"}, 3}, Case{{"docs", "flappy", "dead"}, 5}, Case{{"flappy", "docs", "wiki", "dead"}, 3}})
    for (uint32_t seed = 1; seed <= 12; ++seed) {
      Rig r(c.names);
      r.boot();
      uint32_t x = seed * 2654435761u;
      const Hours h = over(r, 36, 5 * 60000, [&](int) {
        std::vector<std::string> down;
        x = x * 1664525u + 1013904223u;
        if ((x >> 16) % (uint32_t)c.every == 0) down.push_back("flappy");
        if (std::find(c.names.begin(), c.names.end(), "dead") != c.names.end()) down.push_back("dead");
        return down;
      });
      const std::string what = std::to_string(c.names.size()) + " connectors, one in " + std::to_string(c.every) + ", drawing " + std::to_string(seed) + ": " + h.say();
      if (std::getenv("CON_FIGURES")) std::printf("CON %s\n", what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(h.changes <= 12, what.c_str());     // 35 before
      TEST_ASSERT_TRUE_MESSAGE(h.most <= 3, what.c_str());         // (at worst 5: the one on trial, three alone, all)
      TEST_ASSERT_TRUE_MESSAGE(h.told.count("flappy") ? h.told.at("flappy") <= 2 : true, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(c.names.size() > 2, h.told.count("dead") ? h.told.at("dead") : 0, what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)h.told.count("docs"), what.c_str());   // nothing was ever wrong with it
      worst.changes = std::max(worst.changes, h.changes), worst.refused = std::max(worst.refused, h.refused);
      worst.lines = std::max(worst.lines, h.lines), worst.most = std::max(worst.most, h.most);
      if (h.rode.count("docs")) docs = std::min(docs, h.rode.at("docs"));
    }
  if (std::getenv("CON_FIGURES")) std::printf("CON worst: %s, docs in at least %d\n", worst.say().c_str(), docs);
  TEST_ASSERT_TRUE_MESSAGE(docs >= 30, std::to_string(docs).c_str());   // the healthy one rides on
}
// Reviews J2-1, J2-2: the same for an owner who writes once an hour, over two days, so that every rest is over at each message.
// Wherever the dead one or the one that comes and goes stands in the list, a healthy one rides in nine of ten messages from the
// third on. One drawing alone may miss five of the 46: four until all are back after the first outage, and one more.
void test_one_message_an_hour_keeps_the_healthy_ones() {
  struct Case {
    std::vector<std::string> names;
    int every;
  };
  constexpr int kDrawings = 3, kFromThird = 46;
  for (const Case& c : {Case{{"flappy"}, 3}, Case{{"dead"}, 3}, Case{{"dead", "docs"}, 3}, Case{{"docs", "dead"}, 3}, Case{{"flappy", "docs"}, 2},
                        Case{{"docs", "flappy"}, 3}, Case{{"dead", "docs", "wiki", "mail"}, 3}, Case{{"flappy", "docs", "wiki", "mail"}, 2},
                        Case{{"flappy", "docs", "wiki", "mail"}, 3}, Case{{"docs", "flappy", "wiki", "mail"}, 3}, Case{{"docs", "wiki", "flappy", "mail"}, 5},
                        Case{{"docs", "wiki", "mail", "flappy"}, 10}, Case{{"dead", "docs", "flappy", "wiki"}, 3}, Case{{"docs", "flappy", "wiki", "dead"}, 5}}) {
    std::map<std::string, int> rode;
    for (uint32_t seed = 1; seed <= kDrawings; ++seed) {
      Rig r(c.names);
      r.boot();
      uint32_t x = seed * 2654435761u;
      const Hours h = over(r, 48, 60 * 60000, [&](int) {
        x = x * 1664525u + 1013904223u;
        return (x >> 16) % (uint32_t)c.every ? std::vector<std::string>{"dead"} : std::vector<std::string>{"flappy", "dead"};
      });
      std::string what = "one in " + std::to_string(c.every) + ", drawing " + std::to_string(seed) + ":";
      for (const std::string& n : c.names) what += " " + n;
      what += ": " + h.say();
      if (std::getenv("CON_FIGURES")) std::printf("CON hourly %s\n", what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(h.most <= 4, what.c_str());   // of four in use each may be left out alone
      for (const auto& t : h.told) TEST_ASSERT_TRUE_MESSAGE((t.first == "dead" && t.second == 1) || (t.first == "flappy" && t.second <= 6), what.c_str());
      for (const std::string& n : c.names) {
        if (n == "flappy" || n == "dead") continue;
        rode[n] += h.later.at(n);
        TEST_ASSERT_TRUE_MESSAGE(h.later.at(n) >= kFromThird - 5, (n + ", " + what).c_str());
      }
    }
    for (const auto& n : rode) TEST_ASSERT_TRUE_MESSAGE(n.second * 10 >= kDrawings * kFromThird * 9, (n.first + " of " + std::to_string(c.names.size())).c_str());
  }
}
// J2-1, the device switched on for one message at a time: every start makes each of them due, and the dead one is the first.
void test_a_restart_before_each_message_brings_the_healthy_ones_back() {
  Rig r({"dead", "docs", "wiki"});
  r.p.down = {"dead"};
  r.boot();
  r.turn("dead+docs+wiki! -");
  r.restart();
  r.turn("dead! -", {gone("dead")});
  r.restart();
  r.turn("docs");
  r.restart();
  r.turn("docs+wiki");
  r.restart();
  r.turn("dead+docs+wiki! docs+wiki");
}
// Over three days: two lines of one connector stand two hours apart, and no four of them in one day.
void test_over_days_a_connector_that_comes_and_goes_is_seldom_news() {
  for (uint32_t seed = 1; seed <= 4; ++seed) {
    Rig r({"docs", "flappy"});
    r.boot();
    uint32_t x = seed * 2654435761u;
    const Hours h = over(r, 216, 20 * 60000, [&x](int) {
      x = x * 1664525u + 1013904223u;
      return (x >> 16) % 2 ? std::vector<std::string>{} : std::vector<std::string>{"flappy"};
    });
    TEST_ASSERT_TRUE_MESSAGE(h.at.size() >= 3, h.say().c_str());
    for (size_t i = 1; i < h.at.size(); ++i) TEST_ASSERT_TRUE(h.at[i] - h.at[i - 1] >= kTwoHours);
    for (size_t i = 3; i < h.at.size(); ++i) TEST_ASSERT_TRUE(h.at[i] - h.at[i - 3] >= 12 * kTwoHours);
    TEST_ASSERT_TRUE_MESSAGE(h.at.size() >= 6, h.say().c_str());   // and three again after a day of silence
  }
}
// D4: a server that sleeps and is woken by the first call is used from the second message on, and nobody is told of an outage.
void test_a_server_that_wakes_at_the_first_call_is_used() {
  Rig r({"benchtools"});
  r.boot();
  const Hours h = over(r, 40, 5 * 60000, [](int i) { return i ? std::vector<std::string>{} : std::vector<std::string>{"benchtools"}; });
  TEST_ASSERT_EQUAL_MESSAGE(39, h.rode.at("benchtools"), h.say().c_str());
  TEST_ASSERT_EQUAL_MESSAGE(0, h.lines, h.say().c_str());
}
// D3: one that works again is tried after its own half hour, whatever another one does meanwhile.
void test_each_connector_rests_its_own_time() {
  Rig r({"alpha", "flappy", "wiki"});
  r.boot();
  const Hours h = over(r, 60, 3 * 60000, [](int i) {
    if (i < 3) return std::vector<std::string>{"alpha"};
    return i % 3 ? std::vector<std::string>{} : std::vector<std::string>{"flappy"};
  });
  TEST_ASSERT_TRUE_MESSAGE(h.rode.at("alpha") >= 45, h.say().c_str());
  TEST_ASSERT_TRUE_MESSAGE(h.rode.at("wiki") >= 50, h.say().c_str());
}
// D5: a device switched off and on between short uses tries at each start.
void test_short_sessions_still_find_it_again() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  r.p.down.clear();
  r.restart();
  r.turn("benchtools");
  r.dev.ms += kTwoHours;
  r.turn("benchtools", {back("benchtools")});
}
// D2, J2-2: in trouble again within a day, the one at fault is looked for in that same message, the latest in trouble first, at most
// three alone, and a fourth when it is the last. Then all go, as at the first time; those cleared are tried before the others, so
// that the next search begins with the others.
void test_a_second_outage_is_searched_in_the_same_message() {
  Rig r({"a", "b", "c", "d", "e", "f"});
  r.boot();
  r.p.down = {"d"};
  r.turn("a+b+c+d+e+f! -");
  r.p.down.clear();
  for (const char* t : {"a", "a+b", "a+b+c", "a+b+c+d", "a+b+c+d+e", "a+b+c+d+e+f"}) r.dev.ms += 60000, r.turn(t);
  r.p.down = {"d"};   // f came back last, then e, then d
  r.turn("a+b+c+d+e+f! a+b+c+d+e! a+b+c+d+f! a+b+c+e+f", {gone("d")});
  r.turn("a+b+c+e+f");
  r.p.down = {"a", "d"};   // a came back first: it is not among the three of five
  r.turn("a+b+c+e+f! a+b+c+e! a+b+c+f! a+b+e+f! -");
  for (const char* t : {"c", "c+e", "c+e+f"}) r.dev.ms += 60000, r.turn(t);
  r.turn("a+c+e+f! c+e+f", {gone("a")});
  r.dev.ms += 60000;
  r.turn("b+c+e+f");
  r.p.down = {"a", "c", "d"};   // of four in use each one, the first one back at last
  r.turn("b+c+e+f! c+e+f! b+c+e! b+c+f! b+e+f", {gone("c")});
}

// The fresh reader's random runs in a small form: servers that die and come back, messages from a minute to four hours apart, and
// in each mode one thing more. Every message is answered (over() holds it), at six refused requests at the most, and no line comes
// too soon. Then an hour of calm: the healthy ones are in use, the dead one is told, and his last line of each is true.
struct RandomRun {
  enum Mode { kPlain, kRestarts, kHisChanges, kOthers, kClockGoes, kClockJumps, kModes };
  Rig r;
  const int mode;
  uint32_t x;
  std::string what;
  std::map<std::string, std::vector<uint32_t>> lines;   // when he read one of it
  std::map<std::string, std::string> last;
  std::map<std::string, uint32_t> changed;
  std::vector<std::string> dead;

  RandomRun(const std::vector<std::string>& names, int run)
      : r(names), mode(run % kModes), x((uint32_t)(run * 16 + (int)names.size()) * 2654435761u),
        what(std::to_string(names.size()) + " connectors, run " + std::to_string(run) + ", ") {
    r.boot();
  }
  uint32_t draw(size_t of) { return ((x = x * 1664525u + 1013904223u) >> 16) % (uint32_t)of; }
  void servers() {   // each one's state holds for some messages; every other one only blinks
    for (size_t i = 0; i < r.p.names.size(); ++i) {
      const auto at = std::find(dead.begin(), dead.end(), r.p.names[i]);
      if (at == dead.end() ? draw(6) : draw(i % 2 ? 2 : 6)) continue;
      if (at == dead.end()) dead.push_back(r.p.names[i]);
      else dead.erase(at);
    }
  }
  void clockAt(uint32_t add, bool set = true) {
    r.dev.platform.nowEpoch = [this, add, set] { return set ? kEpoch0 + add + r.dev.ms / 1000u : 0; };
  }
  void happens() {
    nimbus::orch::ConnectorInfo& one = r.list[draw(r.list.size())];
    if (mode == kClockGoes) return clockAt(0, draw(2));
    if (draw(4)) return;
    if (mode == kRestarts) r.restart();
    if (mode == kHisChanges) one.url += "x", changed[one.name] = r.dev.ms;
    if (mode == kOthers) one.enabled = !one.enabled;
    if (mode == kClockJumps) clockAt(draw(6) * 86400);
  }
  void message() {
    const size_t sent = r.dev.sent.size();
    const Hours h = over(r, 1, 0, [this](int) { return dead; });
    TEST_ASSERT_TRUE_MESSAGE(h.most <= 6, (what + r.p.log).c_str());
    for (size_t l = sent + 1; l < r.dev.sent.size(); ++l)
      for (const std::string& c : r.p.names)
        if (has(r.dev.sent[l], "\"" + c + "\"")) lines[c].push_back(r.dev.ms), last[c] = r.dev.sent[l];
  }
  void calm(const std::vector<std::string>& down) {
    dead = down;
    for (auto& c : r.list) c.enabled = true;
    if (mode >= kClockGoes) clockAt(9 * 86400);
    for (int i = 0; i < 12; ++i) r.dev.ms += 5 * 60000, message();
    for (const std::string& c : r.p.names)
      TEST_ASSERT_EQUAL_MESSAGE(!isDead(c), r.p.carries(r.dev.model.last().body, c), (what + c + ": " + r.p.log).c_str());
    r.dev.ms += 25 * 3600000;
    message();   // what was held back for the day's sake
  }
  bool isDead(const std::string& c) const { return std::find(dead.begin(), dead.end(), c) != dead.end(); }
  void judge(const std::string& c) {
    if (isDead(c) || mode != kOthers)   // (one he switched off himself is forgotten: no "works again")
      TEST_ASSERT_EQUAL_MESSAGE(isDead(c), has(last[c], "can't be reached"), (what + c + ": " + last[c]).c_str());
    if (mode >= kClockGoes) return;
    const std::vector<uint32_t>& at = lines[c];
    for (size_t i = 1; i < at.size(); ++i)
      TEST_ASSERT_TRUE_MESSAGE(at[i] - at[i - 1] >= kTwoHours || (changed.count(c) && changed[c] > at[i - 1]), (what + c + ", too soon").c_str());
    for (size_t i = 3; i < at.size(); ++i) TEST_ASSERT_TRUE_MESSAGE(at[i] - at[i - 3] >= 12 * kTwoHours, (what + c + ", four in a day").c_str());
  }
};
void test_random_runs_end_well() {
  const std::vector<std::string> six = {"ann", "bob", "cat", "dan", "eve", "fay"};
  for (const int n : {1, 2, 4, 6})
    for (int run = 0; run < 2 * RandomRun::kModes; ++run) {
      RandomRun t({six.begin(), six.begin() + n}, run);
      for (int i = 0; i < 30; ++i) {
        t.r.dev.ms += (const uint32_t[]){1, 5, 31, 60, 240}[t.draw(5)] * 60000;
        t.servers();
        t.happens();
        t.message();
      }
      t.calm(run / RandomRun::kModes ? std::vector<std::string>{six[(size_t)n / 2]} : std::vector<std::string>{});
      for (const std::string& c : t.r.p.names) t.judge(c);
    }
}

// D7: a card the wire leaves off is never the cause: one no Claude request holds, and Gmail with a sign-in that failed.
void test_a_card_that_is_not_on_the_wire_is_not_blamed() {
  for (const bool openai : {false, true}) {
    Rig r({"gh"}, openai ? "openai" : "anthropic");
    if (openai) r.model = "gpt-5.6-luna", r.list[0].connectorId = "connector_gmail", r.list[0].auth = 0;
    else r.list[0].prov = "any", r.token = "tok-gh";
    r.list[0].kind = "connector", r.list[0].url.clear();
    int asked = 0;
    r.p.alsoRefuses = [&asked](const std::string& body) { return has(body, "\"tools\"") && !asked++; };   // a passing 400
    r.boot();
    (void)r.dev.say("A message.");
    TEST_ASSERT_EQUAL_STRING("-! account", r.p.log.c_str());
    TEST_ASSERT_EQUAL_STRING("", r.file.c_str());
    TEST_ASSERT_EQUAL(0, naming(r.dev.sent, "\"gh\""));
  }
}
// D8, D11: the fact names only what this head would carry.
void test_another_providers_connector_is_not_named() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  r.boot();
  r.found("benchtools", "benchtools");
  r.dev.provider = "openai", r.model = "gpt-5.6-luna";
  r.boot();
  r.turn("-");
  TEST_ASSERT_FALSE(has(r.dev.model.last().body, "left out for now"));
  r.dev.provider = "anthropic", r.model = "claude-sonnet-5-5";
  r.boot();
  r.turn("-");
  TEST_ASSERT_TRUE(has(r.dev.model.last().body, kFact));
}
// D12: a name the assistant's list cannot hold has a word in its place; a long one is cut between two letters for the owner.
void test_a_name_survives_as_it_can() {
  Rig r({"benchtools"});
  const std::string hebrew = "\xd7\x9b\xd7\x9c\xd7\x99\xd7\x9d", longOne = std::string(63, 'x') + "\xc3\xa9tude";
  for (const std::string& name : {hebrew, longOne}) {
    r.p.names = r.p.down = {name};
    r.list[0].name = name;
    r.boot();
    r.turn((name + "! -").c_str());
    TEST_ASSERT_TRUE(has(r.dev.model.last().body, name == hebrew ? "tries again): one without a readable name\"" : "tries again): xxx"));
    r.turn((name + "! -").c_str(), {gone(name == hebrew ? hebrew : std::string(63, 'x'))});
  }
}
// D14: a host that sends nothing more in this turn (the daemon after its pause line) keeps the line for the next one.
void test_a_line_waits_for_a_turn_that_can_carry_it() {
  Rig r({"benchtools"});
  r.p.down = {"benchtools"};
  plain::connectorWatch.hold = true;
  r.boot();
  r.turn("benchtools! -");
  r.turn("benchtools! -");
  r.turn("-");
  plain::connectorWatch.hold = false;
  r.turn("-", {gone("benchtools")});
}

// Lane E2-ASK2 (PC-0882): a server whose tool list the device has not read is in no request, and the assistant reads why. Once
// it is read, the server rides with the tools that only read, and the line is gone. Nobody is sent a line about it.
void test_a_server_whose_tools_are_not_known_is_left_out_and_named() {
  using Tools = nimbus::orch::ConnectorInfo::Tools;
  Rig r({"mail", "tasks"});
  for (auto& c : r.list) c.tools = Tools::NotHeld;
  r.list[0].tools = Tools::Held, r.list[0].readers = {"find"};
  r.boot();
  r.turn("mail");
  const char kLine[] = " Connectors left out, because the device could not read their tool list yet: tasks\"";
  TEST_ASSERT_EQUAL(1, (int)count(r.tools(), kLine));
  TEST_ASSERT_TRUE(has(r.tools(), R"("configs":{"find":{"enabled":true}})"));
  r.list[1].tools = Tools::Held, r.list[1].readers = {"list"};
  r.turn("mail+tasks");
  TEST_ASSERT_FALSE(has(r.tools(), "could not read their tool list"));
}

void run() {
  RUN_TEST(test_a_refused_photo_beside_a_dead_connector_hides_neither);
  RUN_TEST(test_a_photo_refused_inside_a_turn_costs_no_connector);
  RUN_TEST(test_photos_in_view_that_are_refused_do_not_keep_a_connector_out);
  RUN_TEST(test_over_three_hours_the_tools_change_seldom);
  RUN_TEST(test_one_message_an_hour_keeps_the_healthy_ones);
  RUN_TEST(test_a_restart_before_each_message_brings_the_healthy_ones_back);
  RUN_TEST(test_over_days_a_connector_that_comes_and_goes_is_seldom_news);
  RUN_TEST(test_what_he_heard_last_and_is_so_is_not_said_again);
  RUN_TEST(test_a_server_that_wakes_at_the_first_call_is_used);
  RUN_TEST(test_each_connector_rests_its_own_time);
  RUN_TEST(test_short_sessions_still_find_it_again);
  RUN_TEST(test_a_second_outage_is_searched_in_the_same_message);
  RUN_TEST(test_random_runs_end_well);
  RUN_TEST(test_a_card_that_is_not_on_the_wire_is_not_blamed);
  RUN_TEST(test_another_providers_connector_is_not_named);
  RUN_TEST(test_a_name_survives_as_it_can);
  RUN_TEST(test_a_line_waits_for_a_turn_that_can_carry_it);
  RUN_TEST(test_a_connector_that_cannot_be_reached_does_not_take_the_assistant_away);
  RUN_TEST(test_a_connector_left_out_is_tried_again_and_its_return_is_told_once);
  RUN_TEST(test_a_restart_tries_at_once_and_tells_nothing_twice);
  RUN_TEST(test_of_several_connectors_only_the_dead_one_stays_out);
  RUN_TEST(test_two_dead_connectors_are_each_found_and_told);
  RUN_TEST(test_a_connector_that_dies_inside_a_tool_turn_does_not_end_it);
  RUN_TEST(test_another_cause_costs_one_refused_request_and_no_connector);
  RUN_TEST(test_a_try_refused_for_another_cause_changes_nothing);
  RUN_TEST(test_only_the_owners_chat_reads_of_a_connector);
  RUN_TEST(test_a_turn_that_carries_none_teaches_the_watch_nothing);
  RUN_TEST(test_a_refused_key_is_read_in_the_owners_chat_alone);
  RUN_TEST(test_what_the_owner_changes_is_tried_at_the_next_message);
  RUN_TEST(test_works_again_is_not_lost_behind_his_change);
  RUN_TEST(test_the_one_he_changed_is_tried_first);
  RUN_TEST(test_a_token_that_renews_itself_is_no_change);
  RUN_TEST(test_openai_the_same_and_the_sandbox_stays);
  RUN_TEST(test_a_status_that_is_no_connectors_asks_nothing_twice);
  RUN_TEST(test_a_connector_that_never_rode_is_not_blamed);
  RUN_TEST(test_an_open_verdict_is_not_settled_by_another_turn);
  RUN_TEST(test_the_head_is_not_left_for_a_dead_connector);
  RUN_TEST(test_another_heads_answer_is_no_verdict);
  RUN_TEST(test_the_line_is_owed_until_it_was_sent);
  RUN_TEST(test_a_routine_is_not_lost_to_a_dead_connector);
  RUN_TEST(test_a_server_whose_tools_are_not_known_is_left_out_and_named);
}
}  // namespace con1
