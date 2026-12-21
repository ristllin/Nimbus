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
    {"profile", nullptr, "battery_saver|balanced|desk", 0, 2, Id::Profile, K::Choice, C::Open, Ck::None, T::Every, 0},
    {"clockSync", nullptr, nullptr, 1, 1, Id::ClockSync, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"scrFlip", nullptr, nullptr, 0, 1, Id::ScrFlip, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"saverMin", nullptr, nullptr, 0, 1440, Id::SaverMin, K::Int, C::Open, Ck::None, T::Every, 0},
    {"lbRing", nullptr, nullptr, 0, 1, Id::LbRing, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"lbSaver", nullptr, nullptr, 0, 1, Id::LbSaver, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"p_0", "posture", "dark|calm|full", 0, 2, Id::Param, K::Choice, C::Open, Ck::None, T::Every, 0},
    {"p_1", "ledBrightness", nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    // p_2 to p_6 (ring rate, the attention LED's index, hue, motion and period) are the device menu's only: kNever.
    {"p_7", nullptr, nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_8", nullptr, nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_9", nullptr, nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_10", nullptr, nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"p_11", "attnHoldMs", nullptr, 0, 0, Id::Param, K::Param, C::Open, Ck::None, T::Every, 0},
    {"clr_", nullptr, nullptr, 1, 1, Id::ParamClear, K::Bool, C::Open, Ck::None, T::Every, kPrefix},
    {"revert_overrides", nullptr, nullptr, 1, 1, Id::RevertOverrides, K::Bool, C::Open, Ck::None, T::Every, 0},
    {"sfxVol", nullptr, nullptr, 0, 100, Id::SfxVol, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxLvlN", nullptr, nullptr, 0, 3, Id::SfxLvlN, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxLvlO", nullptr, nullptr, 0, 3, Id::SfxLvlO, K::Int, C::Open, Ck::None, T::Every, 0},
    {"sfxTheme", nullptr, "pulse", 0, 0, Id::SfxTheme, K::Choice, C::Open, Ck::None, T::Every, kNames},
    {"theme", nullptr, nullptr, 1, 16, Id::Theme, K::Text, C::Open, Ck::Theme, T::Every, 0},
    // ---- Attended: the owner writing now ----
    {"devName", nullptr, nullptr, 0, 24, Id::DevName, K::Text, C::Attended, Ck::DevName, T::Every, 0},
    {"devTz", nullptr, nullptr, 0, (int32_t)kDevTzMax, Id::DevTz, K::Text, C::Attended, Ck::Tz, T::Every, 0},
    {day::kSettingKey, "dayStart", nullptr, 0, 5, Id::DayStart, K::Text, C::Attended, Ck::DayStart, T::Every, 0},
    {"sleepOvr", nullptr, nullptr, 0, 1, Id::SleepOvr, K::Bool, C::Attended, Ck::None, T::Every, kRisk},
    {"brightOvr", nullptr, nullptr, 0, 1, Id::BrightOvr, K::Bool, C::Attended, Ck::None, T::Every, kRisk},
    {"ttsOn", nullptr, nullptr, 0, 1, Id::TtsOn, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"ttsVoice", nullptr, nullptr, 0, 40, Id::TtsVoice, K::Text, C::Attended, Ck::None, T::Every, 0},
    {"ttsProv", nullptr, "mistral|openai|cumulo", 0, 2, Id::TtsProv, K::Choice, C::Attended, Ck::VoiceProv, T::Every, kNames},
    {"sttProv", nullptr, "mistral|openai|cumulo", 0, 2, Id::SttProv, K::Choice, C::Attended, Ck::VoiceProv, T::Every, kNames},
    {"orchM_", nullptr, nullptr, 0, 64, Id::HeadModel, K::Text, C::Attended, Ck::ModelPick, T::Every, kPrefix},
    {"subM_", nullptr, nullptr, 0, 64, Id::SubModel, K::Text, C::Attended, Ck::ModelPick, T::Every, kPrefix},
    {"subPrio", "priority", nullptr, 1, 64, Id::SubPrio, K::Text, C::Attended, Ck::Priority, T::Every, 0},
    {"midFail", nullptr, nullptr, 0, 1, Id::MidFail, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"orchTrace", nullptr, nullptr, 0, 1, Id::OrchTrace, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"loopRounds", nullptr, nullptr, 1, 32, Id::LoopRounds, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingRecentTokens, nullptr, nullptr, (int32_t)tx::kRecentTokensMin, (int32_t)tx::kRecentTokensMax,
     Id::E2Setting, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingSummaryTokens, nullptr, nullptr, (int32_t)tx::kSummaryTokensMin, (int32_t)tx::kSummaryTokensMax,
     Id::E2Setting, K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingMaxRounds, nullptr, nullptr, tx::kMaxRoundsMin, tx::kMaxRoundsMax, Id::E2Setting, K::Int, C::Attended,
     Ck::None, T::Every, 0},
    {tx::kSettingHardTimeS, nullptr, nullptr, (int32_t)tx::kHardTimeMinS, (int32_t)tx::kHardTimeMaxS, Id::E2Setting,
     K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingCacheMin, "cacheMin", "5|60", 0, 0, Id::E2Setting, K::Choice, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingPhotosInView, "photosInView", nullptr, tx::kPhotosInViewMin, tx::kPhotosInViewMax, Id::E2Setting,
     K::Int, C::Attended, Ck::None, T::Every, 0},
    {tx::kSettingSuggest, "suggest", nullptr, 0, 1, Id::E2Setting, K::Bool, C::Attended, Ck::None, T::Every, 0},
    {"custModel", nullptr, nullptr, 0, 64, Id::CustModel, K::Text, C::Attended, Ck::None, T::Every, 0},
    {"capProbe", nullptr, "off|passive|active", 0, 2, Id::CapProbe, K::Choice, C::Attended, Ck::None, T::Every, 0},
    {"capProbeH", nullptr, nullptr, 1, 168, Id::CapProbeH, K::Int, C::Attended, Ck::None, T::Every, 0},
    // E2-SPD1's figures in USD cents (device.control: its spendControl, before this table); 0 = the built-in warning.
    {"dailyWarn", nullptr, nullptr, 0, kCentsMax, Id::SpendFigure, K::Int, C::Attended, Ck::None, T::Every, kMoney},
    {"monthWarn", nullptr, nullptr, 0, kCentsMax, Id::SpendFigure, K::Int, C::Attended, Ck::None, T::Every, kMoney},
    // ---- Confirm: money; a tightening applies at once ----
    {"spendCeil", nullptr, nullptr, 0, kCentsMax, Id::SpendFigure, K::Int, C::Confirm, Ck::Cap, T::Lower, kMoney},
    {"dailyCap", nullptr, nullptr, 0, kCentsMax, Id::SpendFigure, K::Int, C::Confirm, Ck::Cap, T::Lower, kMoney},
    {"budget", nullptr, nullptr, 3, 40, Id::ProviderLimit, K::Text, C::Confirm, Ck::ProviderCents, T::Every, kMoney},
    {"rates", nullptr, nullptr, 7, 64, Id::Rates, K::Text, C::Confirm, Ck::Rates, T::Every, kMoney},
    {"mrate", nullptr, nullptr, 7, 160, Id::ModelRate, K::Text, C::Confirm, Ck::ModelRate, T::Every, kMoney},
    {"mrate2", nullptr, nullptr, 13, 160, Id::ModelRate, K::Text, C::Confirm, Ck::ModelRate, T::Every, kMoney},
    {"loopDeadline", nullptr, nullptr, 30, 3600, Id::LoopDeadline, K::Int, C::Confirm, Ck::None, T::Lower, kMoney},
};

// The web page's only. Keys ending in "Key" and the older protected names are refused by isProtectedConfigKey too.
const NeverRow kNever[] = {
    {"mode", Why::Mode},
    {"sleepMv", Why::Battery}, {"wakeMv", Why::Battery}, {"battRtop", Why::Battery}, {"battRbot", Why::Battery},
    {"battCapMah", Why::Battery}, {"battChem", Why::Battery}, {"battCells", Why::Battery},
    {"battCurve", Why::Battery}, {"battMon", Why::Battery},
    {"autoUpd", Why::Updates}, {"usbCfm", Why::Updates},
    {"tchCal", Why::Hardware}, {"scrModel", Why::Hardware},
    {"orchHost", Why::Routing}, {"provPrio", Why::Routing}, {"custBase", Why::Routing}, {"custConv", Why::Routing},
    {"cumuloBase", Why::Routing},
    {"sysPrompt", Why::Directive},
    {"orchLoop", Why::Security}, {"codeSbx", Why::Security}, {"tlsSlots", Why::Security},
    {"tlsVerify", Why::Security}, {"fetchPol", Why::Security},
    {"modInbound", Why::Moderation}, {"modOutbound", Why::Moderation}, {"modInjection", Why::Moderation},
    {"compactKB", Why::NoEffect}, {"loopRescap", Why::NoEffect}, {"loopTotcap", Why::NoEffect},
    {"max_vectors", Why::NoEffect}, {"retrieval_count", Why::NoEffect}, {"relevance_threshold", Why::NoEffect},
    {"mmr_lambda", Why::NoEffect}, {"decay_factor", Why::NoEffect}, {"recency_half_life_hours", Why::NoEffect},
    {"max_context_bytes", Why::NoEffect},
    {"tgToken", Why::Keys}, {"clr_tgToken", Why::Keys},
    {"tgAllow", Why::People},
    {"p_2", Why::NoPage}, {"p_3", Why::NoPage}, {"p_4", Why::NoPage}, {"p_5", Why::NoPage}, {"p_6", Why::NoPage},
    // Not from the chat: no page control (POST /api/orch takes the routine caps, POST /api/fallbacks the rule set).
    // The assistant does not change what the owner's page cannot.
    {"loopMaxCnt", Why::NoPage}, {"loopMinIvl", Why::NoPage}, {"loopFires", Why::NoPage}, {"loopTokens", Why::NoPage},
    {"loopDevTok", Why::NoPage}, {"loopDevFir", Why::NoPage}, {"fallbacks", Why::NoPage},
    {"convReset", Why::Erase}, {"clearConv", Why::Erase}, {"clearMem", Why::Erase},
};

bool allDigits(const std::string& s, size_t from = 0) {
  if (from >= s.size()) return false;
  for (size_t i = from; i < s.size(); ++i)
    if (!std::isdigit((unsigned char)s[i])) return false;
  return true;
}

// A prefix row's suffix: a param number (clr_<n>) or a provider slug (orchM_<p>, subM_<p>).
bool prefixMatches(const Row& r, const std::string& key) {
  const size_t n = std::strlen(r.key);
  if (key.size() <= n || key.compare(0, n, r.key) != 0) return false;
  // clr_<n>: a param the page curates (it has its p_<n> row).
  if (r.id == Id::ParamClear) return allDigits(key, n) && key.size() - n <= 2 && find("p_" + key.substr(n)) != nullptr;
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

// The n-th choice of "a|b|c" into `out` (false past the last).
bool choiceAt(const char* choices, int n, std::string& out) {
  const char* p = choices;
  for (int i = 0; p && i < n; ++i) {
    p = std::strchr(p, '|');
    if (p) ++p;
  }
  if (!p || !*p) return false;
  const char* e = std::strchr(p, '|');
  out.assign(p, e ? size_t(e - p) : std::strlen(p));
  return true;
}

// A Choice row's value for the choice at `n`: the number itself for numeric choices, else the index.
void choiceValue(const std::string& name, int n, Value& out) {
  out.s = name;
  out.i = std::isdigit((unsigned char)name[0]) ? std::atoi(name.c_str()) : n;
}

Fault choiceByName(const Row& r, const std::string& name, Value& out) {
  std::string c;
  for (int n = 0; choiceAt(r.choices, n, c); ++n)
    if (c == name) { choiceValue(c, n, out); return Fault::None; }
  return Fault::Choice;
}

// A number: a numeric choice's own value, or a named choice's index.
Fault choiceByNumber(const Row& r, int32_t v, Value& out) {
  std::string c;
  for (int n = 0; choiceAt(r.choices, n, c); ++n)
    if (std::isdigit((unsigned char)c[0]) ? std::atoi(c.c_str()) == v : n == v) {
      choiceValue(c, n, out);
      return Fault::None;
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

const Row* rows(size_t& count) {
  count = sizeof(kRows) / sizeof(kRows[0]);
  return kRows;
}

const NeverRow* neverRows(size_t& count) {
  count = sizeof(kNever) / sizeof(kNever[0]);
  return kNever;
}

const Row* find(const std::string& key) {
  for (const Row& r : kRows) {
    if (r.flags & kPrefix) {
      if (prefixMatches(r, key)) return &r;
    } else if (key == r.key || (r.alias && key == r.alias)) {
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
      if (v.is<const char*>()) return choiceByName(r, v.as<const char*>(), out);
      if (v.is<int32_t>() && !(r.flags & kNames)) return choiceByNumber(r, v.as<int32_t>(), out);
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
      return parseInt(t.c_str(), v) && !(r.flags & kNames) ? choiceByNumber(r, v, out) : choiceByName(r, t, out);
    case K::Text:
      return textValue(r, key, t, out);
  }
  return Fault::Type;
}

std::string priorityList(const std::string& raw) {
  const std::string list = cleanSubPriority(raw);   // "( ... )" dropped, trimmed, blanks gone
  std::string out;
  for (size_t at = 0; at <= list.size();) {
    const size_t comma = std::min(list.find(',', at), list.size());
    std::string slug = list.substr(at, comma - at);
    for (char& ch : slug) ch = (char)std::tolower((unsigned char)ch);
    const bool known = isProviderSlug(slug.c_str()) || slug == "custom";
    if (known && ("," + out + ",").find("," + slug + ",") == std::string::npos) out += (out.empty() ? "" : ",") + slug;
    at = comma + 1;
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

// "$3.00 in and $15.00 out per million tokens" (micro-USD per million tokens).
std::string perMillion(uint64_t in, uint64_t out) {
  return formatUsd(in) + " in and " + formatUsd(out) + " out per million tokens";
}

bool modelRateWords(const std::string& key, const std::string& value, std::string& what, std::string& to) {
  ModelRateField f;
  if (!parseModelRateField(value, f, key == "mrate2")) return false;
  what = "the price of " + f.model + " (" + f.prov + ")";
  const bool cache = f.microCacheR || f.microCacheW5m || f.microCacheW1h;
  if (!f.microIn && !f.microOut && !cache) {
    to = "the built-in price";   // all zero clears the owner's price
    return true;
  }
  to = perMillion(f.microIn, f.microOut);
  if (cache)
    to += ", cache reads " + formatUsd(f.microCacheR) + " and cache writes " + formatUsd(f.microCacheW5m) + " (5 minutes) or " +
          formatUsd(f.microCacheW1h) + " (1 hour)";
  return true;
}

}  // namespace

bool confirmWords(const std::string& key, const std::string& value, std::string& what, std::string& to) {
  std::string prov;
  uint32_t in = 0, out = 0, calls = 0;
  if (key == "mrate" || key == "mrate2") return modelRateWords(key, value, what, to);
  if (key == "rates" && parseProviderRates(value, prov, in, out, calls)) {
    what = "the price of other " + prov + " models";
    to = perMillion(in * 10000ULL, out * 10000ULL) + ", " + formatUsd(calls * 10000ULL) + " per thousand calls";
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
  const int p = paramIndex(r, key);
  const std::string name = p >= 0 ? std::string(paramLabel(Param(p))) : std::string(knownName(r));
  const std::string value = r.kind == K::Bool   ? (v.i ? "on" : "off")
                            : r.kind == K::Text ? (v.s.empty() ? std::string("none") : "\"" + v.s + "\"")
                            : r.kind == K::Choice ? v.s
                                                  : std::to_string(v.i);
  return name + " set to " + value + " by the assistant";
}

std::string valueText(const Row& r, const Value& v) {
  if (r.kind == K::Text) return v.s;
  if (r.kind == K::Choice) return v.s;
  return std::to_string(v.i);
}

bool allOpen(ArduinoJson::JsonObjectConst cfg) {
  if (cfg["key"].is<const char*>()) {
    if (cfg["value"].isNull()) return true;   // a read
    const Row* r = find(cfg["key"].as<const char*>());
    return r && r->cls == C::Open;
  }
  bool any = false;
  for (ArduinoJson::JsonPairConst kv : cfg) {
    if (std::strcmp(kv.key().c_str(), "type") == 0) continue;
    const Row* r = find(kv.key().c_str());
    if (!r || r->cls != C::Open) return false;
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

Outcome write(const Row& r, const std::string& key, const Value& v, const Writer& w, std::string& err) {
  Value now;
  if (w.get && w.get(r.id, key, now) && sameValue(r, now, v)) return Outcome::Unchanged;
  if (!w.set || !w.set(r.id, key, v, err)) return Outcome::NotSaved;
  return Outcome::Applied;
}

namespace {

// One key found and checked (a whole-action refusal when it is no setting or its value does not fit).
Step checked(const std::string& key, ArduinoJson::JsonVariantConst v) {
  Step s;
  s.key = key;
  s.row = find(key);
  if (!s.row) {
    s.refusal = never(key, s.why) ? Refusal::Never : Refusal::Unknown;
    return s;
  }
  s.fault = fromJson(*s.row, key, v, s.value);
  if (s.fault != Fault::None) s.refusal = Refusal::Fit;
  return s;
}

// A Confirm row beside any other key, or two names of one row: the action is refused as a whole.
bool mixed(const std::vector<Step>& steps, size_t i) {
  for (size_t j = 0; j < steps.size(); ++j)
    if (j != i && (steps[i].row->cls == C::Confirm || steps[j].row == steps[i].row)) return true;
  return false;
}

// The steps that refuse the action as a whole (none: it runs).
std::vector<Step> wholeRefusals(std::vector<Step>& steps) {
  std::vector<Step> out;
  for (size_t i = 0; i < steps.size(); ++i) {
    if (steps[i].refusal == Refusal::None && mixed(steps, i)) steps[i].refusal = Refusal::Mixed;
    if (steps[i].refusal != Refusal::None) out.push_back(steps[i]);
  }
  return out;
}

void runStep(Step& s, const Caller& c, const Writer& w) {
  const Row& r = *s.row;
  const std::string key = writerKey(r, s.key);
  Value now;
  // The value in force decides a tightening; none known (a fresh device that cannot say) is a loosening: confirm.
  const bool known = w.get && w.get(r.id, key, now);
  s.verdict = decide(r, c, known ? loosens(r, now, s.value) : r.cls == C::Confirm, s.refusal);
  if (s.verdict == Verdict::Apply) s.outcome = write(r, key, s.value, w, s.err);
}

}  // namespace

Run run(ArduinoJson::JsonObjectConst cfg, const Caller& c, const Writer& w) {
  Run out;
  std::vector<Step> steps;
  for (ArduinoJson::JsonPairConst kv : cfg) {
    if (std::strcmp(kv.key().c_str(), "type") == 0) continue;
    steps.push_back(checked(kv.key().c_str(), kv.value()));
  }
  out.steps = steps.empty() ? steps : wholeRefusals(steps);
  out.whole = steps.empty() || !out.steps.empty();
  if (out.whole) return out;
  for (Step& s : steps) runStep(s, c, w);
  out.steps = steps;
  return out;
}

}  // namespace settings
}  // namespace orch
}  // namespace nimbus
