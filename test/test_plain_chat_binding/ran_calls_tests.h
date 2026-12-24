// Lane E2-MCT1: a connector call the provider ran inside its answer (Claude: mcp_tool_use and mcp_tool_result; OpenAI:
// mcp_call) stays in the conversation: every later request shows the call, its arguments and its result as the device's own
// tools' are shown. The answers have the shape of those of 23 Dec 2026 (the program's lanes/E2-MCT1/evidence). Included by
// main.cpp.
#pragma once

namespace mct1 {

namespace tr = plain::texts::tool_results;
const char kSecret[] = "WIKI-SAYS-41 the reconciler";

std::string use(const std::string& id, const std::string& q) {
  return R"({"type":"mcp_tool_use","id":")" + id + R"(","name":"search","server_name":"docs","input":{"q":")" + q + R"("}})";
}
std::string res(const std::string& id, const std::string& text, bool bad = false) {
  std::string s;
  for (char c : text) s += c == '"' || c == '\\' ? std::string("\\") + c : c == 1 ? std::string("\\u0001") : std::string(1, c);
  return R"({"type":"mcp_tool_result","tool_use_id":")" + id + R"(","is_error":)" + (bad ? "true" : "false") +
         R"(,"content":[{"type":"text","text":")" + s + R"("}]})";
}
std::string said(const std::string& t) { return R"({"type":"text","text":")" + t + R"("})"; }
std::string device(const std::string& id = "toolu_d1") {
  return R"({"type":"tool_use","id":")" + id + R"(","name":"note","input":{"op":"set","key":"pin1","value":"x"}})";
}
sp::Step claude(const std::vector<std::string>& blocks, const char* stop = "end_turn") {
  std::string all;
  for (const std::string& b : blocks) all += (all.empty() ? "" : ",") + b;
  return sp::raw(200, R"({"id":"msg_m1","type":"message","role":"assistant","model":"claude-haiku-5-5","content":[)" + all +
                          R"(],"stop_reason":")" + stop + R"(","stop_sequence":null,"usage":{"input_tokens":20,"output_tokens":9}})");
}
std::string ocall(const std::string& id, const std::string& rest) {
  return R"({"type":"mcp_call","id":")" + id + R"(","server_label":"github","name":"search","arguments":"{\"q\":\"pin\"}",)" + rest + "}";
}
std::string omsg(const std::string& t) {
  return R"({"type":"message","id":"m1","role":"assistant","content":[{"type":"output_text","text":")" + t + R"("}]})";
}
sp::Step openai(const std::vector<std::string>& items, bool whole = true) {
  std::string all;
  for (const std::string& b : items) all += (all.empty() ? "" : ",") + b;
  const std::string status = whole ? R"("completed")" : R"("incomplete","incomplete_details":{"reason":"max_output_tokens"})";
  return sp::raw(200, R"({"object":"response","id":"resp_m1","model":"gpt-5.6-luna","status":)" + status + R"(,"output":[)" + all +
                          R"(],"usage":{"input_tokens":20,"output_tokens":9,"input_tokens_details":{"cached_tokens":0}}})");
}

// The owner's device with his connectors, the note tool and the history tools.
struct Rig {
  Device dev;
  int notes = 0;
  std::vector<std::string> shelf;
  std::unique_ptr<plain::HistoryTools> hist;

  explicit Rig(const std::string& provider = "anthropic") {
    dev.provider = provider;
    dev.connectors = ownerConnectors;
    dev.reg.add("note", "Keep a note.", [this](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
      ++notes;
      return nimbus::orch::ToolResult::ok("set pin1");
    }, R"({"type":"object","properties":{"op":{"type":"string"},"key":{"type":"string"},"value":{"type":"string"}},"required":["op","key"]})");
    dev.railPending = [this](const plain::TurnCtx&, const plain::ToolCall& c) {
      shelf.push_back(c.name);
      return plain::Status::success();
    };
    plain::HistoryDeps hd;
    hd.files = &dev.files;
    hd.connectorShown = [](const std::string& p, const plain::TurnCtx& t) {
      return plain::connectorAnswerShown(p, t, [](const std::string&) { return true; });   // his switch is on
    };
    hist.reset(new plain::HistoryTools(hd));
    hist->registerInto(dev.reg);
    dev.moreDeps = [this](plain::ChatBindingDeps& d) {
      d.outside = [](const std::string& tool) { return tool == "web_search"; };   // as the device's table has it
      d.turnTool = [this](const plain::ToolCall& c, const plain::TurnCtx& t, plain::ToolOutput& o) { return hist->answer(c, t, o); };
    };
  }
  static const char* modelOf(const std::string& p) {
    return p == "openai" ? "gpt-5.6-luna" : p == "mistral" ? "mistral-large-4-0" : "claude-haiku-5-5";
  }
  void boot() { TEST_ASSERT_TRUE_MESSAGE(dev.boot(modelOf(dev.provider)).ok(), dev.provider.c_str()); }
  // The unit starts anew, on this provider's head.
  void again(const std::string& provider) {
    dev.binding.reset();
    dev.provider = provider;
    boot();
  }
  // One message; the bodies its requests carried.
  std::vector<std::string> say(const std::string& text) {
    const size_t from = dev.model.requests().size();
    TEST_ASSERT_TRUE_MESSAGE(dev.say(text).ok(), text.c_str());
    std::vector<std::string> out;
    for (size_t i = from; i < dev.model.requests().size(); ++i) out.push_back(dev.model.requests()[i].body);
    return out;
  }
  // The conversation's file on the card, once a connector call stands in it.
  std::string log() const {
    for (const auto& f : dev.card.files)
      if (has(f.second, "\"mcptoolu_1\"") && !has(f.first, ".txb")) return f.first;
    TEST_FAIL_MESSAGE("no connector call on the card");
    return "";
  }
  std::string next(const std::string& text = "And now?") {
    dev.model.push(sp::say("Well."));
    return say(text)[0];
  }
};

// The body from its messages on (the frozen parts ahead of them name the owner's connectors), without the cache marks.
std::string talk(const std::string& body) {
  const size_t a = body.find("\"messages\":"), b = body.find("\"input\":[");
  std::string t = body.substr(std::min(a, b));
  for (const std::string mark : {R"(,"cache_control":{"type":"ephemeral"})", R"(,"prompt_cache_breakpoint":{"mode":"explicit"})"})
    for (size_t at = t.find(mark); at != std::string::npos; at = t.find(mark)) t.erase(at, mark.size());
  return t;
}
void inOrder(const std::string& body, const std::vector<std::string>& parts) {
  size_t at = 0;
  for (const std::string& p : parts) {
    const size_t n = body.find(p, at);
    TEST_ASSERT_TRUE_MESSAGE(n != std::string::npos, (p + "\n  not in its place in\n" + body.substr(0, 6000)).c_str());
    at = n + p.size();
  }
}

// The call, its arguments and its result, in their place between the texts: whole while the turn is open, then as the
// stub of a tool's outside result. The reply goes out once, as it was said.
void test_mct1_a_connector_call_stays_in_the_conversation_on_both_wires() {
  for (const std::string p : {"anthropic", "openai"}) {
    Rig r(p);
    r.boot();
    const std::string tool = p == "anthropic" ? "docs__search" : "github__search";
    r.dev.model.push(p == "anthropic" ? claude({said("Looking. "), use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Found it.")})
                                      : openai({omsg("Looking. "), ocall("mcp_1", R"("status":"completed","error":null,"output":"WIKI-SAYS-41 the reconciler")"), omsg("Found it.")}));
    r.say("look it up");
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.dev.sent.size(), p.c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent[0], "Looking. \nFound it."), r.dev.sent[0].c_str());
    const std::string t = talk(r.next());
    inOrder(t, {"look it up", "Looking. ", tool, "pin", "[stub removed from this history after you read it in full and replied: " + tool,
                "outside content; view id=r", "Found it.", "And now?"});
    TEST_ASSERT_FALSE_MESSAGE(has(t, "WIKI-SAYS-41"), "a closed turn's outside result is its stub");
    r.again(p);   // a restart: the same bytes
    const std::string after = talk(r.next("Again."));
    const size_t old = t.find("Found it.");
    TEST_ASSERT_EQUAL_STRING(t.substr(0, old).c_str(), after.substr(0, old).c_str());
  }
}

// Beside a device call the result stands whole in the turn's next request, and the turn holds outside content, as before.
void test_mct1_the_open_turn_shows_the_result_whole() {
  for (const std::string p : {"anthropic", "openai"}) {
    Rig r(p);
    r.boot();
    const std::string call = R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"note","arguments":"{\"op\":\"set\",\"key\":\"pin1\"}"})";
    r.dev.model.push(p == "anthropic" ? claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), device()}, "tool_use")
                                      : openai({ocall("mcp_1", R"("error":null,"output":"WIKI-SAYS-41 the reconciler")"), call}));
    r.dev.model.push(sp::say("Done."));
    const std::vector<std::string> b = r.say("look it up");
    TEST_ASSERT_EQUAL(2, (int)b.size());
    inOrder(talk(b[1]), {"look it up", "__search", "[outside content", kSecret, "[end outside content]", "\"note\""});
    TEST_ASSERT_EQUAL_MESSAGE(0, r.notes, "the note waits for the owner");
    TEST_ASSERT_EQUAL(1, (int)r.shelf.size());
    r.dev.model.push(p == "anthropic" ? claude({device("toolu_d2")}, "tool_use") : openai({call}));
    r.dev.model.push(sp::say("Kept."));
    r.say("keep it");   // his next order: no rail, as before
    TEST_ASSERT_EQUAL(1, r.notes);
  }
}

// Claude's calls come as call, call, result, result: each keeps its own; a failed one stays failed.
void test_mct1_two_calls_keep_their_own_results_and_a_failure_stays_one() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "one"), use("mcptoolu_2", "two"), res("mcptoolu_1", "FIRST"), res("mcptoolu_2", "no such page", true), device()}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string t = talk(r.say("look twice")[1]);
  inOrder(t, {R"("id":"mcptoolu_1")", "\"one\"", R"("tool_use_id":"mcptoolu_1")", "FIRST", R"("id":"mcptoolu_2")", "\"two\"",
              R"("tool_use_id":"mcptoolu_2")", "no such page", "\"note\""});
  const size_t bad = t.find(R"("tool_use_id":"mcptoolu_2")");
  TEST_ASSERT_TRUE_MESSAGE(has(t.substr(bad, t.find("\"note\"", bad) - bad), R"("is_error":true)"), t.c_str());
  const std::string later = talk(r.next());
  inOrder(later, {"docs__search", " outside content; view id=r", "docs__search", " failed, outside content; view id=r"});
}

// Two calls under one id, which no request may carry: both run, both results stay with their calls, in order, and every later
// request names each by an id of its own, the same one each time.
void test_mct1_two_calls_of_one_id_keep_both_results() {
  for (const std::string p : {"anthropic", "openai"}) {
    Rig r(p);
    r.boot();
    const auto one = [](const char* said) { return ocall("mcp_1", R"("error":null,"output":")" + std::string(said) + "\""); };
    r.dev.model.push(p == "anthropic" ? claude({use("mcptoolu_1", "one"), use("mcptoolu_1", "two"), res("mcptoolu_1", "FIRST"), res("mcptoolu_1", "SECOND"), device()}, "tool_use")
                                      : openai({one("FIRST"), one("SECOND"), R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"note","arguments":"{\"op\":\"set\",\"key\":\"pin1\"}"})"}));
    r.dev.model.push(sp::say("Done."));
    const std::string t = talk(r.say("look twice").at(1));
    inOrder(t, {"__search", "FIRST", "__search", "SECOND", "\"note\""});
    const std::string key = p == "anthropic" ? "\"id\":\"mcptoolu_1" : "\"type\":\"function_call\",\"call_id\":\"mcp_1";
    const std::string answers = p == "anthropic" ? "\"tool_use_id\":\"mcptoolu_1" : "\"type\":\"function_call_output\",\"call_id\":\"mcp_1";
    const auto ids = [](const std::string& body, const std::string& before) {
      std::vector<std::string> out;
      for (size_t at = body.find(before); at != std::string::npos; at = body.find(before, at + 1))
        out.push_back(body.substr(at + before.size(), body.find('"', at + before.size()) - at - before.size()));
      return out;
    };
    const std::vector<std::string> calls = ids(t, key);
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)calls.size(), t.c_str());
    TEST_ASSERT_TRUE_MESSAGE(calls[0] != calls[1], t.c_str());
    TEST_ASSERT_TRUE_MESSAGE(ids(t, answers) == calls, t.c_str());
    TEST_ASSERT_TRUE(ids(talk(r.next()), key) == calls);
  }
}

// He looks back at an answer and gives an order in the same message. An answer the provider's connector helped with is no
// outside content, as before its result was stored: the order runs. One after our own web tool is, and the order waits. So it
// does where the connector's result itself was opened. By view and by search; the device brings the first back by itself too.
void test_mct1_a_look_back_at_an_answer_holds_no_order_the_connector_did_not() {
  Rig r;
  r.dev.reg.add("web_search", "Search the web.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
    return nimbus::orch::ToolResult::ok("PAGE-SAYS the violins");
  }, R"({"type":"object","properties":{"query":{"type":"string"}}})");
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("It is about tulips.")}));
  r.say("look it up");
  r.dev.model.push(sp::call("web_search", R"({"query":"x"})"));
  r.dev.model.push(sp::say("It is about violas."));
  r.say("look on the web");
  const std::string log = r.dev.card.files[r.log()];
  const auto idOf = [&log](const std::string& words) {   // the stored item that holds them
    const size_t at = log.rfind("\"q\":", log.find(words)) + 4;
    return "r" + log.substr(at, log.find(',', at) - at);
  };
  struct Look {
    const char* what;
    std::string tool, args;
    bool waits;
  };
  const size_t result = log.find("\"mcptoolu_1\"", log.find("\"mcptoolu_1\"") + 1), q = log.rfind("\"q\":", result) + 4;
  const std::string resultId = "r" + log.substr(q, log.find(',', q) - q);
  for (const Look& k : {Look{"view, the connector's answer", "view", "{\"id\":\"" + idOf("about tulips") + "\"}", false},
                        Look{"search, the connector's answer", "search", R"({"query":"tulips"})", false},
                        Look{"view, the web tool's answer", "view", "{\"id\":\"" + idOf("about violas") + "\"}", true},
                        Look{"search, the web tool's answer", "search", R"({"query":"violas"})", true},
                        Look{"view, the connector's result", "view", "{\"id\":\"" + resultId + "\"}", true},
                        Look{"search, the connector's result", "search", R"({"query":"reconciler"})", true}}) {
    const int notes = r.notes, shelf = (int)r.shelf.size();
    r.dev.model.push(sp::call(k.tool, k.args));
    r.dev.model.push(claude({device("toolu_" + std::to_string(notes) + "_" + std::to_string(shelf))}, "tool_use"));
    r.dev.model.push(sp::say("Good."));
    const std::string t = talk(r.say("look back and keep it").at(1));
    const std::string shown = t.substr(t.rfind("tool_result"));
    TEST_ASSERT_EQUAL_MESSAGE(k.waits, has(shown, "outside content"), (std::string(k.what) + ": " + shown).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(notes + !k.waits, r.notes, k.what);
    TEST_ASSERT_EQUAL_MESSAGE(shelf + k.waits, (int)r.shelf.size(), k.what);
  }
  for (int i = 0; i < 40; ++i) r.next("line " + std::to_string(i) + " " + std::string(1500, (char)('a' + i % 26)));
  r.dev.model.push(sp::say("+F The person looks things up."));
  TEST_ASSERT_TRUE(r.dev.binding->compactNow().ok());
  const std::string asked = talk(r.next("what about the tulips?"));
  TEST_ASSERT_TRUE_MESSAGE(has(asked, tr::kRecallOpen) && has(asked, "It is about tulips."), asked.substr(asked.size() - 2000).c_str());
}

// Lane E2-SML5 (integration review I1): after a summary the person's own older line comes back when he asks for it, also with 30
// connector results of 20 KB behind it: the recall uses none of them, so none is read against its 512 KB and none takes a place.
void test_sml5_his_own_line_comes_back_past_connector_results() {
  Rig r;
  r.boot();
  int looks = 0, asked = 0;
  r.dev.model.respondWith([&](const sp::Recorded& q, size_t) {
    if (!has(q.body, "\"tools\"")) return sp::say("+F The person looks things up.");
    if (++asked <= 7 || looks == 30) return sp::say("Well.");
    std::vector<std::string> blocks;
    for (int i = 0; i < 3; ++i) {
      const std::string id = "mcptoolu_" + std::to_string(++looks);
      blocks.push_back(use(id, "pin")), blocks.push_back(res(id, std::string(20000, 'w')));
    }
    blocks.push_back(said("Looked."));
    return claude(blocks);
  });
  for (int i = 0; i < 6; ++i) r.say("small talk " + std::to_string(i));   // the summary repeats the first message by itself
  r.say("My violin is kept at the Pemberton depot, unit 14, code word heron.");
  for (int i = 0; i < 50; ++i) r.say("line " + std::to_string(i) + " " + std::string(1500, (char)('a' + i % 26)));
  TEST_ASSERT_EQUAL(30, looks);
  TEST_ASSERT_TRUE(r.dev.binding->compactNow().ok());
  const std::string body = r.say("Where is the violin, at Pemberton?").back();
  TEST_ASSERT_TRUE_MESSAGE(has(body, tr::kRecallOpen) && has(body, "code word heron"), body.substr(body.size() - 1500).c_str());
}

// Another provider's model never reads the result, in the conversation, by view or by search, and the owner's switch does not
// open it; back on its own provider the bytes are the old ones and view shows it.
void test_mct1_another_providers_model_never_reads_the_result() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({said("Looking. "), use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Found it.")}));
  r.say("look it up");
  const std::string first = talk(r.next());
  const std::string idText = first.substr(first.find("view id=r") + 9);
  const std::string id = "r" + idText.substr(0, idText.find_first_not_of("0123456789"));
  const auto ask = [&](const std::string& p) {
    r.again(p);
    r.dev.model.push(sp::call("view", "{\"id\":\"" + id + "\"}"));
    r.dev.model.push(sp::call("search", R"({"query":"WIKI-SAYS-41"})"));
    r.dev.model.push(sp::say("Well."));
    return r.say("look at it again");
  };
  for (const std::string p : {"openai", "mistral"}) {
    const std::vector<std::string> b = ask(p);
    TEST_ASSERT_EQUAL(3, (int)b.size());
    for (const std::string& body : b) TEST_ASSERT_FALSE_MESSAGE(has(body, "WIKI-SAYS-41 the"), p.c_str());
    inOrder(talk(b[0]), {"docs__search", "[stub removed from this history", "Found it."});
    TEST_ASSERT_TRUE_MESSAGE(has(b[1], tr::kRanElsewhere), talk(b[1]).c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(b[2], std::string(tr::kSrcConnHeld) + tr::kRanElsewhere + "]"), "search says it");
    TEST_ASSERT_FALSE_MESSAGE(has(b[2], tr::kConnConsent), "no switch opens it");
  }
  // The call's own words are in every model's request: view shows them there too.
  r.dev.model.push(sp::call("view", "{\"id\":\"r" + std::to_string(std::stoul(id.substr(1)) - 1) + "\"}"));
  r.dev.model.push(sp::say("Well."));
  const std::string call = talk(r.say("what did you ask?").at(1));
  TEST_ASSERT_TRUE_MESSAGE(has(call.substr(call.rfind("what did you ask?")), R"({\"q\":\"pin\"})"), call.substr(call.rfind("what did you ask?")).c_str());
  TEST_ASSERT_FALSE_MESSAGE(has(call.substr(call.rfind("what did you ask?")), tr::kRanElsewhere), "only the result is held back");
  const std::vector<std::string> b = ask("anthropic");
  const std::string head = first.substr(0, first.find("Found it."));
  TEST_ASSERT_EQUAL_STRING(head.c_str(), talk(b[0]).substr(0, head.size()).c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(b[1], kSecret), "view shows it to its own provider");
  // What view and search showed there is the connector's too: OpenAI reads neither.
  r.again("openai");
  TEST_ASSERT_FALSE(has(r.next(), "WIKI-SAYS-41 the"));
}

// The summary is asked of another provider's small model: it reads that outside content was read, as
// after a tool of the device's, and the conversation goes on.
void test_mct1_a_summary_at_another_provider_reads_no_result() {
  Rig r;
  r.dev.rungs = {{"openai", "gpt-5.6-luna"}};
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Found it.")}));
  r.say("look it up");
  for (int i = 0; i < 8; ++i) r.next("Message " + std::to_string(i) + " about the garden.");
  r.dev.model.push(sp::say("+F The person talks about the garden."));
  TEST_ASSERT_TRUE(r.dev.binding->compactNow().ok());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.dev.model.last().req.host.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.model.last().body, "[outside content read]"), r.dev.model.last().body.c_str());
  TEST_ASSERT_FALSE(has(r.dev.model.last().body, "WIKI-SAYS-41"));
  TEST_ASSERT_TRUE(has(r.next(), "talks about the garden"));
}

// The turn is not bound to its head: when Claude fails after the call, the fall-back answers, without the result.
void test_mct1_the_turn_still_fails_over_and_the_fallback_reads_the_stub() {
  Rig r;
  r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  r.boot();
  int asked = 0;
  r.dev.model.respondWith([&asked](const sp::Recorded& q, size_t) {
    if (q.req.host == "api.openai.com") return sp::say("From the fall-back.");
    return asked++ ? sp::httpError(500) : claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), device()}, "tool_use");
  });
  const std::vector<std::string> b = r.say("look it up");
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.dev.model.last().req.host.c_str());
  inOrder(talk(b.back()), {"docs__search", "[stub removed from this history", "\"note\""});
  TEST_ASSERT_FALSE(has(b.back(), "WIKI-SAYS-41"));
  // The same once `view` has shown Claude the result: that answer is a stub for the fall-back too.
  const std::string t = talk(b.back()), after = t.substr(t.find("view id=r") + 8);
  const std::string id = after.substr(0, after.find(' '));
  bool viewed = false;
  r.dev.model.respondWith([&](const sp::Recorded& m, size_t) {
    if (m.req.host == "api.openai.com") return sp::say("From the fall-back again.");
    if (viewed) return sp::httpError(500);
    viewed = true;
    return sp::call("view", "{\"id\":\"" + id + "\"}");
  });
  const std::vector<std::string> c = r.say("show it again");
  TEST_ASSERT_EQUAL_STRING("api.openai.com", r.dev.model.last().req.host.c_str());
  bool claudeRead = false;
  for (const std::string& body : c) claudeRead = claudeRead || has(body, kSecret);
  TEST_ASSERT_TRUE_MESSAGE(claudeRead, id.c_str());
  TEST_ASSERT_FALSE(has(c.back(), "WIKI-SAYS-41"));
}

// Signed thinking goes back once and in its place: Claude's stands ahead of the first connector call; on OpenAI a reasoning
// item follows the call it came after.
void test_mct1_thinking_keeps_its_place_beside_the_calls() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({R"({"type":"thinking","thinking":"Hm.","signature":"c2lnbmVk"})", use("mcptoolu_1", "one"), res("mcptoolu_1", "FIRST"),
                           use("mcptoolu_2", "two"), res("mcptoolu_2", "SECOND"), device()}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string t = talk(r.say("look twice").at(1));
  inOrder(t, {"c2lnbmVk", "\"mcptoolu_1\"", "FIRST", "\"mcptoolu_2\"", "SECOND", "\"note\""});
  TEST_ASSERT_EQUAL(1, (int)count(t, "c2lnbmVk"));

  Rig o("openai");
  o.boot();
  o.dev.model.push(openai({ocall("mcp_1", R"("error":null,"output":"FIRST")"),
                           R"({"type":"reasoning","id":"rs_1","summary":[],"encrypted_content":"ZW5jcnlwdGVk"})",
                           R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"note","arguments":"{\"op\":\"set\",\"key\":\"pin1\"}"})"}));
  o.dev.model.push(sp::say("Done."));
  const std::string u = talk(o.say("look it up").at(1));
  inOrder(u, {"FIRST", "ZW5jcnlwdGVk", "\"note\""});
  TEST_ASSERT_EQUAL(1, (int)count(u, "ZW5jcnlwdGVk"));
}

// A connector call beside a device call waits at the provider (its page on mixed turns): it did not run, and says so. The
// device call runs as always, and nothing came from outside. Paused, the turn goes on by itself.
void test_mct1_a_call_that_waits_did_not_run() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "pin"), device(), device("toolu_d2")}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::vector<std::string> b = r.say("look it up and keep it");
  inOrder(talk(b[1]), {R"("id":"mcptoolu_1")", tr::kRanNotRun, R"("id":"toolu_d1")", R"("id":"toolu_d2")", R"("tool_use_id":"toolu_d1")",
                       "set pin1", R"("tool_use_id":"toolu_d2")", "set pin1"});
  TEST_ASSERT_EQUAL(2, r.notes);
  TEST_ASSERT_EQUAL(0, (int)r.shelf.size());
  TEST_ASSERT_TRUE_MESSAGE(has(r.next(), tr::kRanNotRun), "our own line stays");
  // The model calls it again by that name, as a tool of ours: told what it is, and nothing came from outside.
  r.dev.model.push(claude({use("mcptoolu_9", "pin"), device("toolu_d3")}, "tool_use"));
  r.dev.model.push(claude({R"({"type":"tool_use","id":"toolu_o1","name":"docs__search","input":{"q":"pin"}})", device("toolu_d4")}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string t = talk(r.say("look it up and keep it").at(2));
  TEST_ASSERT_TRUE_MESSAGE(has(t.substr(t.rfind("toolu_o1")), tr::kRanNoTool), t.c_str());
  TEST_ASSERT_EQUAL(4, r.notes);
  TEST_ASSERT_EQUAL(0, (int)r.shelf.size());

  Rig q;
  q.boot();
  q.dev.model.push(claude({said("One moment. "), use("mcptoolu_1", "pin")}, "pause_turn"));
  q.dev.model.push(claude({use("mcptoolu_2", "pin"), res("mcptoolu_2", kSecret), said("Found it.")}));
  const std::vector<std::string> c = q.say("look it up");
  TEST_ASSERT_EQUAL(2, (int)c.size());
  inOrder(talk(c[1]), {"One moment. ", R"("id":"mcptoolu_1")", tr::kRanNotRun});
  TEST_ASSERT_EQUAL(1, (int)q.dev.sent.size());
  TEST_ASSERT_TRUE(has(q.dev.sent[0], "Found it."));
}

uint32_t roomOf(const std::string& body) { return (uint32_t)std::strtoul(body.c_str() + body.find("\"max_tokens\":") + 13, nullptr, 10); }
const char kThinking[] = R"({"type":"thinking","thinking":"Hm.","signature":"c2lnbmVk"})";

// Cut after connector calls ran: the same model goes on from them with more room, once a turn, so he gets the whole answer. A
// device call of the cut answer is not run; the call that was open has an unknown outcome. Cut again, he gets what there is.
void test_mct1_a_cut_answer_keeps_the_calls_it_ran() {
  for (bool twice : {false, true}) {
    Rig r;
    r.boot();
    r.dev.model.push(claude({said("Half"), use("mcptoolu_1", "one"), res("mcptoolu_1", kSecret), use("mcptoolu_2", "two")}, "max_tokens"));
    r.dev.model.push(twice ? claude({said("Half again"), use("mcptoolu_3", "three"), res("mcptoolu_3", "3")}, "max_tokens") : claude({said("All of it.")}));
    const std::vector<std::string> b = r.say("look it up");
    TEST_ASSERT_EQUAL(2, (int)b.size());
    inOrder(talk(b[1]), {"Half", R"("id":"mcptoolu_1")", kSecret, R"("id":"mcptoolu_2")", tr::kRanUnanswered});
    TEST_ASSERT_TRUE_MESSAGE(roomOf(b[1]) > roomOf(b[0]), "the cut retry's larger limit");
    TEST_ASSERT_EQUAL(twice ? 2 : 1, (int)r.dev.sent.size());   // the cut line behind a cut reply
    TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent[0], twice ? "Half again" : "All of it."), r.dev.sent[0].c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)count(r.dev.card.files[r.log()], "change:outside"), "the turn's end says that it holds outside content");
    inOrder(talk(r.next()), {R"("id":"mcptoolu_1")", "[stub removed", R"("id":"mcptoolu_2")", tr::kRanUnanswered, twice ? "Half again" : "All of it."});
  }
  Rig r;   // the later answer was made with the calls in front of it: its signed thinking stays
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "one"), res("mcptoolu_1", kSecret), device()}, "max_tokens"));
  r.dev.model.push(claude({kThinking, device("toolu_d2")}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::vector<std::string> b = r.say("look it up");
  inOrder(talk(b.at(2)), {R"("id":"mcptoolu_1")", kSecret, R"("id":"toolu_d1")", tr::kNotRunCut, "c2lnbmVk", R"("id":"toolu_d2")"});
  TEST_ASSERT_EQUAL_MESSAGE(1, r.notes + (int)r.shelf.size(), "the note is made once, not from the cut answer");
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.dev.sent.size(), r.dev.sent.back().c_str());
  TEST_ASSERT_EQUAL_MESSAGE(roomOf(b[0]), roomOf(b[2]), "the larger limit is that one round's");
}

// The same with another provider open: nobody is asked without the calls. Cut again, no other model takes it; when the second
// request fails, the other one reads the call and its stub; with none open he gets the words so far, as before.
enum class Then { CutAgain, Refused, NoMemory };
void cutAndThen(Then then, bool open, const std::string& what) {
  const sp::Step cut = claude({said("Half. "), use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("And")}, "max_tokens");
  Rig r;
  if (open) r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  r.boot();
  bool first = true;
  r.dev.model.respondWith([&](const sp::Recorded& q, size_t) {
    if (q.req.host == "api.openai.com") return sp::say("From the fall-back.");
    const bool now = first || then == Then::CutAgain;
    first = false;
    return now ? cut : then == Then::NoMemory ? sp::memoryCut() : sp::httpError(500);
  });
  const std::vector<std::string> b = r.say("make the issue");
  if (then == Then::CutAgain) TEST_ASSERT_EQUAL_MESSAGE(2, (int)b.size(), what.c_str());
  for (size_t i = 1; i < b.size(); ++i) inOrder(talk(b[i]), {"Half. ", "docs__search"});
  const bool other = open && then == Then::Refused;   // the device's own memory: no other provider either
  TEST_ASSERT_EQUAL_STRING_MESSAGE(other ? "api.openai.com" : "api.anthropic.com", r.dev.model.last().req.host.c_str(), what.c_str());
  if (other) TEST_ASSERT_FALSE_MESSAGE(has(b.back(), kSecret) || !has(b.back(), "[stub removed from this history"), what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(other ? 1 : 2, (int)r.dev.sent.size(), what.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent[0], other ? "From the fall-back." : "Half. \nAnd"), r.dev.sent[0].c_str());
  if (!other) TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent[1], "Reply \"continue\""), r.dev.sent[1].c_str());
  r.dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Well."); });
  inOrder(talk(r.say("did you make it?")[0]), {"make the issue", "docs__search", "did you make it?"});
}
void test_mct1_a_cut_answer_goes_nowhere_without_its_calls() {
  for (const bool open : {true, false}) {
    const std::string another = open ? ", another open" : "";
    cutAndThen(Then::CutAgain, open, "cut again" + another);
    cutAndThen(Then::Refused, open, "then refused" + another);
    cutAndThen(Then::NoMemory, open, "then no memory" + another);
  }
  Rig o("openai");   // no larger limit there, and the unfinished reasoning item is never sent back
  o.dev.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
  o.boot();
  o.dev.model.push(openai({omsg("Half. "), ocall("mcp_1", R"("error":null,"output":"WIKI-SAYS-41 the reconciler")"),
                           R"({"type":"reasoning","id":"rs_1","summary":[],"encrypted_content":"ZW5jcnlwdGVk"})"}, false));
  o.dev.model.push(openai({R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"note","arguments":"{\"op\":\"set\",\"key\":\"pin1\"}"})"}));
  o.dev.model.push(openai({omsg("All of it.")}));
  const std::vector<std::string> b = o.say("make the issue");
  TEST_ASSERT_EQUAL(3, (int)b.size());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", o.dev.model.last().req.host.c_str());
  inOrder(talk(b[1]), {"Half. ", "github__search", kSecret});
  TEST_ASSERT_FALSE(has(b[1] + b[2], "ZW5jcnlwdGVk"));
  TEST_ASSERT_EQUAL(1, (int)o.dev.sent.size());
  TEST_ASSERT_TRUE(has(o.dev.sent[0], "All of it."));
}

// Many results in one turn: each is shown whole only while their sum has room, the next as a short head that names view. The turn
// ends with its reply, no summary is asked for inside it, and every earlier message still stands.
void test_mct1_many_long_results_leave_the_conversation_whole() {
  Rig r;
  r.boot();
  for (int i = 0; i < 40; ++i) r.next("line-" + std::to_string(i) + "." + std::string(1500, (char)('a' + i % 26)));
  for (int k = 0; k < 2; ++k) {
    std::vector<std::string> all;
    for (int i = 0; i < 5; ++i) {
      const std::string id = "mcptoolu_" + std::to_string(k * 5 + i + 1);
      all.push_back(use(id, "page " + id));
      all.push_back(res(id, "PAGE-" + id + std::string(28000, 'p') + "END-" + id));
    }
    all.push_back(device("toolu_" + std::to_string(k)));
    r.dev.model.push(claude(all, "tool_use"));
  }
  r.dev.model.push(sp::say("Done."));
  const std::vector<std::string> b = r.say("read them all");
  TEST_ASSERT_EQUAL(3, (int)b.size());
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent.back(), "Done."), r.dev.sent.back().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(b[2], "END-mcptoolu_1\\n") && !has(b[2], "END-mcptoolu_10"), "whole first, then heads");
  TEST_ASSERT_EQUAL(8, (int)count(b[2], "B more: view id=r"));
  const std::string later = r.next();
  for (int i = 0; i < 40; ++i) TEST_ASSERT_TRUE_MESSAGE(has(later, "line-" + std::to_string(i) + "."), std::to_string(i).c_str());
}

// A long job of a connector in paused answers: the calls that ran are progress, so the turn is not ended as one that repeats
// itself. The same call failing the same way is none.
void test_mct1_paused_answers_that_work_are_progress() {
  for (const bool works : {true, false}) {
    Rig r;
    r.boot();
    int n = 0;
    r.dev.model.respondWith([&](const sp::Recorded&, size_t) {
      if (++n == 9) return sp::say("All read.");
      const std::string id = std::to_string(works ? n : 1);
      return claude({use("mcptoolu_" + std::to_string(n), id), res("mcptoolu_" + std::to_string(n), works ? "page " + id : "no such page", !works),
                     use("mcptoolu_w" + std::to_string(n), id)}, "pause_turn");
    });
    r.say("read them all");
    TEST_ASSERT_EQUAL_MESSAGE(works, has(r.dev.sent.back(), "All read."), r.dev.sent.back().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(works, n == 9, std::to_string(n).c_str());
  }
}

// An answer with a call and no word: the person gets the plain line for an empty answer, once, and the call is kept.
void test_mct1_an_answer_of_a_call_alone() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret)}));
  r.say("look it up");
  TEST_ASSERT_EQUAL(1, (int)r.dev.sent.size());
  TEST_ASSERT_FALSE(has(r.dev.sent[0], "WIKI-SAYS"));
  TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent[0], "Send your message again"), r.dev.sent[0].c_str());
  inOrder(talk(r.next()), {"docs__search", "[stub removed", "And now?"});
}

// A result of any size and any bytes: over what an open turn shows whole, the item shows its head inside the fence and says
// what is left, and view has the rest; with no card for it, the same from 9,000 B on, and the rest is not kept.
void test_mct1_a_long_result_shows_its_head_and_says_so() {
  std::string big = "WIKI-SAYS-41 ";
  while (big.size() < 200000) big += "\"\\\" \xC3\xA9\x01 ";
  big += "THE-TAIL";
  for (bool card : {true, false}) {
    Rig r;
    r.dev.card.refuseBulk = !card;
    r.boot();
    r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", big), use("mcptoolu_2", "pin"), res("mcptoolu_2", big), device()}, "tool_use"));
    r.dev.model.push(sp::say("Done."));
    const std::vector<std::string> b = r.say("look it up");
    TEST_ASSERT_EQUAL(2, (int)b.size());
    TEST_ASSERT_TRUE_MESSAGE(b[1].size() < b[0].size() + 80000, std::to_string(b[1].size()).c_str());
    inOrder(talk(b[1]), {"WIKI-SAYS-41", "[text continues: ", card ? "B more: view id=r" : "B more: not kept", "[end outside content]", "\"note\""});
    TEST_ASSERT_TRUE_MESSAGE(has(r.dev.sent.back(), "Done."), r.dev.sent.back().c_str());
    if (!card) continue;
    // Lane E2-SML5 (integration review I8): its stored size is that of the head it shows. v6.3.0 reserves every request by the sum
    // of these sizes, so after a way back some long look-ups filled the memory. The stub's words are those of the whole result.
    tx::Item it;
    int kept = 0;
    for (size_t i = 0; i < r.dev.binding->arena()->count(); ++i) {
      if (!r.dev.binding->arena()->get(i, it).ok() || it.kind != tx::ItemKind::Result || it.cls != tx::ResultClass::Outside) continue;
      ++kept;
      TEST_ASSERT_TRUE(it.x.size() > 1000 && it.x.size() < 20000);
      TEST_ASSERT_EQUAL_UINT32(it.x.size(), it.bytes);
      TEST_ASSERT_TRUE_MESSAGE(has(it.st, "outside content; view id=r" + std::to_string(it.q) + " shows it again]"), it.st.c_str());
    }
    TEST_ASSERT_EQUAL(2, kept);
    const std::string at = b[1].substr(b[1].find("B more: view id=") + 16);
    r.dev.model.push(sp::call("view", "{\"id\":\"" + at.substr(0, at.find(']')) + "\",\"offset\":199000}"));
    r.dev.model.push(sp::say("Well."));
    TEST_ASSERT_TRUE_MESSAGE(has(r.say("the rest, please")[1], "THE-TAIL"), "view has the rest");
  }
  const std::string mid = std::string(20000, 'm') + "THE-TAIL";
  for (bool card : {true, false}) {
    Rig r;
    r.dev.card.refuseBulk = !card;
    r.boot();
    r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", mid), device()}, "tool_use"));
    r.dev.model.push(sp::say("Done."));
    TEST_ASSERT_EQUAL_MESSAGE(card, has(r.say("look it up")[1], "THE-TAIL"), "whole, as a tool's of ours, where it is kept");
  }
}

// The stored name called by the model itself: told what it is, whether the connector is there or gone; no approval, no outside
// content. A name no connector call has is an unknown tool, as before.
void test_mct1_a_call_of_the_stored_name_is_told_what_it_is() {
  Rig r;
  r.boot();
  r.dev.model.push(claude({use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Found it.")}));
  r.say("look it up");
  const std::string call = R"({"type":"tool_use","id":"toolu_o1","name":"docs__search","input":{"q":"pin"}})";
  r.dev.model.push(claude({call, device()}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const size_t before = r.dev.sent.size();
  TEST_ASSERT_TRUE(has(r.say("once more")[1], tr::kRanNoTool));
  TEST_ASSERT_EQUAL_MESSAGE(before + 1, r.dev.sent.size(), r.dev.sent.back().c_str());   // the reply alone: no change failed
  TEST_ASSERT_EQUAL_MESSAGE(1, r.notes, "nothing came from outside: the note beside it is written");
  r.dev.connectors = [] { return std::vector<nimbus::orch::ConnectorInfo>(); };   // the owner took it away
  r.again("anthropic");
  r.dev.model.push(claude({call}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string gone = r.say("and again").at(1);
  TEST_ASSERT_TRUE_MESSAGE(has(gone.substr(gone.rfind("toolu_o1")), tr::kRanNoTool), "the last answer");
  r.dev.model.push(claude({R"({"type":"tool_use","id":"toolu_o2","name":"other__search","input":{}})"}, "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string unknown = talk(r.say("another").at(1));
  TEST_ASSERT_FALSE_MESSAGE(has(unknown.substr(unknown.rfind("toolu_o2")), tr::kRanNoTool), unknown.c_str());
  size_t n = 0;   // no tool of the device's has such a name
  const nimbus::orch::ToolClassRow* rows = nimbus::orch::toolClassTable(n);
  for (size_t i = 0; i < n; ++i) TEST_ASSERT_FALSE_MESSAGE(has(rows[i].name, "__"), rows[i].name);
}

// The power goes after any stored line of the answer: the restart sends the whole reply once, or asks the model again; it
// never runs a call and never sends a part of the reply.
void test_mct1_a_power_cut_after_any_stored_line() {
  Rig whole;
  whole.boot();
  const std::map<std::string, std::string> before = whole.dev.card.files;
  const sp::Step answer = claude({said("Looking. "), use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Then "), use("mcptoolu_2", "two"), res("mcptoolu_2", "2"), said("found it.")});
  whole.dev.model.push(answer);
  whole.say("look it up");
  const std::string path = whole.log();
  const std::string all = whole.dev.card.files[path];
  int sentWhole = 0, askedAgain = 0, resultLost = 0;
  for (size_t at = all.find("look it up"); (at = all.find('\n', at)) != std::string::npos; ++at) {
    Rig r;
    r.dev.card.files = whole.dev.card.files;
    r.dev.card.dirs = whole.dev.card.dirs;
    r.dev.card.files[path] = all.substr(0, at + 1);
    r.dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Answered anew."); });
    r.dev.ms += 30000;
    r.boot();
    const std::string left = all.substr(at + 1);
    std::string out;
    for (const std::string& s : r.dev.sent) out += s + "\n";
    TEST_ASSERT_EQUAL_MESSAGE(0, r.notes, left.c_str());
    if (has(out, "1001|Looking. \nThen \nfound it.\n")) ++sentWhole;   // the parts join to the words that were sent
    else TEST_ASSERT_FALSE_MESSAGE(has(out, "Looking.") && !has(out, "Answered anew."), (out + "\nleft:\n" + left).c_str());
    if (has(out, "Answered anew.")) ++askedAgain;
    if (left.rfind(R"({"k":"r")", 0) == 0 && has(left.substr(0, left.find('\n')), "\"mcptoolu_1\"")) {   // cut between the two
      ++resultLost;
      TEST_ASSERT_TRUE_MESSAGE(has(r.dev.model.last().body, tr::kOutcomeUnknown), "the call ran, its result was not stored");
    }
    TEST_ASSERT_TRUE_MESSAGE(r.dev.sent.size() <= 2, out.c_str());
  }
  TEST_ASSERT_EQUAL(1, resultLost);
  TEST_ASSERT_TRUE_MESSAGE(sentWhole >= 1, "the stored reply is sent");
  TEST_ASSERT_TRUE_MESSAGE(askedAgain >= 5, std::to_string(askedAgain).c_str());
}

// Lane E2-SML5 (list item 51): the turn a restart goes on with holds outside content as soon as a connector's answer is stored in
// it, whatever stood beside the call: a call that changes something is then held as in the run that was cut. Before that it is not.
void test_sml5_a_resumed_turn_knows_that_a_connector_answered_in_it() {
  int held = 0, ran = 0;
  for (const std::string p : {"anthropic", "openai"}) {
    Rig whole(p);
    whole.boot();
    const std::string id = p == "anthropic" ? "mcptoolu_1" : "mcp_1";
    whole.dev.model.push(p == "anthropic" ? claude({said("Looking. "), use(id, "pin"), res(id, kSecret), device()}, "tool_use")
                                          : openai({omsg("Looking. "), ocall(id, std::string(R"("error":null,"output":")") + kSecret + "\""),
                                                    R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"note","arguments":"{\"op\":\"set\",\"key\":\"pin1\"}"})"}));
    whole.dev.model.push(sp::say("Done."));
    whole.say("look it up and note it");
    TEST_ASSERT_EQUAL_MESSAGE(0, whole.notes, "the run that is cut holds the note");
    std::string path;
    for (const auto& f : whole.dev.card.files)
      if (has(f.second, "\"" + id + "\"") && !has(f.first, ".txb")) path = f.first;
    const std::string all = whole.dev.card.files[path];
    for (size_t at = all.find("look it up"); (at = all.find('\n', at)) != std::string::npos; ++at) {
      const std::string kept = all.substr(0, at + 1);
      if (has(kept, "\"Done.\"")) break;   // the reply is stored: it is sent, nobody is asked
      Rig r(p);
      r.dev.card.files = whole.dev.card.files;
      r.dev.card.dirs = whole.dev.card.dirs;
      r.dev.card.files[path] = kept;
      int asked = 0;
      r.dev.model.respondWith([&asked](const sp::Recorded&, size_t) { return asked++ ? sp::say("Done.") : sp::call("note", R"({"op":"set","key":"pin1"})"); });
      r.dev.ms += 30000;
      r.boot();
      TEST_ASSERT_EQUAL_MESSAGE(2, asked, kept.substr(kept.rfind('\n', kept.size() - 2) + 1).c_str());
      const bool answered = has(kept, "{\"k\":\"r\"");   // the first result line is the connector's
      TEST_ASSERT_EQUAL_MESSAGE(answered ? 0 : 1, r.notes, kept.substr(kept.rfind('\n', kept.size() - 2) + 1).c_str());
      ++(answered ? held : ran);
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(held >= 4 && ran >= 4, (std::to_string(held) + " held, " + std::to_string(ran) + " ran").c_str());
}

// The same with a part of the reply that does not read back: he is told that the reply was lost, never given the rest as if it
// were all.
void test_mct1_a_reply_with_an_unreadable_part_is_not_sent() {
  Rig whole;
  whole.boot();
  whole.dev.model.push(claude({said("Alpha." + std::string(30000, 'a')), use("mcptoolu_1", "pin"), res("mcptoolu_1", kSecret), said("Omega.")}));
  whole.say("look it up");
  const std::string path = whole.log(), all = whole.dev.card.files[path];
  for (const bool reads : {true, false}) {
    Rig r;
    r.dev.card.files = whole.dev.card.files;
    r.dev.card.dirs = whole.dev.card.dirs;
    r.dev.card.files[path] = all.substr(0, all.find('\n', all.rfind("Omega.")) + 1);
    if (!reads)
      for (auto it = r.dev.card.files.begin(); it != r.dev.card.files.end();) it = has(it->first, ".txb") ? r.dev.card.files.erase(it) : std::next(it);
    r.dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Answered anew."); });
    r.dev.ms += 30000;
    r.boot();
    std::string out;
    for (const std::string& s : r.dev.sent) out += s + "\n";
    TEST_ASSERT_EQUAL_MESSAGE(reads, has(out, "Omega."), out.substr(0, 300).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(reads, has(out, "Alpha."), out.substr(0, 300).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(!reads, has(out, "R02"), out.substr(0, 300).c_str());
  }
}

// A fault of v6.3.0: a turn cut after a Mistral connector answered resumes on Claude, which reads that answer as its stub. The
// next tool's own result was read into the same item, kept the connector's mark and went as a stub too: Claude never read it.
void test_mct1_a_tools_result_after_a_connectors_answer_is_read() {
  Device dev;
  dev.fallbacks = {{"mistral", "mistral-large-4-0"}};
  addAppend(dev.reg);
  dev.reg.add("look", "Look.", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) { return nimbus::orch::ToolResult::ok("IT-IS-GREEN"); },
              R"({"type":"object","properties":{}})");
  dev.reg.setClass("look", nimbus::orch::ToolClass{"device", nimbus::orch::Taint::Internal, nimbus::orch::EffectClass::Read});
  dev.turnToolHook = [](const plain::ToolCall& c, const plain::TurnCtx&, plain::ToolOutput& o) {
    if (c.name != "append_file") return false;   // stands in for connector_call
    o.id = c.id, o.name = c.name, o.connector = "mistral", o.outside = true;
    o.text = agent::fenceOutsideContent("MARK-1");
    return true;
  };
  dev.connectorShare = [](const std::string&) { return false; };
  TEST_ASSERT_TRUE(dev.boot().ok());
  int mistral = 0, claudes = 0;
  dev.model.respondWith([&mistral](const sp::Recorded& r, size_t) {
    if (r.req.host == "api.anthropic.com") return sp::httpError(500);
    if (mistral++) throw Cut{};   // the unit restarts once the answer is stored
    return sp::call("append_file", R"({"path":"a/b.txt","text":"x"})");
  });
  try {
    (void)dev.say("How many threads?");
    TEST_FAIL_MESSAGE("not cut");
  } catch (const Cut&) {
  }
  dev.binding.release();
  dev.ms += 30000;
  dev.fallbacks.clear();
  dev.model.respondWith([&claudes](const sp::Recorded&, size_t) { return claudes++ ? sp::say("Green.") : sp::call("look", "{}"); });
  (void)dev.boot();
  TEST_ASSERT_EQUAL(2, claudes);
  TEST_ASSERT_FALSE(has(dev.model.last().body, "MARK-1"));
  TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, "IT-IS-GREEN"), talk(dev.model.last().body).c_str());
}

void run() {
  RUN_TEST(test_sml5_a_resumed_turn_knows_that_a_connector_answered_in_it);
  RUN_TEST(test_mct1_a_tools_result_after_a_connectors_answer_is_read);
  RUN_TEST(test_mct1_a_connector_call_stays_in_the_conversation_on_both_wires);
  RUN_TEST(test_mct1_the_open_turn_shows_the_result_whole);
  RUN_TEST(test_mct1_two_calls_keep_their_own_results_and_a_failure_stays_one);
  RUN_TEST(test_mct1_a_look_back_at_an_answer_holds_no_order_the_connector_did_not);
  RUN_TEST(test_sml5_his_own_line_comes_back_past_connector_results);
  RUN_TEST(test_mct1_another_providers_model_never_reads_the_result);
  RUN_TEST(test_mct1_a_summary_at_another_provider_reads_no_result);
  RUN_TEST(test_mct1_the_turn_still_fails_over_and_the_fallback_reads_the_stub);
  RUN_TEST(test_mct1_thinking_keeps_its_place_beside_the_calls);
  RUN_TEST(test_mct1_a_call_that_waits_did_not_run);
  RUN_TEST(test_mct1_a_cut_answer_keeps_the_calls_it_ran);
  RUN_TEST(test_mct1_a_cut_answer_goes_nowhere_without_its_calls);
  RUN_TEST(test_mct1_paused_answers_that_work_are_progress);
  RUN_TEST(test_mct1_an_answer_of_a_call_alone);
  RUN_TEST(test_mct1_many_long_results_leave_the_conversation_whole);
  RUN_TEST(test_mct1_a_long_result_shows_its_head_and_says_so);
  RUN_TEST(test_mct1_two_calls_of_one_id_keep_both_results);
  RUN_TEST(test_mct1_a_call_of_the_stored_name_is_told_what_it_is);
  RUN_TEST(test_mct1_a_power_cut_after_any_stored_line);
  RUN_TEST(test_mct1_a_reply_with_an_unreadable_part_is_not_sent);
}

}  // namespace mct1
