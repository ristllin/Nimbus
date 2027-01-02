#include <unity.h>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nimbus/orch/provider_caps.h"   // spendStopFor, DaySpend (lane E2-SPD1)
#include "nimbus/orch/spend_ceiling.h"
#include "nimbus/orch/usage_ledger.h"    // civilDayKey

// The seam table (lane DEF): every paid seam consults the paid-call gate before its
// first request, so the monthly spend ceiling has no way around it. Each row names the
// function every request of the seam passes through and the consult it must contain;
// a new seam, or a refactor that drops a consult, fails here. The counter-test removes
// one consult from a copy of its function and proves the checker catches it.
//
// The meter table: a seam the gate pauses but nobody counts could still overrun the
// ceiling, so every gated seam kind also has a meter row (the function that reports
// what the call cost, and the call it must contain), and every seam kind has one.
//
// Device seams outside lane DEF's files (embeddings, the fallback captioner, speech,
// the download scan, and image generation besides this lane's own gate) consult the
// per-provider park of lane K2, which answers "paused" while the ceiling freezes paid
// calls (the ceiling store's freeze listener sets the park's pause switch). Those rows
// are enforced whenever the park is in the tree, and the counter-test covers them too.

void setUp() {}
void tearDown() {}

namespace {

std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

bool exists(const std::string& path) { return std::ifstream(path).good(); }

// The end of the literal or comment that starts at `i` (one past it), or `i` when none
// starts there: braces inside a string, a raw string or a comment are not code.
size_t skipNonCode(const std::string& s, size_t i) {
  if (s.compare(i, 2, "//") == 0) {
    const size_t e = s.find('\n', i);
    return e == std::string::npos ? s.size() : e;
  }
  if (s.compare(i, 2, "/*") == 0) {
    const size_t e = s.find("*/", i + 2);
    return e == std::string::npos ? s.size() : e + 2;
  }
  if (s.compare(i, 2, "R\"") == 0 && (i == 0 || !isalnum((unsigned char)s[i - 1]))) {
    const size_t paren = s.find('(', i + 2);
    if (paren == std::string::npos) return s.size();
    const std::string close = ")" + s.substr(i + 2, paren - i - 2) + "\"";
    const size_t e = s.find(close, paren);
    return e == std::string::npos ? s.size() : e + close.size();
  }
  if (s[i] == '"' || s[i] == '\'') {
    const char q = s[i];
    for (size_t j = i + 1; j < s.size(); ++j) {
      if (s[j] == '\\') { ++j; continue; }
      if (s[j] == q) return j + 1;
    }
    return s.size();
  }
  return i;
}

// The body of the function whose definition starts at `signature` (the first '{'
// after it to its matching '}', braces in literals and comments skipped), or "" when
// the signature is absent.
std::string functionBody(const std::string& src, const std::string& signature) {
  const size_t at = src.find(signature);
  if (at == std::string::npos) return std::string();
  const size_t open = src.find('{', at + signature.size());
  if (open == std::string::npos) return std::string();
  int depth = 0;
  for (size_t i = open; i < src.size(); ++i) {
    const size_t past = skipNonCode(src, i);
    if (past != i) {
      i = past - 1;
      continue;
    }
    if (src[i] == '{') ++depth;
    if (src[i] == '}' && --depth == 0) return src.substr(open, i - open + 1);
  }
  return std::string();
}

struct SeamRow {
  const char* seam;        // what the owner would call it
  const char* file;
  const char* signature;   // the choke point every request of the seam passes through
  const char* consult;     // the gate call its body must contain
  bool parkSeam;           // consults lane K2's park (ignored until the park is in the tree)
  nimbus::orch::SpendSeam kind;   // the meter rows of this kind must exist
};

// The contract. Head turns, routines and wakeups are refused at the turn
// core before recall's embed; every harness provider request (head rounds, single
// shots, sub-agent dispatch, the fold) at wire::exchange; vision on the head rides the
// head turn and its requests.
const SeamRow kSeams[] = {
    {"head turn", "lib/harness/src/engine.cpp", "bool TurnEngine::runTurn(const std::string& inputs, const std::string& chatId,\n                         const std::string& userText, bool telegram)",
     "paidCallAllowed(nimbus::orch::SpendSeam::Head)", false, nimbus::orch::SpendSeam::Head},
    {"routine", "lib/harness/src/engine.cpp", "nimbus::orch::FireOutcome TurnEngine::injectScheduledTurn(",
     "nimbus::orch::SpendSeam::Routine", false, nimbus::orch::SpendSeam::Routine},
    {"wakeup", "lib/harness/src/engine.cpp", "nimbus::orch::FireOutcome TurnEngine::injectScheduledTurn(",
     "nimbus::orch::SpendSeam::Wakeup", false, nimbus::orch::SpendSeam::Wakeup},
    {"scheduled turn gate", "lib/harness/src/engine.cpp", "nimbus::orch::FireOutcome TurnEngine::injectScheduledTurn(",
     "paidCallAllowed(seam)", false, nimbus::orch::SpendSeam::Routine},
    {"fold", "lib/harness/src/engine_fold.cpp", "TurnEngine::FoldResult TurnEngine::runFoldOn(",
     "paidCallAllowed(orch::SpendSeam::Fold)", false, nimbus::orch::SpendSeam::Fold},
    {"every provider request", "lib/harness/src/providers/wire.h", "inline int exchange(",
     "paidCallAllowed(nimbus::orch::SpendSeam::Wire)", false, nimbus::orch::SpendSeam::Wire},
    {"web search", "lib/harness/src/websearch.cpp", "static nimbus::orch::ToolResult runSearch(",
     "paidCallAllowed(nimbus::orch::SpendSeam::Search)", false, nimbus::orch::SpendSeam::Search},
    {"image generation", "src/agent/adapters/image_gen.cpp", "uint8_t* generateToBuffer(",
     "paidCallAllowed(nimbus::orch::SpendSeam::ImageGen)", false, nimbus::orch::SpendSeam::ImageGen},
    {"image generation (park)", "src/agent/adapters/image_gen.cpp", "uint8_t* generateToBuffer(",
     "gate::check(\"openai\", nimbus::orch::PaidSeam::ImageGen", true, nimbus::orch::SpendSeam::ImageGen},
    // Lane E2-ABL1: engine 2's pictures, over the ability table.
    {"a picture", "lib/harness/include/nimbus/harness/plain/image_tool.h", "inline std::unique_ptr<Ask> askOf(",
     "paidCallAllowed(orch::SpendSeam::ImageGen)", false, nimbus::orch::SpendSeam::ImageGen},
    {"a picture (park)", "src/agent/adapters/image_make.cpp", "orch::Tried Row::run(Picture& p) const",
     "gate::check(payer(), orch::PaidSeam::ImageGen", true, nimbus::orch::SpendSeam::ImageGen},
    {"embeddings", "src/agent/adapters/embeddings.cpp", "std::vector<int8_t> embedWith(const String& text,",
     "gate::check(payer.slug.c_str(), nimbus::orch::PaidSeam::Embeddings", true, nimbus::orch::SpendSeam::Embed},
    // Lane E: the fallback captioner (and image.look) is the portable caption walk, one
    // request per provider it asks; the device adapter only supplies keys and transport.
    {"vision (fallback captioner)", "lib/harness/src/vision_caption.cpp",
     "CaptionResult caption(const CaptionDeps& d, const CaptionRequest& in)",
     "refusedUpFront(d, in, res)", false, nimbus::orch::SpendSeam::VisionFallback},
    {"vision: the ceiling", "lib/harness/src/vision_caption.cpp",
     "bool refusedUpFront(const CaptionDeps& d, const CaptionRequest& in, CaptionResult& res)",
     "paidCallAllowed(orch::SpendSeam::VisionFallback)", false, nimbus::orch::SpendSeam::VisionFallback},
    {"vision: the provider pick", "lib/harness/src/vision_caption.cpp",
     "CaptionResult tryProvider(const CaptionDeps& d, const std::string& p, uint32_t now, const CaptionRequest& in)",
     "providerPark().available(p.c_str(), orch::PaidSeam::Vision", true, nimbus::orch::SpendSeam::VisionFallback},
    {"speech to text", "src/agent/adapters/audio_stt.cpp", "static nimbus::voice::SttResult transcribeCommon(",
     "closedByPark(prov, out)", true, nimbus::orch::SpendSeam::Stt},
    {"speech to text, engine 2", "src/agent/adapters/audio_stt.cpp", "static bool maySend(",
     "if (closedByPark(prov, out)) return false;", true, nimbus::orch::SpendSeam::Stt},
    {"speech to text, engine 2: before the upload", "src/agent/adapters/audio_stt.cpp",
     "static nimbus::orch::Tried transcribeOver(", "if (!maySend(*prov, t, out)) return tried;", true,
     nimbus::orch::SpendSeam::Stt},
    {"speech to text: the park", "src/agent/adapters/audio_stt.cpp", "static bool closedByPark(",
     "gate::check(prov.slug.c_str(), nimbus::orch::PaidSeam::Stt", true, nimbus::orch::SpendSeam::Stt},
    {"text to speech", "src/agent/adapters/audio_tts.cpp", "TtsResult synthesizeOver(",
     "gate::check(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts", true, nimbus::orch::SpendSeam::Tts},
    {"url_fetch scan", "src/agent/adapters/url_fetch.cpp", "int scanVerdict(", "resolveScan(p, reason)", true,
     nimbus::orch::SpendSeam::UrlFetch},
    // Lane QW4 (CUM-777): the scan consults the ceiling itself, not only the park.
    {"url_fetch scan: the ceiling", "src/agent/adapters/url_fetch.cpp", "int scanVerdict(",
     "paidCallAllowed(nimbus::orch::SpendSeam::UrlFetch)", false, nimbus::orch::SpendSeam::UrlFetch},
    {"url_fetch scan: the provider pick", "src/agent/adapters/url_fetch.cpp", "bool resolveScan(",
     "nimbus::orch::PaidSeam::UrlFetch", true, nimbus::orch::SpendSeam::UrlFetch},
    {"moderation", "src/agent/adapters/moderation.cpp", "ClassifierVerdict classify(const std::string& text,",
     "paidCallAllowed(nimbus::orch::SpendSeam::Moderation)", false, nimbus::orch::SpendSeam::Moderation},
    {"moderation (park)", "src/agent/adapters/moderation.cpp", "static ClassifierVerdict classifyMistral(",
     "providerPark().pausedBy(\"mistral\")", true, nimbus::orch::SpendSeam::Moderation},
    {"each loop round (park)", "lib/harness/src/providers/loop_common.cpp", "bool runFabricLoop(",
     "orch::kPauseProviderLimit", true, nimbus::orch::SpendSeam::Wire},
    {"hosted embeddings", "nimbusd/src/rig.h", "std::vector<int8_t> embedWith(const std::string& text,",
     "paidCallAllowed(orch::SpendSeam::Embed)", false, nimbus::orch::SpendSeam::Embed},
};

bool parkInTree() { return exists("src/agent/provider_gate.h"); }

// The meter contract: where each kind of paid call reports what it cost. A turn's
// requests (head, routine, wakeup, images handed to the head) are metered once by
// the turn's spend record and round by round while it runs; everything else at the
// answer that billed it.
struct MeterRow {
  const char* what;
  nimbus::orch::SpendSeam kind;
  const char* file;
  const char* signature;   // the function that sees the billed answer
  const char* meter;       // the report its body must contain
};
using S = nimbus::orch::SpendSeam;
const char* const kRunTurn =
    "bool TurnEngine::runTurn(const std::string& inputs, const std::string& chatId,\n"
    "                         const std::string& userText, bool telegram)";
const MeterRow kMeters[] = {
    {"turn spend", S::Head, "lib/harness/src/engine.cpp", kRunTurn, "meterSpend(tf.spend"},
    {"images on the head", S::VisionNative, "lib/harness/src/engine.cpp", kRunTurn, "meterSpend(tf.spend"},
    {"routine turn", S::Routine, "lib/harness/src/engine.cpp", "nimbus::orch::FireOutcome TurnEngine::injectScheduledTurn(", "runTurn("},
    {"wakeup turn", S::Wakeup, "lib/harness/src/engine.cpp", "nimbus::orch::FireOutcome TurnEngine::injectScheduledTurn(", "runTurn("},
    {"fold", S::Fold, "lib/harness/src/engine_fold.cpp", "TurnEngine::FoldResult TurnEngine::runFoldOn(", "meterSpend(foldSpend"},
    {"each loop round", S::Wire, "lib/harness/src/providers/loop_common.cpp", "", "notePendingUsage("},
    {"sub-agent tokens (OpenAI, Anthropic)", S::Sub, "lib/harness/src/jobs.cpp", "int JobEngine::pump()", "d_.recordSpawnUsage("},
    {"OpenAI sub usage", S::Sub, "lib/harness/src/providers/openai.cpp", "FabricErr oaiPoll(", "env.cacheReadTokens"},
    {"OpenAI sub searches", S::Sub, "lib/harness/src/providers/openai.cpp", "FabricErr oaiPoll(", "meterSubSearchRuns("},
    {"Anthropic sub usage", S::Sub, "lib/harness/src/providers/anthropic.cpp", "static FabricErr antSessionUsage(", "anthropicSessionUsage("},
    {"Anthropic sub searches", S::Sub, "lib/harness/src/providers/anthropic.cpp", "static FabricErr antSessionUsage(", "meterSubSearchRuns("},
    {"Mistral sub", S::Sub, "lib/harness/src/providers/mistral.cpp", "FabricErr mistralDispatch(", "meterSubAnswer("},
    {"Z.ai and Cumulo sub", S::Sub, "lib/harness/src/providers/openai_compat.cpp", "FabricErr openaiCompatDispatch(", "meterSubAnswer("},
    {"custom endpoint sub", S::Sub, "lib/harness/src/providers/custom.cpp", "FabricErr customDispatch(", "meterSubAnswer("},
    {"web search", S::Search, "lib/harness/src/websearch.cpp", "static nimbus::orch::ToolResult runSearch(", "deps.recordCall()"},
    {"web search call priced", S::Search, "src/agent/store.cpp", "void recordProviderCall(const String& provider)", "agent::spend::commit("},
    {"embeddings", S::Embed, "src/agent/adapters/embeddings.cpp", "std::vector<int8_t> embedWith(const String& text,", "SpendSeam::Embed"},
    {"hosted embeddings", S::Embed, "nimbusd/src/rig.h", "std::vector<int8_t> embedWith(const std::string& text,", "SpendSeam::Embed"},
    // Lane E: what the caption step billed rides the next turn's spend record (lane T),
    // which the ledger and the ceiling both count once.
    {"fallback captioner", S::VisionFallback, "src/agent/adapters/image_vision.cpp", "CaptionResult read(", "addVisionSpend("},
    // E2-FIX611: only engine 1's turns take that record (engine.cpp, takeVisionSpend); engine 2 files it at once.
    {"engine 1 takes it", S::VisionFallback, "lib/harness/src/engine.cpp", kRunTurn, "takeVisionSpend(tf.spend)"},
    {"fallback captioner, engine 2", S::VisionFallback, "src/agent/adapters/image_vision.cpp", "CaptionResult read(",
     "#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2\n"
     "    filePhotoSpend(s);"},
    {"hosted captioner, engine 2", S::VisionFallback, "nimbusd/src/hosted_photos.h", "CaptionResult read(",
     "if (h_.engine2) nimbus::orch::meterSeamUsage(nimbus::orch::SpendSeam::VisionFallback, s.provider.c_str(), s.model.c_str(),"},
    {"hosted captioner, engine 1", S::VisionFallback, "nimbusd/src/hosted_photos.h", "CaptionResult read(", "else nimbus::orch::addVisionSpend("},
    {"... in a frame of its own", S::VisionFallback, "src/agent/adapters/image_vision.cpp", "static void filePhotoSpend(",
     "store::recordSideSpend(nimbus::orch::requestSpend(s.provider.c_str(), s.model.c_str(),"},
    {"a routed caption under its upstream", S::VisionFallback, "lib/harness/src/vision_caption.cpp", "CaptionResult askOne(",
     "r.model = route.host.empty() ? route.model : route.wire + \"/\" + route.model;"},
    // ... and the check of a reply (its model's request, beside the turn's own).
    {"the reply check", S::Wire, "src/agent/truth_device.cpp", "truth::ProbeResult send(",
     "store::recordSideSpend(nimbus::orch::requestSpend("},
    {"speech to text", S::Stt, "src/agent/adapters/audio_stt.cpp", "static nimbus::voice::SttResult transcribeCommon(", "meterTranscription("},
    {"text to speech", S::Tts, "src/agent/adapters/audio_tts.cpp", "TtsResult synthesizeOver(", "meterSpeech("},
    {"image generation", S::ImageGen, "src/agent/adapters/image_gen.cpp", "uint8_t* generateToBuffer(", "meterImageAt("},
    {"a picture", S::ImageGen, "src/agent/adapters/image_make.cpp", "orch::Tried exchange(", "meter(whole ? usageIn(seen) : nullptr)"},
    {"url_fetch scan", S::UrlFetch, "src/agent/adapters/url_fetch.cpp", "int scanVerdict(", "SpendSeam::UrlFetch"},
    {"moderation", S::Moderation, "src/agent/adapters/moderation.cpp", "static ClassifierVerdict classifyMistral(", "SpendSeam::Moderation"},
    // Lane QW4 (CUM-776): a request that left and got no usable answer is counted at an
    // estimate: every provider request (the wire), the caption step, the download scan.
    {"a sent request with no answer", S::Wire, "lib/harness/src/providers/wire.h", "inline int exchange(",
     "meterUnanswered(pd, host, req,"},
    // Lane E2-UNA1: engine 2's requests (a turn's, a routine's, a summary's, the park's check) all go out in one place.
    {"a request of engine 2 with no whole answer", S::Wire, "lib/harness/src/plain_exchange.cpp", "void send()",
     "countIfLost(answered, err, std::max(resp.body.size(), resp.arrived));"},
    // E2-BIG1: read() counts every answer it read, one that names no usage by its size.
    {"an answer of engine 2", S::Wire, "lib/harness/src/plain_exchange.cpp",
     "void read(const HttpResponse& resp)", "count(ps.ok(), resp.body.size(), step.usage);"},
    {"an answer of engine 2 that names no usage", S::Wire, "lib/harness/src/plain_exchange.cpp",
     "void count(bool whole, size_t bytes, nimbus::orch::TokenUsage& u)", "noUsage(u, bytes);"},
    {"a caption with no answer", S::VisionFallback, "lib/harness/src/vision_caption.cpp",
     "CaptionResult askOne(", "sentRequestEstimate("},
    {"a scan with no answer", S::UrlFetch, "src/agent/adapters/url_fetch.cpp", "int scanVerdict(",
     "meterUnansweredScan(p, body.length())"},
    // ...and every paid seam on its own transport (the review of round 2).
    {"an image with no answer", S::ImageGen, "src/agent/adapters/image_gen.cpp", "uint8_t* generateToBuffer(",
     "if (status == 0) meterImageAt(model, quality, nullptr)"},
    {"a picture with no answer", S::ImageGen, "src/agent/adapters/image_make.cpp", "orch::Tried exchange(",
     "gate::noteAnswer(payer(), orch::PaidSeam::ImageGen, door.key, 0, \"\");\n      meter(nullptr);"},
    {"speech with no answer", S::Tts, "src/agent/adapters/audio_tts.cpp", "TtsResult synthesizeOver(",
     "res.answered || res.unanswered"},
    {"a transcription with no answer", S::Stt, "src/agent/adapters/audio_stt.cpp",
     "static nimbus::voice::SttResult transcribeCommon(", "meterIfUnanswered(prov, err,"},
    {"a transcription with no answer, engine 2", S::Stt, "src/agent/adapters/audio_stt.cpp", "static void settle(",
     "meterIfUnanswered(prov, err,"},
    {"an embedding with no answer", S::Embed, "src/agent/adapters/embeddings.cpp",
     "std::vector<int8_t> embedWith(const String& text,", "nullptr, text.length(), 0)"},
    {"a hosted embedding with no answer", S::Embed, "nimbusd/src/rig.h",
     "std::vector<int8_t> embedWith(const std::string& text,", "orch::sentWithoutAnswer(resp.status, httpErr)"},
    {"a moderation with no answer", S::Moderation, "src/agent/adapters/moderation.cpp",
     "static ClassifierVerdict classifyMistral(", "meterUnanswered();"},
    {"a search with no answer", S::Search, "lib/harness/src/websearch.cpp", "Result search(",
     "nimbus::orch::sentWithoutAnswer(status, err)"},
    {"a search with no answer counted", S::Search, "lib/harness/src/websearch.cpp", "static nimbus::orch::ToolResult runSearch(",
     "(r.ok || r.billed) && deps.recordCall"},
    {"an Anthropic sub turn with no answer stops its session", S::Sub, "lib/harness/src/providers/anthropic.cpp",
     "static FabricErr turnUnanswered(", "noteUnseenRun(job)"},
    {"a stopped helper counted", S::Sub, "lib/harness/src/jobs.cpp", "void JobEngine::countFinal(",
     "d_.recordSpawnUsage(e.backend, e.model, u)"},
    {"a helper that cannot be followed counted", S::Sub, "lib/harness/src/jobs.cpp",
     "void JobEngine::countEstimate(", "d_.recordSpawnUsage(backend, model, u)"},
    {"a lost helper counted at the give-up", S::Sub, "lib/harness/src/jobs.cpp", "int JobEngine::pump()",
     "countEstimate(rec.backend, rec.model)"},
};

// The two sinks the meter reports reach (the device's ceiling, the hosted one's).
const MeterRow kSinks[] = {
    {"device sink", S::Head, "src/agent/spend_ceiling_store.cpp", "void install()", "installSeamMeter("},
    {"hosted sink", S::Head, "nimbusd/src/spend_ceiling_vn.h", "void install()", "installSeamMeter("},
    // The freeze rides K2's park: the device store hands every change to the pause switch.
    {"freeze to the park", S::Head, "src/agent/spend_ceiling_store.cpp", "void install()",
     "installFreezeListener(&freezeToPark)"},
    {"the park's pause switch", S::Head, "src/agent/spend_ceiling_store.cpp", "void freezeToPark(bool isFrozen)",
     "pause(nimbus::orch::kPauseAllProviders, nimbus::orch::kPauseSpendCeiling)"},
    {"the park's resume", S::Head, "src/agent/spend_ceiling_store.cpp", "void freezeToPark(bool isFrozen)",
     "resume(nimbus::orch::kPauseAllProviders, nimbus::orch::kPauseSpendCeiling)"},
    // Lane DEF2: each provider's own monthly limit pauses that provider alone.
    {"a provider's limit to the park", S::Head, "src/agent/spend_ceiling_store.cpp",
     "void applyProviderFreezes(const ProviderFreezes& want)",
     "pause(want.provider[i], nimbus::orch::kPauseProviderLimit)"},
    {"every report hands it over", S::Head, "src/agent/spend_ceiling_store.cpp",
     "void report(nimbus::orch::SpendStop stop, const ProviderFreezes& providers)", "applyProviderFreezes(providers)"},
};

// Lane E2-SPD1: the daily cap rides the same gate. The device's answer to every paid seam (frozen) is the one stop
// decision (stopLocked over spendStopFor: the monthly cap, then the daily cap, each over the count plus the turn in
// flight), the stop reaches the park as the freeze every park seam reads, and the local day rolls before it decides
// (the stop lifts at midnight).
const MeterRow kStopRows[] = {
    {"the gate asks the one decision", S::Head, "src/agent/spend_ceiling_store.cpp", "bool frozen()", "stop = stopLocked()"},
    {"the day rolls before the decision", S::Head, "src/agent/spend_ceiling_store.cpp", "bool frozen()",
     "g_st.day.roll(dayNow())"},
    {"the one decision", S::Head, "src/agent/spend_ceiling_store.cpp", "nimbus::orch::SpendStop stopLocked()",
     "spendStopFor(g_st.c, g_st.day, g_st.pending)"},
    {"the stop reaches the park", S::Head, "src/agent/spend_ceiling_store.cpp",
     "void report(nimbus::orch::SpendStop stop, const ProviderFreezes& providers)", "noteFreeze(global)"},
    {"the stop is any cap", S::Head, "src/agent/spend_ceiling_store.cpp",
     "void report(nimbus::orch::SpendStop stop, const ProviderFreezes& providers)",
     "global = stop != nimbus::orch::SpendStop::None"},
    {"the frozen reply reads it", S::Head, "src/agent/spend_ceiling_store.cpp", "std::string frozenReplyFor(",
     "stopLocked() != nimbus::orch::SpendStop::None"},
    // The store's file and notices are the lib/core functions test_spend_figures drives.
    {"the figures are written", S::Head, "src/agent/spend_ceiling_store.cpp", "bool persistLocked()", "fileTextLocked()"},
    {"in the file's own form", S::Head, "src/agent/spend_ceiling_store.cpp", "std::string fileTextLocked()",
     "nimbus::orch::spendFileText("},
    {"the figures are read back", S::Head, "src/agent/spend_ceiling_store.cpp", "bool readStateLocked()",
     "readSpendFileText("},
    {"the cap's notice", S::Head, "src/agent/spend_ceiling_store.cpp", "Owed nextNotice(NoticeChannel ch, std::string& text)",
     "figureNoticeOwed(FigureNotice::DayCap,"},
    {"the monthly warning", S::Head, "src/agent/spend_ceiling_store.cpp",
     "Owed nextNotice(NoticeChannel ch, std::string& text)", "figureNoticeOwed(FigureNotice::MonthWarn,"},
    {"the built-in warning gives way", S::Head, "src/agent/spend_ceiling_store.cpp",
     "SpendCeiling::Notice globalNoticeLocked(NoticeChannel ch)", "builtinWarnGivesWay(g_st.months)"},
    {"the ceiling's notice through it", S::Head, "src/agent/spend_ceiling_store.cpp",
     "Owed nextNotice(NoticeChannel ch, std::string& text)", "o.global = globalNoticeLocked(ch);"},
    {"a notice once", S::Head, "src/agent/spend_ceiling_store.cpp", "void delivered(NoticeChannel ch, const Owed& owed)",
     "markFigureNotice(owed.figure,"},
    // A main line that will not read: the recount keeps today's count (a daily cap's stop holds); a file that will
    // not open is never written over, read again at each tick, and the owner told once.
    {"the recount keeps today", S::Head, "src/agent/spend_ceiling_store.cpp", "void recountLocked(const char* why)",
     "nimbus::orch::recountDay(g_st.day, store::todayMicro(), dayNow())"},
    {"an unopened file is never written over", S::Head, "src/agent/spend_ceiling_store.cpp", "bool persistLocked()",
     "if (g_st.unread) {"},
    {"an unopened file is marked", S::Head, "src/agent/spend_ceiling_store.cpp", "bool readStateLocked()",
     "g_st.unread = true;"},
    {"it is read again", S::Head, "src/agent/spend_ceiling_store.cpp", "void tick()", "reopenLocked()"},
    {"the figures come back", S::Head, "src/agent/spend_ceiling_store.cpp", "bool reopenLocked()",
     "nimbus::orch::adoptReopenedFile("},
    {"the owner is told", S::Head, "src/agent/spend_ceiling_store.cpp", "bool unreadOwedLocked(",
     "nimbus::orch::figuresUnreadText()"},
    {"before any other notice", S::Head, "src/agent/spend_ceiling_store.cpp",
     "Owed nextNotice(NoticeChannel ch, std::string& text)", "if (unreadOwedLocked(ch, o, text)) return o;"},
    // Every line a stop is worded in names the rule that stopped (today's cap or the month's limit).
    {"the rule that stops", S::Head, "lib/harness/include/nimbus/harness/plain/head_gate.h", "inline AccountStop overallCap()",
     "spendStop() == nimbus::orch::SpendStop::Day ? AccountStop::DayCap"},
    {"the stop's line", S::Head, "lib/harness/include/nimbus/harness/plain/head_gate.h",
     "inline std::string accountStopLine(AccountStop s, bool owner, const std::string& chat = std::string())", "accountWords(owner, nimbus::orch::dayStopLine(), chat)"},
    {"a message no turn can answer", S::Head, "src/agent/orchestrator_plain.cpp",
     "plain::AccountStop stopFor(const String& host)", "plain::overallCap()"},
    {"a turn the gate stops", S::Head, "src/agent/orchestrator_plain.cpp", "void limitsInTurn(plain::ChatBindingDeps& d)",
     "return plain::accountStopLine(plain::overallCap(), /*owner=*/true);"},
    {"the web chat's answer", S::Head, "src/net/webui.cpp", "void beginWeb(", "NIMBUS_DAY_STOP_LINE"},
    {"the park's paused line", S::Head, "lib/harness/include/nimbus/harness/plain/head_gate.h",
     "inline std::string pausedLine(const std::string& provider, uint8_t paused)",
     "return accountStopLine(overallCap(), /*owner=*/true);"},
    // The chat path: who may change a figure, the owner's own words for a raise, the same setters as the web page.
    {"a voice note changes nothing", S::Head, "src/agent/budget_command.cpp", "bool changeAllowed(const String& chatId)",
     "spendTurnSpoken(chatId.c_str(), telegram::inTelegramTurn(), telegram::turnIsVoiceNote())"},
    {"device.control asks the rule", S::Head, "src/agent/tools_plain_device.cpp", "void registerPlainDevice(",
     "budget::changeAllowed("},
    // E2-SET1: the proposal is proposeRequest, shared by a cap's raise (proposeFromAssistant) and a You-confirm setting
    // (proposeSetting): the same plan, the same send, the same wait.
    {"the raise is the device's proposal", S::Head, "src/agent/budget_command.cpp",
     "bool proposeRequest(const String& chatId, const BudgetRequest& req)", "offerAssistantCap(g_st.confirm,"},
    {"one cap change at a time", S::Head, "src/agent/budget_command.cpp",
     "bool proposeRequest(const String& chatId, const BudgetRequest& req)",
     "if (g_st.confirm.waitingFor(chatId.c_str())) {"},
    {"the offer waits on its send", S::Head, "src/agent/budget_command.cpp",
     "bool proposeRequest(const String& chatId, const BudgetRequest& req)",
     "offerAssistantCap(g_st.confirm, chatId.c_str(), p, sent,"},
    {"the owner sees the proposal", S::Head, "src/agent/budget_command.cpp",
     "bool proposeRequest(const String& chatId, const BudgetRequest& req)", "orchestrator::tellChat(chatId,"},
    {"a raise takes the shared proposal", S::Head, "src/agent/budget_command.cpp",
     "bool proposeFromAssistant(const String& chatId, bool day, uint64_t micro)",
     "proposeRequest(chatId, nimbus::orch::assistantCapRequest(day, micro))"},
    {"an applied change is recorded", S::Head, "src/agent/budget_command.cpp",
     "void noteAssistantChange(const String& chatId, const std::string& what)", "recordRow(channelSlug(chatId), what)"},
    {"an applied change is told", S::Head, "src/agent/budget_command.cpp",
     "void noteAssistantChange(const String& chatId, const std::string& what)", "orchestrator::tellChat(chatId,"},
    {"the chat's daily cap setter", S::Head, "src/agent/tools_plain_device.cpp", "void registerPlainDevice(",
     "case nimbus::orch::kFigDailyCap: return spend::setDayCapMicro(micro);"},
    {"the chat's monthly warning setter", S::Head, "src/agent/tools_plain_device.cpp", "void registerPlainDevice(",
     "case nimbus::orch::kFigMonthWarn: return spend::setMonthWarnMicro(micro);"},
    {"the page's figure setters", S::Head, "src/net/webui.cpp", "static bool applyOrchField(",
     "cap ? agent::spend::setDayCapMicro(micro) : agent::spend::setMonthWarnMicro(micro)"},
    {"the page's figure parse", S::Head, "src/net/webui.cpp", "static bool applyOrchField(",
     "nimbus::orch::parseFigureCents(cap, std::string(v.c_str()), micro)"},
};

// "" when the meter row holds, else why not ("" signature: anywhere in the file).
std::string checkMeter(const MeterRow& m, const std::string& src) {
  const std::string body = *m.signature ? functionBody(src, m.signature) : src;
  if (body.empty()) return std::string(m.what) + ": function not found in " + m.file;
  if (body.find(m.meter) == std::string::npos)
    return std::string(m.what) + ": " + m.file + " does not report its spend (" + m.meter + ")";
  return std::string();
}

// The checker: "" when the row holds, else why it does not.
std::string checkRow(const SeamRow& r, const std::string& src) {
  const std::string body = functionBody(src, r.signature);
  if (body.empty()) return std::string(r.seam) + ": choke point not found in " + r.file;
  if (body.find(r.consult) == std::string::npos)
    return std::string(r.seam) + ": " + r.file + " does not consult the gate (" + r.consult + ")";
  return std::string();
}

}  // namespace

static void test_every_paid_seam_consults_the_gate() {
  int ignored = 0;
  for (const SeamRow& r : kSeams) {
    if (r.parkSeam && !parkInTree()) {
      ++ignored;
      continue;
    }
    const std::string why = checkRow(r, slurp(r.file));
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
  }
  if (ignored) TEST_IGNORE_MESSAGE("park seams (embeddings, captioner, speech, scan) wait for lane K2's park");
}

// Counter-test: drop one consult from a copy of its function and the checker fails.
static void test_removing_a_consult_fails_the_checker() {
  for (const SeamRow& r : kSeams) {
    if (r.parkSeam && !parkInTree()) continue;
    std::string src = slurp(r.file);
    const std::string body = functionBody(src, r.signature);
    TEST_ASSERT_FALSE_MESSAGE(body.empty(), r.seam);
    const size_t at = src.find(body);
    std::string cut = body;
    size_t p;
    while ((p = cut.find(r.consult)) != std::string::npos) cut.erase(p, std::string(r.consult).size());
    src.replace(at, body.size(), cut);
    TEST_ASSERT_FALSE_MESSAGE(checkRow(r, src).empty(), r.seam);
  }
}

// Every seam of the gate's own table has a row above (a new SpendSeam with no row in
// the contract fails), except the ones a row covers by another name.
static void test_the_table_covers_every_seam_kind() {
  std::string all;
  for (const SeamRow& r : kSeams) all += std::string(r.consult) + "\n" + r.seam + "\n";
  for (int s = 0; s < nimbus::orch::kSpendSeamCount; ++s) {
    const auto seam = (nimbus::orch::SpendSeam)s;
    switch (seam) {
      case nimbus::orch::SpendSeam::Sub:            // rides wire::exchange (the provider-files rule)
      case nimbus::orch::SpendSeam::VisionNative:   // rides the head turn and its requests
      case nimbus::orch::SpendSeam::Embed:          // the park rows
      case nimbus::orch::SpendSeam::VisionFallback:
      case nimbus::orch::SpendSeam::Stt:
      case nimbus::orch::SpendSeam::Tts:
      case nimbus::orch::SpendSeam::UrlFetch:
      case nimbus::orch::SpendSeam::Dream:          // retired (RB-Q2b): test_the_retired_dream_seam_has_no_caller
        continue;
      default:
        break;
    }
    std::string token = "SpendSeam::";
    const char* slug = nimbus::orch::spendSeamSlug(seam);
    // The enumerator name: the slug with its dashes dropped and each word capitalized.
    bool up = true;
    for (const char* c = slug; *c; ++c) {
      if (*c == '-') { up = true; continue; }
      token += up ? (char)toupper(*c) : *c;
      up = false;
    }
    TEST_ASSERT_TRUE_MESSAGE(all.find(token) != std::string::npos, token.c_str());
  }
}

// Sub-agent dispatch, polls, single shots and loop rounds of every provider: the
// provider files dial only through wire::exchange (gated above). A provider file that
// called the transport itself would bypass the ceiling; the checker proves it would
// be caught.
static std::string withoutComments(const std::string& src) {
  std::string out;
  out.reserve(src.size());
  for (size_t i = 0; i < src.size(); ++i) {
    if (src.compare(i, 2, "//") == 0) {
      while (i < src.size() && src[i] != '\n') ++i;
    } else if (src.compare(i, 2, "/*") == 0) {
      const size_t end = src.find("*/", i + 2);
      i = end == std::string::npos ? src.size() : end + 1;
      continue;
    }
    if (i < src.size()) out += src[i];
  }
  return out;
}

static std::string dialsAroundTheWire(const std::string& src) {
  const std::string code = withoutComments(src);
  for (const char* t : {"execJson(", "execStream(", "WiFiClient"})
    if (code.find(t) != std::string::npos) return t;
  return std::string();
}

static void test_provider_files_dial_only_through_the_gated_wire() {
  int files = 0;
  for (const auto& e : std::filesystem::directory_iterator("lib/harness/src/providers")) {
    const std::string path = e.path().string();
    if (e.path().filename() == "wire.h") continue;
    const std::string ext = e.path().extension().string();
    if (ext != ".cpp" && ext != ".h") continue;
    ++files;
    const std::string why = dialsAroundTheWire(slurp(path));
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), (path + " calls " + why + " outside wire::exchange").c_str());
  }
  TEST_ASSERT_TRUE(files >= 6);   // anthropic, openai, mistral, custom, openai_compat, loop_common, ...
  // The five sub-agent dispatchers are in those files (the rule covers them).
  for (const char* f : {"anthropic.cpp", "openai.cpp", "mistral.cpp", "custom.cpp", "openai_compat.cpp"})
    TEST_ASSERT_TRUE_MESSAGE(slurp(std::string("lib/harness/src/providers/") + f).find("Dispatch(") != std::string::npos, f);
  // Counter-test: a direct transport call is caught.
  TEST_ASSERT_FALSE(dialsAroundTheWire("int x = pd.http->execJson(req, doc, filter, err);").empty());
}

// Every gated seam kind is metered, every meter row holds, and both sinks are installed.
static void test_every_gated_seam_is_metered() {
  for (const SeamRow& r : kSeams) {
    bool metered = false;
    for (const MeterRow& m : kMeters) metered = metered || m.kind == r.kind;
    TEST_ASSERT_TRUE_MESSAGE(metered, (std::string(r.seam) + ": gated but never metered").c_str());
  }
  for (const MeterRow& m : kMeters) {
    const std::string why = checkMeter(m, slurp(m.file));
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
  }
  for (const MeterRow& m : kSinks) {
    const std::string why = checkMeter(m, slurp(m.file));
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
  }
}

// Every seam kind has a meter row (a new SpendSeam with none fails), and dropping a
// meter from a copy of its function is caught (the counter-test).
static void test_every_seam_kind_has_a_meter_and_removing_one_fails() {
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) {
    if (k == (int)nimbus::orch::SpendSeam::Dream) continue;   // retired: no call pays there
    bool has = false;
    for (const MeterRow& m : kMeters) has = has || (int)m.kind == k;
    TEST_ASSERT_TRUE_MESSAGE(has, nimbus::orch::spendSeamSlug((nimbus::orch::SpendSeam)k));
  }
  for (const MeterRow& m : kMeters) {
    std::string src = slurp(m.file);
    const std::string body = *m.signature ? functionBody(src, m.signature) : src;
    TEST_ASSERT_FALSE_MESSAGE(body.empty(), m.what);
    std::string cut = body;
    size_t p;
    while ((p = cut.find(m.meter)) != std::string::npos) cut.erase(p, std::string(m.meter).size());
    src.replace(src.find(body), body.size(), cut);
    TEST_ASSERT_FALSE_MESSAGE(checkMeter(m, src).empty(), m.what);
  }
}

// Lane E2-SPD1: the gate's decision is the stop decision, and dropping any piece of it is caught.
static void test_the_daily_cap_is_in_the_gates_one_decision() {
  for (const MeterRow& m : kStopRows) {
    const std::string src = slurp(m.file);
    const std::string why = checkMeter(m, src);
    TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
    std::string cut = src;
    const std::string body = functionBody(cut, m.signature);
    std::string less = body;
    size_t p;
    while ((p = less.find(m.meter)) != std::string::npos) less.erase(p, std::string(m.meter).size());
    cut.replace(cut.find(body), body.size(), less);
    TEST_ASSERT_FALSE_MESSAGE(checkMeter(m, cut).empty(), m.what);
  }
}

// Lane E2-SPD1: with the gate answering from the stop decision (as the device's frozen() does), a daily cap
// reached refuses every seam kind; the local day's change lifts it on every seam; a monthly cap reached is not
// lifted by the day's change.
namespace {
nimbus::orch::SpendCeiling g_c;
nimbus::orch::DaySpend g_d;
uint64_t g_pending = 0;
bool stopNow() { return nimbus::orch::spendStopFor(g_c, g_d, g_pending) != nimbus::orch::SpendStop::None; }
}  // namespace

static void test_a_daily_cap_refuses_every_seam_until_midnight() {
  using nimbus::orch::SpendSeam;
  nimbus::orch::installSpendFreeze(&stopNow);
  g_c = nimbus::orch::SpendCeiling();
  g_c.setLimit(100000000ULL);
  g_d = nimbus::orch::DaySpend();
  g_d.setCap(5000000ULL);
  const uint32_t day = nimbus::orch::civilDayKey(2026, 12, 21);
  g_d.add(4990000ULL, day);
  g_c.add(4990000ULL, 202612);
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) TEST_ASSERT_TRUE(nimbus::orch::paidCallAllowed((SpendSeam)k));
  g_pending = 10000ULL;   // one cent in flight reaches the cap: the next call of every seam stops
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k)
    TEST_ASSERT_FALSE_MESSAGE(nimbus::orch::paidCallAllowed((SpendSeam)k), nimbus::orch::spendSeamSlug((SpendSeam)k));
  g_pending = 0;
  g_d.add(10000ULL, day);
  g_c.add(10000ULL, 202612);
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) TEST_ASSERT_FALSE(nimbus::orch::paidCallAllowed((SpendSeam)k));
  g_d.roll(day + 1);   // local midnight
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) TEST_ASSERT_TRUE(nimbus::orch::paidCallAllowed((SpendSeam)k));
  // The monthly cap: the day's change does not lift it.
  g_c.setLimit(5000000ULL);
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) TEST_ASSERT_FALSE(nimbus::orch::paidCallAllowed((SpendSeam)k));
  g_d.roll(day + 2);
  for (int k = 0; k < nimbus::orch::kSpendSeamCount; ++k) TEST_ASSERT_FALSE(nimbus::orch::paidCallAllowed((SpendSeam)k));
  nimbus::orch::installSpendFreeze(nullptr);
}

// RB-Q2b: the nightly upkeep makes no model call, so the Dream seam (kept in the
// append-only enum) is retired: nothing in the harness or the device consults or meters it.
// A caller that appears gets a row in the tables above instead.
static bool namesDreamSeam(const std::string& src) { return src.find("SpendSeam::Dream") != std::string::npos; }
static void test_the_retired_dream_seam_has_no_caller() {
  for (const char* f : {"lib/harness/src/engine.cpp", "lib/harness/src/dream.cpp", "src/agent/dream_subsystem.cpp",
                        "src/main.cpp", "src/agent/orchestrator_e1.cpp", "src/agent/orchestrator_common.cpp"}) {
    const std::string src = slurp(f);
    TEST_ASSERT_FALSE_MESSAGE(src.empty(), f);
    TEST_ASSERT_FALSE_MESSAGE(namesDreamSeam(src), f);
  }
  TEST_ASSERT_TRUE(namesDreamSeam("paidCallAllowed(nimbus::orch::SpendSeam::Dream)"));   // counter-test
}

// ---- lane E2-FIX610, ruling 429: the lines about the owner's accounts -----------------------------------------------
//
// Outside his chats no line may state a key, a credit, a cap or a limit. The behavior is driven in
// test_plain_chat_binding (account_lines_tests.h) and test_jobs_spend_stop; this holds the list they drive to the
// source: a new literal about an account, a new way to a chat, or a new error of the picture request with no row fails.
namespace {

// The string literals of `src` (comments and code left out), adjacent ones apart.
std::vector<std::string> literalsOf(const std::string& src) {
  std::vector<std::string> out;
  for (size_t i = 0; i < src.size(); ++i) {
    const size_t past = skipNonCode(src, i);
    if (past == i) continue;
    if (src[i] == '"') out.push_back(src.substr(i + 1, past - i - 2));
    i = past - 1;
  }
  return out;
}
// How many of them speak of an account to a person.
int accountLiterals(const std::string& src) {
  int n = 0;
  for (const std::string& l : literalsOf(src))
    for (const char* w : {"access key", "spending limit", "monthly limit", "usage limit", "is paused. Resume",
                          "for this account", "or this account", "Add one under AI", "Add it under AI", "list under AI", "key was refused", "No provider is configured",
                          "isn't configured"})
      if (l.find(w) != std::string::npos || !l.rfind(" under AI", 0)) {
        ++n;
        break;
      }
  return n;
}
int countOf(const std::string& src, const std::string& what) {
  int n = 0;
  for (size_t at = src.find(what); at != std::string::npos; at = src.find(what, at + what.size())) ++n;
  return n;
}
const char* const kHeadGate = "lib/harness/include/nimbus/harness/plain/head_gate.h";
const char* const kDevice = "src/agent/orchestrator_plain.cpp";
const char* const kJobs = "lib/harness/src/jobs.cpp";

// Where such a line is worded, and how many literals each has.
struct LineRow {
  const char* file;
  const char* signature;
  int literals;
  const char* guard;   // the choice of words in that body ("": it is made by its callers, the rows of kOutRows)
};
const LineRow kLineRows[] = {
    {kHeadGate, "inline std::string accountStopLine(AccountStop s, bool owner, const std::string& chat = std::string())", 2, "accountWords(owner, "},
    {kHeadGate, "inline std::string overBudgetLine(const std::string& provider)", 1, ""},
    {kHeadGate, "inline std::string pausedLine(const std::string& provider, uint8_t paused)", 2, ""},
    {kHeadGate, "inline std::string parkedShortLine(const std::string& provider, nimbus::orch::RefusalWords words)", 1, ""},
    {kHeadGate, "inline bool headHeld(const std::string& provider, const std::string& key, bool overBudget, uint32_t nowMs,", 1,
     ""},   // `why`: a log line and a routine's record, no chat's
    {kJobs, "static std::string spawnRefusal(FabricErr err, const std::string& provider, RateLimit window)", 1, ""},
    {kJobs, "void JobEngine::refuseKeyless(", 2, "deliverAccount(p.chatId, owner);"},
    {kJobs, "void JobEngine::refuseConnector(", 2, "deliverAccount(p.chatId, owner);"},
    {kJobs, "void JobEngine::refuseUnpricedModel(", 1, "deliverAccount(p.chatId, \"Couldn't start"},
    {kJobs, "bool JobEngine::routeSpawn(", 3, "deliverAccount(chatId, \"No provider is configured"},
    {kJobs, "void JobEngine::stopFrozenHelpers(", 1, "deliverAccount(t.chat, nimbus::orch::helpersStoppedText("},   // a log line's
};

// Every way such a line leaves: `call` stands `times` in the whole file, each time in the form the choice covers.
struct OutRow {
  const char* file;
  const char* call;
  int times;
};
const OutRow kOutRows[] = {
    {kHeadGate, "overBudgetLine(", 2},   // its definition, limitLine
    {kHeadGate, "accountWords(where.owner, overBudgetLine(provider), chat)", 1},
    {kHeadGate, "pausedLine(", 3},       // its definition, parkedLine, limitLine
    {kHeadGate, "accountWords(at.owner, pausedLine(provider, v.paused), at.chat)", 1},
    {kHeadGate, "accountWords(where.owner, pausedLine(provider, orch::kPauseProviderLimit), chat)", 1},
    {kHeadGate, "parkedShortLine(", 2},  // its definition, parkedLine
    {kHeadGate, "accountWords(at.owner, parkedShortLine(", 1},
    {kHeadGate, "parkedNotice(provider, label, key, kept)", 2},   // parkedLine, each only for the owner
    {kHeadGate, "if (at.owner && orch::providerPark().noticeDue(provider.c_str())) return parkedNotice(", 1},
    {kHeadGate, "if (!at.owner && !personWrote) return std::string();", 1},
    {kHeadGate, "accountWords(where.owner, line, chat)", 1},   // the line of a turn stopped between two rounds
    {kDevice, "accountStopLine(", 2},    // refusalFor in the chat's words; limitsInTurn, which the engine words
    {kDevice, "return plain::accountStopLine(stop, limitChatOf(chat).owner, chat);", 1},
    {kDevice, "overBudgetLine(", 1},     // limitsInTurn
    {kDevice, "refusalFor(", 3},         // its definition, answeredBeforeTurn, keptBinding
    {kDevice, "const std::string stop = refusalFor(stopFor(host), chatId);", 1},   // read once: the line is that stop's
    // A kept message's line is made only while it is still to be said (E2-SML2: making it logs the cause), by the one
    // caller that says it.
    {kDevice, "if (line && !keptTold(chatId)) *line = refusalFor(stop, chatId);", 1},
    {kDevice, "keptBinding(chatId, &line);\n  if (!b) return keptStalled(chatId, line.c_str());", 1},
    {kDevice, "keptBinding(chatId, nullptr);\n  return b && b->holdsMessage(w.src, w.m);", 1},
    {kDevice, "|| told || !limitChatOf(std::string(chatId.c_str())).owner) return;", 1},   // the text-mode line is his
    {kDevice, "pausedLine(", 0},
    {kDevice, "d.ownerChat = [](const std::string& chat) { return limitChatOf(chat).owner; };", 1},
    // The job engine's lines that name no account go out by deliver(): a connector that is the owner's, a result, this
    // run's limits (2), a full queue, a start that may have run, a start told (2), a job gone, lost or failed (3), a
    // silent one (2); and deliverAccount's own two. Any other line is deliverAccount's.
    {kJobs, " deliver(", 15},
    {kJobs, "deliverAccount(", 10},
};

// The picture request's errors: which state the owner's account.
struct ErrorRow {
  const char* text;
  bool account;
};
const ErrorRow kPictureErrors[] = {
    {"errOut = \"empty prompt\"", false},
    {"errOut = nimbus::orch::kSpendFrozenError", true},
    {"errOut = \"no OpenAI key\"", true},
    {"errOut = gate::words(\"openai\", gv)", true},
    {"errOut = \"out of memory\"", false},
    {"errOut = \"device busy\"", false},
    {"errOut = \"connect failed\"", false},
    {"errOut = \"HTTP \" + String(status)", true},
    {"errOut = \"no image data in response\"", false},
    {"errOut = (total >= kGenMaxBytes)", false},
};

std::string checkLineRow(const LineRow& r, const std::string& src) {
  const std::string body = functionBody(src, r.signature);
  if (body.empty()) return std::string(r.signature) + ": not found in " + r.file;
  if (accountLiterals(body) != r.literals)
    return std::string(r.signature) + ": " + std::to_string(accountLiterals(body)) + " literals about an account";
  return body.find(r.guard) == std::string::npos ? std::string(r.signature) + ": the choice of words is gone" : std::string();
}

}  // namespace

static void test_fix610_every_line_about_an_account_has_a_row() {
  for (const char* file : {kHeadGate, kDevice, kJobs}) {
    const std::string src = slurp(file);
    int rows = 0;
    for (const LineRow& r : kLineRows) {
      if (std::string(r.file) != file) continue;
      const std::string why = checkLineRow(r, src);
      TEST_ASSERT_TRUE_MESSAGE(why.empty(), why.c_str());
      rows += r.literals;
    }
    TEST_ASSERT_EQUAL_MESSAGE(rows, accountLiterals(src), (std::string("a line about an account with no row in ") + file).c_str());
  }
  for (const OutRow& r : kOutRows)
    TEST_ASSERT_EQUAL_MESSAGE(r.times, countOf(slurp(r.file), r.call), (std::string(r.file) + ": " + r.call).c_str());
}
// Counter-test: a line added beside the rows, or inside one, is seen.
static void test_fix610_a_new_line_about_an_account_fails_the_check() {
  const std::string line = "\n  say(\"Your usage limit is near.\");\n";
  for (const LineRow& r : kLineRows) {
    std::string src = slurp(r.file);
    const std::string body = functionBody(src, r.signature);
    src.insert(src.find(body) + 1, line);
    TEST_ASSERT_FALSE_MESSAGE(checkLineRow(r, src).empty(), r.signature);
  }
  TEST_ASSERT_EQUAL(accountLiterals(slurp(kDevice)) + 1, accountLiterals(slurp(kDevice) + line));
  TEST_ASSERT_EQUAL(0, accountLiterals("// your usage limit is near\n"));
}

// The mark is set where the error is made, on every one that states the account and on no other.
static void test_fix610_a_picture_error_about_the_account_is_marked_where_it_is_made() {
  const std::string body = functionBody(slurp("src/agent/adapters/image_gen.cpp"), "uint8_t* generateToBuffer(");
  int rows = 0;
  for (const ErrorRow& r : kPictureErrors) {
    const size_t at = body.find(r.text);
    TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos, r.text);
    const size_t from = body.find_last_of("{", at);
    const std::string before = body.substr(from, at - from);
    TEST_ASSERT_EQUAL_MESSAGE(r.account, before.find("account = ") != std::string::npos, r.text);
    ++rows;
  }
  TEST_ASSERT_EQUAL_MESSAGE(rows, countOf(body, "errOut = "), "an error with no row");
  const std::string tool = functionBody(slurp("src/agent/files_subsystem.cpp"), "nimbus::orch::ToolResult imageTool(");
  TEST_ASSERT_EQUAL(1, countOf(tool, "ToolResult::failAccount(\"no image provider - set an OpenAI key\")"));
  TEST_ASSERT_EQUAL(1, countOf(tool, "account ? nimbus::orch::ToolResult::failAccount(why) : nimbus::orch::ToolResult::fail(why)"));
}

// Lane E2-FIX610: where the device and the hosted daemon end a photo's copy at the provider (the steps themselves are
// driven in test_plain_conformance, photo_budget_tests_6.h and _7.h).
static void test_fix610_every_end_of_a_photo_copy_is_called() {
  struct Call {
    const char* file;
    const char* signature;
    const char* call;
  };
  const Call kCalls[] = {
      {kDevice, "bool clearChat(const String& chatId, String& why)", "dropPhotoCopies(ended);"},
      {kDevice, "int pollJobs()", "dropRemovedCopies();"},
      // E2-PHO3: and none is made for such a chat afterwards
      {kDevice, "void dropPhotoCopies(const std::string& key)", "if (s_chat && s_chat->config().chatKey == key) endWantedCopies();"},
      {kDevice, "void dropRemovedCopies()", "if (s_chat && noAccess(String(s_chat->config().chatId.c_str()))) endWantedCopies();"},
      {kDevice, "void endWantedCopies()", "s_chat->engine()->dropWantedCopies();"},
      {kDevice, "void photoCopyStep()", "if (host != c.provider.c_str() || (c.routed && store::orchModel(host) != c.model.c_str())) return endWantedCopies();"},
      // E2-PHO4: a copy kept through the Cumulo router is made and deleted there, whichever head the chat is on now
      {kDevice, "std::unique_ptr<providers::ProviderDeps> photoDeps()", "pd->routerBase = routerBase;\n  pd->routerKey = routerKey;"},
      {kDevice, "int uploadOne(void*, nimbus::orch::TurnImages& set, int& status)", "= photoDeps();"},
      {kDevice, "void photoDeleteStep()", "if (const auto pd = photoDeps()) (void)providers::uploadDeleteStep(*pd, (uint32_t)millis());"},
      {kDevice, "providers::PhotoIo photoIo(plain::Status& last)", "io.gone = gonePhoto"},
      {kDevice, "bool gonePhoto(void*, const std::string& ref)", "plain::photoFileGone(memory::dataFs().mountpoint(), hash)"},
      {kDevice, "bool gonePhoto(void*, const std::string& ref)", "return gone && txdev::cardUsable();"},
      // E2-PHO2: a turn and the boot that resumes one name their photos by id (the rig's Battery::aroundBoot does the same)
      {kDevice, "bool turnFor(plain::ChatBinding& b, const String& chatId, const plain::ChatMessage& msg,", "const PhotoIdsTurn ids(b.config());"},
      {kDevice, "plain::ChatBinding* chatFor(", "const PhotoIdsTurn ids(b->config(), noticeNow() != 0);"},
      {kDevice, "~PhotoIdsTurn()", "dropCarried();"},   // and free what they read from the card, however the turn began
      {"src/agent/telegram.cpp", "static void takeAccess()", "agent::orchestrator::noteAccessChanged();"},
      {"src/agent/telegram.cpp", "void pollTask(void*)", "takeAccess();"},
      {"src/agent/orchestrator_common.cpp", "bool tenantSetRole(", "accessChanged();"},
      {"src/agent/orchestrator_common.cpp", "bool tenantRemove(", "accessChanged();"},
      {"nimbusd/src/engine2_host.h", "std::string clearCommand(const std::string& args)", "endCopiesOf(read, now);"},
  };
  for (const Call& c : kCalls) {
    const std::string body = functionBody(slurp(c.file), c.signature);
    TEST_ASSERT_FALSE_MESSAGE(body.empty(), c.signature);
    TEST_ASSERT_TRUE_MESSAGE(body.find(c.call) != std::string::npos, (std::string(c.signature) + ": " + c.call).c_str());
  }
}

// Lane E2-FIX612: with the ids off (a turn resumed after a restart runs outside turnFor) a photo with no inline place
// (PhotoBytes::inlineOk false) is its line before any card read, and the web pages' asks free the copies they had read.
static void test_fix612_no_photo_is_read_that_has_no_place() {
  const std::string src = slurp(kDevice);
  const std::string hook = functionBody(src, "plain::Status photoFor(const std::string& ref, plain::PhotoBytes& out)");
  const size_t ids = hook.find("if (s_ids.on()) return photoByForm(ref, out);");
  const size_t none = hook.find("if (!inlineOk) return plain::Status::fail(nimbus::orch::tx::Err::Busy, ");
  const size_t read = hook.find("return carriedPhoto(ref, out);");
  TEST_ASSERT_TRUE_MESSAGE(ids != std::string::npos && none != std::string::npos && read != std::string::npos, "a step of photoFor is gone");
  TEST_ASSERT_TRUE_MESSAGE(ids < none && none < read, "the card is read before the place is asked");
  TEST_ASSERT_EQUAL_MESSAGE(1, countOf(hook, "carriedPhoto("), "another way to the card");
  const std::string asks = functionBody(src, "void serveWebAsks()");
  const size_t answered = asks.find("plain::surface::askBox().answer(q.id, std::move(body));"), dropped = asks.find("dropCarried();");
  TEST_ASSERT_TRUE_MESSAGE(answered != std::string::npos && dropped != std::string::npos && dropped > answered,
                           "a page's ask keeps the photos it read");
}

// Lane E2-PHO3: a photo's copy is made in the poll task's staged-work slot: between turns, never while a message waits (a
// local one, or a Telegram page held for more of it), after a deletion that is due; what the step read is freed. The step
// itself is driven in test_plain_conformance (photo_form_tests.h).
static void test_pho3_a_copy_is_made_only_when_nobody_waits() {
  struct Pin {
    const char* file;
    const char* signature;
    const char* first;    // `first` stands before `then` ("": alone)
    const char* then;
  };
  const Pin kPins[] = {
      {kDevice, "bool photoCopyDue()", "e->photoCopyDue()", "!telegram::messageWaiting()"},
      {kDevice, "bool photoCopyDue()", "!s_inTurn.load(", ""},
      {kDevice, "void photoCopyStep()", "if (!photoCopyDue()) return;", "photoCopyStep(photoIo(st))"},
      {kDevice, "void photoCopyStep()", "photoCopyStep(photoIo(st))", "dropCarried();"},
      {"src/agent/telegram.cpp", "bool messageWaiting()", "localTurnWaiting()", "g_receiver.holding()"},
      // Lane E2-LAT2: a message sent on Telegram during the turn is known only once Telegram was asked after it.
      {"src/agent/telegram.cpp", "bool messageWaiting()", "g_token.length() > 0, s_afterTurn", ""},
      {"src/agent/telegram.cpp", "static void fetchOnePage(", "s_afterTurn.asked();", "askPoll(req,"},
      // Lane E2-LAT3: the archive's copies and downloads wait for the same thing, and then have Telegram asked between two.
      {"src/agent/telegram.cpp", "void pollTask(void*)", "[] { return idleWaitEnds() || messageWaiting(); }", ""},
      {"src/agent/telegram.cpp", "void pollTask(void*)", "if (haveToken && s_archiveOwes", "drainAndDispatch("},
      {"src/agent/telegram.cpp", "void pollTask(void*)", "plan = s_afterTurn.plan(plan);", "drainAndDispatch("},
      {"src/agent/telegram.cpp", "void pollTask(void*)", "agent::tgarchive::tick(", "idlePause(askNow() ? 0 :"},
      {kDevice, "bool turnFor(", "const store::TurnFigures figures;", "telegram::turnEnded();"},
      {"src/main.cpp", "static bool stagedWorkPending()", "agent::orchestrator::photoCopyDue()", ""},
      {"src/main.cpp", "static void stagedWorkRun()", "if (!agent::vision::idleDue()) return agent::orchestrator::photoCopyStep();",
       "agent::vision::idleStep();"},
      {"nimbusd/src/engine2_host.h", "bool idle(bool ownerWaiting)", "if (tendUploads()) return true;", "if (!ownerWaiting && copyPhoto()) return true;"},
  };
  for (const Pin& p : kPins) {
    const std::string body = functionBody(slurp(p.file), p.signature);
    const size_t a = body.find(p.first), b = body.find(p.then);
    TEST_ASSERT_TRUE_MESSAGE(a != std::string::npos && (!p.then[0] || (b != std::string::npos && a < b)),
                             (std::string(p.signature) + ": " + p.first).c_str());
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_pho3_a_copy_is_made_only_when_nobody_waits);
  RUN_TEST(test_the_retired_dream_seam_has_no_caller);
  RUN_TEST(test_the_daily_cap_is_in_the_gates_one_decision);
  RUN_TEST(test_a_daily_cap_refuses_every_seam_until_midnight);
  RUN_TEST(test_every_paid_seam_consults_the_gate);
  RUN_TEST(test_removing_a_consult_fails_the_checker);
  RUN_TEST(test_the_table_covers_every_seam_kind);
  RUN_TEST(test_provider_files_dial_only_through_the_gated_wire);
  RUN_TEST(test_every_gated_seam_is_metered);
  RUN_TEST(test_every_seam_kind_has_a_meter_and_removing_one_fails);
  RUN_TEST(test_fix610_every_line_about_an_account_has_a_row);
  RUN_TEST(test_fix610_a_new_line_about_an_account_fails_the_check);
  RUN_TEST(test_fix610_a_picture_error_about_the_account_is_marked_where_it_is_made);
  RUN_TEST(test_fix610_every_end_of_a_photo_copy_is_called);
  RUN_TEST(test_fix612_no_photo_is_read_that_has_no_place);
  return UNITY_END();
}
