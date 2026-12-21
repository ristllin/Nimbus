#pragma once
// Lane E2-FIX610, part six: a photo's copy at the provider lives 30 days at most (it was 2 hours, and 65 minutes unused).
// An id is named until 20 minutes before its expiry whenever it was last used, never after it; a conversation that is over
// keeps no copy. (Part seven: every way a copy ends.)
#include "nimbus/harness/plain/photo_copies.h"

namespace photo_budget_tests {

constexpr uint32_t kDay = 86400, kExpiry = ip::kUploadExpiryE2S;

// Time passes as on the device: the idle step runs meanwhile (an id past its age is dropped then).
inline void pass(Chat& c, uint32_t seconds) {
  while (seconds) {
    const uint32_t step = std::min(seconds, 1800u);
    c.b->advance(step);
    (void)pv::tendKeptUploads(c.b->ms);
    seconds -= step;
  }
}

// The first message after a break of 29 days names the copies it has: nothing uploaded again, the same ids; also across
// the 49.7-day wrap of the uptime clock and after a restart at the end of the break. The next break passes the expiry.
inline void test_a_break_of_days_uploads_nothing_again() {
  for (const bool restart : {false, true}) {
    Chat c(Opts{Wire::AnthropicId});
    c.b->ms = UINT32_MAX - 3 * kDay * 1000u;   // up for 46 days: the break passes the wrap
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(3)));
    const std::map<int, std::string> first = {{0, c.ids[refOf(0)]}, {1, c.ids[refOf(1)]}, {2, c.ids[refOf(2)]}};
    pass(c, 29 * kDay);
    if (restart) {
      c.restart();
      c.b->ms = 5000;   // the uptime starts again: the ids are older than it
    }
    TXB_OK(c.turn("and now?", out));
    TEST_ASSERT_EQUAL_MESSAGE(3, c.uploads, "a break inside the 30 days uploaded a photo again");
    for (const auto& f : first) TEST_ASSERT_TRUE_MESSAGE(has(c.last(), "\"file_id\":\"" + f.second + "\""), "not the copy it has");
    pass(c, kDay);   // thirty days after the upload
    TXB_OK(c.turn("still?", out));
    TEST_ASSERT_EQUAL_MESSAGE(6, c.uploads, "an expired copy was named");
    for (const auto& f : first) TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "\"file_id\":\"" + f.second + "\""), "an expired id was named");
  }
}

// Over any run of breaks (seconds to 35 days) and restarts, on a device up for months: no request names an id the
// provider has already let go, and none is uploaded again while the one it has is good for this whole warm window.
inline void test_an_id_is_named_until_its_expiry_and_never_past_it() {
  uint32_t renewed = 0, reused = 0;
  for (uint32_t seed = 1; seed <= 12; ++seed) {
    uint32_t s = seed;
    const auto rnd = [&s](uint32_t n) { return (s = s * 1664525u + 1013904223u) >> 8, (s >> 8) % n; };
    Chat c(Opts{Wire::AnthropicId});
    plain::TurnOutcome out;
    TXB_OK(c.turn("look", out, c.album(2)));
    std::map<std::string, uint64_t> since;   // id -> the wall clock at its upload
    for (int i = 0; i < 2; ++i) since[c.ids[refOf(i)]] = c.b->epoch;
    for (int t = 0; t < 25; ++t) {
      static const uint32_t kGaps[] = {60, 240, 3600, 7200, kDay, 12 * kDay, kExpiry - 1500, 35 * kDay};
      pass(c, kGaps[rnd(8)] + rnd(600));
      if (rnd(6) == 0) c.restart(), c.b->ms = 1000 + rnd(60000);
      const int before = c.uploads;
      const std::map<std::string, std::string> had = c.ids;
      TXB_OK(c.turn("again " + std::to_string(t), out));
      for (int i = 0; i < 2; ++i) {
        const std::string id = Chat::namedId(c.last(), i);
        TEST_ASSERT_FALSE_MESSAGE(id.empty(), "a photo in view went without an id");
        const uint64_t age = c.b->epoch - since[had.at(refOf(i))];
        char msg[120];
        std::snprintf(msg, sizeof msg, "seed %u turn %d: the copy is %llu s old", (unsigned)seed, t, (unsigned long long)age);
        if (id == had.at(refOf(i))) {
          TEST_ASSERT_TRUE_MESSAGE(age < kExpiry, msg);
          reused += c.uploads == before;
        } else {
          TEST_ASSERT_TRUE_MESSAGE(age + 20 * 60 + 5 * 60 + 60 >= kExpiry, msg);   // its margin, one lifetime, one turn
          since[id] = c.b->epoch;
          ++renewed;
        }
      }
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(renewed > 20 && reused > 200, "the runs reached both");
}

// A chat that never pauses (no cold open renews its ids): an id in use every quarter of an hour is still let go 20
// minutes before the provider's expiry, also where the uptime clock wraps meanwhile.
inline void test_an_id_in_constant_use_is_let_go_before_its_expiry() {
  ip::loseKeptIdsForTest();
  const uint32_t from = UINT32_MAX - 2 * kDay * 1000u;
  TEST_ASSERT_TRUE(ip::keepFileId("1001", "pa1", "file_a", from, false));
  uint32_t last = 0;
  for (uint32_t s = 900; s <= kExpiry; s += 900)
    if (!ip::heldFileId("1001", "pa1", from + s * 1000u).empty()) last = s;
  TEST_ASSERT_EQUAL_UINT32(kExpiry - 1800, last);   // the last quarter before its 20 minutes of margin
  TEST_ASSERT_EQUAL(1, (int)pv::pendingUploadDeletes());
  ip::loseKeptIdsForTest();
}

// The ages where a 32-bit clock can lie: 2^31 ms is 24 days 20 h 31 min (a signed read turns there), the expiry is 30 days,
// and the uptime clock wraps at 49 days 17 h. One break of each length with NO idle step in it (a busy or sleeping device),
// from an uptime just after a start and from one that wraps inside the break, in RAM and through head.json: the id is named
// while it is good for 20 minutes and one cache lifetime more, and never after it, also when its age has come round to young again.
inline void test_the_age_of_an_id_is_right_at_every_edge_of_the_clock() {
  constexpr uint32_t kHour = 3600;
  struct Edge {
    uint32_t after;
    bool held;
  };
  const Edge kEdges[] = {{24 * kDay + 20 * kHour, true},          {24 * kDay + 21 * kHour, true}, {29 * kDay + 23 * kHour, true},
                         {30 * kDay - 26 * 60, true},             {30 * kDay - 24 * 60, false},   {30 * kDay, false},
                         {49 * kDay + 17 * kHour + 180, false},   // 2^32 ms and 7 s: its age by the uptime clock is seconds
                         {50 * kDay + 3 * kHour, false},          {80 * kDay, false}};
  for (const uint32_t uptime : {5000u, UINT32_MAX - 10 * kDay * 1000u})
    for (const Edge& e : kEdges)
      for (const bool restart : {false, true}) {
        char what[96];
        std::snprintf(what, sizeof what, "%u s after the upload, uptime %u, restart %d", (unsigned)e.after, (unsigned)uptime, restart);
        Chat c(Opts{Wire::AnthropicId});
        c.b->ms = uptime;
        plain::TurnOutcome out;
        TXB_OK(c.turn("look", out, c.album(1)));
        const std::string id = c.ids[refOf(0)];
        for (uint32_t left = e.after; left; left -= std::min(left, kDay)) c.b->advance(std::min(left, kDay));
        if (restart) c.restart(), c.b->ms = 4000;
        TXB_OK(c.turn("and now?", out));
        TEST_ASSERT_EQUAL_MESSAGE(e.held, has(c.last(), "\"file_id\":\"" + id + "\""), what);
        TEST_ASSERT_EQUAL_MESSAGE(e.held ? 1 : 2, c.uploads, what);
      }
}

// A /clear: every copy of that conversation is deleted now, once each, also those only its head.json names (a restart
// before the /clear); another chat's stay. A chat that lost its access: all its conversations, the others' none.
inline void test_a_conversation_that_is_over_keeps_no_copy() {
  for (const bool restart : {false, true}) {
    Chat a(Opts{Wire::AnthropicId});
    plain::TurnOutcome out;
    TXB_OK(a.turn("ten", out, a.album(10)));
    a.b->advance(60);
    TXB_OK(a.turn("more", out, a.album(3)));
    if (restart) a.restart();
    ip::keepFileId("2002", "pb1", "file_other", a.b->ms, false);
    const size_t before = pv::pendingUploadDeletes();
    TEST_ASSERT_EQUAL_MESSAGE(13, plain::endPhotoCopies(a.b->files, a.b->chatKey, {a.b->ms, a.b->epoch}), restart ? "after a restart" : "in RAM");
    TEST_ASSERT_EQUAL(before + 13, pv::pendingUploadDeletes());
    TEST_ASSERT_EQUAL_STRING("file_other", ip::heldFileId("2002", "pb1", a.b->ms).c_str());
    TEST_ASSERT_EQUAL_STRING("", ip::heldFileId(a.b->chatKey, refOf(0), a.b->ms).c_str());
  }
  Chat c(Opts{Wire::AnthropicId});
  c.b->chatKey = "3003_c2";
  plain::TurnOutcome out;
  TXB_OK(c.turn("two", out, c.album(2)));
  const std::vector<std::string> folders = {"1001", "3003", "3003_c1", "3003_c2"};
  TEST_ASSERT_EQUAL_MESSAGE(0, plain::endRemovedPhotoCopies(c.b->files, folders, [](const std::string& chat) { return chat == "1001"; },
                                                            {c.b->ms, c.b->epoch}), "a chat with access lost its copies");
  TEST_ASSERT_EQUAL(2, plain::endRemovedPhotoCopies(c.b->files, folders, [](const std::string& chat) { return chat == "3003"; },
                                                    {c.b->ms, c.b->epoch}));
  // A record past its expiry names nothing the provider still has: no request for it.
  c.b->advance(31 * kDay);
  TEST_ASSERT_EQUAL(0, plain::endPhotoCopies(c.b->files, c.b->chatKey, {c.b->ms, c.b->epoch}));
  TEST_ASSERT_EQUAL_STRING("1001", plain::chatOfKey("1001").c_str());
  TEST_ASSERT_EQUAL_STRING("1001", plain::chatOfKey("1001_c12").c_str());
  TEST_ASSERT_EQUAL_STRING("my_chat", plain::chatOfKey("my_chat").c_str());
  TEST_ASSERT_EQUAL_STRING("a_c", plain::chatOfKey("a_c").c_str());
}

inline void run6() {
  RUN_TEST(test_a_break_of_days_uploads_nothing_again);
  RUN_TEST(test_an_id_is_named_until_its_expiry_and_never_past_it);
  RUN_TEST(test_an_id_in_constant_use_is_let_go_before_its_expiry);
  RUN_TEST(test_the_age_of_an_id_is_right_at_every_edge_of_the_clock);
  RUN_TEST(test_a_conversation_that_is_over_keeps_no_copy);
}

}  // namespace photo_budget_tests
