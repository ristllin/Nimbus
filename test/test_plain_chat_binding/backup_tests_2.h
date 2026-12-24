// Lane E2-FBK1: what the readers of 24 Dec 2026 found (photos, then the message of a turn nobody answered). Included by
// main.cpp after backup_tests.h, whose helpers it uses.
#pragma once

namespace fbk1 {
const char kNo400[] = R"({"type":"error","error":{"type":"invalid_request_error","message":"no"}})";
bool hasPhoto(const sp::Recorded& r) { return has(r.body, "\"image_url\"") || has(r.body, "\"type\":\"image\""); }
size_t claudeImages(const Device& dev) { return count(dev.model.last().body, "\"type\":\"image\""); }

// photos-P1: Claude is held and the backup refuses the one new photo. "Ask again when the main AI service is back": then
// Claude gets it, from the conversation and when it is sent once more. What Claude itself refuses stays out, as before.
static void test_fbk1_a_photo_the_backup_refused_reaches_the_main_head_later() {
  for (const bool mainRefuses : {false, true}) {
    const char* what = mainRefuses ? "refused by the main head" : "refused by the backup";
    Device dev;
    dev.parkHead = true;
    dev.fallbacks = {{"mistral", "mistral-large-latest"}};
    TEST_ASSERT_TRUE(dev.boot().ok());
    if (!mainRefuses) orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
    dev.model.respondWith([](const sp::Recorded& r, size_t) { return hasPhoto(r) ? sp::httpError(400, kNo400) : sp::say("No picture here."); });
    Shots set({"00000000000000a5"});
    sendPhotos(dev, set);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("No picture here.", dev.out.text.c_str(), what);
    orch::providerPark().clear();
    dev.stored = &set;   // the card's copy
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("A bicycle."); });
    dev.ms += 60000;
    (void)message(dev, "and now?");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("api.anthropic.com", dev.model.last().req.host.c_str(), what);
    TEST_ASSERT_EQUAL_MESSAGE(mainRefuses ? 0 : 1, (int)claudeImages(dev), what);
    TEST_ASSERT_EQUAL_MESSAGE(mainRefuses, has(dev.model.last().body, "refused this photo"), what);
    dev.ms += 60000;
    sendPhotos(dev, set, "the same one");
    TEST_ASSERT_EQUAL_MESSAGE(mainRefuses, !claudeImages(dev), what);
  }
}

// photos-P2: Z.ai's GLM 5.3 flash takes four photos a request, JPEG and PNG. What it will not take comes with its
// description, and the message does not say that such a photo is in it.
static void test_fbk1_a_photo_past_the_heads_row_comes_with_its_description() {
  const auto shot = [](orch::TurnImages& set, int i, const char* mime) {
    char ref[17];
    std::snprintf(ref, sizeof ref, "%016x", 0xa0 + i);
    onePhoto(set);
    orch::TurnImage& img = set.items.back();
    img.ref = ref;
    img.mime = mime;
    img.tag = std::string("[image ref=") + ref + "]";
    img.segment = img.tag + orch::kAttachedSuffix;
  };
  struct Case {
    int photos;
    const char* mime;
    int images;
  };
  for (const Case& k : {Case{6, "image/jpeg", 4}, Case{1, "image/webp", 0}, Case{2, "image/gif", 0}, Case{4, "image/png", 4}}) {
    char what[48];
    std::snprintf(what, sizeof what, "%d of %s", k.photos, k.mime);
    Device dev;
    dev.provider = dev.headHost = "zai";
    dev.headModel = "glm-5.3-flash";
    TEST_ASSERT_TRUE(dev.boot("glm-5.3-flash").ok());
    orch::TurnImages set;
    std::string text = "what are these?";
    for (int i = 0; i < k.photos; ++i) shot(set, i, k.mime), text += " " + set.items.back().segment;
    int asked = 0;
    set.transcribe = [&asked](orch::TurnImage& it) { return ++asked, it.tag + " (transcribed by mistral) A red bicycle."; };
    answerByHost(dev, {{"api.z.ai", sp::say("Bicycles.")}});
    dev.photos = &set;
    TEST_ASSERT_TRUE_MESSAGE(dev.say(text).ok(), what);
    dev.photos = nullptr;
    const std::string body = dev.model.last().body;
    const int lines = k.photos - k.images;
    TEST_ASSERT_EQUAL_MESSAGE(k.images, (int)(count(body, "\"image_url\"") - count(body, "\"image_url\":{")), what);
    TEST_ASSERT_EQUAL_MESSAGE(lines, (int)count(body, "(transcribed by mistral) A red bicycle.; over the model limit]"), what);
    TEST_ASSERT_EQUAL_MESSAGE(lines, asked, what);   // a photo that goes as an image costs no description
    TEST_ASSERT_FALSE_MESSAGE(has(body, "the photo itself is in this message"), what);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("1001|Bicycles.", lastLine(dev).c_str(), what);
  }
}

// photos-P3: a request too large for the main head sheds the photo for that head. The backup gets it again.
static void test_fbk1_a_size_refusal_is_not_the_next_heads() {
  Device dev;
  dev.fallbacks = {{"mistral", "mistral-large-latest"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  dev.model.respondWith([](const sp::Recorded& r, size_t) {
    if (r.req.host == "api.mistral.ai") return sp::say("A bicycle.");
    return sp::httpError(hasPhoto(r) ? 413 : 503);
  });
  Shots set({"00000000000000a7"});
  sendPhotos(dev, set);
  TEST_ASSERT_EQUAL_STRING("A bicycle.", dev.out.text.c_str());
  TEST_ASSERT_EQUAL(1, (int)seenByMistral(dev).pixels);
  TEST_ASSERT_EQUAL_STRING("1001|A bicycle.", lastLine(dev).c_str());
}

// photos-P4: the backup saw the photo, called a tool, and had to be asked again without it: it did see it.
static void test_fbk1_a_photo_seen_in_an_earlier_round_was_seen() {
  for (const int status : {413, 400}) {
    char what[16];
    std::snprintf(what, sizeof what, "%d", status);
    Device dev;
    dev.parkHead = true;
    dev.fallbacks = {{"mistral", "mistral-large-latest"}};
    addReadFile(dev.reg);
    TEST_ASSERT_TRUE(dev.boot().ok());
    orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
    size_t asked = 0;
    dev.model.respondWith([&asked, status](const sp::Recorded& r, size_t) {
      if (!asked++) return sp::call("read_file", R"({"path":"notes/a.md"})");
      return hasPhoto(r) ? sp::httpError(status, kNo400) : sp::say("A red bicycle.");
    });
    Shots set({"00000000000000a8"});
    sendPhotos(dev, set);
    TEST_ASSERT_EQUAL_MESSAGE(3, (int)asked, what);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)seenByMistral(dev).pixels, what);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("1001|A red bicycle.", lastLine(dev).c_str(), what);
    orch::providerPark().clear();
  }
}

static void runMore() {
  RUN_TEST(test_fbk1_a_photo_the_backup_refused_reaches_the_main_head_later);
  RUN_TEST(test_fbk1_a_photo_past_the_heads_row_comes_with_its_description);
  RUN_TEST(test_fbk1_a_size_refusal_is_not_the_next_heads);
  RUN_TEST(test_fbk1_a_photo_seen_in_an_earlier_round_was_seen);
}
}  // namespace fbk1
