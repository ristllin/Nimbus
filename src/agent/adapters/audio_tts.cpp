#include "audio_tts.h"
#include "nimbus/json_strict.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <WiFiClientSecure.h>

#ifdef ARDUINO
#include "../../sys/net_util.h"      // tlsClose (on the host: device_fakes/WiFiClientSecure.h)
#endif
#include "../../sys/tls_arbiter.h"   // single-TLS arena
#include "../agent_config.h"         // CUMULO_HOST_DEFAULT
#include "../provider_gate.h"        // the one per-provider park (L19-8)
#include "../store.h"
#include "../../sys/agent_log.h"
#include "b64_stream.h"              // shared base64 socket->file stream decoder
#include "nimbus/tts_catalog.h"     // core::speakerTtsFormat (host-tested playback format)
#include "nimbus/orch/voice_route.h" // voiceActiveProvider / voiceRouteFor (host-tested routing)
#include "nimbus/orch/seam_meter.h"  // meterSpeech - its spend (lane DEF)
#include "nimbus/audio_req.h"       // core::parseErrorCode (host-tested refusal parse)
#include "nimbus/orch/provider_error.h"  // providerErrLine - the one error-line shape (CUM-620)
#include "nimbus/orch/clip_probe.h"      // the raw body's own framing: a cut stream ends mid-frame
#include "nimbus/orch/voice_notes.h"     // ttsDeadlineMs - the read window sized to the text
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include <functional>
#include <memory>

#include "../ability_device.h"           // whose key, over which wire, for which model (lane E2-ABL1)
#include "nimbus/orch/chat_speech.h"     // a text read aloud over OpenAI's chat address (lane E2-VOX651)
#include "nimbus/orch/router_refusals.h" // routerTimedOut
#endif

#include <strings.h>                     // strncasecmp (Content-Length)

namespace agent {
namespace tts {

namespace {
#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
// Strip scheme + any path from a stored base, leaving a bare host for connect().
// (A stored cumuloBase may be a full URL; same shape as embeddings::bareEmbedHost.)
String bareHost(String h) {
  int s = h.indexOf("://");
  if (s >= 0) h = h.substring(s + 3);
  int slash = h.indexOf('/');
  if (slash >= 0) h = h.substring(0, slash);
  return h;
}
#endif

// Resolve the EFFECTIVE TTS provider to host / path / model / key / voice. openai +
// mistral (Voxtral) hit the provider's own /v1/audio/speech; a Cumulo-only device
// (no BYOK key, a cumulo key) routes through the router at
// /router/openai/v1/audio/speech with the single router key (mirrors the embeddings
// viaCumuloRouter pattern, CUM-302). `inJson` is the WIRE shape: a direct Mistral
// call emits base64 MP3 and ignores response_format; openai AND cumulo (openai
// upstream) are raw-binary + response_format-honoring, so cumulo has inJson=false.
// Engine 2 reaches OpenAI with an own key over the chat address: base64 MP3 too.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
struct TtsProvider { bool inJson; String host; std::string path, model; String key; String voice; std::string slug;
                     nimbus::orch::AbilityRoute row; };   // of the ability table: what the call counts
const char* cs(const std::string& s) { return s.c_str(); }

nimbus::orch::AbilityRoute ttsRoute() {
  return nimbus::orch::abilityRoute(nimbus::orch::Ability::VoiceOut, ability::view(nimbus::orch::PaidSeam::Tts));
}
bool overChat(const TtsProvider& p) { return p.row.wire == nimbus::orch::AbilityWire::OpenAiChatSpeech; }
const char* wireName(const TtsProvider& p) { return p.inJson && !overChat(p) ? "mistral" : "openai"; }

TtsProvider rowOf(const nimbus::orch::AbilityRoute& r, const char* voice) {
  TtsProvider p{};
  const ability::Door door = ability::doorOf(r.who);
  p.inJson = nimbus::orch::mp3InJson(r);
  p.host = door.host;
  p.key = door.key;
  p.path = nimbus::orch::routedPath(r);
  p.model = r.model;
  p.voice = nimbus::orch::voiceName(r, voice ? voice : "", store::ttsVoice().c_str(), store::ttsProvider().c_str()).c_str();
  p.slug = nimbus::orch::whoSlug(r.who);
  p.row = r;
  return p;
}
#else
struct TtsProvider { bool inJson; String host; const char* path; const char* model; String key; String voice;
                     std::string slug; };   // the provider the park knows it by
TtsProvider resolve(const char* voice) {
  const String cfg = store::ttsProvider();
  const String eff = activeProvider();
  const nimbus::orch::VoiceRouteInfo r =
      nimbus::orch::voiceRouteFor(std::string(eff.c_str()), nimbus::orch::VoiceKind::Tts);
  // Voice precedence: explicit arg > stored voice (ONLY when the effective provider
  // IS the configured one) > route default. A stored voice slug is provider-specific
  // (a Mistral slug 400s on OpenAI, and vice versa), so on any key-driven fallback to
  // a different provider we drop it and use that route's default voice.
  const bool storedApplies = (eff == cfg);
  const String stored = storedApplies ? store::ttsVoice() : String();
  auto pick = [&](const char* dflt) -> String {
    if (voice && voice[0]) return String(voice);
    return stored.length() ? stored : String(dflt);
  };
  TtsProvider p;
  p.inJson = r.mistralShape;
  p.path = r.path;
  p.model = r.model;
  p.voice = pick(r.voiceDefault);
  if (r.viaCumuloRouter) {
    String base = store::cumuloBase(); if (!base.length()) base = CUMULO_HOST_DEFAULT;
    p.host = bareHost(base);
    p.key = store::cumuloKey();
    p.slug = "cumulo";
  } else if (eff == "openai") {
    p.host = "api.openai.com"; p.key = store::openaiKey();
    p.slug = "openai";
  } else {  // mistral
    p.host = "api.mistral.ai"; p.key = store::mistralKey();
    p.slug = "mistral";
  }
  return p;
}
const char* cs(const char* s) { return s; }
const char* wireName(const TtsProvider& p) { return p.inJson ? "mistral" : "openai"; }
#endif

}  // namespace

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Whose sound it will be, for the speaker's format (core::speakerTtsFormat): the wire decides, not the payer. Over
// Cumulo that is OpenAI's WAV, or Mistral's MP3 where its list names that row; an own OpenAI key makes MP3 as Mistral does.
String activeProvider() {
  const nimbus::orch::AbilityRoute r = ttsRoute();
  if (!r.known) return store::ttsProvider();
  return String(nimbus::orch::mp3InJson(r) ? "mistral" : nimbus::orch::whoSlug(r.who));
}
#else
String activeProvider() {
  // The provider that will actually voice this request: the configured one, or a
  // fallback when it has no key but another provider does, so the device still speaks
  // instead of going silent. Adds cumulo as a valid effective provider - a one-key
  // device (no BYOK key, a cumulo key) voices through the router (CUM-376).
  // speakOnDevice derives the playback format from THIS (core::speakerTtsFormat), so
  // the format always matches the synthesizing provider. The decision is the
  // host-tested nimbus::orch::voiceActiveProvider.
  std::string eff = nimbus::orch::voiceActiveProvider(
      std::string(store::ttsProvider().c_str()), store::openaiKey().length() > 0,
      store::mistralKey().length() > 0, store::cumuloKey().length() > 0);
  return String(eff.c_str());
}
#endif

bool available() {
  // True when the effective provider has a usable key - a direct openai/mistral key
  // or the Cumulo router key (the one-key device voices through the router).
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  return ttsRoute().known;
#else
  return resolve(nullptr).key.length() > 0;
#endif
}

namespace {

void setWhy(SpeechFail* fail, const String& why, bool account = false) {
  if (!fail) return;
  fail->why = why;
  fail->account = account;
}

// Connect within the request's window: up to three attempts, 400 ms apart.
bool connectTts(WiFiClientSecure& c, const String& host, uint32_t deadline) {
  for (int a = 0; a < 3 && (int32_t)(millis() - deadline) < 0; a++) {
    if (connectHost(c, host.c_str(), 443, nimbus::net::kKeepTimeout, nimbus::tlsresume::GoOn())) return true;
    tlsClose(c);
    if (a < 2) vTaskDelay(pdMS_TO_TICKS(400));
  }
  return false;
}

// One header or status line (CR stripped), read within the window.
int readLine(WiFiClientSecure& c, char* b, int cap, uint32_t deadline) {
  int i = 0;
  while ((int32_t)(millis() - deadline) < 0 && i < cap - 1) {
    if (c.available()) { char ch = c.read(); if (ch == '\n') break; if (ch != '\r') b[i++] = ch; }
    else if (!c.connected()) break;
    else vTaskDelay(1);
  }
  b[i] = 0;
  return i;
}

// The status code, with the header block consumed; *contentLength is -1 when absent.
int readStatus(WiFiClientSecure& c, uint32_t deadline, long* contentLength) {
  char line[512];
  int status = 0;
  *contentLength = -1;
  if (readLine(c, line, sizeof(line), deadline) > 0) {
    const char* sp = strchr(line, ' ');
    if (sp) status = atoi(sp + 1);
  }
  while (readLine(c, line, sizeof(line), deadline) > 0)
    if (!strncasecmp(line, "Content-Length:", 15)) *contentLength = atol(line + 15);
  return status;
}

// The short body of a refusal, read within the window.
void readRefusal(WiFiClientSecure& c, char* errb, int cap, uint32_t deadline) {
  int n = 0;
  while ((int32_t)(millis() - deadline) < 0 && n < cap - 1 && (c.available() || c.connected())) {
    if (c.available()) errb[n++] = c.read(); else vTaskDelay(1);
  }
}

// Log the refusal honestly and name it in `fail`; the spoken reply is supplementary, so the turn's TEXT reply
// still reaches the owner - no silence. errb may hold only the start of a long refusal:
// the router names its reason first, and voiceRefusalWhy reads a cut body. A direct
// provider's code needs the whole JSON, so a cut one just goes unnamed.
void nameRefusal(const TtsProvider& prov, int status, const char* errb, SpeechFail* fail) {
  bool jok = false;
  std::string code = core::parseErrorCode(errb, &jok);
  if (!jok) code.clear();
  const std::string line = nimbus::orch::providerErrLine(prov.slug.c_str(), status,
                                                         nimbus::orch::providerErrorText(errb));
  alogf("tts: %s", line.c_str());
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Cumulo ended it at the time it was given: a silence, not the account.
  if (nimbus::orch::routerTimedOut(nimbus::orch::readRouterAnswer(errb).reason))
    return setWhy(fail, "the voice provider did not answer in time");
#endif
  setWhy(fail, nimbus::orch::voiceRefusalWhy(status, errb, code).c_str(), /*account=*/true);
}

// A refused request: read, told to the park, logged and named in `fail`.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
nimbus::orch::Tried noteRefusal(WiFiClientSecure& c, const TtsProvider& prov, int status, uint32_t deadline,
                                SpeechFail* fail) {
  constexpr int kErrBytes = 512;   // as pictures: a provider's code stands behind its sentence
  const std::unique_ptr<char[]> errb(new char[kErrBytes]());
  readRefusal(c, errb.get(), kErrBytes, deadline);
  nimbus::orch::Tried tried;
  tried.status = status;
  tried.code = nimbus::orch::refusalCode(errb.get());
  // A model or a path that is not there says nothing about the key: the next row is still to be asked.
  if (nimbus::orch::nextAttempt(status, tried.code)) gate::handBack(prov.slug.c_str());
  else gate::noteAnswer(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts, prov.key, status, errb.get());
  nameRefusal(prov, status, errb.get(), fail);
  return tried;
}
#else
void noteRefusal(WiFiClientSecure& c, const TtsProvider& prov, int status, uint32_t deadline, SpeechFail* fail) {
  char errb[160] = {};
  readRefusal(c, errb, sizeof(errb), deadline);
  gate::noteAnswer(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts, prov.key, status, errb);
  nameRefusal(prov, status, errb, fail);
}
#endif

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
// Mistral: {"audio_data":"<base64 mp3>"} - skip to the value, stream-decode it.
// b64decodeToFile's clean flag: the closing quote arrived AND every byte was written. A cut
// stream and a failed write are told apart (noteMistralValue), so each gets its own reason.
void streamMistral(WiFiClientSecure& c, File& f, uint32_t deadline, nimbus::orch::ClipRead& rd) {
  String head;
  const char* MARK = "\"audio_data\":\"";
  while ((int32_t)(millis() - deadline) < 0 && head.length() < 512) {
    if (c.available()) {
      head += (char)c.read();
      const int idx = head.indexOf(MARK);
      if (idx < 0) continue;
      bool clean = false, wroteAll = false;
      const size_t bytes = b64decodeToFile(c, f, head.substring(idx + strlen(MARK)), deadline, &clean, &wroteAll);
      nimbus::orch::noteMistralValue(rd, bytes, clean, wroteAll);
      return;
    }
    if (!c.connected()) return;
    vTaskDelay(1);
  }
}
#endif

// OpenAI and the router: the raw audio body, until the server closes or the stated
// length arrives (the end), or the window passes or a write fails (cut). The bytes also
// walk through `probe`: with no stated length a reset or a proxy cut ends the stream just
// like a clean close, and only the audio's own framing tells them apart (clipWhole).
void streamRaw(WiFiClientSecure& c, File& f, uint32_t deadline, nimbus::orch::ClipRead& rd,
               nimbus::orch::ClipProbe& probe) {
  uint8_t buf[512];
  rd.writesOk = true;
  while (rd.writesOk && (int32_t)(millis() - deadline) < 0) {
    if (c.available()) {
      const int r = c.read(buf, sizeof(buf));
      if (r > 0) {
        rd.writesOk = (size_t)f.write(buf, r) == (size_t)r;
        rd.bytes += r;
        probe.feed(buf, (size_t)r);
      }
    } else if (!c.connected()) {
      rd.endSeen = true;
      return;
    } else {
      vTaskDelay(1);
    }
    if (rd.contentLength >= 0 && (long)rd.bytes >= rd.contentLength) { rd.endSeen = true; return; }
  }
}

// One synthesis request: the JSON body, the flash file it fills and the window it
// must finish in.
struct TtsRequest {
  const String& text;
  const String& body;
  const char*   outPath;
  uint32_t      deadline;
  bool          wav;         // the raw body is a WAV (else an MP3): which framing the probe reads
  size_t        textChars;   // spoken characters (speechChars): the least audio a clip can hold
};

// What one request produced: the bytes of a whole clip (0 = none), and whether the
// provider answered the request (an answered synthesis is billed, whole or not).
struct TtsResult {
  size_t bytes = 0;
  bool   answered = false;
  bool   unanswered = false;   // sent, no status line: it may have been billed (lane QW4, CUM-776)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  nimbus::orch::Tried tried;   // refused: its status and code, for the walk over the rows
  nimbus::orch::SpeechUsage used;
  bool   otherWords = false;   // a whole answer over the chat address that is no reading of the text
#endif
};

// The whole request. False: too late for Cumulo, and nothing was written.
bool writeRequest(WiFiClientSecure& c, const TtsProvider& prov, const TtsRequest& rq) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // What is left when the sound has had its own way: a spoken letter is 3 KB of WAV or 0.6 KB of MP3 in base64, at 140 KB/s.
  const int32_t left = int32_t(rq.deadline - millis() - rq.textChars * (rq.wav ? 22 : 4));
  bool late = false;
  const std::string until = providers::routedDeadlineLine(prov.path, left, &late);
  if (late) return false;
#endif
  c.printf("POST %s HTTP/1.0\r\n", cs(prov.path));
  c.printf("Host: %s\r\n", prov.host.c_str());
  c.printf("Authorization: Bearer %s\r\n", prov.key.c_str());
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!until.empty()) c.print(until.c_str());
#endif
  c.print("Content-Type: application/json\r\n");
  c.printf("Content-Length: %u\r\n", (unsigned)rq.body.length());
  c.print("Connection: close\r\n\r\n");
  c.print(rq.body);
  return true;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// The next character of the answer; -1: there is none, or the window is over.
int nextChar(WiFiClientSecure& c, uint32_t deadline) {
  while ((int32_t)(millis() - deadline) < 0) {
    if (c.available()) return c.read();
    if (!c.connected()) return -1;
    vTaskDelay(1);
  }
  return -1;
}

// What stands behind the sound of an answer over the chat address: what was said, and what it used. An end that never came
// says nothing; one that is far longer than the text has room for is no reading of it.
void readBehind(WiFiClientSecure& c, const TtsRequest& rq, nimbus::orch::JsonTextAt& at, TtsResult& res) {
  const size_t most = 2048 + 4 * rq.text.length();
  std::string rest;
  for (int ch; at.open() && rest.size() < most && (ch = nextChar(c, rq.deadline)) >= 0; rest += (char)ch) at.feed((char)ch);
  const nimbus::orch::SpokenAnswer a = nimbus::orch::spokenAnswer(rest);
  res.used = a.usage;
  res.otherWords = rest.size() >= most || !nimbus::orch::saidTheText(rq.text.c_str(), a.said);
}

// The sound as base64 inside JSON: Mistral's answer, and OpenAI's over the chat address. A cut stream and a failed write
// are told apart (noteMistralValue), so each gets its own reason.
void streamInJson(WiFiClientSecure& c, File& f, const TtsProvider& prov, const TtsRequest& rq, nimbus::orch::ClipRead& rd,
                  TtsResult& res) {
  constexpr int kHeadMax = 4096;   // OpenAI's sound starts about 360 bytes in
  const bool chat = overChat(prov);
  nimbus::orch::JsonTextAt at(chat ? "audio" : nullptr, chat ? "data" : "audio_data");
  bool found = false, whole = false;
  for (int n = 0, ch; !found && !whole && n < kHeadMax && (ch = nextChar(c, rq.deadline)) >= 0; n++) {
    found = at.feed((char)ch);
    whole = ch == '}' && !at.open();
  }
  res.otherWords = chat && whole;   // it answered, and not with sound
  if (!found) return;
  bool clean = false, wroteAll = false;
  const size_t bytes = b64decodeToFile(c, f, String(), rq.deadline, &clean, &wroteAll);
  nimbus::orch::noteMistralValue(rd, bytes, clean, wroteAll);
  if (!chat || !clean) return;
  readBehind(c, rq, at, res);
  res.otherWords = res.otherWords || !bytes;
}
#endif

// Send the request and stream the answer into outPath. Holds the work slot the
// caller took; a clip that is not whole comes back as 0 bytes with `fail` set.
TtsResult requestAndStream(WiFiClientSecure& c, const TtsProvider& prov, const TtsRequest& rq, SpeechFail* fail) {
  TtsResult res;
  const char* outPath = rq.outPath;
  const uint32_t deadline = rq.deadline;
  if (!writeRequest(c, prov, rq)) {
    gate::handBack(prov.slug.c_str());
    setWhy(fail, "the voice provider did not answer in time");
    return res;
  }
  long contentLength = -1;
  const int status = readStatus(c, deadline, &contentLength);
  if (status < 200 || status >= 300) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    res.tried = noteRefusal(c, prov, status, deadline, fail);
#else
    noteRefusal(c, prov, status, deadline, fail);
#endif
    if (status == 0) setWhy(fail, "the voice provider did not answer in time");
    res.unanswered = status == 0;
    return res;
  }
  res.answered = true;
  gate::noteAnswer(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts, prov.key, status, "");
  File f = LittleFS.open(outPath, FILE_WRITE);
  if (!f) {
    alog("tts: fs open fail");
    setWhy(fail, "the clip could not be written to flash");
    return res;
  }
  nimbus::orch::ClipRead rd;
  rd.mistral = prov.inJson;
  rd.contentLength = contentLength;
  rd.textChars = rq.textChars;
  if (prov.inJson) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    streamInJson(c, f, prov, rq, rd, res);
#else
    streamMistral(c, f, deadline, rd);
#endif
  } else {
    nimbus::orch::ClipProbe probe(rq.wav ? nimbus::orch::ClipFormat::Wav : nimbus::orch::ClipFormat::Mp3);
    streamRaw(c, f, deadline, rd, probe);
    rd.shapeReadable = probe.readable();
    rd.shapeEnds = probe.endsOnBoundary();
    rd.clipMs = probe.durationMs();
  }
  f.close();
  const char* name = wireName(prov);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (res.otherWords) {
    LittleFS.remove(outPath);
    alogf("tts: %s did not read the text aloud; its %u bytes are not used", name, (unsigned)rd.bytes);
    setWhy(fail, "the voice did not read the text aloud");
    return res;
  }
#endif
  if (!nimbus::orch::clipWhole(rd)) {
    // A cut clip is never used (22 Oct: a clip cut at the 25 s window was logged as
    // written and queued as whole). Remove it so nothing can pick it up.
    LittleFS.remove(outPath);
    const std::string cut = nimbus::orch::clipCutText(rd);
    alogf("tts: %s %s -> %s, removed", name, cut.c_str(), outPath);
    setWhy(fail, cut.c_str());
    return res;
  }
  alogf("tts: %s wrote %u bytes -> %s", name, (unsigned)rd.bytes, outPath);
  res.bytes = rd.bytes;
  return res;
}

String speechBody(const TtsProvider& prov, const String& text, const char* format) {
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (overChat(prov)) return String(nimbus::orch::chatSpeechBody(prov.model, prov.voice.c_str(), text.c_str()).c_str());
#endif
  JsonDocument doc;
  doc["model"] = cs(prov.model);
  doc["input"] = text;
  doc["voice"] = prov.voice;
  // OpenAI honors response_format (wav for the speaker, mp3 for Telegram). Mistral
  // ignores it and always returns MP3 (base64 in JSON), so don't send the field.
  if (!prov.inJson) doc["response_format"] = (format && format[0]) ? format : "mp3";
  std::string strict;
  nimbus::serializeStrictJson(doc, strict);
  return String(strict.c_str());
}

// One request to one provider, its spend counted.
TtsResult synthesizeOver(const TtsProvider& prov, const String& text, const char* outPath, const char* format,
                         SpeechFail* fail) {
  TtsResult res;
  const bool needWav = (format && strcmp(format, "wav") == 0);
  if (needWav && prov.inJson) {
    // A WAV was requested but Mistral (Voxtral) emits MP3 only. Do NOT synthesize:
    // Mistral ignores response_format and would return MP3, which written into a
    // .wav is exactly the field bug (playWavFile then rejects it). The on-device
    // speak path asks Mistral for "mp3" instead (minimp3 plays it); this guard just
    // protects any stray WAV caller (e.g. a console command) from that mismatch.
    alogf("tts: wav requested but provider %s emits mp3 only - not synthesizing", wireName(prov));
    setWhy(fail, "this voice provider makes MP3 only");
    return res;
  }
  if (prov.key.length() == 0) {
    alogf("tts: no key for provider %s", store::ttsProvider().c_str());
    setWhy(fail, "no voice provider key is set", /*account=*/true);
    return res;
  }
  // L19-8: a provider the one park closed (out of credit or a refused key learned on
  // any seam, or paused) gets no request; the turn's text reply still reaches the owner.
  const nimbus::orch::ParkVerdict gv = gate::check(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts, prov.key);
  if (!gv.open) {
    setWhy(fail, gate::words(prov.slug.c_str(), gv), /*account=*/true);
    return res;
  }

  const String body = speechBody(prov, text, format);
  arbiter::WorkSlot slot(10000);
  if (!slot) {
    gate::handBack(prov.slug.c_str());
    alog("tts: arbiter busy");
    setWhy(fail, "the network was busy");
    return res;
  }
  WiFiClientSecure c;
  tlsSetup(c);
  c.setHandshakeTimeout(12);
  // F25: bound the socket (setTimeout is inert on this client) + ride ONE wall
  // clock over connect + I/O so a half-open cellular NAT can't wedge the speak
  // turn (this path is what hung tg_poll 10+ min live). The clock is sized to the
  // text (voice_notes.h): a long reply needs longer than the old fixed 25 s.
  const uint32_t windowMs = nimbus::orch::ttsDeadlineMs(nimbus::orch::textChars(text.c_str()));
  const uint32_t deadline = millis() + windowMs;
  c.setConnectionTimeout(windowMs);
  if (!connectTts(c, prov.host, deadline)) {
    gate::noteAnswer(prov.slug.c_str(), nimbus::orch::PaidSeam::Tts, prov.key, 0, "");
    alogf("tts: connect %s failed heap=%u", prov.host.c_str(), ESP.getFreeHeap());
    setWhy(fail, String("could not reach ") + prov.host);
  } else {
    res = requestAndStream(c, prov,
                           TtsRequest{text, body, outPath, deadline, needWav, nimbus::orch::speechChars(text.c_str())}, fail);
  }
  tlsClose(c);
  slot.release();
  // Lane DEF: an answered synthesis is billed per character of the text (the answer is
  // audio, with no usage but over the chat address), counted toward the monthly spend ceiling, even when the
  // clip arrived cut and is not used. Lane QW4 (CUM-776): so is a request sent with no
  // answer (the provider may have synthesized and billed it).
  if (res.answered || res.unanswered)
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    nimbus::orch::meterSpeech(prov.row, text.length(), res.used);
#else
    nimbus::orch::meterSpeech(prov.slug.c_str(), cs(prov.model), text.length());
#endif
  return res;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Where a row's clip goes, and the format asked for; `mp3`: its wire makes MP3 whatever is asked (mp3InJson).
struct ClipAs {
  const char* path;
  const char* format;
};
using ClipFor = std::function<ClipAs(bool mp3)>;

// One payer's rows, the next one only when a provider says the model or the path is not there.
struct Walked {
  size_t bytes = 0;
  bool left = false;          // a voice that is there, though it did not speak this time
  bool otherWords = false;    // it did, and not the text
  nimbus::orch::Who ended = nimbus::orch::Who::Auto;   // an own key whose last row is not there any more
};
Walked walkRows(const nimbus::orch::AbilityView& v, const String& text, const char* voice, SpeechFail* fail, const ClipFor& as) {
  using namespace nimbus::orch;
  Walked w;
  Who last = Who::Auto;
  const bool gone = eachRoute(Ability::VoiceOut, v, [&](const AbilityRoute& r) {
    setWhy(fail, "");
    const ClipAs clip = as(mp3InJson(r));
    const std::unique_ptr<const TtsProvider> prov(new TtsProvider(rowOf(r, voice)));   // not under the connection
    const TtsResult res = synthesizeOver(*prov, text, clip.path, clip.format, fail);
    w.bytes = res.bytes;
    w.otherWords = res.otherWords;
    Tried t = res.tried;
    t.ok = w.bytes > 0;
    w.left = t.ok || !nextAttempt(t.status, t.code);
    last = r.who;
    return t;
  });
  if (gone) ability::routeRefused(Ability::VoiceOut);
  else if (!w.left) w.ended = last;
  return w;
}

// The one who pays speaks, or, where that voice has ended, another key's that was told of. Nobody does, or what came was
// no reading of the text: the caller sends the words.
size_t speakRows(const String& text, const char* voice, SpeechFail* fail, const ClipFor& as) {
  using namespace nimbus::orch;
  if (text.length() == 0) { setWhy(fail, "nothing to say"); return 0; }
  setWhy(fail, "nothing can speak right now", /*account=*/true);
  Walked w;
  for (int payer = 0; payer < 3; payer++) {   // each of two own keys' voices may end, and Cumulo is left
    AbilityView v = ability::view(PaidSeam::Tts);
    v.voiceOutOn = true;   // whether to speak at all is the caller's question
    if (abilityState(Ability::VoiceOut, v) == AbilityState::NotTold) break;
    w = walkRows(v, text, voice, fail, as);
    if (w.ended == Who::Auto) break;
    ability::voiceEnded(w.ended);
  }
  if (fail) fail->nothingSpeaks = !w.left || w.otherWords;
  return w.bytes;
}

}  // namespace

size_t synthesizeToFile(const String& text, const char* outPath, const char* format, const char* voice,
                        SpeechFail* fail) {
  if (!outPath || !outPath[0]) { setWhy(fail, "nothing to say"); return 0; }
  return speakRows(text, voice, fail, [=](bool) { return ClipAs{outPath, format}; });
}

size_t synthesizeForSpeaker(const String& text, bool& mp3, SpeechFail* fail) {
  return speakRows(text, nullptr, fail, [&mp3](bool mp3Only) {
    const char* format = core::speakerTtsFormat(mp3Only ? "mistral" : "openai", &mp3);
    return ClipAs{mp3 ? "/reply.mp3" : "/reply.wav", format};
  });
}
#else
}  // namespace

size_t synthesizeToFile(const String& text, const char* outPath,
                        const char* format, const char* voice, SpeechFail* fail) {
  setWhy(fail, "");
  if (text.length() == 0 || !outPath || !outPath[0]) { setWhy(fail, "nothing to say"); return 0; }
  return synthesizeOver(resolve(voice), text, outPath, format, fail).bytes;
}
#endif

}  // namespace tts
}  // namespace agent
