#pragma once
// Lane E2-FIX650, item 107 (4): a head the tables take for one that sees photos refuses every request that carries one. Its first
// refusal sends the round once more with the photos as their lines; a photo that was not in that request rode in the next one, was
// refused too, and that ended the turn. After a photo refusal no photo rides at that head for the rest of the turn.
namespace photo_budget_tests {

// Twelve stored photos; the head refuses each request with an image in it and else plays `steps`.
struct BlindHead : Chat {
  std::vector<sp::Step> steps;
  size_t at = 0;
  int refused = 0;
  plain::TurnOutcome out;
  explicit BlindHead(Wire w) : Chat(Opts{w}) {
    bindNamedView(*this);
    for (int t = 0; t < 3; ++t) {
      b->advance(60);
      TXB_OK(turn("four", out, album(4)));
    }
    b->advance(60);
  }
  void ask(std::vector<sp::Step> script, int status) {
    steps = std::move(script);
    b->model.respondWith([this, status](const sp::Recorded& r, size_t) {
      if (imagesIn(*this, r.body)) return ++refused, sp::httpError(status, errBody("invalid_request_error", "words nobody reads"));
      return at < steps.size() ? steps[at++] : sp::say("I cannot see them.");
    });
    openTurn({});
    TXB_OK(b->owner("what is on the old ones?", out, {}));
    closeTurn();
  }
};

inline void test_fix650_107_after_a_photo_refusal_no_photo_rides_for_the_rest_of_the_turn() {
  for (Wire w : {Wire::AnthropicInline, Wire::RoutedAnthropic, Wire::Mistral})
    for (int status : {400, 422}) {
      BlindHead c(w);
      c.ask({viewOf(0), viewOf(1), viewOf(9), sp::say("I cannot see them.")}, status);
      const std::string at = std::string(wireName(w)) + ", " + std::to_string(status);
      TEST_ASSERT_TRUE_MESSAGE(c.out.delivered, at.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(1, c.refused, at.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(4, (int)c.at, at.c_str());
      TEST_ASSERT_TRUE_MESSAGE(has(saidOf(c, 9), "the provider refused this photo"), (at + saidOf(c, 9)).c_str());
      for (int i : {0, 1}) {   // never sent, so nobody refused them: the view says that this request shows none
        TEST_ASSERT_FALSE_MESSAGE(has(saidOf(c, i), "refused"), (at + saidOf(c, i)).c_str());
        TEST_ASSERT_TRUE_MESSAGE(has(saidOf(c, i), "no place for a viewed photo in this request"), (at + saidOf(c, i)).c_str());
      }
    }
}

inline void run10() { RUN_TEST(test_fix650_107_after_a_photo_refusal_no_photo_rides_for_the_rest_of_the_turn); }

}  // namespace photo_budget_tests
