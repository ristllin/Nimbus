// Lane E2-CURG: what the device keeps between two messages right after a summary, on the real binding, in every chat it keeps: a
// Telegram chat, the page's, and the conversation either starts with /clear. A notice, a routine's result and a line the chat
// was owed each belong to the newest turn, whatever was stored last, and the conversation goes on being answered and summarized.
// Included by main.cpp.
#pragma once

namespace afs {

struct Talk {
  Device dev;
  std::string chat;
  int said = 0, summaries = 0;
  uint64_t row = 40;
  std::string model = "claude-haiku-5-5";

  Talk(const std::string& key, const std::string& id, bool cumulo = false) : chat(id) {
    dev.chatId = id;
    if (cumulo) dev.provider = "cumulo", model = "anthropic/claude-sonnet-5-5";
    dev.moreCfg = [](plain::ChatBindingConfig& c) { c.profile = tx::Profile::Tight; };
    dev.model.respondWith([this](const sp::Recorded& r, size_t) {
      if (!r.answerSchema) return sp::say("ok");
      return sp::say("+F The person goes on, part " + std::to_string(++summaries) + ".");
    });
    boot(key);
  }
  void boot(const std::string& key) { TEST_ASSERT_TRUE(dev.boot(model, key).ok()); }
  void say() {
    dev.ms += 60000;
    const size_t sent = dev.sent.size();
    const std::string what = chat + " message " + std::to_string(++said);
    TEST_ASSERT_TRUE_MESSAGE(dev.say("message " + std::to_string(said) + " " + std::string(1500, 'x')).ok(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(sent + 1, dev.sent.size(), what.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE((chat + "|ok").c_str(), dev.sent.back().c_str(), what.c_str());
  }
  // /compact as the device runs it, its answer kept as a notice, as every line of the device is.
  void compact() {
    TEST_ASSERT_TRUE(dev.binding->compactNow().ok());
    notice(dev.sent.back().substr(chat.size() + 1));
  }
  void notice(const std::string& words) { TEST_ASSERT_TRUE(dev.binding->appendNotice(words, at(), 0, ++row, false).ok()); }
  void routine() { TEST_ASSERT_TRUE(dev.binding->ownerSink().append("Routine brief: dry until nine.", at()).ok()); }
  void owed() { dev.owed = plain::noticesToReplay({ntc1::noticeRow(++row, "Battery low.", at())}); }   // stored by the next message, before it
  uint64_t at() { return dev.platform.nowEpoch(); }

  // The numbers as they stand on the card never fall: no note went behind the turn it stands after.
  void numbersRise(const std::string& what) {
    const tx::TxArena& a = *dev.binding->arena();
    uint32_t newest = 0;
    for (size_t i = 0; i < a.count(); ++i) {
      const char* line = nullptr;
      size_t len = 0;
      tx::Item it;
      TEST_ASSERT_TRUE(a.line(i, line, len).ok() && tx::decodeLine(line, len, it).ok());
      if (!it.turn) continue;
      TEST_ASSERT_TRUE_MESSAGE(it.turn >= newest, (what + ": a note has the number " + std::to_string(it.turn) + " behind turn " + std::to_string(newest)).c_str());
      newest = it.turn;
    }
  }
};

void test_curg_notes_after_a_summary_in_every_chat() {
  const std::pair<const char*, const char*> chats[] = {{"1001", "1001"}, {"web", "web"}, {"1001_c1", "1001"}, {"web_c2", "web"}};
  for (const auto& c : chats) {
    Talk t(c.first, c.second);
    t.notice("The first thing in this conversation.");   // nothing was said yet
    for (int round = 0; round < 12; ++round) {
      const std::string what = std::string(c.first) + " round " + std::to_string(round);
      for (int i = 0; i < 5; ++i) t.say();
      if (round % 2) t.compact();
      if (round % 3 == 0) t.notice("Spending alert.");
      if (round % 3 == 1) t.routine();
      if (round % 3 == 2) t.owed(), t.say();
      t.numbersRise(what);
      if (round % 4 == 3) t.boot(c.first), t.routine(), t.numbersRise(what + ", started again");
    }
    TEST_ASSERT_TRUE_MESSAGE(t.summaries >= 6, std::to_string(t.summaries).c_str());
  }
}

// Routine results alone stand in a new conversation, more of them than a request over a Cumulo key holds; then his first words.
void test_curg_notes_before_the_first_message_in_every_chat() {
  const std::pair<const char*, const char*> chats[] = {{"1001", "1001"}, {"web", "web"}, {"1001_c1", "1001"}, {"web_c2", "web"}};
  for (const auto& c : chats)
    for (const auto& night : {std::pair<int, size_t>{2, 45000}, std::pair<int, size_t>{30, 3000}}) {
      Talk t(c.first, c.second, true);
      for (int i = 0; i < night.first; ++i)
        TEST_ASSERT_TRUE(t.dev.binding->ownerSink().append("Routine brief: " + std::string(night.second, 'b'), t.at()).ok());
      for (int i = 0; i < 3; ++i) t.say();
      t.numbersRise(c.first);
    }
}

void run() {
  RUN_TEST(test_curg_notes_after_a_summary_in_every_chat);
  RUN_TEST(test_curg_notes_before_the_first_message_in_every_chat);
}

}  // namespace afs
