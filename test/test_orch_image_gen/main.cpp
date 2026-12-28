#include <unity.h>

#include <ArduinoJson.h>

#include <string>

#include "nimbus/orch/image_gen.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

// ---- size normalization -----------------------------------------------------
static void test_size_default_and_passthrough() {
  // Blank/unknown collapse to the universally valid square, never a 400.
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("gpt-image-1", "").c_str());
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("gpt-image-1", "999x1").c_str());
  // gpt-image-1 landscape/portrait/auto pass through.
  TEST_ASSERT_EQUAL_STRING("1536x1024", normalizeImageSize("gpt-image-1", "1536x1024").c_str());
  TEST_ASSERT_EQUAL_STRING("1024x1536", normalizeImageSize("gpt-image-1", "1024x1536").c_str());
  TEST_ASSERT_EQUAL_STRING("auto", normalizeImageSize("gpt-image-1", "auto").c_str());
}

static void test_size_model_families_differ() {
  // 512x512 is valid for dall-e-2 but not gpt-image-1/dall-e-3.
  TEST_ASSERT_EQUAL_STRING("512x512", normalizeImageSize("dall-e-2", "512x512").c_str());
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("gpt-image-1", "512x512").c_str());
  // 1792x1024 is dall-e-3-only; gpt-image-1 and dall-e-2 collapse it.
  TEST_ASSERT_EQUAL_STRING("1792x1024", normalizeImageSize("dall-e-3", "1792x1024").c_str());
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("gpt-image-1", "1792x1024").c_str());
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("dall-e-2", "1792x1024").c_str());
  // 1536x1024 is gpt-image-1-only; dall-e-3 collapses it.
  TEST_ASSERT_EQUAL_STRING("1024x1024", normalizeImageSize("dall-e-3", "1536x1024").c_str());
}

// ---- request body -----------------------------------------------------------
static void test_body_defaults_to_gpt_image_1() {
  std::string b = imageGenRequestBody("a red cube", "", "");
  // gpt-image-1 returns base64 NATIVELY, so response_format must NOT be sent (the
  // current API rejects it with 400 "Unknown parameter: 'response_format'").
  TEST_ASSERT_EQUAL(std::string::npos, b.find("response_format"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"model\":\"gpt-image-1\""));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"size\":\"1024x1024\""));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"n\":1"));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"prompt\":\"a red cube\""));
  // Default quality tier: low (fast/small/cheap for a device streaming to SD).
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"quality\":\"low\""));
  // An explicit quality overrides the default.
  std::string h = imageGenRequestBody("x", "", "", "high");
  TEST_ASSERT_NOT_EQUAL(std::string::npos, h.find("\"quality\":\"high\""));
}

// A prompt is model-authored text: a raw control byte (an ESC from a pasted terminal log)
// would make the whole body invalid JSON and fail the tool with a 400.
static void test_body_has_no_raw_control_byte() {
  const std::string prompt = std::string("cube \x1B[31m red\x01") + '\x1F';
  const std::string b = imageGenRequestBody(prompt, "", "");
  for (char c : b) TEST_ASSERT_TRUE_MESSAGE((unsigned char)c >= 0x20, b.c_str());
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\\u001b[31m"));
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, b));
  TEST_ASSERT_EQUAL_STRING(prompt.c_str(), d["prompt"].as<const char*>());
}

static void test_body_escapes_prompt_and_dalle_no_quality() {
  // A prompt with a quote/backslash must be valid JSON (ArduinoJson escapes it).
  std::string b = imageGenRequestBody("say \"hi\"\\n", "dall-e-2", "512x512");
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\\\"hi\\\""));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"model\":\"dall-e-2\""));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, b.find("\"size\":\"512x512\""));
  // quality is a gpt-image-1-only field; dall-e-* must not carry it.
  TEST_ASSERT_EQUAL(std::string::npos, b.find("quality"));
}

// ---- a picture over the ability table (lane E2-ABL1) --------------------------------------------------------------
// The answers have the shape of OpenAI's Images API reference (developers.openai.com), with made-up bytes.
static AbilityRoute pictureRoute(Who who) {
  AbilityView v;
  v.keyed = v.open = whoBit(who);
  if (who == Who::Cumulo)
    parseRouterAbilities(R"({"v":1,"abilities":[{"id":"image","open":true,"via":[{"upstream":"openai",
      "path":"/v1/images/generations","model":"gpt-image-2.6-flare","quality":"low","micro_usd":24720}]}]})", v.router);
  return abilityRoute(Ability::ImageMake, v);
}

static void test_the_picture_request_is_one_small_jpeg_of_the_routes_model() {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, imageRequestBody(pictureRoute(Who::OpenAI), "a red \"cube\"\x1B", "", "")));
  TEST_ASSERT_EQUAL_STRING("gpt-image-2.5-flare", d["model"] | "");
  TEST_ASSERT_EQUAL_STRING("a red \"cube\"\x1B", d["prompt"] | "");
  TEST_ASSERT_EQUAL(1, d["n"] | 0);
  TEST_ASSERT_EQUAL_STRING("1024x1024", d["size"] | "");
  TEST_ASSERT_EQUAL_STRING("medium", d["quality"] | "");
  TEST_ASSERT_EQUAL_STRING("jpeg", d["output_format"] | "");
  TEST_ASSERT_EQUAL(85, d["output_compression"] | 0);
  TEST_ASSERT_EQUAL_MESSAGE(7, (int)d.as<ArduinoJson::JsonObject>().size(), "no response_format: the service refuses it");
  TEST_ASSERT_FALSE(deserializeJson(d, imageRequestBody(pictureRoute(Who::Cumulo), "x", "1536x1024", "")));
  TEST_ASSERT_EQUAL_STRING("low", d["quality"] | "");   // the quality Cumulo has a price for
  TEST_ASSERT_EQUAL_STRING("1536x1024", d["size"] | "");
  TEST_ASSERT_FALSE(deserializeJson(d, imageRequestBody(pictureRoute(Who::OpenAI), "x", "", "high")));
  TEST_ASSERT_EQUAL_STRING("high", d["quality"] | "");
  TEST_ASSERT_FALSE(deserializeJson(d, imageRequestBody(pictureRoute(Who::OpenAI), "x", "", "best")));
  TEST_ASSERT_EQUAL_STRING("medium", d["quality"] | "");   // a word the service would refuse
}

// Lane E2-SAY1: any size is asked for as the nearest one the models make: by its shape or its word.
static void test_a_size_goes_to_the_nearest_one_that_exists() {
  struct Row { const char* asked; const char* made; };
  const Row kRows[] = {{"", "1024x1024"}, {"auto", "auto"}, {"1024x1024", "1024x1024"}, {"1536x1024", "1536x1024"},
                       {"1024x1536", "1024x1536"}, {"512x512", "1024x1024"}, {"2048x2048", "1024x1024"}, {"1920x1080", "1536x1024"},
                       {"1080x1920", "1024x1536"}, {"1792x1024", "1536x1024"}, {"16:9", "1536x1024"}, {"9:16", "1024x1536"},
                       {"3:2", "1536x1024"}, {"4:3", "1536x1024"}, {"6:5", "1024x1024"}, {"1:1", "1024x1024"},
                       {"1920 x 1080", "1536x1024"}, {"1920\xC3\x97" "1080", "1536x1024"}, {"landscape", "1536x1024"},
                       {"Wide", "1536x1024"}, {"portrait", "1024x1536"}, {"tall", "1024x1536"}, {"square", "1024x1024"},
                       {"large", "1024x1024"}, {"small", "1024x1024"},
                       {"video", "1024x1024"}, {"Tall", "1024x1536"}, {"1080p 9:16", "1024x1536"}, {"4K 16:9", "1536x1024"},
                       {"1024x1536, quality: high", "1024x1536"}, {"4K: 16:9", "1536x1024"}, {"size: 9:16", "1024x1536"},
                       {"1024: portrait", "1024x1536"},
                       {"16 : 9", "1536x1024"}, {"size: 1024x1536", "1024x1536"}, {"99999999999x1", "1536x1024"}, {"1024", "1024x1024"}, {"0x0", "1024x1024"}};
  for (const Row& r : kRows) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.made, imageSizeFor(r.asked), r.asked);
    ArduinoJson::JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, imageRequestBody(pictureRoute(Who::OpenAI), "x", r.asked, "")));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.made, d["size"] | "", "the request and the result name one size");
  }
}

static void test_the_assistants_model_counts_only_with_an_own_key_and_never_an_ended_one() {
  const AbilityRoute own = pictureRoute(Who::OpenAI), via = pictureRoute(Who::Cumulo);
  TEST_ASSERT_EQUAL_STRING("gpt-image-2.6-sunburst", imageRouteFor(own, "gpt-image-2.6-sunburst").model.c_str());
  TEST_ASSERT_EQUAL_STRING("gpt-image-2.6-flare", imageRouteFor(via, "gpt-image-2.6-sunburst").model.c_str());
  for (const char* ended : {"", "gpt-image-1", "gpt-image-1-mini", "dall-e-2", "dall-e-3"})
    TEST_ASSERT_EQUAL_STRING_MESSAGE("gpt-image-2.5-flare", imageRouteFor(own, ended).model.c_str(), ended);
}

static void test_the_answer_gives_the_picture_and_its_usage() {
  const std::string usage = R"({"input_tokens":14,"output_tokens":440,"total_tokens":454})";
  const std::string want("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10);
  for (const char* b64 : {"\"b64_json\":\"/9j/4AAQSkZJRg==\"", "\"b64_json\" : \"\\/9j\\/4AAQSkZJRg==\""}) {
    const ImageAnswer a = parseImageAnswer(std::string("{\"created\":1,\"data\":[{") + b64 + "}],\"usage\":" + usage + "}");
    TEST_ASSERT_TRUE_MESSAGE(a.ok(), b64);
    TEST_ASSERT_EQUAL(want.size(), a.bytes.size());
    TEST_ASSERT_EQUAL_MEMORY(want.data(), a.bytes.data(), want.size());
    TEST_ASSERT_EQUAL_STRING(usage.c_str(), a.usageJson.c_str());
    TEST_ASSERT_EQUAL_STRING("", a.errorCode.c_str());
  }
  // The usage before the picture, or none at all: the picture is the same.
  TEST_ASSERT_EQUAL_STRING(usage.c_str(),
                           parseImageAnswer("{\"usage\":" + usage + ",\"data\":[{\"b64_json\":\"/9j/\"}]}").usageJson.c_str());
  TEST_ASSERT_EQUAL_STRING("", parseImageAnswer(R"({"data":[{"b64_json":"/9j/"}]})").usageJson.c_str());
  // As OpenAI answers (seen on 28 Dec 2026): a field many times the picture's size stands before the usage. Where the
  // reading stopped inside it the picture is whole all the same, and nothing is known of its usage.
  const std::string real = "{\"data\":[{\"b64_json\":\"/9j/4AAQSkZJRg==\",\"encrypted_edit_state\":\"" + std::string(100000, 'A') +
                           "\",\"generation_id\":\"g\"}],\"quality\":\"medium\",\"usage\":" + usage + "}";
  TEST_ASSERT_EQUAL_STRING(usage.c_str(), parseImageAnswer(real).usageJson.c_str());
  const ImageAnswer cut = parseImageAnswer(real.substr(0, 5000));
  TEST_ASSERT_TRUE(cut.ok() && cut.bytes == want && cut.usageJson.empty());
}

static void test_no_picture_says_why() {
  const struct { const char* body; const char* code; } rows[] = {
      {R"({"error":{"message":"The model does not exist","type":"invalid_request_error","code":"model_not_found"}})", "model_not_found"},
      {R"({"error":{"message":"m","type":"image_generation_user_error","code":null}})", "image_generation_user_error"},
      {R"({"error":"router_refused","reason":"model_not_priced","retryable":false})", "model_not_priced"},
      {R"({"data":[{"url":"https://img.example/a.png"}]})", ""},
      {R"({"data":[{"b64_json":"/9j/4AAQSkZ)", ""},   // cut: half a picture is none
      {R"({"data":[{"b64_json":null}]})", ""},
      {"", ""}};
  for (const auto& r : rows) {
    const ImageAnswer a = parseImageAnswer(r.body);
    TEST_ASSERT_FALSE_MESSAGE(a.ok(), r.body);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.code, a.errorCode.c_str(), r.body);
  }
}

static void test_a_picture_without_a_usage_counts_what_its_quality_costs() {
  TEST_ASSERT_EQUAL(13200, (int)routedImageMicro("gpt-image-2.5-flare", "medium"));
  TEST_ASSERT_EQUAL(13200, (int)routedImageMicro("openai/gpt-image-2.5-sunburst", "low"));
  TEST_ASSERT_EQUAL(24720, (int)routedImageMicro("openai/gpt-image-2.6-flare", "low"));
  TEST_ASSERT_EQUAL(43500, (int)routedImageMicro("gpt-image-2.6-flare", "medium"));
  for (const char* m : {"gpt-image-2.5-flare", "gpt-image-2.6-flare"})
    TEST_ASSERT_EQUAL_MESSAGE(52680, (int)routedImageMicro(m, "high"), m);
  for (const char* m : {"gpt-image-2", "gpt-image-9", "gpt-image-1", ""})   // no figure: above gpt-image-2 at high, 210,720
    for (const char* q : {"low", "high"}) TEST_ASSERT_EQUAL_MESSAGE(250000, (int)routedImageMicro(m, q), m);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_picture_request_is_one_small_jpeg_of_the_routes_model);
  RUN_TEST(test_the_assistants_model_counts_only_with_an_own_key_and_never_an_ended_one);
  RUN_TEST(test_the_answer_gives_the_picture_and_its_usage);
  RUN_TEST(test_no_picture_says_why);
  RUN_TEST(test_a_picture_without_a_usage_counts_what_its_quality_costs);
  RUN_TEST(test_size_default_and_passthrough);
  RUN_TEST(test_size_model_families_differ);
  RUN_TEST(test_body_defaults_to_gpt_image_1);
  RUN_TEST(test_body_escapes_prompt_and_dalle_no_quality);
  RUN_TEST(test_body_has_no_raw_control_byte);
  RUN_TEST(test_a_size_goes_to_the_nearest_one_that_exists);
  return UNITY_END();
}
