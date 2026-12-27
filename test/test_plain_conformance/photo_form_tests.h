#pragma once
// Lane E2-PHO3 (v6.2.0): the answer first, the photo's copy after it. The product's engine, planner, wires, photo rule
// (providers::TurnPhotoIds), copy step (PlainEngine::photoCopyStep) and uploader over the rig of photo_budget_tests.h, with
// the limits of the provider rows as they ship: OpenAI keeps the photos in view as bytes while they are together at most
// 400,000 B; at both providers a photo with no copy goes as bytes in its turn, together up to 600,000 B, and its copy is
// uploaded once the reply is out.
#include "photo_budget_tests.h"
#include "thinking_bound_tests.h"   // BoundServer: a head that refuses its thinking after anything before it changed

namespace photo_form_tests {

using namespace photo_budget_tests;

inline Opts shipped(Wire w) {
  Opts o;
  o.wire = w;
  o.stayKB = o.firstKB = -1;
  return o;
}
// The idle steps while a copy is due; how many copies they made.
inline int copyAll(Chat& c) {
  int made = 0;
  while (c.b->engine && c.b->engine->photoCopyDue() && made < 40) {
    if (!c.copyStep()) break;
    ++made;
  }
  return made;
}
inline bool due(const Chat& c) { return c.b->engine && c.b->engine->photoCopyDue(); }
inline void allAre(const Chat& c, const std::string& body, int from, int to, Form want, const char* when) {
  for (int i = from; i < to; ++i) expectForm(c, body, i, want, when);
}
inline int formsIn(const Chat& c, const std::string& body, int n, Form f) {
  int k = 0;
  for (int i = 0; i < n; ++i) k += c.formIn(body, i) == f;
  return k;
}

inline void test_the_limits_are_the_provider_rows() {
  const auto kb = [](caps::Slot s) {
    const caps::ProviderRow* r = caps::providerOf(caps::builtinCaps(), s);
    return std::make_pair((int)r->photoStayKB, (int)r->photoFirstKB);
  };
  TEST_ASSERT_TRUE(kb(caps::Slot::Anthropic) == std::make_pair(0, 600));
  TEST_ASSERT_TRUE(kb(caps::Slot::OpenAI) == std::make_pair(400, 600));
  for (caps::Slot s : {caps::Slot::Mistral, caps::Slot::Zai, caps::Slot::CustomChat, caps::Slot::CustomMessages})
    TEST_ASSERT_TRUE_MESSAGE(kb(s) == std::make_pair(0, 0), "a provider with no home for copies has a limit");
}

// ---- every path: both providers, under and over the limit, a message before the copies, a restart either side ------
struct Path {
  Wire wire;
  int photos;
  size_t size;
  bool copied;   // copies are made, and named after
  const char* what;
};
enum class When : uint8_t { Copied, Waiting, RestartBefore, RestartAfter, kCount };
inline void onePath(const Path& p, When when) {
  static const char* const kWhen[] = {"copied after the reply", "the next message came first", "a restart before the copies",
                                      "a restart after the copies"};
  char what[160];
  std::snprintf(what, sizeof what, "%s, %s, %s", wireName(p.wire), p.what, kWhen[(int)when]);
  const int copies = p.copied ? p.photos : 0;
  const Form after = p.copied ? Form::Id : Form::Pixels;
  Chat c(shipped(p.wire));
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(p.photos, p.size)));
  allAre(c, c.last(), 0, p.photos, Form::Pixels, what);
  TEST_ASSERT_EQUAL_MESSAGE(0, c.attempts, what);   // the owner waited for no upload
  const bool madeNow = when == When::Copied || when == When::RestartAfter;
  if (madeNow) TEST_ASSERT_EQUAL_MESSAGE(copies, copyAll(c), what);
  if (when == When::RestartBefore || when == When::RestartAfter) powerCut(c);
  if (when != When::Waiting) TEST_ASSERT_FALSE_MESSAGE(due(c), what);   // a restart wants none before a turn
  c.b->advance(120);
  TXB_OK(c.turn("and the first one?", out));
  allAre(c, c.last(), 0, p.photos, madeNow ? after : Form::Pixels, what);
  TEST_ASSERT_EQUAL_MESSAGE(madeNow ? copies : 0, c.attempts, what);
  TEST_ASSERT_EQUAL_MESSAGE(madeNow ? 0 : copies, copyAll(c), what);
  c.b->advance(120);
  TXB_OK(c.turn("thanks", out));
  allAre(c, c.last(), 0, p.photos, after, what);
  TEST_ASSERT_EQUAL_MESSAGE(copies, c.attempts, what);   // one upload of a photo, whatever came between
  TEST_ASSERT_EQUAL_MESSAGE(0, copyAll(c), what);
  FilesApi api(c);
  for (int i = 0; i < p.photos; ++i) TEST_ASSERT_EQUAL_MESSAGE(p.copied, api.copiesOf(refOf(i), c.homeNow()), what);
  namesOnlyLiving(c, api, 0, what);
}
inline void test_the_reply_never_waits_for_an_upload() {
  const Path paths[] = {
      {Wire::AnthropicId, 1, 80000, true, "one photo"},       {Wire::AnthropicId, 4, 150000, true, "four, 600,000 B together"},
      {Wire::OpenAIId, 1, 80000, false, "one photo"},         {Wire::OpenAIId, 4, 100000, false, "at the limit"},
      {Wire::OpenAIId, 4, 100001, true, "just over the limit"}, {Wire::OpenAIId, 6, 100000, true, "600,000 B together"},
  };
  for (const Path& p : paths)
    for (int w = 0; w < (int)When::kCount; ++w) onePath(p, (When)w);
}

// Photos past the room for bytes are uploaded before the request, as before; those that had room get their copy after it.
inline void test_photos_past_the_room_for_bytes_go_up_first() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("five large ones", out, c.album(5, 190000)));
    TEST_ASSERT_EQUAL_MESSAGE(3, formsIn(c, c.last(), 5, Form::Pixels), wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(2, formsIn(c, c.last(), 5, Form::Id), wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(2, c.attempts, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(3, copyAll(c), wireName(w));
    c.b->advance(60);
    TXB_OK(c.turn("and one more", out, c.album(1, 650000)));   // larger than the room by itself
    allAre(c, c.last(), 0, 6, Form::Id, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(6, c.attempts, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(0, copyAll(c), wireName(w));
  }
}

// At OpenAI the photos cross the limit as they come: bytes, with no copy, up to it; the message that crosses it still waits
// for no upload; from the next one on, ids. More photos than the owner's inline setting (6) stay images: the bytes decide.
inline void test_openai_crosses_the_limit() {
  Chat c(shipped(Wire::OpenAIId));
  plain::TurnOutcome out;
  for (int i = 0; i < 8; ++i) {
    TXB_OK(c.turn("one more", out, c.album(1, 50000)));
    allAre(c, c.last(), 0, i + 1, Form::Pixels, "under the limit");
    TEST_ASSERT_EQUAL(0, copyAll(c));
    c.b->advance(60);
  }
  TXB_OK(c.turn("the ninth", out, c.album(1, 50000)));
  allAre(c, c.last(), 0, 9, Form::Pixels, "the message that crosses the limit");
  TEST_ASSERT_EQUAL(0, c.attempts);
  TEST_ASSERT_EQUAL(9, copyAll(c));
  c.b->advance(60);
  TXB_OK(c.turn("and a tenth", out, c.album(1, 50000)));
  allAre(c, c.last(), 0, 9, Form::Id, "over the limit");
  expectForm(c, c.last(), 9, Form::Pixels, "the new one");
  TEST_ASSERT_EQUAL(1, copyAll(c));
  TEST_ASSERT_EQUAL(10, c.attempts);
}

// A view of a photo that its message carries as bytes beyond the owner's inline setting (6) takes no second place.
inline void test_a_view_of_a_photo_in_view_attaches_no_second_one() {
  Chat c(shipped(Wire::OpenAIId));
  bindView(c);   // it views photo 2
  plain::TurnOutcome out;
  for (int i = 0; i < 10; ++i) TXB_OK(c.turn("one more", out, c.album(1, 40000)));
  TXB_OK(c.turnWith("the third one again?", out, {}, {viewStep(), sp::say("seen")}));
  allAre(c, c.last(), 0, 10, Form::Pixels, "after the view");
  const std::string px = pixelsOf(fillOf(2));
  const size_t first = c.last().find(px), end = c.last().find('"', first);
  TEST_ASSERT_TRUE_MESSAGE(c.last().find(px, end) == std::string::npos, "the photo is in the request twice");
}

// Many photos with no copy (another model answers now, or the copies were lost) while the provider takes no uploads: the
// room for bytes and the owner's inline setting are filled, the rest are their line, and no photo is read only to be left out.
inline void test_no_photo_is_read_that_has_no_place() {
  Chat c(shipped(Wire::AnthropicId));
  plain::TurnOutcome out;
  for (int i = 0; i < 4; ++i) {
    TXB_OK(c.turn("five more", out, c.album(5, 190000)));
    (void)copyAll(c);
  }
  c.switchTo(Wire::OpenAIId);
  c.failStatus = 503;
  c.reads.clear();
  const int asked = c.attempts;
  TXB_OK(c.turnWith("what do you see?", out, {}, {sp::call("clock_now"), sp::say("these")}));
  TEST_ASSERT_EQUAL(1, c.attempts - asked);
  TEST_ASSERT_EQUAL(9, formsIn(c, c.last(), 20, Form::Pixels));   // three in the room, the newest six by the setting
  TEST_ASSERT_EQUAL(11, formsIn(c, c.last(), 20, Form::Line));
  TEST_ASSERT_EQUAL(10, (int)c.reads.size());
}

// Photos whose message does not know their size: the host's answer counts, else each as a whole place (250,000 B), never as
// nothing: eight of 190,000 B are over OpenAI's limit and go by their copies; two of 80,000 B are under it where the size can
// be asked for.
inline void test_an_unknown_size_is_not_nothing() {
  for (const bool asked : {false, true})
    for (const bool small : {false, true}) {
      const int n = small ? 2 : 8;
      Chat c(shipped(Wire::OpenAIId));
      if (asked)
        c.b->photoSize = [&c](const std::string& ref, size_t& len, std::string& mime) {
          len = c.b->photoStore.at(ref).size(), mime = "image/jpeg";
          return tx::Status::success();
        };
      std::vector<tx::Part> parts = c.album(n, small ? 80000 : 190000);
      for (tx::Part& p : parts) p.bytes = 0;
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, parts));
      (void)copyAll(c);
      TXB_OK(c.turn("and now?", out));
      allAre(c, c.last(), 0, n, small && asked ? Form::Pixels : Form::Id, asked ? "the host says the size" : "no size");
    }
}

// The card cannot be read while the photos in view are bytes: a photo with a copy goes by it, not as its line.
inline void test_a_photo_that_cannot_be_read_goes_by_its_copy() {
  Opts o = shipped(Wire::OpenAIId);
  o.stayKB = 0;
  Chat c(o);
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(2, 100000)));
  TEST_ASSERT_EQUAL(2, copyAll(c));
  ip::setPhotoLimitsForTest(-1, -1);   // under the limit now (a summary took the rest)
  TXB_OK(c.turn("and now?", out));
  allAre(c, c.last(), 0, 2, Form::Pixels, "the card answers");
  c.b->photoStore.clear();
  TXB_OK(c.turn("the first one again?", out));
  allAre(c, c.last(), 0, 2, Form::Id, "the card does not answer");
}

// Over the limit with its copies made, then a cold open trims the photos in view to under it: bytes, whatever copies are held.
inline void test_openai_comes_back_under_the_limit() {
  Chat c(shipped(Wire::OpenAIId));
  plain::TurnOutcome out;
  for (int i = 0; i < 3; ++i) TXB_OK(c.turn("eight more", out, c.album(8, 18000)));   // 432,000 B
  TEST_ASSERT_EQUAL(24, copyAll(c));
  TXB_OK(c.turn("and now?", out));
  allAre(c, c.last(), 0, 24, Form::Id, "over the limit");
  c.b->advance(3 * 3600);
  TXB_OK(c.turn("good evening", out));
  TEST_ASSERT_EQUAL(20, formsIn(c, c.last(), 24, Form::Pixels));   // 360,000 B
  TEST_ASSERT_EQUAL(0, formsIn(c, c.last(), 24, Form::Id));
  TEST_ASSERT_FALSE(due(c));
  TEST_ASSERT_EQUAL(24, c.attempts);
}

// Past the owner's inline setting (6), a photo the provider takes no copy of still goes as bytes while there is room.
inline void test_a_refused_photo_keeps_its_place_in_the_room() {
  Chat c(shipped(Wire::AnthropicId));
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1, 40000)));
  c.failStatus = 400;
  TEST_ASSERT_FALSE(c.copyStep());
  c.failStatus = 0;
  TXB_OK(c.turn("seven more", out, c.album(7, 40000)));
  TEST_ASSERT_EQUAL(7, copyAll(c));
  TXB_OK(c.turn("the first one again?", out));
  expectForm(c, c.last(), 0, Form::Pixels, "the eighth photo back");
  allAre(c, c.last(), 1, 8, Form::Id, "the others");
}

// A turn of four requests: every photo has one form in all of them (a head whose thinking is bound to the request refuses
// the turn's own thinking after a photo changed), and nothing is uploaded between them; also with the service down, where a
// photo past the room goes as bytes and is asked for once.
inline void test_one_form_for_the_whole_turn() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const bool down : {false, true}) {
      Chat c(shipped(w));
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, c.album(3, 150000)));
      TEST_ASSERT_EQUAL(3, copyAll(c));
      c.b->advance(60);
      c.failStatus = down ? 503 : 0;
      const size_t from = c.b->model.requests().size();
      TXB_OK(c.turnWith("work on these", out, c.album(4, 190000),
                        {sp::call("clock_now"), sp::call("clock_now"), sp::call("clock_now"), sp::say("done")}));
      const auto& rq = c.b->model.requests();
      TEST_ASSERT_EQUAL(from + 4, rq.size());
      for (size_t r = from; r < rq.size(); ++r) {
        allAre(c, rq[r].body, 0, 3, Form::Id, "a round, the earlier ones");
        TEST_ASSERT_EQUAL(down ? 4 : 3, formsIn(c, rq[r].body, 7, Form::Pixels));
        for (int i = 0; i < 7; ++i)
          TEST_ASSERT_TRUE_MESSAGE(c.formIn(rq[r].body, i) == c.formIn(rq[from].body, i), "a photo changed its form within a turn");
      }
      TEST_ASSERT_EQUAL_MESSAGE(4, c.attempts, "a photo was asked for again within the turn");
    }
}

// Heads whose thinking is bound to everything before it (lane E2-MDL1: a turn's thinking stays out once a photo changed its
// form). A photo's form is fixed for its turn, and the copy made after the reply changes it only between turns, where no
// earlier turn's thinking is sent: so every round of a photo's turn and of the turns after it sends the turn's own thinking
// back, nothing is refused and nothing is left out. Photos with room, and photos past it (two of five uploaded first).
inline void test_a_copy_after_the_reply_costs_no_turn_its_thinking() {
  const std::vector<int> want = {0, 1, 2, 3};
  for (const char* model : {"claude-sonnet-5-6", "claude-opus-5-6"})
    for (const bool past : {false, true})
      for (const bool copied : {true, false}) {   // the next message after the copies, or before them
        BoundTurn t(shipped(Wire::AnthropicId), model);
        char what[96];
        std::snprintf(what, sizeof what, "%s, %s, %s", model, past ? "past the room" : "with room", copied ? "copied" : "not yet copied");
        const int n = past ? 5 : 3;
        int thought = 0;
        const auto turn = [&](const char* text, std::vector<tx::Part> parts) {
          t.s.answered = 0, t.s.thinkingIn.clear(), t.s.steps.clear();
          for (int r = 0; r < 3; ++r) t.s.steps.push_back(thinks(sp::call("clock_now"), ++thought));
          t.s.steps.push_back(sp::say("done"));
          t.c.b->advance(60);
          TXB_OK(t.c.turnWith(text, t.out, std::move(parts), {}));
          TEST_ASSERT_TRUE_MESSAGE(t.out.delivered, what);
          TEST_ASSERT_TRUE_MESSAGE(t.s.thinkingIn == want, what);
          TEST_ASSERT_EQUAL_MESSAGE(0, t.s.mismatched, what);
        };
        turn("look at these", t.c.album(n, past ? 190000 : 150000));
        TEST_ASSERT_EQUAL_MESSAGE(3, formsIn(t.c, t.c.last(), n, Form::Pixels), what);
        if (copied) TEST_ASSERT_EQUAL_MESSAGE(3, copyAll(t.c), what);
        turn("and one more", t.c.album(1, 30000));
        TEST_ASSERT_EQUAL_MESSAGE(copied ? n : n - 3, formsIn(t.c, t.c.last(), n, Form::Id), what);   // changed since the turn before
        (void)copyAll(t.c);
        turn("and now?", {});
        allAre(t.c, t.c.last(), 0, n + 1, Form::Id, what);
      }
}

// ---- a copy that fails -----------------------------------------------------------------------------------------------
inline void test_a_failed_copy_waits_as_a_failed_deletion_does() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const int status : {503, 429}) {
      Chat c(shipped(w));
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, c.album(3, 150000)));
      c.failStatus = status;
      TEST_ASSERT_FALSE(c.copyStep());
      TEST_ASSERT_EQUAL(1, c.attempts);
      TEST_ASSERT_FALSE_MESSAGE(due(c), "asked again at once");
      c.b->advance(59);
      TEST_ASSERT_FALSE(due(c));
      c.b->advance(1);
      TEST_ASSERT_TRUE_MESSAGE(due(c), "not asked again after 60 s");
      TEST_ASSERT_FALSE(c.copyStep());
      c.b->advance(119);
      TEST_ASSERT_FALSE_MESSAGE(due(c), "the wait did not double");
      TXB_OK(c.turn("and the first one?", out));   // the message neither waits nor asks
      allAre(c, c.last(), 0, 3, Form::Pixels, "while the service is down");
      TEST_ASSERT_EQUAL(2, c.attempts);
      c.failStatus = 0;
      c.b->advance(1);
      TEST_ASSERT_EQUAL(3, copyAll(c));

      Chat one(shipped(w));   // the only photo: still wanted after its failure, with no message in between
      TXB_OK(one.turn("look", out, one.album(1, 450000)));
      one.failStatus = status;
      TEST_ASSERT_FALSE(one.copyStep());
      one.failStatus = 0;
      one.b->advance(60);
      TEST_ASSERT_EQUAL_MESSAGE(1, copyAll(one), "a failed copy was given up");
    }
}
// No answer, or one cut before the id: the provider may hold the file, and nobody could name or delete it. So that photo does
// not go up again by itself, however long the chat is quiet; the ones behind it have their turn after the wait; the next
// message wants it again. In a turn it is the same as with a busy service: no more uploads until the next one.
inline void test_a_copy_with_no_answer_goes_up_once() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId})
    for (const bool cut : {false, true}) {   // no answer at all, or a 200 whose body names no file
      Chat c(shipped(w));
      plain::TurnOutcome out;
      TXB_OK(c.turn("look", out, c.album(3, 150000)));
      c.failStatus = cut ? 200 : -1;
      TEST_ASSERT_FALSE(c.copyStep());
      TEST_ASSERT_EQUAL(1, c.attempts);
      TEST_ASSERT_FALSE_MESSAGE(due(c), "asked again at once");
      c.failStatus = 0;
      c.b->advance(60);
      TEST_ASSERT_EQUAL_MESSAGE(2, copyAll(c), "the photos behind it get no copy");
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)c.ids.count(refOf(0)), "it went up a second time");
      for (int h = 0; h < 12; ++h) {
        c.b->advance(3600);
        TEST_ASSERT_FALSE_MESSAGE(due(c), "it is wanted again with no message in between");
      }
      TXB_OK(c.turn("and the first one?", out));
      expectForm(c, c.last(), 0, Form::Pixels, "the one whose copy was lost");
      allAre(c, c.last(), 1, 3, Form::Id, "the others");
      TEST_ASSERT_EQUAL(1, copyAll(c));
      TEST_ASSERT_EQUAL(4, c.attempts);
    }
}

// Refused by itself (400): bytes from then on, asked for once; the others get theirs. A key with no right to files (401):
// nothing is asked for again today, and the photos go as at a provider with no home for copies.
inline void test_a_copy_that_is_refused_is_not_asked_for_again() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(3, 150000)));
    c.failStatus = 400;
    TEST_ASSERT_FALSE(c.copyStep());
    c.failStatus = 0;
    TEST_ASSERT_EQUAL(2, copyAll(c));
    for (int t = 0; t < 2; ++t) {
      c.b->advance(60);
      TXB_OK(c.turn("again", out));
      TEST_ASSERT_EQUAL(1, formsIn(c, c.last(), 3, Form::Pixels));
      TEST_ASSERT_EQUAL(2, formsIn(c, c.last(), 3, Form::Id));
      TEST_ASSERT_EQUAL(0, copyAll(c));
    }
    TEST_ASSERT_EQUAL(3, c.attempts);

    Chat d(shipped(w));
    TXB_OK(d.turn("look", out, d.album(3, 150000)));
    d.failStatus = 401;
    TEST_ASSERT_FALSE(d.copyStep());
    d.failStatus = 0;
    TEST_ASSERT_EQUAL(0, copyAll(d));
    for (int t = 0; t < 2; ++t) {
      d.b->advance(60);
      TXB_OK(d.turn("again", out));
      allAre(d, d.last(), 0, 3, Form::Pixels, "a home that takes no uploads");
      TEST_ASSERT_EQUAL(0, copyAll(d));
    }
    TEST_ASSERT_EQUAL(1, d.attempts);
    d.b->advance(86400);
    TXB_OK(d.turn("a day later", out));
    TEST_ASSERT_EQUAL_MESSAGE(3, copyAll(d), "not asked again after a day");
  }
}

// Memory refused at any one allocation of the step: it ends quietly, and the next message and its copies go as ever.
inline void test_a_refused_allocation_ends_only_the_step() {
  namespace hook = engine_tests::alloc_hook;
  long total = 0;
  for (long k = -1; k < total; ++k) {   // the first pass refuses none and counts them
    Chat c(shipped(Wire::AnthropicId));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(3, 100000)));
    bool escaped = false;
    hook::arm(k);
    try {
      (void)c.copyStep();
    } catch (const std::bad_alloc&) {
      escaped = true;
    }
    if (k < 0) total = hook::count;
    hook::disarm();
    TEST_ASSERT_FALSE_MESSAGE(escaped, "a refused allocation left the step");
    c.b->advance(60);
    TXB_OK(c.turn("and now?", out));
    TEST_ASSERT_EQUAL(3, formsIn(c, c.last(), 3, Form::Pixels) + formsIn(c, c.last(), 3, Form::Id));
    (void)copyAll(c);
    TXB_OK(c.turn("thanks", out));
    allAre(c, c.last(), 0, 3, Form::Id, "after the refusal");
    TEST_ASSERT_TRUE_MESSAGE(c.attempts <= 4, "more than the one copy whose id was lost went up again");
  }
  TEST_ASSERT_TRUE_MESSAGE(total > 10, std::to_string(total).c_str());
}

// ---- a photo that is gone before its copy is made --------------------------------------------------------------------
inline void test_a_photo_that_left_gets_no_copy() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    plain::TurnOutcome out;
    {   // its file was deleted: the next photo's copy is made in the same step
      Chat c(shipped(w));
      TXB_OK(c.turn("look", out, c.album(2, 250000)));
      c.b->photoStore.erase(refOf(0)), c.deletedHere.insert(refOf(0));
      TEST_ASSERT_TRUE(c.copyStep());
      TEST_ASSERT_FALSE(due(c));
      TEST_ASSERT_EQUAL(0, (int)c.ids.count(refOf(0)));
      TEST_ASSERT_EQUAL(1, c.attempts);
    }
    {   // a compaction between the reply and the copies took its message
      Chat c(shipped(w));
      c.b->compactFirst = false;
      TXB_OK(c.turn("look", out, c.album(3, 150000)));
      for (int i = 0; i < 14; ++i) {
        c.b->advance(120);
        TXB_OK(c.turn("turn " + std::to_string(i), out));
      }
      TEST_ASSERT_TRUE(due(c));
      compactNow(c);
      TEST_ASSERT_FALSE_MESSAGE(due(c), "a photo that left the conversation is still to be copied");
      TEST_ASSERT_EQUAL(0, c.attempts);
    }
    {   // the provider refused it in its request: it is not shown again, so it needs no copy
      Chat c(shipped(w));
      TXB_OK(c.turnWith("look", out, c.album(1, 450000),
                        {sp::httpError(400, errBody("invalid_request_error", "no")), sp::say("I could not open it.")}));
      TEST_ASSERT_EQUAL(1, (int)c.b->engine->head()->refusedPhotos.size());
      TEST_ASSERT_FALSE_MESSAGE(due(c), "a refused photo is still to be copied");
    }
  }
}

// The chat lost its access, or a /clear kept its binding: the host ends the list (dropWantedCopies), and nothing goes up.
inline void test_a_list_the_host_ends_uploads_nothing() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(shipped(w));
    FilesApi api(c);
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(4, 150000)));
    TEST_ASSERT_TRUE(c.copyStep());
    c.b->engine->dropWantedCopies();
    (void)plain::endRemovedPhotoCopies(c.b->files, {c.b->chatKey}, [](const std::string&) { return true; }, {c.b->ms, c.b->epoch});
    TEST_ASSERT_FALSE(due(c));
    TEST_ASSERT_EQUAL(0, copyAll(c));
    TEST_ASSERT_EQUAL(1, c.attempts);
    api.drain();
    for (int i = 0; i < 4; ++i) TEST_ASSERT_EQUAL_MESSAGE(0, api.copiesOf(refOf(i)), "a copy outlived the chat's access");
  }
}

// Another key since the turn: a copy made with it would be let go at the next message (another account's mark), so none is;
// that message notes the photos anew.
inline void test_another_key_ends_the_list() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(4, 150000)));
    TEST_ASSERT_TRUE(c.copyStep());
    c.setKey(FilesApi::workspaceOf(c.b->headKeyText) + "-second");
    TEST_ASSERT_FALSE(c.copyStep());
    TEST_ASSERT_FALSE(due(c));
    TEST_ASSERT_EQUAL_MESSAGE(1, c.attempts, "a copy went up under a key the turn did not have");
    TXB_OK(c.turn("and now?", out));
    allAre(c, c.last(), 0, 4, Form::Pixels, "the new key's first message");
    TEST_ASSERT_EQUAL(4, copyAll(c));
    TEST_ASSERT_EQUAL(5, c.attempts);
  }
}

// The head did not answer and a fall-back did: nothing is uploaded to the head's provider for it.
inline void test_a_fall_back_ends_the_list() {
  Chat c(shipped(Wire::AnthropicId));
  plain::TurnOutcome out;
  c.b->failover = [](const plain::FailoverAsk&, std::vector<plain::FailoverTarget>& to) { to.push_back(standIn(Wire::OpenAI)); };
  TXB_OK(c.turnWith("look", out, c.album(3, 150000), {noModel(0), sp::say("the stand-in")}));
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_EQUAL_STRING("api.openai.com", c.b->model.requests().back().req.host.c_str());
  TEST_ASSERT_FALSE_MESSAGE(due(c), "copies are wanted at the head that did not answer");
  c.b->advance(60);
  TXB_OK(c.turn("again", out));   // the head answers again
  TEST_ASSERT_EQUAL(3, copyAll(c));
}

// Another model before the copies are made: they go to its provider, none to the one before.
inline void test_the_copies_go_to_the_head_of_the_last_turn() {
  Chat c(shipped(Wire::OpenAIId));
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(3, 150000)));
  TEST_ASSERT_TRUE(due(c));
  c.switchTo(Wire::AnthropicId);
  TXB_OK(c.turn("and now?", out));
  allAre(c, c.last(), 0, 3, Form::Pixels, "the new model's first turn");
  TEST_ASSERT_EQUAL(3, copyAll(c));
  FilesApi api(c);
  for (int i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL(1, api.copiesOf(refOf(i), 0));
    TEST_ASSERT_EQUAL(0, api.copiesOf(refOf(i), 1));
  }
  c.switchTo(Wire::Mistral);
  TXB_OK(c.turn("and here?", out));
  TEST_ASSERT_FALSE(due(c));
}

// After a power cut the clock is not set yet: the copies head.json names are not back in the table, so none is made (it could
// be a second one), and a new one's age could not be told. From the first turn with the clock set on, only what has none.
inline void test_no_copy_before_the_clock_is_set() {
  Chat c(shipped(Wire::AnthropicId));
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(2, 80000)));
  TEST_ASSERT_EQUAL(2, copyAll(c));
  powerCut(c);
  const uint64_t now = c.b->epoch;
  c.b->epoch = 0;
  TXB_OK(c.turn("and this one", out, c.album(1, 80000)));
  allAre(c, c.last(), 0, 3, Form::Pixels, "no clock");
  TEST_ASSERT_FALSE(due(c));
  c.b->epoch = now;
  TEST_ASSERT_FALSE(due(c));
  TXB_OK(c.turn("and now?", out));
  allAre(c, c.last(), 0, 2, Form::Id, "the clock is set");
  TEST_ASSERT_EQUAL(1, copyAll(c));
  TEST_ASSERT_EQUAL(3, c.attempts);
}

// The 30 days run from the upload, not from the message: head.json has the upload's time.
inline void test_a_copys_age_counts_from_its_upload() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    Chat c(shipped(w));
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(1, 450000)));
    c.b->advance(4000);
    const uint64_t at = c.b->epoch;
    TEST_ASSERT_TRUE(c.copyStep());
    c.b->advance(4000);
    const std::vector<std::string>& kept = c.b->engine->head()->keptIds;
    TEST_ASSERT_EQUAL(1, (int)kept.size());
    TEST_ASSERT_TRUE_MESSAGE(has(kept[0], " " + std::to_string(at) + " "), kept[0].c_str());
    TEST_ASSERT_TRUE(has(kept[0], c.ids[refOf(0)]));
  }
}

// A photo that has its copy keeps it where the room for bytes is taken, also while the photos in view stay bytes (a view of
// a photo that is no longer in view): it is not uploaded a second time.
inline void test_a_held_copy_is_named_where_bytes_have_no_room() {
  Chat c(shipped(Wire::OpenAIId));
  c.album(4, 190000);
  ip::openIds({1, ip::accountOf("api.openai.com", "", c.keyAt(1)), 300000, c.b->ms, 0});
  c.turnIds.begin(c.b->chatKey);
  TEST_ASSERT_TRUE(ip::openForms(300000));
  ip::keepFileId(c.b->chatKey, refOf(3), "file-kept", c.b->ms);
  for (int round = 0; round < 2; ++round)
    for (int i = 0; i < 4; ++i) {
      pv::TurnPhotoIds::Ask a;
      a.ref = refOf(i);
      const auto f = c.turnIds.form(a, c.io(), c.b->ms);
      TEST_ASSERT_TRUE(f == (i < 3 ? pv::TurnPhotoIds::Form::Inline : pv::TurnPhotoIds::Form::Id));
      if (i == 3) TEST_ASSERT_EQUAL_STRING("file-kept", a.id.c_str());
    }
  c.turnIds.end();
  TEST_ASSERT_EQUAL(0, c.attempts);
}

// The table of ids is full (another chat's photos): the copies of this chat's photos take the other's places, never each
// other's; and a copy made between turns gives up sooner than one in a turn (a message may come in meanwhile): 20 s and 1 s a
// 10,000 B, at most 60 s.
inline void test_a_copy_never_takes_the_place_of_another_photo_in_view() {
  Chat c(shipped(Wire::AnthropicId));
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(4, 150000)));
  for (size_t i = 0; i < ip::kMaxChatFileRefs; ++i)
    ip::keepFileId("2002", "pb" + std::to_string(i), "file_other_" + std::to_string(i), c.b->ms);
  TEST_ASSERT_EQUAL(4, copyAll(c));
  for (int i = 0; i < 4; ++i)
    TEST_ASSERT_EQUAL_STRING(c.ids[refOf(i)].c_str(), ip::heldFileId(c.b->chatKey, refOf(i), c.b->ms).c_str());
  TEST_ASSERT_EQUAL(35000, (int)c.uploadTimeoutMs);
  TXB_OK(c.turn("a large one", out, c.album(1, 650000)));
  TEST_ASSERT_EQUAL(60000, (int)c.uploadTimeoutMs);
  TXB_OK(c.turn("and one more", out, c.album(1, 550000)));
  TEST_ASSERT_EQUAL(1, copyAll(c));
  TEST_ASSERT_EQUAL(60000, (int)c.uploadTimeoutMs);
}

// ---- a day: ten messages, six photos of 80,000 B ----------------------------------------------------------------------
struct Day {
  int before = 0, after = 0;   // uploads while the owner waits for a reply, and after the replies
  size_t sent = 0;             // bytes of the requests to the model
  size_t photoBytes = 0;       // of them, photos (base64)
};
inline Day oneDay(Wire w, bool now) {
  Opts o = shipped(w);
  if (!now) o.stayKB = o.firstKB = 0;   // v6.1.0 and this lane's base: every upload before the request
  Chat c(o);
  const int photos[10] = {1, 0, 2, 0, 1, 0, 2, 0, 0, 0};
  Day d;
  for (int m = 0; m < 10; ++m) {
    plain::TurnOutcome out;
    c.b->advance(600);
    const int was = c.attempts;
    std::vector<tx::Part> parts;
    if (photos[m]) parts = c.album(photos[m], 80000);
    TXB_OK(c.turn("message " + std::to_string(m), out, std::move(parts)));
    d.before += c.attempts - was;
    d.after += copyAll(c);
  }
  for (const sp::Recorded& r : c.b->model.requests()) {
    d.sent += r.body.size();
    for (int i = 0; i < 6; ++i)
      if (c.formIn(r.body, i) == Form::Pixels) d.photoBytes += (80000 + 2) / 3 * 4;
  }
  return d;
}
inline void test_a_day_of_ten_messages_and_six_photos() {
  for (Wire w : {Wire::AnthropicId, Wire::OpenAIId}) {
    const Day was = oneDay(w, false), is = oneDay(w, true);
    char line[240];
    std::snprintf(line, sizeof line,
                  "%s: before %d uploads in the owner's way, %u B sent (photos %u B); now %d in his way, %d after replies, %u B (photos %u B)",
                  wireName(w), was.before, (unsigned)was.sent, (unsigned)was.photoBytes, is.before, is.after, (unsigned)is.sent,
                  (unsigned)is.photoBytes);
    TEST_MESSAGE(line);
    TEST_ASSERT_EQUAL(6, was.before);
    TEST_ASSERT_EQUAL(0, was.after);
    TEST_ASSERT_EQUAL(0, is.before);
    TEST_ASSERT_EQUAL(6, is.after);
    TEST_ASSERT_EQUAL(0, (int)was.photoBytes);
    // Anthropic: each photo once. OpenAI: messages 1 to 7 carry all they have (1, 1, 3, 3, 4, 4, 6), then ids.
    TEST_ASSERT_EQUAL((w == Wire::AnthropicId ? 6 : 22) * 106668, (int)is.photoBytes);
  }
}

// Lane E2-FBK1: a direct OpenAI model with no row of its own (gpt-5.5) takes photos, but the row it goes by names no file
// ids: no copy is made for it, and its photos go as bytes within the inline limits, whatever their size, in their own
// message, in the next one and when the model asks to view one.
inline Opts noRowOfItsOwn() {
  Opts o = shipped(Wire::OpenAIId);
  o.model = "gpt-5.5";
  return o;
}
inline void test_a_model_with_no_row_of_its_own_keeps_its_photos() {
  struct Case {
    int photos;
    size_t size;
  };
  for (const Case& k : {Case{3, 150000}, Case{4, 190000}, Case{1, 650000}}) {
    char what[64];
    std::snprintf(what, sizeof what, "gpt-5.5, %d of %u B", k.photos, (unsigned)k.size);
    Chat c(noRowOfItsOwn());
    bindView(c);   // it views photo 2 (the third)
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(k.photos, k.size)));
    allAre(c, c.last(), 0, k.photos, Form::Pixels, what);
    TEST_ASSERT_EQUAL_MESSAGE(0, copyAll(c), what);
    c.b->advance(60);
    TXB_OK(c.turn("and the first one?", out));
    allAre(c, c.last(), 0, k.photos, Form::Pixels, what);
    if (k.photos > 2) {
      c.b->advance(60);
      TXB_OK(c.turnWith("the third one again?", out, {}, {viewStep(), sp::say("seen")}));
      TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "attached above in this request"), what);
      allAre(c, c.last(), 0, k.photos, Form::Pixels, what);
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, copyAll(c) + c.attempts, what);   // nothing went to his account
  }
}
// One photo of 120 KB a message, six messages: the newest four are images (that row's limit). One of the four is
// viewed where it stands; an older one takes the place of the oldest of the four (lane E2-FIX650, item 111).
inline void test_a_photo_a_message_stays_in_view_at_such_a_model() {
  Chat c(noRowOfItsOwn());
  bindView(c);
  plain::TurnOutcome out;
  for (int i = 0; i < 6; ++i) {
    TXB_OK(c.turn("one more", out, c.album(1, 120000)));
    char what[32];
    std::snprintf(what, sizeof what, "message %d", i + 1);
    allAre(c, c.last(), std::max(0, i - 3), i + 1, Form::Pixels, what);
    allAre(c, c.last(), 0, std::max(0, i - 3), Form::Line, what);
    (void)copyAll(c);
    c.b->advance(60);
  }
  TXB_OK(c.turnWith("the third one again?", out, {}, {viewStep(), sp::say("seen")}));
  expectForm(c, c.last(), 2, Form::Pixels, "viewed");
  TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "stored copy unreadable"), "the view");
  c.b->advance(60);
  TXB_OK(c.turn("one more", out, c.album(1, 120000)));   // the third one leaves the view
  c.b->advance(60);
  TXB_OK(c.turnWith("and the third one now?", out, {}, {viewStep(), sp::say("seen")}));
  expectForm(c, c.last(), 2, Form::Pixels, "out of view");
  expectForm(c, c.last(), 3, Form::Line, "the oldest in view");
  allAre(c, c.last(), 4, 7, Form::Pixels, "the newest three");
  TEST_ASSERT_EQUAL(0, c.attempts);
}

inline void run() {
  RUN_TEST(test_a_model_with_no_row_of_its_own_keeps_its_photos);
  RUN_TEST(test_a_photo_a_message_stays_in_view_at_such_a_model);
  RUN_TEST(test_the_limits_are_the_provider_rows);
  RUN_TEST(test_the_reply_never_waits_for_an_upload);
  RUN_TEST(test_photos_past_the_room_for_bytes_go_up_first);
  RUN_TEST(test_openai_crosses_the_limit);
  RUN_TEST(test_a_view_of_a_photo_in_view_attaches_no_second_one);
  RUN_TEST(test_no_photo_is_read_that_has_no_place);
  RUN_TEST(test_an_unknown_size_is_not_nothing);
  RUN_TEST(test_a_photo_that_cannot_be_read_goes_by_its_copy);
  RUN_TEST(test_openai_comes_back_under_the_limit);
  RUN_TEST(test_a_refused_photo_keeps_its_place_in_the_room);
  RUN_TEST(test_one_form_for_the_whole_turn);
  RUN_TEST(test_a_copy_after_the_reply_costs_no_turn_its_thinking);
  RUN_TEST(test_a_failed_copy_waits_as_a_failed_deletion_does);
  RUN_TEST(test_a_copy_with_no_answer_goes_up_once);
  RUN_TEST(test_a_copy_that_is_refused_is_not_asked_for_again);
  RUN_TEST(test_a_refused_allocation_ends_only_the_step);
  RUN_TEST(test_a_photo_that_left_gets_no_copy);
  RUN_TEST(test_a_list_the_host_ends_uploads_nothing);
  RUN_TEST(test_another_key_ends_the_list);
  RUN_TEST(test_a_fall_back_ends_the_list);
  RUN_TEST(test_the_copies_go_to_the_head_of_the_last_turn);
  RUN_TEST(test_no_copy_before_the_clock_is_set);
  RUN_TEST(test_a_copys_age_counts_from_its_upload);
  RUN_TEST(test_a_held_copy_is_named_where_bytes_have_no_room);
  RUN_TEST(test_a_copy_never_takes_the_place_of_another_photo_in_view);
  RUN_TEST(test_a_day_of_ten_messages_and_six_photos);
}

}  // namespace photo_form_tests
