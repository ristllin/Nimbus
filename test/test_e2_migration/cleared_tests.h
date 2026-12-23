#pragma once
// Lane E2-SML3, item 32: what engine 2 held for a chat after a /clear (a message a device line answered, a text sent here
// from another chat) comes into the conversation that /clear started, once; nothing from before it does. Included by
// main.cpp after its Device, stored() and searched().
namespace cleared {

const uint32_t kH = kEpoch0 / 3600;   // the hour of the turns below: a row and its message are of one time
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
    TEST_ASSERT_TRUE(dev.say(text, dev.old.next - 1).ok());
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
// where it starts; with no such row the newest message its log mirrors does, and what is held after that comes in.
static void test_a_conversation_with_no_marker_starts_at_its_clear_row() {
  for (const bool row : {true, false}) {
    Chat c;
    (void)c.start();
    c.row(kHis, "BEFORE");
    c.clear(row);
    c.turn("good morning");
    c.row(kHis, "buy two lemons");
    c.dropMarker();
    TEST_ASSERT_EQUAL(1u, c.start());
    TEST_ASSERT_EQUAL(1u, c.shown("buy two lemons"));
    TEST_ASSERT_EQUAL(0u, count(c.dev.lastBody(), "BEFORE"));
    c.row(kSent, "Dinner is at eight");
    TEST_ASSERT_EQUAL(1u, c.start());
    TEST_ASSERT_EQUAL(1u, c.shown("Dinner is at eight"));
  }
}

// N13: more rows than one look covers lie after the /clear before the first look takes place: the binding booted while the
// index was being read in and stayed, or the version came later. What is held then still comes in, and nothing of before
// the /clear does.
static void test_a_first_look_long_after_the_clear_starts_at_the_conversations_own_newest_message() {
  for (const Row& r : {kHis, kSent})
    for (const int turns : {21, 131})
      for (const bool lateIndex : {true, false}) {
        const std::string what = r.tags + ", " + std::to_string(turns) + " turns, " + (lateIndex ? "the index was late" : "no marker");
        Chat c;
        (void)c.start();
        c.row(r, "BEFORE");
        c.dev.indexWhole = !lateIndex;
        c.clear();
        for (int i = 0; i < turns; ++i) c.turn("line " + std::to_string(i));
        c.dev.indexWhole = true;
        if (!lateIndex) c.dropMarker();
        c.row(r, "pay the rent on Friday");
        TEST_ASSERT_EQUAL_MESSAGE(1u, c.start(), what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("pay the rent on Friday"), what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0u, count(c.dev.lastBody(), "BEFORE"), what.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0u, c.start(), what.c_str());
      }
}

// N14: a marker that does not read at one start, one that is gone, one that is damaged or empty: what came in once is not
// brought in again, and what is held after it still comes.
void markerFault(const std::string& fault, int turnsAfter, bool his, bool turnBefore) {
  const std::string what = fault + ", " + std::to_string(turnsAfter) + " turns after the import" + (his ? "" : ", a sent text alone") +
                           (turnBefore ? "" : ", he had not written yet");
  Chat c;
  (void)c.start();
  c.clear();
  if (turnBefore) c.turn("good morning");
  if (his) c.row(kHis, "buy two lemons");
  c.dev.old.row("user", orch::MsgKind::Message, "EARLIER", kH, "from:Owner");   // the way back and forward again
  c.row(kSent, "Dinner is at eight");
  TEST_ASSERT_EQUAL_MESSAGE(his ? 2u : 1u, c.start(), what.c_str());
  for (int i = 0; i < turnsAfter; ++i) c.turn("line " + std::to_string(i));
  const std::string marker = "/mem/tx/" + c.key() + "/migrated.json";
  TEST_ASSERT_TRUE(c.dev.card.files.count(marker) > 0);
  const std::string kept = c.dev.card.files[marker];
  const bool unread = fault == "unread";
  c.dev.card.markerUnread = unread;
  if (fault == "gone") c.dev.card.files.erase(marker);
  if (fault == "damaged") c.dev.card.files[marker] = "{\"v\":1,\"hi\":7,";
  if (fault == "empty") c.dev.card.files[marker].clear();
  TEST_ASSERT_EQUAL_MESSAGE(0u, c.start(), what.c_str());
  TEST_ASSERT_FALSE_MESSAGE(c.dev.binding->importPending(), what.c_str());   // it answers all the same
  if (unread) TEST_ASSERT_EQUAL_STRING_MESSAGE(kept.c_str(), c.dev.card.files[marker].c_str(), what.c_str());
  c.turn("are you there?");
  c.dev.card.markerUnread = false;
  c.row(kHis, "and a loaf of bread");
  TEST_ASSERT_EQUAL_MESSAGE(1u, c.start(), what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(his, c.shown("buy two lemons"), what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1u, count(c.dev.lastBody(), "Dinner is at eight"), what.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1u, count(c.dev.lastBody(), "and a loaf of bread"), what.c_str());
}
static void test_a_marker_that_cannot_be_read_brings_nothing_in_twice() {
  for (const char* fault : {"unread", "gone", "damaged", "empty"})
    for (const int turnsAfter : {0, 2})
      for (const bool his : {true, false})
        for (const bool turnBefore : {true, false}) markerFault(fault, turnsAfter, his, turnBefore);
}

// N15: right after a /clear the card goes away, the person talks for a day on the internal flash, the card comes back: that
// day is the current conversation, because the card's own holds nothing yet but the marker of its /clear. The flash tier
// numbers its rows for itself (from the same number here): neither its marker nor a number its items name is taken for a
// row of the card's, so nothing of before the /clear comes in, and what is held from then on does.
static void test_a_day_without_the_card_after_a_clear_goes_on_and_brings_nothing_old_back() {
  for (const bool evidence : {true, false})   // the device knows that the card holds the memories, or not (then flash has a marker)
    for (const int since : {0, 300}) {        // rows on the card after its /clear row: beyond the look or not
      const std::string what = std::string(evidence ? "held, " : "no evidence, ") + std::to_string(since) + " rows since";
      Chat c;
      (void)c.start();
      for (int i = 0; i < 3; ++i)   // the flash tier's rows get these numbers too
        stored(c.dev.old, "user", orch::MsgKind::Message, "BEFORE" + std::to_string(i), kH - 40, kHis.tags);
      c.clear();
      for (int i = 0; i < since; ++i) stored(c.dev.old, "tool", orch::MsgKind::ToolOutput, "{}", kH, "e2");
      Device& d = c.dev;
      d.onFlash = true;
      d.held = evidence;
      TEST_ASSERT_TRUE_MESSAGE(d.boot(currentKey(d.flashFiles)).ok(), what.c_str());
      for (const char* text : {"hello", "my parking spot is 77B"}) {
        stored(d.flashOld, "user", orch::MsgKind::Message, text, kH, plain::ownerRowTags("Owner", true));
        TEST_ASSERT_TRUE_MESSAGE(d.say(text, d.flashOld.next - 1).ok(), what.c_str());
      }
      TEST_ASSERT_EQUAL_MESSAGE(!evidence, flashHoldsMarker(d.flash), what.c_str());
      TEST_ASSERT_FALSE_MESSAGE(startWithCard(d, ""), what.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE("1001_c2", currentKey(d.files).c_str(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0u, d.binding->migration().imported, what.c_str());
      TEST_ASSERT_TRUE_MESSAGE(d.binding->migrationStatus().ok(), what.c_str());
      c.g = 2;
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("my parking spot is 77B"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0u, count(d.lastBody(), "BEFORE"), what.c_str());
      c.row(kHis, "buy two lemons");
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.start(), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1u, c.shown("buy two lemons"), what.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0u, count(d.lastBody(), "BEFORE"), what.c_str());
    }
}

// U12: the internal flash refuses a removal while its conversation goes to the card (or the power is cut there), after
// `removals` of them, perhaps with one more start without the card before the next one with it. The marker the flash tier
// wrote is never on the card, so nothing of before the /clear comes in, and the day's talk is there once.
void carryCutAt(int removals, bool anotherStart) {
  const std::string what = std::to_string(removals) + " removals" + (anotherStart ? ", another start without the card" : "");
  Chat c;
  (void)c.start();
  c.row(kHis, "BEFORE");
  c.clear();
  Device& d = c.dev;
  d.onFlash = true;   // no sign of a card: the import runs over the flash tier's own store, and leaves its marker there
  TEST_ASSERT_TRUE_MESSAGE(d.boot(currentKey(d.flashFiles)).ok(), what.c_str());
  TEST_ASSERT_TRUE_MESSAGE(d.say("my parking spot is 77B").ok(), what.c_str());
  TEST_ASSERT_TRUE_MESSAGE(flashHoldsMarker(d.flash), what.c_str());
  d.flash.removesLeft = removals;
  (void)plain::carryConversations(d.flashFiles, d.files, flashFolders(d.flash));
  for (int again = 0; again < 2; ++again) {
    for (const auto& kv : d.card.files)
      TEST_ASSERT_FALSE_MESSAGE(has(kv.first, "_c2/migrated.json") && !again, (what + ": " + kv.first).c_str());
    if (!again && anotherStart) TEST_ASSERT_TRUE_MESSAGE(d.boot(currentKey(d.flashFiles)).ok(), what.c_str());
    d.flash.removesLeft = -1;
    if (again || anotherStart) (void)plain::carryConversations(d.flashFiles, d.files, flashFolders(d.flash));
    d.onFlash = false;
    TEST_ASSERT_TRUE_MESSAGE(d.boot(currentKey(d.files)).ok(), what.c_str());
    TEST_ASSERT_TRUE_MESSAGE(d.say("where did I park?").ok(), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1u, count(d.lastBody(), "my parking spot is 77B"), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0u, count(d.lastBody(), "BEFORE"), what.c_str());
  }
}
static void test_a_carry_that_cannot_clear_the_flash_brings_nothing_old_back() {
  for (int removals = 0; removals < 6; ++removals)
    for (const bool anotherStart : {true, false}) carryCutAt(removals, anotherStart);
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
  RUN_TEST(test_a_first_look_long_after_the_clear_starts_at_the_conversations_own_newest_message);
  RUN_TEST(test_a_marker_that_cannot_be_read_brings_nothing_in_twice);
  RUN_TEST(test_a_day_without_the_card_after_a_clear_goes_on_and_brings_nothing_old_back);
  RUN_TEST(test_a_carry_that_cannot_clear_the_flash_brings_nothing_old_back);
  RUN_TEST(test_a_refusal_after_a_clear_never_keeps_the_chat_from_answering);
  RUN_TEST(test_search_says_before_clear_of_what_was_before_it);
  RUN_TEST(test_the_newest_clear_row_is_found_among_the_last_rows);
}

}  // namespace cleared
