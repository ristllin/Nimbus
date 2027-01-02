#include "nimbus/orch/voice_route.h"
#include "nimbus/orch/router_refusals.h"   // routerReasonRow - the router's fail_over reasons

namespace nimbus {
namespace orch {

std::string voiceActiveProvider(const std::string& configured, bool hasOpenaiKey,
                                bool hasMistralKey, bool hasCumuloKey) {
  // Explicit Cumulo selection: route through the router when it is keyed; otherwise
  // fall back to a BYOK provider that has a key so the device still works, else stay
  // on cumulo (the caller fails at the key check with a clear log).
  if (configured == "cumulo") {
    if (hasCumuloKey) return "cumulo";
    if (hasOpenaiKey) return "openai";
    if (hasMistralKey) return "mistral";
    return "cumulo";
  }
  // OpenAI configured: keep it if keyed; else the other BYOK; else the router; else
  // the configured provider (no keys - the caller reports it honestly).
  if (configured == "openai") {
    if (hasOpenaiKey) return "openai";
    if (hasMistralKey) return "mistral";
    if (hasCumuloKey) return "cumulo";
    return "openai";
  }
  // Default / "mistral" / any unknown slug is treated as Mistral (the shipped voice
  // default). A one-key device sits here: no mistral or openai key, a cumulo key ->
  // cumulo. This is the fallback that lights up voice on the flagship one-key device.
  if (hasMistralKey) return "mistral";
  if (hasOpenaiKey) return "openai";
  if (hasCumuloKey) return "cumulo";
  return "mistral";
}

VoiceRouteInfo voiceRouteFor(const std::string& effectiveProvider, VoiceKind kind) {
  const bool stt = (kind == VoiceKind::Stt);
  // Cumulo proxies the OpenAI upstream: same paths as a direct OpenAI call but under
  // /router/openai, same models, openai-shaped bodies. The key/host are the router's
  // (viaCumuloRouter=true); the wire shape is NOT Mistral's.
  if (effectiveProvider == "cumulo") {
    if (stt) return {"/router/openai/v1/audio/transcriptions", "gpt-4o-mini-transcribe",
                     "", /*viaCumuloRouter=*/true, /*mistralShape=*/false, /*known=*/true};
    return {"/router/openai/v1/audio/speech", "gpt-4o-mini-tts", "alloy",
            true, false, true};
  }
  if (effectiveProvider == "openai") {
    if (stt) return {"/v1/audio/transcriptions", "gpt-4o-mini-transcribe", "",
                     false, false, true};
    return {"/v1/audio/speech", "gpt-4o-mini-tts", "alloy", false, false, true};
  }
  if (effectiveProvider == "mistral") {
    if (stt) return {"/v1/audio/transcriptions", "voxtral-mini-latest", "",
                     false, /*mistralShape=*/true, true};
    return {"/v1/audio/speech", "voxtral-mini-tts-latest", "en_paul_neutral",
            false, true, true};
  }
  return {"", "", "", false, false, /*known=*/false};
}

namespace {
// The router refusal contract (CUM-376): code -> the honest one-line status. ONE
// table backs both voiceRefusalStatus() and voiceRefusalKnown(), so the set of
// codes the owner is told about by name cannot drift from the lines themselves.
// ASCII, sentence case, no em dash, no exclamation: what happened, then the step.
struct Refusal { const char* code; const char* line; };
// An upstream's or the platform's trouble: never read as the owner's key or wallet.
// The copy pass of 15 Dec 2026: each line fits the ring center (four lines of 17 characters), so a
// Cumulo account line names the Cumulo site without the full table wording.
constexpr const char* kVoiceServicePaused = "Voice is unavailable for now. Try again later. (ref V09)";
constexpr const char* kVoiceBusy = "Voice can't listen right now. Try again in a moment.";
constexpr const char* kVoiceUnreadable = "Voice couldn't process that recording. Try again. (ref V10)";
constexpr Refusal kRefusals[] = {
    {"funding_cap_reached",    kVoiceServicePaused},
    {"rate_limited",           kVoiceBusy},
    {"credits_held_in_flight", kVoiceBusy},
    {"insufficient_credits",   "Cumulo credit ran out. Add credits on the Cumulo site. (ref A12)"},
    {"credits_or_subscription_required", "Voice needs a plan or credits. Add credits on the Cumulo site."},
    {"budget_exceeded",        "Your Cumulo monthly limit is reached. Raise it on its website."},
    {"account_suspended",      "Your Cumulo account is on hold. Contact Cumulo. (ref A12)"},
    {"insufficient_credits_for_call", "Not enough credit for a message this long. Try a shorter one."},
    {"audio_duration_unknown", kVoiceUnreadable},
    {"unsupported_media_type", kVoiceUnreadable},
};
const Refusal* findRefusal(const std::string& code) {
  for (const Refusal& r : kRefusals)
    if (code == r.code) return &r;
  return nullptr;
}
bool failsOver(const std::string& code) {
  const RouterReasonRow* row = routerReasonRow(code);
  return row && row->action == RouterAction::FailOver;
}
}  // namespace

std::string voiceRefusalStatus(const std::string& code) {
  const Refusal* r = findRefusal(code);
  if (r) return r->line;
  return failsOver(code) ? kVoiceServicePaused : "Voice is unavailable right now. Try again soon.";
}

std::string voiceRefusalWhy(int httpStatus, const std::string& body, const std::string& providerCode) {
  const RouterAnswer a = readRouterAnswer(body);
  if (a.reason == "insufficient_credits_for_call") return "This reply is too long for the remaining credits.";
  const Refusal* known = findRefusal(a.reason);
  if (known && known->line == kVoiceBusy) return "Voice can't speak right now. Try again in a moment.";   // E2-CURA: the way out
  if (voiceRefusalKnown(a.reason)) return voiceRefusalStatus(a.reason);
  const std::string code = !a.reason.empty() ? a.reason : providerCode;
  std::string s = "the voice provider refused (HTTP " + std::to_string(httpStatus);
  if (!code.empty()) s += ", " + code;
  return s + ")";
}

bool voiceRefusalKnown(const std::string& code) { return findRefusal(code) != nullptr || failsOver(code); }

}  // namespace orch
}  // namespace nimbus
