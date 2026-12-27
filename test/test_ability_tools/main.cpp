// The tools over the ability table (lane E2-ABL1, design v6.5.0 B8, B11): when web_search and image_generate are there,
// what a call reads when they are not, and image_generate's words and rules, one copy for the device and a hosted Nimbus.
#include <unity.h>

#include <ArduinoJson.h>

#include <string>

#include "nimbus/harness/plain/ability_gate.h"
#include "nimbus/harness/plain/image_tool.h"
#include "nimbus/orch/turn_images.h"   // sniffImageMime

namespace orch = nimbus::orch;
namespace image = agent::plain::image_tool;
using orch::AbilityState;

void setUp() {}
void tearDown() { orch::setPlace(orch::Place::Device); }

namespace {

orch::Principal owner() { return orch::principalForRole("1001", orch::Role::Admin); }

struct Rig {
  orch::ToolRegistry reg;
  AbilityState state = AbilityState::Ok;
  image::Made made;
  image::Ask asked;
  int calls = 0;
  Rig() {
    made.ok = true;
    made.path = "images/a-cat.jpg";
    made.bytes = 1234;
    image::Deps d;
    d.state = [this] { return state; };
    d.make = [this](const image::Ask& a, const orch::Principal&) {
      asked = a;
      calls++;
      return made;
    };
    image::registerImageTool(reg, d);
  }
  orch::ToolResult call(const char* args) {
    ArduinoJson::JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, args));
    return reg.dispatch("image_generate", d.as<ArduinoJson::JsonObjectConst>(), owner());
  }
  bool listed() const {
    for (const auto& t : reg.manifest())
      if (t.name == "image_generate") return true;
    return false;
  }
};
void isText(const std::string& want, const std::string& got) { TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str()); }

}  // namespace

// ---- there, or not, and why -----------------------------------------------------------------------------------------

void test_the_tool_is_there_only_while_the_ability_can_be_used() {
  struct Case { AbilityState state; const char* line; };
  const Case cases[] = {
      {AbilityState::NoKey, "pictures can't be made here: no key that can"},
      {AbilityState::Off, "the owner turned this off"},
      {AbilityState::NotOffered, "Cumulo doesn't offer pictures for this key yet"},
      {AbilityState::NotTold, "not open yet: the owner is told its price first"},
      {AbilityState::Paused, "paused for now: the service behind it is at a limit or does not answer"},
  };
  Rig r;
  for (const Case& c : cases) {
    r.state = c.state;
    TEST_ASSERT_FALSE(r.listed());
    const orch::ToolResult got = r.call(R"({"prompt":"a cat"})");
    TEST_ASSERT_FALSE(got.success);
    isText(c.line, got.error);
    isText(orch::kToolCodeAccount, got.code);   // a guest reads only that it is not available
  }
  TEST_ASSERT_EQUAL_INT(0, r.calls);   // nothing was asked of anybody
  r.state = AbilityState::Ok;
  TEST_ASSERT_TRUE(r.listed());
}

void test_a_new_gate_drops_the_line_of_the_one_before() {
  Rig r;
  r.state = AbilityState::Off;
  r.reg.setGate("image_generate", [] { return false; }, "no");
  isText("no", r.call(R"({"prompt":"a cat"})").error);
  agent::plain::gateByAbility(r.reg, "image_generate", [&r] { return r.state; }, "no key");
  isText("the owner turned this off", r.call(R"({"prompt":"a cat"})").error);
}

// ---- the call --------------------------------------------------------------------------------------------------------

void test_a_call_reaches_the_maker_with_what_was_asked() {
  Rig r;
  const orch::ToolResult got = r.call(
      R"({"prompt":"a cat","path":"art/cat.png","size":"1024x1024","quality":"high","model":"m","describe":true})");
  TEST_ASSERT_TRUE(got.success);
  isText("a cat", r.asked.prompt);
  isText("art", r.asked.project);
  isText("cat.png", r.asked.name);
  isText("1024x1024", r.asked.size);
  isText("high", r.asked.quality);
  isText("m", r.asked.model);
  TEST_ASSERT_TRUE(r.asked.describe);
  r.call(R"({"prompt":"a cat"})");
  isText("", r.asked.project);
  isText("", r.asked.name);
}

void test_a_call_that_cannot_work_asks_nobody() {
  Rig r;
  isText("no picture made: prompt is empty", r.call("{}").error);
  isText("cat.png is not a path (project/name)", r.call(R"({"prompt":"a","path":"cat.png"})").error);
  isText("inbox/cat.png is read-only here", r.call(R"({"prompt":"a","path":"inbox/cat.png"})").error);
  TEST_ASSERT_EQUAL_INT(0, r.calls);
}

void test_the_result_says_where_the_picture_is() {
  Rig r;
  r.made.reach = image::Reach::Files;
  isText("saved images/a-cat.jpg (1234 bytes)\nIt is in the Files list on the device's web page.",
         r.call(R"({"prompt":"a cat"})").output);
  orch::setPlace(orch::Place::Instance);
  isText("saved images/a-cat.jpg (1234 bytes)\nIt is in the Files list on your Nimbus page.",
         r.call(R"({"prompt":"a cat"})").output);
  r.made.reach = image::Reach::Send;
  isText("saved images/a-cat.jpg (1234 bytes)\nNot sent yet: its path works with send, kind photo.",
         r.call(R"({"prompt":"a cat"})").output);
  r.made.reach = image::Reach::Here;
  r.made.shows = "A cat on a roof.";
  isText("saved images/a-cat.jpg (1234 bytes)\nA cat on a roof.\nIt shows in this chat with the answer.",
         r.call(R"({"prompt":"a cat"})").output);
}

void test_a_picture_that_was_not_made_says_why_and_the_account_stays_the_owners() {
  Rig r;
  r.made.ok = false;
  r.made.why = image::tool_results::kNoPicture;
  orch::ToolResult got = r.call(R"({"prompt":"a cat"})");
  isText("no picture made: the answer held no picture", got.error);
  isText("", got.code);
  r.made.why = "Cumulo refused it and charged nothing (funding_cap_reached)";
  r.made.account = true;
  got = r.call(R"({"prompt":"a cat"})");
  isText("no picture made: Cumulo refused it and charged nothing (funding_cap_reached)", got.error);
  isText(orch::kToolCodeAccount, got.code);
}

// ---- the stored name -------------------------------------------------------------------------------------------------

void test_the_name_comes_from_the_ask_or_the_prompt() {
  isText("a-cat-on-a-roof", image::fileStem("", "A cat, on a roof!"));
  isText("cat", image::fileStem("cat.png", "a dog"));
  isText("cat", image::fileStem("cat.jpg", "a dog"));
  isText("cat", image::fileStem("Cat.jpeg", "a dog"));
  isText("image", image::fileStem("", "\xe7\x8c\xab"));
  isText("image", image::fileStem(".png", ""));
  TEST_ASSERT_EQUAL_size_t(40, image::fileStem("", std::string(200, 'x')).size());
}

void test_the_ending_follows_the_bytes_never_the_wish() {
  const unsigned char jpeg[] = {0xff, 0xd8, 0xff, 0xe0, 0, 0x10, 'J', 'F', 'I', 'F', 0, 1};
  const unsigned char png[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13};
  isText("cat.jpg", image::fileName(image::fileStem("cat.png", ""), 0, orch::sniffImageMime(jpeg, sizeof(jpeg))));
  isText("cat-2.png", image::fileName("cat", 2, orch::sniffImageMime(png, sizeof(png))));
  isText("", image::fileExt(orch::sniffImageMime((const uint8_t*)"<html>", 6)));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_tool_is_there_only_while_the_ability_can_be_used);
  RUN_TEST(test_a_new_gate_drops_the_line_of_the_one_before);
  RUN_TEST(test_a_call_reaches_the_maker_with_what_was_asked);
  RUN_TEST(test_a_call_that_cannot_work_asks_nobody);
  RUN_TEST(test_the_result_says_where_the_picture_is);
  RUN_TEST(test_a_picture_that_was_not_made_says_why_and_the_account_stays_the_owners);
  RUN_TEST(test_the_name_comes_from_the_ask_or_the_prompt);
  RUN_TEST(test_the_ending_follows_the_bytes_never_the_wish);
  return UNITY_END();
}
