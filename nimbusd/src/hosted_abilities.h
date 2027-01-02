#pragma once
#include <ArduinoJson.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "hosted_settings.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/util/sha256.h"
#include "posix_fs.h"

// hosted_abilities - web search, pictures and voice on a hosted instance (lane E2-HST1, design v6.5.0 B4 to B7): the
// instance's half of nimbus/orch/ability_route.h. The table decides who does an ability and at what price; here stand
// Cumulo's list as the instance keeps it and the owner's choices as the page posts them. The rig fills the view
// (NimbusdRig::abilityView) and hands over the notice. Engine 2 only.
namespace nimbusd {

// What this version of the hosted Nimbus can do. An ability outside it reads as switched off everywhere: no tool, no
// notice, no price told, and its settings are refused.
inline constexpr uint8_t kHostedAbilities =
    nimbus::orch::abilityBit(nimbus::orch::Ability::Search) | nimbus::orch::abilityBit(nimbus::orch::Ability::ImageMake) |
    nimbus::orch::abilityBit(nimbus::orch::Ability::VoiceIn) | nimbus::orch::abilityBit(nimbus::orch::Ability::VoiceOut);
inline constexpr bool hostedCan(nimbus::orch::Ability a) { return (kHostedAbilities & nimbus::orch::abilityBit(a)) != 0; }

// An ability's state on a hosted instance. A voice over Cumulo has a built-in row whose price nobody can name while the list
// is not read: that is not "its price is told in a moment" (lane E2-DAY1).
inline nimbus::orch::AbilityState hostedAbilityState(nimbus::orch::Ability a, const nimbus::orch::AbilityView& v) {
  using nimbus::orch::AbilityState;
  const AbilityState s = nimbus::orch::abilityState(a, v, /*hosted=*/true);
  const bool unread = s == AbilityState::NotTold && v.unread && nimbus::orch::abilityRoute(a, v).who == nimbus::orch::Who::Cumulo;
  return unread ? AbilityState::NotRead : s;
}

// Code in Cumulo's sandbox (lane E2-HAB1), a row of the same list that the shared table does not know: only a hosted
// instance runs code this way. `route.known`: the list names it for this key.
struct CodeOffer {
  bool open = false;   // and it is not closed for now
  nimbus::orch::AbilityRoute route;
};
inline constexpr char kCodeRunPath[] = "/v1/code/run";
inline CodeOffer codeOfferOf(const std::string& json) {
  CodeOffer c;
  JsonDocument d;
  if (deserializeJson(d, json)) return c;
  for (JsonObjectConst a : d["abilities"].as<JsonArrayConst>()) {
    if (a["id"] != "code") continue;
    for (JsonObjectConst v : a["via"].as<JsonArrayConst>()) {
      const int credits = v["credits"] | 0;
      if (v["upstream"] != "cumulo" || v["path"] != kCodeRunPath || credits < 0 || credits > 1000) continue;
      c.open = a["open"] | false;
      c.route.known = true;
      c.route.who = nimbus::orch::Who::Cumulo;
      c.route.upstream = "cumulo";
      c.route.path = kCodeRunPath;
      c.route.unitMicroUsd = v["micro_usd"] | 0u;
      c.route.credits = uint16_t(credits);
      c.route.creditsMax = uint16_t(std::max(credits, v["credits_max"] | 0));
      c.route.charged = d["charged"] | true;
      return c;
    }
  }
  return c;
}

// Why that list has an ability closed, in Cumulo's own code; "": it has not. `id` as Cumulo writes it; "" the first closed one.
inline std::string closedReasonOf(const std::string& json, const std::string& id) {
  JsonDocument d;
  if (deserializeJson(d, json)) return std::string();
  for (JsonObjectConst a : d["abilities"].as<JsonArrayConst>())
    if ((id.empty() || a["id"] == id) && !(a["open"] | true)) return a["reason"] | "closed";
  return std::string();
}

// Cumulo's answer to GET /router/abilities, kept on the volume, so a restart knows what is open and at what price before
// the next read. Prices belong to a key, so the file's first line says whose they are: a short hash, never a piece of the
// key. It stands outside mem/, so no backup holds it. Every thread reads it; the engine thread writes it.
class RouterAbilitiesStore {
 public:
  // The list of `key`, when the file is that key's.
  void init(const std::string& path, const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = path;
    mark_ = markOf(key);
    std::string blob;
    if (!fsutil::readFile(path_, blob)) return;
    if (blob.compare(0, mark_.size(), mark_) != 0) return drop();
    const std::string body = blob.substr(mark_.size());
    if (nimbus::orch::parseRouterAbilities(body, list_)) json_ = body, code_ = codeOfferOf(body);
    known_ = !json_.empty();
  }
  // Whether it is time to ask Cumulo, `sinceMs` after the last time: after a minute while nothing is known (a read that
  // failed); after an hour while a way was refused or the list says that one is closed for now (routerListAgeMs); else every
  // six hours, also where that names no age, so a new price is known the same day. `asked` (lane E2-DAY1): a person's message
  // waits for the answer, so what is not known is asked at once and what is closed again after half a minute: he may have
  // added credit since.
  bool due(uint32_t sinceMs, bool asked = false) const {
    constexpr uint32_t kMinuteMs = 60u * 1000u, kHourMs = 60 * kMinuteMs;
    std::lock_guard<std::mutex> lk(mu_);
    if (!known_) return asked || sinceMs >= kMinuteMs;
    const bool refused = gone_ || codeGone_ || (code_.route.known && !code_.open);
    const uint32_t age = refused ? kHourMs : nimbus::orch::routerListAgeMs(list_);
    if (age == kHourMs && asked) return sinceMs >= kMinuteMs / 2;
    return sinceMs >= (age ? age : 6 * kHourMs);
  }
  // Cumulo said what this key may do: a list, or that it has none (404).
  bool known() const {
    std::lock_guard<std::mutex> lk(mu_);
    return known_;
  }
  nimbus::orch::RouterAbilities list() const {
    std::lock_guard<std::mutex> lk(mu_);
    return list_;
  }
  std::string closedReason(const std::string& id = std::string()) const {   // closedReasonOf that list
    std::lock_guard<std::mutex> lk(mu_);
    return json_.empty() ? std::string() : closedReasonOf(json_, id);
  }
  // The abilities whose last row Cumulo refused since that list (bit 1 << Ability); not kept over a restart.
  uint8_t gone() const {
    std::lock_guard<std::mutex> lk(mu_);
    return gone_;
  }
  void markGone(nimbus::orch::Ability a) {
    std::lock_guard<std::mutex> lk(mu_);
    gone_ |= nimbus::orch::abilityBit(a);
  }
  // Code runs, as that list names them; not at all once Cumulo refused one for this key.
  CodeOffer code() const {
    std::lock_guard<std::mutex> lk(mu_);
    return codeGone_ ? CodeOffer() : code_;
  }
  void markCodeGone() {
    std::lock_guard<std::mutex> lk(mu_);
    codeGone_ = true;
  }
  // One read's answer. A list is kept (the file is written only when it changed) and what was refused before it is
  // tried again. 404: this router has no list, so nothing of Cumulo's stays open. No answer, a refused key, a fault of
  // the router or an answer that is no list says nothing about it: the stored one stays.
  void take(int status, const std::string& body) {
    std::lock_guard<std::mutex> lk(mu_);
    if (status == 404) {
      drop();
      known_ = true;
      return;
    }
    nimbus::orch::RouterAbilities next;
    if (status != 200 || !nimbus::orch::parseRouterAbilities(body, next)) return;
    known_ = true;
    gone_ = 0;
    codeGone_ = false;
    code_ = codeOfferOf(body);
    list_ = std::move(next);
    if (body == json_) return;
    json_ = body;
    if (!fsutil::writeFileAtomic(path_, mark_ + body, 0600))
      std::fprintf(stderr, "[nimbusd] abilities: Cumulo's list was not saved; it is read again at the next start\n");
  }
  // The key in use now. Another one starts without a list: its prices are its own.
  void useKey(const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string mark = markOf(key);
    if (mark == mark_) return;
    mark_ = mark;
    drop();
  }

 private:
  static std::string markOf(const std::string& key) {
    nimbus::crypto::Sha256 h;
    h.update("cumulo abilities\n" + key);
    uint8_t d[nimbus::crypto::Sha256::kDigestLen];
    h.final(d);
    char b[20];
    std::snprintf(b, sizeof b, "%02x%02x%02x%02x%02x%02x%02x%02x\n", d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
    return b;
  }
  void drop() {
    gone_ = 0;
    codeGone_ = false;
    code_ = CodeOffer();
    known_ = false;
    list_ = nimbus::orch::RouterAbilities();
    json_.clear();
    std::remove(path_.c_str());
  }
  mutable std::mutex mu_;
  std::string path_, mark_, json_;
  bool known_ = false;
  nimbus::orch::RouterAbilities list_;
  uint8_t gone_ = 0;
  CodeOffer code_;
  bool codeGone_ = false;
};

namespace hosted {

// The ability fields of POST /api/orch, the device's names (GET /api/abilities names them on each card).
enum class AbilityPart : uint8_t { On, By, Voice };
struct AbilityField {
  const char* name;
  nimbus::orch::Ability ability;
  AbilityPart part;
};
inline constexpr AbilityField kAbilityFields[] = {
    {"searchOn", nimbus::orch::Ability::Search, AbilityPart::On},
    {"searchBy", nimbus::orch::Ability::Search, AbilityPart::By},
    {"imageOn", nimbus::orch::Ability::ImageMake, AbilityPart::On},
    {"imageBy", nimbus::orch::Ability::ImageMake, AbilityPart::By},
    {"voiceInOn", nimbus::orch::Ability::VoiceIn, AbilityPart::On},
    {"sttProv", nimbus::orch::Ability::VoiceIn, AbilityPart::By},
    {"ttsOn", nimbus::orch::Ability::VoiceOut, AbilityPart::On},
    {"ttsProv", nimbus::orch::Ability::VoiceOut, AbilityPart::By},
    {"ttsVoice", nimbus::orch::Ability::VoiceOut, AbilityPart::Voice},
};
inline const AbilityField* abilityField(const std::string& name) {
  for (const AbilityField& f : kAbilityFields)
    if (name == f.name) return hostedCan(f.ability) ? &f : nullptr;
  return nullptr;
}

inline bool isVoiceAbility(nimbus::orch::Ability a) {
  return a == nimbus::orch::Ability::VoiceIn || a == nimbus::orch::Ability::VoiceOut;
}

// Who a posted choice names, and whether that ability offers it ("auto" where there is an automatic choice; a voice
// has none: its stored provider is one, as on the device).
inline bool offeredBy(nimbus::orch::Ability a, const std::string& value, nimbus::orch::Who& who) {
  who = nimbus::orch::whoFromSlug(value);
  if (isVoiceAbility(a))
    return who == nimbus::orch::Who::Cumulo || who == nimbus::orch::Who::OpenAI || who == nimbus::orch::Who::Mistral;
  if (who == nimbus::orch::Who::Auto) return value == nimbus::orch::whoSlug(nimbus::orch::Who::Auto);
  return nimbus::orch::abilityBy(nimbus::orch::withBy(0, a, who), a) == who;
}

// Puts one posted field into the settings; "" or the sentence the page shows. `v`: who can be chosen, with the keys as
// they are once the same post was applied; null: that was checked.
inline std::string applyAbilityField(const AbilityField& f, const std::string& value, const nimbus::orch::AbilityView* v,
                                     HostedSettings& s) {
  namespace o = nimbus::orch;
  if (f.part == AbilityPart::On) {
    const bool on = normBool(value) == "1";
    if (f.ability == o::Ability::VoiceOut) s.chooseSpoken(on);
    else s.abil = o::withOn(s.abil, f.ability, on);
    return std::string();
  }
  if (f.part == AbilityPart::Voice) {
    if (value.size() > 40 || value.find_first_of("\r\n\"\\") != std::string::npos) return "That voice is not valid.";
    s.ttsVoice = value;
    return std::string();
  }
  o::Who who = o::Who::Auto;
  if (!offeredBy(f.ability, value, who)) return "Choose one of the services in the list.";
  std::string& voice = f.ability == o::Ability::VoiceIn ? s.sttProv : s.ttsProv;
  if (isVoiceAbility(f.ability) ? value == voice : who == o::abilityBy(s.abil, f.ability)) return std::string();   // the stored choice again
  const std::string why = v ? o::abilityPickRefusal(f.ability, *v, who) : std::string();
  if (!why.empty()) return why;
  if (isVoiceAbility(f.ability)) voice = value;
  else s.abil = o::withBy(s.abil, f.ability, who);
  return std::string();
}

inline bool sameAbilityChoice(const HostedSettings& a, const HostedSettings& b, nimbus::orch::Ability of) {
  namespace o = nimbus::orch;
  if (of == o::Ability::VoiceOut) return a.ttsOn == b.ttsOn && a.ttsAuto == b.ttsAuto && a.ttsProv == b.ttsProv && a.ttsVoice == b.ttsVoice;
  if (o::abilityOn(a.abil, of) != o::abilityOn(b.abil, of)) return false;
  return of == o::Ability::VoiceIn ? a.sttProv == b.sttProv : o::abilityBy(a.abil, of) == o::abilityBy(b.abil, of);
}

}  // namespace hosted
}  // namespace nimbusd
