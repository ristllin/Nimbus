// test_ability_speech - the PRODUCT speech call of engine 2 (src/agent/adapters/audio_tts.cpp, lane E2-ABL1) over the
// ability table and a scripted server:
//   - which door, path, model and voice each request has: an own key as before, Cumulo's list, no list as before;
//   - a Cumulo list whose only voice is Mistral's speaks: on the speaker (MP3) and as a Telegram voice note;
//   - an own OpenAI key speaks over the chat address; when a voice ends, another key's takes over (lane E2-VOX651).
#include <unity.h>

#include <cstdlib>
#include <fstream>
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
std::string ended;   // the own keys whose voice was told to be gone, each with a blank
bool parked = false;
uint32_t connectMs = 0;   // how long a connection takes
int handedBack = 0;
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
  delay(fake::connectMs);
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
void voiceEnded(Who w) {
  fake::ended += std::string(" ") + orch::whoSlug(w);
  fake::view.ended |= orch::whoBit(w);
}
}  // namespace ability
namespace gate {
orch::ParkVerdict check(const char*, orch::PaidSeam, const String&) {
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
static Said say(const char* format, std::vector<std::string> answers, const std::string& text = "Hello there.") {
  fake::answers = std::move(answers);
  fake::requests.clear();
  fake::hosts.clear();
  fake::noted.clear();
  fake::metered.clear();
  Said s;
  s.bytes = agent::tts::synthesizeToFile(text.c_str(), "/clip", format, nullptr, &s.fail);
  return s;
}
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void setUp() {
  fake::parked = false;
  fake::connectMs = 0;
  fake::handedBack = 0;
  fake::refusedRoutes = 0;
  fake::ended.clear();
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

// Two rows, as when OpenAI's voice ends while Mistral's is there.
static const char kBoth[] = R"({"v":1,"abilities":[{"id":"voice_out","open":true,"via":[
  {"upstream":"openai","path":"/v1/audio/speech","model":"gpt-4o-mini-tts","voice":"alloy"},
  {"upstream":"mistral","path":"/v1/audio/speech","model":"voxtral-mini-tts-latest"}]}]})";
static const char kNotPriced[] = R"({"error":"router_refused","reason":"model_not_priced"})";

static Said onSpeaker(std::vector<std::string> answers, bool& mp3) {
  fake::answers = std::move(answers);
  fake::requests.clear();
  fake::hosts.clear();
  fake::noted.clear();
  fake::metered.clear();
  Said s;
  s.bytes = agent::tts::synthesizeForSpeaker("Hello there.", mp3, &s.fail);
  return s;
}

// The device's speaker: OpenAI's row is asked for WAV and refused as not there; Mistral's is next, and its MP3 is what
// is written and what the speaker is told to play.
static void test_the_speaker_asks_for_mp3_when_mistrals_row_is_next() {
  for (int status : {404, 403}) {
    keys({Who::Cumulo}, "cumulo", kBoth);
    std::filesystem::remove(LittleFS.root + "/reply.mp3");
    std::filesystem::remove(LittleFS.root + "/reply.wav");
    bool mp3 = false;
    const Said s = onSpeaker({http(status, kNotPriced), http(200, mistralClip())}, mp3);
    TEST_ASSERT_EQUAL_MESSAGE(30000, (int)s.bytes, s.fail.why.c_str());
    TEST_ASSERT_TRUE(mp3);
    TEST_ASSERT_TRUE(std::filesystem::exists(LittleFS.root + "/reply.mp3"));
    TEST_ASSERT_FALSE(std::filesystem::exists(LittleFS.root + "/reply.wav"));
    TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
    TEST_ASSERT_TRUE(has(fake::requests[0], "\"response_format\":\"wav\""));
    TEST_ASSERT_EQUAL(0, (int)fake::requests[1].find("POST /router/mistral/v1/audio/speech HTTP/1.0\r\n"));
    TEST_ASSERT_TRUE(has(fake::requests[1], "\"voice\":\"en_paul_neutral\""));   // the row names none
    TEST_ASSERT_FALSE(s.fail.nothingSpeaks);
    TEST_ASSERT_EQUAL_MESSAGE(0, fake::refusedRoutes, "a row is left: the ability stays open");
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
  }
}

// No voice left anywhere: told as that, so that the words go out as text. Cumulo's route closes with its last row.
static void test_with_no_voice_left_nothing_speaks() {
  keys({Who::Cumulo}, "cumulo", kBoth);
  Said s = say("mp3", {http(404, "{}"), http(403, kNotPriced)});
  TEST_ASSERT_EQUAL(0, (int)s.bytes);
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL(1, fake::refusedRoutes);
  fake::view.gone = orch::abilityBit(Ability::VoiceOut);   // and until its next list nobody is asked
  s = say("mp3", {});
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL_STRING("nothing can speak right now", s.fail.why.c_str());
  TEST_ASSERT_EQUAL(0, (int)fake::requests.size());
  // An own key whose voice ended: the provider's long sentence stands before its code.
  keys({Who::OpenAI}, "openai");
  const std::string ended = R"({"error":{"message":")" + std::string(300, 'm') + R"(","type":"invalid_request_error","code":"model_not_found"}})";
  s = say("mp3", {http(403, ended)});
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_FALSE_MESSAGE(fake::parked, "the key is good");
  TEST_ASSERT_EQUAL(1, fake::refusedRoutes);
  TEST_ASSERT_EQUAL_STRING_MESSAGE(" openai", fake::ended.c_str(), "told once, for the own key alone");
  s = say("mp3", {});   // and no reply after it makes a request
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL(0, (int)fake::requests.size());
  keys({Who::Anthropic}, "openai");   // no key that can
  TEST_ASSERT_TRUE(say("mp3", {}).fail.nothingSpeaks);
}

// A voice that is only held up is there: its reason is told, and the words are not sent a second way.
static void test_a_pause_or_a_fault_is_not_a_missing_voice() {
  keys({Who::OpenAI}, "openai");
  for (int status : {429, 500, 401}) {
    fake::parked = false;
    const Said s = say("mp3", {http(status, "{}")});
    TEST_ASSERT_EQUAL(0, (int)s.bytes);
    TEST_ASSERT_FALSE(s.fail.nothingSpeaks);
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
  }
  fake::parked = true;
  TEST_ASSERT_FALSE(say("mp3", {}).fail.nothingSpeaks);
  TEST_ASSERT_EQUAL_STRING("", fake::ended.c_str());
}

// Cumulo is told when nobody waits any more, so that it ends the call then and charges nothing: what is left of the window
// when the request goes out, less 5 s and the sound's own way (10 letters: 4 ms each as MP3, 22 as WAV). An own key is not.
static void test_cumulo_is_told_when_nobody_waits_any_more() {
  keys({Who::Cumulo}, "cumulo", kBoth);
  fake::connectMs = 2000;
  say("mp3", {});
  TEST_ASSERT_TRUE_MESSAGE(has(fake::requests[0], "\r\nx-cumulo-deadline-ms: 17960\r\n"), fake::requests[0].c_str());
  TEST_ASSERT_TRUE(fake::requests[0].find("x-cumulo-deadline-ms") < fake::requests[0].find("\r\n\r\n"));
  say("wav", {});
  TEST_ASSERT_TRUE_MESSAGE(has(fake::requests[0], "\r\nx-cumulo-deadline-ms: 17780\r\n"), fake::requests[0].c_str());
  keys({Who::OpenAI}, "openai");
  say("mp3", {});
  TEST_ASSERT_FALSE(has(fake::requests[0], "cumulo"));
}

// Under 5 s of Cumulo's own it would refuse at once: nothing is written, nothing counted, and the key is not blamed.
static void test_too_late_for_cumulo_nothing_is_sent() {
  const char* late = "the voice provider did not answer in time";
  keys({Who::Cumulo}, "cumulo", kBoth);
  fake::connectMs = 15000;
  Said s = say("mp3", {http(200, mistralClip())});
  TEST_ASSERT_EQUAL(0, (int)s.bytes);
  TEST_ASSERT_EQUAL_STRING(late, s.fail.why.c_str());
  TEST_ASSERT_EQUAL_STRING("", fake::requests[0].c_str());
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
  TEST_ASSERT_EQUAL(0, (int)fake::metered.size() + (int)fake::noted.size() + fake::refusedRoutes);
  // Cumulo ended it at the time it was given: the same words, no account in the way, no cost.
  fake::connectMs = 0;
  s = say("mp3", {http(504, R"({"error":"router_refused","reason":"provider_timeout"})")});
  TEST_ASSERT_EQUAL_STRING(late, s.fail.why.c_str());
  TEST_ASSERT_FALSE(s.fail.account);
  TEST_ASSERT_FALSE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL(0, (int)fake::metered.size());
  TEST_ASSERT_FALSE(fake::parked);
}

// ---- an own OpenAI key (lane E2-VOX651) ------------------------------------------------------------------------------
// `frames` whole frames of MP3 as OpenAI makes it (24 kHz, one channel): 24 ms and 288 B each.
static std::string mp3Of(int frames) {
  std::string out;
  for (int i = 0; i < frames; ++i) out += std::string("\xFF\xF3\xA4\xC0", 4) + std::string(284, '\x11');
  return out;
}
static std::string base64(const std::string& raw) {
  static const char kSigns[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < raw.size(); i += 3) {
    uint32_t v = 0;
    for (size_t k = 0; k < 3; ++k) v = v << 8 | (i + k < raw.size() ? (unsigned char)raw[i + k] : 0);
    for (size_t k = 0; k < 4; ++k) out += i + k > raw.size() ? '=' : kSigns[v >> (18 - 6 * k) & 63];
  }
  return out;
}
constexpr int kSound = 104 * 288;   // 2.5 s
// The answer as OpenAI writes it.
static std::string chatAnswer(const std::string& transcript, const std::string& data = base64(mp3Of(104))) {
  return "{\n  \"id\": \"chatcmpl-1\",\n  \"model\": \"gpt-audio-1.5\",\n  \"choices\": [\n    {\n      \"index\": 0,\n      \"message\": {\n"
         "        \"role\": \"assistant\",\n        \"content\": null,\n        \"refusal\": null,\n        \"audio\": {\n          \"id\": \"audio_1\",\n"
         "          \"data\": \"" + data + "\",\n          \"expires_at\": 1767273000,\n          \"transcript\": \"" + transcript + "\"\n        }\n      },\n"
         "      \"finish_reason\": \"stop\"\n    }\n  ],\n  \"usage\": {\n    \"prompt_tokens\": 100,\n    \"completion_tokens\": 60,\n"
         "    \"completion_tokens_details\": {\n      \"audio_tokens\": 50,\n      \"text_tokens\": 10\n    }\n  }\n}\n";
}
static bool clipThere(const char* name) { return std::filesystem::exists(LittleFS.root + name); }
static void noClips() {
  for (const char* name : {"/clip", "/reply.mp3", "/reply.wav"}) std::filesystem::remove(LittleFS.root + name);
}

// The speaker and a Telegram note alike: one request, always MP3, the text as data, what it cost by its own count.
static void test_an_own_openai_key_speaks_over_the_chat_address() {
  for (const bool speaker : {false, true}) {
    keys({Who::OpenAI}, "openai");
    fake::voice = "nova";
    noClips();
    bool mp3 = false;
    TEST_ASSERT_EQUAL_STRING("mp3", core::speakerTtsFormat(agent::tts::activeProvider().c_str(), &mp3));
    mp3 = false;
    const Said s = speaker ? onSpeaker({http(200, chatAnswer("Hello there."))}, mp3) : say("mp3", {http(200, chatAnswer("Hello there."))});
    TEST_ASSERT_EQUAL_MESSAGE(kSound, (int)s.bytes, s.fail.why.c_str());
    TEST_ASSERT_EQUAL(speaker, mp3);
    TEST_ASSERT_TRUE(clipThere(speaker ? "/reply.mp3" : "/clip"));
    TEST_ASSERT_EQUAL_STRING("openai.example", fake::hosts[0].c_str());
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
    const std::string& rq = fake::requests[0];
    TEST_ASSERT_EQUAL(0, (int)rq.find("POST /v1/chat/completions HTTP/1.0\r\n"));
    TEST_ASSERT_TRUE(has(rq, "Authorization: Bearer key-openai\r\n"));
    TEST_ASSERT_EQUAL_STRING(orch::chatSpeechBody("gpt-audio-1.5", "nova", "Hello there.").c_str(), rq.substr(rq.find("\r\n\r\n") + 4).c_str());
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
    TEST_ASSERT_EQUAL_STRING("openai 2400", fake::metered[0].c_str());   // 12 characters at 200 USD per million
  }
}

// An answer with no sound, or one that was cut inside it: paid, no clip, and the assistant reads why. Behind the sound
// nothing is waited for.
static void test_a_chat_answer_without_its_whole_sound() {
  const std::string whole = chatAnswer("Hello there.");
  for (const std::string& body : {whole.substr(0, 20000), whole.substr(0, 300), chatAnswer("", ""), std::string("<html>busy</html>"),
                                  std::string(R"({"choices":[{"message":{"content":"No.","audio":null}}],"usage":{"prompt_tokens":100}})")}) {
    keys({Who::OpenAI, Who::Mistral}, "openai");
    noClips();
    const Said s = say("mp3", {http(200, body)});
    TEST_ASSERT_EQUAL(0, (int)s.bytes);
    TEST_ASSERT_FALSE_MESSAGE(s.fail.nothingSpeaks, "the voice is there: the next reply asks for it again");
    TEST_ASSERT_TRUE_MESSAGE(has(s.fail.why.c_str(), "did not arrive whole"), s.fail.why.c_str());
    TEST_ASSERT_FALSE(clipThere("/clip"));
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
    TEST_ASSERT_EQUAL_STRING("", fake::ended.c_str());
  }
  const Said s = say("mp3", {http(200, whole.substr(0, whole.find("transcript")))});
  TEST_ASSERT_EQUAL_MESSAGE(kSound, (int)s.bytes, s.fail.why.c_str());
}

// The sound says whether it is the whole text, as a raw body's does: one that broke off, one far too short for its words (a
// refusal that was spoken) and bytes that are no sound are not the reply.
static void test_a_chat_answer_with_too_little_sound() {
  const std::string words(600, 'a');
  const std::string whole = mp3Of(1600);   // 38 s
  const struct { std::string sound; const char* why; } bad[] = {
      {mp3Of(37), "only 0.8 s of audio for 600 spoken characters"},
      {whole.substr(0, whole.size() - 100), "ended in the middle of a frame"},
      {"I'm sorry, but I can't help with it.", "did not arrive whole"}};
  for (const auto& b : bad) {
    keys({Who::OpenAI}, "openai");
    noClips();
    const Said s = say("mp3", {http(200, chatAnswer("", base64(b.sound)))}, words);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)s.bytes, b.why);
    TEST_ASSERT_TRUE_MESSAGE(has(s.fail.why.c_str(), b.why), s.fail.why.c_str());
    TEST_ASSERT_FALSE(s.fail.nothingSpeaks);
    TEST_ASSERT_FALSE(clipThere("/clip"));
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
  }
  // A whole one is the reply, also with the length of the answer stated, and behind a tag as the service writes it.
  const std::string tagged = std::string("ID3\x04\0\0\0\0\0\x0A", 10) + std::string(10, '\0') + whole;
  for (const std::string& sound : {whole, tagged}) {
    const std::string body = chatAnswer("", base64(sound));
    const Said s = say("mp3", {"HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body}, words);
    TEST_ASSERT_EQUAL_MESSAGE((int)sound.size(), (int)s.bytes, s.fail.why.c_str());
  }
  // Mistral's is taken as ever.
  keys({Who::Mistral}, "mistral");
  TEST_ASSERT_EQUAL(30000, (int)say("mp3", {http(200, mistralClip())}, words).bytes);
}

// The speaker's last sound goes before the next is made: up to v6.5.0 an own OpenAI key wrote WAV (48 KB a second), and
// beside the MP3 of today nothing would ever touch that file again, with 3.4 MB of flash for everything.
static void test_the_speakers_last_sound_goes_first() {
  const auto leave = [](const char* name) { std::ofstream(LittleFS.root + name) << std::string(1500000, 'x'); };
  noClips();
  leave("/reply.wav");
  keys({Who::OpenAI}, "openai");
  bool mp3 = false;
  TEST_ASSERT_EQUAL(kSound, (int)onSpeaker({http(200, chatAnswer("Hello there."))}, mp3).bytes);
  TEST_ASSERT_TRUE(clipThere("/reply.mp3"));
  TEST_ASSERT_FALSE_MESSAGE(clipThere("/reply.wav"), "the sound of an earlier version stays for good");
  // The same name too: LittleFS frees what a file held only when the new one is closed, so both would have to fit.
  TEST_ASSERT_EQUAL(0, (int)onSpeaker({http(500, "{}")}, mp3).bytes);
  TEST_ASSERT_FALSE(clipThere("/reply.mp3"));
  // A Telegram note leaves the speaker's sound alone: it may be playing.
  leave("/reply.mp3");
  TEST_ASSERT_EQUAL(kSound, (int)say("mp3", {http(200, chatAnswer("Hello there."))}).bytes);
  TEST_ASSERT_TRUE(clipThere("/reply.mp3"));
  noClips();
}

// The chosen voice ends and another key has one: nothing is asked of a key whose owner was not told, and once he was it
// speaks the same reply, also after a restart, when the first refusal comes again.
static void test_another_keys_voice_takes_over_once_its_owner_was_told() {
  const std::string gone = R"({"error":{"message":"no such model","type":"invalid_request_error","code":"model_not_found"}})";
  keys({Who::OpenAI, Who::Mistral}, "openai");
  Said s = say("mp3", {http(404, gone), http(200, mistralClip())});
  TEST_ASSERT_EQUAL(0, (int)s.bytes);
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
  s = say("mp3", {http(200, mistralClip())});
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)fake::requests.size(), "not told yet");
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  fake::view.setting = orch::withTold(0, Ability::VoiceOut, Who::Mistral, true);   // it paid for voices once before
  s = say("mp3", {http(200, mistralClip())});
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)fake::requests.size(), "told then, and not of this change");
  uint32_t told = 0;
  TEST_ASSERT_TRUE(has(orch::abilityNotice(fake::view, /*hosted=*/false, told), "OpenAI's voice is no longer offered."));
  fake::view.setting = told;
  s = say("mp3", {http(200, mistralClip())});
  TEST_ASSERT_EQUAL(30000, (int)s.bytes);
  TEST_ASSERT_EQUAL_STRING("mistral.example", fake::hosts[0].c_str());
  keys({Who::OpenAI, Who::Mistral}, "openai");
  fake::view.setting = told;
  fake::ended.clear();
  fake::voice = "nova";
  noClips();
  bool mp3 = false;
  s = onSpeaker({http(404, gone), http(200, mistralClip())}, mp3);
  TEST_ASSERT_EQUAL(30000, (int)s.bytes);
  TEST_ASSERT_TRUE(mp3 && !s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_TRUE(has(fake::requests[1], "\"voice\":\"en_paul_neutral\""));
  TEST_ASSERT_EQUAL_STRING(" openai", fake::ended.c_str());
  s = say("mp3", {http(404, gone)});   // Mistral's ends too: each is asked once, and that is all
  TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
  TEST_ASSERT_TRUE(s.fail.nothingSpeaks);
  TEST_ASSERT_EQUAL_STRING(" openai mistral", fake::ended.c_str());
  s = say("mp3", {});
  TEST_ASSERT_EQUAL(0, (int)fake::requests.size());
  // A voice that only pauses hands nothing on.
  keys({Who::OpenAI, Who::Mistral}, "openai");
  fake::view.setting = told;
  for (int status : {429, 500}) {
    fake::parked = false;
    s = say("mp3", {http(status, "{}"), http(200, mistralClip())});
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
    TEST_ASSERT_FALSE(s.fail.nothingSpeaks);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_list_with_mistrals_voice_alone_speaks);
  RUN_TEST(test_the_speaker_asks_for_mp3_when_mistrals_row_is_next);
  RUN_TEST(test_with_no_voice_left_nothing_speaks);
  RUN_TEST(test_a_pause_or_a_fault_is_not_a_missing_voice);
  RUN_TEST(test_cumulo_is_told_when_nobody_waits_any_more);
  RUN_TEST(test_too_late_for_cumulo_nothing_is_sent);
  RUN_TEST(test_an_own_openai_key_speaks_over_the_chat_address);
  RUN_TEST(test_a_chat_answer_without_its_whole_sound);
  RUN_TEST(test_a_chat_answer_with_too_little_sound);
  RUN_TEST(test_the_speakers_last_sound_goes_first);
  RUN_TEST(test_another_keys_voice_takes_over_once_its_owner_was_told);
  return UNITY_END();
}
