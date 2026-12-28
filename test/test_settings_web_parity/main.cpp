// test_settings_web_parity - the owner's page stores what it stored before the settings table (lane E2-SET1).
//
// The oracle is the page's own handlers at base 3f72d10a1 (src/net/webui.cpp applyOrchField and the POST /api/config
// handler), transcribed here field by field: what each stored for a posted text, or nothing. The product is the table's
// reading of the same text (settings::fromText, the one reading the page and the assistant share). For EVERY web
// field that is a row of the table, over every kind (number, bool, choice, text), a sweep of inputs:
//   - a clean input (what the page's own controls post: in range, a 0/1/true/false, a listed choice, a valid text)
//     stores the same value as before;
//   - the table never stores a value the old handler would not have stored (no new value appears);
//   - where the old handler clamped or coerced (an out-of-range number held at its bound, "12abc" read as 12, "on"
//     read as off, a name cleaned behind the owner's back, an unknown theme kept), the table refuses instead and the
//     page says so (400 with the sentence): every such input is listed below as a difference, by kind.
// A row with no oracle fails, so a new row must state its old semantics here.
//
// What this does NOT cover (stated, review of a51409968): the page's own route code on the device (webui.cpp
// tableField/tableFields, webFault's sentences, the writer's setters and stageMain) is not compiled on the host; the
// writer's setters and its main-task stage run over fakes in test_settings_apply, and the route's field walk is the
// board step list's section A (PROGRESS.md). This file proves the READING: settings::fromText against the old handlers.
#include <unity.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "nimbus/device_identity.h"
#include "nimbus/orch/day_start.h"
#include "nimbus/orch/model_ledger.h"
#include "nimbus/orch/posix_tz.h"
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/settings_table.h"
#include "nimbus/orch/tx/budget.h"
#include "nimbus/profile.h"
#include "nimbus/saver.h"

namespace st = nimbus::orch::settings;
namespace tx = nimbus::orch::tx;

void setUp() {}
void tearDown() {}

namespace {

// What a handler stored: a number (bools as 0/1, choices by their stored number or index) or a text; nullopt: nothing.
struct Stored {
  bool text = false;
  long n = 0;
  std::string s;
  bool operator==(const Stored& o) const { return text == o.text && (text ? s == o.s : n == o.n); }
};
using Old = std::optional<Stored>;
Old num(long n) { Stored x; x.n = n; return x; }
Old txt(const std::string& s) { Stored x; x.text = true; x.s = s; return x; }

// Arduino's String::toInt (strtol: leading spaces, sign, digits, stops at the first other character; 0 when none).
long toInt(const std::string& v) { return std::strtol(v.c_str(), nullptr, 10); }
long clampL(long v, long lo, long hi) { return v < lo ? lo : v > hi ? hi : v; }
bool isTrue(const std::string& v) { return v == "1" || v == "true"; }

// ---- the base handlers (3f72d10a1), one per field --------------------------------------------------------------
// The store's own clamps of the base (src/agent/store.cpp) are part of what was stored.
std::string oldPriority(const std::string& in) {   // webui.cpp sanitizePriority (its substring dedupe kept)
  std::string out;
  size_t start = 0;
  while (start < in.size()) {
    size_t comma = in.find(',', start);
    if (comma == std::string::npos) comma = in.size();
    std::string tok = in.substr(start, comma - start);
    const size_t a = tok.find_first_not_of(" \t\r\n"), b = tok.find_last_not_of(" \t\r\n");
    tok = a == std::string::npos ? std::string() : tok.substr(a, b - a + 1);
    for (char& c : tok) c = (char)std::tolower((unsigned char)c);
    const bool known = nimbus::orch::isProviderSlug(tok.c_str()) || tok == "custom";
    if (known && out.find(tok) == std::string::npos) out += (out.empty() ? "" : ",") + tok;
    start = comma + 1;
  }
  return out;
}

Old oldParam(int p, const std::string& v) {   // applyParam: toInt staged; Config::setOverride holds it to the range
  const nimbus::ParamMeta m = nimbus::paramMeta(nimbus::Param(p));
  return num(clampL(toInt(v), m.min, m.max));
}

using Handler = std::function<Old(const std::string&)>;
using Oracle = std::map<std::string, Handler>;

// POST /api/wakeups action=quiet_end (E2-SAY1: a row since then): the handler took "h:m" by sscanf.
Old quietEndHandler(const std::string& v) {
  int h = -1, m = -1;
  return std::sscanf(v.c_str(), "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60 ? txt(v) : Old();
}

// POST /api/config and the Tune params (applyParam).
void deviceHandlers(Oracle& o) {
  o["profile"] = [](const std::string& v) { const long p = toInt(v); return p >= 0 && p < nimbus::kProfileCount ? num(p) : Old(); };
  o["clockSync"] = [](const std::string&) { return num(1); };   // any value: a sync
  for (const char* k : {"scrFlip", "lbRing", "lbSaver", "sleepOvr", "brightOvr"})
    o[k] = [](const std::string& v) { return num(toInt(v) != 0); };
  o["saverMin"] = [](const std::string& v) { return num(nimbus::clampSaverMinutes(toInt(v))); };
  for (int p : {0, 1, 7, 8, 9, 10, 11})
    o["p_" + std::to_string(p)] = [p](const std::string& v) { return oldParam(p, v); };
  o["clr_"] = [](const std::string& v) { return isTrue(v) ? num(1) : Old(); };
  o["revert_overrides"] = [](const std::string& v) { return isTrue(v) ? num(1) : Old(); };
  o["sfxVol"] = [](const std::string& v) { return num(clampL(toInt(v), 0, 100)); };
  o["sfxLvlN"] = [](const std::string& v) { return num(clampL(toInt(v), 0, 3)); };
  o["sfxLvlO"] = [](const std::string& v) { return num(clampL(toInt(v), 0, 3)); };
  o["sfxTheme"] = [](const std::string& v) { return v == "pulse" ? num(0) : Old(); };
  o["theme"] = [](const std::string& v) { return v.size() <= 16 ? txt(v) : Old(); };
  o["devName"] = [](const std::string& v) { return txt(nimbus::identity::sanitizeName(v)); };
  o["devTz"] = [](const std::string& v) { return nimbus::orch::posixTzError(v).empty() ? txt(v) : Old(); };
  o[nimbus::orch::day::kSettingKey] = [](const std::string& v) {
    uint16_t m = 0;
    return v.empty() || !nimbus::orch::day::parseStart(v.c_str(), m) ? txt(v) : Old();
  };
  o["quiet_end"] = quietEndHandler;
}

// POST /api/orch (applyOrchField).
void assistantHandlers(Oracle& o) {
  for (const char* k : {"ttsOn", "midFail", "orchTrace"}) o[k] = [](const std::string& v) { return num(isTrue(v)); };
  o["ttsVoice"] = [](const std::string& v) { return v.size() <= 40 ? txt(v) : Old(); };
  // A voice provider: stored only with a key (the device's check, the same in both: here every provider is keyed).
  for (const char* k : {"ttsProv", "sttProv"})
    o[k] = [](const std::string& v) { return v == "mistral" || v == "openai" || v == "cumulo" ? txt(v) : Old(); };
  // E2-ABL1's five rows had no handler before the table: their clean forms are the page's (1 or 0, a provider's name).
  for (const char* k : {"searchOn", "imageOn", "voiceInOn"})
    o[k] = [](const std::string& v) { return num(isTrue(v) || v == "1"); };
  for (const char* k : {"searchBy", "imageBy"})
    o[k] = [k = std::string(k)](const std::string& v) {
      const std::string all = k == "imageBy" ? "|auto|cumulo|openai|" : "|auto|cumulo|openai|anthropic|mistral|zai|tavily|";
      return !v.empty() && v.find('|') == std::string::npos && all.find("|" + v + "|") != std::string::npos ? txt(v) : Old();
    };
  o["subPrio"] = [](const std::string& v) { const std::string s = oldPriority(v); return s.empty() ? Old() : txt(s); };
  o["custModel"] = [](const std::string& v) { return txt(v); };
  o["loopRounds"] = [](const std::string& v) { return num(clampL(toInt(v), 1, 32)); };
  o["capProbe"] = [](const std::string& v) { return num(clampL(toInt(v), 0, 2)); };
  o["capProbeH"] = [](const std::string& v) { return num(clampL(toInt(v), 1, 168)); };
  o["loopDeadline"] = [](const std::string& v) { return num(clampL(toInt(v), 30, 3600)); };
}

// The engine-2 settings (e2_*) and the prices.
void engineAndPriceHandlers(Oracle& o) {
  // e2_*: setE2Setting(n, toInt) through clampSettings (0 = the default); the cache lifetime 5 or 60 only, the
  // suggestion switch 0 or 1 only.
  auto e2 = [](long lo, long hi, long def) {
    return [lo, hi, def](const std::string& v) { const long n = toInt(v); return num(n == 0 ? def : clampL(n, lo, hi)); };
  };
  o[tx::kSettingRecentTokens] = e2(tx::kRecentTokensMin, tx::kRecentTokensMax, tx::kRecentTokensDefault);
  o[tx::kSettingSummaryTokens] = e2(tx::kSummaryTokensMin, tx::kSummaryTokensMax, tx::kSummaryTokensDefault);
  o[tx::kSettingMaxRounds] = e2(tx::kMaxRoundsMin, tx::kMaxRoundsMax, tx::kMaxRoundsDefault);
  o[tx::kSettingHardTimeS] = e2(tx::kHardTimeMinS, tx::kHardTimeMaxS, tx::kHardTimeDefaultS);
  o[tx::kSettingPhotosInView] = e2(tx::kPhotosInViewMin, tx::kPhotosInViewMax, tx::kPhotosInViewDefault);
  o[tx::kSettingCacheMin] = [](const std::string& v) { return tx::cacheMinText(v.c_str()) ? num(toInt(v)) : Old(); };
  o[tx::kSettingSuggest] = [](const std::string& v) { return v == "0" || v == "1" ? num(toInt(v)) : Old(); };
  // Prices: the page's parsers, unchanged (the table reads them with the same functions).
  o["rates"] = [](const std::string& v) {
    std::string p;
    uint32_t a = 0, b = 0, c = 0;
    return st::parseProviderRates(v, p, a, b, c) ? txt(v) : Old();
  };
  for (const char* k : {"mrate", "mrate2"}) {
    const bool cache = std::string(k) == "mrate2";
    o[k] = [cache](const std::string& v) {
      nimbus::orch::ModelRateField f;
      return nimbus::orch::parseModelRateField(v, f, cache) ? txt(v) : Old();
    };
  }
}

Oracle oracle() {
  Oracle o;
  deviceHandlers(o);
  assistantHandlers(o);
  engineAndPriceHandlers(o);
  return o;
}

// The rows the page stores elsewhere (E2-SPD1's spend fields and the composite provider budget keep their own
// handlers; the model picks are the device's model check, the same function in both, src/agent/settings_apply.cpp).
bool ownHandler(const st::Row& r) {
  return r.id == st::Id::SpendFigure || r.id == st::Id::ProviderLimit || r.id == st::Id::HeadModel ||
         r.id == st::Id::SubModel;
}

std::string keyOf(const st::Row& r) { return (r.flags & st::kPrefix) ? std::string(r.key) + "1" : std::string(r.key); }

// The table's reading as stored: numbers by their value, choices by the number or index the old handler stored.
std::optional<Stored> table(const st::Row& r, const std::string& key, const std::string& v) {
  st::Value x;
  if (st::fromText(r, key, v.c_str(), x) != st::Fault::None) return std::nullopt;
  if (r.kind == st::Kind::Text) return txt(x.s);
  if (r.flags & st::kNames && r.id != st::Id::SfxTheme) return txt(x.s);   // stored by its name
  return num(x.i);
}

// The inputs for a row: its kind's clean values and the edges the old handlers coerced.
std::vector<std::string> inputs(const st::Row& r, const std::string& key) {
  int32_t lo = 0, hi = 0;
  st::rangeOf(r, key, lo, hi);
  std::vector<std::string> in = {"", " ", "abc", "1.5", "-", "99999999999", "on", "true", "false"};
  for (long n : {(long)lo - 1, (long)lo, (long)lo + 1, (long)(lo + hi) / 2, (long)hi - 1, (long)hi, (long)hi + 1, 0L, 1L, 5L,
                 60L, -1L})
    in.push_back(std::to_string(n));
  in.push_back(std::to_string(hi) + "abc");
  in.push_back(" " + std::to_string(lo));
  if (st::choicesOf(r)) {
    std::string c(st::choicesOf(r)), w;
    for (char ch : c + "|") {
      if (ch != '|') { w += ch; continue; }
      in.push_back(w);
      w.clear();
    }
  }
  for (const char* t : {"teal", "Desk one", "desk  two", "desk!", "openai,mistral", "OpenAI (paused), zai, openai",
                        "GMT0BST,M3.5.0/1,M10.5.0/2", "UTC0", "05:00", "25:00", "openai:1:2:3", "openai:1:2:gpt-x",
                        "openai:1:2:3:4:5:gpt-x", "bogus:1:2:3", "pulse", "mistral", "cumulo", "voice-1", "a\tb"})
    in.push_back(t);
  in.push_back(std::string(70, 'a'));
  return in;
}

// A clean number the page posts: decimal digits (an optional sign), inside the row's range; for e2 not the 0 the old
// page read as the default.
bool cleanNumber(const st::Row& r, const std::string& key, const std::string& v) {
  int32_t lo = 0, hi = 0;
  st::rangeOf(r, key, lo, hi);
  const size_t from = !v.empty() && v[0] == '-' ? 1 : 0;
  if (v.size() <= from || v.size() > 10) return false;
  for (size_t i = from; i < v.size(); ++i)
    if (!std::isdigit((unsigned char)v[i])) return false;
  const long n = toInt(v);
  return n >= lo && n <= hi && (n != 0 || lo == 0 || key.rfind("e2_", 0) != 0);
}

// A clean input of a number or a switch: what the page's own controls post for the row.
bool clean(const st::Row& r, const std::string& key, const std::string& v, const Old& old) {
  if (!old) return false;
  if (r.kind != st::Kind::Bool) return cleanNumber(r, key, v);
  return r.min == r.max ? (v == "1" || v == "true") : (v == "0" || v == "1" || v == "true" || v == "false");
}

}  // namespace

// Every web field that is a row has its old semantics stated (a new row must add one).
static void test_every_web_row_has_its_old_handler() {
  const auto o = oracle();
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  for (size_t i = 0; i < n; ++i) {
    if (ownHandler(rows[i])) continue;
    TEST_ASSERT_TRUE_MESSAGE(o.count(rows[i].key), rows[i].key);
  }
}

enum class Verdict { Skipped, Same, Refused, RefusedAlike };

// One input: the table stores what the old handler stored, or refuses a value the old handler coerced (never a clean
// number or switch); the differences stated in test_the_stated_differences are skipped here.
// Read differently on purpose: a choice given by its name (the old page's toInt read any name as 0; the page itself
// posts the number), a sub-agent order carrying a "( ... )" note, "true" on a /api/config switch (the old toInt read it
// as off), and "true"/"false" on the daily check's switch (the old page took 0 or 1 only).
bool readsDifferently(const st::Row& r, const std::string& v) {
  if (r.kind == st::Kind::Choice)
    return !v.empty() && !std::isdigit((unsigned char)v[0]) && !(r.flags & st::kNames);
  if (r.id == st::Id::SubPrio) return v.find('(') != std::string::npos;
  if (std::string(r.key) == tx::kSettingSuggest) return v == "true" || v == "false";
  const bool configSwitch = r.id == st::Id::ScrFlip || r.id == st::Id::LbRing || r.id == st::Id::LbSaver ||
                            r.id == st::Id::SleepOvr || r.id == st::Id::BrightOvr;
  return configSwitch && v == "true";
}

Verdict compare(const st::Row& r, const std::string& key, const std::string& v, const Old& old) {
  if (readsDifferently(r, v)) return Verdict::Skipped;
  const std::optional<Stored> now = table(r, key, v);
  const std::string msg = key + " <- \"" + v + "\"";
  if (now) {
    TEST_ASSERT_TRUE_MESSAGE(old.has_value(), (msg + ": the table stores what the old page refused").c_str());
    TEST_ASSERT_TRUE_MESSAGE(*now == *old, (msg + ": a different value").c_str());
    return Verdict::Same;
  }
  if (r.kind == st::Kind::Int || r.kind == st::Kind::Param || r.kind == st::Kind::Bool)
    TEST_ASSERT_FALSE_MESSAGE(clean(r, key, v, old), (msg + ": a clean value refused").c_str());
  return old ? Verdict::Refused : Verdict::RefusedAlike;
}

// The class: the table stores the same value for every clean input, never a value the old handler would not store,
// and each input where they differ is a refusal of a value the old handler coerced, by kind.
static void test_the_table_stores_what_the_page_stored() {
  const auto o = oracle();
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  std::map<std::string, int> refusedCoercions;   // kind -> count (reported)
  int same = 0;
  for (size_t i = 0; i < n; ++i) {
    const st::Row& r = rows[i];
    if (ownHandler(r)) continue;
    const std::string key = keyOf(r);
    for (const std::string& v : inputs(r, key)) {
      const Verdict verdict = compare(r, key, v, o.at(r.key)(v));
      if (verdict == Verdict::Same) ++same;
      if (verdict == Verdict::Refused) refusedCoercions[std::to_string((int)r.kind)]++;
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(same > 300, "too few inputs stored by both");
  char line[160];
  snprintf(line, sizeof(line), "stored alike: %d; coerced before, refused now: int %d, bool %d, choice %d, text %d, param %d", same,
           refusedCoercions["0"], refusedCoercions["1"], refusedCoercions["2"], refusedCoercions["3"], refusedCoercions["4"]);
  TEST_MESSAGE(line);
}

// The differences, stated one by one (each a coercion the page used to store silently; the page now answers 400 with
// its sentence and stores nothing).
static void test_the_stated_differences() {
  const auto o = oracle();
  struct D {
    const char* key;
    const char* in;
  };
  const D diffs[] = {
      {"sfxVol", "150"},      // held at 100 before; refused now
      {"sfxVol", "12abc"},    // read as 12 before
      {"scrFlip", "on"},      // read as off before
      {"ttsOn", "yes"},       // read as off before
      {"saverMin", "-5"},     // held at 0 before
      {"devName", "desk!"},   // cleaned to "desk" before
      {"theme", "nosuch"},    // kept (the ring fell back to teal) before
      {"p_1", "300"},         // held at 255 before
      {"loopRounds", "0"},    // held at 1 before
      {tx::kSettingMaxRounds, "0"},   // the default before (0 = unset); refused now
  };
  // Read differently: a choice by its name, a "( ... )" note in the sub-agent order.
  TEST_ASSERT_TRUE(o.at("p_0")("calm").has_value() && o.at("p_0")("calm")->n == 0);
  st::Value calm;
  TEST_ASSERT_EQUAL(int(st::Fault::None), int(st::fromText(*st::find("p_0"), "p_0", "calm", calm)));
  TEST_ASSERT_EQUAL(1, calm.i);
  TEST_ASSERT_EQUAL_STRING("zai,openai", o.at("subPrio")("OpenAI (paused), zai, openai")->s.c_str());
  st::Value prio;
  st::fromText(*st::find("subPrio"), "subPrio", "OpenAI (paused), zai, openai", prio);
  TEST_ASSERT_EQUAL_STRING("openai,zai", prio.s.c_str());
  TEST_ASSERT_EQUAL(0, o.at("scrFlip")("true")->n);   // read as off before
  st::Value on;
  TEST_ASSERT_EQUAL(int(st::Fault::None), int(st::fromText(*st::find("scrFlip"), "scrFlip", "true", on)));
  TEST_ASSERT_EQUAL(1, on.i);
  TEST_ASSERT_FALSE(o.at(tx::kSettingSuggest)("true").has_value());
  st::Value sug;
  TEST_ASSERT_EQUAL(int(st::Fault::None), int(st::fromText(*st::find("suggest"), tx::kSettingSuggest, "true", sug)));
  // A named choice takes its name only (the old page refused an index there too).
  st::Value idx;
  TEST_ASSERT_NOT_EQUAL(int(st::Fault::None), int(st::fromText(*st::find("ttsProv"), "ttsProv", "0", idx)));
  for (const D& d : diffs) {
    const st::Row* r = st::find(d.key);
    TEST_ASSERT_NOT_NULL_MESSAGE(r, d.key);
    TEST_ASSERT_TRUE_MESSAGE(o.at(r->key)(d.in).has_value(), d.key);   // the old page stored something
    st::Value x;
    TEST_ASSERT_NOT_EQUAL_MESSAGE(int(st::Fault::None), int(st::fromText(*r, d.key, d.in, x)), d.key);   // refused now
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_web_row_has_its_old_handler);
  RUN_TEST(test_the_table_stores_what_the_page_stored);
  RUN_TEST(test_the_stated_differences);
  return UNITY_END();
}
