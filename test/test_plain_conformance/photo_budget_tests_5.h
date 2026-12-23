#pragma once
// Lane E2-PHO1, part five: the third review round (a restore never evicts, one warmth rule, a 404 forgets every named
// id by status, the size bound belongs to the head that refused, the bound lifts on bytes actually sent).
namespace photo_budget_tests {

// ---- round 3 item 1: a restore fills free slots only, never evicting -------------------------------------------------
// Chat A sends 38 photos, chat B 20 (every one in view): more than the 48 places they share, so A keeps the ids of its newest.
// Both restart. A's turn restores those; B's turn restores into the free slots only (the table's bound less A's), and the
// rest of B's photos are uploaded once each: B's restored ids stay, none of them is evicted by another restore of B's.
inline void test_a_restore_into_a_full_table_evicts_nothing() {
  Chat a(Opts{Wire::AnthropicId});
  Chat b(Opts{Wire::AnthropicId});   // its constructor clears the table: A's photos come after it
  b.b->chatKey = "2002";
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {
    a.b->advance(60), b.b->advance(60);
    if (t < 4) TXB_OK(a.turn("ten", out, a.album(t < 3 ? 10 : 8)));   // past the 48 places of both chats
    else TXB_OK(a.turn("more", out));
    if (t < 2) TXB_OK(b.turn("ten", out, b.album(10)));
    else TXB_OK(b.turn("more", out));
  }
  ip::loseKeptIdsForTest();   // the power cut: both chats' tables gone, head.json kept
  TXB_OK(a.b->powerCycle());
  TXB_OK(b.b->powerCycle());
  a.b->advance(60), b.b->advance(60);
  TXB_OK(a.turn("A after the restart", out));
  const int free = (int)ip::kMaxChatFileRefs - (int)ip::fileRefCount();
  TEST_ASSERT_TRUE_MESSAGE(free > 0 && free < 20, "B's 20 fit whole or not at all: the case proves nothing");
  std::map<int, std::string> before;
  for (int i = 0; i < 20; ++i) before[i] = b.ids[refOf(i)];
  const int uploads = b.uploads;
  const size_t pending = pv::pendingUploadDeletes();
  TXB_OK(b.turn("B after the restart", out));
  char msg[160];
  std::snprintf(msg, sizeof msg, "B uploaded %d photos again with %d free slots", b.uploads - uploads, free);
  TEST_ASSERT_TRUE_MESSAGE(b.uploads - uploads <= std::max(0, 20 - free), msg);
  int kept = 0;
  for (int i = 0; i < 20; ++i) kept += has(b.last(), "\"file_id\":\"" + before[i] + "\"");
  TEST_ASSERT_TRUE_MESSAGE(kept >= std::min(20, free), "a restored id of B was evicted by B's own restore");
  // Each of B's that found no place goes, and its photo's new copy takes the place of A's longest unused.
  TEST_ASSERT_TRUE_MESSAGE(pv::pendingUploadDeletes() - pending <= (size_t)(2 * (20 - free)), "a restore queued deletes");
}

// The restore itself, at the bound: A's 36 records leave 12 places, B's 20 go only into those (the most recently
// used first); nothing is evicted, A's ids all stay; a copy of B's with no slot is deleted at the provider (lane
// E2-FIX610: it would stay there for days, and its photo is uploaded again).
inline void test_a_restore_at_the_bound_fills_free_slots_only() {
  ip::loseKeptIdsForTest();
  const uint64_t now = 2000000000ull;
  std::vector<std::string> a, b;
  char mark[16];   // E2-FIX610: the upload's key (none here) and lifetime
  std::snprintf(mark, sizeof mark, " %08lx", (unsigned long)ip::kUploadExpiryE2S);
  const int nA = 36;
  for (int i = 0; i < nA; ++i) a.push_back("pa" + std::to_string(8000 + i) + " file_ra" + std::to_string(i) + " " + std::to_string(now - 600) + " " + std::to_string(now - 60) + mark);
  for (int i = 0; i < 20; ++i)   // B's record: entry i used i seconds before the restart
    b.push_back("pb" + std::to_string(8000 + i) + " file_rb" + std::to_string(i) + " " + std::to_string(now - 600) + " " + std::to_string(now - 10 - (uint64_t)i) + mark);
  ip::restoreKeptIds("chatA", a, 100000, now);
  ip::restoreKeptIds("chatB", b, 100000, now);
  const int free = (int)ip::kMaxChatFileRefs - nA;
  TEST_ASSERT_EQUAL_MESSAGE(20 - free, (int)pv::pendingUploadDeletes(), "a restore deletes what it has no slot for, only");
  TEST_ASSERT_EQUAL((int)ip::kMaxChatFileRefs, (int)ip::fileRefCount());
  for (int i = 0; i < nA; ++i)
    TEST_ASSERT_EQUAL_STRING_MESSAGE(("file_ra" + std::to_string(i)).c_str(), ip::heldFileId("chatA", "pa" + std::to_string(8000 + i), 100000).c_str(),
                                     "a restore evicted another chat's id");
  for (int i = 0; i < 20; ++i)
    TEST_ASSERT_EQUAL_MESSAGE(i < free, !ip::heldFileId("chatB", "pb" + std::to_string(8000 + i), 100000).empty(),
                              "the restore did not keep B's most recently used ids in the free slots");
  ip::loseKeptIdsForTest();
}

// ---- round 3 item 2: one warmth rule -----------------------------------------------------------------------------
// A turn with the wall clock unset, then one with it set; a clock stepped back; a gap inside the lifetime's margin
// (300 to 360 s): all warm, so the 25 photos in view keep their form (a cold open would trim them to 20).
inline void warmCase(const char* name, const std::function<void(Chat&)>& between) {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  for (int t = 0; t < 5; ++t) {
    c.b->advance(60);
    TXB_OK(c.turn("five", out, c.album(5)));
  }
  between(c);
  TXB_OK(c.turn("then", out));
  int ids = 0;
  for (int i = 0; i < 25; ++i) ids += c.formIn(c.last(), i) == Form::Id;
  TEST_ASSERT_EQUAL_MESSAGE(25, ids, name);
}
inline void test_one_warmth_rule_for_every_clock() {
  warmCase("an unset clock, then a set one", [](Chat& c) {
    const uint64_t epoch = c.b->epoch;
    c.b->advance(60);
    c.b->epoch = 0;
    plain::TurnOutcome out;
    TXB_OK(c.turn("no clock", out));   // its request stores lastReqAt 0
    c.b->epoch = epoch + 120;
  });
  warmCase("a clock stepped back", [](Chat& c) { c.b->epoch -= 600; });
  for (uint32_t gap : {300u, 330u, 359u})
    warmCase("a gap inside the lifetime and its margin", [gap](Chat& c) { c.b->advance(gap); });
}

// ---- round 3 item 3: a 404 forgets every id the request named, by status only -----------------------------------
inline void test_a_404_forgets_every_named_id_whatever_its_words() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("two", out, c.album(2)));
  c.b->advance(60);
  const std::string one = c.ids[refOf(0)];   // the answer names one of the two
  const int uploads = c.uploads;
  TXB_OK(c.turnWith("again", out, {}, {sp::httpError(404, errBody("not_found_error", ("File not found: " + one).c_str())), sp::say("ok")}));
  TEST_ASSERT_EQUAL_MESSAGE(uploads + 2, c.uploads, "a 404 forgot only the id its words named");
  TEST_ASSERT_FALSE(out.modelUnusable);
}
// A 400 resend carries the photos as their lines (no id); a 404 on it is the model's.
inline void test_a_400_then_a_404_marks_the_model() {
  Chat c(Opts{Wire::AnthropicId});
  plain::TurnOutcome out;
  TXB_OK(c.turn("look", out, c.album(1)));
  c.b->advance(60);
  (void)c.turnWith("again", out, {}, {sp::httpError(400, errBody("invalid_request_error", "x")),
                                      sp::httpError(404, errBody("not_found_error", "Not found."))});
  TEST_ASSERT_TRUE_MESSAGE(out.modelUnusable, "a 404 on a request that named no id did not mark the model");
}

// ---- round 3 item 4: a size bound proposed by one head is never set for the head that answers after a fall-over ---------
inline void test_a_fall_over_never_takes_the_refused_heads_size_bound() {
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
  TXB_OK(c.turn("one", out, c.album(1, 300000)));
  c.b->advance(60);
  (void)c.turnWith("two more", out, c.album(2, 300000),
                   {sp::httpError(413, errBody("request_too_large", "x")), sp::httpError(500), sp::httpError(500),
                    sp::httpError(500), sp::say("the other head answered")});
  TEST_ASSERT_TRUE(out.delivered);
  c.b->modelOverride = "claude-haiku-5-5";   // the head that answered serves the next turn
  c.b->advance(600);
  TXB_OK(c.turn("next", out));
  for (int i = 0; i < 3; ++i) expectForm(c, c.last(), i, Form::Pixels, "the answering head got the other head's size bound");
}

// ---- round 3 nit 5: the bound lifts only on photo bytes actually sent ------------------------------------------------
inline void test_the_size_bound_lifts_only_on_bytes_sent() {
  Chat c(Opts{Wire::OpenAI});
  plain::TurnOutcome out;
  sizeRig(c, out);   // the bound: 600,000 B
  c.b->advance(60);
  TXB_OK(c.turnWith("three more", out, c.album(3, 300000),
                    {sp::httpError(422, errBody("invalid_request_error", "x")), sp::say("answered without them")}));
  c.b->advance(60);
  TXB_OK(c.turn("next", out));
  int earlier = 0;
  for (int i = 0; i < 6; ++i) earlier += c.image(c.last(), i);
  TEST_ASSERT_EQUAL_MESSAGE(2, earlier, "the bound lifted on photos that went as their lines");
}

// ---- final check 3a: the head that takes over after a fall-over gets its own photo rung --------------------------------
// The first head's size refusal shed the photos of round one; the head after the fall-over is shown an out-of-view photo
// (a view) and refuses the size as well: that photo goes as its line and the head answers (never the history first).
inline void test_a_head_after_a_fall_over_gets_its_own_photo_rung() {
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
  c.b->registryDispatch = true;   // the history tool's view answer for a photo of this conversation
  c.b->reg.add("view", "", [](ArduinoJson::JsonObjectConst, const nimbus::orch::Principal&) {
    return nimbus::orch::ToolResult::ok("photo " + refOf(0) + ": shown here");
  });
  plain::TurnOutcome out;
  for (int t = 0; t < 8; ++t) {   // photo 0 leaves view (the inline budget keeps the newest six earlier ones)
    c.b->advance(60);
    TXB_OK(c.turn("photo " + std::to_string(t), out, c.album(1, 100000)));
  }
  c.b->advance(60);
  const std::string big = errBody("request_too_large", "x");
  (void)c.turnWith("look at the first one again", out, c.album(1, 100000),
                   {sp::httpError(413, big), sp::httpError(500), sp::httpError(500), sp::httpError(500),
                    sp::call("view", "{\"id\":\"" + refOf(0) + "\"}"), sp::httpError(413, big), sp::say("seen")});
  TEST_ASSERT_TRUE_MESSAGE(out.delivered, "the new head's size refusal failed the turn");
  expectForm(c, c.last(), 0, Form::Line, "the new head's size refusal");
}

// ---- final check 3c and 3d: the kept-id record ---------------------------------------------------------------------
// An entry head.json cannot hold is not recorded (headWithinLimits would refuse the whole head on every write).
inline void test_a_kept_id_too_long_for_head_json_is_not_recorded() {
  ip::loseKeptIdsForTest();
  const uint64_t epoch = 2000000000ull;
  ip::keepFileId("chatL", "p00000001", "file_short", 100000, false);
  ip::keepFileId("chatL", "p00000002", "file_" + std::string(150, 'x'), 100000, false);
  const std::vector<std::string> rec = ip::keptIdsRecord("chatL", 100000, epoch);
  for (const std::string& e : rec) TEST_ASSERT_TRUE_MESSAGE(e.size() <= tx::kHeadMaxString, "an entry head.json refuses");
  TEST_ASSERT_EQUAL(1, (int)rec.size());
  TEST_ASSERT_TRUE(rec[0].rfind("p00000001 file_short ", 0) == 0);
  ip::loseKeptIdsForTest();
}
// The record lists the most recently used first (the order a restore fills free slots in), whatever the table order.
inline void test_the_kept_id_record_is_most_recently_used_first() {
  ip::loseKeptIdsForTest();
  const uint64_t epoch = 2000000000ull;
  ip::keepFileId("chatO", "p0000000a", "file_a", 100000, false);   // used 30 s before the record
  ip::keepFileId("chatO", "p0000000b", "file_b", 120000, false);   // 10 s
  ip::keepFileId("chatO", "p0000000c", "file_c", 110000, false);   // 20 s
  const std::vector<std::string> rec = ip::keptIdsRecord("chatO", 130000, epoch);
  TEST_ASSERT_EQUAL(3, (int)rec.size());
  TEST_ASSERT_TRUE_MESSAGE(rec[0].rfind("p0000000b ", 0) == 0 && rec[1].rfind("p0000000c ", 0) == 0 &&
                               rec[2].rfind("p0000000a ", 0) == 0,
                           "the record is not most recently used first");
  ip::loseKeptIdsForTest();
}

inline void run5() {
  RUN_TEST(test_a_restore_into_a_full_table_evicts_nothing);
  RUN_TEST(test_a_restore_at_the_bound_fills_free_slots_only);
  RUN_TEST(test_one_warmth_rule_for_every_clock);
  RUN_TEST(test_a_404_forgets_every_named_id_whatever_its_words);
  RUN_TEST(test_a_400_then_a_404_marks_the_model);
  RUN_TEST(test_a_fall_over_never_takes_the_refused_heads_size_bound);
  RUN_TEST(test_the_size_bound_lifts_only_on_bytes_sent);
  RUN_TEST(test_a_head_after_a_fall_over_gets_its_own_photo_rung);
  RUN_TEST(test_a_kept_id_too_long_for_head_json_is_not_recorded);
  RUN_TEST(test_the_kept_id_record_is_most_recently_used_first);
}

}  // namespace photo_budget_tests
