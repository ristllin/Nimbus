// test_ability_picture - the PRODUCT picture call of engine 2 (src/agent/adapters/image_make.cpp, lane E2-ABL1) over the
// ability table and a scripted server:
//   - which door, path, key and model each request has: an own OpenAI key, else Cumulo's list;
//   - the picture decoded whole, its usage behind it or before it; a cut or too large one is none, and is counted;
//   - the second model only when the first is not there; one connection at a time, each closed;
//   - a refusal is told by its status, or by Cumulo's reason; never by a provider's words.
#include <unity.h>

#include <cstdlib>
#include <string>
#include <vector>

#define NIMBUS_ENGINE 2
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
inline void* ps_malloc(size_t n) { return std::malloc(n); }
#include "../../src/agent/adapters/image_make.cpp"

namespace orch = nimbus::orch;
namespace tr = agent::plain::image_tool::tool_results;
using nimbus::orch::Ability;
using nimbus::orch::Who;

namespace fake {
orch::AbilityView view;
std::vector<std::string> answers, hosts, requests;   // whole HTTP answers; what was dialed and written
bool reachable = true, slotFree = true, parked = false;
uint32_t connectMs = 0;   // how long a connection takes
int open = 0, mostOpen = 0, handedBack = 0, refusedRoutes = 0;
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
bool connectHost(WiFiClientSecure& c, const char* host, int) {
  if (!fake::reachable) return false;
  delay(fake::connectMs);
  fake::hosts.push_back(host);
  c.open = true;
  fake::mostOpen = std::max(fake::mostOpen, ++fake::open);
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
bool acquireWork(uint32_t) { return fake::slotFree; }
void releaseWork() {}
}  // namespace arbiter
namespace ability {
orch::AbilityView viewToCall(Ability a) {   // the limits are asked for: nothing else would hold a call back
  TEST_ASSERT_EQUAL_INT((int)Ability::ImageMake, (int)a);
  return fake::view;
}
Door doorOf(Who w) { return {String(orch::whoSlug(w)) + ".example", String("key-") + orch::whoSlug(w)}; }
void routeRefused(Ability a) {
  TEST_ASSERT_EQUAL_INT((int)Ability::ImageMake, (int)a);
  ++fake::refusedRoutes;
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

static const char kList[] = R"({"v":1,"abilities":[{"id":"image","open":true,"via":[
  {"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.6-flare","quality":"low","micro_usd":24720}]}]})";
static const char kUsage[] = R"("usage":{"input_tokens":100,"output_tokens":440,"total_tokens":540})";
static const char kPicture[] = R"("data":[{"b64_json":"/9j/4AAQSkZJRg=="}])";

static std::string http(int status, const std::string& body) {
  return std::string("HTTP/1.1 ") + std::to_string(status) + " X\r\nContent-Type: application/json\r\n\r\n" + body;
}
static void onMeter(orch::SpendSeam, const char* provider, const orch::TurnSpend& s, uint64_t micro) {
  fake::metered.push_back(std::string(provider) + " " +
                          (s.n ? std::string(s.slot[0].model) + " " + std::to_string((unsigned long)s.slot[0].out) : std::to_string((unsigned long)micro)));
}
static void keys(std::initializer_list<Who> who, const char* list = nullptr) {
  fake::view = orch::AbilityView();
  for (Who w : who) fake::view.keyed |= orch::whoBit(w);
  fake::view.open = fake::view.keyed;
  if (list) TEST_ASSERT_TRUE(orch::parseRouterAbilities(list, fake::view.router));
}
static agent::imagegen::Picture draw(std::vector<std::string> answers, const char* model = "") {
  agent::plain::image_tool::Ask ask;
  ask.prompt = "a red cube";
  ask.model = model;
  fake::answers = std::move(answers);
  fake::requests.clear();
  fake::hosts.clear();
  fake::noted.clear();
  fake::metered.clear();
  fake::handedBack = 0;
  return agent::imagegen::make(ask);
}
static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void setUp() {
  fake::reachable = fake::slotFree = true;
  fake::parked = false;
  fake::connectMs = 0;
  fake::mostOpen = fake::refusedRoutes = 0;
  orch::installSeamMeter(&onMeter);
}
void tearDown() { TEST_ASSERT_EQUAL_MESSAGE(0, fake::open, "a connection was left open"); }

static void test_an_own_key_draws_with_the_tables_model() {
  keys({Who::OpenAI, Who::Cumulo}, kList);
  const auto p = draw({http(200, std::string("{\"created\":1,") + kPicture + "," + kUsage + "}")}, "gpt-image-1");
  TEST_ASSERT_TRUE_MESSAGE(p.bytes != nullptr, p.why.c_str());
  TEST_ASSERT_EQUAL(10, (int)p.len);
  TEST_ASSERT_EQUAL_MEMORY("\xFF\xD8\xFF\xE0\x00\x10JFIF", p.bytes.get(), 10);
  TEST_ASSERT_EQUAL_STRING("openai.example", fake::hosts[0].c_str());
  const std::string& rq = fake::requests[0];
  TEST_ASSERT_EQUAL(0, (int)rq.find("POST /v1/images/generations HTTP/1.0\r\n"));
  TEST_ASSERT_TRUE(has(rq, "Authorization: Bearer key-openai\r\n"));
  const size_t at = rq.find("\r\n\r\n") + 4;
  TEST_ASSERT_TRUE(has(rq, ("Content-Length: " + std::to_string(rq.size() - at) + "\r\n").c_str()));
  TEST_ASSERT_TRUE(has(rq, "\"model\":\"gpt-image-2.5-flare\""));
  TEST_ASSERT_FALSE(has(rq, "gpt-image-1"));
  TEST_ASSERT_EQUAL_STRING("openai gpt-image-2.5-flare 440", fake::metered[0].c_str());
}

static void test_a_cumulo_key_alone_draws_over_its_list() {
  keys({Who::Cumulo}, kList);
  // The usage before the picture, as well.
  const auto p = draw({http(200, std::string("{") + kUsage + "," + kPicture + "}")}, "gpt-image-2.5-sunburst");
  TEST_ASSERT_TRUE_MESSAGE(p.bytes != nullptr, p.why.c_str());
  TEST_ASSERT_EQUAL_STRING("cumulo.example", fake::hosts[0].c_str());
  TEST_ASSERT_EQUAL(0, (int)fake::requests[0].find("POST /router/openai/v1/images/generations HTTP/1.0\r\n"));
  TEST_ASSERT_TRUE(has(fake::requests[0], "\"model\":\"gpt-image-2.6-flare\""));
  TEST_ASSERT_TRUE(has(fake::requests[0], "\"quality\":\"low\""));
  TEST_ASSERT_EQUAL_STRING("cumulo openai/gpt-image-2.6-flare 440", fake::metered[0].c_str());   // more than its credit
}

static void test_the_second_model_only_where_the_first_is_not_there() {
  const std::string gone = http(404, R"({"error":{"message":"m","code":"model_not_found"}})");
  const std::string good = http(200, std::string("{") + kPicture + "}");
  keys({Who::OpenAI});
  TEST_ASSERT_TRUE(draw({gone, good}).bytes != nullptr);
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_TRUE(has(fake::requests[1], "gpt-image-2.6-flare"));
  TEST_ASSERT_EQUAL_MESSAGE(1, fake::mostOpen, "one connection at a time");
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)fake::metered.size(), "a refusal costs nothing");
  TEST_ASSERT_EQUAL_STRING("openai 24720", fake::metered[0].c_str());   // no usage: what its quality costs
  for (int status : {400, 401, 429, 500}) {
    fake::parked = false;
    const auto p = draw({http(status, R"({"error":{"message":"secret words","code":"x"}})"), good});
    TEST_ASSERT_TRUE(p.bytes == nullptr);
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
    TEST_ASSERT_EQUAL_STRING(("HTTP " + std::to_string(status)).c_str(), p.why.c_str());
    TEST_ASSERT_EQUAL(status == 401, p.account);
    TEST_ASSERT_EQUAL(0, (int)fake::metered.size());
    TEST_ASSERT_EQUAL(status, fake::noted[0]);
  }
}

// A model the assistant names is asked for once. Not there: the table's rows follow with models of their own.
static void test_a_named_model_is_asked_once_and_then_the_tables() {
  const std::string gone = http(404, "{}"), good = http(200, std::string("{") + kPicture + "}");
  keys({Who::OpenAI});
  TEST_ASSERT_TRUE(draw({gone, good}, "gpt-image-3").bytes != nullptr);
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_TRUE(has(fake::requests[0], "\"model\":\"gpt-image-3\""));
  TEST_ASSERT_TRUE(has(fake::requests[1], "\"model\":\"gpt-image-2.5-flare\""));
  TEST_ASSERT_TRUE(has(fake::requests[1], "\"quality\":\"medium\""));
  TEST_ASSERT_TRUE(draw({gone, gone, good}, "gpt-image-3").bytes != nullptr);
  TEST_ASSERT_TRUE(has(fake::requests[2], "gpt-image-2.6-flare"));
  // The table's second model by name: not a second time after its refusal.
  TEST_ASSERT_TRUE(draw({gone, gone, good}, "gpt-image-2.6-flare").bytes == nullptr);
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_TRUE(draw({http(500, "{}"), good}, "gpt-image-3").bytes == nullptr);   // a fault asks nobody else
  TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
  for (const char* ended : {"gpt-image-1.5", "gpt-image-1.5-2025-12-16", "chatgpt-image-latest", "dall-e-3"}) {
    TEST_ASSERT_TRUE(draw({good}, ended).bytes != nullptr);
    TEST_ASSERT_TRUE_MESSAGE(has(fake::requests[0], "gpt-image-2.5-flare"), ended);
  }
}

// A provider that answers 403 for a model says nothing about the key: it is not parked, and the next row is asked.
static void test_a_403_for_the_model_does_not_close_the_key() {
  keys({Who::OpenAI});
  const auto p = draw({http(403, R"({"error":{"message":"m","code":"model_not_found"}})"), http(200, std::string("{") + kPicture + "}")});
  TEST_ASSERT_TRUE_MESSAGE(p.bytes != nullptr, p.why.c_str());
  TEST_ASSERT_EQUAL(2, (int)fake::requests.size());
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  TEST_ASSERT_EQUAL(1, (int)fake::noted.size());   // the picture that came
}

static void test_cumulos_refusal_says_its_reason() {
  keys({Who::Cumulo}, kList);
  auto p = draw({http(402, R"({"error":"router_refused","reason":"insufficient_credits"})")});
  TEST_ASSERT_TRUE(has(p.why, "(insufficient_credits)"));
  TEST_ASSERT_TRUE(p.account);
  TEST_ASSERT_EQUAL(0, fake::refusedRoutes);
  // Its reason states the owner's account, whatever the status: another person's chat reads only that there is none.
  fake::parked = false;   // out of credit holds the key; the next one is another day
  p = draw({http(429, R"({"error":"router_refused","reason":"credits_held_in_flight"})")});
  TEST_ASSERT_TRUE(has(p.why, "(credits_held_in_flight)"));
  TEST_ASSERT_TRUE(p.account);
  fake::parked = false;
  p = draw({http(403, R"({"error":"router_refused","reason":"model_not_priced"})")});
  TEST_ASSERT_TRUE(p.bytes == nullptr);
  TEST_ASSERT_EQUAL(1, fake::refusedRoutes);
}

static void test_half_a_picture_is_none_and_counts() {
  keys({Who::OpenAI});
  const std::string big((size_t)(agent::imagegen::kPictureMax / 3 + 2) * 4, 'A');
  const struct { std::string answer; const char* why; } rows[] = {
      {http(200, R"({"data":[{"b64_json":"/9j/4AAQ)"), tr::kNoPicture},
      {http(200, R"({"data":[]})"), tr::kNoPicture},
      {http(200, R"({"data":[{"b64_json":")" + big + "\"}]}"), tr::kTooLarge},
      {"", tr::kNoAnswer}};
  for (const auto& r : rows) {
    const auto p = draw({r.answer});
    TEST_ASSERT_TRUE(p.bytes == nullptr);
    TEST_ASSERT_EQUAL_STRING(r.why, p.why.c_str());
    TEST_ASSERT_EQUAL(1, (int)fake::requests.size());
    TEST_ASSERT_EQUAL(1, (int)fake::metered.size());
    TEST_ASSERT_EQUAL_STRING("openai 13200", fake::metered[0].c_str());
  }
}

// "usage" is named and says nothing, or is cut: the picture still counts as its model at its quality.
static void test_a_usage_that_cannot_be_read_counts_what_the_quality_costs() {
  keys({Who::OpenAI});
  for (const char* usage : {"\"usage\":null", "\"usage\":{}", "\"usage\":{\"input_tokens\":0,\"output_tokens\":0}",
                            "\"usage\":{\"input_tokens\":100,\"outp"}) {
    TEST_ASSERT_TRUE(draw({http(200, std::string("{") + kPicture + "," + usage + "}")}).bytes != nullptr);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)fake::metered.size(), usage);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("openai 13200", fake::metered[0].c_str(), usage);
  }
}

static void test_over_a_monthly_limit_no_picture_is_asked_for() {
  keys({Who::OpenAI, Who::Cumulo}, kList);
  fake::view.over = orch::whoBit(Who::OpenAI);
  const auto p = draw({});
  TEST_ASSERT_EQUAL_STRING("paused for now: the service behind it is at a limit or does not answer", p.why.c_str());
  TEST_ASSERT_TRUE(p.account);
  TEST_ASSERT_EQUAL(0, (int)fake::hosts.size() + (int)fake::metered.size());
}

static void test_what_never_left_costs_nothing() {
  keys({Who::OpenAI});
  fake::reachable = false;
  TEST_ASSERT_EQUAL_STRING(tr::kNoConnection, draw({}).why.c_str());
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  fake::reachable = true;
  fake::slotFree = false;
  TEST_ASSERT_EQUAL_STRING(tr::kBusy, draw({}).why.c_str());
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  fake::slotFree = true;
  fake::parked = true;
  const auto p = draw({});
  TEST_ASSERT_EQUAL_STRING("paused", p.why.c_str());
  TEST_ASSERT_TRUE(p.account);
  TEST_ASSERT_EQUAL(0, (int)fake::hosts.size() + (int)fake::metered.size());
}

// Nobody knows yet what Cumulo's key may do: not now, and no request; never "no picture came".
static void test_a_list_that_was_not_read_yet_is_not_now() {
  keys({Who::Cumulo});
  fake::view.unread = true;
  const auto p = draw({});
  TEST_ASSERT_EQUAL(0, (int)fake::hosts.size());
  TEST_ASSERT_EQUAL_STRING(agent::plain::texts::tool_results::kAbilityPaused, p.why.c_str());
  TEST_ASSERT_EQUAL(0, fake::refusedRoutes);
}

// Cumulo has two large sets of pictures in work already: nothing was sent or billed. One plain refusal for this try: the
// key is not paused, the route is not closed, and neither the next row nor another payer is asked.
static void test_a_busy_cumulo_is_only_busy() {
  const std::string two = R"({"v":1,"abilities":[{"id":"image","open":true,"via":[
    {"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.5-flare","quality":"medium"},
    {"upstream":"openai","path":"/v1/images/generations","model":"gpt-image-2.6-flare","quality":"low"}]}]})";
  keys({Who::Cumulo, Who::OpenAI}, two.c_str());
  fake::view.setting = orch::withTold(orch::withBy(0, orch::Ability::ImageMake, Who::Cumulo), orch::Ability::ImageMake, Who::Cumulo, true);
  const char* busy = R"({"error":"large_answer_busy","reason":"large_answer_busy","retryable":true,"retryAfterMs":2000,"charged":false})";
  const auto p = draw({http(429, busy), http(200, std::string("{") + kPicture + "}")});
  TEST_ASSERT_TRUE(p.bytes == nullptr);
  TEST_ASSERT_EQUAL(1, (int)fake::hosts.size());
  TEST_ASSERT_EQUAL_STRING("cumulo.example", fake::hosts[0].c_str());
  TEST_ASSERT_FALSE(fake::parked);
  TEST_ASSERT_EQUAL(0, fake::refusedRoutes);
  TEST_ASSERT_EQUAL(0, (int)fake::metered.size());
  TEST_ASSERT_TRUE_MESSAGE(has(p.why, "large_answer_busy"), p.why.c_str());
  TEST_ASSERT_TRUE(orch::parkKindForProvider("cumulo", 429, busy) == orch::ParkKind::None);
  TEST_ASSERT_TRUE(draw({http(200, std::string("{") + kPicture + "}")}).bytes != nullptr);
}

// Cumulo is told when nobody waits any more, so that it ends the call then and charges nothing: what is left of the 120 s
// when the request goes out, less 30 s in which up to 3 MiB still have to come through. A person's own key is told nothing.
static void test_cumulo_is_told_when_nobody_waits_any_more() {
  const std::string good = http(200, std::string("{") + kPicture + "}");
  keys({Who::Cumulo}, kList);
  fake::connectMs = 7000;
  TEST_ASSERT_TRUE(draw({good}).bytes != nullptr);
  TEST_ASSERT_TRUE_MESSAGE(has(fake::requests[0], "\r\nx-cumulo-deadline-ms: 83000\r\n"), fake::requests[0].c_str());
  TEST_ASSERT_TRUE(fake::requests[0].find("x-cumulo-deadline-ms") < fake::requests[0].find("\r\n\r\n"));
  keys({Who::OpenAI});
  TEST_ASSERT_TRUE(draw({good}).bytes != nullptr);
  TEST_ASSERT_FALSE(has(fake::requests[0], "cumulo"));
}

// Under 5 s of Cumulo's own it would refuse at once: nothing is written, nothing counted, and the key is not blamed.
static void test_too_late_for_cumulo_nothing_is_sent() {
  keys({Who::Cumulo}, kList);
  fake::connectMs = 85001;
  const auto p = draw({http(200, std::string("{") + kPicture + "}")});
  TEST_ASSERT_TRUE(p.bytes == nullptr);
  TEST_ASSERT_EQUAL_STRING(tr::kNoAnswer, p.why.c_str());
  TEST_ASSERT_FALSE(p.account);
  TEST_ASSERT_EQUAL_STRING("", fake::requests[0].c_str());
  TEST_ASSERT_EQUAL(1, fake::handedBack);
  TEST_ASSERT_EQUAL(0, (int)fake::metered.size() + (int)fake::noted.size() + fake::refusedRoutes);
}

// Cumulo ended it at that time: no answer came in time, which says nothing about the account, and it cost nothing.
static void test_a_call_cumulo_ended_is_no_refusal() {
  for (const char* reason : {"provider_timeout", "deadline_too_short"}) {
    keys({Who::Cumulo}, kList);
    const auto p = draw({http(504, std::string(R"({"error":"router_refused","reason":")") + reason + "\"}")});
    TEST_ASSERT_EQUAL_STRING(tr::kNoAnswer, p.why.c_str());
    TEST_ASSERT_FALSE(p.account);
    TEST_ASSERT_FALSE(fake::parked);
    TEST_ASSERT_EQUAL(0, (int)fake::metered.size() + fake::refusedRoutes);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_own_key_draws_with_the_tables_model);
  RUN_TEST(test_a_cumulo_key_alone_draws_over_its_list);
  RUN_TEST(test_the_second_model_only_where_the_first_is_not_there);
  RUN_TEST(test_a_named_model_is_asked_once_and_then_the_tables);
  RUN_TEST(test_a_403_for_the_model_does_not_close_the_key);
  RUN_TEST(test_cumulos_refusal_says_its_reason);
  RUN_TEST(test_half_a_picture_is_none_and_counts);
  RUN_TEST(test_a_usage_that_cannot_be_read_counts_what_the_quality_costs);
  RUN_TEST(test_over_a_monthly_limit_no_picture_is_asked_for);
  RUN_TEST(test_what_never_left_costs_nothing);
  RUN_TEST(test_a_list_that_was_not_read_yet_is_not_now);
  RUN_TEST(test_a_busy_cumulo_is_only_busy);
  RUN_TEST(test_cumulo_is_told_when_nobody_waits_any_more);
  RUN_TEST(test_too_late_for_cumulo_nothing_is_sent);
  RUN_TEST(test_a_call_cumulo_ended_is_no_refusal);
  return UNITY_END();
}
