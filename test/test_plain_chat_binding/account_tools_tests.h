// Lane E2-SML2: what a tool answers about the owner's accounts (a key, a credit, a cap) is read in his chats alone. Every
// marked source, by its product handler where the host can run it, x every kind of chat x called directly and through
// `more` x the turn itself, the next one and one after a restart: in a chat that is not his no request, no sent line, no
// kept line and no stored byte holds the owner's words, his log names the true cause and the chat, and in his chats the
// text is what it was. Included by main.cpp after account_lines_tests.h.
#pragma once

namespace account_lines {

struct Source {
  const char* name;
  const char* tool;
  const char* args;
  std::function<void(Device&)> add;   // no plain pointer: gcc 14 crashes on a member `void (*)(Device&)` here
  const char* secret;   // a part of the owner's text, never seen elsewhere
  const char* others;   // what another chat's assistant reads
};

nimbus::orch::ToolRegistry& innerReg(const agent::websearch::WebSearchToolDeps& d) {
  static nimbus::orch::ToolRegistry inner;
  inner = nimbus::orch::ToolRegistry();
  agent::websearch::registerWebSearchTool(inner, d);
  return inner;
}
// web_search as src/agent/tools_plain.cpp binds it: the shared handler on a registry of its own.
void addSearch(Device& dev, const agent::websearch::WebSearchToolDeps& d) {
  nimbus::orch::ToolRegistry* inner = &innerReg(d);
  dev.reg.add("web_search", "Search the web.", [inner](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
    return inner->dispatch("web.search", a, who);
  }, R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"]})");
}
void addVoice(Device& dev, const char* why, size_t parts, bool account = true) {
  static std::string s_why;
  static size_t s_parts;
  static bool s_account;
  s_why = why, s_parts = parts, s_account = account;
  agent::plainsend::SendDeps d;
  d.inTurn = [] { return true; };
  d.target = [](const std::string&, const nimbus::orch::Principal&, bool) { return std::string("2002"); };
  d.turnChat = [] { return std::string("2002"); };
  d.voiceOn = [] { return true; };
  d.speakerMuted = [] { return false; };
  d.screen = [](const std::string&, std::string&) { return true; };
  d.sendVoice = [](const std::string&, const std::string&) {
    agent::plainsend::VoiceSent v;
    v.why = s_why, v.notesSent = s_parts, v.account = s_account;
    return v;
  };
  TEST_ASSERT_TRUE(agent::plainsend::registerSendTools(dev.reg, d));
}

void addRefusedPicture(Device& d) { addPicture(d, true); }
bool closedGate() { return false; }
void addClosedPicture(Device& d) {
  addPicture(d, true);
  d.reg.setGate("image_generate", closedGate, "no image provider - set an OpenAI key", nimbus::orch::kToolCodeAccount);
}
bool overBudget() { return true; }
void addBudgetSearch(Device& d) {
  agent::websearch::WebSearchToolDeps w;
  w.overBudget = overBudget;
  addSearch(d, w);
}
agent::websearch::Result refusedSearch(const std::string&, int) {
  agent::websearch::Result r;
  r.err = "HTTP 432: your plan ALDER is used up, please upgrade";
  return r;
}
void addRefusedSearch(Device& d) {
  agent::websearch::WebSearchToolDeps w;
  w.search = refusedSearch;
  addSearch(d, w);
}
std::vector<std::string> anthropicAlone() { return {"anthropic"}; }
void addModels(Device& d) {
  nimbus::orch::ModelsToolHandlers h;
  h.keyedProviders = anthropicAlone;
  nimbus::orch::registerModelsTool(d.reg, h);
}
void addFailedVoice(Device& d) { addVoice(d, "text-to-speech failed: OpenAI is out of credit", 0); }
void addCutVoice(Device& d) { addVoice(d, "text-to-speech failed: OpenAI is out of credit", 1); }
// src/agent/memory_subsystem.cpp systemHealth over the product's own Providers row.
nimbus::orch::ToolResult health(ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
  namespace orch = nimbus::orch;
  orch::HealthRow wifi;
  wifi.key = "wifi", wifi.label = "Wi-Fi", wifi.state = "ok", wifi.detail = "connected";
  orch::ProviderPark park;
  park.park("openai", orch::PaidSeam::Chat, 0, orch::ParkKind::Billing, 402, 1);
  std::vector<orch::HealthRow> rows(1, wifi);
  const std::string others = orch::healthRowsText(rows);
  rows.push_back(orch::providersRow(park, 1));
  return orch::ToolResult::okAccount(orch::healthRowsText(rows), others);
}
void addHealth(Device& d) { d.reg.add("system.health", "Health.", health, "{\"type\":\"object\"}"); }

const Source kSources[] = {
    {"a picture, the key refused", "image_generate", "{\"prompt\":\"a cat\"}", addRefusedPicture, "its key was refused",
     "tool unavailable: image_generate"},
    {"a picture, no key (the closed gate)", "image_generate", "{\"prompt\":\"a cat\"}", addClosedPicture, "set an OpenAI key",
     "tool unavailable: image_generate"},
    {"a search, the monthly budget", "web_search", "{\"query\":\"trains\"}", addBudgetSearch,
     "Tavily monthly call budget reached", "tool unavailable: web_search"},
    {"a search, the service's own words", "web_search", "{\"query\":\"trains\"}", addRefusedSearch,
     "your plan ALDER is used up", "tool unavailable: web_search"},
    {"the model list of a service with no key", "models.list", "{\"provider\":\"openai\"}", addModels,
     "has no API key on this device", "tool unavailable: models.list"},
    {"a voice note", "send", "{\"kind\":\"voice\",\"text\":\"hello\"}", addFailedVoice, "OpenAI is out of credit",
     "voice note not delivered"},
    {"a voice note cut after its first part", "send", "{\"kind\":\"voice\",\"text\":\"hello\"}", addCutVoice,
     "OpenAI is out of credit", "voice note not delivered; parts delivered first: 1"},
    {"the device's health", "system.health", "{}", addHealth, "OpenAI is out of credit", "Wi-Fi | ok | connected"},
};
std::vector<std::string>* s_accountLog = nullptr;
void keepLog(const char* line) {
  if (s_accountLog && std::strncmp(line, "account: ", 9) == 0) s_accountLog->push_back(line);
}

struct Logged {
  std::vector<std::string> lines;
  agent::hlog::Sink before = agent::hlog::sinkRef();
  Logged() {
    s_accountLog = &lines;
    agent::hlog::setSink(keepLog);
  }
  ~Logged() {
    agent::hlog::setSink(before);
    s_accountLog = nullptr;
  }
};

void aSource(const Source& s, const Kind& k, bool routed) {
  const std::string what = std::string(s.name) + (routed ? ", through more, " : ", ") + k.name;
  clearAll();
  Logged log;
  Device dev;
  nimbus::orch::registerMore(dev.reg);
  s.add(dev);
  bootAs(dev, k, what.c_str());
  // What the newest request shows of the result: the whole of it in the turn, then it or its stub (a closed turn's).
  const auto reads = [&](const char* when, bool now) {
    const std::string& body = dev.model.last().body;
    if (now) TEST_ASSERT_EQUAL_MESSAGE(k.owners, has(body, s.secret), (what + when).c_str());
    if (now && !k.owners) TEST_ASSERT_TRUE_MESSAGE(has(body, s.others), (what + when).c_str());
    if (!k.owners) TEST_ASSERT_FALSE_MESSAGE(has(body, s.secret), (what + when).c_str());
  };
  dev.model.push(routed ? sp::call("more", std::string(R"({"name":")") + s.tool + R"(","args":)" + s.args + "}")
                        : sp::call(s.tool, s.args));
  dev.model.push(sp::say("Done with it."));
  TEST_ASSERT_TRUE_MESSAGE(dev.say("please do it").ok(), what.c_str());
  reads(", in the turn", true);
  dev.model.push(sp::say("As I said."));
  TEST_ASSERT_TRUE_MESSAGE(dev.say("why?").ok(), what.c_str());
  reads(", the next turn", false);
  dev.binding.release();   // a restart
  dev.ms += 30000;
  bootAs(dev, k, what.c_str());
  dev.model.push(sp::say("As I said."));
  TEST_ASSERT_TRUE_MESSAGE(dev.say("and now?").ok(), what.c_str());
  reads(", after a restart", false);
  // Nothing anywhere holds the owner's words: every request, everything sent and kept, every stored byte.
  if (!k.owners) {
    for (const sp::Recorded& r : dev.model.requests()) TEST_ASSERT_FALSE_MESSAGE(has(r.body, s.secret), what.c_str());
    for (const auto& kv : dev.card.files) TEST_ASSERT_FALSE_MESSAGE(has(kv.second, s.secret), (what + " in " + kv.first).c_str());
    for (const std::string& l : dev.sent) TEST_ASSERT_FALSE_MESSAGE(has(l, s.secret), what.c_str());
    for (const std::string& l : dev.recorded) TEST_ASSERT_FALSE_MESSAGE(has(l, s.secret), what.c_str());
  }
  // His log: the true cause and the chat, once for the one text replaced; nothing where nothing was.
  TEST_ASSERT_EQUAL_MESSAGE(k.owners ? 0 : 1, (int)log.lines.size(), what.c_str());
  if (!k.owners) TEST_ASSERT_EQUAL_MESSAGE(0, (int)log.lines[0].find("account: not said in chat " + std::string(k.chat) + ": "), log.lines[0].c_str());
}

static void test_sml2_no_other_chat_reads_the_owners_account_in_a_tool_result() {
  for (const Source& s : kSources)
    for (const Kind& k : kKinds)
      for (const bool routed : {false, true}) {
        // speech is never behind more; a call through it to `send` is allowed all the same
        aSource(s, k, routed);
      }
  clearAll();
}

// A reason that is not the account's is one a guest can do something about: every chat's assistant reads it whole, and
// nothing goes to the log. A start whose words the job engine chose for this chat is not changed, and not logged, twice.
void addLongVoice(Device& d) {
  addVoice(d, "the text is 3,000 characters, over the 2,400-character limit for one voice reply", 0, false);
}
agent::websearch::Result silentSearch(const std::string&, int) {
  agent::websearch::Result r;
  r.err = "network: timed out after 20 s";
  r.noAnswer = true;
  return r;
}
void addSilentSearch(Device& d) {
  agent::websearch::WebSearchToolDeps w;
  w.search = silentSearch;
  addSearch(d, w);
}
nimbus::orch::ToolResult fullQueue(ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
  const std::string text = "not started: - 'scan' did not start: the spawn queue is full (8 waiting)";
  return nimbus::orch::ToolResult::failAccount(text, text);   // plain_agents.cpp notStarted
}
void addFullQueue(Device& d) { d.reg.add("agent_start", "Start.", fullQueue, "{\"type\":\"object\"}"); }
static void test_sml2_a_reason_that_is_not_the_accounts_is_read_in_every_chat() {
  const Source kPlain[] = {
      {"a text over the voice limit", "send", "{\"kind\":\"voice\",\"text\":\"hello\"}", addLongVoice, "over the 2,400-character limit", ""},
      {"a search with no answer", "web_search", "{\"query\":\"trains\"}", addSilentSearch, "network: timed out after 20 s", ""},
      {"a full queue", "agent_start", "{}", addFullQueue, "the spawn queue is full (8 waiting)", ""},
  };
  for (const Source& s : kPlain)
    for (const Kind& k : kKinds) {
      const std::string what = std::string(s.name) + ", " + k.name;
      clearAll();
      Logged log;
      Device dev;
      nimbus::orch::registerMore(dev.reg);
      s.add(dev);
      bootAs(dev, k, what.c_str());
      dev.model.push(sp::call(s.tool, s.args));
      dev.model.push(sp::say("Done with it."));
      TEST_ASSERT_TRUE_MESSAGE(dev.say("please do it").ok(), what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, s.secret), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)log.lines.size(), what.c_str());
    }
  clearAll();
}

// A tool the turn itself answers (search, view) passes the same place; its cause goes to the log whole up to the line's
// own length, and a result with no mark is never touched, whatever its words.
static void test_sml2_the_turns_own_tools_pass_the_same_filter() {
  for (const Kind& k : kKinds)
    for (const bool marked : {true, false}) {
      const std::string what = std::string(k.name) + (marked ? ", marked" : ", not marked");
      clearAll();
      Logged log;
      Device dev;
      dev.turnToolHook = [marked](const plain::ToolCall& c, const plain::TurnCtx&, plain::ToolOutput& o) {
        if (c.name != "search") return false;
        o.id = c.id, o.name = c.name;
        o.text = "Found 1 memories (keyword match, embeddings unavailable: openai out of credit)";
        o.others = "Found 1 memories (keyword match, embeddings unavailable: unavailable)";
        o.account = marked;
        return true;
      };
      dev.reg.add("search", "Search.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {   // the hook answers
        return nimbus::orch::ToolResult::fail("not here");
      }, R"({"type":"object","properties":{"query":{"type":"string"},"scope":{"type":"string"}}})");
      bootAs(dev, k, what.c_str());
      dev.model.push(sp::call("search", R"({"query":"boat","scope":"memories"})"));
      dev.model.push(sp::say("Pier 9."));
      TEST_ASSERT_TRUE_MESSAGE(dev.say("where is it?").ok(), what.c_str());
      const bool whole = k.owners || !marked;
      TEST_ASSERT_EQUAL_MESSAGE(whole, has(dev.model.last().body, "openai out of credit"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(!whole, has(dev.model.last().body, "embeddings unavailable: unavailable"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(whole ? 0 : 1, (int)log.lines.size(), what.c_str());
      if (!whole) TEST_ASSERT_TRUE_MESSAGE(has(log.lines[0], "openai out of credit"), log.lines[0].c_str());
    }
  clearAll();
}

// The member's form of every refusal: one sentence, one reference, no HTTP status; the owner's log has the true line.
static void test_sml2_a_members_refusal_has_one_reference_for_every_cause() {
  struct Cause {
    const char* name;
    sp::Step answer;
  };
  const Cause kCauses[] = {
      {"a dead key", sp::httpError(401, kKeyBody)},
      {"no credit", sp::httpError(402, kCreditBody)},
      {"a refused key or model", sp::httpError(403, kKeyBody)},
      {"a refused account", sp::httpError(400, hostileBody("invalid_request_error"))},
      {"a model no longer offered", sp::httpError(404, R"({"type":"error","error":{"type":"not_found_error","message":"model: claude-haiku-5-5"}})")},
  };
  for (const Cause& c : kCauses) {
    clearAll();
    Logged log;
    Device dev;
    bootAs(dev, kKinds[4], c.name);
    dev.model.respondWith([&c](const sp::Recorded&, size_t) { return c.answer; });
    (void)dev.say("hello");
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)dev.sent.size(), c.name);
    const std::string& line = dev.sent[0];
    TEST_ASSERT_TRUE_MESSAGE(line.size() > 10 && line.compare(line.size() - 10, 10, " (ref A08)") == 0, line.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)log.lines.size(), c.name);
    TEST_ASSERT_TRUE_MESSAGE(has(log.lines[0], "account: not said in chat 2002: Couldn't "), log.lines[0].c_str());
  }
  clearAll();
}
}  // namespace account_lines
