// test_tg_kept_line - lane E2-M1 final round (Ruling 221 A, B): the memory line Telegram did not take, kept and sent
// again by nimbus/net/tg_kept_line.h: one entry a chat, eviction said, cleared when stale, a refusal or a chat no
// longer allowed dropped at once, a lost answer counted as the reply drain counts it (the first send included).
#include <unity.h>

#include <string>
#include <vector>

#include "nimbus/net/tg_kept_line.h"

using nimbus::net::KeptLines;
using nimbus::net::TgSend;

static const char kLine[] = "The device ran out of memory for this turn and stopped. Send the message again.";

struct Pump {
  std::vector<std::string> sends, sent, dropped;
  TgSend answer = TgSend::Ok;
  std::string notAllowed;
  void run(KeptLines& k, uint32_t now) {
    k.pump(
        now, [this](const std::string& c, const std::string&) { sends.push_back(c); return answer; },
        [this](const std::string& c) { return c != notAllowed; },
        [this](const std::string& c, KeptLines::Step s, const char* why) {
          (s == KeptLines::Step::Sent ? sent : dropped).push_back(c + ":" + why);
        });
  }
};

void test_a_first_ok_or_refused_keeps_nothing() {
  KeptLines k;
  KeptLines::Kept e;
  TEST_ASSERT_FALSE(k.keep("1001", kLine, TgSend::Ok, 0, e));
  TEST_ASSERT_FALSE(k.keep("1001", kLine, TgSend::Refused, 0, e));
  TEST_ASSERT_TRUE(k.keep("1001", kLine, TgSend::NotSent, 0, e));
  TEST_ASSERT_EQUAL(1, k.size());
}

void test_one_entry_a_chat_even_with_an_empty_slot_before_it() {
  KeptLines k;
  KeptLines::Kept e;
  k.keep("a", kLine, TgSend::NotSent, 0, e);
  k.keep("b", kLine, TgSend::NotSent, 0, e);
  k.clear("a");                                  // slot 0 empty, b in slot 1
  k.keep("b", kLine, TgSend::NotSent, 10, e);    // b again: its own slot, not the empty one
  TEST_ASSERT_EQUAL(1, k.size());
}

void test_two_chats_and_eviction_says_whom() {
  KeptLines k;
  KeptLines::Kept e;
  for (int i = 0; i < 4; ++i) k.keep(std::to_string(i), kLine, TgSend::NotSent, 100 + i, e);
  TEST_ASSERT_FALSE(e.evicted);
  k.keep("x", kLine, TgSend::NotSent, 200, e);
  TEST_ASSERT_TRUE(e.evicted);
  TEST_ASSERT_EQUAL_STRING("0", e.evictedChat.c_str());   // the oldest
  TEST_ASSERT_TRUE(k.holds("x") && k.holds("1") && !k.holds("0"));
}

void test_retried_every_15_s_until_taken_and_dropped_after_15_min() {
  KeptLines k;
  KeptLines::Kept e;
  k.keep("1001", kLine, TgSend::NotSent, 0, e);
  Pump p;
  p.answer = TgSend::NotSent;
  p.run(k, 10000);
  TEST_ASSERT_EQUAL(0, (int)p.sends.size());   // not due yet
  p.run(k, 15000);
  TEST_ASSERT_EQUAL(1, (int)p.sends.size());
  p.run(k, KeptLines::kKeepMs + 1);
  TEST_ASSERT_EQUAL(1, (int)p.dropped.size());
  TEST_ASSERT_EQUAL(0, k.size());
  k.keep("1001", kLine, TgSend::NotSent, 0, e);
  p.answer = TgSend::Ok;
  p.run(k, 15000);
  TEST_ASSERT_EQUAL(1, (int)p.sent.size());
  TEST_ASSERT_EQUAL(0, k.size());
}

void test_a_refusal_drops_at_once() {
  KeptLines k;
  KeptLines::Kept e;
  k.keep("1001", kLine, TgSend::NotSent, 0, e);
  Pump p;
  p.answer = TgSend::Refused;
  p.run(k, 15000);
  TEST_ASSERT_EQUAL(1, (int)p.dropped.size());
  TEST_ASSERT_EQUAL(0, k.size());
}

void test_a_lost_answer_counts_as_the_drain_counts_it_the_first_send_included() {
  // The first send unconfirmed, the retry unconfirmed: kTgUnconfirmedCopies (2) reached: taken as delivered.
  KeptLines k;
  KeptLines::Kept e;
  TEST_ASSERT_TRUE(k.keep("1001", kLine, TgSend::Unconfirmed, 0, e));
  Pump p;
  p.answer = TgSend::Unconfirmed;
  for (uint32_t t = 15000; t <= KeptLines::kKeepMs; t += 15000) p.run(k, t);
  TEST_ASSERT_EQUAL(1, (int)p.sends.size());   // one copy more, never sixty
  TEST_ASSERT_EQUAL(1, (int)p.sent.size());
  TEST_ASSERT_EQUAL(0, k.size());
}

void test_cleared_when_the_chat_answers_or_the_owner_writes() {
  KeptLines k;
  KeptLines::Kept e;
  k.keep("1001", kLine, TgSend::NotSent, 0, e);
  TEST_ASSERT_TRUE(k.clear("1001"));
  TEST_ASSERT_FALSE(k.clear("1001"));
  Pump p;
  p.run(k, 15000);
  TEST_ASSERT_EQUAL(0, (int)p.sends.size());
}

void test_a_chat_no_longer_allowed_is_never_sent_to() {
  KeptLines k;
  KeptLines::Kept e;
  k.keep("2002", kLine, TgSend::NotSent, 0, e);
  Pump p;
  p.notAllowed = "2002";
  p.run(k, 15000);
  TEST_ASSERT_EQUAL(0, (int)p.sends.size());
  TEST_ASSERT_EQUAL(1, (int)p.dropped.size());
}

void setUp() {}
void tearDown() {}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_first_ok_or_refused_keeps_nothing);
  RUN_TEST(test_one_entry_a_chat_even_with_an_empty_slot_before_it);
  RUN_TEST(test_two_chats_and_eviction_says_whom);
  RUN_TEST(test_retried_every_15_s_until_taken_and_dropped_after_15_min);
  RUN_TEST(test_a_refusal_drops_at_once);
  RUN_TEST(test_a_lost_answer_counts_as_the_drain_counts_it_the_first_send_included);
  RUN_TEST(test_cleared_when_the_chat_answers_or_the_owner_writes);
  RUN_TEST(test_a_chat_no_longer_allowed_is_never_sent_to);
  return UNITY_END();
}
