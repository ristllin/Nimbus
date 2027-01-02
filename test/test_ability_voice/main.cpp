// test_ability_voice - the PRODUCT transcription of engine 2 (src/agent/adapters/audio_stt.cpp, lane E2-ABL1) over the
// ability table, with a scripted provider behind httpmp::post:
//   - whose key, which path and which model each upload has: an own key as before, Cumulo's list, no list as before;
//   - the second row only when the first model is not there (404, model_not_found), never after a limit or an outage;
//   - switched off, or no key that can: nothing is sent;
//   - each answer is counted under the payer, one that never came as well.
#include <fstream>
#include <iterator>
#include <unity.h>

#include <string>
#include <vector>

#define NIMBUS_ENGINE 2
#include "../../src/agent/adapters/audio_stt.cpp"

namespace orch = nimbus::orch;
using nimbus::orch::Ability;
using nimbus::orch::Who;
using Kind = nimbus::voice::SttResult::Kind;

namespace fake {
orch::AbilityView view;
struct Upload { std::string host, path, model, key; };
std::vector<Upload> sent;
struct Answer { int status; std::string body; };   // 0: no status line came
std::vector<Answer> answers;
std::vector<int> noted;                             // what the park was told
int refusedRoutes = 0, handedBack = 0;
bool parked = false;
std::string key;             // of the provider whose park was asked last
std::vector<std::string> metered;
}  // namespace fake

namespace nimbus::errlog {
void append(const std::string&, const char*) {}
}  // namespace nimbus::errlog
namespace nimbus::heapwatch {
void enter(Tag) {}
void leave(Tag) {}
}  // namespace nimbus::heapwatch
namespace agent {
namespace store {
String sttProvider() { return String(fake::view.voiceInProv.c_str()); }
}  // namespace store
namespace ability {
orch::AbilityView view(orch::PaidSeam seam) {
  TEST_ASSERT_EQUAL_INT((int)orch::PaidSeam::Stt, (int)seam);
  return fake::view;
}
Door doorOf(Who w) { return {String(orch::whoSlug(w)) + ".example", String("key-") + orch::whoSlug(w)}; }
void routeRefused(Ability a) {
  TEST_ASSERT_EQUAL_INT((int)Ability::VoiceIn, (int)a);
  ++fake::refusedRoutes;
}
}  // namespace ability
namespace gate {
orch::ParkVerdict check(const char*, orch::PaidSeam, const String& key) {
  fake::key = key.c_str();   // the one the upload right after it goes out with
  orch::ParkVerdict v;
  v.open = !fake::parked;
  return v;
}
orch::ParkKind noteAnswer(const char* provider, orch::PaidSeam, const String&, int status, const char* body) {
  fake::noted.push_back(status);
  const orch::ParkKind k = orch::parkKindForProvider(provider, status, body);   // the park's own rule: a 403 closes the key
  if (k != orch::ParkKind::None) fake::parked = true;
  return k;
}
void handBack(const char*) { ++fake::handedBack; }
}  // namespace gate
namespace httpmp {
bool post(const char* host, int, const char* path, const String&, const std::vector<Field>& fields, const char*,
          const char*, const char*, const char*, String& body, String& err, const Options&) {
  fake::sent.push_back({host, path, fields[0].value.c_str(), fake::key});
  const fake::Answer a = fake::answers.empty() ? fake::Answer{500, "{}"} : fake::answers.front();
  if (!fake::answers.empty()) fake::answers.erase(fake::answers.begin());
  body = a.body.c_str();
  if (a.status == 200) return true;
  err = String(nimbus::voice::kErrHttpPrefix) + String(a.status);
  return false;
}
}  // namespace httpmp
}  // namespace agent

static const char kHeard[] = R"({"text":"hello there"})";
static const char kNotThere[] = R"({"error":{"message":"m","type":"invalid_request_error","code":"model_not_found"}})";
static const char kList[] = R"({"v":1,"abilities":[{"id":"voice_in","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/transcriptions","model":"gpt-transcribe","unit":"minute","micro_usd":4500}]}]})";

static void onMeter(orch::SpendSeam, const char* provider, const orch::TurnSpend&, uint64_t micro) {
  fake::metered.push_back(std::string(provider) + " " + std::to_string((unsigned long)micro));
}
static void keys(std::initializer_list<Who> who, const char* stored, const char* list = nullptr) {
  fake::view = orch::AbilityView();
  for (Who w : who) fake::view.keyed |= orch::whoBit(w);
  fake::view.open = fake::view.keyed;
  fake::view.voiceInProv = stored;
  if (list) TEST_ASSERT_TRUE(orch::parseRouterAbilities(list, fake::view.router));
}
static nimbus::voice::SttResult hear(std::vector<fake::Answer> answers) {
  static const uint8_t note[2048] = {'O', 'g', 'g', 'S'};
  fake::answers = std::move(answers);
  fake::sent.clear();
  fake::noted.clear();
  fake::handedBack = 0;
  return agent::stt::transcribeCommon(agent::ItemBytes(note, sizeof note), "audio.ogg", "audio/ogg", nullptr, 0, 0);
}
static void isUpload(size_t i, const char* host, const char* path, const char* model) {
  TEST_ASSERT_TRUE(i < fake::sent.size());
  TEST_ASSERT_EQUAL_STRING(host, fake::sent[i].host.c_str());
  TEST_ASSERT_EQUAL_STRING(path, fake::sent[i].path.c_str());
  TEST_ASSERT_EQUAL_STRING(model, fake::sent[i].model.c_str());
}

void setUp() {
  fake::refusedRoutes = 0;
  fake::parked = false;
  fake::metered.clear();
  orch::installSeamMeter(&onMeter);
}
void tearDown() {}

static void test_an_own_key_is_asked_as_before() {
  keys({Who::Mistral, Who::OpenAI}, "mistral");
  TEST_ASSERT_EQUAL_STRING("hello there", hear({{200, kHeard}}).text.c_str());
  isUpload(0, "mistral.example", "/v1/audio/transcriptions", "voxtral-mini-latest");
  TEST_ASSERT_EQUAL_STRING("key-mistral", fake::sent[0].key.c_str());
  keys({Who::Mistral, Who::OpenAI}, "openai");
  hear({{200, kHeard}});
  isUpload(0, "openai.example", "/v1/audio/transcriptions", "gpt-transcribe");
}

static void test_cumulo_goes_by_its_list_and_without_one_as_before() {
  keys({Who::Cumulo}, "mistral", kList);
  TEST_ASSERT_TRUE(hear({{200, kHeard}}).kind == Kind::Ok);
  isUpload(0, "cumulo.example", "/router/openai/v1/audio/transcriptions", "gpt-transcribe");
  keys({Who::Cumulo}, "mistral");
  hear({{200, kHeard}});
  isUpload(0, "cumulo.example", "/router/openai/v1/audio/transcriptions", "gpt-4o-mini-transcribe");
}

static void test_the_second_model_is_asked_only_where_the_first_is_not_there() {
  keys({Who::OpenAI}, "openai");
  TEST_ASSERT_EQUAL_STRING("hello there", hear({{404, kNotThere}, {200, kHeard}}).text.c_str());
  TEST_ASSERT_EQUAL(2, (int)fake::sent.size());
  isUpload(1, "openai.example", "/v1/audio/transcriptions", "gpt-4o-mini-transcribe");
  TEST_ASSERT_EQUAL(1, (int)fake::noted.size());   // the one that heard; the refusal says nothing about the key
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  TEST_ASSERT_TRUE(hear({{403, kNotThere}, {200, kHeard}}).kind == Kind::Ok);   // nor does a 403 for the model
  isUpload(1, "openai.example", "/v1/audio/transcriptions", "gpt-4o-mini-transcribe");
  TEST_ASSERT_TRUE(hear({{400, kNotThere}, {200, kHeard}}).kind == Kind::Ok);   // some answer 400 with that code
  for (int status : {401, 429, 500, 0}) {
    fake::parked = false;
    TEST_ASSERT_TRUE(hear({{status, "{}"}, {200, kHeard}}).kind == Kind::Http);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)fake::sent.size(), std::to_string(status).c_str());
  }
  TEST_ASSERT_EQUAL(0, fake::refusedRoutes);
}

// Lane E2-IN1: a refusal about credit or a limit is told apart from a busy service by status and code, never by its words.
static void test_a_refusal_about_credit_is_known_by_its_code() {
  keys({Who::OpenAI}, "openai");
  struct { int status; const char* body; bool noCredit; } rows[] = {
      {429, "{\"error\":{\"message\":\"Slow down.\",\"code\":\"insufficient_quota\"}}", true},
      {429, "{\"error\":{\"message\":\"You exceeded your current quota\",\"code\":\"rate_limit_exceeded\"}}", false},
      {402, "{}", true}, {429, "{}", false}, {401, "{}", false}, {500, "{}", false}, {0, "", false}};
  for (const auto& r : rows) {
    fake::parked = false;
    const nimbus::voice::SttResult got = hear({{r.status, r.body}});
    TEST_ASSERT_TRUE_MESSAGE(got.kind == Kind::Http, r.body);
    TEST_ASSERT_EQUAL_MESSAGE(r.noCredit, got.noCredit, (std::to_string(r.status) + " " + r.body).c_str());
  }
}

static void test_a_route_cumulo_took_back_is_closed() {
  keys({Who::Cumulo}, "cumulo", kList);
  TEST_ASSERT_TRUE(hear({{403, R"({"error":"router_refused","reason":"model_not_priced"})"}}).kind != Kind::Ok);
  TEST_ASSERT_EQUAL(1, fake::refusedRoutes);
  hear({{403, R"({"error":"router_refused","reason":"funding_cap_reached"})"}});
  TEST_ASSERT_EQUAL(1, fake::refusedRoutes);
}

static void test_nothing_is_sent_when_it_is_off_or_no_key_can() {
  keys({Who::OpenAI}, "openai");
  TEST_ASSERT_TRUE(agent::stt::available());
  fake::view.setting = orch::withOn(0, Ability::VoiceIn, false);
  TEST_ASSERT_FALSE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING("Listening is off. Turn it on under Abilities on the web page.", hear({}).refusal.c_str());
  TEST_ASSERT_EQUAL(0, (int)fake::sent.size());
  const std::string line = nimbus::voice::blockedLine(nimbus::voice::Block::NoKey);
  keys({Who::Cumulo}, "cumulo", R"({"v":1,"abilities":[]})");   // Cumulo does not offer it to this key
  TEST_ASSERT_FALSE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING(line.c_str(), hear({}).refusal.c_str());
  keys({Who::Anthropic, Who::Tavily}, "openai");
  TEST_ASSERT_FALSE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING(line.c_str(), hear({}).refusal.c_str());
  TEST_ASSERT_EQUAL(0, (int)fake::sent.size());
  // A provider that is only paused stays there for the microphone, so that the refusal says why.
  keys({Who::OpenAI}, "openai");
  fake::view.open = 0;
  fake::parked = true;
  TEST_ASSERT_TRUE(agent::stt::available());
  TEST_ASSERT_TRUE(hear({}).kind == Kind::Refused);
  TEST_ASSERT_EQUAL(0, (int)fake::sent.size());
}

// Closed by Cumulo for now, or its last row refused: the line for that, never "set it up".
static void test_a_pause_of_cumulos_is_told_as_one() {
  const char* paused = "Voice is unavailable for now. Try again later. (ref V09)";
  keys({Who::Cumulo}, "cumulo", R"({"v":1,"abilities":[{"id":"voice_in","open":false,"reason":"funding_cap_reached","via":[]}]})");
  TEST_ASSERT_TRUE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING(paused, hear({}).refusal.c_str());
  keys({Who::Cumulo}, "cumulo", kList);
  fake::view.gone = orch::abilityBit(Ability::VoiceIn);
  TEST_ASSERT_TRUE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING(paused, hear({}).refusal.c_str());
  TEST_ASSERT_EQUAL(0, (int)fake::sent.size());
}

// The model is not there, and the key is good: "unavailable for now", never "key refused" (review 2, rows-words M2).
static void test_a_model_that_is_gone_is_no_refused_key() {
  const char* paused = "Voice is unavailable for now. Try again later. (ref V09)";
  for (int status : {403, 404, 400}) {
    keys({Who::OpenAI}, "openai");
    const auto r = hear({{status, kNotThere}, {status, kNotThere}});
    TEST_ASSERT_EQUAL(2, (int)fake::sent.size());
    TEST_ASSERT_TRUE(r.kind == Kind::Refused);
    TEST_ASSERT_EQUAL_STRING(paused, r.refusal.c_str());
    TEST_ASSERT_FALSE(fake::parked);
  }
  keys({Who::Cumulo}, "cumulo", kList);
  TEST_ASSERT_EQUAL_STRING(paused, hear({{403, R"({"error":"router_refused","reason":"model_not_priced"})"}}).refusal.c_str());
  keys({Who::OpenAI}, "openai");   // a key that was refused is still told as that
  TEST_ASSERT_TRUE(hear({{403, R"({"error":{"code":"unsupported_country"}})"}}).kind == Kind::Http);
}

// The screen's line when a press starts nothing: switched off, or not set up (review 2, rows-words 2).
static void test_the_microphone_says_why_it_does_not_listen() {
  keys({Who::OpenAI}, "openai");
  fake::view.setting = orch::withOn(0, Ability::VoiceIn, false);
  TEST_ASSERT_FALSE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING("Listening is off. Turn it on under Abilities on the web page.", agent::stt::closedLine().c_str());
  keys({Who::Anthropic}, "openai");
  TEST_ASSERT_FALSE(agent::stt::available());
  TEST_ASSERT_EQUAL_STRING("Voice isn't set up yet. Set it up on the web page.", agent::stt::closedLine().c_str());
  std::ifstream f("src/main.cpp");
  TEST_ASSERT_TRUE(f.good());
  const std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const size_t at = src.find("static bool voiceStartBlocked() {"), gate = src.find("if (!agent::stt::available()) {", at);
  const size_t line = src.find("g_askOverride = agent::stt::closedLine().c_str();", gate);
  TEST_ASSERT_TRUE(at != std::string::npos && gate != std::string::npos && line != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(line < src.find("\n}\n", at), "in voiceStartBlocked");
}

// Two seconds of a compressed note (a second a kilobyte): counted when an answer came, and when none did. The wallet
// pays a whole credit for it; an own key 0.0045 USD a minute.
static void test_an_upload_counts_for_who_pays() {
  keys({Who::Cumulo}, "cumulo", kList);
  hear({{200, kHeard}});
  hear({{0, ""}});
  hear({{429, "{}"}});
  TEST_ASSERT_EQUAL(2, (int)fake::metered.size());
  TEST_ASSERT_EQUAL_STRING("cumulo 10000", fake::metered[0].c_str());
  TEST_ASSERT_EQUAL_STRING("cumulo 10000", fake::metered[1].c_str());
  keys({Who::OpenAI}, "openai");
  hear({{200, kHeard}});
  TEST_ASSERT_EQUAL_STRING("openai 150", fake::metered[2].c_str());
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_own_key_is_asked_as_before);
  RUN_TEST(test_cumulo_goes_by_its_list_and_without_one_as_before);
  RUN_TEST(test_the_second_model_is_asked_only_where_the_first_is_not_there);
  RUN_TEST(test_a_refusal_about_credit_is_known_by_its_code);
  RUN_TEST(test_a_route_cumulo_took_back_is_closed);
  RUN_TEST(test_nothing_is_sent_when_it_is_off_or_no_key_can);
  RUN_TEST(test_a_pause_of_cumulos_is_told_as_one);
  RUN_TEST(test_a_model_that_is_gone_is_no_refused_key);
  RUN_TEST(test_the_microphone_says_why_it_does_not_listen);
  RUN_TEST(test_an_upload_counts_for_who_pays);
  return UNITY_END();
}
