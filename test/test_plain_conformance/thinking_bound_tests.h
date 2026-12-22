#pragma once
// Lane E2-MDL1: signed thinking is bound to everything before it (models.toml thinking_bound). The fake server here applies
// the provider's own check (platform.claude.com, "Prefix checks on thinking blocks"; recorded 22 Dec 2026 on Sonnet and
// Opus 5.6, fixtures/anthropic_wire_2026-12): it keeps what stood before each thinking block it served, and answers the
// recorded 400 when a request sends the block back after anything else, or with a block left out between two others.
#include <functional>
#include <map>

#include "photo_budget_tests.h"

namespace photo_budget_tests {

struct BoundServer {
  struct Made {
    std::string before, prev;   // everything the provider read ahead of it, and the thinking block before it
  };
  using Fault = std::function<bool(const sp::Recorded&, int answered, sp::Step&)>;   // true: this answer instead
  std::map<std::string, Made> made;
  std::vector<sp::Step> steps;   // the model's answers, one an accepted request
  Fault fault;
  bool enforce = true;
  int answered = 0, refused = 0, mismatched = 0;
  int checks = 0;   // account checks (the one request with no tools), each answered
  std::vector<int> thinkingIn;   // thinking blocks each request carried

  static std::string plainBlock(JsonVariantConst block) {   // as the check compares it: a cache mark is no content
    JsonDocument d;
    d.set(block);
    d.remove("cache_control");
    std::string s;
    serializeJson(d, s);
    return s;
  }
  static std::string before(const JsonDocument& body, size_t messages) {
    std::string s;
    for (const char* part : {"system", "tools"})
      for (JsonVariantConst b : body[part].as<JsonArrayConst>()) s += plainBlock(b);
    for (size_t m = 0; m < messages; ++m) {
      s += body["messages"][m]["role"].as<std::string>() + ":";
      for (JsonVariantConst b : body["messages"][m]["content"].as<JsonArrayConst>())
        if (b["type"] != "thinking") s += plainBlock(b);
    }
    return s;
  }
  static std::string shortPixels(std::string s) {   // inline pixels by their size and first bytes (past the parser's string limit)
    const std::string key = "\"data\":\"";
    for (size_t at = 0; (at = s.find(key, at)) != std::string::npos; at += key.size()) {
      const size_t from = at + key.size(), end = s.find('"', from);
      if (end - from > 200) s.replace(from + 100, end - from - 100, std::to_string(end - from));
    }
    return s;
  }
  sp::Step operator()(const sp::Recorded& r, size_t) {
    JsonDocument body;
    TEST_ASSERT_FALSE(deserializeJson(body, shortPixels(r.body), DeserializationOption::NestingLimit(64)));
    if (!body["tools"].is<JsonArrayConst>()) return ++checks, sp::say("ok");
    const size_t messages = body["messages"].size();
    std::string last;
    int sent = 0;
    bool bound = true;
    for (size_t m = 0; m < messages; ++m)
      for (JsonVariantConst b : body["messages"][m]["content"].as<JsonArrayConst>()) {
        if (b["type"] != "thinking") continue;
        const std::string text = b["thinking"] | "";
        const Made& was = made[text];
        if (was.before != before(body, m) || (sent && was.prev != last)) bound = false;
        last = text;
        ++sent;
      }
    thinkingIn.push_back(sent);
    sp::Step s;
    if (fault && fault(r, answered, s)) return s;
    if (!bound) {
      ++mismatched;
      if (enforce) {
        ++refused;
        return sp::raw(400, fileText("test/support/fixtures/anthropic_wire_2026-12/error_photo_became_a_line.json"));
      }
    }
    TEST_ASSERT_TRUE_MESSAGE((size_t)answered < steps.size(), "the script ran out");
    s = steps[answered++];
    if (!s.thinking.empty()) made[s.thinking] = Made{before(body, messages), last};
    return s;
  }
};

inline sp::Step thinks(sp::Step s, int n) {
  s.thinking = "thought " + std::to_string(n);
  return s;
}
inline bool withPhoto(const sp::Recorded& r) { return has(r.body, "\"type\":\"image\""); }

// One turn of three rounds that think, then an answer; `photos` arrive with it.
struct BoundTurn {
  Chat c;
  BoundServer s;
  plain::TurnOutcome out;
  explicit BoundTurn(Wire w, const char* model = "claude-sonnet-5-6") : BoundTurn(Opts{w}, model) {}
  explicit BoundTurn(const Opts& o, const char* model = "claude-sonnet-5-6") : c(o) {
    c.b->modelOverride = model;
    s.steps = {thinks(sp::call("clock_now"), 1), thinks(sp::call("clock_now"), 2), thinks(sp::call("clock_now"), 3), sp::say("done")};
    c.b->model.respondWith([this](const sp::Recorded& r, size_t i) { return s(r, i); });
  }
  void run(int photos, const char* what) {
    TXB_OK(c.turnWith("look at this", out, c.album(photos), {}));
    TEST_ASSERT_TRUE_MESSAGE(out.delivered, what);
    TEST_ASSERT_EQUAL_MESSAGE((int)s.steps.size(), s.answered, what);
  }
  // The next turn starts clean: its second round carries its own thinking again.
  void thinksAgain(const char* what) {
    s.fault = nullptr;
    s.answered = 0;
    s.steps = {thinks(sp::call("clock_now"), 11), sp::say("and done")};
    c.b->advance(60);
    TXB_OK(c.turnWith("and now?", out, {}, {}));
    TEST_ASSERT_TRUE_MESSAGE(out.delivered, what);
    TEST_ASSERT_EQUAL_MESSAGE(1, s.thinkingIn.back(), what);
  }
};

// ---- (a) a photo changed its form in the middle of the turn ---------------------------------------------------------------
// Every way it can: refused, too large, its file lost and a new one named, its file lost and no new one taken. The turn is
// answered, no request is refused for its thinking, and from the change on none is sent; the next turn thinks as before.
inline void test_a_photo_that_changes_form_in_a_turn_drops_the_turns_thinking() {
  struct Way {
    const char* what;
    int status;
    const char* type;
    int uploadsFail;
  };
  const Way ways[] = {{"refused", 400, "invalid_request_error", 0},
                      {"too large", 413, "request_too_large", 0},
                      {"its file lost, uploaded again", 404, "not_found_error", 0},
                      {"its file lost, no upload taken", 404, "not_found_error", 500}};
  for (const Way& w : ways)
    for (int round : {1, 2}) {   // the answers there are when it happens
      BoundTurn t(Wire::AnthropicId);
      int hit = 0;
      t.s.fault = [&](const sp::Recorded& r, int answered, sp::Step& s) {
        if (hit || answered < round || !withPhoto(r)) return false;
        hit = (int)t.s.thinkingIn.size();
        t.c.failStatus = w.uploadsFail;
        s = sp::httpError(w.status, errBody(w.type, "x"));
        return true;
      };
      t.run(1, w.what);
      TEST_ASSERT_TRUE_MESSAGE(hit > 0, w.what);
      TEST_ASSERT_EQUAL_MESSAGE(0, t.s.refused, w.what);
      TEST_ASSERT_EQUAL_MESSAGE(round, t.s.thinkingIn[hit - 1], w.what);   // it was sent until then
      for (size_t i = hit; i < t.s.thinkingIn.size(); ++i) TEST_ASSERT_EQUAL_MESSAGE(0, t.s.thinkingIn[i], w.what);
      t.c.failStatus = 0;
      t.thinksAgain(w.what);
    }
}

// Views: more photos asked for than a request has places. An earlier view's photo gives its place up and its result reads
// a line: the same change, in the open turn's own results.
inline void test_views_that_give_their_place_up_never_cost_a_refused_request() {
  for (Wire w : {Wire::AnthropicInline, Wire::RoutedAnthropic}) {   // the heads whose photos keep a budget of bytes
    BoundTurn t(w);
    t.c.b->registryDispatch = true;
    t.c.b->reg.add("view", "", [](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
      return nimbus::orch::ToolResult::ok("photo " + a["id"].as<std::string>() + ": shown here");
    });
    constexpr int kPhotos = 20, kViews = 6;
    for (int i = 0; i < kPhotos; ++i) {   // a photo a message, then a turn that views the ones out of view again
      t.s.answered = 0;
      t.s.steps = {sp::say("ok")};
      TXB_OK(t.c.turnWith("one more", t.out, t.c.album(1), {}));
      t.c.b->advance(400);
    }
    t.s.steps.clear();
    t.s.answered = 0;
    for (int round = 0; round < 2; ++round) {
      std::vector<sp::Call> views(kViews);
      for (int i = 0; i < kViews; ++i) views[i].name = "view", views[i].argsJson = "{\"id\":\"" + refOf(round * kViews + i) + "\"}";
      t.s.steps.push_back(thinks(sp::calls(views), round));
    }
    t.s.steps.push_back(sp::say("seen them"));
    TXB_OK(t.c.turnWith("compare them", t.out, {}, {}));
    TEST_ASSERT_TRUE_MESSAGE(t.out.delivered, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(0, t.s.refused, wireName(w));
    TEST_ASSERT_EQUAL_MESSAGE(1, t.s.thinkingIn[kPhotos + 1], wireName(w));   // sent while nothing had changed
    TEST_ASSERT_EQUAL_MESSAGE(0, t.s.thinkingIn.back(), wireName(w));         // a view did give its place up
  }
}

// No form changes: the thinking of every round is sent back in every later one, with photos and without.
inline void test_steady_photos_keep_the_turns_thinking() {
  for (Wire w : {Wire::AnthropicId, Wire::AnthropicInline})
    for (int photos : {0, 1, 3}) {
      BoundTurn t(w);
      t.run(photos, wireName(w));
      const std::vector<int> want = {0, 1, 2, 3};
      TEST_ASSERT_TRUE_MESSAGE(t.s.thinkingIn == want, wireName(w));
      TEST_ASSERT_EQUAL(0, t.s.mismatched);
    }
}

// ---- (b) a plain 400 on a request that carried thinking ---------------------------------------------------------------------
// Any other cause of the same refusal (a tool server's list that changed, say): the request goes once more without the
// thinking, whatever the body's words, and the rest of the turn sends none.
inline void test_a_plain_400_on_thinking_is_asked_once_more_without_it() {
  for (int photos : {0, 1}) {
    BoundTurn t(Wire::AnthropicId);
    int hits = 0;
    t.s.fault = [&](const sp::Recorded&, int, sp::Step& s) {
      if (!t.s.thinkingIn.back()) return false;
      ++hits;
      s = sp::httpError(400, errBody("invalid_request_error", "words that say nothing"));
      return true;
    };
    t.run(photos, "answered without its thinking");
    TEST_ASSERT_EQUAL(1, hits);
    TEST_ASSERT_EQUAL((int)t.s.steps.size() + 1, (int)t.s.thinkingIn.size());   // one request more, no loop
    TEST_ASSERT_TRUE(t.c.b->engine->head()->refusedPhotos.empty());   // no photo is blamed
    t.thinksAgain("after a plain 400");
    if (photos) expectForm(t.c, t.c.last(), 0, Form::Id, "the photo shows again next turn");
  }
}

// A 400 of another cause is not hidden: one resend without the photos if there are any, one without the thinking if it
// is still sent, then the person's line.
inline void test_a_real_400_still_reaches_the_person() {
  for (int photos : {0, 1}) {
    BoundTurn t(Wire::AnthropicId);
    t.s.fault = [&](const sp::Recorded&, int answered, sp::Step& s) {
      if (answered < 1) return false;
      s = sp::httpError(400, errBody("invalid_request_error", "not about thinking"));
      return true;
    };
    (void)t.c.turnWith("look at this", t.out, t.c.album(photos), {});
    TEST_ASSERT_EQUAL(3, (int)t.s.thinkingIn.size());   // the answer, the refused request, its one resend
    TEST_ASSERT_TRUE(t.out.status != plain::StatusLine::None);
    TEST_ASSERT_EQUAL(0, t.s.thinkingIn.back());
  }
  // The first request carries no thinking: a refusal there is the person's at once.
  BoundTurn t(Wire::AnthropicId);
  t.s.fault = [&](const sp::Recorded&, int, sp::Step& s) {
    s = sp::httpError(400, errBody("invalid_request_error", "x"));
    return true;
  };
  (void)t.c.turnWith("hello", t.out, {}, {});
  TEST_ASSERT_EQUAL(1, (int)t.s.thinkingIn.size());
}

// A head whose thinking is bound to nothing keeps it: a photo that became a line changes no other byte, and a plain 400 is
// not asked again.
inline void test_a_head_whose_thinking_is_not_bound_keeps_it() {
  BoundTurn t(Wire::AnthropicId, "claude-opus-5");
  t.s.enforce = false;
  bool hit = false;
  t.s.fault = [&](const sp::Recorded& r, int answered, sp::Step& s) {
    if (hit || answered < 1 || !withPhoto(r)) return false;
    hit = true;
    s = sp::httpError(400, errBody("invalid_request_error", "x"));
    return true;
  };
  t.run(1, "claude-opus-5");
  const std::vector<int> want = {0, 1, 1, 2, 3};
  TEST_ASSERT_TRUE(t.s.thinkingIn == want);
  BoundTurn plain400(Wire::AnthropicId, "claude-opus-5");
  plain400.s.enforce = false;
  plain400.s.fault = [&](const sp::Recorded&, int answered, sp::Step& s) {
    if (answered < 1) return false;
    s = sp::httpError(400, errBody("invalid_request_error", "x"));
    return true;
  };
  (void)plain400.c.turnWith("hello", plain400.out, {}, {});
  TEST_ASSERT_EQUAL(2, (int)plain400.s.thinkingIn.size());
}

// ---- the review of 22 Dec 2026 (X10 to X12) ---------------------------------------------------------------------------------
// A power cut in the middle of a turn that thinks. The resumed turn has no answered request to compare with, and with no
// clock yet its photo goes as bytes where the cut turn named its file: the cut turn's thinking stays out, so no request
// is refused and the photo is not lost for it. With no photo nothing can have changed, and the thinking is sent.
inline void test_a_resumed_turn_with_a_photo_sends_no_thinking_of_the_cut_turn() {
  for (int photos : {0, 1})
    for (bool clock : {true, false}) {
      BoundTurn t(Wire::AnthropicId);
      txb::Battery& b = *t.c.b;
      b.killAtDispatch = (long)b.dispatches;
      (void)t.c.turnWith("look at this", t.out, t.c.album(photos), {});
      char what[64];
      std::snprintf(what, sizeof what, "%d photos, %s", photos, clock ? "clock set" : "no clock");
      TEST_ASSERT_TRUE_MESSAGE(b.killed, what);
      TEST_ASSERT_EQUAL_MESSAGE(1, t.s.answered, what);
      ip::loseKeptIdsForTest();
      if (!clock) b.epoch = 0;
      TXB_OK(b.restartAfterCut());
      TEST_ASSERT_EQUAL_MESSAGE((int)t.s.steps.size(), t.s.answered, what);   // the resumed turn went to its end
      TEST_ASSERT_EQUAL_MESSAGE(0, t.s.refused, what);
      TEST_ASSERT_EQUAL_MESSAGE((int)t.s.steps.size(), (int)t.s.thinkingIn.size(), what);   // no request twice
      TEST_ASSERT_EQUAL_MESSAGE(photos ? 0 : 1, t.s.thinkingIn[1], what);
      if (photos) expectForm(t.c, t.c.last(), 0, clock ? Form::Id : Form::Pixels, what);
    }
}

// The paid account check waits for the resend without the thinking: a 400 that one cures asks no check, and a 400 of
// another cause is checked once, when the resend is refused too.
inline void test_the_account_check_waits_for_the_resend_without_thinking() {
  for (bool cured : {true, false}) {
    BoundTurn t(Wire::AnthropicId);
    t.c.b->accountCheckDue = [](const std::string&) { return true; };
    t.s.fault = [&](const sp::Recorded&, int answered, sp::Step& s) {
      if (answered < 1 || (cured && !t.s.thinkingIn.back())) return false;
      s = sp::httpError(400, errBody("invalid_request_error", "x"));
      return true;
    };
    (void)t.c.turnWith("hello", t.out, {}, {});
    TEST_ASSERT_EQUAL(cured, t.out.delivered);
    TEST_ASSERT_EQUAL(cured ? 0 : 1, t.s.checks);
    TEST_ASSERT_EQUAL(cured ? (int)t.s.steps.size() + 1 : 3, (int)t.s.thinkingIn.size());
  }
}

// A fall-back head thinks for itself: what kept the thinking of the head before out says nothing of its own.
inline void test_a_fall_back_head_sends_its_own_thinking() {
  BoundTurn t(Wire::AnthropicId);
  t.c.b->failover = [](const plain::FailoverAsk&, std::vector<plain::FailoverTarget>& to) {
    plain::FailoverTarget next = standIn(Wire::AnthropicInline);
    next.model = "claude-haiku-5-5";
    to.push_back(next);
  };
  int plain400 = 0;
  t.s.fault = [&](const sp::Recorded& r, int answered, sp::Step& s) {
    if (answered < 1 || has(r.body, "claude-haiku-5-5")) return false;
    s = plain400++ ? sp::httpError(500) : sp::httpError(400, errBody("invalid_request_error", "x"));   // refused, then down
    return true;
  };
  t.run(0, "a fall-back after a plain 400");
  TEST_ASSERT_TRUE(has(t.c.last(), "claude-haiku-5-5"));
  const size_t n = t.s.thinkingIn.size();
  TEST_ASSERT_EQUAL(0, t.s.thinkingIn[n - 3]);   // its first request: the other head's thinking is not its own
  TEST_ASSERT_EQUAL(1, t.s.thinkingIn[n - 2]);
  TEST_ASSERT_EQUAL(2, t.s.thinkingIn[n - 1]);
  TEST_ASSERT_EQUAL(0, t.s.refused);
}

inline void runThinkingBound() {
  RUN_TEST(test_a_resumed_turn_with_a_photo_sends_no_thinking_of_the_cut_turn);
  RUN_TEST(test_the_account_check_waits_for_the_resend_without_thinking);
  RUN_TEST(test_a_fall_back_head_sends_its_own_thinking);
  RUN_TEST(test_a_photo_that_changes_form_in_a_turn_drops_the_turns_thinking);
  RUN_TEST(test_views_that_give_their_place_up_never_cost_a_refused_request);
  RUN_TEST(test_steady_photos_keep_the_turns_thinking);
  RUN_TEST(test_a_plain_400_on_thinking_is_asked_once_more_without_it);
  RUN_TEST(test_a_real_400_still_reaches_the_person);
  RUN_TEST(test_a_head_whose_thinking_is_not_bound_keeps_it);
}

}  // namespace photo_budget_tests
