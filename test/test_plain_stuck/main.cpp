// Lane E2-CURG: a conversation never stops being summarized and never stops being answered.
//
// The fault (a board, 2 Jan 2027; in every version from v6.0.0 to v6.5.1): a note the device keeps between two messages (a
// notice, a routine's result, the answer to /compact) took its turn number from the newest stored item. Right after a summary
// that item is the summary, which has no turn, so the note got turn 1, behind dozens of newer turns. From then on nothing
// could be left out of a request and nothing could be summarized, and once the conversation was over its size every message,
// "Hello" too, was answered with "that was too much to send at once".
#include "cards.h"
#include "random.h"
#include "rig.h"

using namespace stuck;

void setUp() {
  logLines().clear();
  agent::hlog::setSink([](const char* line) { logLines().push_back(line); });
}
void tearDown() { agent::hlog::setSink(nullptr); }

// ---- the four arms (the host's picture of the board's fault) --------------------------------------------------------------

// A summary of the first two turns, stored as the summarizer's step stores it: a row with no turn, the newest on the card.
static void summaryOfTwo(Talk& t) {
  tx::HeadState* head = t.b.engine->head();
  tx::ArenaEntry e;
  uint64_t thru = 0;
  for (size_t i = 0; i < t.b.arena->count(); ++i)
    if (t.b.arena->header(i, e).ok() && e.turn == 2) thru = e.q;
  tx::DigestEntry g;
  g.day = "2026-11-17";
  g.text = "Summary of the first two turns.";
  g.thru = thru;
  g.q = std::max(head->nextQ, t.b.arena->lastQ() + 1);
  tx::Item item;
  std::string line;
  tx::StoreState st = tx::StoreState::NotStored;
  TEST_ASSERT_TRUE(tx::digestItem(g, 0, t.b.epoch, item).ok() && tx::encodeLine(item, line).ok());
  TEST_ASSERT_TRUE(t.b.log->appendLine(line.data(), line.size(), st).ok());
  head->nextQ = g.q + 1;
  head->thru = thru;
  TEST_ASSERT_TRUE(t.b.arena->dropThrough(thru).ok() && t.b.arena->appendLine(line.data(), line.size()).ok());
}

// Eight short messages, a summary or none, a notice or none, then a conversation three times as long as a request may be, with
// the ladder alone (no summaries at all) and as the product runs: every message is answered.
static void test_a_notice_after_a_summary_never_stops_the_answers() {
  for (int arm = 0; arm < 8; ++arm) {
    Talk t;
    t.b.profile = tx::kDefaultProfile;
    t.b.compaction = t.b.driverInHand = arm >= 4;
    for (int i = 0; i < 8; ++i) (void)t.next(5);
    if (arm & 1) summaryOfTwo(t);
    if (arm & 2) t.note("A notice between two messages.");
    for (int i = 0; i < 40; ++i) mustAnswer(t.next(6000), t.cap(), "arm " + std::to_string(arm) + " message " + std::to_string(i));
    if (arm & 2) TEST_ASSERT_TRUE(t.b.arena->count() > 0);
  }
}

// ---- /compact, whose own answer is kept right after the summary -------------------------------------------------------------

static void test_compact_then_sixty_messages() {
  Talk t;
  for (int i = 0; i < 12; ++i) (void)t.next(1500);
  const size_t before = t.folds();
  t.compact();
  TEST_ASSERT_TRUE_MESSAGE(t.folds() > before, "/compact wrote no summary");
  TEST_ASSERT_EQUAL_MESSAGE(t.newestReal(), t.turnOfLast(), "the notice after the summary has the newest turn's number");
  const size_t after = t.folds();
  for (int i = 0; i < 60; ++i) mustAnswer(t.next(1500), t.cap(), "message " + std::to_string(i) + " after /compact");
  const std::string n = std::to_string(t.folds() - after) + " summaries in sixty messages";
  TEST_ASSERT_TRUE_MESSAGE(t.folds() >= after + 5, n.c_str());
}

// What the board had: two notes, each right after a summary. Before, both were read as turn 1, everything between them as one
// turn that never ends, and every message from the thirty-fifth on was refused for good.
static void test_compact_twice_then_sixty_messages() {
  for (size_t cap : {30000u, 85000u}) {
    Talk t;
    t.b.bodyCapLimit = cap;
    for (int i = 0; i < 10; ++i) (void)t.next(900);
    t.compact();
    for (int i = 0; i < 3; ++i) (void)t.next(900);
    t.compact();
    const size_t after = t.folds();
    TEST_ASSERT_EQUAL_MESSAGE(2, after, "/compact wrote no summary");
    for (int i = 0; i < 60; ++i) mustAnswer(t.next(1500), t.cap(), "message " + std::to_string(i) + " after the second /compact");
    TEST_ASSERT_TRUE_MESSAGE(t.folds() >= after + 5, std::to_string(t.folds() - after).c_str());
  }
}

// The summary a quiet quarter of an hour writes, then the night's routine result.
static void test_a_summary_between_two_messages_then_a_routine_result() {
  Talk t;
  int right = 0;   // results that came right after a summary
  t.b.world.files["long.txt"] = std::string(12000, 'f');
  for (int i = 0; i < 60; ++i) {   // every fifth reads a long file, so the turn ends past the mark and the quiet time folds
    mustAnswer(t.next(1500, i % 5 == 4 ? "read the long file" : ""), t.cap(), "message " + std::to_string(i));
    if (i % 5 != 4) continue;
    t.idle();
    tx::ArenaEntry e;
    TEST_ASSERT_TRUE(t.b.arena->header(t.b.arena->count() - 1, e).ok());
    right += e.kind == tx::ItemKind::Digest;
    t.note("Routine brief: dry until nine.", tx::NoteClass::Routine);
    TEST_ASSERT_EQUAL(t.newestReal(), t.turnOfLast());
  }
  TEST_ASSERT_TRUE_MESSAGE(right >= 3, std::to_string(right).c_str());
  TEST_ASSERT_TRUE_MESSAGE(t.folds() >= 6, std::to_string(t.folds()).c_str());
}

// Notes alone stand before the first message of a conversation (a new one, or one /clear began): a night of routine results.
// They are a turn of their own, so they are left out when they do not fit beside his first words. Before, they had that
// message's number, and what has the number of the message being answered is never left out: his first message was refused.
static void test_notes_before_the_first_message_never_stop_it() {
  const std::pair<int, size_t> nights[] = {{30, 3000}, {2, 45000}, {1, 47000}, {20, 3000}, {3, 200}};
  for (const auto& night : nights)
    for (tx::Profile profile : {tx::kDefaultProfile, tx::Profile::Tight})
      for (bool restarted : {false, true}) {
        Talk t;
        t.b.profile = profile;
        for (int i = 0; i < night.first; ++i)
          t.note("Routine brief " + std::to_string(i) + ": " + std::string(night.second, 'b'), tx::NoteClass::Routine);
        if (restarted) t.restart();
        const std::string what = std::to_string(night.first) + " notes of " + std::to_string(night.second) + " B" + (restarted ? ", restarted" : "");
        mustAnswer(t.next(5), t.cap(), what + ", the first message");
        TEST_ASSERT_EQUAL_MESSAGE(2, t.turnOfLast(), what.c_str());
        const bool fits = (size_t)night.first * night.second < 70000;
        TEST_ASSERT_EQUAL_MESSAGE(!fits, has(t.lastBody(), "earlier turns"), (what + ": what was left out is named, and only then").c_str());
        TEST_ASSERT_EQUAL_MESSAGE(fits, has(t.lastBody(), "Routine brief 0: "), what.c_str());
        const std::string first = t.lastBody();
        mustAnswer(t.next(5), t.cap(), what + ", the second message");
        const size_t fresh = nimbus_test::newBytes(first, t.lastBody());
        TEST_ASSERT_TRUE_MESSAGE(fresh < 1000, (what + ": " + std::to_string(fresh) + " B new in the second request").c_str());
        for (int i = 0; i < 40; ++i) mustAnswer(t.next(1500), t.cap(), what + ", later message " + std::to_string(i));
        if (profile == tx::Profile::Tight) TEST_ASSERT_TRUE_MESSAGE(t.folds() >= 2, what.c_str());
        mustKeepOrder(t, what);
      }
}

// The line for a conversation that is not summarized any more is not said of one that only has a small request and long
// messages: nothing may go yet, and nothing has to.
static void test_a_small_request_alone_is_no_reason_for_the_log_line() {
  for (uint32_t seed = 1; seed <= 12; ++seed) {
    std::mt19937 rng(seed);
    Talk t;
    t.b.bodyCapLimit = seed % 2 ? 12000 : 16000;
    for (int i = 0; i < 24; ++i) mustAnswer(t.next(100 + rng() % 3000), t.cap(), "seed " + std::to_string(seed) + " message " + std::to_string(i));
    TEST_ASSERT_EQUAL_MESSAGE(0, logged("due and no summary"), ("seed " + std::to_string(seed)).c_str());
  }
}

static void test_random_conversations_are_always_answered_and_summarized() {
  for (uint32_t seed = 1; seed <= 120; ++seed) randomTalk(seed, 40);
  for (uint32_t seed = 201; seed <= 260; ++seed) randomTalk(seed, 25, true);
}

// ---- the numbers of notes, and of the turn a summary of results falls into ----------------------------------------------------

// Whatever was stored last, a note between two turns belongs to the newest one: in an empty conversation, right after a summary,
// after a restart, and when a summary holds every turn there was (a conversation of helpers' reports alone).
static void test_a_note_gets_the_newest_turns_number() {
  Talk empty;
  empty.note("The first thing in this conversation.");
  TEST_ASSERT_EQUAL(1, empty.turnOfLast());
  mustAnswer(empty.next(5), empty.cap(), "the first message after a note");
  empty.note("Another.");
  TEST_ASSERT_EQUAL(empty.newestReal(), empty.turnOfLast());

  Talk t;
  for (int i = 0; i < 12; ++i) (void)t.next(1500);
  for (int i = 0; i < 3; ++i) {
    t.compact();
    TEST_ASSERT_EQUAL_MESSAGE(t.newestReal(), t.turnOfLast(), "after a summary");
    t.restart();
    t.note("After the restart.");
    TEST_ASSERT_EQUAL_MESSAGE(t.newestReal(), t.turnOfLast(), "after a restart");
    (void)t.next(1500);
  }

  Talk reports;
  for (int i = 0; i < 6; ++i) mustAnswer(reports.report("[the helper's report] " + std::string(2000, 'r')), reports.cap(), "report");
  TEST_ASSERT_TRUE(reports.b.turnDriver->requestManual());
  reports.idle(0);
  tx::ArenaEntry e;
  for (size_t i = 0; i < reports.b.arena->count(); ++i)
    TEST_ASSERT_TRUE_MESSAGE(reports.b.arena->header(i, e).ok() && e.turn == 0, "a turn is left: this case shows nothing");
  reports.restart();
  reports.note("After the restart.");
  TEST_ASSERT_EQUAL(6, reports.turnOfLast());
  mustAnswer(reports.next(5), reports.cap(), "the message after it");
  TEST_ASSERT_EQUAL(7, reports.turnOfLast());
}

// The list of old results that show as stubs from now on is stored while a turn is open (seen on the board: the answer that
// came next was refused by the conversation and lost, with "That answer got too long for the device to keep").
static void test_old_results_become_stubs_inside_a_turn() {
  Talk t;
  t.b.profile = tx::kDefaultProfile;
  t.b.e2Settings = [] {
    tx::EngineSettings large;
    large.recentTokens = 60000;   // his largest recent part: no summary takes its text, so the results go first
    return large;
  };
  t.b.world.files["long.txt"] = std::string(7000, 'f');
  for (int i = 0; i < 60; ++i) mustAnswer(t.next(20, "read the long file"), t.cap(), "message " + std::to_string(i));
  TEST_ASSERT_TRUE_MESSAGE(logged("now show as stubs") > 0, "no such list was stored: this case shows nothing");
}

// ---- cards that are damaged already ----------------------------------------------------------------------------------------

// The stuck conversation of v6.5.1 goes on at its first message: answered, summarized again, no row on the card changed, and
// after that first request the next ones share their beginning as in any conversation, over a restart too.
static void test_the_stuck_card_of_v651_goes_on() {
  for (bool headFile : {true, false}) {
    Talk t;
    const std::string before = layStuckCard(t, headFile);
    mustAnswer(t.next(5), t.cap(), "the first message after the update");
    TEST_ASSERT_EQUAL_MESSAGE(4, t.folds(), "the summary that was due for so long");
    std::string last = t.lastBody();
    for (int i = 0; i < 4; ++i) {
      if (i == 2) t.restart();
      mustAnswer(t.next(200), t.cap(), "message " + std::to_string(i));
      const size_t fresh = nimbus_test::newBytes(last, t.lastBody());
      TEST_ASSERT_TRUE_MESSAGE(fresh < 1000, ("request " + std::to_string(i) + " shares no beginning: " + std::to_string(fresh) + " B new").c_str());
      last = t.lastBody();
    }
    for (int i = 0; i < 40; ++i) mustAnswer(t.next(1200), t.cap(), "later message " + std::to_string(i));
    TEST_ASSERT_TRUE_MESSAGE(t.folds() >= 7, std::to_string(t.folds()).c_str());
    TEST_ASSERT_TRUE_MESSAGE(firstSegment(t).compare(0, before.size(), before) == 0, "a row of the card was changed");
    mustKeepOrder(t, "the card after the update");
    TEST_ASSERT_EQUAL(0, logged("due and no summary"));
  }
}

// The same with a summarizer that never answers: every message is answered all the same, the oldest turns named as left out,
// and one line in the log says that summaries stay away; when it answers again, they go on.
static void test_the_stuck_card_is_answered_without_summaries_too() {
  Talk t;
  (void)layStuckCard(t, true);
  t.b.summarizer.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
  for (int i = 0; i < 12; ++i) {
    mustAnswer(t.next(900), t.cap(), "message " + std::to_string(i) + " with no summarizer");
    TEST_ASSERT_TRUE_MESSAGE(has(t.lastBody(), "earlier turns"), "what was left out is named");
    for (int n = t.said - 5; n <= t.said; ++n) TEST_ASSERT_TRUE_MESSAGE(has(t.lastBody(), markOf(n)), "one of his newest six is gone");
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, logged("due and no summary"), "said once");
  TEST_ASSERT_TRUE(logged("compact(1001): due and no summary, 3 times in a row: ") == 1);
  const size_t folds = t.folds();
  t.b.summarizer.respondWith([](const sp::Recorded&, size_t) { return sp::say("+F The person goes on."); });
  for (int i = 0; i < 12; ++i) mustAnswer(t.next(900), t.cap(), "message " + std::to_string(i) + " with the summarizer back");
  TEST_ASSERT_TRUE(t.folds() > folds);
  TEST_ASSERT_EQUAL(1, logged("due and no summary"));
}

// What is too big by itself is refused, and that alone: the next short message is answered, whatever stands before it, with no
// summarizer to help. His newest six go only when nothing else can, oldest first.
static void test_only_a_message_that_is_too_big_itself_is_refused() {
  Talk t;
  t.b.bodyCapLimit = 30000;
  t.b.summarizer.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
  for (int i = 0; i < 4; ++i) mustAnswer(t.next(5000), t.cap(), "message " + std::to_string(i));
  const Said big = t.next(31000);
  TEST_ASSERT_TRUE_MESSAGE(!big.asked && has(big.status, "too much to send at once"), big.status.c_str());
  mustAnswer(t.next(5), t.cap(), "the short message after it");
  TEST_ASSERT_TRUE(has(t.lastBody(), "earlier turns") && has(t.lastBody(), markOf(t.said)) && !has(t.lastBody(), markOf(t.said - 1)));
  for (int i = 0; i < 8; ++i) mustAnswer(t.next(7000), t.cap(), "a long one " + std::to_string(i));
  TEST_ASSERT_TRUE_MESSAGE(has(t.lastBody(), markOf(t.said - 2)) && !has(t.lastBody(), markOf(t.said - 5)), "no more than needed, oldest first");
}

// Whatever a card looks like, a short message is answered and the summaries go on: numbers in no order, missing or used twice,
// turns with no end, lines cut in the middle, summaries at strange places, sixty notes in a row; with the summarizer and without.
static void test_any_card_is_answered() {
  for (uint32_t seed = 1; seed <= 120; ++seed) {
    OddCard card(seed);
    card.build(30);
    Talk t;
    t.b.tornCuts = 1000000;   // lines that do not decode are this card's own
    t.b.bodyCapLimit = seed % 2 ? 30000 : 85000;
    const bool summaries = seed % 3 != 0;
    if (!summaries) t.b.summarizer.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
    t.rawLine(card.out);
    const std::string what = "card " + std::to_string(seed) + " message ";
    for (int i = 0; i < 14; ++i) {
      if (i % 9 == 4) t.restart();
      if (i % 7 == 3) t.note("A notice.");
      mustAnswer(t.next(i < 4 ? 5 : 1200), t.cap(), what + std::to_string(i));
    }
    for (int n = t.said - 5; n <= t.said; ++n) TEST_ASSERT_TRUE_MESSAGE(has(t.lastBody(), markOf(n)), (what + "one of his newest six is gone").c_str());
    if (summaries) mustBeFolded(t, what + "end");
    TEST_ASSERT_TRUE_MESSAGE(firstSegment(t).compare(0, card.out.size(), card.out) == 0, "a row of the card was changed");
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_notice_after_a_summary_never_stops_the_answers);
  RUN_TEST(test_compact_then_sixty_messages);
  RUN_TEST(test_compact_twice_then_sixty_messages);
  RUN_TEST(test_a_summary_between_two_messages_then_a_routine_result);
  RUN_TEST(test_notes_before_the_first_message_never_stop_it);
  RUN_TEST(test_a_note_gets_the_newest_turns_number);
  RUN_TEST(test_old_results_become_stubs_inside_a_turn);
  RUN_TEST(test_random_conversations_are_always_answered_and_summarized);
  RUN_TEST(test_the_stuck_card_of_v651_goes_on);
  RUN_TEST(test_the_stuck_card_is_answered_without_summaries_too);
  RUN_TEST(test_a_small_request_alone_is_no_reason_for_the_log_line);
  RUN_TEST(test_only_a_message_that_is_too_big_itself_is_refused);
  RUN_TEST(test_any_card_is_answered);
  return UNITY_END();
}
