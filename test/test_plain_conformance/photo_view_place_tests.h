#pragma once
// Lane E2-FIX650, item 111: at a model that takes four photos a request, four earlier photos in view left no place for an older one
// the assistant wants to look at again. The oldest of an earlier message gives its place up; a photo of the turn's own never does.
namespace photo_budget_tests {

inline sp::Step viewOf(int i) { return sp::call("view", "{\"id\":\"" + refOf(i) + "\"}"); }
// `view` answers with the photo the call names (bindView always with photo 2), and with its `reading`, as HistoryTools does.
inline void bindNamedView(Chat& c, const std::string& reading = std::string()) {
  c.b->registryDispatch = true;
  c.b->reg.add("view", "", [reading](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal&) {
    const std::string more = reading.empty() ? reading : " Tue 17 Nov 2026 12:02\n" + reading;
    return nimbus::orch::ToolResult::ok(std::string("photo ") + (a["id"] | "") + more + ": shown here");
  });
}
// A chat on glm-5.3-flash (images_max 4) with `n` photos, each in a message of its own.
struct FourPlaces : Chat {
  static Opts opts() {
    Opts o{Wire::Zai};
    o.model = "glm-5.3-flash";
    return o;
  }
  plain::TurnOutcome out;
  explicit FourPlaces(int n, bool hosted = false, const std::string& reading = std::string(), bool outside = false) : Chat(opts()) {
    if (hosted) {   // a Virtual Nimbus keeps ten photos in view (nimbusd's engine2_host.h)
      b->viewCap = plain::ViewCapacity{10, 2500000u, 10, 2500000u};
      TXB_OK(b->powerCycle());
    }
    bindNamedView(*this, reading);
    if (outside) b->outsideTools.insert("view");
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
inline sp::Call viewCall(int i) { return sp::Call{"view", "{\"id\":\"" + refOf(i) + "\"}", "v" + std::to_string(i)}; }
// What the last request's text says of photo `i`, each line of it.
inline std::string saidOf(const Chat& c, int i) {
  const std::string body = c.last(), name = "photo " + refOf(i);
  std::string out;
  for (size_t at = body.find(name); at != std::string::npos; at = body.find(name, at + 1))
    out += body.substr(at + name.size(), std::min(body.find('"', at), body.find(']', at)) - at - name.size()) + "\n";
  return out;
}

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

// The review of the item (27 Dec 2026). A view that shows a photo the request before did not carry is progress, also for a photo in view
// past the model's four: the turn is not stopped as if it repeated itself.
inline void test_fix650_111_a_view_that_shows_another_photo_is_progress() {
  const struct { int photos; bool hosted, fresh; std::vector<int> views; } k[] = {
      {7, true, false, {0, 1, 2}},      // ten in view: three of them past the model's four
      {8, false, true, {4, 3, 2}},      // the device's six in view, a new photo arrives
      {7, false, false, {1, 2, 1}},     // two compared
      {12, true, false, {7, 6, 5, 4}},
  };
  for (const auto& t : k) {
    FourPlaces c(t.photos, t.hosted);
    std::vector<sp::Step> steps;
    for (const int v : t.views) steps.push_back(viewOf(v));
    steps.push_back(sp::say("All compared."));
    const std::string what = std::to_string(t.photos) + (t.hosted ? " hosted" : " device");
    const size_t before = c.b->sent.size();
    c.say(steps, t.fresh ? c.album(1) : std::vector<tx::Part>());
    for (size_t i = 0; i < t.views.size(); ++i)
      TEST_ASSERT_TRUE_MESSAGE(has(" " + c.images((int)(t.views.size() - 1 - i)), " " + std::to_string(t.views[i]) + " "), what.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(before + 1, c.b->sent.size(), what.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("All compared.", c.b->sent.back().text.c_str(), what.c_str());
  }
}
// The same photo again and again shows nothing new: that turn is stopped as ever.
inline void test_fix650_111_the_same_view_again_is_no_progress() {
  FourPlaces c(7);
  c.b->model.respondWith([](const sp::Recorded& r, size_t) { return has(r.body, "[device] limit reached") ? sp::say("words") : viewOf(1); });
  c.b->advance(60);
  TXB_OK(c.turnWith("look", c.out, {}, {}));
  TEST_ASSERT_EQUAL_STRING(plain::limitStopLine(plain::guardTripWords(plain::GuardTrip::Loop)).c_str(), c.b->sent.back().text.c_str());
}
// Two views in one answer, one place: the one that waits says so, and one that gave way to a newer view says that. Neither says that the
// stored photo cannot be read.
inline void test_fix650_111_a_view_that_waits_or_gave_way_says_so() {
  FourPlaces c(7);
  c.say({sp::calls({viewCall(1), viewCall(2)}), sp::say("seen")});
  TEST_ASSERT_EQUAL_STRING("2 4 5 6 ", c.images().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(saidOf(c, 1), ": not attached; this request has room for 1 viewed photos and holds " + refOf(2)), saidOf(c, 1).c_str());
  FourPlaces d(7);
  d.say({viewOf(1), viewOf(2), sp::say("seen")});
  TEST_ASSERT_EQUAL_STRING("2 4 5 6 ", d.images().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(saidOf(d, 1), "attached at an earlier step of this turn"), saidOf(d, 1).c_str());
  FourPlaces h(8, true);
  h.say({sp::calls({viewCall(0), viewCall(1), viewCall(2), viewCall(3)}), sp::say("seen")});
  for (const FourPlaces* x : {&c, &d, &h}) TEST_ASSERT_FALSE(has(x->last(), "stored copy unreadable"));
}
// A photo the person sends again with this message is this message's own, though an earlier one held it first.
inline void test_fix650_111_a_photo_sent_again_is_the_turns_own() {
  FourPlaces c(8);
  std::vector<tx::Part> parts = c.album(3);   // 8 9 10
  parts.push_back(photo_tests::photoPart(refOf(6), 60000));
  c.say({viewOf(0), sp::say("seen")}, parts);
  TEST_ASSERT_EQUAL_STRING("6 8 9 10 ", c.images(1).c_str());
  TEST_ASSERT_EQUAL_STRING("6 8 9 10 ", c.images().c_str());
  TEST_ASSERT_TRUE(has(saidOf(c, 0), "the model takes 4 photos a request and the photos in view fill them"));
}
// A photo a view can show names its view id before the first view, whether it is out of view or in view past the model's four.
inline void test_fix650_111_the_line_of_a_photo_past_the_four_names_its_view() {
  FourPlaces c(8);
  c.say({sp::say("ok")});
  TEST_ASSERT_EQUAL_STRING("4 5 6 7 ", c.images().c_str());
  for (int i = 0; i < 4; ++i)
    TEST_ASSERT_TRUE_MESSAGE(has(saidOf(c, i), "view id=" + refOf(i) + " shows it again"), (std::to_string(i) + saidOf(c, i)).c_str());
  FourPlaces own(0);   // the turn's own past the four: no view shows it in this turn
  own.say({sp::say("ok")}, own.album(5));
  TEST_ASSERT_EQUAL_STRING("0 1 2 3 ", own.images().c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(saidOf(own, 4), "over the model limit"), saidOf(own, 4).c_str());
}

// Lane E2-SAY1: a view's result that stands in the bulk file, since it is outside content (a forwarded photo's reading) or over
// 2 KB. It is a view as any other: the photo comes, a head that sees none gets the reading to its end, and the same view again
// is no progress.
struct Reading { size_t bytes; bool outside; };
constexpr Reading kReadings[] = {{0, false}, {1500, false}, {1500, true}, {3000, false}, {3000, true}};
inline std::string readingOf(const Reading& r) { return r.bytes ? "(transcribed by test) " + std::string(r.bytes, 'r') + " TOTAL 41.90" : std::string(); }
inline std::string said(const Reading& r) { return std::to_string(r.bytes) + (r.outside ? " B, outside" : " B, own"); }

inline void test_say1_a_view_in_the_bulk_file_shows_the_photo() {
  for (const Reading& r : kReadings) {
    FourPlaces c(7, false, readingOf(r), r.outside);
    c.say({viewOf(0), sp::call("nothing", "{}"), sp::say("seen")});
    size_t bulk = 0;
    for (const tx::Item& it : engine_tests::storedOf(*c.b)) bulk += it.kind == tx::ItemKind::Result && it.n == "view" && it.x.empty() && !it.handle.empty();
    TEST_ASSERT_EQUAL_MESSAGE(r.outside || r.bytes > 2048, bulk, said(r).c_str());
    for (int back : {1, 0}) TEST_ASSERT_EQUAL_STRING_MESSAGE("0 4 5 6 ", c.images(back).c_str(), said(r).c_str());
    TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "no place for a viewed photo"), said(r).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(r.bytes > 0, has(c.last(), "TOTAL 41.90: shown here"), said(r).c_str());
  }
}
inline void test_say1_a_head_without_sight_gets_the_reading_to_its_end() {
  for (const Reading& r : kReadings) {
    if (!r.bytes) continue;
    FourPlaces c(7, false, readingOf(r), r.outside);
    c.b->photosBlind = true;
    c.say({viewOf(0), sp::say("read")});
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", c.images().c_str(), said(r).c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(c.last(), readingOf(r)), (said(r) + saidOf(c, 0)).c_str());
    TEST_ASSERT_FALSE_MESSAGE(has(c.last(), "TOTAL 41.90: shown here"), said(r).c_str());
  }
}
inline void test_say1_the_same_view_from_the_bulk_file_is_no_progress() {
  size_t asked = 0;
  for (const Reading& r : kReadings) {
    FourPlaces c(7, false, readingOf(r), r.outside);
    const size_t before = c.b->model.requests().size();
    c.b->model.respondWith([](const sp::Recorded& q, size_t) { return has(q.body, "[device] limit reached") ? sp::say("words") : viewOf(1); });
    c.b->advance(60);
    TXB_OK(c.turnWith("look", c.out, {}, {}));
    const size_t requests = c.b->model.requests().size() - before;
    if (!r.bytes) asked = requests;   // the plain view's turn is the measure
    TEST_ASSERT_EQUAL_MESSAGE(asked, requests, said(r).c_str());
    TEST_ASSERT_EQUAL_STRING(plain::limitStopLine(plain::guardTripWords(plain::GuardTrip::Loop)).c_str(), c.b->sent.back().text.c_str());
  }
}

inline void run9() {
  RUN_TEST(test_say1_a_view_in_the_bulk_file_shows_the_photo);
  RUN_TEST(test_say1_a_head_without_sight_gets_the_reading_to_its_end);
  RUN_TEST(test_say1_the_same_view_from_the_bulk_file_is_no_progress);
  RUN_TEST(test_fix650_111_a_view_that_shows_another_photo_is_progress);
  RUN_TEST(test_fix650_111_the_same_view_again_is_no_progress);
  RUN_TEST(test_fix650_111_a_view_that_waits_or_gave_way_says_so);
  RUN_TEST(test_fix650_111_a_photo_sent_again_is_the_turns_own);
  RUN_TEST(test_fix650_111_the_line_of_a_photo_past_the_four_names_its_view);
  RUN_TEST(test_fix650_111_a_view_takes_the_place_of_the_oldest_earlier_photo);
  RUN_TEST(test_fix650_111_a_second_view_takes_the_same_place);
  RUN_TEST(test_fix650_111_the_turns_own_photos_never_give_a_place);
  RUN_TEST(test_fix650_111_a_view_that_cannot_show_leaves_the_photos);
  RUN_TEST(test_fix650_111_a_turn_that_views_to_its_limit_ends_in_words);
  RUN_TEST(test_fix650_111_and_with_a_silent_model_the_device_has_words);
}

}  // namespace photo_budget_tests
