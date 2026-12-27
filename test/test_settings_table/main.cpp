// test_settings_table - the one classed table of the owner's settings (lane E2-SET1, v6.1.0 T1).
//
// The class rules, over EVERY row and every caller (the product's settings::run over a recording writer):
//   - a key in no row is refused, and so is a web-page-only key, for every caller, and nothing is written;
//   - a value that does not fit its row (type, range, choice, length, text, the row's own check) refuses the whole
//     action: no partial write; random keys and values never crash and never write outside a row's bounds;
//   - Open: the owner's chat, a routine, after outside content, a voice note; never a group or a member;
//   - Your message (Attended): the owner writing now only; money ones never by voice or without a chat;
//   - You confirm: a tightening applies at once, a loosening is a proposal (nothing written), never for anyone else;
//   - an unchanged value writes nothing; a refused write is told; a fresh device (no value in force) still works and a
//     Confirm row then proposes (fail closed).
#include <unity.h>
#include <ArduinoJson.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "nimbus/orch/device_actions.h"   // isProtectedConfigKey, kProtectedConfigKeys
#include "nimbus/orch/settings_table.h"
#include "nimbus/profile.h"
#include "nimbus/theme.h"

using namespace nimbus::orch::settings;

void setUp() {}
void tearDown() {}

// ---- a recording writer -------------------------------------------------------------------------------------------

struct Store {
  std::map<std::string, Value> held;   // the value in force per writer key; absent = none (a fresh device)
  std::vector<std::pair<std::string, Value>> sets;
  bool refuse = false;                 // the store refuses every write (a full NVS)
};
static Store g;

static bool fakeGet(Id, const std::string& key, Value& out) {
  const auto it = g.held.find(key);
  if (it == g.held.end()) return false;
  out = it->second;
  return true;
}
static bool fakeSet(Id, const std::string& key, const Value& v, std::string& err) {
  if (g.refuse) { err = "full"; return false; }
  g.sets.push_back({key, v});
  g.held[key] = v;
  return true;
}
static Writer writer() {
  Writer w;
  w.get = fakeGet;
  w.set = fakeSet;
  return w;
}
static void reset() { g = Store(); }

static std::vector<const Row*> allRows() {
  size_t n = 0;
  const Row* r = rows(n);
  std::vector<const Row*> out;
  for (size_t i = 0; i < n; ++i) out.push_back(&r[i]);
  return out;
}

// A name the assistant may send for the row (a prefix row: its first valid suffix).
static std::string nameOf(const Row& r) {
  if (!(r.flags & kPrefix)) return knownName(r);
  return std::string(r.key) + (r.id == Id::ParamClear ? "1" : "openai");
}
// The key the writer is handed for that name.
static std::string writerKeyOf(const Row& r) { return (r.flags & kPrefix) ? nameOf(r) : std::string(r.key); }

// A Text row's fitting text, low or high (the row's own check decides what fits).
static std::string fittingText(const Row& r, bool high) {
  if (r.check == Check::Theme) return nimbus::themeAt(high ? 1 : 0);
  if (r.check == Check::ModelRate) return std::strcmp(r.key, "mrate2") == 0 ? "openai:1:2:3:4:5:gpt-x" : "openai:1:2:gpt-x";
  static const std::map<Check, std::pair<std::string, std::string>> kText = {
      {Check::None, {"desk one", "desk two"}},
      {Check::DevName, {"Desk one", "Desk two"}},
      {Check::Tz, {"GMT0BST,M3.5.0/1,M10.5.0/2", "UTC0"}},
      {Check::DayStart, {"05:00", "06:00"}},
      {Check::Clock, {"07:30", "08:30"}},
      {Check::Priority, {"openai,mistral", "mistral"}},
      {Check::Rates, {"openai:1:2:3", "openai:1:2:4"}},
      {Check::ProviderCents, {"openai:500", "openai:900"}},
      {Check::ModelPick, {"gpt-x", "gpt-y"}},
      {Check::VoiceProv, {"openai", "mistral"}}};
  const auto& t = kText.at(r.check);
  return high ? t.second : t.first;
}

// A value that fits each row, as the assistant would send it (built from the row's own kind and range).
static std::string fitting(const Row& r, bool high = false) {
  int32_t lo = 0, hi = 0;
  rangeOf(r, nameOf(r), lo, hi);
  if (r.kind == Kind::Bool) return (high ? hi : lo) ? "true" : "false";
  const int32_t least = r.check == Check::Cap ? 100 : (lo == 0 && hi > 0 ? 1 : lo);   // a cap: none or 1 USD up
  if (r.kind == Kind::Int || r.kind == Kind::Param) return std::to_string(high ? hi : least);
  if (r.kind == Kind::Choice) {
    const std::string c(choicesOf(r));
    const std::string pick = high ? c.substr(c.rfind('|') + 1) : c.substr(0, c.find('|'));
    return std::isdigit((unsigned char)pick[0]) ? pick : "\"" + pick + "\"";
  }
  ArduinoJson::JsonDocument d;
  d.set(fittingText(r, high));
  std::string out;
  serializeJson(d, out);
  return out;
}

static Run runJson(const std::string& json, const Caller& c) {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, json), json.c_str());
  Run out;
  run(d.as<ArduinoJson::JsonObjectConst>(), c, writer(), out);
  return out;
}
static std::string one(const std::string& key, const std::string& value) {
  return "{\"type\":\"config\",\"" + key + "\":" + value + "}";
}

// ---- callers ------------------------------------------------------------------------------------------------------

enum Who { OwnerNow, Routine, Outside, Voice, NoChat, Group, Member, kWho };
static const char* const kWhoNames[kWho] = {"owner now", "routine", "outside", "voice", "no chat", "group", "member"};
static Caller callerOf(int w) {
  Caller c;
  c.owner = w != Member;
  c.chat = w == NoChat ? "" : "1001";
  c.unattended = w == Routine;
  c.outside = w == Outside;
  c.voice = w == Voice;
  c.group = w == Group;
  if (w == Group) c.chat = "-1009";
  return c;
}

// ---- the table's own shape ----------------------------------------------------------------------------------------

// Every name (key or alias) names one row, finds that row, and is no web-page-only key; no row is credential-shaped
// except the two money governors that moved off the protected list into You-confirm.
static void test_every_name_finds_its_own_row_once() {
  std::set<std::string> names;
  for (const Row* r : allRows()) {
    for (const char* n : {r->key, aliasOf(*r)}) {
      if (!n) continue;
      TEST_ASSERT_TRUE_MESSAGE(names.insert(n).second, n);
      if (!(r->flags & kPrefix)) TEST_ASSERT_EQUAL_PTR_MESSAGE(r, find(n), n);
      const size_t nn = neverCount();
      for (size_t i = 0; i < nn; ++i) TEST_ASSERT_NOT_EQUAL_MESSAGE(0, std::strcmp(n, neverRow(i).key), n);
      const bool money = !std::strcmp(n, "budget") || !std::strcmp(n, "spendCeil");
      TEST_ASSERT_TRUE_MESSAGE(money || !nimbus::orch::isProtectedConfigKey(n), n);
    }
    TEST_ASSERT_TRUE_MESSAGE(r->id < Id::Count, r->key);
    TEST_ASSERT_TRUE_MESSAGE(r->cls != Class::Never, r->key);   // the web page's only live in neverRow
    if (r->cls == Class::Confirm) TEST_ASSERT_TRUE_MESSAGE(r->flags & kMoney, r->key);   // confirm is for money
    TEST_ASSERT_EQUAL_MESSAGE(r->kind == Kind::Choice, choicesOf(*r) != nullptr, r->key);   // choices exactly for a Choice
  }
  TEST_ASSERT_TRUE_MESSAGE(names.size() > 60, "too few settings found");
}

// Every param of the ring and attention tuning is classed: a row with the param's own range (the page curates it), or
// not from the chat (the device menu's only); clr_<n> exactly for the rows.
static void test_every_param_has_a_row_with_its_own_range() {
  int rowsSeen = 0;
  for (int p = 0; p < nimbus::kParamCount; ++p) {
    const std::string key = "p_" + std::to_string(p);
    const Row* r = find(key);
    Why why = Why::Count;
    if (!r) {
      TEST_ASSERT_TRUE_MESSAGE(never(key, why), key.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(int(Why::NoPage), int(why), key.c_str());
      TEST_ASSERT_NULL_MESSAGE(find("clr_" + std::to_string(p)), key.c_str());
      continue;
    }
    ++rowsSeen;
    TEST_ASSERT_EQUAL(p, paramIndex(*r, key));
    if (r->kind != Kind::Param) continue;
    int32_t lo = 0, hi = 0;
    rangeOf(*r, key, lo, hi);
    TEST_ASSERT_EQUAL(nimbus::paramMeta(nimbus::Param(p)).min, lo);
    TEST_ASSERT_EQUAL(nimbus::paramMeta(nimbus::Param(p)).max, hi);
    TEST_ASSERT_NOT_NULL(find("clr_" + std::to_string(p)));
  }
  TEST_ASSERT_EQUAL(7, rowsSeen);   // the page's seven (src/net/webui.cpp kParams; the lint reads them)
  TEST_ASSERT_NULL(find("p_" + std::to_string(nimbus::kParamCount)));
  TEST_ASSERT_NULL(find("clr_" + std::to_string(nimbus::kParamCount)));
}

// A prefix row takes only a valid suffix; a credential under the same prefix stays web-page only.
static void test_prefix_rows_take_only_their_suffix() {
  for (const char* k : {"orchM_openai", "subM_anthropic", "clr_0", "clr_11"}) TEST_ASSERT_NOT_NULL_MESSAGE(find(k), k);
  for (const char* k : {"orchM_", "orchM_bogus", "subM_OpenAI", "clr_", "clr_x", "clr_012", "clr_99", "clr_3", "clr_antKey",
                        "clr_tgToken", "clr_tavKey"})
    TEST_ASSERT_NULL_MESSAGE(find(k), k);
  Why why = Why::Count;
  TEST_ASSERT_TRUE(never("clr_antKey", why));
  TEST_ASSERT_EQUAL(int(Why::Keys), int(why));
  TEST_ASSERT_TRUE(never("clr_tgToken", why));
}

// ---- refused whole: nothing written -------------------------------------------------------------------------------

// Every web-page-only key, every older protected name and every credential shape, alone or beside an Open key, for
// every caller: refused as a whole, nothing written.
static void test_web_page_only_keys_are_refused_for_everyone() {
  std::vector<std::string> keys;
  const size_t nn = neverCount();
  for (size_t i = 0; i < nn; ++i) keys.push_back(neverRow(i).key);
  for (int i = 0; nimbus::orch::kProtectedConfigKeys[i]; ++i)
    if (!find(nimbus::orch::kProtectedConfigKeys[i])) keys.push_back(nimbus::orch::kProtectedConfigKeys[i]);
  for (const char* k : {"oaiKey", "antKey", "mistKey", "zaiKey", "custKey", "cumuloKey", "tavKey", "newProviderKey"})
    keys.push_back(k);
  for (const std::string& k : keys)
    for (int w = 0; w < kWho; ++w)
      for (const std::string& json : {one(k, "1"), "{\"sfxVol\":5,\"" + k + "\":\"x\"}"}) {
        reset();
        const Run r = runJson(json, callerOf(w));
        const std::string msg = json + " for " + kWhoNames[w];
        TEST_ASSERT_TRUE_MESSAGE(r.whole, msg.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(1, (int)r.steps.size(), msg.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(int(Refusal::Never), int(r.steps[0].refusal), msg.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), msg.c_str());
      }
}

// A key that is no setting refuses the action, even beside a valid one; an empty action changes nothing.
static void test_an_unknown_key_refuses_the_whole_action() {
  for (const char* k : {"dailyWarnX", "volume", "speaker_volume", "Theme", "p_99", "key", ""}) {
    reset();
    const Run r = runJson("{\"type\":\"config\",\"sfxVol\":7,\"" + std::string(k) + "\":1}", callerOf(OwnerNow));
    TEST_ASSERT_TRUE_MESSAGE(r.whole, k);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), k);
  }
  // More keys than one action carries (kMaxKeys): refused whole, nothing written; exactly kMaxKeys runs.
  std::string many = "{\"type\":\"config\"";
  const char* const kOpen[] = {"sfxVol", "sfxLvlN", "sfxLvlO", "scrFlip", "lbRing", "lbSaver", "saverMin", "p_1", "p_7"};
  for (size_t i = 0; i < kMaxKeys + 1; ++i) many += std::string(",\"") + kOpen[i] + "\":" + (i >= 3 && i <= 5 ? "true" : "1");
  reset();
  TEST_ASSERT_TRUE(runJson(many + "}", callerOf(OwnerNow)).whole);
  TEST_ASSERT_EQUAL(0, (int)g.sets.size());
  std::string eight = "{\"type\":\"config\"";
  for (size_t i = 0; i < kMaxKeys; ++i) eight += std::string(",\"") + kOpen[i] + "\":" + (i >= 3 && i <= 5 ? "true" : "1");
  reset();
  TEST_ASSERT_FALSE(runJson(eight + "}", callerOf(OwnerNow)).whole);
  TEST_ASSERT_EQUAL((int)kMaxKeys, (int)g.sets.size());
  reset();
  const Run empty = runJson("{\"type\":\"config\"}", callerOf(OwnerNow));
  TEST_ASSERT_TRUE(empty.whole);
  TEST_ASSERT_EQUAL(0, (int)empty.steps.size());
}

// Every row: a value of the wrong type or outside its range refuses the whole action (beside a valid Open key).
static void test_a_value_that_does_not_fit_refuses_the_whole_action() {
  for (const Row* r : allRows()) {
    int32_t lo = 0, hi = 0;
    rangeOf(*r, nameOf(*r), lo, hi);
    std::vector<std::string> bad = {"null", "{}", "[1]", "3.5"};
    if (r->kind == Kind::Text) {
      bad.push_back("7");
      bad.push_back("\"" + std::string(r->max + 1, 'a') + "\"");
      bad.push_back("\"a\\nb\"");
    } else {
      bad.push_back("\"\"");
      if (r->kind != Kind::Choice) bad.push_back(std::to_string((long long)hi + 1));
      if (r->kind != Kind::Choice) bad.push_back(std::to_string((long long)lo - 1));
      bad.push_back("4294967296");
      if (r->kind != Kind::Bool) bad.push_back("true");
    }
    for (const std::string& v : bad) {
      if (r->id == Id::SfxVol) continue;   // the companion key itself
      reset();
      const std::string json = "{\"type\":\"config\",\"sfxVol\":9,\"" + nameOf(*r) + "\":" + v + "}";
      const Run out = runJson(json, callerOf(OwnerNow));
      TEST_ASSERT_TRUE_MESSAGE(out.whole, json.c_str());
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), json.c_str());
    }
  }
}

// A You-confirm key beside any other key, or two names of one row, refuses the whole action.
static void test_confirm_alone_and_one_name_per_row() {
  for (const Row* r : allRows()) {
    if (r->cls != Class::Confirm) continue;
    reset();
    const Run out = runJson("{\"sfxVol\":3,\"" + nameOf(*r) + "\":" + fitting(*r) + "}", callerOf(OwnerNow));
    TEST_ASSERT_TRUE_MESSAGE(out.whole, r->key);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), r->key);
  }
  reset();
  const Run twice = runJson("{\"posture\":\"dark\",\"p_0\":2}", callerOf(OwnerNow));
  TEST_ASSERT_TRUE(twice.whole);
  TEST_ASSERT_EQUAL(int(Refusal::Mixed), int(twice.steps[0].refusal));
  TEST_ASSERT_EQUAL(0, (int)g.sets.size());
}

// ---- the class of every row for every caller ----------------------------------------------------------------------

// What each class allows each caller (the rule this lane writes down; docs/settings-classes.md).
static Verdict expected(const Row& r, int w, bool loosening) {
  if (w == Member || w == Group) return Verdict::Refuse;
  if (r.cls == Class::Open) return Verdict::Apply;
  if (w == Routine || w == Outside) return Verdict::Refuse;
  if ((r.flags & kMoney) && (w == Voice || w == NoChat)) return Verdict::Refuse;
  return r.cls == Class::Confirm && loosening ? Verdict::Propose : Verdict::Apply;
}

// One row, one caller, one starting state (0: the low value in force, the high one sent; 1: the reverse; 2: none in
// force, the high one sent): the verdict, and a write exactly when applied and the value moves.
static void checkClass(const Row& r, int w, int held, const Value& low, const Value& high) {
  reset();
  if (held < 2) g.held[writerKeyOf(r)] = held == 0 ? low : high;
  const std::string sent = fitting(r, held != 1);
  const bool loosening = held == 2 ? r.cls == Class::Confirm : loosens(r, held == 0 ? low : high, held == 1 ? low : high);
  const Run out = runJson(one(nameOf(r), sent), callerOf(w));
  const std::string msg = std::string(r.key) + " sent " + sent + " held " + std::to_string(held) + " for " + kWhoNames[w];
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)out.steps.size(), msg.c_str());
  const Verdict want = expected(r, w, loosening);
  TEST_ASSERT_EQUAL_MESSAGE(want == Verdict::Refuse, out.whole, msg.c_str());   // a class refusal: the action whole
  TEST_ASSERT_EQUAL_MESSAGE(int(want), int(out.steps[0].verdict), msg.c_str());
  const bool moved = held == 2 || !(low.i == high.i && low.s == high.s);
  TEST_ASSERT_EQUAL_MESSAGE(want == Verdict::Apply && moved ? 1 : 0, (int)g.sets.size(), msg.c_str());
  if (!g.sets.empty()) TEST_ASSERT_EQUAL_STRING_MESSAGE(writerKeyOf(r).c_str(), g.sets[0].first.c_str(), msg.c_str());
}

static Value fittingValue(const Row& r, bool high) {
  ArduinoJson::JsonDocument d;
  deserializeJson(d, fitting(r, high));
  Value v;
  TEST_ASSERT_EQUAL_MESSAGE(int(Fault::None), int(fromJson(r, nameOf(r), d.as<ArduinoJson::JsonVariantConst>(), v)), r.key);
  return v;
}

// Every row x every caller x (a tightening, a loosening, no value in force): the verdict, and a write exactly when
// applied (a proposal or a refusal writes nothing).
static void test_every_row_obeys_its_class_for_every_caller() {
  for (const Row* r : allRows()) {
    const Value low = fittingValue(*r, false), high = fittingValue(*r, true);
    for (int w = 0; w < kWho; ++w)
      for (int held = 0; held < 3; ++held) checkClass(*r, w, held, low, high);
  }
}

// Each You-confirm direction: a tightening applies at once, anything else waits for the owner.
static void test_a_confirm_row_tightens_at_once_and_proposes_a_loosening() {
  const Row* ceil = find("spendCeil");
  const Row* deadline = find("loopDeadline");
  const Row* price = find("rates");
  TEST_ASSERT_NOT_NULL(ceil);
  TEST_ASSERT_NOT_NULL(deadline);
  TEST_ASSERT_NOT_NULL(price);
  auto v = [](int32_t i) { Value x; x.i = i; return x; };
  TEST_ASSERT_FALSE(loosens(*ceil, v(500), v(200)));   // lower: tighter
  TEST_ASSERT_TRUE(loosens(*ceil, v(200), v(500)));
  TEST_ASSERT_TRUE(loosens(*ceil, v(500), v(0)));      // removed
  TEST_ASSERT_FALSE(loosens(*ceil, v(0), v(500)));     // a cap where there was none
  TEST_ASSERT_FALSE(loosens(*ceil, v(500), v(500)));   // unchanged
  TEST_ASSERT_FALSE(loosens(*deadline, v(600), v(60)));   // a shorter turn: tighter
  TEST_ASSERT_TRUE(loosens(*deadline, v(60), v(600)));
  Value a, b;
  a.s = "openai:1:2:3";
  b.s = "openai:1:1:3";
  TEST_ASSERT_TRUE(loosens(*price, a, b));             // a price: every change, lower too
  TEST_ASSERT_TRUE(loosens(*price, b, a));
  TEST_ASSERT_FALSE(loosens(*find("sfxVol"), v(1), v(90)));   // never for another class
}

// ---- writes -------------------------------------------------------------------------------------------------------

// The value in force again writes nothing (nothing to record or tell); a refused write is told as not saved.
static void test_unchanged_writes_nothing_and_a_refused_write_is_told() {
  for (const Row* r : allRows()) {
    ArduinoJson::JsonDocument d;
    deserializeJson(d, fitting(*r, true));
    Value v;
    fromJson(*r, nameOf(*r), d.as<ArduinoJson::JsonVariantConst>(), v);
    std::string err;
    reset();
    g.held[writerKeyOf(*r)] = v;
    if (r->id != Id::ClockSync && r->id != Id::RevertOverrides && r->id != Id::ParamClear) {
      TEST_ASSERT_EQUAL_MESSAGE(int(Outcome::Unchanged), int(write(*r, writerKeyOf(*r), v, writer(), err)), r->key);
      TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), r->key);
    }
    reset();
    g.refuse = true;
    TEST_ASSERT_EQUAL_MESSAGE(int(Outcome::NotSaved), int(write(*r, writerKeyOf(*r), v, writer(), err)), r->key);
    TEST_ASSERT_EQUAL_STRING("full", err.c_str());
  }
  // No writer at all: nothing is claimed.
  std::string err;
  Value v;
  TEST_ASSERT_EQUAL(int(Outcome::NotSaved), int(write(*find("sfxVol"), "sfxVol", v, Writer(), err)));
}

// ---- property: random keys and values -----------------------------------------------------------------------------

static std::string randomText(std::mt19937& rng, size_t maxLen) {
  static const char kChars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_:-,.|()\" \\\n\t{}[]";
  std::string s;
  const size_t n = rng() % (maxLen + 1);
  for (size_t i = 0; i < n; ++i) s += kChars[rng() % (sizeof(kChars) - 1)];
  return s;
}

static std::string randomValue(std::mt19937& rng) {
  switch (rng() % 9) {
    case 0: return std::to_string((long long)(int32_t)rng());
    case 1: return std::to_string((long long)rng() % 200 - 50);
    case 2: return rng() % 2 ? "true" : "false";
    case 3: return "null";
    case 4: return "1e40";
    case 5: return "-0.5";
    case 6: return "[\"a\",1]";
    case 7: return "\"" + std::string(rng() % 6000, 'x') + "\"";
    default: {
      ArduinoJson::JsonDocument d;
      d.set(randomText(rng, 40));
      std::string out;
      serializeJson(d, out);
      return out;
    }
  }
}

// A key drawn from the table, the web-page-only list, a mutation of either, or noise.
static std::string randomKey(std::mt19937& rng) {
  const std::vector<const Row*> rs = allRows();
  const size_t nn = neverCount();
  std::string k = rng() % 2 ? nameOf(*rs[rng() % rs.size()]) : std::string(neverRow(rng() % nn).key);
  switch (rng() % 5) {
    case 0: return k;
    case 1: k[rng() % k.size()] ^= 0x20; return k;   // a case flip
    case 2: return k + randomText(rng, 3);
    case 3: return randomText(rng, 3) + k;
    default: return randomText(rng, 12);
  }
}

// 4,000 random actions for random callers: no crash; a whole refusal writes nothing; every write fits its row (the
// row's own range, choices and length); a key found by no row is never written.
static void test_random_actions_never_write_outside_a_row() {
  std::mt19937 rng(20261221);
  for (int i = 0; i < 4000; ++i) {
    std::string json = "{\"type\":\"config\"";
    const int keys = 1 + int(rng() % 3);
    for (int k = 0; k < keys; ++k) {
      ArduinoJson::JsonDocument kd;
      kd.set(randomKey(rng));
      std::string ks;
      serializeJson(kd, ks);
      json += "," + ks + ":" + randomValue(rng);
    }
    json += "}";
    ArduinoJson::JsonDocument d;
    if (deserializeJson(d, json)) continue;   // a duplicate key the parser refuses
    reset();
    Run out;
    run(d.as<ArduinoJson::JsonObjectConst>(), callerOf(int(rng() % kWho)), writer(), out);
    if (out.whole) TEST_ASSERT_EQUAL_MESSAGE(0, (int)g.sets.size(), json.c_str());
    for (const auto& s : g.sets) {
      const Row* r = find(s.first);
      TEST_ASSERT_NOT_NULL_MESSAGE(r, json.c_str());
      int32_t lo = 0, hi = 0;
      rangeOf(*r, s.first, lo, hi);
      if (r->kind == Kind::Text) {
        TEST_ASSERT_TRUE_MESSAGE(s.second.s.size() <= (size_t)r->max, json.c_str());
      } else if (r->kind != Kind::Choice) {
        TEST_ASSERT_TRUE_MESSAGE(s.second.i >= lo && s.second.i <= hi, json.c_str());
      }
    }
  }
}

// ---- the web page's text and the shared checks --------------------------------------------------------------------

// The page posts text: a bool is 1/0/true/false only, a number is digits only, a choice its index or name.
static void test_the_page_text_reads_by_the_same_rows() {
  Value v;
  const Row* flip = find("scrFlip");
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*flip, "scrFlip", "1", v)));
  TEST_ASSERT_EQUAL(1, v.i);
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*flip, "scrFlip", "false", v)));
  TEST_ASSERT_EQUAL(0, v.i);
  for (const char* bad : {"on", "", "2", "yes", " 1"}) TEST_ASSERT_NOT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*flip, "scrFlip", bad, v)), bad);
  const Row* vol = find("sfxVol");
  for (const char* bad : {"12a", " 12", "101", "-1", "", "99999999999"})
    TEST_ASSERT_NOT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*vol, "sfxVol", bad, v)), bad);
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*vol, "sfxVol", "100", v)));
  const Row* lvl = find("p_0");
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*lvl, "p_0", "2", v)));
  TEST_ASSERT_EQUAL(2, v.i);
  TEST_ASSERT_EQUAL_STRING("full", v.s.c_str());
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*lvl, "posture", "calm", v)));
  TEST_ASSERT_EQUAL(1, v.i);
  const Row* cache = find("cacheMin");
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*cache, "e2_cache_min", "60", v)));
  TEST_ASSERT_EQUAL(60, v.i);
  for (const char* bad : {"30", "1", "0", "61"}) TEST_ASSERT_NOT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*cache, "e2_cache_min", bad, v)), bad);
  const Row* tz = find("devTz");
  TEST_ASSERT_EQUAL(int(Fault::Check), int(fromText(*tz, "devTz", "Not a zone!", v)));
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*tz, "devTz", "", v)));   // blank: UTC
  const Row* day = find("dayStart");
  TEST_ASSERT_EQUAL(int(Fault::Check), int(fromText(*day, "day_starts", "25:00", v)));
  // E2-SAY1: when quiet hours end, under both names; always a time (22:00 is none), only in a message the owner writes.
  const Row* quiet = find("quiet_end");
  TEST_ASSERT_NOT_NULL(quiet);
  TEST_ASSERT_TRUE(quiet == find("quietEnd") && quiet->cls == Class::Attended && quiet->id == Id::QuietEnd);
  for (const char* t : {"00:00", "07:30", "22:00", "23:59"})
    TEST_ASSERT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*quiet, "quiet_end", t, v)), t);
  for (const char* t : {"", "7:30", "24:00", "07:60", "0730", "07:30 "})
    TEST_ASSERT_NOT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*quiet, "quiet_end", t, v)), t);
  const Row* theme = find("theme");
  TEST_ASSERT_EQUAL(int(Fault::Check), int(fromText(*theme, "theme", "nosuchtheme", v)));
  const Row* name = find("devName");
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*name, "devName", "", v)));   // clears the name
  TEST_ASSERT_EQUAL(int(Fault::Text), int(fromText(*name, "devName", "desk\x01", v)));
  // The name is the one the device would store (identity::sanitizeName), never cleaned behind the owner's back.
  for (const char* bad : {"desk  two", " desk", "desk!", "desk/two"})
    TEST_ASSERT_EQUAL_MESSAGE(int(Fault::Check), int(fromText(*name, "devName", bad, v)), bad);
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*name, "devName", "Desk-2 b_c", v)));
}

// The sub-agent order keeps known providers once each, in order, whatever the model echoes.
static void test_priority_list_keeps_known_providers_once() {
  TEST_ASSERT_EQUAL_STRING("openai,mistral,custom", priorityList("OpenAI (paused now), mistral, openai, bogus,custom").c_str());
  TEST_ASSERT_EQUAL_STRING("", priorityList("(paused) , ,").c_str());
  const Row* p = find("priority");
  Value v;
  TEST_ASSERT_EQUAL(int(Fault::Check), int(fromText(*p, "subPrio", "bogus", v)));
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*p, "subPrio", "anthropic (paused), zai", v)));
  TEST_ASSERT_EQUAL_STRING("anthropic,zai", v.s.c_str());
}

// A spend cap is none (0) or at least 1 USD (SpendCeiling::kMinLimitMicro), in both readings; a warning takes a cent.
static void test_a_cap_is_none_or_one_dollar_up() {
  Value v;
  for (const char* cap : {"spendCeil", "dailyCap"}) {
    const Row* r = find(cap);
    for (const char* bad : {"1", "50", "99"}) TEST_ASSERT_EQUAL_MESSAGE(int(Fault::Range), int(fromText(*r, cap, bad, v)), bad);
    for (const char* ok : {"0", "100", "250000"}) TEST_ASSERT_EQUAL_MESSAGE(int(Fault::None), int(fromText(*r, cap, ok, v)), ok);
    ArduinoJson::JsonDocument d;
    d.set(50);
    TEST_ASSERT_EQUAL(int(Fault::Range), int(fromJson(*r, cap, d.as<ArduinoJson::JsonVariantConst>(), v)));
  }
  TEST_ASSERT_EQUAL(int(Fault::None), int(fromText(*find("dailyWarn"), "dailyWarn", "1", v)));
}

static void test_price_and_limit_fields_read_strictly() {
  std::string prov;
  uint32_t a = 0, b = 0, c = 0;
  uint64_t cents = 0;
  TEST_ASSERT_TRUE(parseProviderRates("anthropic:300:1500:0", prov, a, b, c));
  TEST_ASSERT_EQUAL_STRING("anthropic", prov.c_str());
  TEST_ASSERT_EQUAL(1500u, b);
  for (const char* bad : {"anthropic:300:1500", "anthropic:3:4:5:6", "bogus:1:2:3", "openai:-1:2:3", "openai:1:2:x",
                          "openai:999999999:1:1", ":1:2:3"})
    TEST_ASSERT_FALSE_MESSAGE(parseProviderRates(bad, prov, a, b, c), bad);
  TEST_ASSERT_TRUE(parseProviderCents("tavily:500", prov, cents));
  TEST_ASSERT_EQUAL(500u, (unsigned)cents);
  for (const char* bad : {"openai:", "openai:5x", "bogus:5", "openai:100000001", "500"})
    TEST_ASSERT_FALSE_MESSAGE(parseProviderCents(bad, prov, cents), bad);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_name_finds_its_own_row_once);
  RUN_TEST(test_every_param_has_a_row_with_its_own_range);
  RUN_TEST(test_prefix_rows_take_only_their_suffix);
  RUN_TEST(test_web_page_only_keys_are_refused_for_everyone);
  RUN_TEST(test_an_unknown_key_refuses_the_whole_action);
  RUN_TEST(test_a_value_that_does_not_fit_refuses_the_whole_action);
  RUN_TEST(test_confirm_alone_and_one_name_per_row);
  RUN_TEST(test_every_row_obeys_its_class_for_every_caller);
  RUN_TEST(test_a_confirm_row_tightens_at_once_and_proposes_a_loosening);
  RUN_TEST(test_unchanged_writes_nothing_and_a_refused_write_is_told);
  RUN_TEST(test_random_actions_never_write_outside_a_row);
  RUN_TEST(test_the_page_text_reads_by_the_same_rows);
  RUN_TEST(test_priority_list_keeps_known_providers_once);
  RUN_TEST(test_a_cap_is_none_or_one_dollar_up);
  RUN_TEST(test_price_and_limit_fields_read_strictly);
  return UNITY_END();
}
