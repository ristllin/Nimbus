// test_ability_speech - the PRODUCT speech call of engine 2 (src/agent/adapters/audio_tts.cpp, lane E2-ABL1) over the
// ability table and a scripted server:
//   - which door, path, model and voice each request has: an own key as before, Cumulo's list, no list as before;
//   - a Cumulo list whose only voice is Mistral's speaks: on the speaker (MP3) and as a Telegram voice note.
#include <unity.h>

#include <cstdlib>
#include <string>
#include <vector>

#define NIMBUS_ENGINE 2
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
struct { unsigned getFreeHeap() const { return 0; } } ESP;
#include "../../src/agent/adapters/audio_tts.cpp"

namespace orch = nimbus::orch;
using nimbus::orch::Ability;
using nimbus::orch::Who;

namespace fake {
orch::AbilityView view;
std::string voice, voiceFor;                          // the stored voice and the provider it was chosen for
std::vector<std::string> answers, hosts, requests;   // whole HTTP answers; what was dialed and written
int open = 0, refusedRoutes = 0;
bool parked = false;
std::vector<int> noted;
std::vector<std::string> metered;
}  // namespace fake

void tlsSetup(WiFiClientSecure&) {}
void tlsClose(WiFiClientSecure& c) {
  if (c.open) {
    --fake::open;
    fake::requests.push_back(c.sent);
  }
  c.open = false;
}
bool connectHost(WiFiClientSecure& c, const char* host, int, int, nimbus::tlsresume::GoOn) {
  fake::hosts.push_back(host);
  c.open = true;
  ++fake::open;
  if (!fake::answers.empty()) {
    c.script = fake::answers.front();
    fake::answers.erase(fake::answers.begin());
  }
  return true;
}
namespace nimbus::errlog {
void append(const std::string&, const char*) {}
}  // namespace nimbus::errlog
namespace agent {
namespace arbiter {
bool acquireWork(uint32_t) { return true; }
void releaseWork() {}
}  // namespace arbiter
namespace store {
String ttsProvider() { return String(fake::voiceFor.c_str()); }
String ttsVoice() { return String(fake::voice.c_str()); }
}  // namespace store
namespace ability {
orch::AbilityView view(orch::PaidSeam seam) {
  TEST_ASSERT_EQUAL_INT((int)orch::PaidSeam::Tts, (int)seam);
  return fake::view;
}
Door doorOf(Who w) { return {String(orch::whoSlug(w)) + ".example", String("key-") + orch::whoSlug(w)}; }
void routeRefused(Ability a) {
  TEST_ASSERT_EQUAL_INT((int)Ability::VoiceOut, (int)a);
  ++fake::refusedRoutes;
}
}  // namespace ability
namespace gate {
orch::ParkVerdict check(const char*, orch::PaidSeam, const String&) {
  orch::ParkVerdict v;
  v.open = !fake::parked;
  return v;
}
orch::ParkKind noteAnswer(const char*, orch::PaidSeam, const String&, int status, const char*) {
  fake::noted.push_back(status);
  return orch::ParkKind();
}
void handBack(const char*) {}
String words(const char*, const orch::ParkVerdict&) { return String("paused"); }
}  // namespace gate
}  // namespace agent

// Cumulo's list once OpenAI's voices have ended: Mistral's row alone.
static const char kMistralOnly[] = R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[
  {"upstream":"mistral","path":"/v1/audio/speech","model":"voxtral-mini-tts-latest","voice":"en_paul_neutral","unit":"minute","micro_usd":13000,"credits":3,"credits_max":3}]}]})";

static std::string http(int status, const std::string& body) {
  return std::string("HTTP/1.1 ") + std::to_string(status) + " X\r\nContent-Type: application/json\r\n\r\n" + body;
}
static void onMeter(orch::SpendSeam, const char* provider, const orch::TurnSpend&, uint64_t micro) {
  fake::metered.push_back(std::string(provider) + " " + std::to_string((unsigned long)micro));
}
static void keys(std::initializer_list<Who> who, const char* stored, const char* list = nullptr) {
  fake::view = orch::AbilityView();
  for (Who w : who) fake::view.keyed |= orch::whoBit(w);
  fake::view.open = fake::view.keyed;
  fake::view.voiceOutProv = fake::voiceFor = stored;
  fake::voice.clear();
  if (list) TEST_ASSERT_TRUE(orch::parseRouterAbilities(list, fake::view.router));
}
// A clip as long as the words need, in Mistral's envelope (base64 of zero bytes).
static std::string mistralClip() { return "{\"audio_data\":\"" + std::string(40000, 'A') + "\"}"; }

struct Said {
  size_t bytes;
  agent::tts::SpeechFail fail;
};
static Said say(const char* format, std::vector<std::string> answers) {
  fake::answers = std::move(answers);
  fake::requests.clear();
  fake::hosts.clear();
  fake::noted.clear();
  fake::metered.clear();
  Said s;
  s.bytes = agent::tts::synthesizeToFile("Hello there.", "/clip", format, nullptr, &s.fail);
  return s;
}
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void setUp() {
  fake::parked = false;
  fake::refusedRoutes = 0;
  LittleFS.root = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/test_ability_speech";
  std::filesystem::create_directories(LittleFS.root);
  orch::installSeamMeter(&onMeter);
}
void tearDown() { TEST_ASSERT_EQUAL_MESSAGE(0, fake::open, "a connection was left open"); }

// What a person with only a Cumulo key has when Mistral's voice is the one Cumulo offers.
static void test_a_list_with_mistrals_voice_alone_speaks() {
  keys({Who::Cumulo}, "openai", kMistralOnly);
  fake::voice = "alloy";   // chosen for another provider: never sent to this one
  TEST_ASSERT_TRUE(agent::tts::available());
  bool mp3 = false;
  const char* speaker = core::speakerTtsFormat(agent::tts::activeProvider().c_str(), &mp3);   // speakOnDevice's question
  TEST_ASSERT_TRUE(mp3);
  TEST_ASSERT_EQUAL_STRING("mp3", speaker);
  for (const char* format : {speaker, "mp3"}) {   // the speaker, then voice_reply.cpp's note
    const Said s = say(format, {http(200, mistralClip())});
    TEST_ASSERT_EQUAL_MESSAGE(30000, (int)s.bytes, s.fail.why.c_str());
    TEST_ASSERT_EQUAL_STRING("cumulo.example", fake::hosts[0].c_str());
    const std::string& rq = fake::requests[0];
    TEST_ASSERT_EQUAL(0, (int)rq.find("POST /router/mistral/v1/audio/speech HTTP/1.0\r\n"));
    TEST_ASSERT_TRUE(has(rq, "Authorization: Bearer key-cumulo\r\n"));
    TEST_ASSERT_TRUE(has(rq, "\"model\":\"voxtral-mini-tts-latest\""));
    TEST_ASSERT_TRUE(has(rq, "\"voice\":\"en_paul_neutral\""));
    TEST_ASSERT_FALSE(has(rq, "response_format"));
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_list_with_mistrals_voice_alone_speaks);
  return UNITY_END();
}
