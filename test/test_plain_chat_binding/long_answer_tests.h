// Lane E2-BIG1: an answer longer than the device can take. On the board (23 Dec 2026) a connector's result of 284 KB made
// the answer too long to read: the person was told to send the message again, and every later message, a greeting too,
// made the model fetch and read the same again. Included by main.cpp, after ran_calls_tests.h.
#pragma once

namespace big1 {

const char kNote[] = "[device] No reply: the answer was longer than this device can take; nothing of it was kept.";
const char kLine[] = "That answer was too long for the device, so none of it was kept. Ask for less at once, such as one page or one section. (ref A16)";

// What the device's transport gives of such an answer: its first 256 KB, and the flag.
sp::Step tooLong(const std::string& provider) {
  const std::string wiki(284 * 1024, 'w');
  sp::Step s = provider == "anthropic"
                   ? mct1::claude({mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", wiki), mct1::said("A cat.")})
                   : mct1::openai({mct1::ocall("mcp_1", R"("error":null,"output":")" + wiki + "\""), mct1::omsg("A cat.")});
  s.rawBody.resize(256 * 1024);
  s.tooLong = true;
  return s;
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

// What arrived is counted: the model read the connector's result, and the provider billed it.
void test_big1_the_bytes_that_arrived_are_counted() {
  una1::Chat shortOne, longOne;
  shortOne.model.push(una1::cutBody());
  (void)shortOne.say("Read the whole wiki of bat.");
  longOne.model.push(tooLong("anthropic"));
  (void)longOne.say("Read the whole wiki of bat.");
  const auto& a = shortOne.usage[0].slot[0];
  const auto& b = longOne.usage[0].slot[0];
  TEST_ASSERT_EQUAL_UINT32(740, a.out);   // what came of it was less than that: counted as before
  TEST_ASSERT_EQUAL_UINT32(740, b.out);
  TEST_ASSERT_EQUAL_UINT32(256 * 1024 / 7 * 2 - 740, b.in - a.in);
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), (uint32_t)longOne.toldMicro());   // the limits inside the turn read it too
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), longOne.out.end.microUsd);
}

void run() {
  RUN_TEST(test_big1_the_conversation_says_why_there_is_no_reply);
  RUN_TEST(test_big1_no_other_head_is_asked);
  RUN_TEST(test_big1_the_bytes_that_arrived_are_counted);
}

}  // namespace big1
