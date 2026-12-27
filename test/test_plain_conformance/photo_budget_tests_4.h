#pragma once
// Lane E2-PHO1, part four: the second review round (pins from the open, restored ids, the second 404, the size bound's
// rules, the card-absent id, the per-entry delete bound, explicit zero caps, refused albums, the set's worst upload
// status, the shed order).
namespace photo_budget_tests {

// ---- round 2 item 1: the turn's photos in view are pinned before its first render ------------------------------------
// Chat A: 19 photos in view by id and its OLDEST with no id (an earlier 400; the first the render reaches); chat B fills
// the table. A warm turn: that photo is uploaded and takes chat B's room, never one of A's photos in view (at the base
// they were pinned only as the render named them: a cascade of uploads): exactly one upload, no other id.
inline void test_a_warm_turn_uploads_one_photo_and_moves_no_other_id() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 2; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("ten", out, c.album(10)));
  }
  ip::forgetFileIds(c.b->chatKey, {c.ids[refOf(0)]});   // its id gone (an earlier 400): in view, no id
  std::map<int, std::string> before;
  for (int i = 1; i < 20; ++i) before[i] = c.ids[refOf(i)];
  for (size_t i = ip::fileRefCount(); i < ip::kMaxChatFileRefs; ++i)
    ip::keepFileId("chatB", "pb" + std::to_string(5000 + i), "file_b" + std::to_string(i), c.b->ms);
  const int uploads = c.uploads;
  c.b->advance(60);
  TXB_OK(c.turn("and now?", out));
  TEST_ASSERT_EQUAL_MESSAGE(uploads + 1, c.uploads, "a warm turn uploaded more than the one photo with no id");
  for (int i = 1; i < 20; ++i)
    TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "\"file_id\":\"" + before[i] + "\""), "an id in view changed inside a warm turn");
  TEST_ASSERT_TRUE(has(c.last(), "\"file_id\":\"" + c.ids[refOf(0)] + "\""));
}

// ---- round 2 item 2: ids restored after a restart are not pinned ---------------------------------------------------
// 44 ids restored for chat A after a restart (at most 30 in view, 14 out of view), chat B in the rest of the table, then an
// album: its uploads take A's out-of-view ids' room, never chat B's, and every album photo goes by its id.
inline void test_a_restart_with_44_ids_and_an_album_names_the_album_by_id() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("ten", out, c.album(t < 4 ? 10 : 4)));
  }
  c.b->advance(60);
  c.restart();
  for (size_t i = 0; i + 44 < ip::kMaxChatFileRefs; ++i)
    ip::keepFileId("chatB", "pb" + std::to_string(6000 + i), "file_b" + std::to_string(i), c.b->ms);
  c.b->advance(60);
  TXB_OK(c.turn("an album", out, c.album(10)));
  for (int i = 44; i < 54; ++i) expectForm(c, c.last(), i, Form::Id, "the album after a restart");
  for (size_t i = 0; i + 44 < ip::kMaxChatFileRefs; ++i)
    TEST_ASSERT_EQUAL_STRING_MESSAGE(("file_b" + std::to_string(i)).c_str(),
                                     ip::heldFileId("chatB", "pb" + std::to_string(6000 + i), c.b->ms).c_str(),
                                     "the album took another chat's id while this chat had out-of-view ids");
}

// ---- round 2 item 3: a second 404 after the resend with fresh ids is the model's -------------------------------
inline void test_a_second_404_after_fresh_ids_marks_the_model() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->advance(60);
  const std::string nf = errBody("not_found_error", "Not found.");
  (void)c.turnWith("again", out, {}, {sp::httpError(404, nf), sp::httpError(404, nf)});
  TEST_ASSERT_TRUE_MESSAGE(out.modelUnusable, "a 404 on fresh ids did not mark the retired model");
  TEST_ASSERT_EQUAL_MESSAGE(2, c.uploads, "the photo was uploaded again more than once");
}

// ---- round 2 item 4: the size bound's rules ------------------------------------------------------------------------
// Three photos of 300,000 B. A 413, then the resend with the photos shed answered (the photos were the cause): the
// bound is half the refused bytes, never under 600,000 B: the next turn shows two earlier photos, not three.
inline void sizeRig(Chat& c, plain::TurnOutcome& out) {
  TXB_OK(c.turn("one", out, c.album(1, 300000)));
  c.b->advance(60);
  TXB_OK(c.turnWith("two more", out, c.album(2, 300000),
                    {sp::httpError(413, errBody("request_too_large", "x")), sp::say("answered without the photos")}));
  TEST_ASSERT_TRUE(out.delivered);
}
inline void test_the_size_bound_is_set_only_when_the_photos_were_the_cause() {
  Chat c(Opts{Wire::OpenAI});
  plain::TurnOutcome out;
  sizeRig(c, out);
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  TEST_ASSERT_TRUE_MESSAGE(c.image(c.last(), 1) && c.image(c.last(), 2), "the bound took the newest photos");
  TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), 0), "the refused photo bytes went out again");
}
// Not set when the history had to climb as well (the photos were not proven the cause).
inline void test_the_size_bound_is_not_set_when_the_history_climbed() {
  Chat c(Opts{Wire::OpenAI});
  plain::TurnOutcome out;
  for (int t = 0; t < 8; ++t) {   // a history the climb can take from
    c.b->advance(60);
    TXB_OK(c.turn("long turn " + std::to_string(t) + " " + std::string(6000, 'q'), out));
  }
  c.b->advance(60);
  const std::string refused = errBody("request_too_large", "x");
  TXB_OK(c.turnWith("three", out, c.album(3, 300000), {sp::httpError(413, refused), sp::httpError(413, refused), sp::say("ok")}));
  TEST_ASSERT_TRUE(out.delivered);
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "after a refusal the history cured");
}
// The floor: a refusal of small photos never bounds the earlier photos under 600,000 B (never none).
inline void test_the_size_bound_never_falls_under_its_floor() {
  Chat c(Opts{Wire::OpenAI});
  plain::TurnOutcome out;
  TXB_OK(c.turn("one", out, c.album(1, 20000)));
  c.b->advance(60);
  TXB_OK(c.turnWith("two more", out, c.album(2, 20000),
                    {sp::httpError(413, errBody("request_too_large", "x")), sp::say("answered without the photos")}));
  for (int k = 0; k < 2; ++k) {   // a second refusal the same way: the bound stays at its floor, never halved again
    c.b->advance(60);
    TXB_OK(c.turnWith("again", out, {}, {sp::httpError(413, errBody("request_too_large", "x")), sp::say("ok")}));
  }
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "under the floor");
}
// Lifted: a later turn whose photos carry more bytes than the bound is answered with none shed.
inline void test_the_size_bound_lifts_when_more_photo_bytes_are_answered() {
  Chat c(Opts{Wire::OpenAI});
  plain::TurnOutcome out;
  sizeRig(c, out);
  c.b->advance(60);
  TXB_OK(c.turn("an album", out, c.album(3, 300000)));   // 900,000 B with the earlier ones in view, answered
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  int earlier = 0;
  for (int i = 0; i < 6; ++i) earlier += c.image(c.last(), i);
  TEST_ASSERT_EQUAL_MESSAGE(5, earlier, "the bound stayed after a larger photo request was answered");
}

// ---- round 2 item 5: with no card a held id still names an earlier photo -------------------------------------------
inline void test_a_held_id_needs_no_card_copy() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->photoStore.erase(refOf(0));   // the card file cannot be read on turn two
  c.b->advance(30 * 60);
  TXB_OK(c.turn("and the first?", out));
  expectForm(c, c.last(), 0, Form::Id, "the card copy unreadable, the id held");
}

// ---- unsure b: an unset wall clock is warm: nothing leaves view and nothing comes back ----------------------------------
inline void test_an_unset_clock_changes_no_photos_form() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {   // warm turns: the set grows to 25 (past the cold budget of 20)
    c.b->advance(60);
    TXB_OK(c.turn("five", out, c.album(5)));
  }
  const uint64_t epoch = c.b->epoch;
  c.b->epoch = 0;   // the wall clock lost (before SNTP after a restart of the clock source)
  c.b->advance(60);
  c.b->epoch = 0;
  TXB_OK(c.turn("no clock", out));
  int ids = 0;
  for (int i = 0; i < 25; ++i) ids += c.formIn(c.last(), i) == Form::Id;
  TEST_ASSERT_EQUAL_MESSAGE(25, ids, "an unset clock read as cold: the set was trimmed inside a warm window");
  c.b->epoch = epoch + 120;
}

// ---- round 2 nit 6: the delete bound per kept entry (engine 1's 32, engine 2's 64) --------------------------------
inline void test_the_delete_bound_follows_each_kept_entry() {
  ip::loseKeptIdsForTest();
  std::vector<std::string> first;
  for (int i = 0; i < 30; ++i) {   // 30 deletions already queued
    ip::keepFileId("chatC", "pc" + std::to_string(7000 + i), "file_c" + std::to_string(i), 0);
    first.push_back("file_c" + std::to_string(i));
  }
  ip::forgetFileIds("chatC", first);
  for (int i = 0; i < 16; ++i) ip::keepEngine1RefForTest("chatA", "pa" + std::to_string(7000 + i), "file_e1_" + std::to_string(i), 0);
  for (int i = 0; i < 20; ++i) ip::keepFileId("chatB", "pb" + std::to_string(7000 + i), "file_e2_" + std::to_string(i), 0);
  TEST_ASSERT_EQUAL(16, pv::tendKeptUploads(62u * 60u * 1000u));   // 62 minutes: engine 1's ids idle, engine 2's not
  TEST_ASSERT_EQUAL_MESSAGE(32, (int)pv::pendingUploadDeletes(), "engine 1's ids passed its delete bound of 32");
  TEST_ASSERT_EQUAL(0, pv::tendKeptUploads(ip::kKeptIdIdleE2Ms));   // E2-FIX610: only their age, near the 30 days
  TEST_ASSERT_EQUAL(20, pv::tendKeptUploads(ip::kKeptIdIdleE2Ms + 1));
  TEST_ASSERT_EQUAL_MESSAGE(52, (int)pv::pendingUploadDeletes(), "engine 2's ids were held to engine 1's bound");
  ip::loseKeptIdsForTest();
}

// ---- unsure c: an album of ten on a floor head leaves no earlier place (0 is none, never the default) -----------------
inline void test_a_floor_heads_album_of_ten_leaves_no_earlier_photo() {
  Chat c(Opts{Wire::RoutedAnthropic});
  plain::TurnOutcome out;
  TXB_OK(c.turn("four", out, c.album(4)));
  c.b->advance(60);
  TXB_OK(c.turn("an album of ten", out, c.album(10)));
  for (int i = 0; i < 4; ++i) TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), i), "an album of ten left an earlier photo in view");
  // The turn's stored open lists the album alone: 0 earlier places is none, never the default four.
  std::vector<std::string> open;
  for (const tx::Item& it : engine_tests::storedOf(*c.b))
    if (it.kind == tx::ItemKind::TurnOpen) open = it.photos;
  TEST_ASSERT_EQUAL_MESSAGE(10, (int)open.size(), "the open listed earlier photos a floor head has no place for");
}

// ---- unsure d: a refused album keeps none of its photos for good --------------------------------------------------
inline void test_a_refused_album_keeps_none_for_good() {
  Chat c(Opts{Wire::AnthropicInline});
  plain::TurnOutcome out;
  (void)c.turnWith("three", out, c.album(3),
                   {sp::httpError(422, errBody("invalid_request_error", "x")), sp::say("answered without them")});
  c.b->advance(60);
  TXB_OK(c.turn("the turn after", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "an album refused once");
}

// ---- unsure e: a set's status is its first down status -------------------------------------------------------------
inline void test_an_albums_worst_upload_status_is_kept() {
  const int seqs[][4] = {{201, 429, 201, 201}, {201, 201, 500, 201}, {0, 201, 201, 201}, {201, 201, 201, 201}, {400, 201, 201, 201}};
  const bool down[] = {true, true, true, false, false};
  for (size_t k = 0; k < sizeof down; ++k) {
    int st = pv::kUploadStatusNone;
    for (int code : seqs[k]) st = pv::worseUploadStatus(st, code);
    TEST_ASSERT_EQUAL_MESSAGE(down[k], pv::uploadsDownStatus(st), std::to_string(k).c_str());
  }
}

// ---- unsure f: the over-cap photo rung sheds the oldest photo first (the request's message order) -------------------
// A routed (85,000 B) head: four photos one a turn, then a long turn sized from the request before so the body is over
// the cap by less than one photo's share with no history rung left (the newest six turns hold the photos): exactly one
// photo goes as its line, and it is the oldest.
inline size_t capText(const std::string& body) {   // the body as the cap counts it: text, 6,000 B a photo
  size_t n = body.size(), at = 0, photos = 0;
  const std::string data = "\"media_type\":\"image/jpeg\",\"data\":\"";   // the Anthropic wire's photo bytes
  for (at = body.find(data); at != std::string::npos; at = body.find(data, at + 1)) {
    const size_t from = at + data.size(), end = body.find('"', from);
    n -= end - from;
    ++photos;
  }
  return n + photos * tx::kPhotoCapBytes;
}
inline void test_the_over_cap_rung_sheds_the_oldest_photo_first() {
  Chat c(Opts{Wire::RoutedAnthropic});
  c.b->compaction = false;   // the ladder alone (compaction would summarize the photos' turns)
  plain::TurnOutcome out;
  for (int t = 0; t < 4; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("photo " + std::to_string(t) + " " + std::string(9000, 'p'), out, c.album(1)));
  }
  c.b->advance(60);
  TXB_OK(c.turn("medium " + std::string(11000, 'm'), out));   // each owner text under the inline message cap
  const size_t now = capText(c.last());
  const size_t over = tx::kFloorHeadBodyCap + tx::kPhotoCapBytes / 2;   // half a photo over the cap
  c.b->advance(60);
  TXB_OK(c.turn("long " + std::string(over > now + 400 ? over - now - 400 : 1, 'q'), out));
  TEST_ASSERT_TRUE(out.delivered);
  int shed = 0;
  for (int i = 0; i < 4; ++i) shed += !c.image(c.last(), i);
  char msg[120];
  std::snprintf(msg, sizeof msg, "%d photos shed (the body before was %u B as the cap counts it)", shed, (unsigned)now);
  TEST_ASSERT_EQUAL_MESSAGE(1, shed, msg);
  TEST_ASSERT_FALSE_MESSAGE(c.image(c.last(), 0), "a newer photo was shed before the oldest");
}

inline void run5();
inline void run6();
inline void run7();
inline void run8();
inline void run9();
inline void run10();
inline void run4() {
  RUN_TEST(test_a_warm_turn_uploads_one_photo_and_moves_no_other_id);
  RUN_TEST(test_a_restart_with_44_ids_and_an_album_names_the_album_by_id);
  RUN_TEST(test_a_second_404_after_fresh_ids_marks_the_model);
  RUN_TEST(test_the_size_bound_is_set_only_when_the_photos_were_the_cause);
  RUN_TEST(test_the_size_bound_is_not_set_when_the_history_climbed);
  RUN_TEST(test_the_size_bound_never_falls_under_its_floor);
  RUN_TEST(test_the_size_bound_lifts_when_more_photo_bytes_are_answered);
  RUN_TEST(test_a_held_id_needs_no_card_copy);
  RUN_TEST(test_the_delete_bound_follows_each_kept_entry);
  RUN_TEST(test_an_unset_clock_changes_no_photos_form);
  RUN_TEST(test_a_floor_heads_album_of_ten_leaves_no_earlier_photo);
  RUN_TEST(test_a_refused_album_keeps_none_for_good);
  RUN_TEST(test_an_albums_worst_upload_status_is_kept);
  RUN_TEST(test_the_over_cap_rung_sheds_the_oldest_photo_first);
  run5();
  run6();
  run7();
  run8();
  run9();
  run10();
}

}  // namespace photo_budget_tests

#include "photo_budget_tests_5.h"
#include "photo_budget_tests_6.h"
#include "photo_budget_tests_7.h"
#include "photo_budget_tests_8.h"
#include "photo_view_place_tests.h"
#include "photo_blind_head_tests.h"
