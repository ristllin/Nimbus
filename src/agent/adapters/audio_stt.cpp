#include "audio_stt.h"

#include <LittleFS.h>

#include <memory>
#include <string>

#include "nimbus/audio_req.h"   // core::parseTranscription (shared, host-tested parse)
#include "nimbus/orch/billing_refusal.h" // isBillingRefusal: a credit or a limit, by status and code
#include "nimbus/orch/voice_route.h"   // voiceActiveProvider / voiceRouteFor / voiceRefusalStatus
#include "nimbus/orch/seam_meter.h"    // meterTranscription - its spend (lane DEF)
#include "nimbus/voice_flow.h"         // SttResult + the hold-to-talk error taxonomy (CUM-456)
#include "http_multipart.h"
#include "../item_bytes.h"
#include "../agent_config.h"           // CUMULO_HOST_DEFAULT
#include "../provider_gate.h"          // the one per-provider park (L19-8)
#include "../store.h"
#include "../../sys/agent_log.h"
#include "../../sys/heap_watch.h"   // activity tag: speech-to-text
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "../ability_device.h"   // whose key, over which wire, for which model (lane E2-ABL1)
#endif

// STT diagnostics: log the full transcription path (provider, file size, HTTP
// outcome, raw response, parsed text) through alogf so a silent "Didn't catch that"
// is root-causable over HTTP (GET /api/log) without opening serial (which drops WiFi).
#define STTDIAG(...) ::agent::alogf("[stt] " __VA_ARGS__)

namespace agent {
namespace stt {

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
// Strip scheme + any path from a stored base, leaving a bare host for connect().
// (A stored cumuloBase may be a full URL; same shape as embeddings::bareEmbedHost.)
static String bareHost(String h) {
  int s = h.indexOf("://");
  if (s >= 0) h = h.substring(s + 3);
  int slash = h.indexOf('/');
  if (slash >= 0) h = h.substring(0, slash);
  return h;
}
#endif

// Resolve the EFFECTIVE STT provider to its host / path / transcription model / key.
// openai + mistral (Voxtral) hit the provider's own /v1/audio/transcriptions; a
// Cumulo-only device (no BYOK key, a cumulo key) routes through the router at
// /router/openai/v1/audio/transcriptions with the single router key, mirroring the
// embeddings viaCumuloRouter pattern (CUM-302). All three POST multipart and return
// {"text":...}, so only host/path/model/key differ.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
struct SttProvider { String host; std::string path, model; String key; std::string slug;
                     nimbus::orch::AbilityRoute row; };   // of the ability table: what the call counts
static const char* cs(const std::string& s) { return s.c_str(); }
#else
struct SttProvider { String host; const char* path; const char* model; String key; std::string slug; };
static const char* cs(const char* s) { return s; }
#endif

#ifdef NIMBUS_TEST
// Bench seam (CUM-456, test image only): a RAM-only PLACEHOLDER key so the
// hold-to-talk release path can be driven on a keyless bench board. It is never
// persisted and is not a credential - a provider answers it with HTTP 401, which
// is itself a real leg (the STT HTTP error line). A real stored key always wins.
static bool s_placeholderKey = false;
void setPlaceholderKey(bool on) { s_placeholderKey = on; }
#endif

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
static SttProvider rowOf(const nimbus::orch::AbilityRoute& r) {
  const ability::Door door = ability::doorOf(r.who);
  return SttProvider{door.host, nimbus::orch::routedPath(r), r.model, door.key, nimbus::orch::whoSlug(r.who), r};
}

static bool placeholderSet() {
#ifdef NIMBUS_TEST
  return s_placeholderKey;
#else
  return false;
#endif
}

// What the table is asked with. Bench only: the placeholder key counts as an OpenAI key where no key can listen.
static nimbus::orch::AbilityView sttView() {
  using namespace nimbus::orch;
  AbilityView v = ability::view(PaidSeam::Stt);
  if (!placeholderSet() || abilityRoute(Ability::VoiceIn, v).known) return v;
  v.keyed = v.open = whoBit(Who::OpenAI);
  return v;
}

// Nobody listens now, and it is no pause: the owner turned it off, no key can, or Cumulo does not offer it to this one.
static bool notThere(nimbus::orch::AbilityState s) {
  using nimbus::orch::AbilityState;
  return s == AbilityState::Off || s == AbilityState::NoKey || s == AbilityState::NotOffered;
}

static nimbus::orch::AbilityState stateNow() { return nimbus::orch::abilityState(nimbus::orch::Ability::VoiceIn, sttView()); }

// The mic gate keys off this. A provider that is only paused stays available: the refusal then says why.
bool available() { return !notThere(stateNow()); }

static std::string pausedLine() { return nimbus::orch::voiceRefusalStatus("funding_cap_reached"); }   // V09

// The microphone's line while nothing is sent: turned off, closed by Cumulo for now, or not set up.
static std::string closedLine(nimbus::orch::AbilityState s) {
  using nimbus::orch::AbilityState;
  if (s == AbilityState::Paused) return pausedLine();
  return nimbus::voice::blockedLine(s == AbilityState::Off ? nimbus::voice::Block::Off : nimbus::voice::Block::NoKey);
}
std::string closedLine() { return closedLine(stateNow()); }
#else
static SttProvider resolve() {
  const std::string eff = nimbus::orch::voiceActiveProvider(
      std::string(store::sttProvider().c_str()), store::hasOpenaiKey(),
      store::hasMistralKey(), store::hasCumuloKey());
  const nimbus::orch::VoiceRouteInfo r =
      nimbus::orch::voiceRouteFor(eff, nimbus::orch::VoiceKind::Stt);
  SttProvider p{String(), r.path, r.model, String(), eff};
  if (r.viaCumuloRouter) {
    String base = store::cumuloBase(); if (!base.length()) base = CUMULO_HOST_DEFAULT;
    p.host = bareHost(base);
    p.key = store::cumuloKey();
  } else if (eff == "openai") {
    p.host = "api.openai.com"; p.key = store::openaiKey();
  } else {  // mistral
    p.host = "api.mistral.ai"; p.key = store::mistralKey();
  }
#ifdef NIMBUS_TEST
  if (s_placeholderKey && p.key.length() == 0) p.key = "placeholder-not-a-key";
#endif
  return p;
}

bool available() {
  // The mic gate keys off this: a cumulo-keyed device resolves to the router and is
  // available, so "Voice needs a speech-to-text key" does not fire (CUM-376).
  return resolve().key.length() > 0;
}
#endif

// The 44-byte canonical RIFF/WAVE header for 16-bit mono PCM. Streamed INLINE as
// the multipart filePrefix (transcribePcm) - the old pcmToWav wrote a second full
// copy of the recording to LittleFS just to prepend these bytes, which halved the
// recordable length (the partition pays twice per capture).
static void wavHeader(uint8_t h[44], uint32_t dataBytes, uint32_t sampleRate) {
  auto p32 = [&](int off, uint32_t v) {
    h[off] = (uint8_t)v; h[off + 1] = (uint8_t)(v >> 8);
    h[off + 2] = (uint8_t)(v >> 16); h[off + 3] = (uint8_t)(v >> 24);
  };
  auto p16 = [&](int off, uint16_t v) { h[off] = (uint8_t)v; h[off + 1] = (uint8_t)(v >> 8); };
  memcpy(h, "RIFF", 4); p32(4, 36 + dataBytes); memcpy(h + 8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4); p32(16, 16); p16(20, 1); p16(22, 1);   // PCM, mono
  p32(24, sampleRate); p32(28, sampleRate * 2); p16(32, 2); p16(34, 16);
  memcpy(h + 36, "data", 4); p32(40, dataBytes);
}

// L19-8: a provider the one park closed (out of credit or a refused key learned on
// any seam, or paused) gets no upload; the mic line says why.
static bool closedByPark(const SttProvider& prov, nimbus::voice::SttResult& out) {
  const nimbus::orch::ParkVerdict gv = gate::check(prov.slug.c_str(), nimbus::orch::PaidSeam::Stt, prov.key);
  if (gv.open) return false;
  out.kind = nimbus::voice::SttResult::Kind::Refused;
  out.refusal = nimbus::orch::parkShortWords(prov.slug.c_str(), gv);
  return true;
}

// The upload's answer, for the park: a billing or key refusal closes the provider for
// every seam; a success ends an episode.
static void noteToPark(const SttProvider& prov, bool ok, const String& err, const String& resp) {
  if (!ok && nimbus::voice::sttSentNothing(std::string(err.c_str()))) {   // a re-check it got stays due
    gate::handBack(prov.slug.c_str());
    return;
  }
  int st = 0;
  if (!ok) nimbus::voice::sttKindForError(std::string(err.c_str()), &st);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // A model or a path that is not there says nothing about the key: the next row of the table is still to be asked.
  if (!ok && nimbus::orch::nextAttempt(st, nimbus::orch::refusalCode(resp.c_str()))) {
    gate::handBack(prov.slug.c_str());
    return;
  }
#endif
  gate::noteAnswer(prov.slug.c_str(), nimbus::orch::PaidSeam::Stt, prov.key, ok ? 200 : st, resp.c_str());
}

// Lane QW4 (CUM-776): the audio went out and no status line came back ("HTTP 0"): the
// provider may have transcribed and billed it, so the audio's length counts.
static void meterIfUnanswered(const SttProvider& prov, const String& err, uint32_t audioMs) {
  if (err != String(nimbus::voice::kErrHttpPrefix) + "0") return;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  nimbus::orch::meterTranscription(prov.row, "", audioMs);
#else
  nimbus::orch::meterTranscription(prov.slug.c_str(), cs(prov.model), "", audioMs);
#endif
}

// Shared transcription core: multipart POST (optionally with inline prefix bytes
// ahead of the on-disk file) -> parse {"text":...}. Returns a structured result so
// the mic path can tell the owner WHICH thing failed (CUM-456): no network, a
// provider HTTP error, a named router refusal, an unreadable reply, a busy device,
// or no audio - and only an Ok with empty text is "Didn't catch that".
// connectBudgetMs: 0 = the historical connect; the hold-to-talk path bounds it.
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
static nimbus::voice::SttResult transcribeCommon(const ItemBytes& audio, const char* fname,
                                                 const char* mime, const uint8_t* prefix,
                                                 size_t prefixLen, uint32_t connectBudgetMs) {
  using Kind = nimbus::voice::SttResult::Kind;
  nimbus::heapwatch::Scope transcribing(nimbus::heapwatch::kStt);
  nimbus::voice::SttResult out;
  if (!audio.data && (!audio.path || !audio.path[0])) { out.kind = Kind::NoAudio; return out; }
  SttProvider prov = resolve();
  out.provider = prov.slug;
  if (prov.key.length() == 0) {
    alogf("stt: no key for provider %s", store::sttProvider().c_str());
    out.kind = Kind::Refused;
    out.refusal = nimbus::voice::blockedLine(nimbus::voice::Block::NoKey);
    return out;
  }

  if (closedByPark(prov, out)) return out;

  const size_t fsz = ItemReader(audio).size();
  STTDIAG("host=%s path=%s model=%s file=%s size=%u (+%u prefix) mime=%s",
          prov.host.c_str(), prov.path, prov.model, fname,
          (unsigned)fsz, (unsigned)prefixLen, mime ? mime : "");

  std::vector<httpmp::Field> fields = { {"model", prov.model} };  // Voxtral rejects response_format; text is default
  String resp, err;
  httpmp::Options opt;   // memory or LittleFS, no SD lock
  opt.fileData = audio.data;
  opt.fileLen = audio.len;
  opt.filePrefix = prefix;
  opt.filePrefixLen = prefixLen;
  opt.connectBudgetMs = connectBudgetMs;
  bool ok = httpmp::post(prov.host.c_str(), 443, prov.path,
                         prov.key, fields, "file", fname,
                         mime && mime[0] ? mime : "audio/ogg", audio.path, resp, err, opt);
  STTDIAG("http ok=%d err='%s' respLen=%u resp='%.160s'",
          ok ? 1 : 0, err.c_str(), (unsigned)resp.length(), resp.c_str());
  noteToPark(prov, ok, err, resp);
  if (!ok) {
    meterIfUnanswered(prov, err, nimbus::orch::audioMsEstimate(fsz, prefix != nullptr));
    // A router refusal is JSON {error:<code>} with 4xx (funding_cap_reached,
    // rate_limited, audio_duration_unknown, unsupported_media_type - the CUM-376
    // route contract). Only THOSE are reworded as a refusal line; any other body
    // (a provider's own error, e.g. a rejected key) is reported as its HTTP status
    // so the owner sees what actually failed.
    bool jok = false;
    const std::string code = core::parseErrorCode(resp.c_str(), &jok);
    if (jok && nimbus::orch::voiceRefusalKnown(code)) {
      out.kind = Kind::Refused;
      out.refusal = nimbus::orch::voiceRefusalStatus(code);
    } else {
      out.kind = nimbus::voice::sttKindForError(std::string(err.c_str()), &out.http);
    }
    alogf("stt: transcribe failed (%s): %s -> %s", prov.slug.c_str(), err.c_str(),
          nimbus::voice::sentence(nimbus::voice::lineFor(nimbus::voice::classify(out), out)).c_str());
    return out;
  }
  // Lane DEF: an answered transcription is billed: the provider's reported usage, else
  // the audio's length (exact for the mic's PCM, conservative for a compressed note) at
  // the model's per-minute price, counts toward the monthly spend ceiling.
  nimbus::orch::meterTranscription(prov.slug.c_str(), prov.model, resp.c_str(),
                                   nimbus::orch::audioMsEstimate(fsz, prefix != nullptr));

  // Response: {"text":"..."}. Parse via the shared, host-tested core parser (same
  // code path the regression test exercises). It uses a real JSON decoder so ALL
  // escapes decode correctly - the hand-rolled scanner mangled \uXXXX (accents/emoji
  // -> "u00e9"). jsonOk=false means the body didn't parse - usually a TRUNCATED
  // response, which is exactly what the old 2048-byte read cap produced.
  bool jsonOk = false;
  std::string t = core::parseTranscription(resp.c_str(), &jsonOk);
  if (!jsonOk) {
    alogf("stt: bad JSON (%.80s)", resp.c_str());
    STTDIAG("bad JSON -> unreadable reply");
    out.kind = Kind::BadReply;
    return out;
  }
  out.kind = Kind::Ok;
  out.text = t;
  STTDIAG("parsed textLen=%u text='%.80s'", (unsigned)t.size(), t.c_str());
  return out;
}
#else
// What is sent: the same for every row of the table.
struct Take {
  const ItemBytes& audio;
  size_t bytes;
  const char *fname, *mime;
  const uint8_t* prefix;
  size_t prefixLen;
  uint32_t connectBudgetMs;
};

__attribute__((noinline)) static size_t sizeOf(const ItemBytes& audio) { return ItemReader(audio).size(); }

// One upload in three parts, each with a frame of its own. Hold to talk runs on the main loop's task (8 KB): only what
// upload() needs may lie under its open connection.
// Before it: a fresh result. False: nothing is sent, and `out` says why.
__attribute__((noinline)) static bool maySend(const SttProvider& prov, const Take& t, nimbus::voice::SttResult& out) {
  out = nimbus::voice::SttResult();
  out.provider = prov.slug;
  if (!prov.key.length()) {
    alogf("stt: no key for provider %s", prov.slug.c_str());
    out.kind = nimbus::voice::SttResult::Kind::Refused;
    out.refusal = nimbus::voice::blockedLine(nimbus::voice::Block::NoKey);
    return false;
  }
  if (closedByPark(prov, out)) return false;
  STTDIAG("host=%s path=%s model=%s file=%s size=%u (+%u prefix) mime=%s", prov.host.c_str(), prov.path.c_str(),
          prov.model.c_str(), t.fname, (unsigned)t.bytes, (unsigned)t.prefixLen, t.mime ? t.mime : "");
  return true;
}

__attribute__((noinline)) static bool upload(const SttProvider& prov, const Take& t, String& resp, String& err) {
  std::vector<httpmp::Field> fields = {{"model", prov.model.c_str()}};  // Voxtral rejects response_format; text is default
  httpmp::Options opt;   // memory or LittleFS, no SD lock
  opt.fileData = t.audio.data;
  opt.fileLen = t.audio.len;
  opt.filePrefix = t.prefix;
  opt.filePrefixLen = t.prefixLen;
  opt.connectBudgetMs = t.connectBudgetMs;
  return httpmp::post(prov.host.c_str(), 443, prov.path.c_str(), prov.key, fields, "file", t.fname,
                      t.mime && t.mime[0] ? t.mime : "audio/ogg", t.audio.path, resp, err, opt);
}

// {"text":"..."} by the shared, host-tested parser. A body that does not parse is usually a cut one.
static void readText(const String& resp, nimbus::voice::SttResult& out) {
  bool jsonOk = false;
  const std::string text = core::parseTranscription(resp.c_str(), &jsonOk);
  if (!jsonOk) {
    alogf("stt: bad JSON (%.80s)", resp.c_str());
    STTDIAG("bad JSON -> unreadable reply");
    out.kind = nimbus::voice::SttResult::Kind::BadReply;
    return;
  }
  out.kind = nimbus::voice::SttResult::Kind::Ok;
  out.text = text;
  STTDIAG("parsed textLen=%u text='%.80s'", (unsigned)text.size(), text.c_str());
}

// A refusal, in the microphone's words. Only the router's own codes (funding_cap_reached, rate_limited,
// audio_duration_unknown, unsupported_media_type: the CUM-376 route contract) become a refusal line; any other body (a
// provider's own error, e.g. a rejected key) is told as its HTTP status, so the owner sees what failed. A model that is
// not there any more says nothing about the key: unavailable for now.
static void readRefusal(const String& resp, const String& err, const nimbus::orch::Tried& tried, nimbus::voice::SttResult& out) {
  bool jok = false;
  const std::string code = core::parseErrorCode(resp.c_str(), &jok);
  if (nimbus::orch::nextAttempt(tried.status, tried.code)) {
    out.kind = nimbus::voice::SttResult::Kind::Refused;
    out.refusal = pausedLine();
  } else if (jok && nimbus::orch::voiceRefusalKnown(code)) {
    out.kind = nimbus::voice::SttResult::Kind::Refused;
    out.refusal = nimbus::orch::voiceRefusalStatus(code);
  } else {
    out.kind = nimbus::voice::sttKindForError(std::string(err.c_str()), &out.http);
  }
  alogf("stt: transcribe failed (%s): %s -> %s", out.provider.c_str(), err.c_str(),
        nimbus::voice::sentence(nimbus::voice::lineFor(nimbus::voice::classify(out), out)).c_str());
}

// After it: the park is told, the spend counted, the answer read. `tried.ok`: a 200 came.
__attribute__((noinline)) static void settle(const SttProvider& prov, const Take& t, const String& resp, const String& err,
                                             nimbus::orch::Tried& tried, nimbus::voice::SttResult& out) {
  STTDIAG("http ok=%d err='%s' respLen=%u resp='%.160s'", tried.ok ? 1 : 0, err.c_str(), (unsigned)resp.length(),
          resp.c_str());
  noteToPark(prov, tried.ok, err, resp);
  // Lane DEF: an answered transcription is billed: the provider's reported usage, else the audio's length (exact for the
  // mic's PCM, conservative for a compressed note) at the model's per-minute price.
  const uint32_t audioMs = nimbus::orch::audioMsEstimate(t.bytes, t.prefix != nullptr);
  if (tried.ok) {
    nimbus::orch::meterTranscription(prov.row, resp.c_str(), audioMs);
    return readText(resp, out);
  }
  nimbus::voice::sttKindForError(std::string(err.c_str()), &tried.status);
  tried.code = nimbus::orch::refusalCode(resp.c_str());
  out.noCredit = nimbus::orch::isBillingRefusal(tried.status, tried.code);   // by its code, never by its words
  meterIfUnanswered(prov, err, audioMs);
  readRefusal(resp, err, tried, out);
}

// One row of the table, and how it went, for the walk over the rows (a refusal's status and code).
static nimbus::orch::Tried transcribeOver(const nimbus::orch::AbilityRoute& r, const Take& t,
                                          nimbus::voice::SttResult& out) {
  const std::unique_ptr<SttProvider> prov(new SttProvider(rowOf(r)));
  if (!prov->key.length() && placeholderSet()) prov->key = "placeholder-not-a-key";
  nimbus::orch::Tried tried;
  if (!maySend(*prov, t, out)) return tried;
  String resp, err;
  tried.ok = upload(*prov, t, resp, err);
  settle(*prov, t, resp, err, tried, out);
  return tried;
}

// Nothing is sent while nobody listens, and `out` says why. A known row whose key is parked says so itself (maySend).
__attribute__((noinline)) static bool nobodyListens(const nimbus::orch::AbilityView& v, nimbus::voice::SttResult& out) {
  using nimbus::orch::Ability;
  const nimbus::orch::AbilityState s = nimbus::orch::abilityState(Ability::VoiceIn, v);
  if (!notThere(s) && nimbus::orch::abilityRoute(Ability::VoiceIn, v).known) return false;
  alogf("stt: not sent, nobody listens now (state %u)", (unsigned)s);
  out.kind = nimbus::voice::SttResult::Kind::Refused;
  out.provider = store::sttProvider().c_str();
  out.refusal = closedLine(s);
  return true;
}

// Row after row of the table: the next one only when a provider says the model or the path is not there. The payer never
// changes.
static nimbus::voice::SttResult transcribeCommon(const ItemBytes& audio, const char* fname, const char* mime,
                                                 const uint8_t* prefix, size_t prefixLen, uint32_t connectBudgetMs) {
  using namespace nimbus::orch;
  nimbus::heapwatch::Scope transcribing(nimbus::heapwatch::kStt);
  nimbus::voice::SttResult out;
  const std::unique_ptr<const AbilityView> v(new AbilityView(sttView()));
  if (nobodyListens(*v, out)) return out;
  if (!audio.data && (!audio.path || !audio.path[0])) {
    out.kind = nimbus::voice::SttResult::Kind::NoAudio;
    return out;
  }
  const Take take{audio, sizeOf(audio), fname, mime, prefix, prefixLen, connectBudgetMs};
  if (eachRoute(Ability::VoiceIn, *v, [&take, &out](const AbilityRoute& r) { return transcribeOver(r, take, out); }))
    ability::routeRefused(Ability::VoiceIn);
  return out;
}
#endif

nimbus::voice::SttResult transcribe(const ItemBytes& audio, const char* mime) {
  // Filename extension from the mime so the provider picks the right decoder.
  const char* fname = "audio.ogg";
  if (mime && strstr(mime, "wav"))  fname = "audio.wav";
  else if (mime && strstr(mime, "mp3")) fname = "audio.mp3";
  else if (mime && strstr(mime, "mpeg")) fname = "audio.mp3";
  return transcribeCommon(audio, fname, mime, nullptr, 0, 0);
}

nimbus::voice::SttResult transcribePcmResult(const char* pcmPath, uint32_t sampleRate,
                                             uint32_t connectBudgetMs) {
  size_t dataBytes = 0;
  { File f = LittleFS.open(pcmPath, FILE_READ); if (f) { dataBytes = f.size(); f.close(); } }
  if (dataBytes == 0) {
    alog("stt: pcm empty/open fail");
    nimbus::voice::SttResult none;
    none.kind = nimbus::voice::SttResult::Kind::NoAudio;
    return none;
  }
  uint8_t hdr[44];
  wavHeader(hdr, (uint32_t)dataBytes, sampleRate);
  return transcribeCommon(pcmPath, "audio.wav", "audio/wav", hdr, sizeof(hdr), connectBudgetMs);
}

String transcribePcm(const char* pcmPath, uint32_t sampleRate) {
  return String(transcribePcmResult(pcmPath, sampleRate, 0).text.c_str());
}

}  // namespace stt
}  // namespace agent
