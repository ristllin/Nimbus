// orch_settings_table - every setting of the owner's web page, classed for the assistant (lane E2-SET1). See
// nimbus/orch/settings_table.h and docs/settings-classes.md (the owner's words for each class and reason).
#include "nimbus/orch/settings_table.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>

#include "nimbus/device_identity.h"      // identity::sanitizeName
#include "nimbus/orch/day_start.h"        // day::parseStart, day::kSettingKey
#include "nimbus/orch/device_actions.h"   // isProtectedConfigKey: the credential backstop
#include "nimbus/orch/model_ledger.h"     // parseModelRateField
#include "nimbus/orch/spend_ceiling.h"    // SpendCeiling::kMinLimitMicro: a cap is 0 (none) or at least 1 USD
#include "nimbus/orch/posix_tz.h"         // posixTzError, kDevTzMax
#include "nimbus/orch/provider_slots.h"   // isProviderSlug
#include "nimbus/orch/tx/budget.h"        // the engine-2 settings' fields and bounds
#include "nimbus/profile.h"               // paramMeta, kParamCount
#include "nimbus/theme.h"                 // themeIndexOf, themeAt

namespace nimbus {
namespace orch {
namespace settings {

namespace {

namespace tx = nimbus::orch::tx;
using C = Class;
using K = Kind;
using Ck = Check;
using T = Tighten;

constexpr int32_t kCentsMax = 10000000;   // 100,000 USD, the spend figures' top (E2-SPD1)
constexpr int32_t kCapMinCents = (int32_t)(SpendCeiling::kMinLimitMicro / 10000ULL);

// The assistant may change these (docs/settings-classes.md has each row's reason).
const Row kRows[] = {
    // ---- Open: looks and comfort ----
    {"profile", 0, 2, Id::Profile, K::Choice, C::Open, Ck::None, T::Every, 0},
    {"clockSync", 1, 1, Id::ClockSync, K::Bool, C::Open, Ck::None, T::Every, kAction},
    {"scrFlip", 0, 1, Id::ScrFlip, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"lbRing", 0, 1, Id::LbRing, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"p_0", 0, 2, Id::Param, K::Choice, C::Open, Ck::None, T::Every, 0},
    {"p_1", 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    // p_2 to p_6 (ring rate, the attention LED's index, hue, motion and period) are the device menu's only: kNever.
    {"p_7", 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_8", 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_11", 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"clr_", 1, 1, Id::ParamClear, K::Bool, C::Open, Ck::None, T::Every, kPrefix},
    {"sfxVol", 0, 100, Id::SfxVol, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxLvlN", 0, 3, Id::SfxLvlN, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxLvlO", 0, 3, Id::SfxLvlO, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxTheme", 0, 0, Id::SfxTheme, K::Choice, C::Open, Ck::None, T::Every, kNames},
    {"theme", 1, 16, Id::Theme, K::Text, C::Open, Ck::Theme, T::Every, 0},
    // ---- Attended: the owner writing now ----
    // The telemetry period (0 = off) and the low-battery Telegram ping are protection (power_manager.cpp): the owner's
    // own words only; so is the Tune revert, which lifts every pin (the ping's among them). clr_<n> follows p_<n>.
    {"p_9", 0, 0, Id::Param, K::Param, C::Attended, Ck::None, T::Every, 0},
    {"p_10", 0, 0, Id::Param, K::Param, C::Attended, Ck::None, T::Every, 0},
    {"revert_overrides", 1, 1, Id::RevertOverrides, K::Bool, C::Attended, Ck::None, T::Every, kAction},
    {"saverMin", 0, 1440, Id::SaverMin, K::Int, C::Attended, Ck::None, T::Every, 0},   // 0: the screen never rests
    {"lbSaver", 0, 1, Id::LbSaver, K::Bool, C::Attended, Ck::None, T::Every, 0},       // off: no Dark on low battery
    {"devName", 0, 24, Id::DevName, K::Text, C::Attended, Ck::DevName, T::Every, 0},
    {"devTz", 0, (int32_t)kDevTzMax, Id::DevTz, K::Text, C::Attended, Ck::Tz, T::Every, 0},
    {day::kSettingKey, 0, 5, Id::DayStart, K::Text, C::Attended, Ck::DayStart, T::Every, 0},
    {"quiet_end", 5, 5, Id::QuietEnd, K::Text, C::Attended, Ck::Clock, T::Every, 0},   // 22:00: no quiet hours
    {"sleepOvr", 0, 1, Id::SleepOvr, K::Bool, C::Attended, Ck::None, T::Every, kRisk},
    {"brightOvr", 0, 1, Id::BrightOvr, K::Bool, C::Attended, Ck::None, T::Every, kRisk},
    {"ttsOn", 0, 1, Id::TtsOn, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"ttsVoice", 0, 40, Id::TtsVoice, K::Text, C::Attended, Ck::None, T::Every, 0},
    {"ttsProv", 0, 2, Id::TtsProv, K::Choice, C::Attended, Ck::VoiceProv, T::Every, kNames},
    {"sttProv", 0, 2, Id::SttProv, K::Choice, C::Attended, Ck::VoiceProv, T::Every, kNames},
    // Web search, pictures and listening: on or off, and whose key does it (a provider with a key; auto: the device's own
    // order). Spoken replies keep ttsOn and ttsProv, listening keeps sttProv.
    {"searchOn", 0, 1, Id::SearchOn, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"searchBy", 0, 6, Id::SearchBy, K::Choice, C::Attended, Ck::None, T::Every, kNames},
    {"imageOn", 0, 1, Id::ImageOn, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"imageBy", 0, 2, Id::ImageBy, K::Choice, C::Attended, Ck::None, T::Every, kNames},
    {"voiceInOn", 0, 1, Id::VoiceInOn, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"orchM_", 0, 128, Id::HeadModel, K::Text, C::Attended, Ck::ModelPick, T::Every, kPrefix},
    {"subM_", 0, 128, Id::SubModel, K::Text, C::Attended, Ck::ModelPick, T::Every, kPrefix},
    {"subPrio", 1, 64, Id::SubPrio, K::Text, C::Attended, Ck::Priority, T::Every, 0},
    {"midFail", 0, 1, Id::MidFail, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"orchTrace", 0, 1, Id::OrchTrace, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"loopRounds", 1, 32, Id::LoopRounds, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingRecentTokens, (int32_t)tx::kRecentTokensMin, (int32_t)tx::kRecentTokensMax,
     Id::E2Setting, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingSummaryTokens, (int32_t)tx::kSummaryTokensMin, (int32_t)tx::kSummaryTokensMax,
     Id::E2Setting, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingMaxRounds, tx::kMaxRoundsMin, tx::kMaxRoundsMax, Id::E2Setting, K::Int, C::Attended,
     Ck::None, T::Every, 0},
    {tx::kSettingHardTimeS, (int32_t)tx::kHardTimeMinS, (int32_t)tx::kHardTimeMaxS, Id::E2Setting,
     K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingCacheMin, 0, 0, Id::E2Setting, K::Choice, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingPhotosInView, tx::kPhotosInViewMin, tx::kPhotosInViewMax, Id::E2Setting,
     K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingSuggest, 0, 1, Id::E2Setting, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"custModel", 0, 128, Id::CustModel, K::Text, C::Attended, Ck::None, T::Every, 0},
    {"capProbe", 0, 2, Id::CapProbe, K::Choice, C::Attended, Ck::None, T::Every, 0},
    {"capProbeH", 1, 168, Id::CapProbeH, K::Int, C::Attended, Ck::None, T::Every, 0},
    // E2-SPD1's figures in USD cents (device.control: its spendControl, before this table); 0 = the built-in warning.
    {"dailyWarn", 0, kCentsMax, Id::SpendFigure, K::Int, C::Attended, Ck::None, T::Every, kMoney},
    {"monthWarn", 0, kCentsMax, Id::SpendFigure, K::Int, C::Attended, Ck::None, T::Every, kMoney},
    // ---- Confirm: money; a tightening applies at once ----
    {"spendCeil", 0, kCentsMax, Id::SpendFigure, K::Int, C::Confirm, Ck::Cap, T::Lower, kMoney},
    {"dailyCap", 0, kCentsMax, Id::SpendFigure, K::Int, C::Confirm, Ck::Cap, T::Lower, kMoney},
    {"budget", 3, 40, Id::ProviderLimit, K::Text, C::Confirm, Ck::ProviderCents, T::Every, kMoney},
    {"rates", 7, 64, Id::Rates, K::Text, C::Confirm, Ck::Rates, T::Every, kMoney},
    {"mrate", 7, 160, Id::ModelRate, K::Text, C::Confirm, Ck::ModelRate, T::Every, kMoney},
    {"mrate2", 13, 160, Id::ModelRate, K::Text, C::Confirm, Ck::ModelRate, T::Every, kMoney},
    {"loopDeadline", 30, 3600, Id::LoopDeadline, K::Int, C::Confirm, Ck::None, T::Lower, kMoney},
};

// The rare columns, by key: the assistant's older name for a row, and a choice row's choices ("a|b|c").
struct Named {
  const char* key;
  const char* text;
};
const Named kAliases[] = {
    {"p_0", "posture"},
    {"p_1", "ledBrightness"},
    {"p_11", "attnHoldMs"},
    {day::kSettingKey, "dayStart"},
    {"quiet_end", "quietEnd"},
    {"subPrio", "priority"},
    {tx::kSettingCacheMin, "cacheMin"},
    {tx::kSettingPhotosInView, "photosInView"},
    {tx::kSettingSuggest, "suggest"},
};
const Named kChoices[] = {
    {"profile", "battery_saver|balanced|desk"},
    {"p_0", "dark|calm|full"},
    {"sfxTheme", "pulse"},
    {"ttsProv", "mistral|openai|cumulo"},
    {"sttProv", "mistral|openai|cumulo"},
    {"searchBy", "auto|cumulo|openai|anthropic|mistral|zai|tavily"},
    {"imageBy", "auto|cumulo|openai"},
    {tx::kSettingCacheMin, "5|60"},
    {"capProbe", "off|passive|active"},
};

template <size_t N>
const char* namedOf(const Named (&table)[N], const char* key) {
  for (const Named& n : table)
    if (!std::strcmp(n.key, key)) return n.text;
  return nullptr;
}

// Not from the chat: the web page's only (and the p_2..p_6, routine caps and fallback rules no page control posts:
// Why::NoPage, POST /api/orch and POST /api/fallbacks take them). Keys ending in "Key" and the older protected names
// are refused by isProtectedConfigKey too. The keys are the page handlers' own literals (the linker keeps one copy).
const NeverRow kNever[] = {
    {"mode", Why::Mode}, {"sleepMv", Why::Battery}, {"wakeMv", Why::Battery}, {"battRtop", Why::Battery},
    {"battRbot", Why::Battery}, {"battCapMah", Why::Battery}, {"battChem", Why::Battery},
    {"battCells", Why::Battery}, {"battCurve", Why::Battery}, {"battMon", Why::Battery}, {"autoUpd", Why::Updates},
    {"usbCfm", Why::Updates}, {"tchCal", Why::Hardware}, {"scrModel", Why::Hardware}, {"orchHost", Why::Routing},
    {"provPrio", Why::Routing}, {"custBase", Why::Routing}, {"custConv", Why::Routing},
    {"cumuloBase", Why::Routing}, {"sysPrompt", Why::Directive}, {"orchLoop", Why::Security},
    {"codeSbx", Why::Security}, {"tlsSlots", Why::Security}, {"tlsVerify", Why::Security},
    {"fetchPol", Why::Security}, {"modInbound", Why::Moderation}, {"modOutbound", Why::Moderation},
    {"modInjection", Why::Moderation}, {"compactKB", Why::NoEffect}, {"loopRescap", Why::NoEffect},
    {"loopTotcap", Why::NoEffect}, {"max_vectors", Why::NoEffect}, {"retrieval_count", Why::NoEffect},
    {"relevance_threshold", Why::NoEffect}, {"mmr_lambda", Why::NoEffect}, {"decay_factor", Why::NoEffect},
    {"recency_half_life_hours", Why::NoEffect}, {"max_context_bytes", Why::NoEffect}, {"tgToken", Why::Keys},
    {"clr_tgToken", Why::Keys}, {"tgAllow", Why::People}, {"p_2", Why::NoPage}, {"p_3", Why::NoPage},
    {"p_4", Why::NoPage}, {"p_5", Why::NoPage}, {"p_6", Why::NoPage}, {"loopMaxCnt", Why::NoPage},
    {"loopMinIvl", Why::NoPage}, {"loopFires", Why::NoPage}, {"loopTokens", Why::NoPage},
    {"loopDevTok", Why::NoPage}, {"loopDevFir", Why::NoPage}, {"fallbacks", Why::NoPage}, {"convReset", Why::Erase},
    {"clearConv", Why::Erase}, {"clearMem", Why::Erase},
};
constexpr size_t kNeverCount = sizeof(kNever) / sizeof(kNever[0]);

bool allDigits(const std::string& s, size_t from = 0) {
  if (from >= s.size()) return false;
  for (size_t i = from; i < s.size(); ++i)
    if (!std::isdigit((unsigned char)s[i])) return false;
  return true;
}

// A param the page curates: its p_<n> row, read directly (not through find, which calls prefixMatches: no cycle on
// the tg_poll stack).
// `num` is the param's number as text ("11" names p_11).
const Row* paramRow(const char* num) {
  for (const Row& r : kRows)
    if (r.id == Id::Param && !std::strcmp(r.key + 2, num)) return &r;
  return nullptr;
}

// The row whose class a key takes: clr_<n> takes its param's (lifting a protection pin is as guarded as setting it).
const Row& classRow(const Row& r, const std::string& key) {
  const Row* p = r.id == Id::ParamClear && key.size() > 4 ? paramRow(key.c_str() + 4) : nullptr;
  return p ? *p : r;
}

// A prefix row's suffix: a param number (clr_<n>) or a provider slug (orchM_<p>, subM_<p>).
bool prefixMatches(const Row& r, const std::string& key) {
  const size_t n = std::strlen(r.key);
  if (key.size() <= n || key.compare(0, n, r.key) != 0) return false;
  // clr_<n>: a param the page curates (it has its p_<n> row).
  if (r.id == Id::ParamClear) return allDigits(key, n) && key.size() - n <= 2 && paramRow(key.c_str() + n) != nullptr;
  return isProviderSlug(key.c_str() + n);
}

// A provider a price or a limit may name: a slot, the custom endpoint or Tavily.
bool pricedProvider(const std::string& p) { return isProviderSlug(p.c_str()) || p == "custom" || p == "tavily"; }

// A whole number in int32, optional leading '-' (the page's text and nothing else).
bool parseInt(const char* text, int32_t& out) {
  if (!text) return false;
  const char* p = text + (text[0] == '-');
  if (!*p || std::strlen(p) > 10) return false;
  for (const char* q = p; *q; ++q)
    if (!std::isdigit((unsigned char)*q)) return false;
  const long long v = std::strtoll(text, nullptr, 10);
  if (v < INT32_MIN || v > INT32_MAX) return false;
  out = (int32_t)v;
  return true;
}

Fault inRange(const Row& r, const std::string& key, int32_t v, Value& out) {
  int32_t lo = 0, hi = 0;
  rangeOf(r, key, lo, hi);
  if (v < lo || v > hi) return Fault::Range;
  if (r.check == Ck::Cap && v != 0 && v < kCapMinCents) return Fault::Range;   // a cap: none, or at least 1 USD
  out.i = v;
  return Fault::None;
}

// The choice named `name`, or (name null) the one `number` names: a numeric choice's own value, else its index. Its
// name and value into `out`.
Fault choiceOf(const Row& r, const char* name, int32_t number, Value& out) {
  const char* p = choicesOf(r);
  for (int n = 0; p && *p; ++n) {
    const char* e = std::strchr(p, '|');
    const std::string c(p, e ? size_t(e - p) : std::strlen(p));
    const bool numeric = std::isdigit((unsigned char)c[0]);
    const int32_t value = numeric ? std::atoi(c.c_str()) : n;
    if (name ? c == name : value == number) {
      out.s = c;
      out.i = value;
      return Fault::None;
    }
    p = e ? e + 1 : nullptr;
  }
  return Fault::Choice;
}

bool printable(const std::string& s) {
  for (char ch : s)
    if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E) return false;
  return true;
}

bool modelRateRead(const std::string& key, const std::string& s) {
  ModelRateField f;
  return parseModelRateField(s, f, key == "mrate2") && pricedProvider(f.prov);
}

// The Text row's own rule; Priority cleans `s` in place.
bool checkText(const Row& r, const std::string& key, std::string& s) {
  std::string prov;
  uint32_t a = 0, b = 0, c = 0;
  uint64_t cents = 0;
  uint16_t minutes = 0;
  switch (r.check) {
    case Ck::DevName:       return identity::sanitizeName(s) == s;
    case Ck::Tz:            return posixTzError(s).empty();
    case Ck::DayStart:      return s.empty() || day::parseStart(s.c_str(), minutes) == nullptr;
    case Ck::Clock:         return day::parseStart(s.c_str(), minutes) == nullptr;
    case Ck::Theme:         return themeAt(themeIndexOf(s)) == s;
    case Ck::Priority:      s = priorityList(s); return !s.empty();
    case Ck::ModelRate:     return modelRateRead(key, s);
    case Ck::Rates:         return parseProviderRates(s, prov, a, b, c);
    case Ck::ProviderCents: return parseProviderCents(s, prov, cents);
    default:                return true;   // None, and the device's own checks (ModelPick, VoiceProv)
  }
}

Fault textValue(const Row& r, const std::string& key, const std::string& text, Value& out) {
  if (text.size() > (size_t)r.max || text.size() < (size_t)r.min) return Fault::Length;
  if (!printable(text)) return Fault::Text;
  std::string s = text;
  if (!checkText(r, key, s)) return Fault::Check;
  out.s = s;
  return Fault::None;
}

bool sameValue(const Row& r, const Value& a, const Value& b) { return r.kind == K::Text ? a.s == b.s : a.i == b.i; }

// The key the writer takes: the row's own (an alias names the row), or the prefixed key as given.
std::string writerKey(const Row& r, const std::string& given) { return (r.flags & kPrefix) ? given : std::string(r.key); }

}  // namespace

const char* aliasOf(const Row& r) { return namedOf(kAliases, r.key); }
const char* choicesOf(const Row& r) { return namedOf(kChoices, r.key); }

const Row* rows(size_t& count) {
  count = sizeof(kRows) / sizeof(kRows[0]);
  return kRows;
}

size_t neverCount() { return kNeverCount; }

NeverRow neverRow(size_t i) { return kNever[i < kNeverCount ? i : 0]; }

const Row* find(const std::string& key) {
  for (const Row& r : kRows) {
    if (r.flags & kPrefix) {
      if (prefixMatches(r, key)) return &r;
    } else if (key == r.key || (aliasOf(r) && key == aliasOf(r))) {
      return &r;
    }
  }
  return nullptr;
}

bool never(const std::string& key, Why& why) {
  for (const NeverRow& n : kNever)
    if (key == n.key) { why = n.why; return true; }
  if (!isProtectedConfigKey(key.c_str())) return false;
  why = Why::Keys;
  return true;
}

int paramIndex(const Row& r, const std::string& key) {
  if (r.id == Id::Param) return std::atoi(r.key + 2);
  if (r.id == Id::ParamClear && prefixMatches(r, key)) return std::atoi(key.c_str() + std::strlen(r.key));
  return -1;
}

void rangeOf(const Row& r, const std::string& key, int32_t& min, int32_t& max) {
  min = r.min;
  max = r.max;
  if (r.kind != K::Param) return;
  const ParamMeta m = paramMeta(Param(paramIndex(r, key)));
  min = m.min;
  max = m.max;
}

Fault fromJson(const Row& r, const std::string& key, ArduinoJson::JsonVariantConst v, Value& out) {
  switch (r.kind) {
    case K::Bool:
      if (!v.is<bool>()) return Fault::Type;
      return inRange(r, key, v.as<bool>() ? 1 : 0, out);
    case K::Int:
    case K::Param:
      if (!v.is<int32_t>()) return Fault::Type;
      return inRange(r, key, v.as<int32_t>(), out);
    case K::Choice:
      if (v.is<const char*>()) return choiceOf(r, v.as<const char*>(), 0, out);
      if (v.is<int32_t>() && !(r.flags & kNames)) return choiceOf(r, nullptr, v.as<int32_t>(), out);
      return Fault::Type;
    case K::Text:
      if (!v.is<const char*>()) return Fault::Type;
      return textValue(r, key, v.as<const char*>(), out);
  }
  return Fault::Type;
}

Fault fromText(const Row& r, const std::string& key, const char* text, Value& out) {
  const std::string t = text ? text : "";
  int32_t v = 0;
  switch (r.kind) {
    case K::Bool:
      if (t == "1" || t == "true") return inRange(r, key, 1, out);
      if (t == "0" || t == "false") return inRange(r, key, 0, out);
      return Fault::Type;
    case K::Int:
    case K::Param:
      return parseInt(t.c_str(), v) ? inRange(r, key, v, out) : Fault::Type;
    case K::Choice:
      return parseInt(t.c_str(), v) && !(r.flags & kNames) ? choiceOf(r, nullptr, v, out) : choiceOf(r, t.c_str(), 0, out);
    case K::Text:
      return textValue(r, key, t, out);
  }
  return Fault::Type;
}

std::string priorityList(const std::string& raw) {
  std::string out, tok;
  int depth = 0;   // inside "( ... )": dropped (a model echoing "(paused now: ...)" still names its providers)
  for (size_t i = 0; i <= raw.size(); ++i) {
    const char ch = i < raw.size() ? raw[i] : ',';
    if (ch == '(' || ch == ')') depth += ch == '(' ? 1 : (depth ? -1 : 0);
    else if (ch != ',') { if (!depth && ch != ' ' && ch != '\t') tok += (char)std::tolower((unsigned char)ch); }
    else {
      const bool known = isProviderSlug(tok.c_str()) || tok == "custom";
      if (known && ("," + out + ",").find("," + tok + ",") == std::string::npos) out += (out.empty() ? "" : ",") + tok;
      tok.clear();
    }
  }
  return out;
}

bool parseProviderRates(const std::string& text, std::string& prov, uint32_t& in, uint32_t& out, uint32_t& calls) {
  static constexpr uint64_t kMax = UINT32_MAX / 10000;   // the page's bound (E2-PRC1 re-check 3)
  const size_t a = text.find(':'), b = a == std::string::npos ? a : text.find(':', a + 1);
  const size_t c = b == std::string::npos ? b : text.find(':', b + 1);
  if (c == std::string::npos || text.find(':', c + 1) != std::string::npos) return false;
  const std::string f[3] = {text.substr(a + 1, b - a - 1), text.substr(b + 1, c - b - 1), text.substr(c + 1)};
  for (const std::string& s : f)
    if (!allDigits(s) || s.size() > 10 || std::strtoull(s.c_str(), nullptr, 10) > kMax) return false;
  prov = text.substr(0, a);
  if (!pricedProvider(prov)) return false;
  in = (uint32_t)std::strtoul(f[0].c_str(), nullptr, 10);
  out = (uint32_t)std::strtoul(f[1].c_str(), nullptr, 10);
  calls = (uint32_t)std::strtoul(f[2].c_str(), nullptr, 10);
  return true;
}

bool parseProviderCents(const std::string& text, std::string& prov, uint64_t& cents) {
  const size_t a = text.find(':');
  if (a == std::string::npos || !allDigits(text, a + 1) || text.size() - a - 1 > 8) return false;
  prov = text.substr(0, a);
  if (!pricedProvider(prov)) return false;
  cents = std::strtoull(text.c_str() + a + 1, nullptr, 10);
  return cents <= (uint64_t)kCentsMax;
}

namespace {

// Figures appended in turn, each followed by its words ("$3.00" " in and "...); from index `share` on, a figure 0
// reads "the usual share" (a cache price: the provider's share of the input price).
void appendFigures(std::string& to, const uint64_t* micro, const char* const* after, size_t n, size_t share) {
  for (size_t i = 0; i < n; ++i) {
    if (i >= share && !micro[i]) to += "the usual share";
    else to += formatUsd(micro[i]);
    to += after[i];
  }
}

// Every figure the write stores: input and output per million tokens, and with mrate2 the three cache prices (mrate
// keeps the cache prices the model has).
bool modelRateWords(const std::string& key, const std::string& value, std::string& what, std::string& to) {
  static const char* const kAfter[] = {" in and ", " out per million tokens", ", cache read ", ", cache write ",
                                       " (5 minutes) and ", " (1 hour)"};
  ModelRateField f;
  const bool cache = key == "mrate2";
  if (!parseModelRateField(value, f, cache)) return false;
  what = "the price of ";
  what += f.model;
  what += " (";
  what += f.prov;
  what += ')';
  // The figures in order; the words after each (mrate2: the output's words, then ", cache read " before the first cache
  // price): in, out, cache read, 5-minute write, 1-hour write.
  const uint64_t m[] = {f.microIn, f.microOut, f.microCacheR, f.microCacheW5m, f.microCacheW1h};
  to.clear();
  appendFigures(to, m, kAfter, 2, 2);
  if (cache) {
    to += kAfter[2];
    appendFigures(to, m + 2, kAfter + 3, 3, 0);
  }
  return true;
}

}  // namespace

bool confirmWords(const std::string& key, const std::string& value, std::string& what, std::string& to) {
  std::string prov;
  uint32_t in = 0, out = 0, calls = 0;
  if (key == "mrate" || key == "mrate2") return modelRateWords(key, value, what, to);
  if (key == "rates" && parseProviderRates(value, prov, in, out, calls)) {
    static const char* const kAfter[] = {" in and ", " out per million tokens and ", " per 1,000 calls"};
    const uint64_t m[] = {in * 10000ULL, out * 10000ULL, calls * 10000ULL};
    what = "the price of other ";
    what += prov;
    what += " models";
    to.clear();
    appendFigures(to, m, kAfter, 3, 3);
    return true;
  }
  int32_t s = 0;
  if (key == "loopDeadline" && parseInt(value.c_str(), s)) {
    what = "the time limit of one turn";
    to = std::to_string(s) + " seconds";
    return true;
  }
  return false;
}

std::string changeRecord(const Row& r, const std::string& key, const Value& v) {
  // A prefix row by the key it was given (orchM_openai, subM_mistral); clr_<n> by its param's own name.
  std::string out = (r.flags & kPrefix) ? key : std::string(knownName(r));
  if (r.id == Id::ParamClear) {
    out = knownName(classRow(r, key));
    out += " back to the battery mode's value";
  } else {
    out += " set to ";
    if (r.kind == K::Text) out += '"';
    out += r.kind == K::Bool ? (v.i ? "on" : "off") : valueText(r, v);
    if (r.kind == K::Text) out += '"';
  }
  out += " by the assistant";
  return out;
}

std::string valueText(const Row& r, const Value& v) {
  if (r.kind == K::Text) return v.s;
  if (r.kind == K::Choice) return v.s;
  return std::to_string(v.i);
}

namespace {
bool openRow(const char* key) {
  const Row* r = find(key);
  return r && classRow(*r, key).cls == C::Open;
}
}  // namespace

// Every field the tool reads: the keyed form's key (a read when it has no value) and every other field beside it,
// which the tool keeps (knobForm), so one Your-message field beside an Open key makes the action not ambient.
bool allOpen(ArduinoJson::JsonObjectConst cfg) {
  const bool keyed = cfg["key"].is<const char*>();
  bool any = keyed;
  if (keyed && !cfg["value"].isNull() && !openRow(cfg["key"].as<const char*>())) return false;
  for (ArduinoJson::JsonPairConst kv : cfg) {
    const char* k = kv.key().c_str();
    if (!std::strcmp(k, "type") || (keyed && (!std::strcmp(k, "key") || !std::strcmp(k, "value")))) continue;
    if (!openRow(k)) return false;
    any = true;
  }
  return any;
}

bool loosens(const Row& r, const Value& now, const Value& next) {
  if (r.cls != C::Confirm || sameValue(r, now, next)) return false;
  switch (r.tighten) {
    case T::Lower: return next.i == 0 || (now.i != 0 && next.i > now.i);
    default:       return true;   // Every
  }
}

Verdict decide(const Row& r, const Caller& c, bool loosening, Refusal& why) {
  why = !c.owner                              ? Refusal::NotOwner
        : c.group                             ? Refusal::Group
        : r.cls == C::Open                    ? Refusal::None
        : c.unattended                        ? Refusal::Unattended
        : c.outside                           ? Refusal::Outside
        : (r.flags & kMoney) && c.voice       ? Refusal::Spoken
        : (r.flags & kMoney) && c.chat.empty() ? Refusal::NoChat
                                              : Refusal::None;
  if (why != Refusal::None) return Verdict::Refuse;
  return r.cls == C::Confirm && loosening ? Verdict::Propose : Verdict::Apply;
}

bool paramValue(const nimbus::Config& c, int param, Staged staged, int32_t stagedV, bool inForce, int32_t& out) {
  if (param < 0 || param >= kParamCount) return false;
  const Param p = (Param)param;
  if (staged == Staged::Set) {
    out = stagedV;   // the pin the drain makes
    return true;
  }
  const bool pinned = staged == Staged::None && c.hasOverride(p);
  if (!(inForce || pinned)) return false;
  out = staged == Staged::Clear ? presetValue(c.profile(), p) : c.effective(p);   // a staged Clear: the mode's value
  return true;
}

Outcome write(const Row& r, const std::string& key, const Value& v, const Writer& w, std::string& err) {
  Value now;
  if (w.get && w.get(r.id, key, now) && sameValue(r, now, v)) return Outcome::Unchanged;
  if (!w.set || !w.set(r.id, key, v, err)) return Outcome::NotSaved;
  return Outcome::Applied;
}

namespace {

// One key found and checked (a whole-action refusal when it is no setting or its value does not fit).
void checked(Step& s, const std::string& key, ArduinoJson::JsonVariantConst v) {
  s.key = key;
  s.row = find(key);
  if (!s.row) {
    s.refusal = never(key, s.why) ? Refusal::Never : Refusal::Unknown;
    return;
  }
  s.fault = fromJson(*s.row, key, v, s.value);
  if (s.fault != Fault::None) s.refusal = Refusal::Fit;
}

// A Confirm row beside any other key, or two names of one row: the action is refused as a whole.
// One setting named twice (a row and its alias); a prefix row's keys are different settings (orchM_openai, orchM_mistral).
bool sameSetting(const Step& a, const Step& b) {
  return a.row == b.row && (!(a.row->flags & kPrefix) || a.key == b.key);
}

bool mixed(const Steps& steps, size_t i) {
  for (size_t j = 0; j < steps.n; ++j)
    if (j != i && (steps.at[i].row->cls == C::Confirm || sameSetting(steps.at[j], steps.at[i]))) return true;
  return false;
}

// Marks the steps that refuse the action as a whole and keeps only those; true when there is one.
bool keepWholeRefusals(Steps& steps) {
  for (size_t i = 0; i < steps.n; ++i)
    if (steps.at[i].refusal == Refusal::None && mixed(steps, i)) steps.at[i].refusal = Refusal::Mixed;
  uint8_t kept = 0;
  for (size_t i = 0; i < steps.n; ++i)
    if (steps.at[i].refusal != Refusal::None) steps.at[kept++] = steps.at[i];
  if (!kept) return false;
  steps.n = kept;
  return true;
}

void decideStep(Step& s, const Caller& c, const Writer& w) {
  const Row& r = *s.row;
  Value now;
  // The value in force decides a tightening; none known (a fresh device that cannot say) is a loosening: confirm.
  const bool known = w.get && w.get(r.id, writerKey(r, s.key), now);
  s.verdict = decide(classRow(r, s.key), c, known ? loosens(r, now, s.value) : r.cls == C::Confirm, s.refusal);
}

}  // namespace

void run(ArduinoJson::JsonObjectConst cfg, const Caller& c, const Writer& w, Run& out) {
  out = Run();
  Steps& steps = out.steps;
  for (ArduinoJson::JsonPairConst kv : cfg) {
    if (std::strcmp(kv.key().c_str(), "type") == 0) continue;
    if (steps.n == kMaxKeys) {   // more keys than one action carries: refused whole
      steps.at[kMaxKeys - 1].refusal = Refusal::Mixed;
      out.whole = keepWholeRefusals(steps);
      return;
    }
    checked(steps.at[steps.n++], kv.key().c_str(), kv.value());
  }
  out.whole = steps.empty() || keepWholeRefusals(steps);
  if (out.whole) return;
  // Every key decided before any write: one refused for this caller refuses the action whole (all or nothing).
  for (size_t i = 0; i < steps.n; ++i) decideStep(steps.at[i], c, w);
  out.whole = keepWholeRefusals(steps);
  if (out.whole) return;
  for (const bool voice : {false, true})   // the voice last: it is checked against the provider that speaks by then
    for (size_t i = 0; i < steps.n; ++i) {
      Step& s = steps.at[i];
      if (s.verdict != Verdict::Apply || (s.row->id == Id::TtsVoice) != voice) continue;
      s.outcome = write(*s.row, writerKey(*s.row, s.key), s.value, w, s.err);
    }
}

}  // namespace settings
}  // namespace orch
}  // namespace nimbus
