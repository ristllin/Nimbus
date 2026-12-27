#pragma once
// Lane E2-FIX650, item 111: at a model that takes four photos a request, four earlier photos in view left no place for an older one
// the assistant wants to look at again. The oldest of an earlier message gives its place up; a photo of the turn's own never does.
namespace photo_budget_tests {

inline sp::Step viewOf(int i) { return sp::call("view", "{\"id\":\"" + refOf(i) + "\"}"); }
// A chat on glm-5.3-flash (images_max 4) with `n` photos, each in a message of its own.
struct FourPlaces : Chat {
  static Opts opts() {
    Opts o{Wire::Zai};
    o.model = "glm-5.3-flash";
    return o;
  }
  plain::TurnOutcome out;
  explicit FourPlaces(int n) : Chat(opts()) {
    b->registryDispatch = true;
    b->reg.add("view", "", [](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
      return nimbus::orch::ToolResult::ok(std::string("photo ") + (a["id"] | "") + ": shown here");
    });
    for (int i = 0; i < n; ++i) say({sp::say("ok")}, album(1));
  }
  void say(std::vector<sp::Step> steps, std::vector<tx::Part> parts = {}) {
    b->advance(60);
    TXB_OK(turnWith("message", out, std::move(parts), std::move(steps)));
    TEST_ASSERT_TRUE(out.delivered);
  }
  // The photos request `back` from the last carries as images.
  std::string images(int back = 0) const {
    const auto& reqs = b->model.requests();
    std::string s;
    for (int i = 0; i < photos; ++i) s += image(reqs[reqs.size() - 1 - (size_t)back].body, i) ? std::to_string(i) + " " : "";
    return s;
  }
};

inline void test_fix650_111_a_view_takes_the_place_of_the_oldest_earlier_photo() {
  for (int wanted : {0, 1, 2}) {   // out of the photos in view (0), in view past the model's four (1, 2)
    FourPlaces c(7);
    TEST_ASSERT_EQUAL_STRING("3 4 5 6 ", c.images().c_str());
    c.say({viewOf(wanted), sp::call("nothing", "{}"), sp::say("seen")});
    TEST_ASSERT_EQUAL_STRING("3 4 5 6 ", c.images(2).c_str());
    for (int back : {1, 0}) TEST_ASSERT_EQUAL_STRING((std::to_string(wanted) + " 4 5 6 ").c_str(), c.images(back).c_str());
    TEST_ASSERT_FALSE(has(c.last(), "no place for a viewed photo"));
    expectForm(c, c.last(), 3, Form::Line, "the oldest of the four");
    c.say({sp::say("ok")});
    TEST_ASSERT_EQUAL_STRING_MESSAGE("3 4 5 6 ", c.images().c_str(), "the next message has the newest four again");
  }
}
// One place: the newest view has it, and a view of the photo that gave its place up is a view as any other.
inline void test_fix650_111_a_second_view_takes_the_same_place() {
  FourPlaces c(7);
  c.say({viewOf(0), viewOf(1), viewOf(3), sp::say("seen")});
  TEST_ASSERT_EQUAL_STRING("0 4 5 6 ", c.images(2).c_str());
  TEST_ASSERT_EQUAL_STRING("1 4 5 6 ", c.images(1).c_str());
  TEST_ASSERT_EQUAL_STRING("3 4 5 6 ", c.images(0).c_str());
}
// The photos of the turn's own message stay, whatever is viewed: the view says why it shows nothing. With fewer of its own, an
// earlier one goes.
inline void test_fix650_111_the_turns_own_photos_never_give_a_place() {
  FourPlaces c(3);
  c.say({viewOf(0), sp::say("seen")}, c.album(4));
  TEST_ASSERT_EQUAL_STRING("3 4 5 6 ", c.images().c_str());
  TEST_ASSERT_TRUE(has(c.last(), "the model takes 4 photos a request and the photos in view fill them"));
  c.say({viewOf(0), sp::say("seen")}, c.album(3));   // 7 8 9, and 3 of the message before
  TEST_ASSERT_EQUAL_STRING("3 7 8 9 ", c.images(1).c_str());
  TEST_ASSERT_EQUAL_STRING("0 7 8 9 ", c.images().c_str());
}
// A view that cannot be shown at this model whatever the places, a photo larger than it takes, takes nothing from anybody.
inline void test_fix650_111_a_view_that_cannot_show_leaves_the_photos() {
  FourPlaces c(0);
  c.say({sp::say("ok")}, c.album(1, 6u * 1024 * 1024));
  for (int i = 1; i < 7; ++i) c.say({sp::say("ok")}, c.album(1));
  c.say({viewOf(0), sp::say("no")});
  TEST_ASSERT_EQUAL_STRING("3 4 5 6 ", c.images().c_str());
}

// A model that wants every photo it does not see, round after round (ten photos, four places): it gets one more each round until
// the turn's own bounds end that, and the person gets its words then. `last`: what it answers when no tool is left to call.
inline void viewsWithoutEnd(const sp::Step& last, const char* words) {
  FourPlaces c(10);
  const size_t before = c.b->model.requests().size(), sentBefore = c.b->sent.size();
  std::set<int> seen;
  size_t views = 0;
  bool toolFree = false;
  c.b->model.respondWith([&](const sp::Recorded& r, size_t index) {
    std::vector<sp::Call> want;
    size_t carried = 0;
    for (int i = 0; i < 10; ++i) {
      if (c.image(r.body, i)) seen.insert(i), ++carried;
      else want.push_back(sp::Call{"view", "{\"id\":\"" + refOf(i) + "\"}", "r" + std::to_string(index) + "v" + std::to_string(i)});
    }
    TEST_ASSERT_EQUAL_MESSAGE(4, (int)carried, "the model's places, all used and never more");
    toolFree = has(r.body, "[device] limit reached");
    if (toolFree) return last;
    views += want.size();
    return sp::calls(want);
  });
  c.b->advance(60);
  TXB_OK(c.turnWith("tell me what is on all my photos", c.out, {}, {}));
  const size_t requests = c.b->model.requests().size() - before;
  const std::string say = std::to_string(requests) + " requests, " + std::to_string(views) + " views, " + std::to_string(seen.size()) + " photos seen";
  TEST_MESSAGE(say.c_str());
  TEST_ASSERT_TRUE_MESSAGE(toolFree, (say + ": not ended by the turn's own limit").c_str());
  TEST_ASSERT_TRUE_MESSAGE(requests <= plain::kPlacementsPerTurn + 5u, say.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(10, (int)seen.size(), say.c_str());
  // The person reads the model's words, if it has any, and then the device's line that says why it stopped.
  std::vector<std::string> read;
  for (size_t i = sentBefore; i < c.b->sent.size(); ++i) read.push_back(c.b->sent[i].text);
  TEST_ASSERT_EQUAL_MESSAGE(words ? 2 : 1, (int)read.size(), say.c_str());
  TEST_ASSERT_EQUAL(words != nullptr, c.out.delivered);
  if (words) TEST_ASSERT_EQUAL_STRING(words, read.front().c_str());
  TEST_ASSERT_EQUAL_STRING(plain::limitStopLine(plain::guardTripWords(plain::GuardTrip::Loop)).c_str(), read.back().c_str());
}
inline void test_fix650_111_a_turn_that_views_to_its_limit_ends_in_words() {
  viewsWithoutEnd(sp::say("Ten photos: a harbour, a boat and eight dogs."), "Ten photos: a harbour, a boat and eight dogs.");
}
// ... also when the model has no words then: the device says so itself.
inline void test_fix650_111_and_with_a_silent_model_the_device_has_words() { viewsWithoutEnd(sp::say(""), nullptr); }

inline void run9() {
  RUN_TEST(test_fix650_111_a_view_takes_the_place_of_the_oldest_earlier_photo);
  RUN_TEST(test_fix650_111_a_second_view_takes_the_same_place);
  RUN_TEST(test_fix650_111_the_turns_own_photos_never_give_a_place);
  RUN_TEST(test_fix650_111_a_view_that_cannot_show_leaves_the_photos);
  RUN_TEST(test_fix650_111_a_turn_that_views_to_its_limit_ends_in_words);
  RUN_TEST(test_fix650_111_and_with_a_silent_model_the_device_has_words);
}

}  // namespace photo_budget_tests
