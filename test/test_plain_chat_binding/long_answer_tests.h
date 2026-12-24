// Lane E2-BIG1: an answer longer than the device can take. On the board (23 Dec 2026) a connector's result of 284 KB made
// the answer too long to read: the person was told to send the message again, and every later message, a greeting too,
// made the model fetch and read the same again. Included by main.cpp, after ran_calls_tests.h.
#pragma once

namespace big1 {

const char kNote[] = "[device] No reply: the answer was longer than this device can take; nothing of it was kept.";
const char kLine[] = "That answer was too long for the device, so none of it was kept. Ask for less at once, such as one page or one section. (ref A16)";

// Answers of 284 KB, read as the device reads (long_answer.h). A long result of a connector loses its end; a long reply does
// not, so that answer is too long.
const std::string kWiki(284 * 1024, 'w');
sp::Step wikiRead(const std::string& provider, const std::string& more = "", const char* stop = "end_turn") {
  std::vector<std::string> parts;
  if (provider == "anthropic") parts = {mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", kWiki), mct1::said("A cat.")};
  else parts = {mct1::ocall("mcp_1", R"("error":null,"output":")" + kWiki + "\""), mct1::omsg("A cat.")};
  if (!more.empty()) parts.push_back(more);
  sp::Step s = provider == "anthropic" ? mct1::claude(parts, stop) : mct1::openai(parts);
  s.deviceReads = true;
  return s;
}
sp::Step tooLong(const std::string& provider) {
  sp::Step s = provider == "anthropic" ? mct1::claude({mct1::said(kWiki)}) : mct1::openai({mct1::omsg(kWiki)});
  s.deviceReads = true;
  return s;
}

// The board's case: the reply arrives, the look-up stays in the conversation, and a greeting after it brings no second one.
void test_big1_a_long_result_loses_its_end_and_the_answer_arrives() {
  for (const std::string p : {"anthropic", "openai"}) {
    mct1::Rig r(p);
    r.boot();
    r.dev.model.push(wikiRead(p));
    r.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL(1, (int)r.dev.model.requests().size());
    TEST_ASSERT_EQUAL_STRING(p == "anthropic" ? "1001|Looking. \nA cat." : "1001|A cat.", r.dev.sent.back().c_str());
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(9, r.dev.out.end.outputTokens, "the answer's own usage, no estimate");
    const std::string body = r.next("Hello, are you there?");
    TEST_ASSERT_EQUAL(2, (int)r.dev.model.requests().size());
    mct1::inOrder(mct1::talk(body), {"Read the whole wiki of bat.", "A cat.", "Hello, are you there?"});
    TEST_ASSERT_TRUE_MESSAGE(body.find(kNote) == std::string::npos, "the note, and there was an answer");
  }
}

// The open turn's next request shows the start of it, the way to what was kept, and how much was not; so does view.
void test_big1_the_result_says_how_much_was_not_kept() {
  mct1::Rig r;
  r.boot();
  r.dev.model.push(wikiRead("anthropic", mct1::device(), "tool_use"));
  r.dev.model.push(sp::say("Done."));
  const std::string body = r.say("Read the whole wiki of bat.")[1];
  const std::string line = "[text continues: 159744B more: not kept]";   // 284 KB less 128 KB
  mct1::inOrder(mct1::talk(body), {"wwww", "B more: view id=r", line, "[end outside content]", "\"note\""});
  const std::string at = body.substr(body.find("B more: view id=") + 16);
  r.dev.model.push(sp::call("view", "{\"id\":\"" + at.substr(0, at.find(']')) + "\",\"offset\":130000}"));
  r.dev.model.push(sp::say("Well."));
  mct1::inOrder(r.say("The rest, please.")[1], {"wwww", line});
}

void test_big1_the_conversation_says_why_there_is_no_reply() {
  for (const std::string p : {"anthropic", "openai"}) {
    mct1::Rig r(p);
    r.boot();
    r.dev.model.push(tooLong(p));
    r.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.dev.model.requests().size(), "asked again: it would be as long");
    TEST_ASSERT_EQUAL(1, (int)r.dev.sent.size());
    TEST_ASSERT_EQUAL_STRING((std::string("1001|") + kLine).c_str(), r.dev.sent.back().c_str());
    // The next message's request says it behind the message, facts only; after a restart too.
    for (const bool restart : {false, true}) {
      if (restart) r.again(p);
      const std::string body = r.next(restart ? "And now?" : "Hello, are you there?");
      mct1::inOrder(mct1::talk(body), {"Read the whole wiki of bat.", kNote, restart ? "And now?" : "Hello, are you there?"});
      TEST_ASSERT_TRUE_MESSAGE(body.find("wwww") == std::string::npos, "a part of the answer was kept");
    }
  }
}

// No fall-back head is asked: it would bring the same answer, and be paid too.
void test_big1_no_other_head_is_asked() {
  for (const bool tooLongOne : {true, false}) {
    una1::Chat c("claude-sonnet-5-5", /*backup=*/true);
    c.model.push(tooLongOne ? tooLong("anthropic") : sp::raw(200, "not json"));
    c.model.push(sp::say("From the backup."));
    (void)c.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL(tooLongOne ? 1 : 2, (int)c.model.requests().size());   // an unreadable one does go to the backup
  }
}

// Review B5, B10: a long answer that broke off (the link, the request's time) is one nobody can read, as a short one: the
// device could have taken it, so he is not told to ask for less, no note stands behind his message, and the backup is asked.
void test_big1_a_long_answer_that_broke_off_is_not_too_long() {
  for (const bool backup : {false, true}) {
    mct1::Rig r;
    if (backup) r.dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
    r.boot();
    sp::Step cut = wikiRead("anthropic");
    cut.rawBody.resize(cut.rawBody.size() - 60);
    r.dev.model.push(cut);
    r.dev.model.push(sp::say("From the backup."));
    r.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL(backup ? 2 : 1, (int)r.dev.model.requests().size());
    TEST_ASSERT_TRUE_MESSAGE(r.dev.sent.back().find("(ref A16)") == std::string::npos, r.dev.sent.back().c_str());
    if (backup) continue;
    TEST_ASSERT_EQUAL_STRING("provider:malformed", r.dev.out.end.cause.c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.next("Hello, are you there?").find(kNote) == std::string::npos, "the note, and it was not too long");
  }
}

// What arrived is counted: the model read the connector's result, and the provider billed it.
void test_big1_the_bytes_that_arrived_are_counted() {
  const sp::Step sent = tooLong("anthropic");
  una1::Chat shortOne, longOne;
  shortOne.model.push(una1::cutBody());
  (void)shortOne.say("Read the whole wiki of bat.");
  longOne.model.push(sent);
  (void)longOne.say("Read the whole wiki of bat.");
  const auto& a = shortOne.usage[0].slot[0];
  const auto& b = longOne.usage[0].slot[0];
  TEST_ASSERT_EQUAL_UINT32(740, a.out);   // what came of it was less than that: counted as before
  TEST_ASSERT_EQUAL_UINT32(740, b.out);
  TEST_ASSERT_EQUAL_UINT32(sent.rawBody.size() / 7 * 2 - 740, b.in - a.in);   // all of it, what was dropped too
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), (uint32_t)longOne.toldMicro());   // the limits inside the turn read it too
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), longOne.out.end.microUsd);
}

void run() {
  RUN_TEST(test_big1_a_long_result_loses_its_end_and_the_answer_arrives);
  RUN_TEST(test_big1_the_result_says_how_much_was_not_kept);
  RUN_TEST(test_big1_the_conversation_says_why_there_is_no_reply);
  RUN_TEST(test_big1_no_other_head_is_asked);
  RUN_TEST(test_big1_a_long_answer_that_broke_off_is_not_too_long);
  RUN_TEST(test_big1_the_bytes_that_arrived_are_counted);
}

}  // namespace big1
