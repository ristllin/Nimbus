#pragma once
// Lane E2-SML3, item 32: what engine 2 held for a chat after a /clear (a message a device line answered, a text sent here
// from another chat) comes into the conversation that /clear started, once; nothing from before it does. Included by
// main.cpp after its Device, stored() and searched().
namespace cleared {

const uint32_t kH = kHour0 + 4;
struct Row {
  const char* role;
  std::string tags;
};
const Row kHis{"user", plain::ownerRowTags("Owner", false)};
const Row kSent{"assistant", "via:telegram,e2h,turn:m00000090"};
const Row kMarked{"assistant", "via:telegram,e2h,ev:out"};

struct Chat {
  Device dev;
  uint32_t g = 0;
  std::string key() const { return g ? std::string(kChat) + "_c" + std::to_string(g) : std::string(kChat); }
  void row(const Row& r, const std::string& text) { stored(dev.old, r.role, orch::MsgKind::Message, text, kH, r.tags); }
  uint32_t start() {   // a restart
    const plain::Status st = dev.boot(key());
    TEST_ASSERT_TRUE_MESSAGE(st.ok(), st.where);
    TEST_ASSERT_FALSE(dev.binding->unloaded());
    return dev.binding->migration().imported;
  }
  // The device's /clear (orchestrator_plain.cpp clearChat): the number, the row, then the new conversation's start.
  void clear(bool withRow = true) {
    TEST_ASSERT_TRUE(plain::storeGeneration(dev.files, kChat, ++g));
    if (withRow) stored(dev.old, "system", orch::MsgKind::Message, "conversation cleared", kH, "ev:clear,e2");
    (void)start();
  }
  void turn(const std::string& text) {   // his message answered by a turn, and the rows it leaves
    stored(dev.old, "user", orch::MsgKind::Message, text, kH, plain::ownerRowTags("Owner", true));
    TEST_ASSERT_TRUE(dev.say(text).ok());
    stored(dev.old, "assistant", orch::MsgKind::Message, "Noted.", kH, "e2,turn:m00000100");
  }
  size_t shown(const std::string& words) {   // how often his next request carries the words
    turn("and now?");
    return count(dev.lastBody(), words);
  }
  void dropMarker() {   // as a conversation of a build before this lane
    for (auto it = dev.card.files.begin(); it != dev.card.files.end();)
      it = has(it->first, "/" + key() + "/migrated.json") ? dev.card.files.erase(it) : std::next(it);
  }
};

static void test_what_was_held_after_a_clear_comes_into_that_conversation_once() {
  for (const Row& r : {kHis, kSent, kMarked})
    for (const uint32_t clears : {1u, 2u}) {
      const std::string what = r.tags + ", after /clear " + std::to_string(clears);
      Chat c;
      seed(c.dev);   // the earlier engine ran here
      (void)c.start();
      c.turn("good morning");
      for (uint32_t i = 0; i < clears; ++i) {
        c.row(r, "BEFORE" + std::to_string(i));
        c.clear();
        TEST_ASSERT_EQUAL_MESSAGE(0u, c.dev.binding->migration().imported, what.c_str());
      }
      TEST_ASSERT_EQUAL_MESSAGE(0u, c.shown("BEFORE"), what.c_str());
      c.row(r, "buy two lemons");
      c.dev.old.row("user", orch::MsgKind::Message, "EARLIER", kH, "from:Owner");   // the way back and forward again
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.start(), what.c_str());
      TEST_ASSERT_EQUAL(0, c.dev.binding->migration().asks);
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("buy two lemons"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0u, count(c.dev.lastBody(), "BEFORE") + count(c.dev.lastBody(), "EARLIER"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0u, earlierLines(c.dev.lastBody()), what.c_str());
      const char* note = "1 earlier message was sent here from another conversation.";
      TEST_ASSERT_EQUAL_MESSAGE(r.role == std::string("assistant"), count(c.dev.lastBody(), note), what.c_str());
      for (int i = 0; i < 2; ++i) TEST_ASSERT_EQUAL_MESSAGE(0u, c.start(), what.c_str());   // once
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("buy two lemons"), what.c_str());
      c.clear();   // the next conversation has none of it
      TEST_ASSERT_EQUAL_MESSAGE(0u, c.shown("buy two lemons"), what.c_str());
    }
}

// A conversation a build before this lane left: no marker, its own turns in the log. The chat's newest /clear row says
// where it starts; with no such row nothing that is there comes in, and what is held from then on does.
static void test_a_conversation_with_no_marker_starts_at_its_clear_row() {
  for (const bool row : {true, false}) {
    Chat c;
    (void)c.start();
    c.row(kHis, "BEFORE");
    c.clear(row);
    c.turn("good morning");
    c.row(kHis, "buy two lemons");
    c.dropMarker();
    TEST_ASSERT_EQUAL(row ? 1u : 0u, c.start());
    TEST_ASSERT_EQUAL(row ? 1u : 0u, c.shown("buy two lemons"));
    TEST_ASSERT_EQUAL(0u, count(c.dev.lastBody(), "BEFORE"));
    c.row(kSent, "Dinner is at eight");
    TEST_ASSERT_EQUAL(1u, c.start());
    TEST_ASSERT_EQUAL(1u, c.shown("Dinner is at eight"));
  }
}

// The marker or an item the card refuses, or an index not yet whole: the chat answers all the same unless a batch had
// begun, and what was held comes in once when the card or the index is back.
static void test_a_refusal_after_a_clear_never_keeps_the_chat_from_answering() {
  for (const char* fault : {"marker", "index"}) {
    Chat c;
    (void)c.start();
    c.dev.card.refuseMarker = fault == std::string("marker");
    c.dev.indexWhole = fault != std::string("index");
    c.clear();
    c.row(kHis, "buy two lemons");
    TEST_ASSERT_EQUAL_MESSAGE(0u, c.start(), fault);
    TEST_ASSERT_FALSE_MESSAGE(c.dev.binding->importPending(), fault);
    c.dev.sent.clear();
    c.turn("are you there?");
    TEST_ASSERT_EQUAL_STRING_MESSAGE(c.dev.answer.c_str(), c.dev.sent.at(0).c_str(), fault);
    c.dev.card.refuseMarker = false;
    c.dev.indexWhole = true;
    TEST_ASSERT_EQUAL_MESSAGE(1u, c.start(), fault);
    TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("buy two lemons"), fault);
    TEST_ASSERT_EQUAL_MESSAGE(0u, c.start(), fault);
  }
}

// "before /clear" is said of what was: the rows up to that /clear, not of one written after it; and one that came into
// the conversation is shown once, as its item.
static void test_search_says_before_clear_of_what_was_before_it() {
  for (const Row& r : {kHis, kSent}) {
    Chat c;
    (void)c.start();
    c.turn("good morning");
    const std::string oldRow = tx::rowIdString(c.dev.old.next);
    c.row(r, "lemons, the old list");
    c.clear();
    c.turn("hello");
    const std::string newRow = tx::rowIdString(c.dev.old.next);
    c.row(r, "lemons, the new list");
    const auto view = [&c](const std::string& id) { return historyAnswer(c.dev, "view", "{\"id\":\"" + id + "\"}", true); };
    TEST_ASSERT_TRUE(has(view(oldRow), "before /clear") && has(view(oldRow), "the old list"));
    TEST_ASSERT_TRUE(!has(view(newRow), "before /clear") && has(view(newRow), "the new list"));
    for (const bool taken : {false, true}) {
      if (taken) TEST_ASSERT_EQUAL(1u, c.start());
      const std::string found = searched(c.dev, "lemons", true);
      TEST_ASSERT_EQUAL_MESSAGE(1u, count(found, "the old list"), found.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1u, count(found, "the new list"), found.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1u, count(found, "before /clear"), found.c_str());
      const size_t old = found.find("the old list"), label = found.find("before /clear");
      TEST_ASSERT_TRUE_MESSAGE(label < old && found.find('\n', label) > old, found.c_str());   // on the old one's line
    }
    c.clear();   // now both were
    TEST_ASSERT_EQUAL(2u, count(searched(c.dev, "lemons", true), "before /clear"));
  }
}

// The newest /clear row among the chat's last kClearRows, either engine's; none there: 0. The newest row beside it.
static void test_the_newest_clear_row_is_found_among_the_last_rows() {
  const auto clear = [](OldEngine& old) {
    tx::EpisodicRowSource src(kChat, [&old](const orch::MsgQuery& q, orch::EpiQueryInfo& info) { return old.store.query(q, &info); });
    uint64_t id = 0, row = 99;
    TEST_ASSERT_TRUE(src.newest(id, &row).ok());
    TEST_ASSERT_EQUAL_UINT64(old.next - 1, id);
    return row;
  };
  const auto lines = [](OldEngine& old, size_t n) {
    for (size_t i = 0; i < n; ++i) old.row("user", orch::MsgKind::Message, "line " + std::to_string(i), kH, "ev:clears,e2");
  };
  OldEngine old;
  lines(old, 1);
  TEST_ASSERT_EQUAL_UINT64(0, clear(old));
  for (const char* tags : {"ev:clear", "ev:clear,e2"}) {
    const uint64_t at = old.next;
    old.row("system", orch::MsgKind::Message, "conversation cleared", kH, tags);
    old.row("system", orch::MsgKind::Message, "conversation cleared", kH, tags, "2002");   // another chat's
    lines(old, tx::kClearRows - 1);
    TEST_ASSERT_EQUAL_UINT64(at, clear(old));
    lines(old, 1);
    TEST_ASSERT_EQUAL_UINT64(0, clear(old));
  }
}

void run() {
  RUN_TEST(test_what_was_held_after_a_clear_comes_into_that_conversation_once);
  RUN_TEST(test_a_conversation_with_no_marker_starts_at_its_clear_row);
  RUN_TEST(test_a_refusal_after_a_clear_never_keeps_the_chat_from_answering);
  RUN_TEST(test_search_says_before_clear_of_what_was_before_it);
  RUN_TEST(test_the_newest_clear_row_is_found_among_the_last_rows);
}

}  // namespace cleared
