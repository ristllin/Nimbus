#include <unity.h>

#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "../support/fake_provider_deps.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/model_price_defaults.h"
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/usage_ledger.h"

// The seam meter (lane DEF, owner ruling 22 Oct 2026: a hard 20 USD across all
// providers, fail-closed): every paid call outside a turn reports what it cost, the
// provider's reported usage where the answer carries it, a conservative estimate where
// it does not. Recorded answer shapes for each seam; the sub-agents of every provider
// metered through their real dispatch and poll code over a scripted transport.

using namespace nimbus::orch;
using namespace harness_test;
namespace providers = agent::providers;

namespace {

struct Report {
  SpendSeam seam;
  std::string provider;
  uint64_t micro;   // priced by the built-in table, plus any estimate
  TokenUsage use;   // the first slot's usage (empty for an estimate)
  std::string model;
};
std::vector<Report> g_reports;
std::vector<std::string> g_calls;   // whose calls a limit on calls counts

void sink(SpendSeam seam, const char* provider, const TurnSpend& spend, uint64_t est) {
  static UsageLedger ledger;   // built-in prices only
  Report r{seam, provider ? provider : "", addSatMicro(ledger.priceTurnMicro(spend), est), {}, ""};
  if (spend.n) {
    r.use.promptTokens = (uint32_t)spend.slot[0].in;
    r.use.completionTokens = (uint32_t)spend.slot[0].out;
    r.use.cacheReadTokens = (uint32_t)spend.slot[0].cacheR;
    r.use.cacheWriteTokens = (uint32_t)spend.slot[0].cacheW;
    r.model = spend.slot[0].model;
  }
  g_reports.push_back(r);
}

uint64_t total(SpendSeam seam) {
  uint64_t m = 0;
  for (const Report& r : g_reports)
    if (r.seam == seam) m += r.micro;
  return m;
}

}  // namespace

void setUp() {
  g_reports.clear();
  g_calls.clear();
  resetSeamMeterCounts();
  installSeamMeter(&sink);
  installCallMeter(+[](const char* p) { g_calls.push_back(p); });
}
void tearDown() {
  installSeamMeter(nullptr);
  installCallMeter(nullptr);
}

// ---- text seams: reported usage wins, else the high estimate ------------------------

static void test_reported_usage_is_priced_at_the_models_row() {
  // An OpenAI embeddings answer (recorded shape): 8 prompt tokens.
  meterSeamAnswerBody(SpendSeam::Embed, "openai", "text-embedding-3-small",
                      "{\"object\":\"list\",\"data\":[{\"embedding\":[0.1]}],"
                      "\"usage\":{\"prompt_tokens\":8,\"total_tokens\":8}}",
                      40, 0);
  TEST_ASSERT_EQUAL(1, (int)g_reports.size());
  TEST_ASSERT_EQUAL(8, (int)g_reports[0].use.promptTokens);
  TEST_ASSERT_EQUAL_STRING("text-embedding-3-small", g_reports[0].model.c_str());
  TEST_ASSERT_EQUAL(1, (int)seamMeterReports(SpendSeam::Embed));
  // A Mistral moderation answer: priced at its own row ($0.10 per 1M), never the
  // provider's highest.
  meterSeamAnswerBody(SpendSeam::Moderation, "mistral", "mistral-moderation-latest",
                      "{\"results\":[{\"categories\":{}}],\"usage\":{\"prompt_tokens\":1000000}}",
                      10, 0);
  TEST_ASSERT_EQUAL(100000, (int)total(SpendSeam::Moderation));
}

static void test_no_usage_estimates_two_characters_a_token_and_the_whole_cap() {
  meterSeamAnswerBody(SpendSeam::UrlFetch, "openai", "gpt-5.6-luna", "{\"choices\":[]}", 1001, 60);
  TEST_ASSERT_EQUAL(1, (int)g_reports.size());
  TEST_ASSERT_EQUAL(501, (int)g_reports[0].use.promptTokens);   // rounded up
  TEST_ASSERT_EQUAL(60, (int)g_reports[0].use.completionTokens);
  // Never below a realistic count (real text runs about four characters a token).
  for (size_t chars : {1u, 7u, 400u, 100000u})
    TEST_ASSERT_TRUE(estimateTextUsage(chars, 0).promptTokens >= chars / 4);
  // An answer with no body at all is still one billed request.
  meterSeamAnswerBody(SpendSeam::Embed, "mistral", "mistral-embed", nullptr, 20, 0);
  TEST_ASSERT_EQUAL(2, (int)g_reports.size());
  TEST_ASSERT_EQUAL(10, (int)g_reports[1].use.promptTokens);
}

// ---- speech -------------------------------------------------------------------------

static void test_transcription_prefers_provider_counts_then_the_audio_length() {
  // OpenAI gpt-4o-mini-transcribe reports tokens.
  meterTranscription("openai", "gpt-4o-mini-transcribe",
                     "{\"text\":\"hi\",\"usage\":{\"type\":\"tokens\",\"input_tokens\":1000000,"
                     "\"output_tokens\":0}}",
                     1000);
  TEST_ASSERT_EQUAL(3000000, (int)total(SpendSeam::Stt));   // $3 per 1M audio tokens
  g_reports.clear();
  // whisper-1 reports a duration; Mistral reports audio seconds.
  meterTranscription("openai", "whisper-1", "{\"text\":\"hi\",\"usage\":{\"type\":\"duration\",\"seconds\":60}}", 1);
  TEST_ASSERT_EQUAL(6000, (int)total(SpendSeam::Stt));      // the seam's highest, $0.006 a minute
  g_reports.clear();
  meterTranscription("mistral", "voxtral-mini-latest",
                     "{\"text\":\"hi\",\"usage\":{\"prompt_audio_seconds\":120,\"prompt_tokens\":5}}", 1);
  TEST_ASSERT_EQUAL(7000, (int)total(SpendSeam::Stt));      // two minutes at $0.0035
  g_reports.clear();
  // No usage: the audio's length. The mic's 16 kHz PCM is exact (32 bytes a ms); a
  // compressed note counts a second per kilobyte.
  TEST_ASSERT_EQUAL(1000, (int)audioMsEstimate(32000, true));
  TEST_ASSERT_EQUAL(10000, (int)audioMsEstimate(10240, false));
  meterTranscription("openai", "gpt-4o-mini-transcribe", "{\"text\":\"hi\"}", 60000);
  TEST_ASSERT_EQUAL(3000, (int)total(SpendSeam::Stt));
  g_reports.clear();
  // A hostile length saturates (never wraps to a small count); a negative one falls back
  // to the recording's own length.
  meterTranscription("mistral", "voxtral-mini-latest", "{\"usage\":{\"prompt_audio_seconds\":1e300}}", 1);
  TEST_ASSERT_EQUAL_UINT64(sttMicro("voxtral-mini-latest", 4294967000u), total(SpendSeam::Stt));
  g_reports.clear();
  meterTranscription("mistral", "voxtral-mini-latest", "{\"usage\":{\"prompt_audio_seconds\":-5}}", 60000);
  TEST_ASSERT_EQUAL(3500, (int)total(SpendSeam::Stt));
  TEST_ASSERT_EQUAL(1, (int)sttMicro("gpt-4o-mini-transcribe", 1));   // never rounds to free
  TEST_ASSERT_EQUAL(4500, (int)sttMicro("gpt-transcribe", 60000));    // E2-ABL1: the second row of an own OpenAI key
}

static void test_speech_is_priced_per_character_above_the_published_rate() {
  meterSpeech("openai", "gpt-4o-mini-tts", 1000);
  TEST_ASSERT_EQUAL(25000, (int)total(SpendSeam::Tts));
  // $0.015 a minute at 900 characters a minute is $16.7 per 1M: the estimate is above.
  TEST_ASSERT_TRUE(ttsMicro("gpt-4o-mini-tts", 900) >= 15000);
  TEST_ASSERT_EQUAL(16000, (int)ttsMicro("voxtral-mini-tts-latest", 1000));
  // Lane E2-VOX651: 139 characters read by gpt-audio-1.5 were 15.4 s, which is 307 tokens of sound at 64 USD per million.
  TEST_ASSERT_TRUE(ttsMicro("gpt-audio-1.5", 139) >= 307 * 64);
  TEST_ASSERT_EQUAL(200, (int)ttsMicro("a-voice-nobody-knows", 1));   // the seam's highest
}

// Every unit table's "*" row is its highest, so a model with no row of its own never
// prices below a known one (fail-closed).
static void test_unit_tables_fall_back_to_their_highest() {
  struct T { const SeamUnitPrice* t; size_t n; };
  const T tables[] = {{kSttPerMinute, sizeof(kSttPerMinute) / sizeof(kSttPerMinute[0])},
                      {kTtsPerMChars, sizeof(kTtsPerMChars) / sizeof(kTtsPerMChars[0])}};
  for (const T& tb : tables) {
    const uint32_t star = seamUnitPrice(tb.t, tb.n, "some-unknown-model");
    for (size_t i = 0; i < tb.n; ++i) TEST_ASSERT_TRUE(tb.t[i].micro <= star);
  }
}

// ---- images -------------------------------------------------------------------------

static void test_image_usage_wins_else_the_largest_size_at_its_quality() {
  meterImage("openai", "gpt-image-1", "low",
             "{\"input_tokens\":50,\"output_tokens\":272,\"total_tokens\":322}, \"tail\":1}");
  // 50 x $10/M + 272 x $40/M = $0.0005 + $0.01088
  TEST_ASSERT_EQUAL(11380, (int)total(SpendSeam::ImageGen));
  g_reports.clear();
  meterImage("openai", "gpt-image-1", "high", nullptr);
  TEST_ASSERT_EQUAL(250000, (int)total(SpendSeam::ImageGen));
  TEST_ASSERT_EQUAL(16000, (int)imageMicro(nullptr, "low"));         // the default model
  TEST_ASSERT_EQUAL(250000, (int)imageMicro("dall-e-3", "standard"));   // unknown: the highest
}

// ---- routes -------------------------------------------------------------------------

static void test_hand_built_requests_meter_under_their_route() {
  SeamRoute r = seamRouteFor("api.openai.com", "/v1/chat/completions", "gpt-5.6-luna");
  TEST_ASSERT_EQUAL_STRING("openai", r.provider.c_str());
  r = seamRouteFor("app.cumulo-nimbus.ai", "/router/anthropic/v1/messages", "claude-haiku-5-5");
  TEST_ASSERT_EQUAL_STRING("cumulo", r.provider.c_str());
  TEST_ASSERT_EQUAL_STRING("anthropic/claude-haiku-5-5", r.model.c_str());
  r = seamRouteFor("api.mistral.ai", "/v1/chat/completions", "mistral-small-latest");
  TEST_ASSERT_EQUAL_STRING("mistral", r.provider.c_str());
  r = seamRouteFor("api.anthropic.com", "/v1/messages", "claude-haiku-4-5-20251001");
  TEST_ASSERT_EQUAL_STRING("anthropic", r.provider.c_str());
  // An unknown host prices fail-closed (every provider's highest row), never at zero.
  r = seamRouteFor("example.net", "/v1/chat/completions", "m");
  TEST_ASSERT_EQUAL_STRING("cumulo", r.provider.c_str());
  meterSeamAnswerBody(SpendSeam::VisionFallback, r.provider.c_str(), r.model.c_str(),
                      "{\"usage\":{\"prompt_tokens\":1000000}}", 0, 0);
  uint32_t in = 0, out = 0;
  builtinHighestPrice("cumulo", in, out);
  TEST_ASSERT_EQUAL((int)in, (int)total(SpendSeam::VisionFallback));
}

// Every model a seam calls by default has a price row of its own (so its reported
// usage prices at its rate, not its provider's highest).
static void test_every_default_seam_model_has_its_own_price_row() {
  const char* rows[][2] = {{"openai", "text-embedding-3-small"},   {"mistral", "mistral-embed"},
                           {"mistral", "mistral-moderation-latest"}, {"openai", "gpt-image-1"},
                           {"openai", "gpt-4o-mini-transcribe"},     {"openai", "gpt-5.6-luna"},
                           {"mistral", "mistral-small-latest"}};
  for (auto& r : rows) TEST_ASSERT_NOT_NULL_MESSAGE(builtinModelPrice(r[0], r[1]), r[1]);
}

// ---- sub-agents ---------------------------------------------------------------------

// The recorded Anthropic session usage (22 Oct 2026, a claude-haiku-5-5 session): the
// cache traffic stays outside input; a 1-hour write counts twice as input.
static void test_anthropic_session_usage_shape() {
  ArduinoJson::JsonDocument d;
  deserializeJson(d, "{\"input_tokens\":4,\"cache_read_input_tokens\":6028,\"cache_creation\":"
                     "{\"ephemeral_5m_input_tokens\":128,\"ephemeral_1h_input_tokens\":10},"
                     "\"output_tokens\":15}");
  const TokenUsage u = anthropicSessionUsage(d.as<ArduinoJson::JsonVariantConst>());
  TEST_ASSERT_EQUAL(4 + 20, (int)u.promptTokens);
  TEST_ASSERT_EQUAL(6028, (int)u.cacheReadTokens);
  TEST_ASSERT_EQUAL(128, (int)u.cacheWriteTokens);
  TEST_ASSERT_EQUAL(15, (int)u.completionTokens);
  TEST_ASSERT_EQUAL(0, (int)u.maxRequestIn);   // a session's request size is unknown
  ArduinoJson::JsonDocument huge;   // a hostile count saturates, never wraps to a small one
  deserializeJson(huge, "{\"cache_creation\":{\"ephemeral_1h_input_tokens\":18446744073709551615}}");
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, anthropicSessionUsage(huge.as<ArduinoJson::JsonVariantConst>()).promptTokens);
  ArduinoJson::JsonDocument flat;   // the flat cache-write field
  deserializeJson(flat, "{\"input_tokens\":1,\"cache_creation_input_tokens\":7,\"output_tokens\":2}");
  TEST_ASSERT_EQUAL(7, (int)anthropicSessionUsage(flat.as<ArduinoJson::JsonVariantConst>()).cacheWriteTokens);
}

static void test_anthropic_finished_session_reads_its_usage() {
  FakeProviderDeps d;
  const char* const ended = "{\"data\":[{\"type\":\"agent.message\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]},"
      "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}";
  d.http.look(ended);
  const Exchange noFiles{"", "/v1/files?scope_id=", 200, "{\"data\":[]}"};   // the output listing first
  d.http.script.push_back(noFiles);
  d.http.script.push_back({"", "/v1/sessions/sess_1", 200,
      "{\"id\":\"sess_1\",\"usage\":{\"input_tokens\":4,\"cache_read_input_tokens\":6028,"
      "\"cache_creation\":{\"ephemeral_5m_input_tokens\":128},\"output_tokens\":15}}"});
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
  TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
  TEST_ASSERT_EQUAL(4, (int)env.promptTokens);
  TEST_ASSERT_EQUAL(6028, (int)env.cacheReadTokens);
  TEST_ASSERT_EQUAL(128, (int)env.cacheWriteTokens);
  TEST_ASSERT_EQUAL(15, (int)env.completionTokens);
  // A running session reads no usage (one request, no session GET).
  FakeProviderDeps run;
  run.http.look("{\"data\":[]}");
  auto rpd = run.contract();
  agent::ResultEnvelope renv{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(rpd, "anthropic:sess_1", renv));
  TEST_ASSERT_EQUAL(1, (int)run.http.seen.size());
  // A cut or busy usage read answers Network: the job is polled again and the read
  // retried (nothing metered yet, so the retry never double-counts).
  for (int status : {0, 429}) {
    FakeProviderDeps cut;
    cut.http.look(ended);
    cut.http.script.push_back(noFiles);
    Exchange e = transportCut(0);
    if (status) e = Exchange{"", "/v1/sessions/", status, "{}"};
    cut.http.script.push_back(e);
    auto cpd = cut.contract();
    agent::ResultEnvelope cenv{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Network, (int)providers::antPoll(cpd, "anthropic:sess_1", cenv));
  }
  // Any other failed read (the session is gone, the endpoint fails): the result is
  // delivered and the session's estimate counts, never zero.
  for (int status : {404, 503}) {
    FakeProviderDeps gone;
    gone.http.look(ended);
    gone.http.script.push_back(noFiles);
    gone.http.script.push_back({"", "/v1/sessions/", status, "{}"});
    auto gpd = gone.contract();
    agent::ResultEnvelope genv{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(gpd, "anthropic:sess_1", genv));
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)genv.state);
    TEST_ASSERT_EQUAL((int)kSessionInputEstimateTokens, (int)genv.promptTokens);
    TEST_ASSERT_EQUAL(1, (int)genv.completionTokens);   // "ok": two characters
  }
}

// The last reader's G4: a run that was not read whole has more searches than were read. The session's own count is taken when it
// is the larger one, never instead.
static void test_a_sessions_own_search_count_counts_when_it_is_larger() {
  for (const int own : {0, 1, 2, 7}) {
    setUp();
    FakeProviderDeps d;
    d.http.look("{\"data\":[{\"type\":\"agent.tool_use\",\"name\":\"web_search\"},{\"type\":\"agent.tool_use\",\"name\":\"web_fetch\"},"
                "{\"type\":\"agent.message\",\"content\":[{\"type\":\"text\",\"text\":\"ok\"}]},"
                "{\"type\":\"session.status_idle\",\"stop_reason\":{\"type\":\"end_turn\"}}]}");
    d.http.script.push_back({"", "/v1/files?scope_id=", 200, "{\"data\":[]}"});
    d.http.script.push_back({"", "/v1/sessions/", 200, "{\"usage\":{\"server_tool_use\":{\"web_search_requests\":" + std::to_string(own) +
                             ",\"web_fetch_requests\":1}}}"});
    auto pd = d.contract();
    agent::ResultEnvelope env{};
    TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::antPoll(pd, "anthropic:sess_1", env));
    TEST_ASSERT_EQUAL((int)agent::JobState::Done, (int)env.state);
    TEST_ASSERT_EQUAL((int)(std::max(2, own + 1) * searchRunMicro("anthropic")), (int)total(SpendSeam::Sub));
    TEST_ASSERT_EQUAL(2, env.webRuns);   // what its record shows
  }
}

// An OpenAI sub's terminal poll: its web searches and a code-interpreter container count
// beside the tokens (which the job engine files from the envelope); a running poll
// meters nothing.
static void test_openai_sub_meters_searches_and_its_container() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "/v1/responses/r1", 200,
      "{\"status\":\"in_progress\",\"output\":[{\"type\":\"web_search_call\"}]}"});
  d.http.script.push_back({"", "/v1/responses/r1", 200,
      "{\"status\":\"completed\",\"output\":[{\"type\":\"web_search_call\"},"
      "{\"type\":\"web_search_call\"},{\"type\":\"code_interpreter_call\"},"
      "{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"ok\"}]}],"
      "\"usage\":{\"input_tokens\":100,\"output_tokens\":10,"
      "\"input_tokens_details\":{\"cached_tokens\":40}}}"});
  auto pd = d.contract();
  agent::ResultEnvelope env{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::oaiPoll(pd, "api.openai.com", "k", "openai", "openai:r1", env));
  TEST_ASSERT_EQUAL(0, (int)g_reports.size());
  agent::ResultEnvelope done{};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::oaiPoll(pd, "api.openai.com", "k", "openai", "openai:r1", done));
  TEST_ASSERT_EQUAL(40, (int)done.cacheReadTokens);
  TEST_ASSERT_EQUAL((int)(2 * searchRunMicro("openai") + kProviderContainerMicro), (int)total(SpendSeam::Sub));
}

static void test_mistral_sub_meters_its_usage_and_search_runs() {
  FakeProviderDeps d;
  d.http.script.push_back({"api.mistral.ai", "/v1/conversations", 200,
      "{\"conversation_id\":\"c1\",\"outputs\":[{\"type\":\"tool.execution\",\"name\":\"web_search\"},"
      "{\"type\":\"message.output\",\"content\":\"the result\"}],"
      "\"usage\":{\"prompt_tokens\":1000,\"completion_tokens\":100,\"connector_tokens\":500}}"});
  auto pd = d.contract();
  agent::Directive dir;
  dir.instruction = "do it";
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok,
                    (int)providers::mistralDispatch(pd, "mistral-small-latest", dir, jobId));
  TEST_ASSERT_EQUAL(2, (int)g_reports.size());
  TEST_ASSERT_EQUAL((int)SpendSeam::Sub, (int)g_reports[0].seam);
  TEST_ASSERT_EQUAL_STRING("mistral", g_reports[0].provider.c_str());
  TEST_ASSERT_EQUAL(1500, (int)g_reports[0].use.promptTokens);   // connector traffic included
  TEST_ASSERT_EQUAL(100, (int)g_reports[0].use.completionTokens);
  TEST_ASSERT_EQUAL((int)searchRunMicro("mistral"), (int)g_reports[1].micro);   // one web search
}

// E2-ABL1: a picture counts its reported tokens at its model's price, whichever key pays.
static void test_a_picture_over_cumulo_is_priced_as_its_model() {
  const char* usage = "{\"input_tokens\":1000,\"output_tokens\":440,\"total_tokens\":1440}";
  meterImage("openai", "gpt-image-2.5-flare", "medium", usage);
  TEST_ASSERT_EQUAL(5000 + 13200, (int)total(SpendSeam::ImageGen));
  g_reports.clear();
  meterImage("cumulo", "openai/gpt-image-2.5-flare", "medium", usage);
  TEST_ASSERT_EQUAL(5000 + 13200, (int)total(SpendSeam::ImageGen));
}

// E2-ABL1: over a Cumulo row that charges, one call counts at least what the wallet pays: its typical credits at 0.01
// USD, never under one, and the most the row names for its dearest use. Where Cumulo charges nothing, and with an own
// key, the provider's price alone.
static AbilityRoute row(Who who, AbilityWire wire, const char* model, uint16_t credits, bool charged, uint16_t most = 0) {
  AbilityRoute r;
  r.known = true;
  r.who = who;
  r.wire = wire;
  if (who == Who::Cumulo) r.upstream = wire == AbilityWire::MistralTranscribe ? "mistral" : "openai";
  r.model = model;
  r.credits = credits;
  r.creditsMax = most;
  r.unitMicroUsd = wire == AbilityWire::OpenAiResponses ? 10000 : 0;
  r.cap = 2;
  r.charged = charged;
  return r;
}
static uint64_t counted(SpendSeam seam, const std::function<void()>& call) {
  g_reports.clear();
  call();
  for (const Report& r : g_reports) TEST_ASSERT_EQUAL((int)seam, (int)r.seam);
  return total(seam);
}

static void test_a_picture_over_cumulo_counts_at_least_its_credits() {
  const char* usage = "{\"input_tokens\":1000,\"output_tokens\":440}";   // 18,200
  const struct { Who who; uint16_t credits; bool charged; const char* usage; const char* quality; int want; } rows[] = {
      {Who::Cumulo, 2, true, usage, "medium", 20000}, {Who::Cumulo, 1, true, usage, "medium", 18200},
      {Who::Cumulo, 2, false, usage, "medium", 18200}, {Who::OpenAI, 0, false, usage, "medium", 18200},
      {Who::Cumulo, 2, true, nullptr, "medium", 20000}, {Who::Cumulo, 0, true, nullptr, "medium", 13200},
      {Who::Cumulo, 2, true, "{\"input_tok", "high", 52680}, {Who::Cumulo, 2, false, "{}", "medium", 13200},
      {Who::OpenAI, 0, false, "null", "medium", 13200}};
  for (const auto& r : rows)
    TEST_ASSERT_EQUAL_MESSAGE(r.want, (int)counted(SpendSeam::ImageGen, [&] {
      meterPicture(row(r.who, AbilityWire::OpenAiImages, "gpt-image-2.5-flare", r.credits, r.charged), r.quality, r.usage);
    }), r.usage ? r.usage : "none");
  TEST_ASSERT_EQUAL(1, (int)g_reports.size());
}

// Review 2, money 3: what a picture in high, a second search or a lost one takes is the most the row names.
static void test_the_dearest_use_counts_the_most_its_row_names() {
  const auto picture = [](const char* quality, bool charged) {
    return (int)counted(SpendSeam::ImageGen, [&] {
      meterPicture(row(Who::Cumulo, AbilityWire::OpenAiImages, "gpt-image-2.5-flare", 2, charged, 8), quality, nullptr);
    });
  };
  TEST_ASSERT_EQUAL(80000, picture("high", true));
  TEST_ASSERT_EQUAL(20000, picture("medium", true));
  TEST_ASSERT_EQUAL(20000, picture("low", true));
  TEST_ASSERT_EQUAL(52680, picture("high", false));
  const AbilityRoute search = row(Who::Cumulo, AbilityWire::OpenAiResponses, "gpt-6-luna", 2, true, 5);
  for (uint32_t searches : {0u, 1u, 2u, 3u})
    TEST_ASSERT_EQUAL(searches > 1 ? 50000 : 20000, (int)counted(SpendSeam::Sub, [&] {
      meterSearch(search, ArduinoJson::JsonVariantConst(), 100, 100, searches);
    }));
  TEST_ASSERT_EQUAL(50000, (int)counted(SpendSeam::Sub, [&] { meterLostSearch(search); }));
}

// Review 2, money 2: a picture is one call of who pays, and its tokens are told whenever the answer named them, also
// where its credits are more than they cost.
static void test_a_picture_is_a_call_and_its_tokens_are_told() {
  meterPicture(row(Who::Cumulo, AbilityWire::OpenAiImages, "gpt-image-2.5-flare", 2, true), "medium",
               "{\"input_tokens\":1000,\"output_tokens\":440}");
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)g_reports.size(), "one report, its tokens and what is left up to its credits");
  TEST_ASSERT_EQUAL(20000, (int)total(SpendSeam::ImageGen));
  TEST_ASSERT_EQUAL(1000, (int)g_reports[0].use.promptTokens);
  TEST_ASSERT_EQUAL(440, (int)g_reports[0].use.completionTokens);
  TEST_ASSERT_EQUAL_STRING("openai/gpt-image-2.5-flare", g_reports[0].model.c_str());
  meterPicture(row(Who::OpenAI, AbilityWire::OpenAiImages, "gpt-image-2.5-flare", 0, false), "medium", nullptr);
  TEST_ASSERT_EQUAL(2, (int)g_calls.size());
  TEST_ASSERT_EQUAL_STRING("cumulo", g_calls[0].c_str());
  TEST_ASSERT_EQUAL_STRING("openai", g_calls[1].c_str());
}

static void test_a_search_over_cumulo_counts_at_least_its_credits() {
  ArduinoJson::JsonDocument d;
  d["input_tokens"] = 5000;   // 500 at gpt-6-luna
  d["output_tokens"] = 200;   // 100
  const auto search = [&](Who who, uint16_t credits, bool charged, uint32_t searches) {
    return (int)counted(SpendSeam::Sub, [&] {
      meterSearch(row(who, AbilityWire::OpenAiResponses, "gpt-6-luna", credits, charged), d, 100, 100, searches);
    });
  };
  TEST_ASSERT_EQUAL(20000, search(Who::Cumulo, 2, true, 1));
  TEST_ASSERT_EQUAL(20600, search(Who::Cumulo, 2, true, 2));   // more than its credits: the provider's price stands
  TEST_ASSERT_EQUAL(10000, search(Who::Cumulo, 0, true, 0));   // no figure in the list, and nothing searched: one credit
  TEST_ASSERT_EQUAL(10600, search(Who::Cumulo, 2, false, 1));
  TEST_ASSERT_EQUAL(10600, search(Who::OpenAI, 0, false, 1));
  TEST_ASSERT_EQUAL_STRING("gpt-6-luna", g_reports[0].model.c_str());   // its tokens are the ledger's, as before
  const auto lost = [&](uint16_t credits, bool charged) {
    return (int)counted(SpendSeam::Sub, [&] { meterLostSearch(row(Who::Cumulo, AbilityWire::OpenAiResponses, "m", credits, charged)); });
  };
  TEST_ASSERT_EQUAL(20000, lost(1, true));   // both searches it was allowed
  TEST_ASSERT_EQUAL(30000, lost(3, true));
  TEST_ASSERT_EQUAL(20000, lost(3, false));
}

static void test_voice_over_cumulo_counts_at_least_its_credits() {
  const AbilityRoute hears = row(Who::Cumulo, AbilityWire::OpenAiTranscribe, "gpt-4o-mini-transcribe", 1, true);
  const auto hear = [](const AbilityRoute& r, const char* body, uint32_t ms) {
    return (int)counted(SpendSeam::Stt, [&] { meterTranscription(r, body, ms); });
  };
  TEST_ASSERT_EQUAL(10000, hear(hears, "", 10000));    // ten seconds: a whole credit
  TEST_ASSERT_EQUAL(30000, hear(hears, "", 180000));   // three minutes at a credit each
  TEST_ASSERT_EQUAL(20000, hear(hears, "{\"usage\":{\"type\":\"duration\",\"seconds\":120}}", 1));
  TEST_ASSERT_EQUAL(10000, hear(hears, "{\"usage\":{\"input_tokens\":100,\"output_tokens\":10}}", 10000));
  AbilityRoute free = hears;
  free.charged = false;
  TEST_ASSERT_EQUAL(500, hear(free, "", 10000));   // 0.003 USD a minute
  TEST_ASSERT_EQUAL(3500, hear(row(Who::Mistral, AbilityWire::MistralTranscribe, "voxtral-mini-latest", 0, false), "", 60000));
  TEST_ASSERT_EQUAL_STRING("mistral", g_reports[0].provider.c_str());

  const auto speak = [](bool charged, size_t chars) {
    return (int)counted(SpendSeam::Tts, [&] { meterSpeech(row(Who::Cumulo, AbilityWire::OpenAiSpeech, "gpt-4o-mini-tts", 1, charged), chars); });
  };
  TEST_ASSERT_EQUAL(10000, speak(true, 100));
  TEST_ASSERT_EQUAL(25000, speak(true, 1000));   // its own price: 25 USD a million characters
  TEST_ASSERT_EQUAL(2500, speak(false, 100));
}

// An answer over OpenAI's chat address says what it used: that counts, and the length of the text only without it.
static void test_speech_over_the_chat_address_counts_its_own_tokens() {
  const AbilityRoute own = row(Who::OpenAI, AbilityWire::OpenAiChatSpeech, "gpt-audio-1.5", 0, false);
  const auto speak = [&own](size_t chars, const SpeechUsage& u) { return (int)counted(SpendSeam::Tts, [&] { meterSpeech(own, chars, u); }); };
  SpeechUsage u;
  u.textIn = 1000000;
  u.soundOut = 1;
  TEST_ASSERT_EQUAL(2500064, speak(10, u));
  u = SpeechUsage();
  u.textOut = 1000000;
  u.soundOut = 1000000;
  TEST_ASSERT_EQUAL(74000000, speak(10, u));
  TEST_ASSERT_EQUAL_STRING("openai", g_reports[0].provider.c_str());
  u = SpeechUsage();
  u.textIn = 1;   // no sound named: not its usage
  TEST_ASSERT_EQUAL(2000, speak(10, u));
  TEST_ASSERT_EQUAL(2000, speak(10, SpeechUsage()));
  u.soundOut = 1;
  TEST_ASSERT_EQUAL(67, speak(10, u));   // 66.5: never under the bill
}

// E2-ABL1: 0.01 USD a search where the provider's price page says so; the high figure where none was found.
static void test_a_search_counts_at_its_providers_price() {
  for (const char* p : {"openai", "anthropic", "zai"}) TEST_ASSERT_EQUAL_MESSAGE(10000, searchRunMicro(p), p);
  for (const char* p : {"mistral", "cumulo", "custom", ""}) TEST_ASSERT_EQUAL_MESSAGE(30000, searchRunMicro(p), p);
  TEST_ASSERT_EQUAL(30000, searchRunMicro(nullptr));
}

static void test_compat_and_custom_subs_meter_their_usage_or_an_estimate() {
  FakeProviderDeps d;
  d.http.script.push_back({"", "", 200,
      "{\"choices\":[{\"message\":{\"content\":\"hi\"}}],"
      "\"usage\":{\"prompt_tokens\":300,\"completion_tokens\":20}}"});
  auto pd = d.contract();
  providers::CompatEndpoint ep;
  ep.host = "api.z.ai";
  ep.basePath = "/api/paas/v4";
  ep.key = "tok";
  ep.model = "glm-5.3-flash";
  ep.backendTag = "zai";
  ep.wire = providers::CompatWire::OpenAIChat;
  agent::Directive dir;
  dir.category = "ops";
  dir.instruction = "write a haiku";
  char jobId[72] = {};
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::openaiCompatDispatch(pd, ep, dir, jobId));
  TEST_ASSERT_EQUAL(1, (int)g_reports.size());
  TEST_ASSERT_EQUAL_STRING("zai", g_reports[0].provider.c_str());
  TEST_ASSERT_EQUAL(300, (int)g_reports[0].use.promptTokens);
  // A custom endpoint that reports no usage: estimated from the request and the reply.
  FakeProviderDeps c;
  c.custBase = "https://llm.example.net/v1";
  c.http.script.push_back({"", "/v1/chat/completions", 200,
      "{\"choices\":[{\"message\":{\"content\":\"0123456789\"}}]}"});
  auto cpd = c.contract();
  TEST_ASSERT_EQUAL((int)agent::FabricErr::Ok, (int)providers::customDispatch(cpd, dir, jobId));
  TEST_ASSERT_EQUAL(2, (int)g_reports.size());
  TEST_ASSERT_EQUAL_STRING("custom", g_reports[1].provider.c_str());
  TEST_ASSERT_EQUAL(5, (int)g_reports[1].use.completionTokens);   // ten characters of reply
  TEST_ASSERT_TRUE(g_reports[1].use.promptTokens > 0);
}

// Nothing installed (the lab): reports are counted and dropped, nothing breaks.
static void test_no_sink_counts_and_drops() {
  installSeamMeter(nullptr);
  meterSpeech("openai", "gpt-4o-mini-tts", 10);
  TEST_ASSERT_EQUAL(0, (int)g_reports.size());
  TEST_ASSERT_EQUAL(1, (int)seamMeterReports(SpendSeam::Tts));
  meterSeamMicro(SpendSeam::Tts, "openai", 0);   // a free call reports nothing
  TEST_ASSERT_EQUAL(1, (int)seamMeterReports(SpendSeam::Tts));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_reported_usage_is_priced_at_the_models_row);
  RUN_TEST(test_no_usage_estimates_two_characters_a_token_and_the_whole_cap);
  RUN_TEST(test_transcription_prefers_provider_counts_then_the_audio_length);
  RUN_TEST(test_speech_is_priced_per_character_above_the_published_rate);
  RUN_TEST(test_speech_over_the_chat_address_counts_its_own_tokens);
  RUN_TEST(test_unit_tables_fall_back_to_their_highest);
  RUN_TEST(test_image_usage_wins_else_the_largest_size_at_its_quality);
  RUN_TEST(test_hand_built_requests_meter_under_their_route);
  RUN_TEST(test_every_default_seam_model_has_its_own_price_row);
  RUN_TEST(test_anthropic_session_usage_shape);
  RUN_TEST(test_anthropic_finished_session_reads_its_usage);
  RUN_TEST(test_a_sessions_own_search_count_counts_when_it_is_larger);
  RUN_TEST(test_openai_sub_meters_searches_and_its_container);
  RUN_TEST(test_mistral_sub_meters_its_usage_and_search_runs);
  RUN_TEST(test_a_search_counts_at_its_providers_price);
  RUN_TEST(test_a_picture_over_cumulo_is_priced_as_its_model);
  RUN_TEST(test_a_picture_over_cumulo_counts_at_least_its_credits);
  RUN_TEST(test_the_dearest_use_counts_the_most_its_row_names);
  RUN_TEST(test_a_picture_is_a_call_and_its_tokens_are_told);
  RUN_TEST(test_a_search_over_cumulo_counts_at_least_its_credits);
  RUN_TEST(test_voice_over_cumulo_counts_at_least_its_credits);
  RUN_TEST(test_compat_and_custom_subs_meter_their_usage_or_an_estimate);
  RUN_TEST(test_no_sink_counts_and_drops);
  return UNITY_END();
}
