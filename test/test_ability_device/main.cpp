// test_ability_device - the PRODUCT device side of the ability table (src/agent/ability_device.cpp, lane E2-ABL1) over a
// recording store, a scripted answer of GET /router/abilities and a recording notice.
//   - Cumulo's list: stored only when it can be read, taken away by a 404, kept over any other answer;
//   - a Cumulo key without a list asks for one from a minute after the start on until Cumulo answered, and again when a
//     route was refused, at most once an hour (the model lists' own queue); a list that can change any day comes again;
//   - the notice goes out once, its bits are stored only when it was accepted, and it is not repeated when they cannot be.
#include <unity.h>

#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define NIMBUS_ENGINE 2
#include "../../src/agent/ability_device.cpp"
#include "nimbus/orch/model_refresh.h"   // the lists' queue

namespace fake {
std::map<std::string, std::string> keys;   // provider -> key
uint32_t setting = 0;
bool settingFull = false;
std::string stored;          // the list on flash
int writes = 0, edits = 0;
bool flashFull = false;
bool rejected = false;       // Cumulo's answer to the key
std::map<std::string, int8_t> verdicts;   // what the last check said of a key; none: that it works
std::set<std::string> unknown;            // ... and the keys it answered with a 401: a 403 is verdict 0 alone
std::string stt;             // who listens, as chosen ("" = never)
std::string embeds = "openai";
uint32_t now = 0;            // the main loop's clock
bool flash = true;
std::string over;            // the providers whose monthly limit is reached, each in blanks
int ledgerAsks = 0;          // reads that wait for the ledger
bool ledgerBusy = false;     // a write holds it
std::string tts = "openai";
int status = 0;              // the router's answer
std::string body;
int asked = 0;               // GETs of the list
nimbus::orch::ModelRefreshQueue* queue = nullptr;   // the device's own
std::vector<std::string> refreshes, notices;
bool accept = true;          // the owner's chat takes a message
void (*meanwhile)() = nullptr;      // what another task does while a notice is sent
void (*whileReading)() = nullptr;   // ... and while the list is read
}  // namespace fake

namespace nimbus::errlog {
void append(const std::string&, const char*) {}
}  // namespace nimbus::errlog
namespace agent {
bool flashMounted() { return fake::flash; }
providers::ProviderDeps deviceProviderDeps() { return providers::ProviderDeps(); }
namespace store {
String key(const char* p) { return String(fake::keys.count(p) ? fake::keys[p].c_str() : ""); }
#define FAKE_KEY(G, H, P)     \
  String G() { return key(P); } \
  bool H() { return fake::keys.count(P) != 0; }
FAKE_KEY(openaiKey, hasOpenaiKey, "openai")
FAKE_KEY(anthropicKey, hasAnthropicKey, "anthropic")
FAKE_KEY(mistralKey, hasMistralKey, "mistral")
FAKE_KEY(zaiKey, hasZaiKey, "zai")
FAKE_KEY(cumuloKey, hasCumuloKey, "cumulo")
FAKE_KEY(tavilyKey, hasTavilyKey, "tavily")
int8_t verifyResult(const String& p) {
  const auto it = fake::verdicts.find(p.c_str());
  return fake::rejected || fake::unknown.count(p.c_str()) ? 0 : it == fake::verdicts.end() ? 1 : it->second;
}
bool keyRefused(const String& p) { return fake::unknown.count(p.c_str()) != 0; }
String cumuloBase() { return String("https://my.cumulo.example/"); }
bool isOver(const String& p) { return fake::over.find(std::string(" ") + p.c_str() + " ") != std::string::npos; }
bool providerOverBudget(const String& p) {
  ++fake::ledgerAsks;
  return isOver(p);
}
bool overBudgetNow(const String& p, bool& over, bool wait) {
  fake::ledgerAsks += wait;
  if (fake::ledgerBusy) return false;
  over = isOver(p);
  return true;
}
String sttChosen() { return String(fake::stt.c_str()); }
String ttsChosen() { return String(fake::tts.c_str()); }
bool ttsEnabled() { return true; }
String resolvedOrchHost() { return String("anthropic"); }
String embedProvider() { return String(fake::embeds.c_str()); }
uint32_t abilitySetting() { return fake::setting; }
bool changeAbilitySetting(const std::function<uint32_t(uint32_t)>& edit) {
  ++fake::edits;
  if (fake::settingFull) return false;
  fake::setting = edit(fake::setting);
  return true;
}
std::string routerAbilities() { return fake::stored; }
bool setRouterAbilities(const std::string& json) {
  if (fake::flashFull) return false;
  fake::writes += json != fake::stored;
  fake::stored = json;
  return true;
}
}  // namespace store
namespace model_refresh {
nimbus::orch::RefreshAsk request(const char* provider, const char*) {
  const auto a = fake::queue->request(provider, store::key(provider).length() != 0, fake::now);
  if (a != nimbus::orch::RefreshAsk::Queued) return a;
  fake::refreshes.push_back(provider);
  fake::queue->started(provider, fake::now);   // the model list itself is read well
  fake::queue->finished(provider, false, fake::now);
  return a;
}
}  // namespace model_refresh
namespace notice {
bool toOwner(const String& text, Resolver, bool, bool) {
  if (fake::accept) fake::notices.push_back(text.c_str());
  if (fake::meanwhile) fake::meanwhile();
  return fake::accept;
}
}  // namespace notice
namespace ability {
int getList(const Door& door, uint32_t, std::string& body) {
  ++fake::asked;
  TEST_ASSERT_EQUAL_STRING("my.cumulo.example", door.host.c_str());
  TEST_ASSERT_EQUAL_STRING("tok-cumulo", door.key.c_str());
  body = fake::body;
  if (fake::whileReading) fake::whileReading();
  return fake::status;
}
}  // namespace ability
}  // namespace agent

namespace ab = agent::ability;
using nimbus::orch::Ability;
using nimbus::orch::AbilityState;
using nimbus::orch::Who;

static const char kList[] = R"({"v":1,"charged":true,"abilities":[
 {"id":"web_search","open":true,"via":[{"upstream":"openai","path":"/v1/responses","model":"gpt-6-luna","micro_usd":10000,"credits":2,"credits_max":5,"cap":2}]},
 {"id":"image","open":true,"via":[{"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.5-flare","quality":"medium","micro_usd":13200,"credits":2,"credits_max":8}]}]})";

static std::string slurp(const char* path) {
  std::ifstream f(path);
  TEST_ASSERT_TRUE_MESSAGE(f.good(), path);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
static void answer(int status, const char* body) {
  fake::status = status;
  fake::body = body;
  ab::afterCumuloList(15000);
}
static void look(uint32_t nowMs) { ab::tick(devfake::nowMs() = fake::now = nowMs); }
static void isState(AbilityState want, Ability a) { TEST_ASSERT_EQUAL_INT((int)want, (int)ab::state(a)); }

void setUp() {
  fake::keys = {{"cumulo", "tok-cumulo"}};
  fake::setting = 0;
  fake::settingFull = fake::ledgerBusy = fake::flashFull = fake::rejected = false;
  static nimbus::orch::ModelRefreshQueue queue;
  queue = nimbus::orch::ModelRefreshQueue();
  fake::queue = &queue;
  fake::over.clear();
  fake::accept = fake::flash = true;
  fake::tts = fake::embeds = "openai";
  fake::stt.clear();
  fake::verdicts.clear();
  fake::unknown.clear();
  nimbus::orch::providerPark().clear();
  fake::refreshes.clear();
  fake::notices.clear();
  answer(404, "");   // no list, no route refused
  fake::writes = fake::asked = fake::ledgerAsks = fake::edits = 0;
  ab::g_toldNow = 0;
  ab::g_newToTell = false;
  for (auto& mark : ab::g_voiceEnded) mark = 0;
}
void tearDown() {}

static void test_the_list_is_stored_when_it_reads_and_kept_over_a_fault() {
  isState(AbilityState::NotOffered, Ability::Search);
  answer(200, kList);
  TEST_ASSERT_EQUAL_STRING(kList, fake::stored.c_str());
  isState(AbilityState::NotTold, Ability::Search);
  answer(200, kList);
  TEST_ASSERT_EQUAL_MESSAGE(1, fake::writes, "the same list is not written again");
  const struct { int status; const char* body; } faults[] = {{0, ""}, {500, "x"}, {401, "{}"}, {200, "<html>"}, {200, "{\"v\":2,\"abilities\":[]}"}};
  for (const auto& f : faults) {
    answer(f.status, f.body);
    TEST_ASSERT_EQUAL_STRING(kList, fake::stored.c_str());
    isState(AbilityState::NotTold, Ability::ImageMake);
  }
  answer(404, "not found");   // a Cumulo that has no such list any more
  TEST_ASSERT_EQUAL_STRING("", fake::stored.c_str());
  isState(AbilityState::NotOffered, Ability::Search);
  isState(AbilityState::NotOffered, Ability::ImageMake);
}

static void test_a_refused_route_is_closed_until_the_next_list() {
  answer(200, kList);
  fake::setting = nimbus::orch::withTold(nimbus::orch::withTold(0, Ability::Search, Who::Cumulo, true), Ability::ImageMake, Who::Cumulo, true);
  isState(AbilityState::Ok, Ability::ImageMake);
  ab::routeRefused(Ability::ImageMake);
  isState(AbilityState::Paused, Ability::ImageMake);
  isState(AbilityState::Ok, Ability::Search);
  answer(500, "");
  isState(AbilityState::Paused, Ability::ImageMake);
  answer(200, kList);
  isState(AbilityState::Ok, Ability::ImageMake);
}

static void test_the_view_reads_the_keys_and_what_holds_them_off() {
  fake::keys = {{"tavily", "tok-t"}, {"openai", "tok-o"}};
  nimbus::orch::AbilityView v = ab::view();
  TEST_ASSERT_EQUAL_HEX8(nimbus::orch::whoBit(Who::Tavily) | nimbus::orch::whoBit(Who::OpenAI), v.keyed);
  TEST_ASSERT_EQUAL_HEX8(v.keyed, v.open);
  TEST_ASSERT_EQUAL_STRING("tok-o", ab::doorOf(Who::OpenAI).key.c_str());
  TEST_ASSERT_EQUAL_STRING("api.openai.com", ab::doorOf(Who::OpenAI).host.c_str());
  TEST_ASSERT_EQUAL(0, (int)ab::doorOf(Who::Auto).key.length());
  const auto pd = ab::deps();
  TEST_ASSERT_TRUE(pd->abilityView && pd->cumuloHead);
  TEST_ASSERT_FALSE_MESSAGE(bool(pd->routerBase), "a turn of the provider itself is never sent through Cumulo");
}

static AbilityState toCall(Ability a) { return nimbus::orch::abilityState(a, ab::viewToCall(a)); }

// The owner's monthly limit on tokens or calls: the call asks for it, of whoever would pay, and of nobody else.
static void test_a_call_asks_for_the_limit_of_who_would_pay() {
  using namespace nimbus::orch;
  fake::keys = {{"openai", "tok-o"}, {"anthropic", "tok-a"}, {"cumulo", "tok-cumulo"}};
  fake::setting = withTold(0, Ability::Search, Who::OpenAI, true);
  fake::over = " anthropic cumulo ";
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)toCall(Ability::Search));
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)toCall(Ability::ImageMake));
  TEST_ASSERT_EQUAL_MESSAGE(2, fake::ledgerAsks, "once a call, whatever rows its payer has");
  fake::over = " openai ";
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Paused, (int)toCall(Ability::Search));
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Paused, (int)toCall(Ability::ImageMake));
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Paused, (int)abilityState(Ability::Search, ab::deps()->abilityView()));

  // The three old searches, in their order: the one over its limit is passed by.
  fake::setting = 0;
  fake::keys = {{"tavily", "tok-t"}, {"mistral", "tok-m"}, {"zai", "tok-z"}, {"openai", "tok-o"}};
  const struct { const char* over; Who who; AbilityState state; } rows[] = {
      {"", Who::Tavily, AbilityState::Ok},
      {" tavily ", Who::Mistral, AbilityState::Ok},
      {" tavily mistral ", Who::Zai, AbilityState::Ok},
      {" tavily mistral zai ", Who::Tavily, AbilityState::Paused}};   // today's refusal: no new key pays for it
  for (const auto& r : rows) {
    fake::over = r.over;
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)r.who, (int)abilityRoute(Ability::Search, ab::viewToCall(Ability::Search)).who, r.over);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)r.state, (int)toCall(Ability::Search), r.over);
  }
}

// The ledger's lock can be held across a flash write: a listing of the tools, the main loop's look and a press of hold
// to talk never wait for it.
static void test_nothing_but_a_call_waits_for_the_ledger() {
  fake::keys = {{"tavily", "t"}, {"openai", "o"}, {"cumulo", "tok-cumulo"}};
  fake::over = " tavily openai cumulo ";
  isState(AbilityState::Ok, Ability::Search);   // listed, as before: the call says that the limit is reached
  isState(AbilityState::Ok, Ability::ImageMake);
  ab::view(nimbus::orch::PaidSeam::Stt);
  ab::view(nimbus::orch::PaidSeam::Tts);
  look(400000);
  ab::pageJson();
  TEST_ASSERT_EQUAL(0, fake::ledgerAsks);
}

static std::string pageState(int card) {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, ab::pageJson()));
  return d["abilities"][card]["state"] | "";
}
static void test_the_page_shows_a_limit_and_keeps_the_last_answer() {
  fake::keys = {{"openai", "o"}};
  TEST_ASSERT_EQUAL_STRING("ok", pageState(1).c_str());
  fake::over = " openai ";
  fake::ledgerBusy = true;
  TEST_ASSERT_EQUAL_STRING("ok", pageState(1).c_str());   // what it last knew
  fake::ledgerBusy = false;
  TEST_ASSERT_EQUAL_STRING("paused", pageState(1).c_str());
  TEST_ASSERT_EQUAL_STRING("ok", pageState(2).c_str());   // voice has no such limit
  fake::over.clear();
  fake::ledgerBusy = true;
  TEST_ASSERT_EQUAL_STRING("paused", pageState(1).c_str());
  fake::ledgerBusy = false;
  TEST_ASSERT_EQUAL_STRING("ok", pageState(1).c_str());
}

static void test_the_notice_goes_out_once_and_is_stored_when_it_was_taken() {
  answer(200, kList);
  look(60000);
  TEST_ASSERT_TRUE(ab::noticePending());
  fake::accept = false;
  ab::sendNotice();
  TEST_ASSERT_EQUAL(0, (int)fake::setting);
  isState(AbilityState::NotTold, Ability::Search);
  look(100000);
  TEST_ASSERT_TRUE_MESSAGE(ab::noticePending(), "not taken: asked again");
  fake::accept = true;
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
  TEST_ASSERT_TRUE(fake::notices[0].find("credits") != std::string::npos);
  isState(AbilityState::Ok, Ability::Search);
  isState(AbilityState::Ok, Ability::ImageMake);
  look(140000);
  TEST_ASSERT_FALSE(ab::noticePending());
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
}

// Tavily's calls are used up and Mistral would search from now on: with nobody told, as before v6.5.0; else named first.
static void test_the_next_payer_under_a_limit_is_told_too() {
  using namespace nimbus::orch;
  fake::keys = {{"tavily", "tok-t"}, {"mistral", "tok-m"}};
  fake::over = " tavily ";
  ab::sendNotice();
  TEST_ASSERT_EQUAL(0, (int)fake::notices.size());
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)toCall(Ability::Search));
  fake::setting = withTold(withTold(0, Ability::Search, Who::OpenAI, true), Ability::Search, Who::Tavily, true);
  TEST_ASSERT_EQUAL_INT((int)AbilityState::NotTold, (int)toCall(Ability::Search));
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
  TEST_ASSERT_TRUE_MESSAGE(fake::notices[0].find("your Mistral key") != std::string::npos, fake::notices[0].c_str());
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)toCall(Ability::Search));
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)abilityRoute(Ability::Search, ab::viewToCall(Ability::Search)).who);
}

// The settings storage is full: the message is not repeated in this start, and what it named works in this start.
static void test_a_notice_that_could_not_be_stored_is_not_sent_again_in_this_start() {
  answer(200, kList);
  fake::settingFull = true;
  look(180000);
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
  isState(AbilityState::Ok, Ability::Search);
  TEST_ASSERT_EQUAL_INT((int)AbilityState::Ok, (int)toCall(Ability::ImageMake));
  look(220000);
  TEST_ASSERT_FALSE(ab::noticePending());
}

// What the owner chose stands: a notice stores only that something was told, whatever the setting was when it was made.
static void test_a_notice_leaves_every_choice_and_switch_as_it_is() {
  using namespace nimbus::orch;
  fake::keys = {{"openai", "tok-o"}, {"anthropic", "tok-a"}};
  fake::setting = withBy(0, Ability::Search, Who::OpenAI);
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
  fake::keys = {{"anthropic", "tok-a"}, {"cumulo", "tok-cumulo"}};
  answer(200, kList);
  fake::setting = withTold(withBy(fake::setting, Ability::Search, Who::Cumulo), Ability::Search, Who::Cumulo, true);   // on the page
  ab::sendNotice();   // pictures
  TEST_ASSERT_EQUAL(2, (int)fake::notices.size());
  TEST_ASSERT_EQUAL_INT((int)Who::Cumulo, (int)abilityBy(fake::setting, Ability::Search));
  isState(AbilityState::Ok, Ability::Search);

  // Told of one payer, then of another: the second takes the first one's place, and both notices went out once.
  fake::keys = {{"cumulo", "tok-cumulo"}};
  fake::setting = withTold(0, Ability::Search, Who::OpenAI, true);
  ab::sendNotice();   // the OpenAI key is gone: search and pictures over Cumulo
  TEST_ASSERT_EQUAL(3, (int)fake::notices.size());
  isState(AbilityState::Ok, Ability::Search);
  ab::sendNotice();
  TEST_ASSERT_EQUAL(3, (int)fake::notices.size());

  // Pictures were off at the first notice, and are switched on later: they get a notice of their own.
  fake::setting = withOn(0, Ability::ImageMake, false);
  ab::sendNotice();
  TEST_ASSERT_EQUAL(4, (int)fake::notices.size());
  fake::setting = withOn(fake::setting, Ability::ImageMake, true);
  isState(AbilityState::NotTold, Ability::ImageMake);
  ab::sendNotice();
  TEST_ASSERT_EQUAL(5, (int)fake::notices.size());
  isState(AbilityState::Ok, Ability::ImageMake);

  fake::setting = withOn(0, Ability::ImageMake, false);
  fake::meanwhile = [] { fake::setting = withOn(fake::setting, Ability::ImageMake, true); };   // the page, while it is sent
  ab::sendNotice();
  fake::meanwhile = nullptr;
  TEST_ASSERT_TRUE_MESSAGE(abilityOn(fake::setting, Ability::ImageMake), "the owner's change is lost");
}

// "charged" and the rows belong to a key: with another one they are nothing.
static void test_another_cumulo_key_starts_without_a_list() {
  answer(200, kList);
  isState(AbilityState::NotTold, Ability::Search);
  ab::routeRefused(Ability::ImageMake);
  ab::cumuloKeyChanged();
  TEST_ASSERT_EQUAL_STRING("", fake::stored.c_str());
  isState(AbilityState::NotRead, Ability::Search);   // nobody knows yet what this key may do
  fake::whileReading = [] { fake::keys["cumulo"] = "tok-other"; };   // the key is replaced while the old one's list is read
  answer(200, kList);
  fake::whileReading = nullptr;
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", fake::stored.c_str(), "a list of the key that is gone");
  isState(AbilityState::NotRead, Ability::Search);
  fake::keys["cumulo"] = "tok-cumulo";
  answer(402, "{}");   // an empty wallet: still no list
  isState(AbilityState::NotRead, Ability::ImageMake);
  answer(404, "");
  isState(AbilityState::NotOffered, Ability::ImageMake);
}

// The voice of an own key is gone (OpenAI ends it on 6 January 2027): remembered in this start, for that key alone.
static void test_an_ended_voice_is_remembered_until_its_key_changes() {
  fake::keys = {{"openai", "tok-o"}};
  isState(AbilityState::Ok, Ability::VoiceOut);
  ab::voiceEnded(Who::OpenAI);
  isState(AbilityState::Ended, Ability::VoiceOut);
  TEST_ASSERT_FALSE(nimbus::orch::abilityRoute(Ability::VoiceOut, ab::view(nimbus::orch::PaidSeam::Tts)).known);
  TEST_ASSERT_TRUE(ab::pageJson().find("OpenAI's voice is no longer offered.") != std::string::npos);
  isState(AbilityState::Ok, Ability::VoiceIn);
  // Another key has a voice: its owner is told once whose it is and what it costs, and then it speaks (lane E2-VOX651).
  fake::setting = withOn(0, Ability::ImageMake, false);   // nothing else is new
  fake::setting = withOn(fake::setting, Ability::Search, false);
  fake::keys["mistral"] = "tok-m";
  isState(AbilityState::NotTold, Ability::VoiceOut);
  const size_t before = fake::notices.size();
  ab::sendNotice();
  ab::sendNotice();
  TEST_ASSERT_EQUAL(before + 1, fake::notices.size());
  TEST_ASSERT_EQUAL(0, (int)fake::notices.back().find("OpenAI's voice is no longer offered. Your assistant can now answer with voice notes (about $0.016 a minute) with your Mistral key."));
  isState(AbilityState::Ok, Ability::VoiceOut);
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)nimbus::orch::abilityRoute(Ability::VoiceOut, ab::view(nimbus::orch::PaidSeam::Tts)).who);
  ab::voiceEnded(Who::Mistral);   // both are remembered
  isState(AbilityState::Ended, Ability::VoiceOut);
  fake::keys["mistral"] = "tok-n";
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)nimbus::orch::abilityRoute(Ability::VoiceOut, ab::view(nimbus::orch::PaidSeam::Tts)).who);
  fake::keys.erase("mistral");
  isState(AbilityState::Ended, Ability::VoiceOut);
  fake::keys["openai"] = "tok-other";   // a key of another project may have it
  isState(AbilityState::Ok, Ability::VoiceOut);
}

// The list is asked for until Cumulo answered for it, and again when it refused a route: at most once an hour.
static void test_a_list_that_is_missing_is_asked_for_until_cumulo_answered() {
  const uint32_t hour = 3600000;
  uint32_t t = 440000;
  auto asks = [&t](uint32_t later) {   // looks every 30 s for that long
    const size_t before = fake::refreshes.size();
    for (const uint32_t end = t + later; t < end; t += 30000) look(t);
    return int(fake::refreshes.size() - before);
  };
  ab::cumuloKeyChanged();   // nothing is known of this key's Cumulo
  TEST_ASSERT_EQUAL(1, asks(hour));
  TEST_ASSERT_EQUAL_STRING("cumulo", fake::refreshes[0].c_str());
  answer(0, "");
  TEST_ASSERT_EQUAL(1, asks(hour));
  answer(502, "x");
  TEST_ASSERT_EQUAL(1, asks(hour));
  answer(200, "<html>");
  TEST_ASSERT_EQUAL(1, asks(hour));
  answer(200, kList);
  TEST_ASSERT_EQUAL_MESSAGE(0, asks(2 * hour), "a list is there");
  ab::routeRefused(Ability::ImageMake);
  TEST_ASSERT_EQUAL(1, asks(hour));
  answer(503, "");
  TEST_ASSERT_EQUAL(1, asks(hour));
  answer(200, kList);
  TEST_ASSERT_EQUAL(0, asks(2 * hour));
  answer(404, "");
  TEST_ASSERT_EQUAL_MESSAGE(0, asks(2 * hour), "this Cumulo has none");
  ab::cumuloKeyChanged();
  fake::rejected = true;
  TEST_ASSERT_EQUAL_MESSAGE(0, asks(2 * hour), "a rejected key is the owner's to fix");
  fake::rejected = false;
  TEST_ASSERT_EQUAL(1, asks(hour));
  fake::keys = {{"openai", "tok-o"}};
  TEST_ASSERT_EQUAL(0, asks(2 * hour));
}

// What can end any day is asked for again soon: an ability that Cumulo closed for now every hour, one it leaves out or a
// key it does not charge every six hours (review 2, ruling 696). A list that says all is asked for with the model lists.
static void test_a_list_that_can_change_any_day_is_asked_for_again() {
  const uint32_t hour = 3600000;
  static uint32_t t = 200000000;
  auto asks = [](const char* list, uint32_t later) {   // the list is answered, and every one asked for gets the same
    answer(200, list);
    const size_t before = fake::refreshes.size();
    for (const uint32_t end = t + later; t < end; t += 30000) {
      const size_t was = fake::refreshes.size();
      look(t);
      if (fake::refreshes.size() != was) answer(200, list);
    }
    return int(fake::refreshes.size() - before);
  };
  const std::string all = std::string(kList, std::strlen(kList) - 2) +
                          R"(,{"id":"voice_in","open":true,"via":[]},{"id":"voice_out","open":true,"via":[]}]})";
  auto with = [&all](const char* from, const char* to) {
    std::string s = all;
    const size_t at = s.find(from);
    TEST_ASSERT_TRUE(at != std::string::npos);
    return s.replace(at, std::strlen(from), to);
  };
  look(t);
  TEST_ASSERT_EQUAL(0, asks(all.c_str(), 13 * hour));
  TEST_ASSERT_EQUAL_MESSAGE(2, asks(kList, 13 * hour), "no voice in it");
  TEST_ASSERT_EQUAL_MESSAGE(2, asks(with(R"("charged":true)", R"("charged":false)").c_str(), 13 * hour), "nothing is charged");
  TEST_ASSERT_INT_WITHIN_MESSAGE(1, 12, asks(with(R"("web_search","open":true)", R"("web_search","open":false)").c_str(), 13 * hour), "closed");
  answer(200, all.c_str());   // open again
  look(t += 30000);
  isState(AbilityState::NotTold, Ability::Search);

  // After a start nobody knows how old the stored one is: asked for once, soon.
  const auto started = [](const std::string& list) {
    ab::cumuloKeyChanged();
    ab::g_loaded = false;
    fake::stored = list;
    fake::refreshes.clear();
    look(t += 2 * 3600000);
    return int(fake::refreshes.size());
  };
  TEST_ASSERT_EQUAL(0, started(all));
  TEST_ASSERT_EQUAL(1, started(kList));
}

// The flash is full: what Cumulo offers is still known until the next start.
static void test_a_list_that_could_not_be_stored_is_used() {
  fake::flashFull = true;
  answer(200, kList);
  TEST_ASSERT_EQUAL_STRING("", fake::stored.c_str());
  isState(AbilityState::NotTold, Ability::Search);
}

// The second connection of a refresh gets what the first left of its time, and none when that is too little.
static void test_no_connection_is_opened_for_the_rest_of_a_budget() {
  for (uint32_t ms : {0u, 2999u}) ab::afterCumuloList(ms);
  TEST_ASSERT_EQUAL(0, fake::asked);
  ab::afterCumuloList(3000);
  TEST_ASSERT_EQUAL(1, fake::asked);
}

// The locks take their memory at the start; nothing is written for it.
static void test_the_start_uses_every_lock_once() {
  fake::setting = 5;
  ab::begin();
  TEST_ASSERT_EQUAL(1, fake::edits);
  TEST_ASSERT_EQUAL(5, fake::setting);
  TEST_ASSERT_EQUAL(0, fake::writes);
}

// Lane E2-CURF: what refused a key, a check or an answer, and what shows that it works again.
static void test_a_refused_key_gives_way_to_one_that_works() {
  using namespace nimbus::orch;
  fake::keys = {{"mistral", "tok-m"}, {"cumulo", "tok-cumulo"}};
  fake::tts.clear();
  const std::string all = std::string(kList, std::strlen(kList) - 2) +
      R"(,{"id":"voice_in","open":true,"via":[{"upstream":"openai","path":"/v1/audio/transcriptions","model":"m","credits":1}]},)"
      R"({"id":"voice_out","open":true,"via":[{"upstream":"openai","path":"/v1/audio/speech","model":"m","credits":3}]}]})";
  answer(200, all.c_str());
  const auto are = [](Who w, const char* why) {
    for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut})
      TEST_ASSERT_EQUAL_INT_MESSAGE((int)w, (int)abilityRoute(a, ab::view()).who, why);
  };
  are(Who::Mistral, "its check passed");
  fake::verdicts["mistral"] = -1;
  are(Who::Mistral, "not checked yet: a start");
  fake::verdicts["mistral"] = 0;
  are(Who::Mistral, "a key with limited rights: a 403 to the model list says nothing of a search");
  ArduinoJson::JsonDocument limited;
  TEST_ASSERT_FALSE(deserializeJson(limited, ab::pageJson()));
  for (int i : {0, 2, 3}) TEST_ASSERT_EQUAL_STRING("ok", limited["abilities"][i]["state"] | "");
  fake::unknown = {"mistral"};
  are(Who::Cumulo, "its check said no");
  isState(AbilityState::NotTold, Ability::Search);   // who pays now is told first
  ab::sendNotice();
  TEST_ASSERT_EQUAL(1, (int)fake::notices.size());
  for (Ability a : {Ability::Search, Ability::VoiceIn, Ability::VoiceOut}) isState(AbilityState::Ok, a);
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, ab::pageJson()));
  for (int i : {0, 2, 3}) TEST_ASSERT_EQUAL_STRING("cumulo", d["abilities"][i]["now"] | "");
  fake::stt = fake::tts = "mistral";   // chosen by hand
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)abilityRoute(Ability::VoiceIn, ab::view()).who);
  TEST_ASSERT_EQUAL_INT((int)Who::Mistral, (int)abilityRoute(Ability::VoiceOut, ab::view()).who);
  TEST_ASSERT_FALSE(deserializeJson(d, ab::pageJson()));
  for (int i : {2, 3}) TEST_ASSERT_EQUAL_STRING("paused", d["abilities"][i]["state"] | "");
  fake::stt.clear();
  fake::tts.clear();
  fake::verdicts.clear();
  fake::unknown.clear();
  are(Who::Mistral, "it works again");

  ProviderPark& park = providerPark();
  const uint32_t fp = parkKeyFingerprint("tok-m");
  park.noteAnswer("mistral", PaidSeam::Stt, fp, 403, "{}", 1000);
  are(Who::Mistral, "one model it may not use");
  park.clear();
  park.noteAnswer("mistral", PaidSeam::Stt, fp, 402, "{}", 1000);
  are(Who::Mistral, "no credit is no refused key");
  park.clear();
  park.noteAnswer("mistral", PaidSeam::Stt, fp, 401, "{}", 1000);
  are(Who::Cumulo, "an answer refused it, though its check had passed");
  fake::keys["mistral"] = "tok-other";
  are(Who::Mistral, "another key");
  fake::keys["mistral"] = "tok-m";
  ab::keyAnswered("mistral");   // a check that passed (provider_verify.cpp)
  are(Who::Mistral, "its check passes again");
  TEST_ASSERT_FALSE(park.isParked("mistral"));
  ab::sendNotice();
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)fake::notices.size(), "and all of it was told once");

  // A key with no door of its own here counts the same.
  fake::keys = {{"anthropic", "tok-a"}, {"cumulo", "tok-cumulo"}};
  park.noteAnswer("anthropic", PaidSeam::Chat, parkKeyFingerprint("tok-a"), 401, "{}", 1000);
  TEST_ASSERT_EQUAL_INT((int)Who::Cumulo, (int)abilityRoute(Ability::Search, ab::view()).who);
  fake::keys["anthropic"] = "tok-b";
  TEST_ASSERT_EQUAL_INT((int)Who::Anthropic, (int)abilityRoute(Ability::Search, ab::view()).who);
}

// The memory keeps its model, so what is stored stays comparable; only the way and the payer are Cumulo's.
static void test_the_memory_of_a_refused_key_goes_over_cumulo() {
  const auto card = [] {
    ArduinoJson::JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, ab::pageJson()));
    return std::string(d["abilities"][5]["now"] | "") + " " + (d["abilities"][5]["state"] | "");
  };
  fake::keys = {{"mistral", "tok-m"}, {"cumulo", "tok-cumulo"}};
  fake::embeds = "mistral";
  TEST_ASSERT_FALSE(ab::embedsOverCumulo("mistral"));
  TEST_ASSERT_EQUAL_STRING("mistral ok", card().c_str());
  fake::verdicts["mistral"] = 0;
  TEST_ASSERT_FALSE_MESSAGE(ab::embedsOverCumulo("mistral"), "a 403 to the model list");
  fake::unknown = {"mistral"};
  TEST_ASSERT_TRUE(ab::embedsOverCumulo("mistral"));
  TEST_ASSERT_EQUAL_STRING("cumulo ok", card().c_str());
  for (const char* p : {"cumulo", "anthropic", "zai", ""}) TEST_ASSERT_FALSE_MESSAGE(ab::embedsOverCumulo(p), p);
  fake::unknown.insert("cumulo");   // neither works: it stays where it was, and the page says so
  TEST_ASSERT_FALSE(ab::embedsOverCumulo("mistral"));
  TEST_ASSERT_EQUAL_STRING("mistral paused", card().c_str());
  fake::unknown.erase("cumulo");
  fake::keys.erase("cumulo");
  TEST_ASSERT_FALSE(ab::embedsOverCumulo("mistral"));
  const std::string src = slurp("src/agent/adapters/embeddings.cpp");
  TEST_ASSERT_TRUE(src.find("ability::embedsOverCumulo(provider.c_str())") != std::string::npos);
  TEST_ASSERT_TRUE(slurp("src/agent/provider_verify.cpp").find("if (result == 1) ability::keyAnswered(prov);") != std::string::npos);
}

static void test_the_page_gets_the_table() {
  answer(200, kList);
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE(deserializeJson(d, ab::pageJson()));
  TEST_ASSERT_EQUAL_STRING("not_told", d["abilities"][0]["state"] | "");
  TEST_ASSERT_EQUAL(6, (int)d["abilities"].size());
}

// Who calls it: the model lists' clock and their staged work on the turn task (between turns), and the end of a Cumulo
// list read, once its connection is closed (step 0b).
static void test_the_clock_and_the_notice_ride_the_model_lists() {
  const std::string src = slurp("src/agent/model_refresh.cpp");
  for (const char* call : {"ability::tick(nowMs);", "if (ability::noticePending()) return true;", "if (!slug[0]) return ability::sendNotice();",
                           "ability::begin();"})
    TEST_ASSERT_TRUE_MESSAGE(src.find(call) != std::string::npos, call);
  const std::string verify = slurp("src/agent/provider_verify.cpp");
  const size_t at = verify.find("ability::afterCumuloList(");
  TEST_ASSERT_TRUE(at != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(verify.find("ability::afterCumuloList(", at + 1) == std::string::npos, "one caller");
  // A message that waits goes first, and an inline run's budget holds this connection too, its handshake included.
  TEST_ASSERT_TRUE(verify.find("host && !inlineYieldNow()) ability::afterCumuloList(runWaitMs(15000));") != std::string::npos);
  const std::string own = slurp("src/agent/ability_device.cpp");
  for (const char* wait : {"const uint32_t half = budgetMs / 2;", "c.setHandshakeTimeout((half + 999) / 1000);",
                           "connectHost(c, door.host.c_str(), 443, (int32_t)half)"})
    TEST_ASSERT_TRUE_MESSAGE(own.find(wait) != std::string::npos, wait);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_the_clock_and_the_notice_ride_the_model_lists);
  RUN_TEST(test_the_list_is_stored_when_it_reads_and_kept_over_a_fault);
  RUN_TEST(test_a_refused_route_is_closed_until_the_next_list);
  RUN_TEST(test_the_view_reads_the_keys_and_what_holds_them_off);
  RUN_TEST(test_a_call_asks_for_the_limit_of_who_would_pay);
  RUN_TEST(test_the_page_shows_a_limit_and_keeps_the_last_answer);
  RUN_TEST(test_the_notice_goes_out_once_and_is_stored_when_it_was_taken);
  RUN_TEST(test_a_notice_that_could_not_be_stored_is_not_sent_again_in_this_start);
  RUN_TEST(test_a_notice_leaves_every_choice_and_switch_as_it_is);
  RUN_TEST(test_another_cumulo_key_starts_without_a_list);
  RUN_TEST(test_an_ended_voice_is_remembered_until_its_key_changes);
  RUN_TEST(test_the_page_gets_the_table);
  RUN_TEST(test_a_refused_key_gives_way_to_one_that_works);
  RUN_TEST(test_the_memory_of_a_refused_key_goes_over_cumulo);
  RUN_TEST(test_nothing_but_a_call_waits_for_the_ledger);
  RUN_TEST(test_a_list_that_is_missing_is_asked_for_until_cumulo_answered);
  RUN_TEST(test_a_list_that_can_change_any_day_is_asked_for_again);
  RUN_TEST(test_the_next_payer_under_a_limit_is_told_too);
  RUN_TEST(test_a_list_that_could_not_be_stored_is_used);
  RUN_TEST(test_no_connection_is_opened_for_the_rest_of_a_budget);
  RUN_TEST(test_the_start_uses_every_lock_once);
  return UNITY_END();
}
