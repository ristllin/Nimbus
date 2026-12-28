// test_settings_apply - the PRODUCT device writer of the settings table (src/agent/settings_apply.cpp, lane E2-SET1),
// compiled whole on the host over a recording store (the device's store, sound, name, routine and spend seams, each a
// named slot; test/support/device_fakes stands in for the Arduino core). The class rules, over EVERY row the assistant
// may change:
//   - the writer stores it (no row is left without a setter) into a slot of its own (two rows never share one), and
//     reads back exactly what it stored (the getter and the setter are one pair: an unchanged value is seen as such);
//   - a provider's dollar limit is never stored by the writer (only /budget's confirmed plan stores it);
//   - a setter's refusal (a voice provider with no key, a model the provider does not list, a price for a model the
//     Prices table does not show) is told, and nothing is stored;
//   - a fresh device (nothing stored) reads nothing for a text row rather than a value the table refuses;
//   - a confirmed setting (/budget confirm) is stored by the same writer, and currentText reads it back as the page
//     posts it.
#include <unity.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#define NIMBUS_ENGINE 2
#include "../../src/agent/settings_apply.cpp"

namespace fake {
std::map<std::string, std::string> slots;   // the store: one slot per setter (and key)
std::vector<std::string> written;           // the slots the last call wrote
std::vector<std::string> staged;            // the main task's staged settings
bool keyed = true;                          // a voice provider has a key
uint8_t keys = 0x7E;                        // ... and which do (whoBit)
bool offered = false;   // Cumulo's list names every ability
bool full = false;                          // every store write is refused (a full NVS)
nimbus::Config cfg;                         // the main task's config: the battery mode's presets and the overrides
// What the web surface stages for loopWeb (s_pendOv, s_pendOvVal, s_haveProf, s_pendProf) and drains on the main task.
constexpr int kParams = (int)nimbus::Param::COUNT;
nimbus::orch::settings::Staged pend[kParams];
int32_t pendV[kParams];
uint32_t abil = 0;   // the abilities' one number (AKEY_ABILITIES)
bool haveProf = false;
int32_t pendProf = 0, userProf = 1;   // the owner's battery mode: Balanced
void drain() {   // loopWeb
  for (int p = 0; p < kParams; ++p) {
    if (pend[p] == nimbus::orch::settings::Staged::Set) cfg.setOverride((nimbus::Param)p, pendV[p]);
    if (pend[p] == nimbus::orch::settings::Staged::Clear) cfg.clearOverride((nimbus::Param)p);
    pend[p] = nimbus::orch::settings::Staged::None;
  }
  if (haveProf) userProf = pendProf;
  haveProf = false;
  cfg.setProfile((nimbus::ProfileId)userProf);
}
void reset() {
  cfg = nimbus::Config();
  for (int p = 0; p < kParams; ++p) pend[p] = nimbus::orch::settings::Staged::None;
  haveProf = false;
  userProf = 1;
  abil = 0;
  slots.clear();
  written.clear();
  staged.clear();
  keyed = true;
  keys = 0x7E;
  full = false;
}
bool put(const std::string& slot, const std::string& v) {
  if (full) return false;
  slots[slot] = v;
  written.push_back(slot);
  return true;
}
std::string get(const std::string& slot, const char* def = "") {
  const auto it = slots.find(slot);
  return it == slots.end() ? def : it->second;
}
int geti(const std::string& slot, int def = 0) {
  const auto it = slots.find(slot);
  return it == slots.end() ? def : std::atoi(it->second.c_str());
}
}  // namespace fake

// ---- the device's modules, as the writer calls them ---------------------------------------------------------------
namespace agent {
namespace ability {
nimbus::orch::AbilityView view(nimbus::orch::PaidSeam) {   // every key is saved; Cumulo gave no list, or one with both
  nimbus::orch::AbilityView v;
  if (fake::keyed) v.keyed = v.open = fake::keys;
  if (fake::offered)
    nimbus::orch::parseRouterAbilities(R"({"v":1,"abilities":[{"id":"web_search","open":true},{"id":"image","open":true},
      {"id":"voice_in","open":true},{"id":"voice_out","open":true,"via":[{"upstream":"openai","path":"/v1/audio/speech",
      "model":"gpt-4o-mini-tts","voice":"alloy"}]}]})", v.router);
  v.voiceOutProv = v.voiceInProv = fake::get("ttsProv", "mistral");
  return v;
}
}  // namespace ability
namespace ttsvoices {   // Mistral's list was not read yet
const char* heldVoices(bool mistral, bool& whole) {
  whole = !mistral;
  return mistral ? R"([{"value":"en_paul_neutral","label":"Paul"},{"value":"gb_jane_neutral","label":"Jane"}])"
                 : R"([{"value":"alloy","label":"Alloy - neutral"},{"value":"ash","label":"Ash - male"}])";
}
}  // namespace ttsvoices
namespace store {
#define FAKE_STR(G, S, slot)                                        \
  String G() { return String(fake::get(slot).c_str()); }            \
  bool S(const String& v) { return fake::put(slot, v.c_str()); }
#define FAKE_INT(T, G, S, slot, def)                                 \
  T G() { return (T)fake::geti(slot, def); }                         \
  bool S(T v) { return fake::put(slot, std::to_string((long)v)); }
#define FAKE_BOOL(G, S, slot)                                         \
  bool G() { return fake::geti(slot) != 0; }                          \
  bool S(bool v) { return fake::put(slot, v ? "1" : "0"); }
FAKE_STR(ttsVoice, setTtsVoice, "ttsVoice")
String ttsProvider() { return String(fake::get("ttsProv", "mistral").c_str()); }   // TTS_DEFAULT_PROVIDER
bool setTtsProvider(const String& v) { return fake::put("ttsProv", v.c_str()); }
FAKE_STR(sttProvider, setSttProvider, "sttProv")
FAKE_STR(sfxTheme, setSfxTheme, "sfxTheme")
FAKE_STR(subPriority, setSubPriority, "subPrio")
FAKE_STR(customModel, setCustomModel, "custModel")
FAKE_STR(deviceTz, setDeviceTz, "devTz")
FAKE_STR(dayStarts, setDayStarts, "dayStart")
FAKE_STR(theme, setTheme, "theme")
FAKE_BOOL(ttsEnabled, setTtsEnabled, "ttsOn")
FAKE_BOOL(midTurnFailover, setMidTurnFailover, "midFail")
FAKE_BOOL(orchTrace, setOrchTrace, "orchTrace")
FAKE_BOOL(sleepOvr, setSleepOvr, "sleepOvr")
FAKE_BOOL(brightOvr, setBrightOvr, "brightOvr")
FAKE_BOOL(tftFlip, setTftFlip, "scrFlip")
FAKE_BOOL(lowBattRing, setLowBattRing, "lbRing")
FAKE_BOOL(lowBattSaver, setLowBattSaver, "lbSaver")
FAKE_INT(uint8_t, sfxVolume, setSfxVolume, "sfxVol", 50)
FAKE_INT(uint8_t, sfxLevelNotif, setSfxLevelNotif, "sfxLvlN", 0)
FAKE_INT(uint8_t, sfxLevelOrch, setSfxLevelOrch, "sfxLvlO", 2)
FAKE_INT(uint16_t, saverMin, setSaverMin, "saverMin", 5)
FAKE_INT(int, orchLoopRounds, setOrchLoopRounds, "loopRounds", 8)
FAKE_INT(int, capProbe, setCapProbe, "capProbe", 1)
FAKE_INT(int, capProbeHours, setCapProbeHours, "capProbeH", 24)
FAKE_INT(int, orchLoopDeadlineS, setOrchLoopDeadlineS, "loopDeadline", 600)
String orchModel(const String& p) { return String(fake::get("orchM_" + p.std()).c_str()); }
String subModel(const String& p) { return String(fake::get("subM_" + p.std()).c_str()); }
bool setOrchModel(const String& p, const String& v) { return fake::put("orchM_" + p.std(), v.c_str()); }
bool setSubModel(const String& p, const String& v) { return fake::put("subM_" + p.std(), v.c_str()); }
bool hasCumuloKey() { return fake::keyed && fake::keys & nimbus::orch::whoBit(nimbus::orch::Who::Cumulo); }
bool hasTavilyKey() { return fake::keyed; }
uint32_t abilitySetting() { return fake::abil; }
// One number: the part a change touched is its slot ("abil:7" who searches, "abil:8" its switch, ...), a told bit is not.
bool changeAbilitySetting(const std::function<uint32_t(uint32_t)>& edit) {
  const uint32_t now = edit(fake::abil), part = (now ^ fake::abil) & 0x0FFFFFFFu;
  const char* slot = part & 0x7u ? "abil:searchBy" : part & 0x8u ? "abil:searchOn" : part & 0x70u ? "abil:imageBy"
                     : part & 0x80u ? "abil:imageOn" : part ? "abil:voiceInOn" : "";
  if (fake::full) return false;
  fake::abil = now;
  if (*slot) fake::put(slot, std::to_string(now));
  return true;
}
bool providerHasKey(const String& p) { return fake::keyed && fake::keys & nimbus::orch::whoBit(nimbus::orch::whoFromSlug(p.c_str())); }
nimbus::orch::tx::EngineSettings e2Settings() {
  namespace tx = nimbus::orch::tx;
  tx::EngineSettings e;
  e.recentTokens = (uint32_t)fake::geti(tx::kSettingRecentTokens, (int)e.recentTokens);
  e.summaryTokens = (uint32_t)fake::geti(tx::kSettingSummaryTokens, (int)e.summaryTokens);
  e.maxRounds = (uint16_t)fake::geti(tx::kSettingMaxRounds, e.maxRounds);
  e.hardTimeS = (uint32_t)fake::geti(tx::kSettingHardTimeS, (int)e.hardTimeS);
  e.cacheMin = (uint16_t)fake::geti(tx::kSettingCacheMin, e.cacheMin);
  e.photosInView = (uint16_t)fake::geti(tx::kSettingPhotosInView, e.photosInView);
  e.suggest = fake::geti(tx::kSettingSuggest, 1) != 0;
  return e;
}
bool setE2Setting(const String& field, int32_t v) { return fake::put(field.c_str(), std::to_string(v)); }
std::string editableModels(const String&) { return "gpt-x,gpt-y"; }
nimbus::orch::RateEdit setModelRate(const String& p, const char* model, const nimbus::orch::ModelRate& price, bool) {
  // Every figure stored (a confirmed proposal must store what it showed, and no other figure).
  const std::string all = std::to_string(price.microIn) + ":" + std::to_string(price.microOut) + ":" +
                          std::to_string(price.microCacheR) + ":" + std::to_string(price.microCacheW5m) + ":" +
                          std::to_string(price.microCacheW1h);
  return fake::put("mrate:" + p.std() + ":" + model, all) ? nimbus::orch::RateEdit::Ok : nimbus::orch::RateEdit::WriteFailed;
}
bool setProviderRates(const String& p, uint32_t in, uint32_t out, uint32_t calls) {
  return fake::put("rates:" + p.std(), std::to_string(in) + ":" + std::to_string(out) + ":" + std::to_string(calls));
}
nimbus::orch::SelectableSources modelSources(const String&, std::string&) {
  nimbus::orch::SelectableSources s;
  s.coldStart = "gpt-x,gpt-y";
  return s;
}
String modelChoices(const String&) { return String("gpt-x,gpt-y"); }
String roleDefaultModel(const String&, nimbus::orch::DefaultRole) { return String("gpt-x"); }
}  // namespace store
namespace spend {
Figures figures() {
  Figures f;
  f.loaded = true;
  f.dailyWarn = (uint64_t)fake::geti("dailyWarn") * 10000ULL;
  f.monthWarn = (uint64_t)fake::geti("monthWarn") * 10000ULL;
  f.dayCap = (uint64_t)fake::geti("dailyCap") * 10000ULL;
  f.monthCap = (uint64_t)fake::geti("spendCeil") * 10000ULL;
  return f;
}
bool setDailyWarnMicro(uint64_t m) { return fake::put("dailyWarn", std::to_string(m / 10000ULL)); }
bool setMonthWarnMicro(uint64_t m) { return fake::put("monthWarn", std::to_string(m / 10000ULL)); }
bool setDayCapMicro(uint64_t m) { return fake::put("dailyCap", std::to_string(m / 10000ULL)); }
bool setLimitMicro(uint64_t m) { return fake::put("spendCeil", std::to_string(m / 10000ULL)); }
}  // namespace spend
namespace loops {
void stageWebMutation(const String& json) { fake::staged.push_back(json.c_str()); }
uint16_t quietHoursEndMinute() {   // the module keeps the minute (E2-SAY1)
  uint16_t m = 540;
  nimbus::orch::day::parseStart(fake::get("quietEnd", "09:00").c_str(), m);
  return m;
}
bool setQuietHoursEndMinute(uint16_t minute) {
  char t[6];
  nimbus::orch::day::formatStart(minute, t);
  return fake::put("quietEnd", t);
}
}  // namespace loops
namespace settings {
// The main task's config as src/net/webui.cpp stages it (stageMainSetting: staged for loopWeb, drained by fake::drain).
bool stageMain(nimbus::orch::settings::Id id, const std::string& key, int32_t v) {
  using nimbus::orch::settings::Id;
  using nimbus::orch::settings::Staged;
  fake::staged.push_back(key);
  if (!fake::put("main:" + key, std::to_string(v))) return false;
  switch (id) {
    case Id::Param:
      fake::pend[std::atoi(key.c_str() + 2)] = Staged::Set;
      fake::pendV[std::atoi(key.c_str() + 2)] = v;
      break;
    case Id::ParamClear: fake::pend[std::atoi(key.c_str() + 4)] = Staged::Clear; break;
    case Id::RevertOverrides:
      for (int p = 0; p < fake::kParams; ++p) fake::pend[p] = Staged::Clear;
      break;
    case Id::Profile:
      fake::haveProf = true;
      fake::pendProf = v;
      break;
    default: break;
  }
  return true;
}
// As src/net/webui.cpp's mainSettingValue reads them: through os::paramValue and os::profileValue over the staged state.
bool mainValue(nimbus::orch::settings::Id id, const std::string& key, int32_t& out, bool inForce) {
  if (id == nimbus::orch::settings::Id::Param) {
    const int p = std::atoi(key.c_str() + 2);
    return nimbus::orch::settings::paramValue(fake::cfg, p, fake::pend[p], fake::pendV[p], inForce, out);
  }
  if (id != nimbus::orch::settings::Id::Profile) return false;
  out = nimbus::orch::settings::profileValue(fake::haveProf, fake::pendProf, fake::userProf);
  return true;
}
}  // namespace settings
}  // namespace agent
namespace sfx {
void refreshConfig() {}
}  // namespace sfx
namespace nimbus {
namespace sys {
String deviceName() { return String(fake::get("devName").c_str()); }
String saveDeviceName(const String& raw) {
  fake::put("devName", raw.c_str());
  return raw;
}
SaveScope::SaveScope() : since_(0), sinceFile_(0), task_(0) {}
bool SaveScope::failed() const { return fake::full; }
}  // namespace sys
}  // namespace nimbus

namespace st = nimbus::orch::settings;

void setUp() {
  fake::reset();
  fake::offered = false;
}
void tearDown() {}

namespace {

std::string nameOf(const st::Row& r) {
  if (!(r.flags & st::kPrefix)) return r.key;
  return std::string(r.key) + (r.id == st::Id::ParamClear ? "1" : "openai");
}

// A value that fits the row, as the page posts it (low or high).
std::string fittingWords(const st::Row& r, bool high);

std::string fittingText(const st::Row& r, bool high) {
  int32_t lo = 0, hi = 0;
  st::rangeOf(r, nameOf(r), lo, hi);
  if (r.kind == st::Kind::Bool) return (high ? hi : lo) ? "1" : "0";
  if (r.kind == st::Kind::Int || r.kind == st::Kind::Param)
    return std::to_string(high ? hi : (r.check == st::Check::Cap ? 100 : lo == 0 && hi > 0 ? 1 : lo));
  if (r.kind == st::Kind::Choice) {
    std::string c(st::choicesOf(r));
    if (c.rfind("auto|", 0) == 0) c.erase(0, 5);   // the default: storing it writes nothing
    return high ? c.substr(c.rfind('|') + 1) : c.substr(0, c.find('|'));
  }
  return fittingWords(r, high);
}

// A Text row's fitting text by its check.
std::string fittingWords(const st::Row& r, bool high) {
  static const std::map<st::Check, std::pair<std::string, std::string>> kText = {
      {st::Check::None, {"desk one", "desk two"}},
      {st::Check::DevName, {"Desk one", "Desk two"}},
      {st::Check::Tz, {"GMT0BST,M3.5.0/1,M10.5.0/2", "UTC0"}},
      {st::Check::DayStart, {"05:00", "06:00"}},
      {st::Check::Clock, {"07:30", "08:30"}},
      {st::Check::Theme, {"teal", "teal"}},
      {st::Check::Priority, {"openai,mistral", "mistral"}},
      {st::Check::Rates, {"openai:1:2:3", "openai:1:2:4"}},
      {st::Check::ModelRate, {"openai:1:2:gpt-x", "openai:3:4:gpt-y"}},
      {st::Check::ProviderCents, {"openai:500", "openai:900"}},
      {st::Check::ModelPick, {"gpt-x", "gpt-y"}},
      {st::Check::VoiceProv, {"openai", "mistral"}}};
  if (r.id == st::Id::TtsVoice) return high ? "gb_jane_neutral" : "en_paul_neutral";   // the default provider's own form
  if (r.check == st::Check::ModelRate && std::string(r.key) == "mrate2")
    return high ? "openai:3:4:5:6:7:gpt-y" : "openai:1:2:3:4:5:gpt-x";
  const auto& t = kText.at(r.check);
  return high ? t.second : t.first;
}

std::string writerKey(const st::Row& r) { return (r.flags & st::kPrefix) ? nameOf(r) : std::string(r.key); }

// A row whose value the writer does not read back (an action, a price, a provider's limit).
bool unread(const st::Row& r) {
  return r.id == st::Id::ClockSync || r.id == st::Id::RevertOverrides || r.id == st::Id::ParamClear ||
         r.id == st::Id::Rates || r.id == st::Id::ModelRate || r.id == st::Id::ProviderLimit;
}

}  // namespace

// Every row: stored into a slot of its own, read back as stored; no row is left unmapped; a provider's dollar limit is
// never stored here.
static void test_every_row_has_one_setter_and_reads_back_what_it_stored() {
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  const st::Writer w = agent::settings::deviceWriter();
  fake::offered = true;
  std::map<std::string, std::string> owner;   // slot -> the row (writer key) that wrote it
  for (size_t i = 0; i < n; ++i) {
    const st::Row& r = rows[i];
    const std::string key = writerKey(r);
    for (bool high : {false, true}) {
      st::Value v;
      TEST_ASSERT_EQUAL_MESSAGE(int(st::Fault::None), int(st::fromText(r, key, fittingText(r, high).c_str(), v)), key.c_str());
      fake::written.clear();
      std::string err;
      const bool stored = w.set(r.id, key, v, err);
      if (r.id == st::Id::ProviderLimit) {
        TEST_ASSERT_FALSE_MESSAGE(stored, key.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)fake::written.size(), key.c_str());
        continue;
      }
      TEST_ASSERT_TRUE_MESSAGE(stored, (key + ": " + err).c_str());
      TEST_ASSERT_FALSE_MESSAGE(fake::written.empty(), (key + ": no slot written").c_str());
      // mrate is the page's older field of mrate2's setting (one model price): one setting, one slot.
      // ttsVoice and ttsProv are one choice: a voice belongs to its provider (lane E2-SAY1).
      const std::string setting = key == "mrate" ? std::string("mrate2") : key == "ttsProv" ? std::string("ttsVoice") : key;
      for (const std::string& slot : fake::written) {
        const auto it = owner.emplace(slot, setting).first;
        TEST_ASSERT_EQUAL_STRING_MESSAGE(setting.c_str(), it->second.c_str(), ("slot " + slot + " shared").c_str());
      }
      if (unread(r)) continue;
      st::Value back;
      TEST_ASSERT_TRUE_MESSAGE(w.get(r.id, key, back), key.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(v.i, back.i, key.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(v.s.c_str(), back.s.c_str(), key.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(fittingText(r, high).c_str(), agent::settings::currentText(key).c_str(), key.c_str());
    }
  }
}

// Lane E2-SAY1: a voice the speaking provider does not have is not "applied": refused with the ones it has. With the
// provider in the same action it is checked against that one, whatever the order of the two keys.
static void test_a_voice_is_stored_only_when_it_will_be_heard() {
  struct Row { const char *prov, *action, *voice, *why; };
  const Row kRows[] = {
      {"openai", R"({"ttsVoice":"ash"})", "ash", ""},
      {"openai", R"({"ttsVoice":"bella"})", "", "OpenAI has no voice bella. It has: alloy, ash"},
      {"openai", R"({"ttsVoice":"en_paul_neutral"})", "", "OpenAI has no voice en_paul_neutral. It has: alloy, ash"},
      {"mistral", R"({"ttsVoice":"en_paul_neutral"})", "en_paul_neutral", ""},
      {"mistral", R"({"ttsVoice":"alloy"})", "", "This device hasn't read the full list of Mistral's voices. Known here: en_paul_neutral, gb_jane_neutral"},
      {"mistral", R"({"ttsVoice":"ash","ttsProv":"openai"})", "ash", ""},
      {"mistral", R"({"ttsProv":"openai","ttsVoice":"ash"})", "ash", ""},
      {"openai", R"({"ttsVoice":"ash","ttsProv":"mistral"})", "", "This device hasn't read the full list of Mistral's voices. Known here: en_paul_neutral, gb_jane_neutral"}};
  for (const Row& r : kRows) {
    fake::reset();
    fake::put("ttsProv", r.prov);
    ArduinoJson::JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, r.action));
    st::Caller k;
    k.owner = true;
    k.chat = "1001";
    st::Run run;
    st::run(d.as<ArduinoJson::JsonObjectConst>(), k, agent::settings::deviceWriter(), run);
    TEST_ASSERT_FALSE_MESSAGE(run.whole, r.action);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.voice, fake::get("ttsVoice").c_str(), r.action);
    for (const st::Step& s : run.steps)
      if (s.row->id == st::Id::TtsVoice) {
        TEST_ASSERT_EQUAL_MESSAGE(int(*r.why ? st::Outcome::NotSaved : st::Outcome::Applied), int(s.outcome), r.action);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(r.why, s.err.c_str(), r.action);
      }
  }
}

// Lane E2-SAY1: a voice belongs to its provider. One chosen alone, where the stored provider has no key (nobody chose one,
// or its key is gone), is stored with the provider that speaks now; a provider that changes takes the other's voice along.
static void test_a_voice_and_its_provider_are_stored_together() {
  using nimbus::orch::Who;
  using nimbus::orch::whoBit;
  struct Row { uint8_t keys; const char *prov, *voice, *key, *value, *provAfter, *voiceAfter, *why; };
  const uint8_t both = whoBit(Who::OpenAI) | whoBit(Who::Mistral);
  const Row kRows[] = {
      {whoBit(Who::OpenAI), "", "", "ttsVoice", "ash", "openai", "ash", ""},
      {whoBit(Who::Cumulo), "", "", "ttsVoice", "ash", "cumulo", "ash", ""},
      {whoBit(Who::OpenAI), "", "", "ttsVoice", "gb_jane_neutral", "", "", "OpenAI has no voice gb_jane_neutral. It has: alloy, ash"},
      {whoBit(Who::Mistral), "openai", "ash", "ttsVoice", "gb_jane_neutral", "mistral", "gb_jane_neutral", ""},
      {whoBit(Who::OpenAI), "", "ash", "ttsVoice", "", "", "", ""},
      {both, "openai", "ash", "ttsVoice", "alloy", "openai", "alloy", ""},
      {both, "openai", "ash", "ttsProv", "mistral", "mistral", "", ""},
      {both, "openai", "ash", "ttsProv", "openai", "openai", "ash", ""},
      {whoBit(Who::OpenAI), "openai", "ash", "ttsProv", "mistral", "openai", "ash", "That provider has no key on this device."}};
  for (const Row& r : kRows) {
    fake::reset();
    fake::offered = true;
    fake::keys = r.keys;
    if (*r.prov) fake::put("ttsProv", r.prov);
    if (*r.voice) fake::put("ttsVoice", r.voice);
    const std::string at = std::string(r.prov) + "/" + r.voice + " " + r.key + "=" + r.value;
    const st::Row& row = *st::find(r.key);
    st::Value v;
    TEST_ASSERT_EQUAL_MESSAGE(int(st::Fault::None), int(st::fromText(row, r.key, r.value, v)), at.c_str());
    std::string err;
    (void)st::write(row, r.key, v, agent::settings::deviceWriter(), err);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.why, err.c_str(), at.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.provAfter, fake::get("ttsProv").c_str(), at.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(r.voiceAfter, fake::get("ttsVoice").c_str(), at.c_str());
  }
}

// A setter's own refusal is told and stores nothing; a full store is "not saved" for every row.
static void test_a_refused_write_stores_nothing() {
  const st::Writer w = agent::settings::deviceWriter();
  std::string err;
  st::Value v;
  fake::keyed = false;   // no key for the voice provider: refused (the page's rule)
  TEST_ASSERT_EQUAL(int(st::Fault::None), int(st::fromText(*st::find("ttsProv"), "ttsProv", "openai", v)));
  TEST_ASSERT_FALSE(w.set(st::Id::TtsProv, "ttsProv", v, err));
  TEST_ASSERT_FALSE(err.empty());
  TEST_ASSERT_TRUE(fake::slots.empty());
  err.clear();
  v.s = "not-listed";   // a model the provider does not list: refused with the allowed ones
  TEST_ASSERT_FALSE(w.set(st::Id::HeadModel, "orchM_openai", v, err));
  TEST_ASSERT_TRUE_MESSAGE(err.find("gpt-x") != std::string::npos, err.c_str());
  err.clear();
  v.s = "openai:1:2:gpt-z";   // a price for a model the Prices table does not show
  TEST_ASSERT_FALSE(w.set(st::Id::ModelRate, "mrate", v, err));
  TEST_ASSERT_TRUE(fake::slots.empty());
  fake::keyed = true;
  fake::full = true;
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  for (size_t i = 0; i < n; ++i) {
    // A value other than the one in force (an equal one is Unchanged: nothing to write).
    st::Value x, now;
    const bool held = w.get(rows[i].id, writerKey(rows[i]), now);
    st::fromText(rows[i], writerKey(rows[i]), fittingText(rows[i], true).c_str(), x);
    if (held && x.i == now.i && x.s == now.s)
      st::fromText(rows[i], writerKey(rows[i]), fittingText(rows[i], false).c_str(), x);
    std::string e;
    TEST_ASSERT_EQUAL_MESSAGE(int(st::Outcome::NotSaved), int(st::write(rows[i], writerKey(rows[i]), x, w, e)),
                              writerKey(rows[i]).c_str());
  }
}

// E2-ABL1: five settings in one number. A change on the page, which shows the price beside the switch, counts as told; the
// assistant's does not: what is new still waits for its notice. A provider with no key is refused, in the page's words.
static void test_an_ability_is_told_by_the_page_and_never_by_the_assistant() {
  using nimbus::orch::Ability;
  using nimbus::orch::Who;
  const st::Writer page = agent::settings::deviceWriter(), assistant = agent::settings::assistantWriter();
  std::string err;
  st::Value v;
  const st::Row& on = *st::find("searchOn");
  v.i = 0;
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(on, "searchOn", v, assistant, err)));
  TEST_ASSERT_FALSE(nimbus::orch::abilityOn(fake::abil, Ability::Search));
  v.i = 1;
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(on, "searchOn", v, assistant, err)));
  TEST_ASSERT_EQUAL_MESSAGE(0, fake::abil, "off and on again by the assistant leaves the number as it was");
  st::fromText(*st::find("imageBy"), "imageBy", "openai", v);
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(*st::find("imageBy"), "imageBy", v, page, err)));
  TEST_ASSERT_EQUAL(int(Who::OpenAI), int(nimbus::orch::abilityBy(fake::abil, Ability::ImageMake)));
  TEST_ASSERT_EQUAL_HEX32(nimbus::orch::withTold(nimbus::orch::withBy(0, Ability::ImageMake, Who::OpenAI), Ability::ImageMake, Who::OpenAI, true), fake::abil);
  st::fromText(*st::find("imageBy"), "imageBy", "cumulo", v);   // no list of Cumulo's: it cannot be picked
  const uint32_t openai = fake::abil;
  for (const st::Writer& w : {page, assistant}) {
    err.clear();
    TEST_ASSERT_FALSE(w.set(st::Id::ImageBy, "imageBy", v, err));
    TEST_ASSERT_EQUAL_STRING("Cumulo doesn't offer pictures for this key yet.", err.c_str());
    TEST_ASSERT_EQUAL_HEX32(openai, fake::abil);
  }
  TEST_ASSERT_EQUAL_STRING("openai", agent::settings::currentText("imageBy").c_str());
  fake::keyed = false;
  const uint32_t before = fake::abil;
  st::fromText(*st::find("searchBy"), "searchBy", "tavily", v);
  for (const st::Writer& w : {page, assistant}) {
    err.clear();
    TEST_ASSERT_FALSE(w.set(st::Id::SearchBy, "searchBy", v, err));
    TEST_ASSERT_EQUAL_STRING("There's no Tavily key yet. Add one under Assistant > Abilities.", err.c_str());
    TEST_ASSERT_EQUAL(before, fake::abil);
  }
  st::fromText(*st::find("imageBy"), "imageBy", "auto", v);   // back to automatic needs no key
  TEST_ASSERT_TRUE(page.set(st::Id::ImageBy, "imageBy", v, err));
}

// A fresh device: nothing stored. Every row reads either its built-in value or nothing (never a value its own row
// refuses), and the first change is written.
static void test_a_fresh_device_reads_defaults_and_takes_the_first_change() {
  const st::Writer w = agent::settings::deviceWriter();
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  for (size_t i = 0; i < n; ++i) {
    st::Value v;
    if (!w.get(rows[i].id, writerKey(rows[i]), v)) continue;
    if (rows[i].kind == st::Kind::Text || rows[i].kind == st::Kind::Choice) continue;   // read through the row
    int32_t lo = 0, hi = 0;
    st::rangeOf(rows[i], writerKey(rows[i]), lo, hi);
    TEST_ASSERT_TRUE_MESSAGE(v.i >= lo && v.i <= hi, writerKey(rows[i]).c_str());
  }
  TEST_ASSERT_EQUAL_STRING("", agent::settings::currentText("rates").c_str());   // a price is never read back
  TEST_ASSERT_TRUE(agent::settings::applyConfirmed("loopDeadline", "120"));
  TEST_ASSERT_EQUAL_STRING("120", agent::settings::currentText("loopDeadline").c_str());
  TEST_ASSERT_FALSE(agent::settings::applyConfirmed("loopDeadline", "12"));   // out of range: never stored
  TEST_ASSERT_FALSE(agent::settings::applyConfirmed("tgToken", "x"));         // no row: never stored
  TEST_ASSERT_EQUAL_STRING("120", agent::settings::currentText("loopDeadline").c_str());
}

// The Tune page's Set (and the assistant's) with the very value the battery mode gives: the override is still made,
// so a later battery-mode change keeps it (the page always pinned it); a read still shows the value in force.
static void test_a_param_set_to_its_preset_value_is_pinned() {
  const st::Writer w = agent::settings::deviceWriter();
  fake::cfg.setProfile(nimbus::ProfileId::Balanced);
  const int32_t preset = fake::cfg.effective(nimbus::Param::RingBrightness);
  fake::cfg.setProfile(nimbus::ProfileId::Desk);
  TEST_ASSERT_NOT_EQUAL(preset, fake::cfg.effective(nimbus::Param::RingBrightness));   // the presets differ
  fake::cfg.setProfile(nimbus::ProfileId::Balanced);
  st::Value v, shown;
  v.i = preset;
  std::string err;
  TEST_ASSERT_TRUE(w.shown(st::Id::Param, "p_1", shown));   // the value in force, read before any pin
  TEST_ASSERT_EQUAL(preset, shown.i);
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(*st::find("p_1"), "p_1", v, w, err)));
  fake::drain();
  TEST_ASSERT_TRUE(fake::cfg.hasOverride(nimbus::Param::RingBrightness));
  fake::cfg.setProfile(nimbus::ProfileId::Desk);
  TEST_ASSERT_EQUAL(preset, fake::cfg.effective(nimbus::Param::RingBrightness));   // kept across the battery mode
  TEST_ASSERT_EQUAL(int(st::Outcome::Unchanged), int(st::write(*st::find("p_1"), "p_1", v, w, err)));   // pinned
}

// A confirmed price stores exactly the figures its proposal showed (confirmWords reads the same text): every cache
// price of mrate2, the per-1,000-calls price of rates.
static void test_a_confirmed_price_stores_exactly_the_shown_figures() {
  const std::string m2 = "openai:3000000:15000000:300000:3750000:6000000:gpt-x";
  std::string what, to;
  TEST_ASSERT_TRUE(st::confirmWords("mrate2", m2, what, to));
  TEST_ASSERT_TRUE(agent::settings::applyConfirmed("mrate2", m2));
  TEST_ASSERT_EQUAL_STRING("3000000:15000000:300000:3750000:6000000", fake::get("mrate:openai:gpt-x").c_str());
  for (const char* shown : {"$3.00 in", "$15.00 out", "cache read $0.30", "cache write $3.75", "$6.00 (1 hour)"})
    TEST_ASSERT_TRUE_MESSAGE(to.find(shown) != std::string::npos, (std::string(shown) + " not in: " + to).c_str());
  TEST_ASSERT_TRUE(st::confirmWords("rates", "openai:300:1500:10", what, to));
  TEST_ASSERT_TRUE(agent::settings::applyConfirmed("rates", "openai:300:1500:10"));
  TEST_ASSERT_EQUAL_STRING("300:1500:10", fake::get("rates:openai").c_str());
  TEST_ASSERT_TRUE_MESSAGE(to.find("$0.10 per 1,000 calls") != std::string::npos, to.c_str());
}

// Review of dd50d2f3d: a later key of one action, or a page post before the drain, compares with what an earlier one
// STAGED (not drained yet): {"revert_overrides":true,"p_1":40} and {"clr_1":true,"p_1":40} keep the pin at 40 (the
// base's later Set won the overlay); the page's battery mode Desk then back to the old one before a drain ends on the old.
static void test_a_later_key_compares_with_what_an_earlier_one_staged() {
  const st::Writer w = agent::settings::deviceWriter();
  st::Caller owner;
  owner.owner = true;
  owner.chat = "1001";
  for (const char* action : {R"({"revert_overrides":true,"p_1":40})", R"({"clr_1":true,"p_1":40})"}) {
    fake::reset();
    fake::cfg.setOverride(nimbus::Param::RingBrightness, 40);   // pinned at 40 already
    ArduinoJson::JsonDocument d;
    deserializeJson(d, action);
    st::Run out;
    st::run(d.as<ArduinoJson::JsonObjectConst>(), owner, w, out);
    TEST_ASSERT_FALSE_MESSAGE(out.whole, action);
    TEST_ASSERT_EQUAL_MESSAGE(int(st::Outcome::Applied), int(out.steps[1].outcome), action);
    fake::drain();
    TEST_ASSERT_TRUE_MESSAGE(fake::cfg.hasOverride(nimbus::Param::RingBrightness), action);
    TEST_ASSERT_EQUAL_MESSAGE(40, fake::cfg.effective(nimbus::Param::RingBrightness), action);
  }
  // A read after a Clear staged in the same pass shows the battery mode's value, not the pin the drain will lift.
  fake::reset();
  fake::cfg.setOverride(nimbus::Param::RingBrightness, 40);
  st::Value on, shown;
  on.i = 1;
  std::string e;
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(*st::find("clr_1"), "clr_1", on, w, e)));
  TEST_ASSERT_TRUE(w.shown(st::Id::Param, "p_1", shown));
  TEST_ASSERT_EQUAL(nimbus::presetValue(fake::cfg.profile(), nimbus::Param::RingBrightness), shown.i);
  TEST_ASSERT_NOT_EQUAL(40, shown.i);
  fake::reset();
  st::Value desk, balanced;
  st::fromText(*st::find("profile"), "profile", "desk", desk);
  st::fromText(*st::find("profile"), "profile", "balanced", balanced);
  std::string err;
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(*st::find("profile"), "profile", desk, w, err)));
  TEST_ASSERT_EQUAL(int(st::Outcome::Applied), int(st::write(*st::find("profile"), "profile", balanced, w, err)));
  fake::drain();
  TEST_ASSERT_EQUAL(1, fake::userProf);   // Balanced, as posted last
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_row_has_one_setter_and_reads_back_what_it_stored);
  RUN_TEST(test_a_voice_is_stored_only_when_it_will_be_heard);
  RUN_TEST(test_a_voice_and_its_provider_are_stored_together);
  RUN_TEST(test_a_refused_write_stores_nothing);
  RUN_TEST(test_an_ability_is_told_by_the_page_and_never_by_the_assistant);
  RUN_TEST(test_a_fresh_device_reads_defaults_and_takes_the_first_change);
  RUN_TEST(test_a_param_set_to_its_preset_value_is_pinned);
  RUN_TEST(test_a_confirmed_price_stores_exactly_the_shown_figures);
  RUN_TEST(test_a_later_key_compares_with_what_an_earlier_one_staged);
  return UNITY_END();
}
