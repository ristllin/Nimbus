#pragma once
// ability_route - who does an ability (web search, pictures, voice), over which wire, with whose key and at what price
// (lane E2-ABL1, design v6.5.0 B4 to B8). ONE table for the device and the hosted daemon.
//
// Pure: no network, no store, no clock. The caller fills an AbilityView (the owner's stored choice, which keys are
// saved and open, Cumulo's list) and asks. Three rules hold everywhere:
//   - the payer never changes by itself: a new route is chosen by the key that is saved, never by which key is open
//     now, so a parked key gives Paused and no other key pays for it;
//   - who had a web search before v6.5.0 (a Tavily, Mistral or Z.ai key) keeps exactly that order and its fallbacks;
//   - Cumulo's search and pictures exist only after one good answer of GET /router/abilities (no list: closed), and a
//     route that is new for a person stays NotTold until the notice that names its price was handed over. Once a payer
//     was named, each other one is named first too: a key that is added moves no cost unsaid.
// One payer does give way: an own key whose voice its provider ended. Another saved key's voice speaks instead, once the
// notice named it and its price (lane E2-VOX651).
// Engine-2 images and the host only (tools/engine/engine2_only.txt). The texts here are for a person (the notice, the
// page's price line, a refused choice), never for a model.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace nimbus {
namespace orch {

enum class Ability : uint8_t { Search, ImageMake, VoiceIn, VoiceOut, Memory, Photos, Chat };   // frozen, append only
enum class Who : uint8_t { Auto, Cumulo, OpenAI, Anthropic, Mistral, Zai, Tavily };   // frozen, append only, at most 7
enum class AbilityWire : uint8_t { None, Tavily, MistralConversations, ZaiChat, OpenAiResponses, AnthropicMessages,
                                   OpenAiImages, OpenAiTranscribe, MistralTranscribe, OpenAiSpeech, MistralSpeech,
                                   OpenAiChatSpeech };
// NotOffered: Cumulo's key would pay, and Cumulo's list does not offer it to this key (or this Cumulo has no list).
// NotRead: no answer for that list came yet (AbilityView::unread). Ended: whose key would speak has no voice any more.
enum class AbilityState : uint8_t { Ok, Off, NoKey, Paused, NotTold, NotOffered, NotRead, Ended };

// The most searches one request may ask for: with an own key, and the highest a row of Cumulo's list may name (the
// router holds a paying key to the same figure).
inline constexpr uint8_t kSearchCap = 2;
inline constexpr uint8_t kSearchCapMax = 5;

// The largest answer of GET /router/abilities that is read.
inline constexpr size_t kRouterAbilitiesMax = 4096;

struct RouterAbilityList;   // the parsed rows (orch_ability_route.cpp)
// The parsed list of GET /router/abilities; empty = Cumulo gave none. Shared, so a view copies at no cost.
struct RouterAbilities {
  std::shared_ptr<const RouterAbilityList> list;
  bool empty() const { return !list; }
};

struct AbilityView {
  uint32_t setting = 0;       // the owner's choices as stored ("abil"): 0 = everything automatic and on
  uint8_t keyed = 0;          // bit (1 << Who): a key is saved
  uint8_t open = 0;           // bit (1 << Who): and it is not parked or paused
  uint8_t over = 0;           // bit (1 << Who): the owner's monthly limit on its tokens or calls is reached. Holds
                              // searches and pictures; voice goes on, as it always did
  uint8_t gone = 0;           // bit (1 << Ability): Cumulo's route was refused since its last list
  uint8_t ended = 0;          // bit (1 << Who): an own key whose voice (VoiceOut) was refused as not there any more
  uint8_t refused = 0;        // bit (1 << Who): its provider refused this key, by the last check or by an answer; a key that
                              // was not checked yet is none. Another one that can do it goes first, unless chosen by hand
  bool unread = false;        // there is no list because no answer for it came yet
  std::string voiceInProv, voiceOutProv;   // sttProv, ttsProv as stored
  bool voiceOutOn = true;     // ttsOn
  std::string chatProv, memoryProv;        // who answers and who embeds, for the page alone ("" = not shown)
  RouterAbilities router;
};

struct AbilityRoute {
  bool known = false;
  Who who = Who::Auto;        // whose key pays
  AbilityWire wire = AbilityWire::None;
  std::string upstream;       // Cumulo only: "openai", "anthropic", "mistral"
  std::string path;           // the provider's own path; wire::applyRouter or routedPath() adds /router/<upstream>
  std::string model, extra;   // extra: a picture's quality, or a voice name
  uint32_t unitMicroUsd = 0;  // 0 = not known
  uint16_t credits = 0, creditsMax = 0;   // Cumulo only (0 = not known)
  uint8_t cap = 0;            // searches in one request
  bool charged = false;       // Cumulo only: each call takes credits from the wallet
};

inline constexpr uint8_t whoBit(Who w) { return uint8_t(1u << uint8_t(w)); }
inline constexpr uint8_t abilityBit(Ability a) { return uint8_t(1u << uint8_t(a)); }

// The route to try: attempt 0, then 1, ... while nextAttempt() allows it. !known: nothing more to try.
AbilityRoute abilityRoute(Ability a, const AbilityView& v, uint8_t attempt = 0);
// A spoken reply that comes as base64 inside JSON, and always as MP3 (nimbus/orch/chat_speech.h); else it is the sound itself.
bool mp3InJson(const AbilityRoute& r);
// Whether the ability can be used now. `hosted`: a Virtual Nimbus, where voice, and a picture with any key, are new and told first too.
AbilityState abilityState(Ability a, const AbilityView& v, bool hosted = false);
// May the next row be tried after this refusal? A model or a path that is not there, by status and code, never by words.
bool nextAttempt(int httpStatus, const std::string& code);
// What a refusal's body says of itself in a machine's word: the router's reason, else the provider's code. "" = nothing.
std::string refusalCode(const std::string& body);
// What one try at a row came to; of a refusal its status and code.
struct Tried {
  bool ok = false;
  int status = 0;
  std::string code;
};
// Row after row while nextAttempt() allows it, each asked for by `one`. True: Cumulo's last row was refused that way, so
// this route of it is gone until its next list (AbilityView::gone).
bool eachRoute(Ability a, const AbilityView& v, const std::function<Tried(const AbilityRoute&)>& one);
// GET /router/abilities (at most kRouterAbilitiesMax bytes). False, and `out` empty, for anything but version 1.
bool parseRouterAbilities(const std::string& json, RouterAbilities& out);
// Whether Cumulo charges this key (the list's "charged"; true without a list): false for the owner's own keys.
bool routerCharges(const RouterAbilities& r);
// How old the list may get before it is asked for again, in ms (ruling 696): one hour while it says that an ability is
// closed for now, six while it leaves one out or charges nothing, for each of these can end any day. 0: no list, or one
// that comes with the model lists.
uint32_t routerListAgeMs(const RouterAbilities& r);

// The body of GET /api/abilities (design v6.5.0 B6), the same bytes on a device and on an instance. A state that needs
// a sentence ("not_read", "ended", a voice that stands in for an ended one, "paused" for a refused key) has it in "why".
std::string abilitiesJson(const AbilityView& v, bool hosted);
// The one message that names the price of what would open and was not told yet; "" = nothing new. `told`: the told parts
// of what the text names, and of who comes back once his refused key works again; for mergeTold once the message was
// accepted.
std::string abilityNotice(const AbilityView& v, bool hosted, uint32_t& told);

// The setting's parts. withBy and withOn change nothing for an ability that has no such choice there.
uint32_t withBy(uint32_t setting, Ability a, Who w);
uint32_t withOn(uint32_t setting, Ability a, bool on);
// Told that `payer`'s key pays for `a`, and whether that key is charged. Each payer named is remembered: another one, or
// a first charge, is told once, and none of them twice.
uint32_t withTold(uint32_t setting, Ability a, Who payer, bool charges);
// What was told, into the setting as it is stored now: a choice or a switch changed since stays.
uint32_t mergeTold(uint32_t stored, uint32_t told);
// After a change of `a` on the page (`setting`: with that change). The page shows the price of who would do it: told,
// where there is one. `v`: the view, whose own setting does not count.
uint32_t withPageTold(uint32_t setting, Ability a, AbilityView v);
Who abilityBy(uint32_t setting, Ability a);     // Auto when none is chosen, or a number this version does not know
bool abilityOn(uint32_t setting, Ability a);    // VoiceOut's switch is AbilityView::voiceOutOn, not here
bool abilityTold(uint32_t setting, Ability a);

// "auto", "cumulo", "openai", "anthropic", "mistral", "zai", "tavily" (the wire words, frozen); an unknown word: Auto.
const char* whoSlug(Who w);
Who whoFromSlug(const std::string& slug);
// The page's answer to a choice of a provider that has no key: what is missing and where it is added.
std::string abilityKeyRefusal(Who w);
// Why `w` cannot be chosen for `a` now, for the page and the assistant alike: no key, or Cumulo does not offer it to
// this key. "" = it can be chosen (the same rule as the page's choices[].ok).
std::string abilityPickRefusal(Ability a, const AbilityView& v, Who w);

// The path to request: the provider's own, or /router/<upstream><path> over Cumulo.
// The voice of one request. A voice name belongs to its provider: `asked` counts as it is, `stored` (ttsVoice) only
// where the row speaks the wire of the provider it was chosen for (`storedFor`, ttsProv): "alloy" is nothing to
// Mistral, a Mistral name nothing to OpenAI. Else the row's own voice.
std::string voiceName(const AbilityRoute& r, const std::string& asked, const std::string& stored, const std::string& storedFor);
// Why `voice` would not be the one heard, for the page and the assistant (lane E2-SAY1); "" when it would. `r`: who speaks
// now; `voices`: the list the page picks from ([{"value":...}]); `whole` false: only the names known without asking.
std::string voicePickRefusal(const AbilityRoute& r, const std::string& voice, const std::string& voices, bool whole);

inline std::string routedPath(const AbilityRoute& r) {
  return r.upstream.empty() ? r.path : "/router/" + r.upstream + r.path;
}

}  // namespace orch
}  // namespace nimbus
