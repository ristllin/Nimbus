#include "nimbus/orch/seam_meter.h"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "nimbus/orch/token_usage_json.h"
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/orch/image_gen.h"      // routedImageMicro
#include "nimbus/orch/price_lookup.h"   // priceOf
#include "nimbus/orch/usage_ledger.h"   // costMicro
#endif

namespace nimbus {
namespace orch {

namespace {

uint32_t sat32(uint64_t v) { return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v; }

// A reported audio length past this is not a recording (a hostile or broken answer): it
// counts as this long, so the conversion never overflows (about 49 days).
constexpr double kMaxReportedAudioSec = 4294967.0;

bool billed(const TokenUsage& u) {
  return !u.empty() || u.cacheReadTokens || u.cacheWriteTokens;
}

// The first top-level `usage` object of a JSON body (filtered: any body size).
bool usageOf(const char* body, ArduinoJson::JsonDocument& doc) {
  if (!body || !*body) return false;
  ArduinoJson::JsonDocument filter;
  filter["usage"] = true;
  if (deserializeJson(doc, body, ArduinoJson::DeserializationOption::Filter(filter))) return false;
  return doc["usage"].is<ArduinoJson::JsonObjectConst>();
}

// The length a transcription is billed by (OpenAI's "duration" usage, Mistral's audio seconds); 0: `usage` names none.
uint32_t reportedAudioMs(ArduinoJson::JsonObjectConst usage) {
  double seconds = usage["prompt_audio_seconds"] | (usage["seconds"] | 0.0);
  if (!(seconds > 0)) return 0;   // NaN too
  if (seconds > kMaxReportedAudioSec) seconds = kMaxReportedAudioSec;   // never wraps
  uint64_t ms = (uint64_t)(seconds * 1000.0);
  if ((double)ms < seconds * 1000.0) ++ms;   // a part millisecond counts whole
  return sat32(ms);
}

}  // namespace

uint32_t seamUnitPrice(const SeamUnitPrice* table, size_t n, const char* model) {
  uint32_t fallback = 0, best = 0;
  size_t bestLen = 0;
  for (size_t i = 0; i < n; ++i) {
    const char* fam = table[i].family;
    if (std::strcmp(fam, "*") == 0) {
      fallback = table[i].micro;
      continue;
    }
    const size_t fl = std::strlen(fam);
    if (model && std::strncmp(model, fam, fl) == 0 && fl > bestLen) {
      best = table[i].micro;
      bestLen = fl;
    }
  }
  return bestLen ? best : fallback;
}

SeamRoute seamRouteFor(const char* host, const char* path, const char* model) {
  SeamRoute r;
  r.model = model ? model : "";
  const std::string h = host ? host : "", p = path ? path : "";
  static const char kRouter[] = "/router/";
  if (p.rfind(kRouter, 0) == 0) {
    const size_t from = sizeof(kRouter) - 1, slash = p.find('/', from);
    r.provider = "cumulo";
    if (slash != std::string::npos && slash > from && r.model.find('/') == std::string::npos)
      r.model = p.substr(from, slash - from) + "/" + r.model;
    return r;
  }
  if (h.find("openai.com") != std::string::npos) r.provider = "openai";
  else if (h.find("anthropic.com") != std::string::npos) r.provider = "anthropic";
  else if (h.find("mistral.ai") != std::string::npos) r.provider = "mistral";
  else if (h.find("z.ai") != std::string::npos || h.find("bigmodel.cn") != std::string::npos) r.provider = "zai";
  else r.provider = "cumulo";   // fail-closed: priced at the highest row of every provider
  return r;
}

TokenUsage estimateTextUsage(size_t requestChars, uint32_t outCap) {
  TokenUsage u;
  u.promptTokens = sat32((requestChars + kEstimateCharsPerToken - 1) / kEstimateCharsPerToken);
  u.completionTokens = outCap;
  u.responses = 1;
  return u;
}

TokenUsage answerUsage(const char* body) {
  ArduinoJson::JsonDocument doc;
  if (!usageOf(body, doc)) return TokenUsage();
  return tokenUsageFromJson(doc["usage"].as<ArduinoJson::JsonObjectConst>());
}

void meterSeamAnswer(SpendSeam seam, const char* provider, const char* model,
                     ArduinoJson::JsonVariantConst usage, size_t requestChars, uint32_t outCap) {
  TokenUsage u;
  if (usage.is<ArduinoJson::JsonObjectConst>())
    u = tokenUsageFromJson(usage.as<ArduinoJson::JsonObjectConst>());
  if (!billed(u)) u = estimateTextUsage(requestChars, outCap);
  meterSeamUsage(seam, provider, model, u);
}

void meterSeamAnswerBody(SpendSeam seam, const char* provider, const char* model,
                         const char* body, size_t requestChars, uint32_t outCap) {
  TokenUsage u = answerUsage(body);
  if (!billed(u)) u = estimateTextUsage(requestChars, outCap);
  meterSeamUsage(seam, provider, model, u);
}

void meterSubAnswer(const char* provider, const char* model, ArduinoJson::JsonVariantConst usage,
                    size_t requestChars, size_t replyChars, uint32_t webRuns) {
  TokenUsage u;
  if (usage.is<ArduinoJson::JsonObjectConst>()) {
    u = tokenUsageFromJson(usage.as<ArduinoJson::JsonObjectConst>());
    // Mistral bills the connector traffic of a Conversations run beside the prompt.
    u.promptTokens = sat32((uint64_t)u.promptTokens + (usage["connector_tokens"] | 0u));
  }
  if (!billed(u)) u = estimateTextUsage(requestChars, sat32((replyChars + 1) / 2));
  meterSeamUsage(SpendSeam::Sub, provider, model, u);
  meterSubSearchRuns(provider, webRuns);
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
static std::atomic<CallSink> g_callSink{nullptr};
void installCallMeter(CallSink sink) { g_callSink.store(sink); }
void meterCall(const char* provider) {
  if (const CallSink sink = g_callSink.load()) sink(provider);
}

uint32_t searchRunMicro(const char* provider) {
  for (const char* p : {"openai", "anthropic", "zai"})
    if (provider && !std::strcmp(provider, p)) return 10000;
  return kProviderSearchRunMicro;
}

void meterSearches(const char* provider, uint32_t searches, uint32_t unitMicro) {
  meterSeamMicro(SpendSeam::Sub, provider, (uint64_t)searches * (unitMicro ? unitMicro : searchRunMicro(provider)));
}

void meterSubSearchRuns(const char* provider, uint32_t webRuns) { meterSearches(provider, webRuns, 0); }
#else
void meterSubSearchRuns(const char* provider, uint32_t webRuns) {
  if (webRuns) meterSeamMicro(SpendSeam::Sub, provider, (uint64_t)webRuns * kProviderSearchRunMicro);
}
#endif

uint32_t audioMsEstimate(size_t bytes, bool pcm16kMono) {
  // 16 kHz mono 16-bit = 32 bytes a millisecond; compressed: one second per kilobyte.
  return sat32(pcm16kMono ? (uint64_t)bytes / 32 : (uint64_t)bytes * 1000 / 1024);
}

uint64_t sttMicro(const char* model, uint32_t audioMs) {
  const uint64_t perMin = seamUnitPrice(kSttPerMinute, sizeof(kSttPerMinute) / sizeof(kSttPerMinute[0]),
                                        model);
  return ((uint64_t)audioMs * perMin + 59999) / 60000;   // rounded up
}

void meterTranscription(const char* provider, const char* model, const char* body,
                        uint32_t audioMs) {
  ArduinoJson::JsonDocument doc;
  if (usageOf(body, doc)) {
    ArduinoJson::JsonObjectConst usage = doc["usage"].as<ArduinoJson::JsonObjectConst>();
    if (const uint32_t ms = reportedAudioMs(usage)) {
      meterSeamMicro(SpendSeam::Stt, provider, sttMicro(model, ms));
      return;
    }
    const TokenUsage u = tokenUsageFromJson(usage);
    if (billed(u)) {
      meterSeamUsage(SpendSeam::Stt, provider, model, u);
      return;
    }
  }
  meterSeamMicro(SpendSeam::Stt, provider, sttMicro(model, audioMs));
}

uint64_t ttsMicro(const char* model, size_t chars) {
  const uint64_t perM = seamUnitPrice(kTtsPerMChars, sizeof(kTtsPerMChars) / sizeof(kTtsPerMChars[0]),
                                      model);
  return ((uint64_t)chars * perM + 999999) / 1000000;   // rounded up
}

void meterSpeech(const char* provider, const char* model, size_t chars) {
  meterSeamMicro(SpendSeam::Tts, provider, ttsMicro(model, chars));
}

uint64_t imageMicro(const char* model, const char* quality) {
  // gpt-image-1 at its largest size (1536x1024): low $0.016, medium $0.063, high $0.25.
  // No model named: the request builder's default, gpt-image-1.
  const bool gptImage1 = !model || !*model || std::strcmp(model, "gpt-image-1") == 0;
  if (gptImage1 && quality && std::strcmp(quality, "low") == 0) return 16000;
  if (gptImage1 && quality && std::strcmp(quality, "medium") == 0) return 63000;
  return 250000;
}

void meterImage(const char* provider, const char* model, const char* quality,
                const char* usageJson) {
  if (usageJson && *usageJson) {
    ArduinoJson::JsonDocument doc;
    if (!deserializeJson(doc, usageJson) && doc.is<ArduinoJson::JsonObjectConst>()) {
      const TokenUsage u = tokenUsageFromJson(doc.as<ArduinoJson::JsonObjectConst>());
      if (billed(u)) {
        meterSeamUsage(SpendSeam::ImageGen, provider, model && *model ? model : "gpt-image-1", u);
        return;
      }
    }
  }
  meterSeamMicro(SpendSeam::ImageGen, provider, imageMicro(model, quality));
}

TokenUsage anthropicSessionUsage(ArduinoJson::JsonVariantConst usage) {
  TokenUsage u;
  if (!usage.is<ArduinoJson::JsonObjectConst>()) return u;
  // Each count saturates to 32 bits before any arithmetic (a hostile count never wraps).
  const uint64_t oneHour = sat32(usage["cache_creation"]["ephemeral_1h_input_tokens"] | 0ull);
  uint64_t write = usage["cache_creation"]["ephemeral_5m_input_tokens"] | 0ull;
  if (write == 0 && oneHour == 0) write = usage["cache_creation_input_tokens"] | 0ull;
  u.promptTokens = sat32((usage["input_tokens"] | 0ull) + 2 * oneHour);
  u.completionTokens = sat32(usage["output_tokens"] | 0ull);
  u.cacheReadTokens = sat32(usage["cache_read_input_tokens"] | 0ull);
  u.cacheWriteTokens = sat32(write);
  u.responses = billed(u) ? 1 : 0;
  return u;
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// ---- over a row of the ability table (lane E2-ABL1) ----------------------------------------------------------------
namespace {

// What `units` (calls, or minutes) over this row take from the wallet at least; 0 where nothing is taken. `dearest`: the
// use its list's highest figure is for (a picture in high, a second search, one whose answer was lost).
uint64_t creditsMicro(const AbilityRoute& r, double units, bool dearest = false) {
  if (!r.charged) return 0;
  const uint16_t each = dearest && r.creditsMax > r.credits ? r.creditsMax : r.credits;
  const double credits = units * (each ? each : 1);
  return (uint64_t)((credits > 1 ? credits : 1) * kCreditMicro);
}

uint64_t usageMicro(const AbilityRoute& r, const TokenUsage& u) {   // these calls keep nothing in a cache
  const EffRate rate = priceOf(whoSlug(r.who), meteredModel(r)).rate;
  return costMicro(u.promptTokens, rate.in) + costMicro(u.completionTokens, rate.out);
}

// The provider's price of `u`, or `least` where that is more.
void meterRow(SpendSeam seam, const AbilityRoute& r, const TokenUsage& u, uint64_t least) {
  if (least > usageMicro(r, u)) meterSeamMicro(seam, whoSlug(r.who), least);
  else meterSeamUsage(seam, whoSlug(r.who), meteredModel(r).c_str(), u);
}

uint64_t searchesMicro(const AbilityRoute& r, uint32_t searches) {
  return (uint64_t)searches * (r.unitMicroUsd ? r.unitMicroUsd : searchRunMicro(whoSlug(r.who)));
}

constexpr double kSpokenCharsPerMinute = 600;   // slow speech, as kTtsPerMChars reckons

}  // namespace

std::string meteredModel(const AbilityRoute& r) { return r.upstream.empty() ? r.model : r.upstream + "/" + r.model; }

void meterSearch(const AbilityRoute& r, ArduinoJson::JsonVariantConst usage, size_t requestChars, size_t replyChars,
                 uint32_t searches) {
  TokenUsage u;
  if (usage.is<ArduinoJson::JsonObjectConst>()) u = tokenUsageFromJson(usage.as<ArduinoJson::JsonObjectConst>());
  if (!billed(u)) u = estimateTextUsage(requestChars, sat32((replyChars + 1) / 2));
  meterSeamUsage(SpendSeam::Sub, whoSlug(r.who), meteredModel(r).c_str(), u);
  const uint64_t fee = searchesMicro(r, searches), tokens = usageMicro(r, u), paid = creditsMicro(r, 1, searches > 1);
  meterSeamMicro(SpendSeam::Sub, whoSlug(r.who), paid > tokens + fee ? paid - tokens : fee);
}

void meterLostSearch(const AbilityRoute& r) {
  const uint64_t fee = searchesMicro(r, r.cap), paid = creditsMicro(r, 1, /*dearest=*/true);
  meterSeamMicro(SpendSeam::Sub, whoSlug(r.who), paid > fee ? paid : fee);
}

void meterPicture(const AbilityRoute& r, const std::string& quality, const char* usageJson) {
  TokenUsage u;
  ArduinoJson::JsonDocument doc;
  if (usageJson && !deserializeJson(doc, usageJson) && doc.is<ArduinoJson::JsonObjectConst>())
    u = tokenUsageFromJson(doc.as<ArduinoJson::JsonObjectConst>());
  uint64_t least = creditsMicro(r, 1, quality == "high");
  if (!billed(u)) least = std::max(least, routedImageMicro(r.model, quality));
  const uint64_t tokens = usageMicro(r, u);
  meterSeamUsage(SpendSeam::ImageGen, whoSlug(r.who), meteredModel(r).c_str(), u, least > tokens ? least - tokens : 0);
  meterCall(whoSlug(r.who));
}

void meterTranscription(const AbilityRoute& r, const char* body, uint32_t audioMs) {
  if (!r.charged) return meterTranscription(whoSlug(r.who), r.model.c_str(), body, audioMs);
  TokenUsage u;
  ArduinoJson::JsonDocument doc;
  if (usageOf(body, doc)) {
    const ArduinoJson::JsonObjectConst usage = doc["usage"].as<ArduinoJson::JsonObjectConst>();
    if (const uint32_t ms = reportedAudioMs(usage)) audioMs = ms;
    else u = tokenUsageFromJson(usage);
  }
  uint64_t least = creditsMicro(r, audioMs / 60000.0);
  if (!billed(u)) least = std::max(least, sttMicro(r.model.c_str(), audioMs));
  meterRow(SpendSeam::Stt, r, u, least);
}

void meterSpeech(const AbilityRoute& r, size_t chars) {
  meterSeamMicro(SpendSeam::Tts, whoSlug(r.who),
                 std::max(ttsMicro(r.model.c_str(), chars), creditsMicro(r, chars / kSpokenCharsPerMinute)));
}

// gpt-audio-1.5: 2.50, 10 and 64 USD per million tokens (1 January 2027), in hundredths of a micro-USD each. An own key's.
void meterSpeech(const AbilityRoute& r, size_t chars, const SpeechUsage& u) {
  if (!u.soundOut) return meterSpeech(r, chars);
  meterSeamMicro(SpendSeam::Tts, whoSlug(r.who), (250ull * u.textIn + 1000ull * u.textOut + 6400ull * u.soundOut + 99) / 100);
}
#endif

}  // namespace orch
}  // namespace nimbus
