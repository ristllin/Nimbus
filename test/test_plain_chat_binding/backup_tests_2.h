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

// failures-NA-2: the row was appended, then the device restarted, and no service answers the turn that is taken up again.
// He reads what was done, and no line that says to send it again.
static void test_fbk1_a_resumed_turn_names_what_its_cut_run_had_done() {
  for (const bool backup : {true, false}) {
    Device dev;
    if (backup) dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
    cutAfterTheAppend(dev);
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
    TEST_ASSERT_TRUE(dev.boot().ok());
    TEST_ASSERT_EQUAL_INT((int)nimbus::orch::intents::BootAction::Resume, (int)dev.binding->lastResume().action);
    TEST_ASSERT_EQUAL(1, appendRuns);
    const std::string line = lastLine(dev);
    TEST_ASSERT_TRUE_MESSAGE(has(line, "\nAlready done: budget/week47.csv changed."), line.c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(line, "Some of it was done before it stopped"), line.c_str());
    TEST_ASSERT_FALSE_MESSAGE(has(line, "Try again in a minute"), line.c_str());
    orch::providerPark().clear();
  }
}

// The same for a tool that is called through `more`: it is named as the tool that ran.
static void test_fbk1_a_resumed_turn_names_what_ran_through_more() {
  Device dev;
  orch::registerMore(dev.reg);
  int runs = 0;
  dev.reg.add("delete_file", "Delete a file.", [&runs](ArduinoJson::JsonObjectConst, const orch::Principal&) {
    ++runs;
    return orch::ToolResult::ok("deleted Reports/Week 47.md");
  }, R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})");
  TEST_ASSERT_TRUE(dev.boot().ok());
  dev.model.push(sp::call("more", R"({"name":"delete_file","args":{"path":"Reports/Week 47.md"}})"));
  dev.model.cutAt = 1;
  bool cut = false;
  try {
    (void)dev.say("delete the report of week 47");
  } catch (const Cut&) {
    cut = true;
  }
  TEST_ASSERT_TRUE(cut);
  dev.binding.release();   // the restart
  dev.ms += 30000;
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
  TEST_ASSERT_TRUE(dev.boot().ok());
  TEST_ASSERT_EQUAL_INT((int)nimbus::orch::intents::BootAction::Resume, (int)dev.binding->lastResume().action);
  TEST_ASSERT_EQUAL(1, runs);
  const std::string line = lastLine(dev);
  TEST_ASSERT_TRUE_MESSAGE(has(line, "\nAlready done: Reports/Week 47.md deleted."), line.c_str());
  orch::providerPark().clear();
}

// failures-NA-6: the daily cap is not "the monthly limit".
static void test_fbk1_a_daily_cap_is_named_as_one() {
  const auto words = [](uint8_t paused) {
    orch::providerPark().clear();
    orch::providerPark().pause("openai", paused);
    return plain::noOtherAnswered({plain::serviceStateOf("openai", std::string(), false, 0), {}}, "");
  };
  const std::string day = "\nNo service answered. OpenAI is paused by today's spending cap.";
  const std::string month = "\nNo service answered. OpenAI is at the monthly limit you set.";
  orch::noteSpendStop(orch::SpendStop::Day);
  TEST_ASSERT_EQUAL_STRING(day.c_str(), words(orch::kPauseSpendCeiling).substr(0, day.size()).c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE(
      month.c_str(), words(orch::kPauseSpendCeiling | orch::kPauseProviderLimit).substr(0, month.size()).c_str(), "its own limit too");
  orch::noteSpendStop(orch::SpendStop::None);
  TEST_ASSERT_EQUAL_STRING(month.c_str(), words(orch::kPauseSpendCeiling).substr(0, month.size()).c_str());
  orch::providerPark().clear();
}

// A sentence starts with the name he knows a service by, as the status card has it, never with its slug.
static void test_fbk1_a_custom_endpoint_is_named_as_on_the_card() {
  TEST_ASSERT_EQUAL_STRING(
      "\nNo other service answered. Custom endpoint is at the monthly limit you set. Cumulo Nimbus is busy right now.",
      plain::noOtherAnswered({{"custom", plain::NoAnswer::Limit}, {"openai"}, {"cumulo", plain::NoAnswer::Busy}}, "openai").c_str());
  TEST_ASSERT_EQUAL_STRING("the AI service (Custom endpoint)", plain::servicePhrase("custom").c_str());   // the line before it
}

// failures-NA-7: a deleted file is said as deleted, a file is named as he knows it, and files with no name are counted.
static void test_fbk1_the_done_line_says_deleted_and_the_name_as_written() {
  std::vector<tx::Item> w;
  const auto add = [&w](const char* tool, const char* args) {
    tx::Item c, r;
    c.kind = tx::ItemKind::Call;
    r.kind = tx::ItemKind::Result;
    c.eff = r.ok = true;
    c.turn = r.turn = 7;
    c.n = r.n = tool;
    c.args = args;
    c.id = r.id = "c" + std::to_string(w.size());
    w.push_back(c), w.push_back(r);
  };
  const auto line = [&w](const char* want) {
    TEST_ASSERT_EQUAL_STRING((std::string("\nAlready done: ") + want).c_str(), plain::doneLine(w).c_str());
    w.clear();
  };
  add("append_file", R"({"path":"notes/old.md","text":"x"})");
  add("delete_file", R"({"path":"/Notes/old.md"})");
  line("/Notes/old.md deleted.");
  add("write_file", R"({"path":"Reports/Quarterly Summary.md","text":"x"})");
  add("append_file", R"({"path":"reports/quarterly-summary.md","text":"y"})");
  line("reports/quarterly-summary.md changed.");
  add("image_generate", R"({"prompt":"a cat"})");
  line("a file changed.");
  add("image_generate", R"({"prompt":"a cat"})");
  add("image_generate", R"({"prompt":"a dog"})");
  line("2 files changed.");
  add("image_generate", R"({"prompt":"a cat"})");
  add("write_file", R"({"path":"a.txt","text":"x"})");
  add("send", R"({"kind":"text","chat":"2002","text":"x"})");
  line("a.txt changed, 1 more file changed, a message sent.");
  for (const char* p : {"a.txt", "b.txt", "c.txt", "d.txt"}) add("delete_file", (std::string(R"({"path":")") + p + "\"}").c_str());
  line("a.txt deleted, b.txt deleted, c.txt deleted, 1 more file deleted.");
}

static void runMore() {
  RUN_TEST(test_fbk1_a_photo_the_backup_refused_reaches_the_main_head_later);
  RUN_TEST(test_fbk1_a_photo_past_the_heads_row_comes_with_its_description);
  RUN_TEST(test_fbk1_a_size_refusal_is_not_the_next_heads);
  RUN_TEST(test_fbk1_a_photo_seen_in_an_earlier_round_was_seen);
  RUN_TEST(test_fbk1_a_resumed_turn_names_what_its_cut_run_had_done);
  RUN_TEST(test_fbk1_a_resumed_turn_names_what_ran_through_more);
  RUN_TEST(test_fbk1_a_daily_cap_is_named_as_one);
  RUN_TEST(test_fbk1_a_custom_endpoint_is_named_as_on_the_card);
  RUN_TEST(test_fbk1_the_done_line_says_deleted_and_the_name_as_written);
}
}  // namespace fbk1
