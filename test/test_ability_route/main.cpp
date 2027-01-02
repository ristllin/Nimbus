// ability_route (lane E2-ABL1, design v6.5.0 B4 to B8): who does an ability, over which wire, with whose key, at what
// price; Cumulo's list; the notice that names a price before anything new costs; the setting's bits; the page's body.
#include <unity.h>

#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/harness/plain/texts.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/place_words.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() { setPlace(Place::Device); }

namespace {

// Cumulo's list as the contract gives it (design v6.5.0 B2).
const char* const kList = R"({"v":1,"charged":true,"abilities":[
 {"id":"web_search","open":true,"via":[
  {"upstream":"openai","path":"/v1/responses","tool":"web_search","model":"gpt-6-luna","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":2},
  {"upstream":"anthropic","path":"/v1/messages","tool":"web_search_20250305","model":"claude-haiku-5-5","unit":"search","micro_usd":10000,"credits":2,"credits_max":5,"cap":2}]},
 {"id":"image","open":true,"via":[
  {"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.5-flare","quality":"medium","unit":"image","micro_usd":13200,"credits":2,"credits_max":8}]},
 {"id":"voice_in","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/transcriptions","model":"gpt-4o-mini-transcribe","unit":"minute","micro_usd":3000,"credits":1,"credits_max":1}]},
 {"id":"voice_out","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/speech","model":"gpt-4o-mini-tts","voice":"alloy","unit":"minute","micro_usd":15000,"credits":3,"credits_max":3}]}
]})";

std::string replaced(std::string s, const std::string& from, const std::string& to) {
  const size_t at = s.find(from);
  TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, from.c_str());
  return s.replace(at, from.size(), to);
}
RouterAbilities listOf(const std::string& json) {
  RouterAbilities r;
  TEST_ASSERT_TRUE(parseRouterAbilities(json, r));
  return r;
}
uint8_t bits(std::initializer_list<Who> who) {
  uint8_t b = 0;
  for (Who w : who) b |= whoBit(w);
  return b;
}
// Keys that are saved, all of them open.
AbilityView with(std::initializer_list<Who> keys) {
  AbilityView v;
  v.keyed = v.open = bits(keys);
  return v;
}
AbilityView cumulo(const std::string& list = kList) {
  AbilityView v = with({Who::Cumulo});
  v.router = listOf(list);
  return v;
}
AbilityView toldAll(AbilityView v) {
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut})
    v.setting = withTold(v.setting, a, abilityRoute(a, v).who, routerCharges(v.router));
  return v;
}
void isRoute(const AbilityRoute& r, Who who, AbilityWire wire, const char* model) {
  TEST_ASSERT_TRUE(r.known);
  TEST_ASSERT_EQUAL_INT((int)who, (int)r.who);
  TEST_ASSERT_EQUAL_INT((int)wire, (int)r.wire);
  TEST_ASSERT_EQUAL_STRING(model, r.model.c_str());
}
void isState(AbilityState want, AbilityState got) { TEST_ASSERT_EQUAL_INT((int)want, (int)got); }
void isText(const std::string& want, const std::string& got) { TEST_ASSERT_EQUAL_STRING(want.c_str(), got.c_str()); }

}  // namespace

// ---- the frozen numbers (stored in "abil") -------------------------------------------------------------------------

void test_the_stored_numbers_are_frozen() {
  TEST_ASSERT_EQUAL_INT(0, (int)Who::Auto);
  TEST_ASSERT_EQUAL_INT(1, (int)Who::Cumulo);
  TEST_ASSERT_EQUAL_INT(2, (int)Who::OpenAI);
  TEST_ASSERT_EQUAL_INT(3, (int)Who::Anthropic);
  TEST_ASSERT_EQUAL_INT(4, (int)Who::Mistral);
  TEST_ASSERT_EQUAL_INT(5, (int)Who::Zai);
  TEST_ASSERT_EQUAL_INT(6, (int)Who::Tavily);
  TEST_ASSERT_EQUAL_HEX32(0x3u, withBy(0, Ability::Search, Who::Anthropic));
  TEST_ASSERT_EQUAL_HEX32(0x8u, withOn(0, Ability::Search, false));
  TEST_ASSERT_EQUAL_HEX32(0x20u, withBy(0, Ability::ImageMake, Who::OpenAI));
  TEST_ASSERT_EQUAL_HEX32(0x80u, withOn(0, Ability::ImageMake, false));
  TEST_ASSERT_EQUAL_HEX32(0x800u, withOn(0, Ability::VoiceIn, false));
  // Told: a bit for each payer that was named, and one for Cumulo named with a price.
  TEST_ASSERT_EQUAL_HEX32(0x00004000u, withTold(0, Ability::Search, Who::OpenAI, true));
  TEST_ASSERT_EQUAL_HEX32(0x00040000u, withTold(0, Ability::Search, Who::Tavily, true));
  TEST_ASSERT_EQUAL_HEX32(0x00100000u, withTold(0, Ability::ImageMake, Who::Cumulo, false));
  TEST_ASSERT_EQUAL_HEX32(0x00200000u, withTold(0, Ability::ImageMake, Who::OpenAI, true));
  TEST_ASSERT_EQUAL_HEX32(0x00C00000u, withTold(0, Ability::VoiceIn, Who::Cumulo, true));
  TEST_ASSERT_EQUAL_HEX32(0x80000000u, withTold(0, Ability::VoiceOut, Who::Mistral, true));
}

void test_a_write_changes_its_own_bits_only() {
  const uint32_t all = 0xFFFFFFFFu;
  TEST_ASSERT_EQUAL_HEX32(all & ~0x8u, withOn(all, Ability::Search, true));
  TEST_ASSERT_EQUAL_HEX32((all & ~0x7u) | 1u, withBy(all, Ability::Search, Who::Cumulo));
  // Abilities without a switch or a choice here: nothing changes.
  for (Ability a : {Ability::VoiceOut, Ability::Memory, Ability::Photos, Ability::Chat}) {
    TEST_ASSERT_EQUAL_HEX32(0, withOn(0, a, false));
    TEST_ASSERT_EQUAL_HEX32(0, withBy(0, a, Who::OpenAI));
  }
  TEST_ASSERT_EQUAL_HEX32(0, withBy(0, Ability::VoiceIn, Who::OpenAI));
  TEST_ASSERT_EQUAL_HEX32(0, withTold(0, Ability::Memory, Who::OpenAI, true));
  TEST_ASSERT_EQUAL_HEX32(0, withTold(0, Ability::Search, Who::Auto, true));   // nobody would pay: nobody was named
  // Who was named stays named, and no ability's marks reach another's.
  const uint32_t two = withTold(withTold(0, Ability::Search, Who::OpenAI, true), Ability::Search, Who::Cumulo, false);
  TEST_ASSERT_EQUAL_HEX32(0x00006000u, two);
  TEST_ASSERT_EQUAL_HEX32(two, withTold(two, Ability::Search, Who::OpenAI, true));
  uint32_t seen = 0;
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut}) {
    uint32_t of = 0;
    for (Who w : {Who::Cumulo, Who::OpenAI, Who::Anthropic, Who::Mistral, Who::Zai, Who::Tavily}) of |= withTold(0, a, w, true);
    TEST_ASSERT_EQUAL_HEX32(0, seen & of);
    seen |= of;
  }
  TEST_ASSERT_EQUAL_HEX32(0xFFFFF000u, seen);
}

// What a notice writes back: the told parts of what it named. A choice or a switch changed meanwhile stays.
void test_a_merge_takes_the_told_parts_of_the_named_abilities_only() {
  const uint32_t now = withOn(withBy(0, Ability::Search, Who::Cumulo), Ability::ImageMake, false);
  const uint32_t before = withTold(now, Ability::Search, Who::OpenAI, true);
  const uint32_t told = withTold(withBy(0, Ability::Search, Who::Anthropic), Ability::Search, Who::Cumulo, true);
  TEST_ASSERT_EQUAL_HEX32(withTold(before, Ability::Search, Who::Cumulo, true), mergeTold(before, told));
  TEST_ASSERT_EQUAL_HEX32(before, mergeTold(before, 0));
  TEST_ASSERT_EQUAL_HEX32(before, mergeTold(before, 0xFFFu));   // choices and switches alone: nothing to take
}

void test_a_number_this_version_does_not_know_reads_as_automatic() {
  TEST_ASSERT_EQUAL_INT((int)Who::Auto, (int)abilityBy(0x7u, Ability::Search));
  TEST_ASSERT_EQUAL_INT((int)Who::Auto, (int)abilityBy(uint32_t(Who::Tavily) << 4, Ability::ImageMake));   // no picture there
  TEST_ASSERT_EQUAL_HEX32(0, withBy(0, Ability::ImageMake, Who::Mistral));
  TEST_ASSERT_TRUE(abilityOn(0, Ability::Search));
  TEST_ASSERT_FALSE(abilityTold(0, Ability::Search));
}

void test_the_wire_words() {
  const char* const words[] = {"auto", "cumulo", "openai", "anthropic", "mistral", "zai", "tavily"};
  for (int i = 0; i < 7; ++i) {
    TEST_ASSERT_EQUAL_STRING(words[i], whoSlug(Who(i)));
    TEST_ASSERT_EQUAL_INT(i, (int)whoFromSlug(words[i]));
  }
  TEST_ASSERT_EQUAL_INT((int)Who::Auto, (int)whoFromSlug("custom"));
  TEST_ASSERT_EQUAL_STRING("auto", whoSlug(Who(9)));
  isText("There's no Anthropic key yet. Add one under AI.", abilityKeyRefusal(Who::Anthropic));
  isText("There's no Tavily key yet. Add one under Abilities.", abilityKeyRefusal(Who::Tavily));
  isText("There's no Cumulo key yet. Add one under AI.", abilityKeyRefusal(Who::Cumulo));
}

// ---- search: who had one keeps it ----------------------------------------------------------------------------------

void test_the_three_old_searches_keep_their_order_and_their_fallback() {
  AbilityView v = with({Who::Tavily, Who::Mistral, Who::Zai, Who::OpenAI, Who::Anthropic, Who::Cumulo});
  v.router = listOf(kList);
  isRoute(abilityRoute(Ability::Search, v), Who::Tavily, AbilityWire::Tavily, "");
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);   // Tavily answers alone today, a failure is a failure
  v.open &= ~whoBit(Who::Tavily);   // its budget is used up: Mistral, then Z.ai
  isRoute(abilityRoute(Ability::Search, v), Who::Mistral, AbilityWire::MistralConversations, "mistral-medium-latest");
  isRoute(abilityRoute(Ability::Search, v, 1), Who::Zai, AbilityWire::ZaiChat, "glm-5.3-flash");
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 2).known);   // never one of the new payers
  v.open &= ~whoBit(Who::Mistral);   // parked: Z.ai alone
  isRoute(abilityRoute(Ability::Search, v), Who::Zai, AbilityWire::ZaiChat, "glm-5.3-flash");
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
}

void test_an_empty_tavily_budget_never_moves_to_a_new_bill() {
  AbilityView v = with({Who::Tavily, Who::Cumulo, Who::OpenAI});
  v.router = listOf(kList);
  v.open &= ~whoBit(Who::Tavily);
  const AbilityRoute r = abilityRoute(Ability::Search, v);
  TEST_ASSERT_EQUAL_INT((int)Who::Tavily, (int)r.who);
  isState(AbilityState::Paused, abilityState(Ability::Search, v));
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
  isState(AbilityState::Paused, abilityState(Ability::Search, toldAll(v)));
}

void test_a_mistral_key_beside_an_openai_key_searches_as_before() {
  const AbilityView v = with({Who::Mistral, Who::OpenAI});
  isRoute(abilityRoute(Ability::Search, v), Who::Mistral, AbilityWire::MistralConversations, "mistral-medium-latest");
  isState(AbilityState::Ok, abilityState(Ability::Search, v));   // it did before: nothing to tell
  uint32_t told = 0;
  isText("", abilityNotice(v, false, told));
}

// ---- search: the new payers ----------------------------------------------------------------------------------------

void test_a_new_search_is_chosen_by_key_in_one_order() {
  AbilityView v = with({Who::OpenAI, Who::Anthropic, Who::Cumulo});
  v.router = listOf(kList);
  isRoute(abilityRoute(Ability::Search, v), Who::OpenAI, AbilityWire::OpenAiResponses, "gpt-6-luna");
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);   // never Anthropic's or Cumulo's bill after it
  v = with({Who::Anthropic, Who::Cumulo});
  const AbilityRoute a = abilityRoute(Ability::Search, v);
  isRoute(a, Who::Anthropic, AbilityWire::AnthropicMessages, "claude-haiku-5-5");
  TEST_ASSERT_EQUAL_STRING("/v1/messages", routedPath(a).c_str());
  TEST_ASSERT_EQUAL_UINT8(2, a.cap);
  TEST_ASSERT_EQUAL_UINT32(10000, a.unitMicroUsd);
}

void test_a_parked_key_pauses_the_search_and_moves_nothing() {
  AbilityView v = toldAll(with({Who::OpenAI, Who::Anthropic}));
  v.open = whoBit(Who::Anthropic);
  TEST_ASSERT_EQUAL_INT((int)Who::OpenAI, (int)abilityRoute(Ability::Search, v).who);
  isState(AbilityState::Paused, abilityState(Ability::Search, v));
}

void test_a_cumulo_only_search_goes_over_the_router_with_its_cap() {
  const AbilityView v = cumulo();
  const AbilityRoute r = abilityRoute(Ability::Search, v);
  isRoute(r, Who::Cumulo, AbilityWire::OpenAiResponses, "gpt-6-luna");
  TEST_ASSERT_EQUAL_STRING("openai", r.upstream.c_str());
  TEST_ASSERT_EQUAL_STRING("/v1/responses", r.path.c_str());
  TEST_ASSERT_EQUAL_STRING("/router/openai/v1/responses", routedPath(r).c_str());
  TEST_ASSERT_EQUAL_UINT8(2, r.cap);
  TEST_ASSERT_EQUAL_UINT16(2, r.credits);
  TEST_ASSERT_EQUAL_UINT16(5, r.creditsMax);
  const AbilityRoute second = abilityRoute(Ability::Search, v, 1);
  isRoute(second, Who::Cumulo, AbilityWire::AnthropicMessages, "claude-haiku-5-5");
  TEST_ASSERT_EQUAL_STRING("/router/anthropic/v1/messages", routedPath(second).c_str());
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 2).known);
}

void test_without_cumulos_list_its_search_and_pictures_are_closed() {
  const AbilityView v = toldAll(with({Who::Cumulo}));
  isState(AbilityState::NotOffered, abilityState(Ability::Search, v));   // the key is there: never "no key"
  isState(AbilityState::NotOffered, abilityState(Ability::ImageMake, v));
  isState(AbilityState::NoKey, abilityState(Ability::Search, AbilityView()));
  uint32_t told = 0;
  isText("", abilityNotice(with({Who::Cumulo}), false, told));
  TEST_ASSERT_EQUAL_HEX32(0, told);
}

void test_a_refused_route_stays_closed_until_the_next_list() {
  AbilityView v = toldAll(cumulo());
  v.gone = abilityBit(Ability::Search);
  isState(AbilityState::Paused, abilityState(Ability::Search, v));
  isState(AbilityState::Ok, abilityState(Ability::ImageMake, v));
}

void test_a_chosen_provider_is_used_alone_and_without_its_key_automatic_applies() {
  AbilityView v = with({Who::Tavily, Who::Mistral, Who::Anthropic});
  v.setting = withBy(0, Ability::Search, Who::Anthropic);
  isRoute(abilityRoute(Ability::Search, v), Who::Anthropic, AbilityWire::AnthropicMessages, "claude-haiku-5-5");
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));   // chosen by the assistant: no price was seen
  v.setting = withBy(0, Ability::Search, Who::Zai);   // no key of it: as if nothing were chosen
  isRoute(abilityRoute(Ability::Search, v), Who::Tavily, AbilityWire::Tavily, "");
  v.setting = withBy(0, Ability::Search, Who::Mistral);
  isRoute(abilityRoute(Ability::Search, v), Who::Mistral, AbilityWire::MistralConversations, "mistral-medium-latest");
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
}

// ---- pictures and voice --------------------------------------------------------------------------------------------

void test_pictures_an_openai_key_first_then_cumulo() {
  AbilityView v = with({Who::OpenAI, Who::Cumulo});
  v.router = listOf(kList);
  const AbilityRoute own = abilityRoute(Ability::ImageMake, v);
  isRoute(own, Who::OpenAI, AbilityWire::OpenAiImages, "gpt-image-2.5-flare");
  TEST_ASSERT_EQUAL_STRING("medium", own.extra.c_str());
  const AbilityRoute next = abilityRoute(Ability::ImageMake, v, 1);
  isRoute(next, Who::OpenAI, AbilityWire::OpenAiImages, "gpt-image-2.6-flare");
  TEST_ASSERT_EQUAL_STRING("low", next.extra.c_str());
  TEST_ASSERT_FALSE(abilityRoute(Ability::ImageMake, v, 2).known);
  isState(AbilityState::Ok, abilityState(Ability::ImageMake, v));   // it could before: nothing to tell
  const AbilityRoute over = abilityRoute(Ability::ImageMake, cumulo());
  isRoute(over, Who::Cumulo, AbilityWire::OpenAiImages, "gpt-image-2.5-flare");
  TEST_ASSERT_EQUAL_STRING("/router/openai/v1/images/generations", routedPath(over).c_str());
  isState(AbilityState::NotTold, abilityState(Ability::ImageMake, cumulo()));
  isState(AbilityState::NoKey, abilityState(Ability::ImageMake, with({Who::Anthropic, Who::Mistral})));
}

void test_voice_is_who_it_was_and_cumulos_row_comes_from_the_list() {
  AbilityView v = with({Who::Cumulo});   // the shipped default is Mistral, without a key: the router
  const AbilityRoute old = abilityRoute(Ability::VoiceOut, v);
  isRoute(old, Who::Cumulo, AbilityWire::OpenAiSpeech, "gpt-4o-mini-tts");
  TEST_ASSERT_EQUAL_STRING("alloy", old.extra.c_str());
  TEST_ASSERT_EQUAL_STRING("/router/openai/v1/audio/speech", routedPath(old).c_str());
  isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v));
  isState(AbilityState::Ok, abilityState(Ability::VoiceIn, v));
  isRoute(abilityRoute(Ability::VoiceIn, v), Who::Cumulo, AbilityWire::OpenAiTranscribe, "gpt-4o-mini-transcribe");
  v.router = listOf(replaced(kList, R"("model":"gpt-4o-mini-transcribe")", R"("model":"gpt-transcribe")"));
  isRoute(abilityRoute(Ability::VoiceIn, v), Who::Cumulo, AbilityWire::OpenAiTranscribe, "gpt-transcribe");
  v = with({Who::OpenAI, Who::Mistral});
  isRoute(abilityRoute(Ability::VoiceIn, v), Who::Mistral, AbilityWire::MistralTranscribe, "voxtral-mini-latest");
  v.voiceInProv = "openai";
  isRoute(abilityRoute(Ability::VoiceIn, v), Who::OpenAI, AbilityWire::OpenAiTranscribe, "gpt-transcribe");
  isRoute(abilityRoute(Ability::VoiceIn, v, 1), Who::OpenAI, AbilityWire::OpenAiTranscribe, "gpt-4o-mini-transcribe");
  isState(AbilityState::NoKey, abilityState(Ability::VoiceIn, with({Who::Anthropic})));
}

// Lane E2-VOX651: OpenAI ends its speech models on 6 January 2027. A person's own key speaks over the chat address from now
// on; over a Cumulo key the speech address stays, with whatever model the list names for it.
void test_an_own_openai_key_speaks_over_the_chat_address() {
  AbilityView v = with({Who::OpenAI});
  const AbilityRoute own = abilityRoute(Ability::VoiceOut, v);
  isRoute(own, Who::OpenAI, AbilityWire::OpenAiChatSpeech, "gpt-audio-1.5");
  isText("/v1/chat/completions", routedPath(own));
  isText("alloy", own.extra);
  TEST_ASSERT_TRUE(mp3InJson(own));
  TEST_ASSERT_FALSE_MESSAGE(abilityRoute(Ability::VoiceOut, v, 1).known, "the ended model is not asked");
  const AbilityRoute over = abilityRoute(Ability::VoiceOut, cumulo(replaced(kList, R"("model":"gpt-4o-mini-tts","voice":"alloy")", R"("model":"gpt-audio-1.5")")));
  isRoute(over, Who::Cumulo, AbilityWire::OpenAiSpeech, "gpt-audio-1.5");
  isText("/router/openai/v1/audio/speech", routedPath(over));
  isText("alloy", over.extra);
  TEST_ASSERT_FALSE(mp3InJson(over));
  // Cumulo's list names no other way to the audio model.
  const AbilityView chat = cumulo(replaced(kList, "/v1/audio/speech", "/v1/chat/completions"));
  TEST_ASSERT_FALSE(abilityRoute(Ability::VoiceOut, chat).known);
  TEST_ASSERT_EQUAL_INT(11, (int)AbilityWire::OpenAiChatSpeech);   // appended: the numbers before it stay
  TEST_ASSERT_EQUAL_INT(10, (int)AbilityWire::MistralSpeech);
}

// The chosen own key's voice is not there any more, and another key has one: it speaks, once its owner was told who pays
// and what it costs. Over every choice and every set of keys: nobody who was not named is ever asked, and nobody twice.
void test_an_ended_voice_passes_to_the_next_key_once_that_is_told() {
  const Who own[] = {Who::OpenAI, Who::Mistral};
  for (const bool hosted : {false, true})
    for (const Who stored : own)
      for (int extra = 0; extra < 8; ++extra) {   // 1: the other own key, 2: Cumulo's, 4: the next one paid once before, and was named then
        const Who other = stored == Who::OpenAI ? Who::Mistral : Who::OpenAI;
        AbilityView v = with({stored});
        if (extra & 1) v.keyed |= whoBit(other);
        if (extra & 2) v.keyed |= whoBit(Who::Cumulo), v.router = listOf(kList);
        v.open = v.keyed;
        v.voiceOutProv = whoSlug(stored);
        v.setting = withTold(0, Ability::VoiceOut, stored, true);
        for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn}) v.setting = withOn(v.setting, a, false);
        isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v, hosted));
        const Who next = extra & 1 ? other : extra & 2 ? Who::Cumulo : Who::Auto;
        if (extra & 4) v.setting = withTold(v.setting, Ability::VoiceOut, next, true);
        isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v, hosted));
        v.ended = whoBit(stored);
        uint32_t told = 0;
        if (next == Who::Auto) {
          isState(AbilityState::Ended, abilityState(Ability::VoiceOut, v, hosted));
          TEST_ASSERT_FALSE(abilityRoute(Ability::VoiceOut, v).known);
          isText("", abilityNotice(v, hosted, told));
          continue;
        }
        isState(AbilityState::NotTold, abilityState(Ability::VoiceOut, v, hosted));
        const std::string said = abilityNotice(v, hosted, told);
        const std::string start = std::string(stored == Who::OpenAI ? "OpenAI" : "Mistral") + "'s voice is no longer offered. Your assistant can now answer with voice notes (";
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)said.find(start), said.c_str());
        TEST_ASSERT_EQUAL_HEX32(withTold(told, Ability::VoiceOut, next, true), told);
        v.setting = mergeTold(v.setting, told);
        isText("", abilityNotice(v, hosted, told));
        isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v, hosted));
        v.ended = 0;   // a restart forgets that the voice ended, and the first refusal comes again: no second message
        isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v, hosted));
        v.ended = whoBit(stored);
        isState(AbilityState::Ok, abilityState(Ability::VoiceOut, v, hosted));
        TEST_ASSERT_EQUAL_INT((int)next, (int)abilityRoute(Ability::VoiceOut, v).who);
        v.ended |= whoBit(other);   // and that one's ends too
        const bool left = extra & 2;
        TEST_ASSERT_EQUAL_INT((int)(left ? Who::Cumulo : Who::Auto), (int)abilityRoute(Ability::VoiceOut, v).who);
        if (!left) isState(AbilityState::Ended, abilityState(Ability::VoiceOut, v, hosted));
      }
  // A next key that Cumulo's list gives no voice: the page names the one that ended.
  AbilityView v = with({Who::OpenAI, Who::Cumulo});
  v.router = listOf(replaced(kList, R"("id":"voice_out")", R"("id":"voice_x")"));
  v.voiceOutProv = "openai";
  v.ended = whoBit(Who::OpenAI);
  isState(AbilityState::Ended, abilityState(Ability::VoiceOut, v));
}

void test_a_list_without_the_voice_has_none_and_a_mistral_row_speaks_mistrals_form() {
  RouterAbilities r = listOf(R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[
    {"upstream":"mistral","path":"/v1/audio/speech","model":"voxtral-mini-tts-latest","voice":"en_paul_neutral","micro_usd":13000,"credits":2,"credits_max":2}]}]})");
  AbilityView v = with({Who::Cumulo});
  v.router = r;
  const AbilityRoute out = abilityRoute(Ability::VoiceOut, v);
  isRoute(out, Who::Cumulo, AbilityWire::MistralSpeech, "voxtral-mini-tts-latest");
  TEST_ASSERT_EQUAL_STRING("en_paul_neutral", out.extra.c_str());
  isState(AbilityState::NotOffered, abilityState(Ability::VoiceIn, v));   // the list does not name it
}

// A row that names no voice speaks with the one its provider's own row has, never with none.
void test_a_row_without_a_voice_has_its_providers_own() {
  const char* row = R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[{"upstream":"%s","path":"/v1/audio/speech","model":"m"}]}]})";
  const struct { const char *upstream, *voice; } rows[] = {{"mistral", "en_paul_neutral"}, {"openai", "alloy"}};
  for (const auto& w : rows)
    TEST_ASSERT_EQUAL_STRING(w.voice, abilityRoute(Ability::VoiceOut, cumulo(replaced(row, "%s", w.upstream))).extra.c_str());
}

void test_switched_off_comes_before_everything() {
  AbilityView v = cumulo();
  v.setting = withOn(withOn(withOn(0, Ability::Search, false), Ability::ImageMake, false), Ability::VoiceIn, false);
  v.voiceOutOn = false;
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut})
    isState(AbilityState::Off, abilityState(a, v, true));
  uint32_t told = 0;
  isText("", abilityNotice(v, true, told));
}

void test_photos_memory_and_chat_only_say_who_it_is() {
  AbilityView v = with({Who::Anthropic});
  v.chatProv = "anthropic";
  v.memoryProv = "mistral";
  isState(AbilityState::Ok, abilityState(Ability::Photos, v));
  isState(AbilityState::NoKey, abilityState(Ability::Memory, v));
  TEST_ASSERT_FALSE(abilityRoute(Ability::Photos, v).known);
  v.chatProv = "custom";   // an endpoint of the owner's own is not in this table
  isState(AbilityState::Ok, abilityState(Ability::Chat, v));
  v = with({});   // nobody named and no key at all: nothing answers
  isState(AbilityState::NoKey, abilityState(Ability::Photos, v));
  isState(AbilityState::NoKey, abilityState(Ability::Memory, v));
}

// ---- when the next row may be tried --------------------------------------------------------------------------------

void test_only_a_model_or_path_that_is_not_there_goes_to_the_next_row() {
  TEST_ASSERT_TRUE(nextAttempt(404, ""));
  TEST_ASSERT_TRUE(nextAttempt(400, "model_not_found"));
  TEST_ASSERT_TRUE(nextAttempt(403, "model_not_priced"));
  TEST_ASSERT_TRUE(nextAttempt(403, "native_tool_not_metered"));
  TEST_ASSERT_FALSE(nextAttempt(403, "funding_cap_reached"));
  TEST_ASSERT_FALSE(nextAttempt(400, "model_not_priced"));
  for (int code : {0, -1, 200, 400, 401, 402, 403, 429, 500, 503}) TEST_ASSERT_FALSE(nextAttempt(code, ""));
}

void test_a_voice_name_stays_with_its_provider() {
  const auto speak = [](const AbilityView& v) { return abilityRoute(Ability::VoiceOut, v); };
  AbilityView v = with({Who::OpenAI, Who::Mistral});
  v.voiceOutProv = "openai";
  isText("alloy", voiceName(speak(v), "", "", "openai"));             // the row's own
  isText("nova", voiceName(speak(v), "", "nova", "openai"));          // the one chosen for it
  isText("ash", voiceName(speak(v), "ash", "nova", "openai"));        // the one asked for
  v = with({Who::Mistral});                                          // OpenAI's key is gone: Mistral speaks
  v.voiceOutProv = "openai";
  const AbilityRoute m = speak(v);
  TEST_ASSERT_EQUAL_INT((int)AbilityWire::MistralSpeech, (int)m.wire);
  isText(m.extra, voiceName(m, "", "nova", "openai"));
  isText("en_paul_neutral", voiceName(m, "", "en_paul_neutral", "mistral"));
  // Cumulo speaks OpenAI's wire, or Mistral's when its list says so: the stored name was chosen for one of them.
  v = cumulo();
  v.voiceOutProv = "cumulo";
  isText("nova", voiceName(speak(v), "", "nova", "cumulo"));
  isText("alloy", voiceName(speak(v), "", "en_paul_neutral", "cumulo"));
  v = cumulo(R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[{"upstream":"mistral","path":"/v1/audio/speech","model":"voxtral-mini-tts-latest","voice":"en_paul_neutral"}]}]})");
  v.voiceOutProv = "cumulo";
  isText("en_paul_neutral", voiceName(speak(v), "", "alloy", "cumulo"));
}

// Lane E2-SAY1: a voice is stored only when it is the one that will be heard. The property: no refusal means voiceName
// gives that very voice for the row that speaks.
void test_a_voice_that_would_not_be_heard_is_refused_with_the_reason() {
  static const char kOpenai[] = R"([{"value":"alloy","label":"Alloy - neutral"},{"value":"ash","label":"Ash - male"}])";
  static const char kMistral[] = R"([{"value":"en_paul_neutral","label":"Paul"},{"value":"gb_jane_neutral","label":"Jane"}])";
  const auto speak = [](const AbilityView& v) { return abilityRoute(Ability::VoiceOut, v); };
  AbilityView openai = with({Who::OpenAI, Who::Mistral}), mistral = with({Who::Mistral}), router = cumulo();
  openai.voiceOutProv = "openai";
  mistral.voiceOutProv = "openai";   // chosen, but its key is gone: Mistral speaks, and a voice chosen now is stored for it
  router.voiceOutProv = "cumulo";
  for (const AbilityView* v : {&openai, &mistral, &router})
    for (const char* voice : {"alloy", "ash", "bella", "en_paul_neutral", "gb_jane_neutral", "en_nobody_neutral"})
      for (bool whole : {true, false}) {
        const AbilityRoute r = speak(*v);
        const std::string list = r.wire == AbilityWire::MistralSpeech ? kMistral : kOpenai;
        const std::string why = voicePickRefusal(r, voice, list, whole);
        const std::string msg = std::string(whoSlug(r.who)) + ", " + voice + ": " + why;
        if (why.empty()) TEST_ASSERT_EQUAL_STRING_MESSAGE(voice, voiceName(r, "", voice, whoSlug(r.who)).c_str(), msg.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(list.find(std::string("\"") + voice + "\"") != std::string::npos, why.empty(), msg.c_str());
        // Only a list that was read can say what the provider does not have.
        if (!whole) TEST_ASSERT_TRUE_MESSAGE(why.find("has no voice") == std::string::npos, msg.c_str());
      }
  isText("OpenAI has no voice bella. It has: alloy, ash", voicePickRefusal(speak(openai), "bella", kOpenai, true));
  // True on a device that will read the list and on one that cannot (Cumulo speaks with Mistral's voices, no Mistral key).
  isText("This device hasn't read the full list of Mistral's voices. Known here: en_paul_neutral, gb_jane_neutral",
         voicePickRefusal(speak(mistral), "Jane", kMistral, false));
  isText("No provider speaks on this device now.", voicePickRefusal(AbilityRoute(), "ash", "", true));
}

void test_a_refusal_is_read_for_its_word() {
  isText("model_not_priced", refusalCode(R"({"error":"router_refused","reason":"model_not_priced"})"));
  isText("model_not_found", refusalCode(R"({"error":{"message":"no such model","type":"invalid_request_error","code":"model_not_found"}})"));
  isText("", refusalCode(R"({"error":{"message":"model_not_found"}})"));   // a message is no code
  isText("", refusalCode("<html>404</html>"));
  isText("", refusalCode(""));
}

// The walk pictures and voice notes take over the rows.
void test_the_walk_goes_on_only_where_a_row_is_not_there() {
  AbilityView own = with({Who::OpenAI}), via = cumulo();
  std::vector<std::string> asked;
  const auto walk = [&asked](Ability a, const AbilityView& v, std::vector<Tried> answers) {
    asked.clear();
    return eachRoute(a, v, [&](const AbilityRoute& r) {
      asked.push_back(r.model);
      return asked.size() <= answers.size() ? answers[asked.size() - 1] : Tried();
    });
  };
  const Tried ok{true, 200, ""}, gone{false, 404, ""}, limit{false, 429, ""}, silent{false, 0, ""};
  TEST_ASSERT_FALSE(walk(Ability::ImageMake, own, {ok}));
  TEST_ASSERT_EQUAL(1, (int)asked.size());
  TEST_ASSERT_FALSE(walk(Ability::ImageMake, own, {gone, ok}));
  TEST_ASSERT_EQUAL(2, (int)asked.size());
  isText("gpt-image-2.6-flare", asked[1]);
  TEST_ASSERT_FALSE(walk(Ability::ImageMake, own, {gone, gone}));   // an own key's rows are the firmware's: never closed
  TEST_ASSERT_EQUAL(2, (int)asked.size());
  for (const Tried& t : {limit, silent}) {
    TEST_ASSERT_FALSE(walk(Ability::VoiceIn, own, {t}));
    TEST_ASSERT_EQUAL(1, (int)asked.size());
  }
  TEST_ASSERT_TRUE(walk(Ability::ImageMake, via, {gone}));   // Cumulo's last row: closed until its next list
  TEST_ASSERT_FALSE(walk(Ability::ImageMake, via, {limit}));
  TEST_ASSERT_FALSE(walk(Ability::ImageMake, with({}), {}));
  TEST_ASSERT_EQUAL(0, (int)asked.size());
}

// ---- Cumulo's list -------------------------------------------------------------------------------------------------

void test_a_list_that_cannot_be_read_is_no_list() {
  RouterAbilities r = listOf(kList);
  for (const std::string& bad :
       {std::string(), std::string("{"), std::string("[]"), std::string("{}"), std::string(R"({"v":2,"abilities":[]})"),
        std::string(R"({"v":1})"), std::string(R"({"v":1,"abilities":{}})"), std::string(kList) + std::string(4096, ' ')}) {
    r = listOf(kList);
    TEST_ASSERT_FALSE(parseRouterAbilities(bad, r));
    TEST_ASSERT_TRUE(r.empty());   // never the one before it
  }
  TEST_ASSERT_TRUE(parseRouterAbilities(R"({"v":1,"abilities":[]})", r));
  TEST_ASSERT_FALSE(r.empty());
}

void test_what_this_version_does_not_know_is_skipped() {
  const RouterAbilities r = listOf(R"({"v":1,"more":{"x":1},"abilities":[7,{"id":"video","open":true,"via":[]},
    {"id":"web_search","open":true,"new":true,"via":[
     {"upstream":"google","path":"/v1/search","model":"g"},
     {"upstream":"openai","path":"/v2/responses","model":"x"},
     {"upstream":"openai","path":"/v1/responses","model":""},
     {"upstream":"openai","path":"/v1/responses","model":"a \"b\""},
     {"upstream":"anthropic","path":"/v1/messages","model":"claude-haiku-5-5","credits":2,"credits_max":5}]}]})");
  AbilityView v = with({Who::Cumulo});
  v.router = r;
  const AbilityRoute first = abilityRoute(Ability::Search, v);
  isRoute(first, Who::Cumulo, AbilityWire::AnthropicMessages, "claude-haiku-5-5");
  TEST_ASSERT_EQUAL_UINT8(2, first.cap);   // none named
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
}

void test_the_cap_of_a_row_is_held_to_five() {
  AbilityView v = cumulo(replaced(kList, R"("cap":2)", R"("cap":50)"));
  TEST_ASSERT_EQUAL_UINT8(5, abilityRoute(Ability::Search, v).cap);
  v = cumulo(replaced(kList, R"("cap":2)", R"("cap":0)"));
  TEST_ASSERT_EQUAL_UINT8(2, abilityRoute(Ability::Search, v).cap);
  v = cumulo(replaced(kList, R"("cap":2)", R"("cap":-1)"));
  TEST_ASSERT_EQUAL_UINT8(2, abilityRoute(Ability::Search, v).cap);
}

void test_an_ability_cumulo_closed_for_now_is_paused() {
  const AbilityView v = toldAll(cumulo(R"({"v":1,"abilities":[
    {"id":"web_search","open":false,"reason":"funding_cap_reached","via":[]}]})"));
  isState(AbilityState::Paused, abilityState(Ability::Search, v));
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v).known);
  isState(AbilityState::NotOffered, abilityState(Ability::ImageMake, v));
  AbilityView own = v;   // the owner's own key is not closed by it
  own.keyed = own.open = bits({Who::Cumulo, Who::Mistral});
  isState(AbilityState::Ok, abilityState(Ability::Search, own));
}

// How long a list may be believed (ruling 696): the shorter time wins, and no list says nothing.
void test_a_list_that_can_change_any_day_is_asked_for_again_soon() {
  const std::string shut = replaced(kList, R"("voice_out","open":true)", R"("voice_out","open":false)");
  const struct { const char* what; RouterAbilities list; uint32_t hours; } rows[] = {
      {"none", {}, 0},
      {"all four, charged", listOf(kList), 0},
      {"one closed for now", listOf(shut), 1},
      {"nothing charged", listOf(replaced(kList, R"("charged":true)", R"("charged":false)")), 6},
      {"nothing charged and one closed", listOf(replaced(shut, R"("charged":true)", R"("charged":false)")), 1},
      {"one left out", listOf(replaced(kList, R"("id":"voice_in")", R"("id":"voice_x")")), 6},
      {"nothing in it", listOf(R"({"v":1,"abilities":[]})"), 6}};
  for (const auto& r : rows) TEST_ASSERT_EQUAL_UINT32_MESSAGE(r.hours * 3600000u, routerListAgeMs(r.list), r.what);
}

// ---- the notice ----------------------------------------------------------------------------------------------------

void test_the_notice_names_what_opens_who_pays_and_the_most_it_costs() {
  AbilityView v = cumulo();
  uint32_t told = 0;
  isText("Your assistant can now search the web and make pictures with your Cumulo key. A search costs about 2 credits, "
         "5 at most. A picture costs about 2, 8 at most. They're used only when needed. To turn them off, open "
         "Abilities on the device's web page.",
         abilityNotice(v, false, told));
  TEST_ASSERT_EQUAL_HEX32(withTold(withTold(0, Ability::Search, Who::Cumulo, true), Ability::ImageMake, Who::Cumulo, true), told);
  v.setting = told;
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
  isState(AbilityState::Ok, abilityState(Ability::ImageMake, v));
  isText("", abilityNotice(v, false, told));   // told once
  TEST_ASSERT_EQUAL_HEX32(0, told);
}

// A new cost is told before the first time it can happen (ruling 681): who pays and "is charged" are kept with the bit.
void test_another_payer_or_a_first_charge_is_told_again() {
  AbilityView v = with({Who::OpenAI, Who::Cumulo});
  v.router = listOf(kList);
  v.setting = withTold(0, Ability::Search, Who::OpenAI, true);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
  AbilityView gone = v;   // the OpenAI key is removed: searches would go over Cumulo
  gone.keyed = gone.open = whoBit(Who::Cumulo);
  isState(AbilityState::NotTold, abilityState(Ability::Search, gone));
  uint32_t told = 0;
  TEST_ASSERT_TRUE(abilityNotice(gone, false, told).find("search the web") != std::string::npos);
  TEST_ASSERT_EQUAL_HEX32(withTold(withTold(0, Ability::Search, Who::Cumulo, true), Ability::ImageMake, Who::Cumulo, true), told);
  AbilityView picked = v;   // the assistant picks Cumulo: nobody saw its price
  picked.setting = withBy(v.setting, Ability::Search, Who::Cumulo);
  isState(AbilityState::NotTold, abilityState(Ability::Search, picked));
  AbilityView included = cumulo(replaced(kList, R"("charged":true)", R"("charged":false)"));
  TEST_ASSERT_TRUE(abilityNotice(included, false, told).find("included") != std::string::npos);
  included.setting = told;
  isState(AbilityState::Ok, abilityState(Ability::Search, included));
  included.router = listOf(kList);   // the same key is charged now
  isState(AbilityState::NotTold, abilityState(Ability::Search, included));
  TEST_ASSERT_TRUE(abilityNotice(included, false, told).find("2 credits") != std::string::npos);
  included.setting = told;
  included.router = listOf(replaced(kList, R"("charged":true)", R"("charged":false)"));   // and no longer: nothing to say
  isState(AbilityState::Ok, abilityState(Ability::Search, included));
}

// A key that is added, or the assistant's own choice, moves nothing to a payer who was never named (review 2, money 1).
void test_a_payer_who_was_not_named_is_told_first() {
  const std::string freeList = replaced(kList, R"("charged":true)", R"("charged":false)");
  const auto after = [](const AbilityView& was, std::initializer_list<Who> keys, const RouterAbilities& list) {
    uint32_t told = 0;
    TEST_ASSERT_TRUE(!abilityNotice(was, false, told).empty());
    AbilityView now = with(keys);
    now.router = list;
    now.setting = told;
    return now;
  };
  const auto hasIt = [](const std::string& s, const char* words) { TEST_ASSERT_TRUE_MESSAGE(s.find(words) != std::string::npos, s.c_str()); };
  uint32_t told = 0;

  // OpenAI was named; a Mistral key is added, for voice.
  AbilityView v = after(with({Who::OpenAI}), {Who::OpenAI, Who::Mistral}, {});
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)abilityRoute(Ability::Search, v).who);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
  hasIt(abilityNotice(v, false, told), "search the web with your Mistral key. A search is counted as $0.03.");
  v.setting = mergeTold(v.setting, told);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));

  // It was included with the Cumulo key; a Mistral key is added.
  const AbilityView included = cumulo(freeList);
  v = after(included, {Who::Cumulo, Who::Mistral}, included.router);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
  isState(AbilityState::Ok, abilityState(Ability::ImageMake, v));
  // An OpenAI key instead: the pictures move too, and the notice names both.
  v = after(included, {Who::Cumulo, Who::OpenAI}, included.router);
  isState(AbilityState::NotTold, abilityState(Ability::ImageMake, v));
  hasIt(abilityNotice(v, false, told), "search the web and make pictures with your OpenAI key. A search costs about $0.01. A picture costs about $0.013, $0.053 in high quality.");

  // Two credits were named; a Z.ai key is added, then a Tavily key.
  v = after(cumulo(), {Who::Cumulo, Who::Zai}, listOf(kList));
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
  hasIt(abilityNotice(v, false, told), "with your Z.ai key. A search costs about $0.01.");
  v.keyed = v.open = bits({Who::Cumulo, Who::Tavily});
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
  hasIt(abilityNotice(v, false, told), "with your Tavily key. A search takes 1 credit of your Tavily plan.");
  v.setting = mergeTold(v.setting, told);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));

  // The assistant chooses Mistral, which nobody named.
  v = after(with({Who::OpenAI}), {Who::OpenAI, Who::Mistral, Who::Tavily}, {});
  v.setting = withBy(withTold(v.setting, Ability::Search, Who::Tavily, true), Ability::Search, Who::Mistral);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
}

// Who searched before v6.5.0 and was never told anything is asked nothing, in any order and at any fallback.
void test_a_person_who_was_never_told_keeps_the_old_searches() {
  AbilityView v = with({Who::OpenAI, Who::Mistral, Who::Zai, Who::Tavily});
  uint32_t told = 0;
  for (uint8_t open : {v.keyed, uint8_t(v.keyed & ~whoBit(Who::Tavily)), whoBit(Who::Zai)}) {
    v.open = open;
    isState(AbilityState::Ok, abilityState(Ability::Search, v));
    isText("", abilityNotice(v, false, told));
  }
  v.setting = withBy(0, Ability::Search, Who::Zai);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
  v.setting = 0;
  v.open = bits({Who::Mistral, Who::Zai});
  TEST_ASSERT_EQUAL_INT((int)Who::Zai, (int)abilityRoute(Ability::Search, v, 1).who);
}

// A device's own voice is no news, whoever was named on the page: it is never closed until a notice. An instance's is.
void test_the_voice_of_a_device_waits_for_no_notice() {
  AbilityView v = with({Who::OpenAI, Who::Mistral});
  v.voiceInProv = v.voiceOutProv = "openai";
  for (Ability a : {Ability::VoiceIn, Ability::VoiceOut}) {
    v.setting = withTold(0, a, Who::Mistral, true);
    isState(AbilityState::Ok, abilityState(a, v));
    isState(AbilityState::NotTold, abilityState(a, v, true));
  }
}

// Once a payer was named, the walk after a failed search goes to a named one only.
void test_a_fallback_never_pays_with_a_key_that_was_not_named() {
  AbilityView v = with({Who::OpenAI, Who::Mistral, Who::Zai});
  v.setting = withTold(withTold(0, Ability::Search, Who::OpenAI, true), Ability::Search, Who::Mistral, true);
  isState(AbilityState::Ok, abilityState(Ability::Search, v));
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
  v.setting = withTold(v.setting, Ability::Search, Who::Zai, true);
  TEST_ASSERT_EQUAL_INT((int)Who::Zai, (int)abilityRoute(Ability::Search, v, 1).who);
}

// Whatever the keys do, a notice that was taken is never repeated: over every pair of key sets, with parks between.
void test_no_notice_comes_twice() {
  const RouterAbilities lists[] = {{}, listOf(kList), listOf(replaced(kList, R"("charged":true)", R"("charged":false)"))};
  for (bool hosted : {false, true})
    for (const RouterAbilities& list : lists)
      for (unsigned first = 0; first < 64; ++first)
        for (unsigned second = 0; second < 64; ++second) {
          std::vector<std::string> sent;
          uint32_t setting = 0;
          for (unsigned keys : {first, second, first, second}) {
            AbilityView v;
            v.keyed = v.open = uint8_t(keys << 1);
            v.router = list;
            v.setting = setting;
            uint32_t told = 0;
            const std::string text = abilityNotice(v, hosted, told);
            TEST_ASSERT_EQUAL(text.empty(), told == 0);
            if (text.empty()) continue;
            TEST_ASSERT_TRUE_MESSAGE(std::find(sent.begin(), sent.end(), text) == sent.end(), text.c_str());
            sent.push_back(text);
            setting = mergeTold(setting, told);
            v.setting = setting;
            isText("", abilityNotice(v, hosted, told));
          }
        }
}

// A switch or a choice on the page stands beside the price: told, where there was one to see.
void test_a_change_on_the_page_is_told_only_beside_a_price() {
  AbilityView none = with({Who::Cumulo});   // no list yet: the card names no price
  TEST_ASSERT_EQUAL_HEX32(0, withPageTold(0, Ability::ImageMake, none));
  none.router = listOf(kList);
  isState(AbilityState::NotTold, abilityState(Ability::ImageMake, none));
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::ImageMake, Who::Cumulo, true), withPageTold(0, Ability::ImageMake, none));
  const AbilityView unpriced = cumulo(R"({"v":1,"abilities":[{"id":"web_search","open":true,"via":[
    {"upstream":"openai","path":"/v1/responses","model":"gpt-6-luna","cap":2}]}]})");
  TEST_ASSERT_EQUAL_HEX32(0, withPageTold(0, Ability::Search, unpriced));
  AbilityView two = with({Who::OpenAI, Who::Cumulo});   // the payer after the change, not the one before it
  two.router = listOf(kList);
  const uint32_t by = withBy(withTold(0, Ability::Search, Who::OpenAI, true), Ability::Search, Who::Cumulo);
  TEST_ASSERT_EQUAL_HEX32(withTold(by, Ability::Search, Who::Cumulo, true), withPageTold(by, Ability::Search, two));
}

void test_the_notice_for_an_own_key() {
  uint32_t told = 0;
  isText("Your assistant can now search the web with your OpenAI key. A search costs about $0.01. It's used only when "
         "needed. To turn it off, open Abilities on the device's web page.",
         abilityNotice(with({Who::OpenAI}), false, told));
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::Search, Who::OpenAI, true), told);
}

void test_the_notice_names_each_payer_where_they_differ() {
  AbilityView v = with({Who::Anthropic, Who::Cumulo});
  v.router = listOf(kList);
  uint32_t told = 0;
  isText("Your assistant can now search the web with your Anthropic key and make pictures with your Cumulo key. A search "
         "costs about $0.01. A picture costs about 2 credits, 8 at most. They're used only when needed. To turn them off, "
         "open Abilities on the device's web page.",
         abilityNotice(v, false, told));
}

void test_the_notice_of_a_hosted_instance_names_voice_too() {
  AbilityView v = cumulo();
  v.voiceOutOn = false;   // hosted: off until the owner turns it on
  uint32_t told = 0;
  isText("Your assistant can now search the web, make pictures and listen to voice notes (1 credit a minute or less) with "
         "your Cumulo key. A search costs about 2 credits, 5 at most. A picture costs about 2, 8 at most. They're used only "
         "when needed. To turn them off, open Abilities on your Nimbus page.",
         abilityNotice(v, true, told));
  for (Ability a : {Ability::Search, Ability::ImageMake, Ability::VoiceIn}) TEST_ASSERT_TRUE(abilityTold(told, a));
  TEST_ASSERT_FALSE(abilityTold(told, Ability::VoiceOut));
  v.setting = told;
  isState(AbilityState::Ok, abilityState(Ability::VoiceIn, v, true));
  v.voiceOutOn = true;   // turned on later: a new cost, a word of its own
  isState(AbilityState::NotTold, abilityState(Ability::VoiceOut, v, true));
  isText("Your assistant can now answer with voice notes (about 3 credits a minute) with your Cumulo key. It's used only "
         "when needed. To turn it off, open Abilities on your Nimbus page.",
         abilityNotice(v, true, told));
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::VoiceOut, Who::Cumulo, true), told);
}

void test_what_is_included_names_no_price() {
  AbilityView v = cumulo(replaced(kList, R"("charged":true)", R"("charged":false)"));
  TEST_ASSERT_FALSE(routerCharges(v.router));
  uint32_t told = 0;
  isText("Your assistant can now search the web, make pictures and listen to voice notes. This is included with your Cumulo "
         "key. They're used only when needed. To turn them off, open Abilities on your Nimbus page.",
         (v.voiceOutOn = false, abilityNotice(v, true, told)));
  TEST_ASSERT_TRUE(routerCharges(RouterAbilities()));
  AbilityView mixed = v;   // two payers: what each costs
  mixed.keyed = mixed.open = bits({Who::Anthropic, Who::Cumulo});
  isText("Your assistant can now search the web with your Anthropic key and make pictures with your Cumulo key. A search "
         "costs about $0.01. A picture is included with your Cumulo key. They're used only when needed. To turn them off, "
         "open Abilities on the device's web page.",
         abilityNotice(mixed, false, told));
}

// A device made pictures with an own OpenAI key before v6.5.0; a hosted instance never made any, so there it is told first.
void test_a_picture_with_the_own_openai_key_is_new_on_a_hosted_instance_only() {
  const AbilityView v = with({Who::OpenAI});
  AbilityView told = v;
  told.setting = withTold(withTold(0, Ability::Search, Who::OpenAI, true), Ability::VoiceIn, Who::OpenAI, true);
  isState(AbilityState::Ok, abilityState(Ability::ImageMake, told));
  isState(AbilityState::NotTold, abilityState(Ability::ImageMake, told, true));
  uint32_t now = 0;
  isText("", abilityNotice(told, false, now));
  told.voiceOutOn = false;
  const std::string said = abilityNotice(told, true, now);
  TEST_ASSERT_TRUE_MESSAGE(said.find("make pictures with your OpenAI key. A picture costs about $") != std::string::npos, said.c_str());
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::ImageMake, Who::OpenAI, true), now);
}

// A route without a price is not opened by a message that names none.
void test_nothing_is_told_without_its_price() {
  const AbilityView v = cumulo(R"({"v":1,"abilities":[{"id":"web_search","open":true,"via":[
    {"upstream":"openai","path":"/v1/responses","model":"gpt-6-luna","cap":2}]}]})");
  uint32_t told = 0;
  isText("", abilityNotice(v, false, told));
  TEST_ASSERT_EQUAL_HEX32(0, told);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
}

// One word for pictures and search would let the search after a removed Tavily key start to cost untold.
void test_pictures_told_then_the_tavily_key_goes_search_is_still_told_first() {
  AbilityView v = with({Who::Tavily, Who::Cumulo});
  v.router = listOf(kList);
  uint32_t told = 0;
  const std::string first = abilityNotice(v, false, told);
  TEST_ASSERT_TRUE(first.find("make pictures") != std::string::npos);
  TEST_ASSERT_TRUE(first.find("search") == std::string::npos);
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::ImageMake, Who::Cumulo, true), told);
  v.setting = told;
  v.keyed = v.open = whoBit(Who::Cumulo);
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
  TEST_ASSERT_TRUE(abilityNotice(v, false, told).find("search the web") != std::string::npos);
  TEST_ASSERT_EQUAL_HEX32(withTold(0, Ability::Search, Who::Cumulo, true), told);
}

// ---- the page's body -----------------------------------------------------------------------------------------------

namespace {
struct Page {
  ArduinoJson::JsonDocument d;
  explicit Page(const AbilityView& v, bool hosted = false) {
    const std::string body = abilitiesJson(v, hosted);
    TEST_ASSERT_TRUE_MESSAGE(body.size() < 3072, std::to_string(body.size()).c_str());
    TEST_ASSERT_FALSE(deserializeJson(d, body));
  }
  ArduinoJson::JsonObjectConst card(const char* id) const {
    for (ArduinoJson::JsonObjectConst o : d["abilities"].as<ArduinoJson::JsonArrayConst>())
      if (!std::strcmp(o["id"] | "", id)) return o;
    TEST_FAIL_MESSAGE(id);
    return {};
  }
};
void isPrice(const char* want, const AbilityView& v, const char* id, bool hosted = false) {
  TEST_ASSERT_EQUAL_STRING(want, Page(v, hosted).card(id)["price"] | "(none)");
}
}  // namespace

void test_the_page_gets_the_cards_in_order() {
  const Page p(toldAll(cumulo()));
  TEST_ASSERT_EQUAL_INT(1, p.d["v"].as<int>());
  const char* const ids[] = {"search", "image", "voice_in", "voice_out", "photos", "memory"};
  size_t i = 0;
  for (ArduinoJson::JsonObjectConst o : p.d["abilities"].as<ArduinoJson::JsonArrayConst>())
    TEST_ASSERT_EQUAL_STRING(ids[i++], o["id"] | "");
  TEST_ASSERT_EQUAL_size_t(6, i);
  const auto s = p.card("search");
  TEST_ASSERT_TRUE(s["on"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("searchOn", s["onField"] | "");
  TEST_ASSERT_EQUAL_STRING("auto", s["by"] | "");
  TEST_ASSERT_EQUAL_STRING("searchBy", s["byField"] | "");
  TEST_ASSERT_EQUAL_STRING("cumulo", s["now"] | "");
  TEST_ASSERT_EQUAL_STRING("ok", s["state"] | "");
  TEST_ASSERT_EQUAL_STRING("About 2 credits a search, 5 at most", s["price"] | "");
  TEST_ASSERT_EQUAL_size_t(6, s["choices"].size());
  TEST_ASSERT_EQUAL_STRING("cumulo", s["choices"][0]["id"] | "");
  TEST_ASSERT_TRUE(s["choices"][0]["ok"].as<bool>());
  TEST_ASSERT_FALSE(s["choices"][1]["ok"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("ttsOn", p.card("voice_out")["onField"] | "");
  TEST_ASSERT_EQUAL_STRING("ttsProv", p.card("voice_out")["byField"] | "");
  TEST_ASSERT_EQUAL_STRING("voiceInOn", p.card("voice_in")["onField"] | "");
  TEST_ASSERT_EQUAL_STRING("sttProv", p.card("voice_in")["byField"] | "");
  TEST_ASSERT_EQUAL_STRING("mistral", p.card("voice_in")["by"] | "");   // the shipped default, as stored
  for (const char* id : {"photos", "memory"}) {
    TEST_ASSERT_TRUE(p.card(id)["onField"].isNull());
    TEST_ASSERT_TRUE(p.card(id)["byField"].isNull());
    TEST_ASSERT_TRUE(p.card(id)["choices"].isNull());
  }
}

void test_the_page_names_every_state() {
  AbilityView v = cumulo();
  TEST_ASSERT_EQUAL_STRING("not_told", Page(v).card("search")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("", Page(v).card("search")["now"] | "(none)");
  v.setting = withOn(0, Ability::Search, false);
  TEST_ASSERT_EQUAL_STRING("off", Page(v).card("search")["state"] | "");
  TEST_ASSERT_FALSE(Page(v).card("search")["on"].as<bool>());
  TEST_ASSERT_EQUAL_STRING("no_key", Page(AbilityView()).card("image")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("not_offered", Page(with({Who::Cumulo})).card("image")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("", Page(with({Who::Cumulo})).card("image")["now"] | "(none)");
  v = with({Who::Tavily, Who::Cumulo});
  v.open = whoBit(Who::Cumulo);
  TEST_ASSERT_EQUAL_STRING("paused", Page(v).card("search")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("tavily", Page(v).card("search")["now"] | "");
}

// What the page cannot know from the state alone comes as a sentence beside it (review 2, rows-words 4 and 5).
void test_the_page_says_why_in_a_sentence() {
  AbilityView v = with({Who::Cumulo});
  v.unread = true;   // no answer for Cumulo's list came yet: nobody knows what it offers
  const std::string unread = "Couldn't read Cumulo's list of abilities yet. Press Verify under AI.";
  for (const char* id : {"search", "image"}) {
    TEST_ASSERT_EQUAL_STRING("not_read", Page(v).card(id)["state"] | "");
    isText(unread, Page(v).card(id)["why"] | "");
  }
  TEST_ASSERT_EQUAL_STRING("ok", Page(v).card("voice_in")["state"] | "");   // as before v6.5.0, list or none
  isText(unread, abilityPickRefusal(Ability::Search, v, Who::Cumulo));
  isText(unread, abilityPickRefusal(Ability::ImageMake, v, Who::Cumulo));
  JsonDocument page;   // a hosted instance's page has the same button
  TEST_ASSERT_FALSE(deserializeJson(page, abilitiesJson(v, /*hosted=*/true)));
  isText(unread, page["abilities"][0]["why"] | "");
  v.router = listOf(kList);   // a list: what it says counts
  TEST_ASSERT_EQUAL_STRING("not_told", Page(v).card("search")["state"] | "");

  AbilityView own = with({Who::OpenAI});
  own.router = listOf(kList);
  own.voiceInProv = own.voiceOutProv = "openai";
  own.ended = whoBit(Who::OpenAI);   // its provider has no voice any more
  isState(AbilityState::Ended, abilityState(Ability::VoiceOut, own));
  isState(AbilityState::Ended, abilityState(Ability::VoiceOut, own, true));
  TEST_ASSERT_FALSE_MESSAGE(abilityRoute(Ability::VoiceOut, own).known, "nobody is asked for it again");
  TEST_ASSERT_EQUAL_STRING("ended", Page(own).card("voice_out")["state"] | "");
  isText("OpenAI's voice is no longer offered. Choose another one under Abilities.", Page(own).card("voice_out")["why"] | "");
  TEST_ASSERT_EQUAL_STRING("", Page(own).card("voice_out")["now"] | "(none)");
  isState(AbilityState::Ok, abilityState(Ability::VoiceIn, own));   // listening is another service
  own.keyed = own.open = bits({Who::OpenAI, Who::Mistral});   // another key's speaks instead, and the page says why
  own.setting = withPageTold(0, Ability::VoiceOut, own);   // he saved that card, which shows who speaks and the price
  TEST_ASSERT_EQUAL_STRING("ok", Page(own).card("voice_out")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("mistral", Page(own).card("voice_out")["now"] | "");
  TEST_ASSERT_EQUAL_STRING("mistral", Page(own).card("voice_out")["voices"] | "");
  isText("OpenAI's voice is no longer offered. Mistral speaks now.", Page(own).card("voice_out")["why"] | "");
  own.keyed = own.open = bits({Who::OpenAI, Who::Cumulo});
  own.voiceOutProv = "cumulo";
  isState(AbilityState::Ok, abilityState(Ability::VoiceOut, own));
  own.voiceOutOn = false;
  isState(AbilityState::Off, abilityState(Ability::VoiceOut, own));
  for (const char* id : {"search", "image", "voice_in", "voice_out"}) TEST_ASSERT_TRUE(Page(cumulo()).card(id)["why"].isNull());
}

// Ruling 712: OpenAI's voices end, and the same Cumulo key then speaks with Mistral's. The page lists the voices of the
// one the card names; an ability that nobody does names nobody.
void test_the_page_is_told_whose_voices_there_are() {
  const char* row = R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[{"upstream":"%s","path":"/v1/audio/speech","model":"m"}]}]})";
  const auto voices = [](const AbilityView& v, bool hosted) { return std::string(Page(v, hosted).card("voice_out")["voices"] | "(none)"); };
  for (bool hosted : {false, true}) {
    for (const char* who : {"openai", "mistral"}) {
      AbilityView v = cumulo(replaced(row, "%s", who));
      TEST_ASSERT_EQUAL_STRING(who, voices(v, hosted).c_str());
      v.voiceOutOn = false;   // chosen while it is off
      TEST_ASSERT_EQUAL_STRING(who, voices(v, hosted).c_str());
      v.router = RouterAbilities();   // no list yet: the voice of every release before
      TEST_ASSERT_EQUAL_STRING("openai", voices(v, hosted).c_str());
    }
    AbilityView own = with({Who::OpenAI, Who::Mistral});
    own.voiceOutProv = "openai";
    TEST_ASSERT_EQUAL_STRING("openai", voices(own, hosted).c_str());
    own.voiceOutProv = "mistral";
    TEST_ASSERT_EQUAL_STRING("mistral", voices(own, hosted).c_str());
    TEST_ASSERT_EQUAL_STRING("(none)", voices(with({Who::Anthropic}), hosted).c_str());
    TEST_ASSERT_TRUE(Page(cumulo(), hosted).card("voice_in")["voices"].isNull());
  }
}

void test_the_page_names_the_price_of_who_would_do_it() {
  isPrice("About 2 credits a picture, 8 at most", cumulo(), "image");
  isPrice("1 credit a minute or less", cumulo(), "voice_in");
  isPrice("About 3 credits a minute", cumulo(), "voice_out");
  isPrice("About $0.01 a search", with({Who::OpenAI}), "search");
  isPrice("About $0.013 a picture, $0.053 in high quality", with({Who::OpenAI}), "image");
  isPrice("About $0.005 a minute", with({Who::OpenAI}), "voice_in");
  isPrice("About $0.08 a minute", with({Who::OpenAI}), "voice_out");
  isPrice("About $0.016 a minute", with({Who::Mistral}), "voice_out");
  isPrice("Counted as $0.03 a search", with({Who::Mistral}), "search");
  isPrice("1 credit of your Tavily plan a search", with({Who::Tavily}), "search");
  isPrice("Included with your Cumulo key", cumulo(replaced(kList, R"("charged":true)", R"("charged":false)")), "image");
  isPrice("", AbilityView(), "search");
}

void test_a_choice_can_be_picked_only_when_it_would_work() {
  const Page none(with({Who::Cumulo}));   // no list: its search cannot be picked, its voice can
  TEST_ASSERT_FALSE(none.card("search")["choices"][0]["ok"].as<bool>());
  TEST_ASSERT_TRUE(none.card("voice_in")["choices"][0]["ok"].as<bool>());
  TEST_ASSERT_EQUAL_size_t(2, none.card("image")["choices"].size());
}

// What the page greys out the assistant cannot choose either, and reads why.
void test_a_refused_choice_says_what_is_missing() {
  const AbilityView bare = with({Who::Cumulo});
  isText("Cumulo doesn't offer web search for this key yet.", abilityPickRefusal(Ability::Search, bare, Who::Cumulo));
  isText("Cumulo doesn't offer pictures for this key yet.", abilityPickRefusal(Ability::ImageMake, bare, Who::Cumulo));
  isText("", abilityPickRefusal(Ability::VoiceIn, bare, Who::Cumulo));   // without a list, as before
  const AbilityView silent = cumulo(R"({"v":1,"abilities":[]})");
  isText("Cumulo doesn't offer listening for this key yet.", abilityPickRefusal(Ability::VoiceIn, silent, Who::Cumulo));
  isText("Cumulo doesn't offer voice replies for this key yet.", abilityPickRefusal(Ability::VoiceOut, silent, Who::Cumulo));
  isText(abilityKeyRefusal(Who::OpenAI), abilityPickRefusal(Ability::Search, bare, Who::OpenAI));
  isText("", abilityPickRefusal(Ability::Search, cumulo(), Who::Cumulo));
  isText("", abilityPickRefusal(Ability::Search, AbilityView(), Who::Auto));
  // The tools say the same, as one line of a result.
  namespace tr = agent::plain::texts::tool_results;
  isText(std::string(tr::kSearchNotOffered) + ".", abilityPickRefusal(Ability::Search, bare, Who::Cumulo));
  isText(std::string(tr::kImageNotOffered) + ".", abilityPickRefusal(Ability::ImageMake, bare, Who::Cumulo));
}

// ---- the words for a place -----------------------------------------------------------------------------------------

void test_the_place_words() {
  TEST_ASSERT_EQUAL_STRING("the device's web page", thePage());
  TEST_ASSERT_EQUAL_STRING("Check the device's Wi-Fi.", checkNet());
  setPlace(Place::Instance);
  TEST_ASSERT_EQUAL_STRING("your Nimbus page", thePage());
  TEST_ASSERT_EQUAL_STRING("Try again in a minute.", checkNet());
  TEST_ASSERT_EQUAL_STRING("the device's web page", thePage(Place::Device));
}

// The owner's monthly limit on a provider's tokens or calls (the caller asks the ledger): searches and pictures wait,
// voice goes on as it always did, and only the three old searches move to the next one that is open.
static void test_a_reached_limit_holds_searches_and_pictures_and_not_voice() {
  AbilityView v;
  v.keyed = v.open = whoBit(Who::OpenAI) | whoBit(Who::Anthropic);
  v.voiceInProv = v.voiceOutProv = "openai";
  v.setting = withTold(0, Ability::Search, Who::OpenAI, true);
  v.over = whoBit(Who::OpenAI);
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Paused, (int)abilityState(Ability::Search, v));
  TEST_ASSERT_EQUAL_INT_MESSAGE((int)Who::OpenAI, (int)abilityRoute(Ability::Search, v).who, "no other key pays");
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Paused, (int)abilityState(Ability::ImageMake, v));
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)abilityState(Ability::VoiceIn, v));
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)abilityState(Ability::VoiceOut, v));
  v.over = 0;
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)abilityState(Ability::Search, v));
  v.keyed = v.open = whoBit(Who::Tavily) | whoBit(Who::Mistral) | whoBit(Who::Zai);
  v.over = whoBit(Who::Tavily) | whoBit(Who::Mistral);
  TEST_ASSERT_EQUAL_INT((int)Who::Zai, (int)abilityRoute(Ability::Search, v).who);
}

// A key its provider refused (lane E2-CURF): on "Automatic" another one that can do it does it. What was chosen by hand stays.
namespace {
const Ability kFour[] = {Ability::Search, Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut};
Who doer(Ability a, const AbilityView& v) { return abilityRoute(a, v).who; }
void isWho(Who want, Ability a, const AbilityView& v) { TEST_ASSERT_EQUAL_INT_MESSAGE((int)want, (int)doer(a, v), whoSlug(doer(a, v))); }
AbilityView beside(std::initializer_list<Who> keys) {   // these keys and Cumulo's, which offers everything
  AbilityView v = cumulo();
  v.keyed = v.open = bits(keys) | whoBit(Who::Cumulo);
  return v;
}
}  // namespace

void test_a_refused_key_takes_nothing_from_one_that_works() {
  const AbilityView before = beside({Who::Mistral});
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Mistral, a, before);
  AbilityView v = before;
  v.refused = whoBit(Who::Mistral);
  for (bool open : {true, false}) {   // whether its park is due again or not
    if (!open) v.open &= ~whoBit(Who::Mistral);
    for (Ability a : kFour) isWho(Who::Cumulo, a, v);
  }
  for (bool hosted : {false, true}) {
    const AbilityView told = toldAll(v);
    for (Ability a : kFour) isState(AbilityState::Ok, abilityState(a, told, hosted));
    const Page p(told, hosted);
    for (const char* id : {"search", "image", "voice_in", "voice_out"}) {
      TEST_ASSERT_EQUAL_STRING("cumulo", p.card(id)["now"] | "");
      TEST_ASSERT_EQUAL_STRING("ok", p.card(id)["state"] | "");
      TEST_ASSERT_TRUE(p.card(id)["why"].isNull());
    }
    for (const char* id : {"voice_in", "voice_out"}) TEST_ASSERT_EQUAL_STRING("cumulo", p.card(id)["by"] | "");   // what its list stands on
  }
  v = before;   // its key works again
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Mistral, a, v);
  TEST_ASSERT_EQUAL_STRING("mistral", Page(v).card("voice_in")["by"] | "");
}

void test_what_was_set_by_hand_stays_and_says_why() {
  AbilityView v = beside({Who::Mistral, Who::OpenAI});
  v.refused = bits({Who::Mistral, Who::OpenAI});
  v.setting = withBy(withBy(0, Ability::Search, Who::Mistral), Ability::ImageMake, Who::OpenAI);
  v.voiceInProv = v.voiceOutProv = "mistral";
  v = toldAll(v);
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Mistral, a, v);
  isWho(Who::OpenAI, Ability::ImageMake, v);
  for (bool hosted : {false, true}) {
    const Page p(v, hosted);
    for (const char* id : {"search", "voice_in", "voice_out"}) {
      TEST_ASSERT_EQUAL_STRING("mistral", p.card(id)["by"] | "");
      TEST_ASSERT_EQUAL_STRING("mistral", p.card(id)["now"] | "");
      TEST_ASSERT_EQUAL_STRING("paused", p.card(id)["state"] | "");
      isText("Mistral rejected this key. Replace it under AI.", p.card(id)["why"] | "");
    }
    TEST_ASSERT_EQUAL_STRING("openai", p.card("image")["now"] | "");
    TEST_ASSERT_EQUAL_STRING("paused", p.card("image")["state"] | "");
    isText("OpenAI rejected this key. Replace it under AI.", p.card("image")["why"] | "");
  }
  for (Ability a : kFour) isState(AbilityState::Ok, abilityState(a, v));   // asked all the same: only its answer can say that it works again
}

// Nobody else can do it: who would do it is named, as with a pause.
void test_a_refused_key_stays_where_nobody_else_can_do_it() {
  AbilityView v = with({Who::Mistral});
  v.refused = whoBit(Who::Mistral);
  v = toldAll(v);
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Mistral, a, v);
  for (bool open : {true, false}) {
    if (!open) v.open = 0;
    TEST_ASSERT_EQUAL_STRING("paused", Page(v).card("search")["state"] | "");
    isText("Mistral rejected this key. Replace it under AI.", Page(v).card("search")["why"] | "");
  }
  AbilityView t = with({Who::Tavily});
  t.refused = whoBit(Who::Tavily);
  isText("Tavily rejected this key. Replace it under Abilities.", Page(t).card("search")["why"] | "");
  v.refused = 0;   // a pause with another reason: the page has the words for it
  TEST_ASSERT_TRUE(Page(v).card("search")["why"].isNull());
  v = beside({Who::Mistral});
  v.refused = bits({Who::Mistral, Who::Cumulo});   // both refused: as before
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Mistral, a, v);
  v = beside({Who::Mistral});   // Cumulo's list has no voice, and its search is closed for now
  v.refused = whoBit(Who::Mistral);
  v.router = listOf(replaced(replaced(kList, R"("id":"voice_out")", R"("id":"voice_x")"), R"("id":"web_search","open":true)", R"("id":"web_search","open":false)"));
  isWho(Who::Mistral, Ability::Search, v);
  isWho(Who::Mistral, Ability::VoiceOut, v);
  isWho(Who::Cumulo, Ability::VoiceIn, v);
}

void test_the_order_among_the_keys_that_work_is_the_same() {
  AbilityView v = beside({Who::OpenAI, Who::Anthropic});
  isWho(Who::OpenAI, Ability::Search, v);
  v.refused = whoBit(Who::OpenAI);
  isWho(Who::Anthropic, Ability::Search, v);
  for (Ability a : {Ability::ImageMake, Ability::VoiceIn, Ability::VoiceOut}) isWho(Who::Cumulo, a, v);
  v = beside({Who::Mistral, Who::Zai});   // the searches of every release before: Tavily, Mistral, Z.ai
  v.refused = whoBit(Who::Mistral);
  isWho(Who::Zai, Ability::Search, v);
  TEST_ASSERT_FALSE(abilityRoute(Ability::Search, v, 1).known);
  v = beside({Who::Tavily, Who::Mistral});
  v.refused = whoBit(Who::Tavily);
  isWho(Who::Mistral, Ability::Search, v);
  v.refused = whoBit(Who::Mistral);
  isWho(Who::Tavily, Ability::Search, v);
  v.over = whoBit(Who::Tavily);   // its calls are used up, which is no refused key: no new bill (B7)
  isWho(Who::Tavily, Ability::Search, v);
  isState(AbilityState::Paused, abilityState(Ability::Search, v));
  v.over = 0;
  v.refused = bits({Who::Tavily, Who::Mistral});
  isWho(Who::Cumulo, Ability::Search, v);
  v = beside({Who::OpenAI, Who::Mistral});   // stored "cumulo", whose key was refused: by hand
  v.voiceInProv = "cumulo";
  v.refused = whoBit(Who::Cumulo);
  isWho(Who::Cumulo, Ability::VoiceIn, v);
  v.voiceOutProv = "openai";   // an own voice that has ended and the next key refused: the one that is left speaks
  v.ended = whoBit(Who::OpenAI);
  v.refused = whoBit(Who::Mistral);
  isWho(Who::Cumulo, Ability::VoiceOut, v);
}

// He did not choose who pays from now on, so he reads the price first; on a device his voices too, which wait for no notice else.
void test_who_takes_over_from_a_refused_key_is_told_with_the_price() {
  for (bool hosted : {false, true}) {
    AbilityView v = toldAll(beside({Who::Mistral}));
    v.refused = whoBit(Who::Mistral);
    v.setting = withOn(v.setting, Ability::ImageMake, false);
    for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isState(AbilityState::NotTold, abilityState(a, v, hosted));
    uint32_t told = 0;
    const std::string said = abilityNotice(v, hosted, told);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)said.find("Your assistant can now search the web, listen to voice notes (1 credit a minute or less) and answer with voice notes (about 3 credits a minute) with your Cumulo key. A search costs about 2 credits, 5 at most."), said.c_str());
    v.setting = mergeTold(v.setting, told);
    isText("", abilityNotice(v, hosted, told));
    for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isState(AbilityState::Ok, abilityState(a, v, hosted));
    v.refused = 0;   // and back: nobody new
    isText("", abilityNotice(v, hosted, told));
    for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isState(AbilityState::Ok, abilityState(a, v, hosted));
  }
}

// The search of before v6.5.0 was never told of, and needs no word when its key works again; a payer who was still to be told
// of when his key was refused is told of then.
void test_who_comes_back_is_not_told_of_as_new() {
  for (bool hosted : {false, true}) {
    AbilityView v = beside({Who::Mistral});
    v.setting = withOn(withOn(0, Ability::ImageMake, false), Ability::VoiceIn, false);
    v.voiceOutOn = false;
    isState(AbilityState::Ok, abilityState(Ability::Search, v, hosted));
    v.refused = whoBit(Who::Mistral);
    uint32_t told = 0;
    TEST_ASSERT_FALSE(abilityNotice(v, hosted, told).empty());
    v.setting = mergeTold(v.setting, told);
    v.refused = 0;
    isState(AbilityState::Ok, abilityState(Ability::Search, v, hosted));
    isText("", abilityNotice(v, hosted, told));
  }
  AbilityView v = beside({Who::OpenAI});   // OpenAI's search is new, and was not told of yet
  v.refused = whoBit(Who::OpenAI);
  uint32_t told = 0;
  (void)abilityNotice(v, false, told);
  v.setting = mergeTold(v.setting, told);
  v.refused = 0;
  isState(AbilityState::NotTold, abilityState(Ability::Search, v));
}

void test_memory_and_photos_say_that_their_key_was_refused() {
  AbilityView v = beside({Who::Mistral});
  v.memoryProv = v.chatProv = "mistral";
  TEST_ASSERT_EQUAL_STRING("ok", Page(v).card("memory")["state"] | "");
  v.refused = whoBit(Who::Mistral);
  for (const char* id : {"memory", "photos"}) {
    TEST_ASSERT_EQUAL_STRING("paused", Page(v).card(id)["state"] | "");
    TEST_ASSERT_EQUAL_STRING("mistral", Page(v).card(id)["now"] | "");
  }
  v.memoryProv = "cumulo";
  TEST_ASSERT_EQUAL_STRING("ok", Page(v).card("memory")["state"] | "");
  TEST_ASSERT_EQUAL_STRING("cumulo", Page(v).card("memory")["now"] | "");
}

static void test_a_row_says_whether_the_wallet_pays() {
  AbilityView v;
  v.keyed = v.open = whoBit(Who::Cumulo);
  TEST_ASSERT_TRUE_MESSAGE(abilityRoute(Ability::VoiceIn, v).charged, "no list: nobody said that it is free");
  for (const bool charged : {true, false}) {
    const std::string list = std::string(R"({"v":1,"charged":)") + (charged ? "true" : "false") +
        R"(,"abilities":[{"id":"image","open":true,"via":[{"upstream":"openai","path":"/v1/images/generations","model":"m","credits":2}]}]})";
    TEST_ASSERT_TRUE(parseRouterAbilities(list, v.router));
    TEST_ASSERT_EQUAL(charged, abilityRoute(Ability::ImageMake, v).charged);
  }
  v.keyed = v.open = whoBit(Who::OpenAI);
  TEST_ASSERT_FALSE(abilityRoute(Ability::ImageMake, v).charged);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_stored_numbers_are_frozen);
  RUN_TEST(test_a_write_changes_its_own_bits_only);
  RUN_TEST(test_a_merge_takes_the_told_parts_of_the_named_abilities_only);
  RUN_TEST(test_a_number_this_version_does_not_know_reads_as_automatic);
  RUN_TEST(test_the_wire_words);
  RUN_TEST(test_the_three_old_searches_keep_their_order_and_their_fallback);
  RUN_TEST(test_an_empty_tavily_budget_never_moves_to_a_new_bill);
  RUN_TEST(test_a_mistral_key_beside_an_openai_key_searches_as_before);
  RUN_TEST(test_a_new_search_is_chosen_by_key_in_one_order);
  RUN_TEST(test_a_parked_key_pauses_the_search_and_moves_nothing);
  RUN_TEST(test_a_reached_limit_holds_searches_and_pictures_and_not_voice);
  RUN_TEST(test_a_row_says_whether_the_wallet_pays);
  RUN_TEST(test_a_cumulo_only_search_goes_over_the_router_with_its_cap);
  RUN_TEST(test_without_cumulos_list_its_search_and_pictures_are_closed);
  RUN_TEST(test_a_refused_route_stays_closed_until_the_next_list);
  RUN_TEST(test_a_chosen_provider_is_used_alone_and_without_its_key_automatic_applies);
  RUN_TEST(test_pictures_an_openai_key_first_then_cumulo);
  RUN_TEST(test_voice_is_who_it_was_and_cumulos_row_comes_from_the_list);
  RUN_TEST(test_an_own_openai_key_speaks_over_the_chat_address);
  RUN_TEST(test_an_ended_voice_passes_to_the_next_key_once_that_is_told);
  RUN_TEST(test_a_list_without_the_voice_has_none_and_a_mistral_row_speaks_mistrals_form);
  RUN_TEST(test_a_row_without_a_voice_has_its_providers_own);
  RUN_TEST(test_switched_off_comes_before_everything);
  RUN_TEST(test_photos_memory_and_chat_only_say_who_it_is);
  RUN_TEST(test_only_a_model_or_path_that_is_not_there_goes_to_the_next_row);
  RUN_TEST(test_a_voice_name_stays_with_its_provider);
  RUN_TEST(test_a_voice_that_would_not_be_heard_is_refused_with_the_reason);
  RUN_TEST(test_a_refusal_is_read_for_its_word);
  RUN_TEST(test_the_walk_goes_on_only_where_a_row_is_not_there);
  RUN_TEST(test_a_list_that_cannot_be_read_is_no_list);
  RUN_TEST(test_what_this_version_does_not_know_is_skipped);
  RUN_TEST(test_the_cap_of_a_row_is_held_to_five);
  RUN_TEST(test_an_ability_cumulo_closed_for_now_is_paused);
  RUN_TEST(test_a_list_that_can_change_any_day_is_asked_for_again_soon);
  RUN_TEST(test_the_notice_names_what_opens_who_pays_and_the_most_it_costs);
  RUN_TEST(test_another_payer_or_a_first_charge_is_told_again);
  RUN_TEST(test_a_payer_who_was_not_named_is_told_first);
  RUN_TEST(test_a_person_who_was_never_told_keeps_the_old_searches);
  RUN_TEST(test_the_voice_of_a_device_waits_for_no_notice);
  RUN_TEST(test_a_fallback_never_pays_with_a_key_that_was_not_named);
  RUN_TEST(test_no_notice_comes_twice);
  RUN_TEST(test_a_change_on_the_page_is_told_only_beside_a_price);
  RUN_TEST(test_the_notice_for_an_own_key);
  RUN_TEST(test_the_notice_names_each_payer_where_they_differ);
  RUN_TEST(test_the_notice_of_a_hosted_instance_names_voice_too);
  RUN_TEST(test_a_picture_with_the_own_openai_key_is_new_on_a_hosted_instance_only);
  RUN_TEST(test_what_is_included_names_no_price);
  RUN_TEST(test_nothing_is_told_without_its_price);
  RUN_TEST(test_pictures_told_then_the_tavily_key_goes_search_is_still_told_first);
  RUN_TEST(test_the_page_gets_the_cards_in_order);
  RUN_TEST(test_the_page_names_every_state);
  RUN_TEST(test_the_page_says_why_in_a_sentence);
  RUN_TEST(test_the_page_is_told_whose_voices_there_are);
  RUN_TEST(test_the_page_names_the_price_of_who_would_do_it);
  RUN_TEST(test_a_choice_can_be_picked_only_when_it_would_work);
  RUN_TEST(test_a_refused_choice_says_what_is_missing);
  RUN_TEST(test_the_place_words);
  RUN_TEST(test_a_refused_key_takes_nothing_from_one_that_works);
  RUN_TEST(test_what_was_set_by_hand_stays_and_says_why);
  RUN_TEST(test_a_refused_key_stays_where_nobody_else_can_do_it);
  RUN_TEST(test_the_order_among_the_keys_that_work_is_the_same);
  RUN_TEST(test_who_takes_over_from_a_refused_key_is_told_with_the_price);
  RUN_TEST(test_memory_and_photos_say_that_their_key_was_refused);
  RUN_TEST(test_who_comes_back_is_not_told_of_as_new);
  return UNITY_END();
}
