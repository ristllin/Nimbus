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
#include "loops_subsystem.h"   // stageWebMutation (the time zone's rebase)
#include "model_pick.h"        // the model save rule (CUM-530)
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
bool textValue(const std::string& key, const String& stored, Value& out) {
  const os::Row* r = os::find(key);
  return r && os::fromText(*r, key, stored.c_str(), out) == os::Fault::None;
}

bool intValue(int32_t v, Value& out) {
  out.i = v;
  return true;
}

// ---- reads ----

bool getVoice(Id id, const std::string& key, Value& out) {
  switch (id) {
    case Id::TtsOn:    return intValue(store::ttsEnabled() ? 1 : 0, out);
    case Id::TtsVoice: return textValue(key, store::ttsVoice(), out);
    case Id::TtsProv:  return textValue(key, store::ttsProvider(), out);
    case Id::SttProv:  return textValue(key, store::sttProvider(), out);
    case Id::SfxVol:   return intValue(store::sfxVolume(), out);
    case Id::SfxLvlN:  return intValue(store::sfxLevelNotif(), out);
    case Id::SfxLvlO:  return intValue(store::sfxLevelOrch(), out);
    case Id::SfxTheme: return textValue(key, store::sfxTheme(), out);
    default:           return false;
  }
}

bool getE2(const std::string& key, Value& out) {
  namespace tx = nimbus::orch::tx;
  const tx::EngineSettings e = store::e2Settings();
  if (key == tx::kSettingRecentTokens) return intValue((int32_t)e.recentTokens, out);
  if (key == tx::kSettingSummaryTokens) return intValue((int32_t)e.summaryTokens, out);
  if (key == tx::kSettingMaxRounds) return intValue(e.maxRounds, out);
  if (key == tx::kSettingHardTimeS) return intValue((int32_t)e.hardTimeS, out);
  if (key == tx::kSettingCacheMin) return intValue(e.cacheMin, out);
  if (key == tx::kSettingPhotosInView) return intValue(e.photosInView, out);
  if (key == tx::kSettingSuggest) return intValue(e.suggest ? 1 : 0, out);
  return false;
}

// The provider a prefixed model pick names ("orchM_openai" -> "openai").
std::string pickProvider(const std::string& key) { return key.substr(key.find('_') + 1); }

bool getAssistant(Id id, const std::string& key, Value& out) {
  switch (id) {
    case Id::HeadModel:   return textValue(key, store::orchModel(str(pickProvider(key))), out);
    case Id::SubModel:    return textValue(key, store::subModel(str(pickProvider(key))), out);
    case Id::SubPrio:     return textValue(key, store::subPriority(), out);
    case Id::MidFail:     return intValue(store::midTurnFailover() ? 1 : 0, out);
    case Id::OrchTrace:   return intValue(store::orchTrace() ? 1 : 0, out);
    case Id::LoopRounds:  return intValue(store::orchLoopRounds(), out);
    case Id::E2Setting:   return getE2(key, out);
    case Id::CustModel:   return textValue(key, store::customModel(), out);
    case Id::CapProbe:    return intValue(store::capProbe(), out);
    case Id::CapProbeH:   return intValue(store::capProbeHours(), out);
    case Id::LoopDeadline: return intValue(store::orchLoopDeadlineS(), out);
    default:              return false;
  }
}

bool getDevice(Id id, const std::string& key, Value& out) {
  switch (id) {
    case Id::DevName:   return textValue(key, nimbus::sys::deviceName(), out);
    case Id::DevTz:     return textValue(key, store::deviceTz(), out);
    case Id::DayStart:  return textValue(key, store::dayStarts(), out);
    case Id::SleepOvr:  return intValue(store::sleepOvr() ? 1 : 0, out);
    case Id::BrightOvr: return intValue(store::brightOvr() ? 1 : 0, out);
    case Id::SpendFigure: {   // the figures in cents, as the page shows them (E2-SPD1's store)
      const int k = nimbus::orch::spendFigureOf(key.c_str());
      if (k < 0) return false;
      const spend::Figures f = spend::figures();
      const uint64_t m = k == nimbus::orch::kFigDailyWarn ? f.dailyWarn
                         : k == nimbus::orch::kFigMonthWarn ? f.monthWarn
                         : k == nimbus::orch::kFigDailyCap  ? f.dayCap
                                                            : f.monthCap;
      return intValue((int32_t)(m / 10000ULL), out);
    }
    case Id::ScrFlip:   return intValue(store::tftFlip() ? 1 : 0, out);
    case Id::SaverMin:  return intValue(store::saverMin(), out);
    case Id::LbRing:    return intValue(store::lowBattRing() ? 1 : 0, out);
    case Id::LbSaver:   return intValue(store::lowBattSaver() ? 1 : 0, out);
    case Id::Theme:     return textValue(key, store::theme(), out);
    default: {
      // The main task's config (a battery mode, a param), read the way the page posts it (a choice's name too), or
      // an action (nothing to compare).
      int32_t v = 0;
      return mainValue(id, key, v) && textValue(key, String(v), out);
    }
  }
}

bool get(Id id, const std::string& key, Value& out) {
  if (!(getVoice(id, key, out) || getAssistant(id, key, out) || getDevice(id, key, out))) return false;
  // A choice held as a number (the cache lifetime, the capability probe) reads with its name, as the page posts it.
  const os::Row* r = os::find(key);
  return !(r && r->kind == os::Kind::Choice && out.s.empty()) || textValue(key, String(out.i), out);
}

// ---- writes ----

// The sound settings, applied live through the seam the page used.
bool setSound(Id id, const Value& v, bool& handled) {
  handled = true;
  bool ok = false;
  switch (id) {
    case Id::SfxVol:   ok = store::setSfxVolume((uint8_t)v.i); break;
    case Id::SfxLvlN:  ok = store::setSfxLevelNotif((uint8_t)v.i); break;
    case Id::SfxLvlO:  ok = store::setSfxLevelOrch((uint8_t)v.i); break;
    case Id::SfxTheme: ok = store::setSfxTheme(str(v.s)); break;
    default:           handled = false; return false;
  }
  ::sfx::refreshConfig();
  return ok;
}

// A voice provider is stored only when it has a key (the page's rule): a setting that could never run is refused.
bool voiceKeyed(const std::string& p) {
  return p == "cumulo" ? store::hasCumuloKey() : store::providerHasKey(str(p));
}

bool setVoice(Id id, const Value& v, std::string& err, bool& handled) {
  handled = true;
  switch (id) {
    case Id::TtsOn:    return store::setTtsEnabled(v.i != 0);
    case Id::TtsVoice: return store::setTtsVoice(str(v.s));
    case Id::TtsProv:
    case Id::SttProv:
      if (!voiceKeyed(v.s)) {
        err = "That provider has no key on this device.";
        return false;
      }
      return id == Id::TtsProv ? store::setTtsProvider(str(v.s)) : store::setSttProvider(str(v.s));
    default: handled = false; return false;
  }
}

bool setModelPick(Id id, const std::string& key, const Value& v, std::string& err) {
  const std::string prov = pickProvider(key);
  err = modelPickRefusal(prov, id == Id::HeadModel, v.s);
  if (!err.empty()) return false;
  return id == Id::HeadModel ? store::setOrchModel(str(prov), str(v.s)) : store::setSubModel(str(prov), str(v.s));
}

bool setAssistant(Id id, const std::string& key, const Value& v, std::string& err, bool& handled) {
  handled = true;
  switch (id) {
    case Id::HeadModel:
    case Id::SubModel:     return setModelPick(id, key, v, err);
    case Id::SubPrio:      return store::setSubPriority(str(v.s));
    case Id::MidFail:      return store::setMidTurnFailover(v.i != 0);
    case Id::OrchTrace:    return store::setOrchTrace(v.i != 0);
    case Id::LoopRounds:   return store::setOrchLoopRounds(v.i);
    case Id::E2Setting:    return store::setE2Setting(str(key), v.i);
    case Id::CustModel:    return store::setCustomModel(str(v.s));
    case Id::CapProbe:     return store::setCapProbe(v.i);
    case Id::CapProbeH:    return store::setCapProbeHours(v.i);
    case Id::LoopDeadline: return store::setOrchLoopDeadlineS(v.i);
    default:               handled = false; return false;
  }
}

// One model's price ("mrate", or "mrate2" with the cache prices): only a model the Prices table shows.
bool setModelRate(const std::string& key, const Value& v, std::string& err) {
  static const char kPick[] = "Pick a model from the list";
  nimbus::orch::ModelRateField f;
  const bool withCache = key == "mrate2";
  if (!nimbus::orch::parseModelRateField(v.s, f, withCache)) { err = kPick; return false; }
  const String prov = str(f.prov);
  const std::string editable = store::editableModels(prov);
  char mkey[nimbus::orch::kModelKeyCap];
  nimbus::orch::usageModelKey(f.prov.c_str(), f.model.c_str(), "", mkey);
  const char* pick = nimbus::orch::editableHas(editable, f.model.c_str()) ? f.model.c_str()
                     : nimbus::orch::editableHas(editable, mkey)          ? mkey
                                                                          : nullptr;
  if (!pick) { err = kPick; return false; }
  nimbus::orch::ModelRate price;
  price.microIn = f.microIn;
  price.microOut = f.microOut;
  price.microCacheR = f.microCacheR;
  price.microCacheW5m = f.microCacheW5m;
  price.microCacheW1h = f.microCacheW1h;
  switch (store::setModelRate(prov, pick, price, !withCache)) {
    case nimbus::orch::RateEdit::Full:    err = "Price list full (32 models) - clear one first"; return false;
    case nimbus::orch::RateEdit::Invalid: err = kPick; return false;
    case nimbus::orch::RateEdit::WriteFailed: return false;
    default: return true;
  }
}

bool setMoney(Id id, const std::string& key, const Value& v, std::string& err, bool& handled) {
  handled = true;
  std::string prov;
  uint32_t in = 0, out = 0, calls = 0;
  switch (id) {
    case Id::Rates:
      return os::parseProviderRates(v.s, prov, in, out, calls) && store::setProviderRates(str(prov), in, out, calls);
    case Id::ModelRate: return setModelRate(key, v, err);
    // A provider's dollar limit is never stored here: every change is /budget <provider>'s plan, which the owner
    // confirms (the table proposes it: no value in force is read, so it is never a tightening).
    case Id::ProviderLimit: return false;
    case Id::SpendFigure: {   // the page's setters (E2-SPD1); the assistant's path is spendControl's
      const uint64_t micro = (uint64_t)v.i * 10000ULL;
      switch (nimbus::orch::spendFigureOf(key.c_str())) {
        case nimbus::orch::kFigDailyWarn: return spend::setDailyWarnMicro(micro);
        case nimbus::orch::kFigMonthWarn: return spend::setMonthWarnMicro(micro);
        case nimbus::orch::kFigDailyCap:  return spend::setDayCapMicro(micro);
        case nimbus::orch::kFigSpendCeil: return spend::setLimitMicro(micro);
        default:                          return false;
      }
    }
    default: handled = false; return false;
  }
}

bool setDevice(Id id, const std::string& key, const Value& v) {
  switch (id) {
    case Id::DevName: {   // the table checked it is already the sanitized name; the write is told through the scope
      nimbus::sys::SaveScope save;
      return nimbus::sys::saveDeviceName(str(v.s)) == str(v.s) && !save.failed();
    }
    case Id::DevTz:
      if (!store::setDeviceTz(str(v.s))) return false;
      loops::stageWebMutation("{\"action\":\"tzapply\"}");   // every wall-clock routine rebases on tg_poll
      return true;
    case Id::DayStart:  return store::setDayStarts(str(v.s));
    case Id::SleepOvr:  return store::setSleepOvr(v.i != 0);
    case Id::BrightOvr: return store::setBrightOvr(v.i != 0);
    case Id::LbSaver:   return store::setLowBattSaver(v.i != 0);
    // Stored here, applied live by the main task (the panel's flip, the saver timer, the ring).
    case Id::ScrFlip:   return store::setTftFlip(v.i != 0) && stageMain(id, key, v.i);
    case Id::SaverMin:  return store::setSaverMin((uint16_t)v.i) && stageMain(id, key, v.i);
    case Id::LbRing:    return store::setLowBattRing(v.i != 0) && stageMain(id, key, v.i);
    case Id::Theme:     return store::setTheme(str(v.s)) && stageMain(id, key, v.i);
    default:            return stageMain(id, key, v.i);   // the main task's config (battery mode, params, clock sync)
  }
}

bool set(Id id, const std::string& key, const Value& v, std::string& err) {
  bool handled = false;
  bool ok = setSound(id, v, handled);
  if (!handled) ok = setVoice(id, v, err, handled);
  if (!handled) ok = setAssistant(id, key, v, err, handled);
  if (!handled) ok = setMoney(id, key, v, err, handled);
  if (!handled) ok = setDevice(id, key, v);
  return ok;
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
  return w;
}

}  // namespace settings
}  // namespace agent
