// The web page's states of GET /api/abilities (lane E2-PAGE1). The page and its specs are built from what
// abilitiesJson really answers, never from a copy written by hand: this suite holds the states of a device and of a
// Virtual Nimbus, and tools/webui_harness/abilities.json is their output. GOLDEN_UPDATE=1 writes the file anew; a
// change of the answer fails here until the file, and with it the page's specs, have been looked at again.
#include <unity.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>

#include "nimbus/orch/ability_route.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

namespace {

const char* const kFile = "tools/webui_harness/abilities.json";

// Cumulo's list (design v6.5.0 B2), for a key that pays and for one that does not.
std::string cumuloList(bool charged) {
  return std::string(R"({"v":1,"charged":)") + (charged ? "true" : "false") + R"(,"abilities":[
 {"id":"web_search","open":true,"via":[
  {"upstream":"openai","path":"/v1/responses","tool":"web_search","model":"gpt-6-luna","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":2}]},
 {"id":"image","open":true,"via":[
  {"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.5-flare","quality":"medium","unit":"image","micro_usd":13200,"credits":2,"credits_max":8}]},
 {"id":"voice_in","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/transcriptions","model":"gpt-4o-mini-transcribe","unit":"minute","micro_usd":3000,"credits":1,"credits_max":1}]},
 {"id":"voice_out","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/speech","model":"gpt-4o-mini-tts","voice":"alloy","unit":"minute","micro_usd":15000,"credits":3,"credits_max":3}]}
]})";
}

AbilityView with(std::initializer_list<Who> keys) {
  AbilityView v;
  for (Who w : keys) v.keyed |= whoBit(w);
  v.open = v.keyed;
  return v;
}
AbilityView told(AbilityView v) {
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut}) v.setting = withPageTold(v.setting, a, v);
  return v;
}
AbilityView cumulo(bool charged) {
  AbilityView v = with({Who::Cumulo});
  TEST_ASSERT_TRUE(parseRouterAbilities(cumuloList(charged), v.router));
  v.voiceInProv = v.voiceOutProv = "cumulo";
  v.chatProv = v.memoryProv = "cumulo";
  return v;
}
// Every key there is, a choice of the owner's own in each list, voice as Mistral's.
AbilityView own() {
  AbilityView v = with({Who::Cumulo, Who::OpenAI, Who::Anthropic, Who::Mistral, Who::Zai, Who::Tavily});
  TEST_ASSERT_TRUE(parseRouterAbilities(cumuloList(true), v.router));
  v.setting = withBy(withBy(0, Ability::Search, Who::Anthropic), Ability::ImageMake, Who::OpenAI);
  v.voiceInProv = v.voiceOutProv = "mistral";
  v.chatProv = "anthropic";
  v.memoryProv = "mistral";
  return told(v);
}
AbilityView switchedOff() {
  AbilityView v = own();
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn}) v.setting = withOn(v.setting, a, false);
  v.voiceOutOn = false;
  return v;
}
AbilityView parked() {
  AbilityView v = own();
  v.open = 0;
  return v;
}
// One own key that can search and nothing else: what stays closed names what is missing.
AbilityView anthropicOnly() {
  AbilityView v = with({Who::Anthropic});
  v.chatProv = "anthropic";
  return told(v);
}
// One own Mistral key: it searches and does voice, and makes no picture.
AbilityView mistralOnly() {
  AbilityView v = with({Who::Mistral});
  v.voiceInProv = v.voiceOutProv = "mistral";
  v.chatProv = v.memoryProv = "mistral";
  return told(v);
}
// Cumulo's key and an own OpenAI key, with OpenAI chosen for search and pictures: the choice stands, not the default.
AbilityView chosen() {
  AbilityView v = cumulo(true);
  v.keyed |= whoBit(Who::OpenAI);
  v.open = v.keyed;
  v.setting = withBy(withBy(v.setting, Ability::Search, Who::OpenAI), Ability::ImageMake, Who::OpenAI);
  return told(v);
}
AbilityView picturesOff() {
  AbilityView v = told(cumulo(true));
  v.setting = withOn(v.setting, Ability::ImageMake, false);
  return v;
}
AbilityView hostedNoVoice(AbilityView v) {
  v.voiceOutOn = false;   // the shipped default of a Virtual Nimbus
  return v;
}

std::string states() {
  struct State { const char* name; AbilityView view; bool hosted; };
  const State all[] = {
      {"nokey", with({}), false},           {"cumulo", told(cumulo(true)), false}, {"included", told(cumulo(false)), false},
      {"own", own(), false},                {"paused", parked(), false},           {"off", switchedOff(), false},
      {"anthropic", anthropicOnly(), false}, {"new", cumulo(true), false},         {"mistral", mistralOnly(), false},
      {"chosen", chosen(), false},          {"pictures_off", picturesOff(), false}, {"hosted", told(cumulo(true)), true},
      {"hosted_new", hostedNoVoice(cumulo(true)), true}, {"hosted_nokey", hostedNoVoice(with({})), true},
  };
  std::string out = "{\n";
  for (const State& s : all) {
    if (out.size() > 2) out += ",\n";
    out += std::string("\"") + s.name + "\": " + abilitiesJson(s.view, s.hosted);
  }
  return out + "\n}\n";
}

std::string readFile(const char* path) {
  std::string out;
  if (std::FILE* f = std::fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    std::fclose(f);
  }
  return out;
}

}  // namespace

void test_the_pages_states_are_what_the_device_answers() {
  const std::string now = states();
  const char* bless = std::getenv("GOLDEN_UPDATE");
  if (bless && !std::strcmp(bless, "1")) {
    std::FILE* f = std::fopen(kFile, "wb");
    TEST_ASSERT_NOT_NULL(f);
    std::fwrite(now.data(), 1, now.size(), f);
    std::fclose(f);
  }
  TEST_ASSERT_EQUAL_STRING_MESSAGE(now.c_str(), readFile(kFile).c_str(),
                                   "GET /api/abilities changed: run this suite with GOLDEN_UPDATE=1, then the page's specs (tools/webui_harness)");
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_pages_states_are_what_the_device_answers);
  return UNITY_END();
}
