// Lane E2-CURG: a conversation never stops being summarized and never stops being answered.
//
// The fault (a board, 2 Jan 2027; in every version from v6.0.0 to v6.5.1): a note the device keeps between two messages (a
// notice, a routine's result, the answer to /compact) took its turn number from the newest stored item. Right after a summary
// that item is the summary, which has no turn, so the note got turn 1, behind dozens of newer turns. From then on nothing
// could be left out of a request and nothing could be summarized, and once the conversation was over its size every message,
// "Hello" too, was answered with "that was too much to send at once".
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

// The summary a quiet quarter of an hour writes, then the night's routine result.
static void test_a_summary_between_two_messages_then_a_routine_result() {
  Talk t;
  for (int i = 0; i < 40; ++i) {
    mustAnswer(t.next(1500), t.cap(), "message " + std::to_string(i));
    if (i % 5 == 4) t.idle(), t.note("Routine brief: dry until nine.", tx::NoteClass::Routine);
  }
  TEST_ASSERT_TRUE_MESSAGE(t.folds() >= 4, std::to_string(t.folds()).c_str());
}

static void test_random_conversations_are_always_answered_and_summarized() {
  for (uint32_t seed = 1; seed <= 300; ++seed) randomTalk(seed, 40);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_notice_after_a_summary_never_stops_the_answers);
  RUN_TEST(test_compact_then_sixty_messages);
  RUN_TEST(test_a_summary_between_two_messages_then_a_routine_result);
  RUN_TEST(test_random_conversations_are_always_answered_and_summarized);
  return UNITY_END();
}
