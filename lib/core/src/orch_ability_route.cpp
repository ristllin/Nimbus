// orch_ability_route - see nimbus/orch/ability_route.h (lane E2-ABL1, design v6.5.0 B4 to B8).
#include "nimbus/orch/ability_route.h"

#include <ArduinoJson.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>

#include "nimbus/orch/file_aids.h"        // detail::join
#include "nimbus/orch/image_gen.h"        // routedImageMicro
#include "nimbus/orch/place_words.h"
#include "nimbus/orch/provider_slots.h"   // findProviderSlot: a provider's label
#include "nimbus/orch/router_refusals.h"  // readRouterAnswer
#include "nimbus/orch/voice_route.h"      // voiceActiveProvider: whose voice, as before v6.5.0

namespace nimbus {
namespace orch {

namespace {

using ArduinoJson::JsonArray;
using ArduinoJson::JsonDocument;
using ArduinoJson::JsonObject;
using ArduinoJson::JsonObjectConst;

constexpr size_t kViaMax = 3;       // rows of one ability kept from Cumulo's list
constexpr size_t kListed = 4;       // the abilities Cumulo's list may name: Search, ImageMake, VoiceIn, VoiceOut
constexpr size_t kModelIdMax = 64;

// ---- the rows of an own key --------------------------------------------------------------------------------------
struct OwnRow {
  Ability ability;
  Who who;
  AbilityWire wire;
  const char* path;
  const char* model;
  const char* extra;
  uint32_t microUsd;   // one search, picture or minute; 0 = not known
  uint8_t cap;
};
// In the order to try within one payer. The search rows of Tavily, Mistral and Z.ai name what already runs there
// (websearch.cpp, mistral.cpp, custom.cpp); Mistral's search price was not found, so the meter's figure stands.
constexpr OwnRow kOwn[] = {
    {Ability::Search, Who::Tavily, AbilityWire::Tavily, "/search", "", "", 0, 0},
    {Ability::Search, Who::Mistral, AbilityWire::MistralConversations, "/v1/conversations", "mistral-medium-latest", "",
     30000, 0},
    {Ability::Search, Who::Zai, AbilityWire::ZaiChat, "/v1/chat/completions", "glm-5.3-flash", "", 10000, 0},
    {Ability::Search, Who::OpenAI, AbilityWire::OpenAiResponses, "/v1/responses", "gpt-6-luna", "", 10000, kSearchCap},
    {Ability::Search, Who::Anthropic, AbilityWire::AnthropicMessages, "/v1/messages", "claude-haiku-5-5", "", 10000,
     kSearchCap},
    {Ability::ImageMake, Who::OpenAI, AbilityWire::OpenAiImages, "/v1/images/generations", "gpt-image-2.5-flare", "medium",
     13200, 0},
    {Ability::ImageMake, Who::OpenAI, AbilityWire::OpenAiImages, "/v1/images/generations", "gpt-image-2.6-flare", "low",
     24720, 0},
    // OpenAI ends gpt-4o-mini-transcribe on 26 February 2027 (lane E2-VOX651): the newer model is asked first.
    {Ability::VoiceIn, Who::OpenAI, AbilityWire::OpenAiTranscribe, "/v1/audio/transcriptions", "gpt-transcribe", "", 4500,
     0},
    {Ability::VoiceIn, Who::OpenAI, AbilityWire::OpenAiTranscribe, "/v1/audio/transcriptions", "gpt-4o-mini-transcribe",
     "", 3000, 0},
    {Ability::VoiceIn, Who::Mistral, AbilityWire::MistralTranscribe, "/v1/audio/transcriptions", "voxtral-mini-latest", "",
     3500, 0},
    // 20 tokens of sound a second at 64 USD per million, and its words.
    {Ability::VoiceOut, Who::OpenAI, AbilityWire::OpenAiChatSpeech, "/v1/chat/completions", "gpt-audio-1.5", "alloy", 80000,
     0},
    {Ability::VoiceOut, Who::Mistral, AbilityWire::MistralSpeech, "/v1/audio/speech", "voxtral-mini-tts-latest",
     "en_paul_neutral", 16000, 0},   // 16 USD per million characters, about 1,000 of them a minute
    // Cumulo's voice while it gave no list: what every release before v6.5.0 asked its router for, which keeps these working
    // by itself.
    {Ability::VoiceIn, Who::Cumulo, AbilityWire::OpenAiTranscribe, "/v1/audio/transcriptions", "gpt-4o-mini-transcribe", "",
     3000, 0},
    {Ability::VoiceOut, Who::Cumulo, AbilityWire::OpenAiSpeech, "/v1/audio/speech", "gpt-4o-mini-tts", "alloy", 15000, 0},
};

// ---- the rows of Cumulo's list -----------------------------------------------------------------------------------
struct KnownVia {   // a (provider, path) pair this version can speak; any other row of the list is skipped
  Ability ability;
  AbilityWire wire;
  const char* upstream;
  const char* path;
};
constexpr KnownVia kVia[] = {
    {Ability::Search, AbilityWire::OpenAiResponses, "openai", "/v1/responses"},
    {Ability::Search, AbilityWire::AnthropicMessages, "anthropic", "/v1/messages"},
    {Ability::ImageMake, AbilityWire::OpenAiImages, "openai", "/v1/images/generations"},
    {Ability::VoiceIn, AbilityWire::OpenAiTranscribe, "openai", "/v1/audio/transcriptions"},
    {Ability::VoiceIn, AbilityWire::MistralTranscribe, "mistral", "/v1/audio/transcriptions"},
    {Ability::VoiceOut, AbilityWire::OpenAiSpeech, "openai", "/v1/audio/speech"},
    {Ability::VoiceOut, AbilityWire::MistralSpeech, "mistral", "/v1/audio/speech"},
};

const char* const kListIds[kListed] = {"web_search", "image", "voice_in", "voice_out"};   // Cumulo's words, by Ability

}  // namespace

struct RouterAbilityRow {
  const KnownVia* via = nullptr;
  std::string model, extra;
  uint32_t microUsd = 0;
  uint16_t credits = 0, creditsMax = 0;
  uint8_t cap = 0;
};
struct RouterAbilityList {
  struct Of {
    bool listed = false;   // the list names the ability
    bool open = false;     // and it can be used now
    uint8_t n = 0;
    RouterAbilityRow via[kViaMax];
  };
  bool charged = true;
  Of of[kListed];
};

namespace {

bool isVoice(Ability a) { return a == Ability::VoiceIn || a == Ability::VoiceOut; }
bool has(uint8_t mask, Who w) { return w != Who::Auto && (mask & whoBit(w)); }
uint8_t openFor(Ability a, const AbilityView& v) {
  return a == Ability::Search || a == Ability::ImageMake ? v.open & ~v.over : v.open;
}

const RouterAbilityList::Of* listedOf(Ability a, const AbilityView& v) {
  return v.router.list && size_t(a) < kListed ? &v.router.list->of[size_t(a)] : nullptr;
}

AbilityRoute fromOwn(const OwnRow& o) {
  AbilityRoute r;
  r.known = true;
  r.who = o.who;
  r.wire = o.wire;
  r.path = o.path;
  r.model = o.model;
  r.extra = o.extra;
  r.unitMicroUsd = o.microUsd;
  r.cap = o.cap;
  return r;
}

AbilityRoute ownRow(Ability a, Who who, uint8_t attempt) {
  for (const OwnRow& o : kOwn)
    if (o.ability == a && o.who == who && attempt-- == 0) return fromOwn(o);
  return AbilityRoute();
}

// What the router takes for it from the wallet is not known here.
AbilityRoute unlistedVoice(Ability a, uint8_t attempt) {
  AbilityRoute r = ownRow(a, Who::Cumulo, attempt);
  if (!r.known) return r;
  r.upstream = "openai";
  r.charged = true;   // nobody said that it is not
  return r;
}

AbilityRoute cumuloRow(Ability a, const AbilityView& v, uint8_t attempt) {
  if (v.router.empty()) return isVoice(a) ? unlistedVoice(a, attempt) : AbilityRoute();
  const RouterAbilityList::Of* of = listedOf(a, v);
  if (!of || !of->open || (v.gone & abilityBit(a)) || attempt >= of->n) return AbilityRoute();
  const RouterAbilityRow& row = of->via[attempt];
  AbilityRoute r;
  r.known = true;
  r.who = Who::Cumulo;
  r.wire = row.via->wire;
  r.upstream = row.via->upstream;
  r.path = row.via->path;
  r.model = row.model;
  r.extra = row.extra;
  r.unitMicroUsd = row.microUsd;
  r.credits = row.credits;
  r.creditsMax = row.creditsMax;
  r.cap = row.cap;
  r.charged = routerCharges(v.router);
  return r;
}

// An own key's voice that is not there any more: nobody is asked for it again. Another key's may speak instead (speaker).
bool voiceEnded(Ability a, const AbilityView& v, Who w) { return a == Ability::VoiceOut && has(v.ended, w); }

AbilityRoute rowOf(Ability a, const AbilityView& v, Who who, uint8_t attempt) {
  if (voiceEnded(a, v, who)) return AbilityRoute();
  return who == Who::Cumulo ? cumuloRow(a, v, attempt) : ownRow(a, who, attempt);
}

// ---- who does it -------------------------------------------------------------------------------------------------
// The providers a choice may name, in the page's order.
constexpr Who kSearchWho[] = {Who::Cumulo, Who::OpenAI, Who::Anthropic, Who::Mistral, Who::Zai, Who::Tavily};
constexpr Who kImageWho[] = {Who::Cumulo, Who::OpenAI};
constexpr Who kVoiceWho[] = {Who::Cumulo, Who::OpenAI, Who::Mistral};
struct Choices {
  const Who* at = nullptr;
  size_t n = 0;
  bool contains(Who w) const {
    for (size_t i = 0; i < n; ++i)
      if (at[i] == w) return true;
    return false;
  }
};
Choices choicesOf(Ability a) {
  if (a == Ability::Search) return {kSearchWho, sizeof(kSearchWho) / sizeof(kSearchWho[0])};
  if (a == Ability::ImageMake) return {kImageWho, sizeof(kImageWho) / sizeof(kImageWho[0])};
  if (isVoice(a)) return {kVoiceWho, sizeof(kVoiceWho) / sizeof(kVoiceWho[0])};
  return {};
}

constexpr uint8_t kOldSearch = whoBit(Who::Tavily) | whoBit(Who::Mistral) | whoBit(Who::Zai);

Who firstKeyed(uint8_t keyed, std::initializer_list<Who> order) {
  for (Who w : order)
    if (has(keyed, w)) return w;
  return Who::Auto;
}

// A stored choice counts while its key is there; without it automatic applies, as voice always did.
Who chosen(Ability a, const AbilityView& v) {
  const Who w = abilityBy(v.setting, a);
  return has(v.keyed, w) ? w : Who::Auto;
}

Who voicePayer(const std::string& stored, uint8_t keyed) {
  const Who w = whoFromSlug(voiceActiveProvider(stored, has(keyed, Who::OpenAI), has(keyed, Who::Mistral), has(keyed, Who::Cumulo)));
  return has(keyed, w) ? w : Who::Auto;
}

// The own key that would speak, had its voice not ended (Auto: it has not). Another key's stands in for it then (speaker);
// that one is told first, as any new payer is (untold).
Who endedOne(Ability a, const AbilityView& v) {
  const Who mine = a == Ability::VoiceOut ? voicePayer(v.voiceOutProv, v.keyed) : Who::Auto;
  return voiceEnded(a, v, mine) ? mine : Who::Auto;
}
Who speaker(const AbilityView& v, uint8_t keyed) {
  const Who w = voicePayer(v.voiceOutProv, keyed & ~v.ended);
  return w != Who::Auto ? w : voicePayer(v.voiceOutProv, keyed);
}

// Who does it by the order of the keys in `keyed` (a voice's stored provider goes first).
Who firstOf(Ability a, const AbilityView& v, uint8_t keyed) {
  switch (a) {
    case Ability::Search:    return firstKeyed(keyed, {Who::OpenAI, Who::Anthropic, Who::Cumulo});
    case Ability::ImageMake: return firstKeyed(keyed, {Who::OpenAI, Who::Cumulo});
    case Ability::VoiceIn:   return voicePayer(v.voiceInProv, keyed);
    case Ability::VoiceOut:  return speaker(v, keyed);
    case Ability::Memory:    return whoFromSlug(v.memoryProv);
    default:                 return whoFromSlug(v.chatProv);   // Photos and Chat: the main AI service
  }
}

// Who takes over from a refused key: the next in that order whose key was not refused and that can do it (Auto: nobody, or
// there is no need). A voice's provider chosen by hand stays; a search's and a picture's never comes here (payerOf).
Who takesOver(Ability a, const AbilityView& v) {
  const Who first = firstOf(a, v, v.keyed);
  const std::string& byHand = a == Ability::VoiceIn ? v.voiceInProv : v.voiceOutProv;
  if (!has(v.refused, first) || (isVoice(a) && byHand == whoSlug(first))) return Who::Auto;
  const Who next = firstOf(a, v, v.keyed & ~v.refused);
  return next != first && rowOf(a, v, next, 0).known ? next : Who::Auto;
}

// Whose key pays (Auto: nobody can). Never by which key is open now, but for the three old searches (oldSearch).
Who payerOf(Ability a, const AbilityView& v) {
  const Who mine = chosen(a, v);
  if (mine != Who::Auto) return mine;
  const Who next = takesOver(a, v);
  return next != Who::Auto ? next : firstOf(a, v, v.keyed);
}

// Those of the three whose key was not refused; where each was, all of them.
uint8_t oldOnes(const AbilityView& v) {
  const uint8_t all = v.keyed & kOldSearch, fit = all & ~v.refused;
  return fit ? fit : all;
}

// The search of every release before v6.5.0, order and fallbacks: Tavily alone while its budget lasts, else Mistral
// while it is open, then Z.ai. None open: the first keyed one, which the state then calls paused.
AbilityRoute oldSearch(const AbilityView& v, uint8_t attempt) {
  const uint8_t open = openFor(Ability::Search, v) & oldOnes(v);
  if (has(open, Who::Tavily)) return ownRow(Ability::Search, Who::Tavily, attempt);
  for (Who w : {Who::Mistral, Who::Zai})
    if (has(open, w) && attempt-- == 0) return ownRow(Ability::Search, w, 0);
  if (attempt || open) return AbilityRoute();
  return ownRow(Ability::Search, firstKeyed(oldOnes(v), {Who::Tavily, Who::Mistral, Who::Zai}), 0);
}

// One of the three searches. Each of their keys refused: whoever else can, with a key that works.
bool searchedBefore(Ability a, const AbilityView& v) {
  if (a != Ability::Search || chosen(a, v) != Who::Auto || !(v.keyed & kOldSearch)) return false;
  if (oldOnes(v) & ~v.refused) return true;
  const Who other = payerOf(a, v);
  return has(v.refused, other) || !rowOf(a, v, other, 0).known;
}

// Why nobody can do it. Where Cumulo would: its list could not be read yet, says closed for now, or its last row was
// refused; else it does not offer it to this key.
AbilityState whyNoRoute(Ability a, const AbilityView& v) {
  if (endedOne(a, v) != Who::Auto) return AbilityState::Ended;
  if (payerOf(a, v) != Who::Cumulo) return AbilityState::NoKey;
  if (v.router.empty() && v.unread) return AbilityState::NotRead;
  const RouterAbilityList::Of* of = listedOf(a, v);
  const bool shut = of && of->listed && (!of->open || (v.gone & abilityBit(a)));
  return shut ? AbilityState::Paused : AbilityState::NotOffered;
}

// ---- on, off, told -----------------------------------------------------------------------------------------------
// Bits of the setting: 0-2 who searches, 3 search off, 4-6 who makes pictures, 7 pictures off, 11 listening off. From 12
// on who was told to pay, one part for each of Search, ImageMake, VoiceIn, VoiceOut: a bit for each payer at its number
// (whoBit), and at 0 that Cumulo was named with a price. Anthropic has no voice: its bit at VoiceOut says that the one who
// stands in for an ended voice was named as that. The number is full: a later ability gets one of its own.
int byShift(Ability a) { return a == Ability::Search ? 0 : a == Ability::ImageMake ? 4 : -1; }
uint32_t offBit(Ability a) {
  return a == Ability::Search ? 1u << 3 : a == Ability::ImageMake ? 1u << 7 : a == Ability::VoiceIn ? 1u << 11 : 0;
}
constexpr uint32_t kAllTold = 0xFFFFF000u, kCharged = 1, kStandsIn = whoBit(Who::Anthropic);
constexpr uint8_t kToldAt[kListed + 1] = {12, 19, 22, 27, 32};
uint32_t toldMask(Ability a) { return size_t(a) < kListed ? (1u << (kToldAt[size_t(a) + 1] - kToldAt[size_t(a)])) - 1 : 0; }
uint32_t toldOf(uint32_t setting, Ability a) { return toldMask(a) ? (setting >> kToldAt[size_t(a)]) & toldMask(a) : 0; }

bool switchedOn(Ability a, const AbilityView& v) {
  return a == Ability::VoiceOut ? v.voiceOutOn : abilityOn(v.setting, a);
}

// A route this person did not have before v6.5.0.
bool isNew(Ability a, Who who, bool hosted) {
  if (isVoice(a)) return hosted;
  if (a == Ability::ImageMake) return hosted || who == Who::Cumulo;   // a hosted instance never made any
  return a == Ability::Search && (who == Who::OpenAI || who == Who::Anthropic || who == Who::Cumulo);
}

bool isFree(const AbilityRoute& r, const AbilityView& v) { return r.who == Who::Cumulo && !routerCharges(v.router); }

// To be told first: a route this person did not have before v6.5.0 and, once a payer was named, each other payer. Of a
// device's own voices only one that takes over from a refused key or stands in for an ended voice, the latter also where it
// was named before: what he pays changes without a choice of his.
bool untold(Ability a, const AbilityRoute& r, const AbilityView& v, bool hosted) {
  const uint32_t was = toldOf(v.setting, a);
  const bool standsIn = endedOne(a, v) != Who::Auto;
  if (!isNew(a, r.who, hosted) && (isVoice(a) ? !standsIn && takesOver(a, v) == Who::Auto : !was)) return false;
  return !(was & whoBit(r.who)) || (standsIn && !(was & kStandsIn)) ||
         (r.who == Who::Cumulo && !(was & kCharged) && !isFree(r, v));
}

// `setting` with what a person reads of `r`: who pays, whether that key is charged, and that it stands in for another.
uint32_t withNamed(uint32_t setting, Ability a, const AbilityRoute& r, const AbilityView& v) {
  setting = withTold(setting, a, r.who, !isFree(r, v));
  return endedOne(a, v) == Who::Auto ? setting : setting | kStandsIn << kToldAt[size_t(Ability::VoiceOut)];
}

// Who did it until his key was refused, and was told of or never had to be: he comes back without a word.
uint32_t withReturn(uint32_t told, Ability a, AbilityView v, bool hosted) {
  v.refused = 0;
  const AbilityRoute r = abilityRoute(a, v);
  return !r.known || untold(a, r, v, hosted) ? told : withTold(told, a, r.who, !isFree(r, v));
}

AbilityState shownState(Ability a, const AbilityView& v) {   // Photos, Memory, Chat: as before, only told to the page
  const Who w = payerOf(a, v);
  const std::string& name = a == Ability::Memory ? v.memoryProv : v.chatProv;
  if (w == Who::Auto)   // an endpoint of the owner's own, or not told to the table
    return v.keyed || !name.empty() ? AbilityState::Ok : AbilityState::NoKey;
  if (!has(v.keyed, w)) return AbilityState::NoKey;
  return has(v.open, w) ? AbilityState::Ok : AbilityState::Paused;
}

// ---- words for a person ------------------------------------------------------------------------------------------
const char* keyName(Who w) {   // "your OpenAI key"
  if (w == Who::Cumulo) return "Cumulo";
  if (w == Who::Tavily) return "Tavily";
  const ProviderSlot* s = findProviderSlot(whoSlug(w));
  return s ? s->label : "";
}

std::string usd(uint32_t micro) {   // "$0.01", "$0.003": two decimals, a third only when it says something
  char b[24];
  const uint32_t mills = (micro + 500) / 1000;
  std::snprintf(b, sizeof(b), "$%u.%03u", (unsigned)(mills / 1000), (unsigned)(mills % 1000));
  std::string s = b;
  if (s.back() == '0') s.pop_back();
  return s;
}

using aids::detail::join;
using aids::detail::Num;
std::string creditsWord(uint16_t n) { return join({Num(n), n == 1 ? " credit" : " credits"}); }

const char* unitOf(Ability a) { return a == Ability::Search ? " a search" : a == Ability::ImageMake ? " a picture" : " a minute"; }

// Mistral's own figure was not found: what the limits count, said as that.
bool countedOnly(const AbilityRoute& r) { return r.wire == AbilityWire::MistralConversations; }

std::string atMost(const AbilityRoute& r) { return r.creditsMax > r.credits ? join({", ", Num(r.creditsMax), " at most"}) : std::string(); }

// With an own key: the assistant may ask for high quality, which costs about four times as much. Cumulo's list names its own most.
std::string inHigh(Ability a, const AbilityRoute& r) {
  if (a != Ability::ImageMake || r.credits) return std::string();
  return join({", ", usd(uint32_t(routedImageMicro(r.model, "high"))), " in high quality"});
}

// The page's price line: "About 2 credits a search, 5 at most".
std::string priceLine(Ability a, const AbilityRoute& r, const AbilityView& v) {
  if (!r.known) return std::string();
  if (isFree(r, v)) return "Included with your Cumulo key";
  if (r.who == Who::Tavily) return "1 credit of your Tavily plan a search";
  if (r.credits) {
    if (isVoice(a) && r.creditsMax <= 1) return "1 credit a minute or less";
    return join({"About ", creditsWord(r.credits), unitOf(a), atMost(r)});
  }
  if (!r.unitMicroUsd || r.who == Who::Cumulo) return std::string();
  return join({countedOnly(r) ? "Counted as " : "About ", usd(r.unitMicroUsd), unitOf(a), inHigh(a, r)});
}

// ---- the notice --------------------------------------------------------------------------------------------------
struct Item {
  Ability ability;
  AbilityRoute route;
};
const char* newWords(Ability a) {
  switch (a) {
    case Ability::Search:    return "search the web";
    case Ability::ImageMake: return "make pictures";
    case Ability::VoiceIn:   return "listen to voice notes";
    default:                 return "answer with voice notes";
  }
}

// "listen to voice notes (1 credit a minute or less)": a minute's price rides in the list, no sentence of its own.
std::string itemWords(const Item& it, const AbilityView& v) {
  const char* const s = newWords(it.ability);
  std::string p = !isVoice(it.ability) || isFree(it.route, v) ? std::string() : priceLine(it.ability, it.route, v);
  if (p.empty()) return s;
  if (p[0] == 'A') p[0] = 'a';
  return join({s, " (", p, ")"});
}

// " A search costs about 2 credits, 5 at most." `shortForm`: the sentence before named credits, so a figure is enough.
std::string itemPrice(const Item& it, const AbilityView& v, bool& shortForm) {
  if (isVoice(it.ability)) return std::string();
  const char* const what = it.ability == Ability::Search ? " A search" : " A picture";
  const AbilityRoute& r = it.route;
  if (isFree(r, v)) return join({what, " is included with your Cumulo key."});
  if (r.who == Who::Tavily) return join({what, " takes 1 credit of your Tavily plan."});
  if (!r.credits && !r.unitMicroUsd) return std::string();
  const std::string cost = !r.credits ? usd(r.unitMicroUsd) : shortForm ? join({Num(r.credits)}) : creditsWord(r.credits);
  shortForm = shortForm || r.credits;
  return join({what, !r.credits && countedOnly(r) ? " is counted as " : " costs about ", cost, r.credits ? atMost(r) : inHigh(it.ability, r), "."});
}

std::string withKey(const Item& it) { return join({" with your ", keyName(it.route.who), " key"}); }

std::string joined(const Item* items, size_t n, const AbilityView& v, bool onePayer) {
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += i == 0 ? "" : i + 1 == n ? " and " : ", ";
    s += itemWords(items[i], v);
    if (!onePayer) s += withKey(items[i]);
  }
  return s;
}

// A new thing is told with its price, or not yet: without one it stays closed until the list names it.
bool canTell(Ability a, const AbilityRoute& r, const AbilityView& v) { return !priceLine(a, r, v).empty(); }

std::string pricesOf(const Item* items, size_t n, const AbilityView& v) {
  std::string s;
  bool shortForm = false;
  for (size_t i = 0; i < n; ++i) s += itemPrice(items[i], v, shortForm);
  return s;
}

// ---- the list's reader -------------------------------------------------------------------------------------------
const KnownVia* viaOf(Ability a, const char* upstream, const char* path) {
  for (const KnownVia& k : kVia)
    if (k.ability == a && !std::strcmp(k.upstream, upstream) && !std::strcmp(k.path, path)) return &k;
  return nullptr;
}

bool plainId(const char* s, bool blankOk) {   // a model id, a quality, a voice: printable, no quote or space
  const size_t n = std::strlen(s);
  if (n > kModelIdMax || (!n && !blankOk)) return false;
  for (size_t i = 0; i < n; ++i)
    if ((unsigned char)s[i] <= ' ' || (unsigned char)s[i] > '~' || s[i] == '"' || s[i] == '\\') return false;
  return true;
}

uint8_t capOf(JsonObjectConst o, Ability a) {
  if (a != Ability::Search) return 0;
  const uint32_t c = o["cap"] | 0u;
  return c == 0 ? kSearchCap : c > kSearchCapMax ? kSearchCapMax : (uint8_t)c;
}

// The voice of a row that names none.
const char* defaultVoice(AbilityWire wire) { return wire == AbilityWire::MistralSpeech ? "en_paul_neutral" : "alloy"; }

void takeRow(JsonObjectConst o, Ability a, RouterAbilityList::Of& of) {
  const KnownVia* via = viaOf(a, o["upstream"] | "", o["path"] | "");
  const char* model = o["model"] | "";
  const char* extra = o[a == Ability::ImageMake ? "quality" : "voice"] | "";
  if (!via || of.n >= kViaMax || !plainId(model, false) || !plainId(extra, true)) return;
  RouterAbilityRow& r = of.via[of.n++];
  r.via = via;
  r.model = model;
  r.extra = a == Ability::VoiceOut && !*extra ? defaultVoice(via->wire) : extra;
  r.microUsd = o["micro_usd"] | 0u;
  r.credits = o["credits"] | (uint16_t)0;
  r.creditsMax = o["credits_max"] | (uint16_t)0;
  r.cap = capOf(o, a);
}

void takeAbility(JsonObjectConst o, RouterAbilityList& list) {
  const char* id = o["id"] | "";
  for (size_t i = 0; i < kListed; ++i) {
    if (std::strcmp(id, kListIds[i])) continue;
    RouterAbilityList::Of& of = list.of[i];
    of.listed = true;
    of.open = o["open"] | false;
    for (JsonObjectConst row : o["via"].as<ArduinoJson::JsonArrayConst>()) takeRow(row, Ability(i), of);
    return;
  }
}

// ---- the page's body ---------------------------------------------------------------------------------------------
struct Card {
  Ability ability;
  const char* id;
  const char* onField;   // nullptr: no switch
  const char* byField;   // nullptr: no list of choices
};
constexpr Card kCards[] = {
    {Ability::Search, "search", "searchOn", "searchBy"},
    {Ability::ImageMake, "image", "imageOn", "imageBy"},
    {Ability::VoiceIn, "voice_in", "voiceInOn", "sttProv"},
    {Ability::VoiceOut, "voice_out", "ttsOn", "ttsProv"},
    {Ability::Photos, "photos", nullptr, nullptr},
    {Ability::Memory, "memory", nullptr, nullptr},
};

const char* stateWord(AbilityState s) {
  switch (s) {
    case AbilityState::Ok:     return "ok";
    case AbilityState::Off:    return "off";
    case AbilityState::NoKey:  return "no_key";
    case AbilityState::Paused: return "paused";
    case AbilityState::NotOffered: return "not_offered";
    case AbilityState::NotRead: return "not_read";
    case AbilityState::Ended:  return "ended";
    default:                   return "not_told";
  }
}

constexpr char kListUnread[] = "Couldn't read Cumulo's list of abilities yet. Press Verify under AI.";

constexpr char kNoLonger[] = "'s voice is no longer offered. ";

std::string whyWords(Ability a, AbilityState s, const AbilityView& v) {
  if (s == AbilityState::NotRead) return kListUnread;
  const Who was = endedOne(a, v);
  if (was == Who::Auto || (s != AbilityState::Ended && s != AbilityState::Ok)) return std::string();
  const bool nobody = s == AbilityState::Ended;
  return join({keyName(was), kNoLonger, nobody ? "Choose another one under Abilities." : keyName(payerOf(a, v)),
               nobody ? "" : " speaks now."});
}

// The choice as stored: a voice provider's own word (blank: the shipped default, or who takes over from its refused key),
// else the setting's.
std::string byWord(Ability a, const AbilityView& v) {
  if (!isVoice(a)) return whoSlug(abilityBy(v.setting, a));
  const std::string& s = a == Ability::VoiceIn ? v.voiceInProv : v.voiceOutProv;
  if (!s.empty()) return s;
  const Who next = takesOver(a, v);
  return whoSlug(next != Who::Auto ? next : Who::Mistral);
}

// Can be picked: a key is there, and for Cumulo's search or pictures its list names them.
bool canPick(Ability a, const AbilityView& v, Who w) {
  if (!has(v.keyed, w)) return false;
  if (w != Who::Cumulo || (isVoice(a) && v.router.empty())) return true;
  const RouterAbilityList::Of* of = listedOf(a, v);
  return of && of->listed;
}

void putChoices(JsonObject o, Ability a, const AbilityView& v) {
  JsonArray out = o["choices"].to<JsonArray>();
  const Choices c = choicesOf(a);
  for (size_t i = 0; i < c.n; ++i) {
    JsonObject e = out.add<JsonObject>();
    e["id"] = whoSlug(c.at[i]);
    e["ok"] = canPick(a, v, c.at[i]);
  }
}

const char* nowWord(Ability a, const AbilityView& v, AbilityState s, const AbilityRoute& r) {
  if (s != AbilityState::Ok && s != AbilityState::Paused) return "";
  const Who w = r.known ? r.who : payerOf(a, v);
  return w == Who::Auto ? "" : whoSlug(w);
}

// Whose refused key stands in the way of `a` (Auto: none does).
Who refusedFor(Ability a, const AbilityView& v, AbilityState s, const AbilityRoute& r) {
  if (s != AbilityState::Ok && s != AbilityState::Paused) return Who::Auto;
  const Who w = r.known ? r.who : payerOf(a, v);
  return has(v.refused, w) ? w : Who::Auto;
}

const char* keyPlace(Who w) { return w == Who::Tavily ? "Abilities." : "AI."; }   // where its key is kept
std::string rejectedWords(Who w) { return join({keyName(w), " rejected this key. Replace it under ", keyPlace(w)}); }

void putCard(JsonObject o, const Card& c, const AbilityView& v, bool hosted) {
  const AbilityRoute r = abilityRoute(c.ability, v);
  AbilityState s = abilityState(c.ability, v, hosted);
  const Who no = refusedFor(c.ability, v, s, r);
  if (no != Who::Auto) s = AbilityState::Paused;   // shown so; a request goes out all the same, for only its answer can end that
  o["id"] = c.id;
  o["on"] = switchedOn(c.ability, v);
  if (c.onField) o["onField"] = c.onField;
  if (c.byField) {
    o["by"] = byWord(c.ability, v);
    o["byField"] = c.byField;
  }
  o["now"] = nowWord(c.ability, v, s, r);
  o["state"] = stateWord(s);
  const std::string why = no == Who::Auto ? whyWords(c.ability, s, v) : rejectedWords(no);
  if (!why.empty()) o["why"] = why;
  if (!c.byField) return;
  // Whose voices the page lists: over a Cumulo key the wire alone says it (ruling 712).
  if (c.ability == Ability::VoiceOut && r.known) o["voices"] = r.wire == AbilityWire::MistralSpeech ? "mistral" : "openai";
  o["price"] = priceLine(c.ability, r, v);
  putChoices(o, c.ability, v);
}

}  // namespace

// ---- the table ----------------------------------------------------------------------------------------------------

AbilityRoute abilityRoute(Ability a, const AbilityView& v, uint8_t attempt) {
  if (searchedBefore(a, v)) {
    const AbilityRoute r = oldSearch(v, attempt);
    return attempt && untold(a, r, v, false) ? AbilityRoute() : r;   // a fallback asks nobody: it stays with those named
  }
  const Who w = payerOf(a, v);
  return w == Who::Auto ? AbilityRoute() : rowOf(a, v, w, attempt);
}

bool mp3InJson(const AbilityRoute& r) { return r.wire == AbilityWire::MistralSpeech || r.wire == AbilityWire::OpenAiChatSpeech; }

AbilityState abilityState(Ability a, const AbilityView& v, bool hosted) {
  if (!switchedOn(a, v)) return AbilityState::Off;
  if (size_t(a) >= kListed) return shownState(a, v);
  const AbilityRoute r = abilityRoute(a, v);
  if (!r.known) return whyNoRoute(a, v);
  if (!has(openFor(a, v), r.who)) return AbilityState::Paused;
  return untold(a, r, v, hosted) ? AbilityState::NotTold : AbilityState::Ok;
}

bool nextAttempt(int httpStatus, const std::string& code) {
  if (httpStatus == 404 || code == "model_not_found") return true;
  return httpStatus == 403 && (code == "model_not_priced" || code == "native_tool_not_metered");
}

std::string refusalCode(const std::string& body) {
  const RouterAnswer a = readRouterAnswer(body);
  if (!a.reason.empty()) return a.reason;
  JsonDocument d;
  if (deserializeJson(d, body)) return std::string();
  const char* code = d["error"]["code"] | "";
  return code[0] ? code : d["error"]["type"] | "";   // never its message
}

std::string voiceName(const AbilityRoute& r, const std::string& asked, const std::string& stored, const std::string& storedFor) {
  if (!asked.empty()) return asked;
  bool fits = r.known && !stored.empty() && storedFor == whoSlug(r.who);
  // Cumulo speaks two wires; a Mistral voice's name is built with '_' (en_paul_neutral), an OpenAI one's never is.
  if (fits && r.who == Who::Cumulo) fits = (r.wire == AbilityWire::MistralSpeech) == (stored.find('_') != std::string::npos);
  return fits ? stored : r.extra;
}

namespace {
// The walk's own state, on the heap: `one` opens a connection above this frame, and for hold to talk on a stack of 8 KB.
struct Walk {
  AbilityRoute row;
  Tried tried;
};
__attribute__((noinline)) bool rowAt(Ability a, const AbilityView& v, unsigned attempt, AbilityRoute& row) {
  row = abilityRoute(a, v, uint8_t(attempt));
  return row.known;
}
}  // namespace

bool eachRoute(Ability a, const AbilityView& v, const std::function<Tried(const AbilityRoute&)>& one) {
  const std::unique_ptr<Walk> w(new Walk);
  bool cumulos = false;   // the row before was Cumulo's
  for (unsigned attempt = 0; rowAt(a, v, attempt, w->row); ++attempt) {
    w->tried = one(w->row);
    if (w->tried.ok || !nextAttempt(w->tried.status, w->tried.code)) return false;
    cumulos = w->row.who == Who::Cumulo;
  }
  return cumulos;
}

bool parseRouterAbilities(const std::string& json, RouterAbilities& out) {
  out.list.reset();
  if (json.empty() || json.size() > kRouterAbilitiesMax) return false;
  JsonDocument d;
  if (deserializeJson(d, json) || (d["v"] | 0) != 1 || !d["abilities"].is<JsonArray>()) return false;
  auto list = std::make_shared<RouterAbilityList>();
  list->charged = d["charged"] | true;
  for (JsonObjectConst o : d["abilities"].as<ArduinoJson::JsonArrayConst>()) takeAbility(o, *list);
  out.list = std::move(list);
  return true;
}

bool routerCharges(const RouterAbilities& r) { return !r.list || r.list->charged; }

uint32_t routerListAgeMs(const RouterAbilities& r) {
  constexpr uint32_t kHourMs = 3600u * 1000u;
  if (!r.list) return 0;
  bool all = r.list->charged;
  for (const RouterAbilityList::Of& of : r.list->of) {
    if (of.listed && !of.open) return kHourMs;
    all = all && of.listed;
  }
  return all ? 0 : 6 * kHourMs;
}

std::string abilitiesJson(const AbilityView& v, bool hosted) {
  JsonDocument d;
  d["v"] = 1;
  JsonArray all = d["abilities"].to<JsonArray>();
  for (const Card& c : kCards) putCard(all.add<JsonObject>(), c, v, hosted);
  std::string out;
  serializeJson(d, out);
  return out;
}

std::string abilityNotice(const AbilityView& v, bool hosted, uint32_t& told) {
  told = 0;
  Item items[kListed];
  size_t n = 0;
  bool onePayer = true;
  for (size_t i = 0; i < kListed; ++i) {
    const Ability a = Ability(i);
    if (abilityState(a, v, hosted) != AbilityState::NotTold) continue;
    items[n] = {a, abilityRoute(a, v)};
    if (!canTell(a, items[n].route, v)) continue;
    onePayer = onePayer && items[n].route.who == items[0].route.who;
    told = withReturn(withNamed(told, a, items[n].route, v), a, v, hosted);
    ++n;
  }
  if (!n) return std::string();
  // Cumulo charges the owner's own keys nothing: one word for all of it in place of the prices.
  const bool allFree = onePayer && isFree(items[0].route, v);
  const Who was = endedOne(items[n - 1].ability, v);   // a voice is the last one in order
  return join({keyName(was), was == Who::Auto ? "" : kNoLonger, "Your assistant can now ", joined(items, n, v, onePayer), onePayer && !allFree ? withKey(items[0]) : std::string(), ".",
               allFree ? std::string(" This is included with your Cumulo key.") : pricesOf(items, n, v),
               n == 1 ? " It's" : " They're", " used only when needed. To turn ", n == 1 ? "it" : "them",
               " off, open Abilities on ", thePage(hosted ? Place::Instance : Place::Device), "."});
}

// ---- the setting --------------------------------------------------------------------------------------------------

uint32_t withBy(uint32_t setting, Ability a, Who w) {
  const int at = byShift(a);
  if (at < 0) return setting;
  const Who kept = choicesOf(a).contains(w) ? w : Who::Auto;
  return (setting & ~(7u << at)) | (uint32_t(kept) << at);
}

uint32_t withOn(uint32_t setting, Ability a, bool on) { return on ? setting & ~offBit(a) : setting | offBit(a); }

uint32_t withTold(uint32_t setting, Ability a, Who payer, bool charges) {
  const uint32_t bits = (whoBit(payer) | (payer == Who::Cumulo && charges ? kCharged : 0)) & toldMask(a);
  return bits && payer != Who::Auto ? setting | bits << kToldAt[size_t(a)] : setting;
}

uint32_t mergeTold(uint32_t stored, uint32_t told) { return stored | (told & kAllTold); }

uint32_t withPageTold(uint32_t setting, Ability a, AbilityView v) {
  v.setting = setting;
  const AbilityRoute r = abilityRoute(a, v);
  return canTell(a, r, v) ? withNamed(setting, a, r, v) : setting;
}

Who abilityBy(uint32_t setting, Ability a) {
  const int at = byShift(a);
  const Who w = at < 0 ? Who::Auto : Who((setting >> at) & 7u);
  return choicesOf(a).contains(w) ? w : Who::Auto;
}

bool abilityOn(uint32_t setting, Ability a) { return !(setting & offBit(a)); }

bool abilityTold(uint32_t setting, Ability a) { return toldOf(setting, a) != 0; }

// ---- names --------------------------------------------------------------------------------------------------------

namespace {
const char* const kSlugs[] = {"auto", "cumulo", "openai", "anthropic", "mistral", "zai", "tavily"};
constexpr size_t kSlugCount = sizeof(kSlugs) / sizeof(kSlugs[0]);
}  // namespace

const char* whoSlug(Who w) { return kSlugs[size_t(w) < kSlugCount ? size_t(w) : 0]; }

Who whoFromSlug(const std::string& slug) {
  for (size_t i = 1; i < kSlugCount; ++i)
    if (slug == kSlugs[i]) return Who(i);
  return Who::Auto;
}

std::string abilityKeyRefusal(Who w) {
  return std::string("There's no ") + keyName(w) + " key yet. Add one under " + keyPlace(w);
}

std::string abilityPickRefusal(Ability a, const AbilityView& v, Who w) {
  if (w == Who::Auto || canPick(a, v, w)) return std::string();
  if (!has(v.keyed, w)) return abilityKeyRefusal(w);
  if (v.router.empty() && v.unread) return kListUnread;
  const char* what = a == Ability::Search      ? "web search"
                     : a == Ability::ImageMake ? "pictures"
                     : a == Ability::VoiceIn   ? "listening"
                                               : "voice replies";
  return std::string("Cumulo doesn't offer ") + what + " for this key yet.";
}

std::string voicePickRefusal(const AbilityRoute& r, const std::string& voice, const std::string& voices, bool whole) {
  if (!r.known) return "No provider speaks on this device now.";
  static const char kValue[] = "\"value\":\"";
  std::string names;
  for (size_t at = 0; (at = voices.find(kValue, at)) != std::string::npos;) {
    at += sizeof(kValue) - 1;
    const std::string_view name(voices.data() + at, voices.find('"', at) - at);
    if (name == voice) return std::string();
    if (!names.empty()) names += ", ";
    names.append(name);
  }
  const std::string who = keyName(r.who);
  // Not whole: no word on when it will be read, which a device without Mistral's own key never does.
  return whole ? join({who, " has no voice ", voice, ". It has: ", names})
               : join({"This device hasn't read the full list of ", who, "'s voices. Known here: ", names});
}

}  // namespace orch
}  // namespace nimbus
