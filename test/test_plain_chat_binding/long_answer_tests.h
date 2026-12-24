// Lane E2-BIG1: an answer longer than the device can take. On the board (23 Dec 2026) a connector's result of 284 KB made
// the answer too long to read: the person was told to send the message again, and every later message, a greeting too,
// made the model fetch and read the same again. Included by main.cpp, after ran_calls_tests.h.
#pragma once

#include "nimbus/orch/request_budget.h"   // observedRatioX100

namespace big1 {

const char kNote[] = "[device] No reply: the answer was longer than this device can take; nothing of it was kept, and connector calls in it may have run.";
const char kLine[] = "That answer was too long for the device, so none of it was kept. Anything a connected service was asked to do may already be done. Ask for less at once, such as one page or one section. (ref A16)";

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

// No string of it is long: nothing can be shortened, and the device stops where its room ends.
sp::Step noRoom() {
  std::vector<std::string> parts;
  for (int i = 0; i < 40; ++i) {
    std::string many;
    for (int k = 0; k < 100; ++k) many += (k ? "," : "") + mct1::said(std::string(80, 'w'));
    parts.push_back(many);
  }
  sp::Step s = mct1::claude(parts);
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

// Lane E2-SML5 (list item 95, the board of 24 Dec 2026): once its turn is over the result's place in the conversation names what
// was never kept, and does not say that it was read in full or that view shows all of it; after a restart the same line. A
// result that came whole reads as before.
void test_sml5_after_its_turn_the_result_still_says_how_much_is_gone() {
  for (const std::string p : {"anthropic", "openai"}) {
    mct1::Rig r(p);
    r.boot();
    r.dev.model.push(wikiRead(p));
    r.say("Read the whole wiki of bat.");
    r.dev.model.push(p == "anthropic"
                         ? mct1::claude({mct1::use("mcptoolu_2", "short"), mct1::res("mcptoolu_2", "all of it"), mct1::said("Read.")})
                         : mct1::openai({mct1::ocall("mcp_2", R"("error":null,"output":"all of it")"), mct1::omsg("Read.")}));
    r.next("And the short one?");
    const std::string gone = std::to_string((284 - 128) * 1024);
    for (const bool restart : {false, true}) {
      if (restart) r.again(p);
      const std::string body = r.next("Hello, are you there?");
      const size_t cut = body.find("[stub removed"), whole = body.find("[stub removed", cut + 1);
      TEST_ASSERT_TRUE_MESSAGE(cut != std::string::npos && whole != std::string::npos, "two results, two lines");
      const std::string first = body.substr(cut, body.find(']', cut) + 1 - cut), second = body.substr(whole, body.find(']', whole) + 1 - whole);
      TEST_ASSERT_TRUE_MESSAGE(first.find("[stub removed from this history after you read it and replied: ") == 0, first.c_str());
      TEST_ASSERT_TRUE_MESSAGE(first.find(" outside content, " + gone + "B of it not kept; view id=r") != std::string::npos, first.c_str());
      TEST_ASSERT_TRUE_MESSAGE(first.find(" shows the kept part again]") != std::string::npos, first.c_str());
      TEST_ASSERT_TRUE_MESSAGE(second.find("after you read it in full and replied: ") != std::string::npos, second.c_str());
      TEST_ASSERT_TRUE_MESSAGE(second.find(" outside content; view id=r") != std::string::npos, second.c_str());
      TEST_ASSERT_TRUE_MESSAGE(second.find(" shows it again]") != std::string::npos, second.c_str());
    }
  }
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

// Review B9: the words of an answer that was cut go out when the one after it is too long: he has a reply, and may ask for the
// rest of it. No line behind it says that there was none.
void test_big1_no_note_behind_a_reply_that_went_out() {
  mct1::Rig r;
  r.boot();
  r.dev.model.push(mct1::claude({mct1::said("Half of it. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", "A cat."), mct1::said("The rest is")}, "max_tokens"));
  r.dev.model.push(tooLong("anthropic"));
  r.say("Read the whole wiki of bat.");
  TEST_ASSERT_EQUAL(2, (int)r.dev.model.requests().size());
  TEST_ASSERT_TRUE_MESSAGE(r.dev.sent.front().find("Half of it.") != std::string::npos, r.dev.sent.front().c_str());
  const std::string body = r.next("continue");
  mct1::inOrder(mct1::talk(body), {"Read the whole wiki of bat.", "Half of it.", "continue"});
  TEST_ASSERT_TRUE_MESSAGE(body.find("[device] No reply") == std::string::npos, "he read a reply");
}

// What arrived is counted: the model read the connector's result, and the provider billed it.
void test_big1_the_bytes_that_arrived_are_counted() {
  const sp::Step sent = noRoom();
  TEST_ASSERT_TRUE(sent.rawBody.size() > 256 * 1024 + 512);
  una1::Chat shortOne, longOne;
  shortOne.model.push(una1::cutBody());
  (void)shortOne.say("Read the whole wiki of bat.");
  longOne.model.push(sent);
  (void)longOne.say("Read the whole wiki of bat.");
  const auto& a = shortOne.usage[0].slot[0];
  const auto& b = longOne.usage[0].slot[0];
  TEST_ASSERT_EQUAL_UINT32(740, a.out);   // what came of it was less than that: counted as before
  TEST_ASSERT_EQUAL_UINT32(740, b.out);
  TEST_ASSERT_EQUAL_UINT32((256 * 1024 + 512) / 7 * 2 - 740, b.in - a.in);   // up to the read that had no room
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), (uint32_t)longOne.toldMicro());   // the limits inside the turn read it too
  TEST_ASSERT_EQUAL_UINT32((uint32_t)longOne.filed(), longOne.out.end.microUsd);
}

// Review B7: one that was read to its end and is no answer (a string of the model's own lost its end) says itself what it cost: as
// much as the same answer in a form that can be read, the price of a long request too; never the estimate beside it.
void test_big1_a_refused_answer_is_counted_by_its_own_usage() {
  for (const char* model : {"claude-haiku-5-5", "claude-sonnet-5-5", "gpt-5.6-luna"}) {
    const bool claude = model[0] == 'c';
    uint32_t in[2] = {}, out[2] = {}, micro[2] = {};
    for (const bool readable : {true, false}) {
      sp::Step s = readable ? claude ? mct1::claude({mct1::said("Short.")}) : mct1::openai({mct1::omsg("Short.")}) : tooLong(claude ? "anthropic" : "openai");
      const size_t at = s.rawBody.find("\"input_tokens\":20,");
      s.rawBody.replace(at, 18, "\"input_tokens\":150020,");
      const size_t named = s.rawBody.find(claude ? "claude-haiku-5-5" : "gpt-5.6-luna");
      s.rawBody.replace(named, claude ? 16 : 12, model);
      una1::Chat c(claude ? model : "claude-sonnet-5-5");
      c.provider = claude ? "anthropic" : "openai";
      TEST_ASSERT_TRUE(c.boot(model).ok());
      c.model.push(s);
      (void)c.say("Read the whole wiki of bat.");
      TEST_ASSERT_EQUAL_STRING(readable ? "reply" : "provider:too-long", c.out.end.cause.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, (int)c.usage.size(), model);
      in[readable] = c.usage[0].slot[0].in, out[readable] = c.usage[0].slot[0].out, micro[readable] = (uint32_t)c.filed();
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(micro[readable], c.out.end.microUsd, model);
      // Compaction reads this as the size of the conversation: nothing of a refused answer is in it, so no history is summed up for it.
      TEST_ASSERT_EQUAL_UINT32_MESSAGE(readable ? 150020 : 0, c.out.end.lastPromptTokens, model);
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(150020, in[0], model);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(in[1], in[0], model);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(out[1], out[0], model);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(micro[1], micro[0], model);
  }
}

// The moments between two messages in which a summary is made, when one is due.
void quietMoments(una1::Chat& c) {
  for (int i = 0; i < 8; ++i) c.model.push(sp::say("+F The person asks about bats."));
  for (int i = 0; i < 4; ++i) {
    c.ms += 600000;
    plain::IdleCtx ctx;
    ctx.now = c.platform.nowEpoch(), ctx.nowMs = c.platform.nowMs(), ctx.clockSet = ctx.now != 0, ctx.quietForS = 600;
    plain::IdleOutcome o;
    (void)c.binding->engine()->idle(ctx, o);
  }
}
sp::Step paidAt(sp::Step s, const char* model, uint32_t in) {
  s.rawBody.replace(s.rawBody.find("\"input_tokens\":20,"), 18, "\"input_tokens\":" + std::to_string(in) + ",");
  s.rawBody.replace(s.rawBody.find("claude-haiku-5-5"), 16, model);
  return s;
}

// What a connector gave the model inside an answer is in the provider's figure for it and not in the next request, which shows a
// short head of it or nothing. So that figure pays the request and is no size of the conversation: no history is summed up for it,
// after a good answer as after one that was too long. (A plain answer of that figure does ask for a summary, as before.) Engine 2
// learns no bytes to a token from any of them.
void test_big1_a_long_look_up_sums_up_no_history() {
  enum { Short, Good, TooLong, Plain };
  nimbus::orch::clearObservedRatios();
  for (const char* model : {"claude-haiku-5-5", "claude-sonnet-5-5"})
    for (const uint32_t in : {90000u, 150000u}) {
      size_t body[4] = {}, asked[4] = {};
      for (const int which : {Short, Good, TooLong, Plain}) {
        una1::Chat c(model);
        c.grow();
        const size_t before = c.model.requests().size() + 2;
        sp::Step s = which == Good ? mct1::claude({mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", std::string(200 * 1024, 'w')), mct1::said("A cat.")})
                     : which == TooLong ? tooLong("anthropic") : mct1::claude({mct1::said("Short.")});
        const uint32_t figure = which == Short ? 60000 : in;
        c.model.push(paidAt(s, model, figure));
        (void)c.say("Read the whole wiki of bat.");
        TEST_ASSERT_EQUAL_STRING(which == TooLong ? "provider:too-long" : "reply", c.out.end.cause.c_str());
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(figure, c.usage[0].slot[0].in, "what is paid is the provider's figure");
        TEST_ASSERT_EQUAL_UINT32(c.out.end.microUsd, (uint32_t)c.filed());
        quietMoments(c);
        (void)c.say("And now?");
        asked[which] = c.model.requests().size() - before, body[which] = c.model.last().body.size();
        TEST_ASSERT_EQUAL_UINT16(0, nimbus::orch::observedRatioX100("api.anthropic.com", model));
      }
      const std::string at = std::string(model) + " " + std::to_string(in);
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)asked[Short], at.c_str());
      TEST_ASSERT_TRUE_MESSAGE(asked[Plain] > 0, (at + ": the figure is too small to show anything").c_str());
      for (const int which : {Good, TooLong}) {
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)asked[which], (at + ": a summary was paid").c_str());
        TEST_ASSERT_TRUE_MESSAGE(body[which] + 1000 > body[Short], (at + ": less history, " + std::to_string(body[which]) + " B").c_str());
      }
    }
}

// Lane E2-SML5 (integration review I5): an answer that is refused though it was read to its end pays what it cost and is no measure of
// the conversation: what its connectors gave stands in no request after it. So the next request, when it is lost, counts by the
// answer before that one; and where the refused one was the second try of a cut answer, no summary is paid for its figure.
void test_sml5_a_refused_answer_is_no_measure_of_the_conversation() {
  for (const char* model : {"claude-haiku-5-5", "claude-sonnet-5-5"}) {
    una1::Chat c(model);
    c.grow();
    c.model.push(paidAt(tooLong("anthropic"), model, 150000));
    (void)c.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL_STRING("provider:too-long", c.out.end.cause.c_str());
    TEST_ASSERT_EQUAL_UINT32(150000, c.usage[0].slot[0].in);
    c.usage.clear();
    for (int i = 0; i < 3; ++i) c.model.push(una1::lost());
    (void)c.say("And now?");
    const auto& a = c.usage[0].slot[0];
    const uint32_t each = (a.in + a.cacheR + a.cacheW) / 3;
    TEST_ASSERT_EQUAL_STRING(model, a.model);
    // (New since then: the last reply of 7,800 B, two messages and a note, at two bytes a token.)
    TEST_ASSERT_TRUE_MESSAGE(each >= c.whole && each < c.whole + 5000, (std::to_string(each) + " of " + std::to_string(c.whole)).c_str());

    una1::Chat cut(model);
    cut.grow();
    const size_t long0 = cut.model.last().body.size();
    cut.model.push(paidAt(mct1::claude({mct1::said("Short.")}, "max_tokens"), model, 60000));
    cut.model.push(paidAt(tooLong("anthropic"), model, 150000));
    (void)cut.say("Read the whole wiki of bat.");
    TEST_ASSERT_TRUE(cut.out.delivered);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(210000, cut.usage[0].slot[0].in, "both are paid");
    TEST_ASSERT_EQUAL_UINT32(60000, cut.out.end.lastPromptTokens);
    const size_t before = cut.model.requests().size();
    quietMoments(cut);
    TEST_ASSERT_EQUAL_MESSAGE(before, cut.model.requests().size(), "a summary was paid");
    (void)cut.say("And now?");
    TEST_ASSERT_TRUE_MESSAGE(cut.model.last().body.size() > long0, "less history");
  }
}

// Only the head that was asked for so long a request pays its price: the backup that ends the turn (Haiku, the one with a dearer
// row for them) is filed at its own.
void test_big1_a_backup_does_not_pay_the_other_heads_long_request() {
  una1::Chat c;
  c.provider = "openai";
  c.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
  TEST_ASSERT_TRUE(c.boot("gpt-5.6-luna").ok());
  sp::Step s = mct1::openai({mct1::ocall("mcp_1", R"("error":null,"output":"A cat.")"),
                             R"({"type":"function_call","id":"fc_1","call_id":"call_1","name":"calc","arguments":"{}"})"});
  s.rawBody.replace(s.rawBody.find("\"input_tokens\":20,"), 18, "\"input_tokens\":150020,");
  c.model.push(s);
  for (int i = 0; i < 3; ++i) c.model.push(una1::lost());
  s = una1::say("From the backup.", 1000, 0, 0, 60);
  s.model = "claude-haiku-5-5";
  c.model.push(s);
  (void)c.say("Read the wiki of bat.");
  TEST_ASSERT_EQUAL_STRING("reply", c.out.end.cause.c_str());
  TEST_ASSERT_EQUAL(2, (int)c.usage[0].n);
  TEST_ASSERT_EQUAL_STRING("anthropic", c.usage[0].slot[1].host);
  TEST_ASSERT_EQUAL_STRING("claude-haiku-5-5", c.usage[0].slot[1].model);
}

// Review B12: what a connector gave the model inside an answer that was lost, the model read once and new. The answer to the one
// request after it, which writes the cache, says nothing of that: it is never counted as read from the cache.
void test_big1_what_a_connector_gave_a_lost_answer_stays_new() {
  uint32_t micro[2] = {}, in[2] = {}, read[2] = {};
  for (const bool again : {false, true}) {
    una1::Chat c;
    c.platform.freeHeap = [] { return 60000u; };
    TEST_ASSERT_TRUE(c.boot(c.name).ok());
    sp::Step cut = mct1::claude({mct1::said("Looking. "), mct1::use("mcptoolu_1", "bat"), mct1::res("mcptoolu_1", std::string(200 * 1024, 'w'))});
    cut.rawBody.resize(200 * 1024);
    cut.localMemory = true;
    c.model.push(cut);
    if (again) c.model.push(una1::say("A cat.", 100, 0, 9000, 200));
    else c.model.push(cut);
    (void)c.say("Read the whole wiki of bat.");
    TEST_ASSERT_EQUAL(2, (int)c.model.requests().size());
    micro[again] = (uint32_t)c.filed(), in[again] = c.usage[0].slot[0].in, read[again] = c.usage[0].slot[0].cacheR;
  }
  const uint32_t given = 200 * 1024 / 7 * 2 - 740;
  TEST_ASSERT_TRUE_MESSAGE(in[1] >= given, (std::to_string(in[1]) + " new, " + std::to_string(read[1]) + " read").c_str());
  TEST_ASSERT_TRUE_MESSAGE(read[1] < given, std::to_string(read[1]).c_str());
  TEST_ASSERT_TRUE(in[0] >= 2 * given);
  TEST_ASSERT_TRUE_MESSAGE(micro[1] > micro[0] / 2, (std::to_string(micro[1]) + " of " + std::to_string(micro[0])).c_str());
}

void run() {
  RUN_TEST(test_big1_a_long_result_loses_its_end_and_the_answer_arrives);
  RUN_TEST(test_big1_the_result_says_how_much_was_not_kept);
  RUN_TEST(test_sml5_after_its_turn_the_result_still_says_how_much_is_gone);
  RUN_TEST(test_big1_the_conversation_says_why_there_is_no_reply);
  RUN_TEST(test_big1_no_other_head_is_asked);
  RUN_TEST(test_big1_a_long_answer_that_broke_off_is_not_too_long);
  RUN_TEST(test_big1_no_note_behind_a_reply_that_went_out);
  RUN_TEST(test_big1_the_bytes_that_arrived_are_counted);
  RUN_TEST(test_big1_a_refused_answer_is_counted_by_its_own_usage);
  RUN_TEST(test_big1_what_a_connector_gave_a_lost_answer_stays_new);
  RUN_TEST(test_big1_a_long_look_up_sums_up_no_history);
  RUN_TEST(test_big1_a_backup_does_not_pay_the_other_heads_long_request);
  RUN_TEST(test_sml5_a_refused_answer_is_no_measure_of_the_conversation);
}

}  // namespace big1
