#pragma once
#include "rig.h"

// test_plain_stuck/random.h - conversations drawn at random, fixed seeds (lane E2-CURG): messages of any length, with notices,
// routine results, decided cards, a helper's report, a read file, quiet minutes, /compact and restarts at any place between them.
// Whatever the order: every message is answered inside the request's size, every summary that is due is written, and nothing
// that was said is anywhere but in the request or in what the summaries were written from.
namespace stuck {

// Everything said so far is before the head or went through a summary, and the card still holds it, in the order it was said.
inline void mustHoldAll(Talk& t, const std::string& what) {
  const std::string& body = t.lastBody();
  for (int n = 1; n <= t.said; ++n)
    TEST_ASSERT_TRUE_MESSAGE(has(body, markOf(n)) || has(t.summed, markOf(n)),
                             (what + ": message " + std::to_string(n) + " is neither in the request nor in a summary").c_str());
}
inline void mustKeepOrder(const Talk& t, const std::string& what) {
  int next = 1;
  uint64_t q = 0;
  for (const tx::Item& it : t.stored()) {
    TEST_ASSERT_TRUE_MESSAGE(it.q > q, what.c_str());
    q = it.q;
    if (it.kind == tx::ItemKind::User) next += has(it.x, markOf(next));
  }
  TEST_ASSERT_EQUAL_MESSAGE(t.said + 1, next, (what + ": the card misses a message, or their order changed").c_str());
}

// One step: a message most of the time, else one of the things that happen between two.
inline void randomStep(Talk& t, std::mt19937& rng, const std::string& what) {
  const uint32_t d = rng() % 20;
  if (d < 11) return mustAnswer(t.next(40 + rng() % 2600), t.cap(), what);
  if (d == 11) return mustAnswer(t.report("[the helper's report] " + std::string(200 + rng() % 1500, 'r')), t.cap(), what + " (report)");
  if (d == 12) return mustAnswer(t.next(20, "read the long file"), t.cap(), what + " (file)");
  if (d < 16) return t.note("Something happened at " + std::to_string(rng() % 24) + ". " + std::string(rng() % 300, 'n'));
  if (d == 16) return t.note("Routine brief: " + std::string(100 + rng() % 900, 'b'), tx::NoteClass::Routine);
  if (d == 17) return t.idle();
  if (d == 18) return t.compact();
  return t.restart();
}

// What waits for a summary never grows past the mark by more than one message and what stood before it (`before`: notes that
// were there before the first message; they wait until a recent part stands behind them).
inline void mustBeFolded(Talk& t, const std::string& what, size_t before = 0) {
  const size_t waits = plain::residentBytes(*t.b.arena, t.b.engine->head()->thru);
  TEST_ASSERT_TRUE_MESSAGE(waits <= t.marks().high + 16000 + before,
                           (what + ": " + std::to_string(waits) + " B wait for a summary that is due").c_str());
}

// `notesFirst`: nobody said anything yet when a run of notes, often more than a request holds, is there already.
inline void randomTalk(uint32_t seed, int steps, bool notesFirst = false) {
  std::mt19937 rng(seed);
  Talk t;
  t.b.world.files["long.txt"] = std::string(3000, 'f');
  const std::string what = "seed " + std::to_string(seed) + " step ";
  size_t before = 0;
  for (int i = notesFirst ? 1 + rng() % 12 : 0; i > 0; --i) {
    const std::string brief = "Routine brief: " + std::string(100 + rng() % 24000, 'b');
    t.note(brief, tx::NoteClass::Routine);
    before += brief.size() + 200;
    if (rng() % 16 == 0) t.restart();
  }
  if (notesFirst) mustAnswer(t.next(5), t.cap(), what + "first");
  for (int i = 0; i < steps; ++i) {
    randomStep(t, rng, what + std::to_string(i));
    if (t.said) mustBeFolded(t, what + std::to_string(i), t.folds() ? 0 : before);
  }
  mustAnswer(t.next(5), t.cap(), what + "end");
  mustHoldAll(t, what + "end");
  mustKeepOrder(t, what + "end");
  mustBeFolded(t, what + "end");
  // With a long run of notes in front the log says for a while that they wait: true, and over once a recent part stands behind.
  if (!notesFirst) TEST_ASSERT_EQUAL_MESSAGE(0, logged("due and no summary"), (what + "end: summaries stayed away").c_str());
}

}  // namespace stuck
