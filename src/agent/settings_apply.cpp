// settings_apply - the device's one writer for every setting the assistant may change (lane E2-SET1). See
// settings_apply.h. Each Id stores through the store setter the web page used before this lane, with the page's own
// live effect (the sound refresh, the time zone's rebase), so the page and the assistant
// cannot drift. Values arrive checked by the table (nimbus/orch/settings_table.h); a setter's own refusal (a model
// the provider does not list, a voice provider with no key, a price list that is full) is its err.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "settings_apply.cpp is engine 2's (tools/engine/engine2_only.txt)"
#endif

#include "settings_apply.h"

#include <Arduino.h>

#include <cstring>

#include "../sfx/sound_fx.h"   // sfx::refreshConfig: the sound settings apply live
#include "../sys/config_nvs.h"   // deviceName, saveDeviceName
#include "adapters/tts_voices.h"   // heldVoices: the voices a provider has (E2-SAY1)
#include "ability_device.h"    // view: whose key does an ability after a change, and at what price
#include "loops_subsystem.h"   // stageWebMutation (the time zone's rebase), the end of quiet hours
#include "model_pick.h"        // the model save rule (CUM-530)
#include "nimbus/orch/ability_route.h"   // who searches, makes pictures, listens (E2-ABL1)
#include "nimbus/orch/day_start.h"        // the "HH:MM" of quiet hours' end
#include "nimbus/orch/budget_command.h"   // the spending figures by key (E2-SPD1)
#include "nimbus/orch/model_ledger.h"     // parseModelRateField, editableHas, usageModelKey
#include "nimbus/orch/model_choices.h"   // effectiveModelChoices
#include "nimbus/orch/model_key.h"       // usageModelKey, kModelKeyCap
#include "nimbus/orch/provider_slots.h"   // findProviderSlot: the provider's label
#include "spend_ceiling_store.h"          // the spending figures
#include "store.h"

namespace agent {
namespace settings {

namespace os = nimbus::orch::settings;
using os::Id;
using os::Value;

namespace {

String str(const std::string& s) { return String(s.c_str()); }

// The value in force of a text-held row, read the way the page posts it (a Choice's index from its name).
bool readAs(const std::string& key, const char* stored, Value& out) {
  const os::Row* r = os::find(key);
  return r && os::fromText(*r, key, stored, out) == os::Fault::None;
}
bool textValue(const std::string& key, const String& stored, Value& out) { return readAs(key, stored.c_str(), out); }

bool intValue(int32_t v, Value& out) {
  out.i = v;
  return true;
}

// ---- the plain rows: an accessor each (the getter and the setter the page used), and the live effect ----------
enum After : uint8_t { kNone = 0, kSound, kMain };   // refresh the sound; hand the main task its live effect

struct NumAcc {   // a number or a switch
  Id id;
  int32_t (*get)();
  bool (*set)(int32_t);
  After after;
};
const NumAcc kNums[] = {
    {Id::SfxVol, [] { return (int32_t)store::sfxVolume(); }, [](int32_t v) { return store::setSfxVolume((uint8_t)v); }, kSound},
    {Id::SfxLvlN, [] { return (int32_t)store::sfxLevelNotif(); }, [](int32_t v) { return store::setSfxLevelNotif((uint8_t)v); }, kSound},
    {Id::SfxLvlO, [] { return (int32_t)store::sfxLevelOrch(); }, [](int32_t v) { return store::setSfxLevelOrch((uint8_t)v); }, kSound},
    {Id::TtsOn, [] { return (int32_t)store::ttsEnabled(); }, [](int32_t v) { return store::setTtsEnabled(v != 0); }, kNone},
    {Id::MidFail, [] { return (int32_t)store::midTurnFailover(); }, [](int32_t v) { return store::setMidTurnFailover(v != 0); }, kNone},
    {Id::OrchTrace, [] { return (int32_t)store::orchTrace(); }, [](int32_t v) { return store::setOrchTrace(v != 0); }, kNone},
    {Id::LoopRounds, [] { return (int32_t)store::orchLoopRounds(); }, [](int32_t v) { return store::setOrchLoopRounds(v); }, kNone},
    {Id::CapProbe, [] { return (int32_t)store::capProbe(); }, [](int32_t v) { return store::setCapProbe(v); }, kNone},
    {Id::CapProbeH, [] { return (int32_t)store::capProbeHours(); }, [](int32_t v) { return store::setCapProbeHours(v); }, kNone},
    {Id::LoopDeadline, [] { return (int32_t)store::orchLoopDeadlineS(); }, [](int32_t v) { return store::setOrchLoopDeadlineS(v); }, kNone},
    {Id::SleepOvr, [] { return (int32_t)store::sleepOvr(); }, [](int32_t v) { return store::setSleepOvr(v != 0); }, kNone},
    {Id::BrightOvr, [] { return (int32_t)store::brightOvr(); }, [](int32_t v) { return store::setBrightOvr(v != 0); }, kNone},
    {Id::LbSaver, [] { return (int32_t)store::lowBattSaver(); }, [](int32_t v) { return store::setLowBattSaver(v != 0); }, kNone},
    {Id::ScrFlip, [] { return (int32_t)store::tftFlip(); }, [](int32_t v) { return store::setTftFlip(v != 0); }, kMain},
    {Id::SaverMin, [] { return (int32_t)store::saverMin(); }, [](int32_t v) { return store::setSaverMin((uint16_t)v); }, kMain},
    {Id::LbRing, [] { return (int32_t)store::lowBattRing(); }, [](int32_t v) { return store::setLowBattRing(v != 0); }, kMain},
};

String quietEnd() {   // E2-SAY1: the loops module's minute, as the page's time field
  char t[6];
  nimbus::orch::day::formatStart(loops::quietHoursEndMinute(), t);
  return String(t);
}
bool setQuietEnd(const String& v) {
  uint16_t minute = 0;
  return !nimbus::orch::day::parseStart(v.c_str(), minute) && loops::setQuietHoursEndMinute(minute);
}

struct TextAcc {   // a text (or a choice by its name)
  Id id;
  String (*get)();
  bool (*set)(const String&);
  After after;
};
const TextAcc kTexts[] = {
    {Id::TtsVoice, store::ttsVoice, store::setTtsVoice, kNone},
    {Id::TtsProv, store::ttsProvider, store::setTtsProvider, kNone},
    {Id::SttProv, store::sttProvider, store::setSttProvider, kNone},
    {Id::SfxTheme, store::sfxTheme, store::setSfxTheme, kSound},
    {Id::SubPrio, store::subPriority, store::setSubPriority, kNone},
    {Id::CustModel, store::customModel, store::setCustomModel, kNone},
    {Id::DayStart, store::dayStarts, store::setDayStarts, kNone},
    {Id::QuietEnd, quietEnd, setQuietEnd, kNone},
    {Id::Theme, store::theme, store::setTheme, kMain},
};

template <typename T>
const T* accFor(const T* table, size_t n, Id id) {
  for (size_t i = 0; i < n; ++i)
    if (table[i].id == id) return &table[i];
  return nullptr;
}
const NumAcc* numFor(Id id) { return accFor(kNums, sizeof(kNums) / sizeof(kNums[0]), id); }
const TextAcc* textFor(Id id) { return accFor(kTexts, sizeof(kTexts) / sizeof(kTexts[0]), id); }

// ---- the abilities (lane E2-ABL1): five rows, the parts of one stored number ----
struct AbilityAcc {
  Id id;
  nimbus::orch::Ability ability;
  bool by;   // whose key does it, else its switch
};
const AbilityAcc kAbilities[] = {
    {Id::SearchOn, nimbus::orch::Ability::Search, false},   {Id::SearchBy, nimbus::orch::Ability::Search, true},
    {Id::ImageOn, nimbus::orch::Ability::ImageMake, false}, {Id::ImageBy, nimbus::orch::Ability::ImageMake, true},
    {Id::VoiceInOn, nimbus::orch::Ability::VoiceIn, false},
};
const AbilityAcc* abilityFor(Id id) { return accFor(kAbilities, sizeof(kAbilities) / sizeof(kAbilities[0]), id); }

bool getAbility(const AbilityAcc& a, const std::string& key, Value& out) {
  const uint32_t now = store::abilitySetting();
  if (a.by) return readAs(key, nimbus::orch::whoSlug(nimbus::orch::abilityBy(now, a.ability)), out);
  return intValue(nimbus::orch::abilityOn(now, a.ability), out);
}

// A provider is stored only when it can be chosen (abilityPickRefusal), as for the voice rows. `page`: the change came from there, beside the price.
bool setAbility(const AbilityAcc& a, const Value& v, bool page, std::string& err) {
  using namespace nimbus::orch;
  const Who who = a.by ? whoFromSlug(v.s) : Who::Auto;
  const AbilityView seen = page || a.by ? ability::view() : AbilityView();
  err = abilityPickRefusal(a.ability, seen, who);
  if (!err.empty()) return false;
  return store::changeAbilitySetting([&](uint32_t s) {
    s = a.by ? withBy(s, a.ability, who) : withOn(s, a.ability, v.i != 0);
    return page ? withPageTold(s, a.ability, seen) : s;
  });
}

// ---- reads ----

bool getE2(const std::string& key, Value& out) {
  namespace tx = nimbus::orch::tx;
  const tx::EngineSettings e = store::e2Settings();
  const int32_t v = key == tx::kSettingRecentTokens    ? (int32_t)e.recentTokens
                    : key == tx::kSettingSummaryTokens ? (int32_t)e.summaryTokens
                    : key == tx::kSettingMaxRounds     ? (int32_t)e.maxRounds
                    : key == tx::kSettingHardTimeS     ? (int32_t)e.hardTimeS
                    : key == tx::kSettingCacheMin      ? (int32_t)e.cacheMin
                    : key == tx::kSettingPhotosInView  ? (int32_t)e.photosInView
                                                       : (int32_t)e.suggest;   // kSettingSuggest
  return intValue(v, out);
}

// The provider a prefixed model pick names ("orchM_openai" -> "openai").
std::string pickProvider(const std::string& key) { return key.substr(key.find('_') + 1); }

bool getSpend(const std::string& key, Value& out) {   // the figures in cents, as the page shows them (E2-SPD1's store)
  const spend::Figures f = spend::figures();
  const int k = nimbus::orch::spendFigureOf(key.c_str());
  const uint64_t m = k == nimbus::orch::kFigDailyWarn  ? f.dailyWarn
                     : k == nimbus::orch::kFigMonthWarn ? f.monthWarn
                     : k == nimbus::orch::kFigDailyCap  ? f.dayCap
                                                        : f.monthCap;
  return k >= 0 && intValue((int32_t)(m / 10000ULL), out);
}

bool getOther(Id id, const std::string& key, Value& out, bool inForce) {
  int32_t v = 0;
  switch (id) {
    case Id::E2Setting:   return getE2(key, out);
    case Id::HeadModel:   return textValue(key, store::orchModel(str(pickProvider(key))), out);
    case Id::SubModel:    return textValue(key, store::subModel(str(pickProvider(key))), out);
    case Id::DevName:     return textValue(key, nimbus::sys::deviceName(), out);
    case Id::DevTz:       return textValue(key, store::deviceTz(), out);
    case Id::SpendFigure: return getSpend(key, out);
    // The main task's config (a battery mode, a param), read the way the page posts it (a choice's name too), or an
    // action (nothing to compare).
    default:              return mainValue(id, key, v, inForce) && readAs(key, std::to_string(v).c_str(), out);
  }
}

// The value a write compares with (`inForce` false: a param's override) or a read shows (true: its effective value).
bool value(Id id, const std::string& key, Value& out, bool inForce) {
  bool ok;
  if (const NumAcc* a = numFor(id)) ok = intValue(a->get(), out);
  else if (const TextAcc* t = textFor(id)) ok = textValue(key, t->get(), out);
  else if (const AbilityAcc* b = abilityFor(id)) ok = getAbility(*b, key, out);
  else ok = getOther(id, key, out, inForce);
  if (!ok) return false;
  // A choice held as a number (the cache lifetime, the capability probe) reads with its name, as the page posts it.
  const os::Row* r = os::find(key);
  return !(r && r->kind == os::Kind::Choice && out.s.empty()) || readAs(key, std::to_string(out.i).c_str(), out);
}

bool get(Id id, const std::string& key, Value& out) { return value(id, key, out, false); }
bool shown(Id id, const std::string& key, Value& out) { return value(id, key, out, true); }

// ---- writes ----

// The live effect the page gave the same change.
bool after(After a, Id id, const std::string& key, int32_t v, bool ok) {
  if (a == kSound) ::sfx::refreshConfig();
  return ok && (a != kMain || stageMain(id, key, v));
}

// A voice is stored only when it is the one that will be heard, and with the provider that speaks it: nobody may have chosen
// one yet, or its key is gone (lane E2-SAY1; hosted: rig.h abilityWrite).
bool setVoice(const String& voice, std::string& err) {
  using namespace nimbus::orch;
  if (!voice.length()) return store::setTtsVoice(voice);   // back to the provider's own
  AbilityView v = ability::view();
  v.voiceOutOn = true;   // chosen before voice replies are turned on
  const AbilityRoute r = abilityRoute(Ability::VoiceOut, v);
  bool whole = true;
  const char* voices = ttsvoices::heldVoices(r.wire == AbilityWire::MistralSpeech, whole);
  err = voicePickRefusal(r, voice.c_str(), voices, whole);
  if (!err.empty()) return false;
  const String who = whoSlug(r.who);
  return store::setTtsVoice(voice) && (store::ttsProvider() == who || store::setTtsProvider(who));
}
// A voice provider is stored only when it has a key (the page's rule): a setting that could never run is refused.
bool voiceKeyed(Id id, const String& p, std::string& err) {
  if (id != Id::TtsProv && id != Id::SttProv) return true;
  err = "That provider has no key on this device.";
  if (!(p == "cumulo" ? store::hasCumuloKey() : store::providerHasKey(p))) return false;
  using namespace nimbus::orch;
  err = abilityPickRefusal(id == Id::TtsProv ? Ability::VoiceOut : Ability::VoiceIn, ability::view(), whoFromSlug(p.c_str()));
  return err.empty();
}

bool setModelPick(Id id, const std::string& key, const Value& v, std::string& err) {
  const std::string prov = pickProvider(key);
  err = modelPickRefusal(prov, id == Id::HeadModel, v.s);
  if (!err.empty()) return false;
  return id == Id::HeadModel ? store::setOrchModel(str(prov), str(v.s)) : store::setSubModel(str(prov), str(v.s));
}

// One model's price ("mrate", or "mrate2" with the cache prices): only a model the Prices table shows.
bool setModelRate(const std::string& key, const Value& v, std::string& err) {
  static const char kPick[] = "Pick a model from the list";
  nimbus::orch::ModelRateField f;
  const bool withCache = key == "mrate2";
  err = kPick;
  if (!nimbus::orch::parseModelRateField(v.s, f, withCache)) return false;
  const String prov = str(f.prov);
  const std::string editable = store::editableModels(prov);
  char mkey[nimbus::orch::kModelKeyCap];
  nimbus::orch::usageModelKey(f.prov.c_str(), f.model.c_str(), "", mkey);
  const char* pick = nimbus::orch::editableHas(editable, f.model.c_str()) ? f.model.c_str()
                     : nimbus::orch::editableHas(editable, mkey)          ? mkey
                                                                          : nullptr;
  if (!pick) return false;
  nimbus::orch::ModelRate price;
  price.microIn = f.microIn;
  price.microOut = f.microOut;
  price.microCacheR = f.microCacheR;
  price.microCacheW5m = f.microCacheW5m;
  price.microCacheW1h = f.microCacheW1h;
  const nimbus::orch::RateEdit r = store::setModelRate(prov, pick, price, !withCache);
  err = r == nimbus::orch::RateEdit::Full ? "Price list full (32 models) - clear one first" : r == nimbus::orch::RateEdit::Invalid ? kPick : "";
  return r == nimbus::orch::RateEdit::Ok;
}

bool setSpend(const std::string& key, int32_t cents) {   // the page's setters (E2-SPD1); the assistant's is spendControl
  const uint64_t micro = (uint64_t)cents * 10000ULL;
  switch (nimbus::orch::spendFigureOf(key.c_str())) {
    case nimbus::orch::kFigDailyWarn: return spend::setDailyWarnMicro(micro);
    case nimbus::orch::kFigMonthWarn: return spend::setMonthWarnMicro(micro);
    case nimbus::orch::kFigDailyCap:  return spend::setDayCapMicro(micro);
    case nimbus::orch::kFigSpendCeil: return spend::setLimitMicro(micro);
    default:                          return false;
  }
}

bool setOther(Id id, const std::string& key, const Value& v, std::string& err) {
  std::string prov;
  uint32_t in = 0, out = 0, calls = 0;
  switch (id) {
    case Id::E2Setting:   return store::setE2Setting(str(key), v.i);
    case Id::HeadModel:
    case Id::SubModel:    return setModelPick(id, key, v, err);
    case Id::Rates:       return os::parseProviderRates(v.s, prov, in, out, calls) && store::setProviderRates(str(prov), in, out, calls);
    case Id::ModelRate:   return setModelRate(key, v, err);
    // A provider's dollar limit is never stored here: every change is /budget <provider>'s plan, which the owner
    // confirms (the table proposes it: no value in force is read, so it is never a tightening).
    case Id::ProviderLimit: return false;
    case Id::SpendFigure: return setSpend(key, v.i);
    case Id::DevName: {   // the table checked it is already the sanitized name; the write is told through the scope
      nimbus::sys::SaveScope save;
      return nimbus::sys::saveDeviceName(str(v.s)) == str(v.s) && !save.failed();
    }
    case Id::DevTz:
      if (!store::setDeviceTz(str(v.s))) return false;
      loops::stageWebMutation("{\"action\":\"tzapply\"}");   // every wall-clock routine rebases on tg_poll
      return true;
    default:              return stageMain(id, key, v.i);   // the main task's config (battery mode, params, clock sync)
  }
}

bool set(Id id, const std::string& key, const Value& v, std::string& err) {
  if (const NumAcc* a = numFor(id)) return after(a->after, id, key, v.i, a->set(v.i));
  if (const TextAcc* t = textFor(id)) {
    const String text = str(v.s);
    if (id == Id::TtsVoice) return setVoice(text, err);
    if (!voiceKeyed(id, text, err) || !t->set(text)) return false;
    if (id == Id::TtsProv && store::ttsVoice().length()) (void)store::setTtsVoice("");   // a voice belongs to its provider
    return after(t->after, id, key, v.i, true);
  }
  if (const AbilityAcc* b = abilityFor(id)) return setAbility(*b, v, /*page=*/true, err);
  return setOther(id, key, v, err);
}

bool setForAssistant(Id id, const std::string& key, const Value& v, std::string& err) {
  const AbilityAcc* b = abilityFor(id);
  return b ? setAbility(*b, v, /*page=*/false, err) : set(id, key, v, err);
}

}  // namespace

std::string modelPickRefusal(const std::string& provider, bool head, const std::string& model) {
  using nimbus::orch::PickRole;
  const nimbus::orch::ProviderSlot* slot = nimbus::orch::findProviderSlot(provider.c_str());
  if (!slot) return "That provider is not one of the device's providers.";
  std::string text;
  if (model_pick::allowed(slot->slug, model, head ? PickRole::Head : PickRole::Sub,
                          store::modelSources(slot->slug, text)))
    return std::string();
  model_pick::PickLists l;
  l.choices = nimbus::orch::effectiveModelChoices(slot->slug, std::string(store::modelChoices(slot->slug).c_str()));
  l.defaultModel = store::roleDefaultModel(slot->slug, head ? nimbus::orch::DefaultRole::Head
                                                            : nimbus::orch::DefaultRole::Sub).c_str();
  l.router = !std::strcmp(slot->slug, "cumulo");
  return model_pick::rejectMessage(slot->label, l);
}

bool applyConfirmed(const std::string& key, const std::string& text) {
  const os::Row* r = os::find(key);
  Value v;
  if (!r || os::fromText(*r, key, text.c_str(), v) != os::Fault::None) return false;
  std::string err;
  return os::write(*r, key, v, deviceWriter(), err) != os::Outcome::NotSaved;
}

std::string currentText(const std::string& key) {
  const os::Row* r = os::find(key);
  Value v;
  return r && get(r->id, key, v) ? os::valueText(*r, v) : std::string();
}

os::Writer deviceWriter() {
  os::Writer w;
  w.get = get;
  w.set = set;
  w.shown = shown;
  return w;
}

os::Writer assistantWriter() {
  os::Writer w = deviceWriter();
  w.set = setForAssistant;
  return w;
}

}  // namespace settings
}  // namespace agent
