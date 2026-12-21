#pragma once
// Lane E2-PHO1, part two: refusals, floor heads, upload time, and the prefix property over the whole matrix
// (photo_budget_tests.h holds the chat rig).
namespace photo_budget_tests {

// ---- E: refusals decided by status and behavior, never by the message's words ----------------------------
// A 400 or 422 on a request with photos goes once more with every photo it carried as its line (this turn only).
// Answered: only the photos new to the head stay refused. Refused again: the turn's normal failure, nothing kept. The
// messages name no image, or name one: the decision never moves with them.
struct RefusalCase {
  int status;
  bool answered;
  bool keepsArrival;
};
inline void refusalCase(const RefusalCase& k, const char* m) {
  Chat c(Opts{Wire::AnthropicInline});
  plain::TurnOutcome out;
  TXB_OK(c.turn("first", out, c.album(2)));
  c.b->advance(60);
  std::vector<sp::Step> steps = {sp::httpError(k.status, errBody("invalid_request_error", m))};
  steps.push_back(k.answered ? sp::say("answered without them") : sp::httpError(k.status, errBody("invalid_request_error", m)));
  const size_t before = c.b->model.requests().size();
  (void)c.turnWith("with a new one", out, c.album(1), steps);
  char msg[200];
  std::snprintf(msg, sizeof msg, "HTTP %d (%s), resend %s", k.status, m, k.answered ? "answered" : "refused");
  TEST_ASSERT_EQUAL_MESSAGE(before + 2, c.b->model.requests().size(), msg);   // exactly one extra request
  TEST_ASSERT_TRUE_MESSAGE(c.image(c.b->model.requests()[before].body, 2), msg);
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Line, msg);
  TEST_ASSERT_EQUAL_MESSAGE(k.answered, out.delivered, msg);
  c.b->advance(60);
  TXB_OK(c.turn("the turn after", out));
  expectForm(c, c.last(), 0, Form::Pixels, msg);   // an earlier photo is never kept refused
  expectForm(c, c.last(), 1, Form::Pixels, msg);
  TEST_ASSERT_TRUE_MESSAGE(k.keepsArrival ? !c.image(c.last(), 2) : c.image(c.last(), 2), msg);
}
inline void test_a_refusal_with_photos_is_checked_by_behavior_once() {
  const char* const messages[] = {"tools.0.input_schema: invalid", "The image format is not supported."};
  const RefusalCase cases[] = {{400, true, true}, {400, false, false}, {422, true, true}, {422, false, false}};
  for (const RefusalCase& k : cases)
    for (const char* m : messages) refusalCase(k, m);
}

// ---- item 4: a size refusal sends the photos as their lines first and keeps the history climb -------------------
// A 413 (the window: a photo in view and a long history), the photos go as their line ("over the model limit"); a
// second 413 still climbs the history (compaction or an omission) and the turn answers. Nothing is kept: the next turn
// shows the photos again. At the base the photos spent the one climb and the second refusal ended the turn.
inline void test_a_size_refusal_sheds_photos_then_still_climbs_the_history() {
  Chat c(Opts{Wire::AnthropicInline});
  plain::TurnOutcome out;
  for (int t = 0; t < 8; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("long turn " + std::to_string(t) + " " + std::string(6000, 'q'), out, t == 0 ? c.album(1) : std::vector<tx::Part>{}));
  }
  c.b->advance(60);
  const size_t before = c.b->model.requests().size();
  (void)c.turnWith("and now?", out, c.album(2),
                   {sp::httpError(413, errBody("request_too_large", "x")), sp::httpError(413, errBody("request_too_large", "x")),
                    sp::say("answered after the history climb")});
  TEST_ASSERT_TRUE_MESSAGE(out.delivered, "a size refusal with a photo ended the turn");
  TEST_ASSERT_TRUE(c.b->model.requests().size() >= before + 3);
  TEST_ASSERT_TRUE_MESSAGE(has(c.b->model.requests()[before + 1].body, tx::kPhotoOverLimit), "the photos were not sent as their line");
  TEST_ASSERT_FALSE(c.image(c.b->model.requests()[before + 1].body, 1));
  c.b->advance(60);
  TXB_OK(c.turn("the turn after", out));
  TEST_ASSERT_TRUE_MESSAGE(c.image(c.last(), 1), "a size refusal kept the photo out for ever");
  // Review (a): half the refused photo bytes (three of 60,000 B: 90,000 B) bound the earlier photos on this head, so
  // the next turns do not send the refused size again; a restart forgets it (not for ever).
  TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), 2), "the next turn sent the refused photo bytes again");
  c.b->advance(600);   // a cold open after the restart (while warm the set in view holds as it is)
  c.restart();
  TXB_OK(c.turn("after a restart", out));
  TEST_ASSERT_TRUE_MESSAGE(c.image(c.last(), 1) && c.image(c.last(), 2), "the size bound outlived a restart");
}

// ---- item 5: a refusal settled by another head after a fall-over keeps nothing ----------------------------------
inline void test_a_fall_over_never_settles_the_refused_heads_photos() {
  Chat c(Opts{Wire::AnthropicInline});
  c.b->failover = [](const plain::FailoverAsk&, std::vector<plain::FailoverTarget>& out) {
    plain::FailoverTarget t;
    t.provider = "anthropic";
    t.host = "api.anthropic.com";
    t.model = "claude-haiku-5-5";
    t.head.host = t.host;
    t.head.key = [] { return std::string("sk-fake-battery"); };
    t.cost.inMicroPerM = t.cost.outMicroPerM = 1000000;
    t.seesPhotos = true;
    out.push_back(t);
  };
  plain::TurnOutcome out;
  TXB_OK(c.turn("first", out, c.album(1)));
  c.b->advance(60);
  (void)c.turnWith("a new one", out, c.album(1),
                   {sp::httpError(422, errBody("invalid_request_error", "not about the photo")), sp::httpError(500), sp::httpError(500),
                    sp::httpError(500), sp::say("the other head answered")});
  TEST_ASSERT_TRUE_MESSAGE(out.delivered, "the fall-over did not answer");
  c.b->advance(60);
  TXB_OK(c.turn("the turn after", out));
  TEST_ASSERT_TRUE_MESSAGE(c.image(c.last(), 1), "another head's answer kept the refused head's photo refused");
}

// ---- item 6: a 404 on a request that named file ids never marks the head model unusable ----------------------------
inline void test_a_404_on_a_file_id_uploads_it_again_and_keeps_the_model() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->advance(60);
  const std::string first = c.ids[refOf(0)];
  const size_t before = c.b->model.requests().size();
  // The status and the type only (a message that names a file would be read as a refused file field by the markers).
  TXB_OK(c.turnWith("again", out, {}, {sp::httpError(404, errBody("not_found_error", "Not found.")), sp::say("here")}));
  TEST_ASSERT_EQUAL(before + 2, c.b->model.requests().size());
  TEST_ASSERT_TRUE(out.delivered);
  TEST_ASSERT_FALSE_MESSAGE(out.modelUnusable, "a 404 for a file id marked the head model unusable");
  TEST_ASSERT_TRUE(c.ids[refOf(0)] != first);
  expectForm(c, c.last(), 0, Form::Id, "after a 404");
  // A 404 on a request with no file id still marks the model, as before.
  Chat d(Opts{Wire::AnthropicInline});
  TXB_OK(d.turnWith("hello", out, {}, {sp::httpError(404, errBody("not_found_error", "Not found."))}));
  TEST_ASSERT_TRUE_MESSAGE(out.modelUnusable, "a 404 with no file id no longer marks an unknown model");
}

// ---- item 7: a floor head's album never fails the turn -----------------------------------------------------------
// A routed (85,000 B) head, three earlier photos, then an album of nine and history at its newest-six floor: the album
// and the earlier photos together stay within ten (one earlier photo), and when the body is over its cap with no
// history rung left the oldest photos go as their line: the turn answers.
inline void test_a_floor_heads_album_never_fails_the_turn() {
  Chat c(Opts{Wire::RoutedAnthropic});
  plain::TurnOutcome out;
  TXB_OK(c.turn("three", out, c.album(3)));
  c.b->advance(60);
  TXB_OK(c.turn("an album of nine", out, c.album(9)));
  int earlier = 0;
  for (int i = 0; i < 3; ++i) earlier += c.image(c.last(), i);
  TEST_ASSERT_EQUAL_MESSAGE(1, earlier, "a floor head's album and earlier photos passed ten");
  for (int t = 0; t < 6; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("long " + std::to_string(t) + " " + std::string(7000, 'q'), out));
  }
  c.b->advance(60);
  TXB_OK(c.turn("ten more", out, c.album(10)));
  TEST_ASSERT_TRUE_MESSAGE(out.delivered, "a floor head's album ended the turn");
}

// ---- B: what the inline budget costs in upload time, worst case (the device link's model) --------------------------
inline uint32_t uploadMs(size_t stored, bool fragmented) {
  const size_t b64 = (stored + 2) / 3 * 4;
  return nimbus::orch::roundOverheadMs(nimbus::orch::BudgetLink::Device, b64, fragmented, 0, 0) - nimbus::orch::kBudgetConnectMs;
}
inline void test_the_inline_budget_upload_seconds_are_reported() {
  const size_t before = tx::kInlinePhotoBytesInViewMax, def = tx::kPhotosInViewDefault * tx::kPhotoPlaceBytes;
  const size_t album = 2097152 + def;
  TEST_ASSERT_TRUE(def >= before && tx::kPhotosInViewDefault >= tx::kInlinePhotosInViewMax);
  TEST_ASSERT_TRUE(tx::kPhotosInViewMin * tx::kPhotoPlaceBytes <= before);
  char msg[240];
  std::snprintf(msg, sizeof msg,
                "E2-PHO1 inline photo upload per request, worst (fragmented) / best: before %u B %.1f / %.1f s; "
                "default %u B %.1f / %.1f s; album turn %u B %.1f / %.1f s",
                (unsigned)before, uploadMs(before, true) / 1000.0, uploadMs(before, false) / 1000.0, (unsigned)def,
                uploadMs(def, true) / 1000.0, uploadMs(def, false) / 1000.0, (unsigned)album, uploadMs(album, true) / 1000.0,
                uploadMs(album, false) / 1000.0);
  TEST_MESSAGE(msg);
  TEST_ASSERT_TRUE(uploadMs(def, true) > uploadMs(before, true));
}

// ---- the request's clock covers the photos' upload --------------------------------------------------------------
inline void test_a_long_inline_upload_never_takes_the_answers_time() {
  for (Wire w : {Wire::AnthropicInline, Wire::OpenAI, Wire::Mistral, Wire::RoutedAnthropic}) {
    Chat c(Opts{w});
    plain::TurnOutcome out;
    TXB_OK(c.turn("no photo yet", out));
    const uint32_t plainMs = c.b->model.requests().back().req.timeoutMs;
    c.b->advance(60);
    TXB_OK(c.turn("six of 250 KB", out, c.album(6, 250000)));
    const agent::HttpRequest& r = c.b->model.requests().back().req;
    const uint32_t upload = nimbus::orch::roundOverheadMs(nimbus::orch::BudgetLink::Device, 6 * ((250000 + 2) / 3 * 4), true, 0, 0) -
                            nimbus::orch::kBudgetConnectMs;
    char msg[160];
    std::snprintf(msg, sizeof msg, "%s: timeout %u ms with photos, %u ms without, upload %u ms", wireName(w),
                  (unsigned)r.timeoutMs, (unsigned)plainMs, (unsigned)upload);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(r.timeoutMs >= plainMs + upload, msg);
  }
}

}  // namespace photo_budget_tests

#include "photo_budget_tests_3.h"
