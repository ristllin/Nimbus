#pragma once
#include <ArduinoJson.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "../../src/agent/tools_plain_send.h"   // VoiceSent
#include "hosted_paid.h"
#include "nimbus/net/tg_reply_drain.h"   // TgSend
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/chat_speech.h"   // a text read aloud over OpenAI's chat address (lane E2-VOX651)
#include "nimbus/orch/clip_probe.h"
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/voice_notes.h"   // the split, the caps, what a whole clip is
#include "nimbus/orch/place_text.h"     // placed
#include "nimbus/orch/voice_route.h"   // voiceRefusalWhy, voiceRefusalKnown

// hosted_speech - a reply sent as a voice note in Telegram (lane E2-HST1, design v6.5.0 B4): the hosted twin of the
// device's src/agent/adapters/audio_tts.cpp and voice_reply.cpp. Only when the assistant sends kind voice, the owner's
// "Spoken replies" are on and somebody can speak; else the words go as text (hosted_send.h). Whose key pays, and in which
// voice, is nimbus/orch/ability_route.h's. A clip is never stored. Engine thread only.
namespace nimbusd {

// Mistral, and OpenAI's chat address, put the sound into the answer as base64. "" for anything that is not whole.
inline std::string fromBase64(const char* s, size_t n) {
  std::string out;
  uint32_t bits = 0;
  int have = 0;
  while (n && s[n - 1] == '=') --n;
  if (n % 4 == 1) return std::string();
  out.reserve(n * 3 / 4);
  for (size_t i = 0; i < n; ++i) {
    static const std::string kSigns = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t v = kSigns.find(s[i]);
    if (v == std::string::npos) return std::string();
    bits = bits << 6 | uint32_t(v);
    if ((have += 6) < 8) continue;
    have -= 8;
    out += char(bits >> have & 0xFF);
  }
  return out;
}

// What became of a spoken reply: the device's outcome, and what only the daemon's side needs.
struct HostedVoiceSent : agent::plainsend::VoiceSent {
  std::string words;     // those of the notes that arrived: all of it, or as far as it went
};

struct HostedMouth {
  static constexpr const char* kNoSound = "no usable audio";   // none, or one that says something else than the text
  static constexpr size_t kClipMax = 2u * 1024 * 1024;   // one note is about 220 KB

  PaidDoor door;
  std::function<nimbus::orch::AbilityView()> view;
  std::function<void()> gone;                    // Cumulo refused its last way: closed until its next list
  std::function<void(nimbus::orch::Who)> ended;  // an own key's voice is not there any more: `view` knows it from then on
  std::string voice, voiceFor;                   // ttsVoice, and the provider it was chosen for (ttsProv)
  // One upload to the chat.
  std::function<nimbus::net::TgSend(const std::string& chat, const std::string& mp3)> upload;
  std::function<std::string()> receipt;          // Telegram's id of that message
  std::function<bool()> paused;                  // the limit is reached: no further paid call

  // The words as one to four notes, in order. It stops at the first that does not arrive.
  HostedVoiceSent say(const std::string& chat, const std::string& text) const {
    namespace o = nimbus::orch;
    HostedVoiceSent s;
    const o::VoicePlan plan = o::planVoiceNotes(text);
    s.why = plan.refusal;
    const uint32_t start = paidNow();
    for (size_t i = 0; i < plan.notes.size(); ++i) {
      if (paused && paused()) return s.why = "paid calls are paused", s.account = true, s;   // the owner's limit: no member's news
      if (!o::voiceNoteFits(paidNow() - start, i, o::textChars(plan.notes[i]))) return s.why = o::voiceBudgetText(), s;
      const std::string mp3 = clip(plan.notes[i], s);
      if (mp3.empty()) return s;
      const nimbus::net::TgSend sent = upload(chat, mp3);
      s.unsure = sent == nimbus::net::TgSend::Unconfirmed;
      if (sent != nimbus::net::TgSend::Ok) return s.why = "Telegram did not accept it", s;
      if (!s.notesSent++) s.receipt = receipt();
      s.words += (s.words.empty() ? "" : " ") + plan.notes[i];
    }
    s.delivered = s.notesSent > 0;
    return s;
  }

 private:
  static std::string speechBody(const nimbus::orch::AbilityRoute& r, const std::string& voiceId, const std::string& text) {
    ArduinoJson::JsonDocument d;
    d["model"] = r.model;
    d["input"] = text;
    d["voice"] = voiceId;
    if (!nimbus::orch::mp3InJson(r)) d["response_format"] = "mp3";   // Mistral makes MP3 by itself
    std::string body;
    serializeJson(d, body);
    return body;
  }
  static PaidPost request(const nimbus::orch::AbilityRoute& r, const std::string& voiceId, const std::string& text) {
    PaidPost p;
    p.contentType = "application/json";
    p.body = overChat(r) ? nimbus::orch::chatSpeechBody(r.model, voiceId, text) : speechBody(r, voiceId, text);
    p.timeoutMs = nimbus::orch::ttsDeadlineMs(nimbus::orch::textChars(text));
    p.maxBytes = kClipMax;
    return p;
  }
  static bool overChat(const nimbus::orch::AbilityRoute& r) { return r.wire == nimbus::orch::AbilityWire::OpenAiChatSpeech; }

  // The sound an answer holds and, over the chat address, what stands beside it.
  struct Sound {
    std::string mp3;
    nimbus::orch::SpeechUsage used;
    bool otherWords = false;   // it answered, and what it says is no reading of the text
  };
  static Sound soundOf(const nimbus::orch::AbilityRoute& r, const std::string& text, const std::string& body) {
    namespace o = nimbus::orch;
    Sound s;
    if (!o::mp3InJson(r)) return s.mp3 = body, s;
    ArduinoJson::JsonDocument d;
    const bool whole = !deserializeJson(d, body);
    o::SpokenAnswer a;
    if (overChat(r)) a = o::spokenAnswer(d.as<ArduinoJson::JsonVariantConst>());
    else a.sound = d["audio_data"] | "";
    s.mp3 = fromBase64(a.sound.data(), a.sound.size());
    s.used = a.usage;
    s.otherWords = overChat(r) && whole && (a.sound.empty() || !o::saidTheText(text, a.said));
    return s;
  }

  // One note's sound, or "" with why. Where the payer's voice has ended, another key's that was told of speaks; else nobody
  // does, and the words go as text.
  std::string clip(const std::string& text, agent::plainsend::VoiceSent& s) const {
    namespace o = nimbus::orch;
    std::string mp3;
    s.why = "no voice provider key is set";
    s.account = s.nothingSpeaks = true;
    for (int payer = 0; payer < 3; ++payer) {   // each of two own keys' voices may end, and Cumulo is left
      const o::AbilityView v = view();
      if (o::abilityState(o::Ability::VoiceOut, v, /*hosted=*/true) == o::AbilityState::NotTold) break;
      o::Who last = o::Who::Auto;
      bool refused = false;   // as not there any more
      const bool closed = o::eachRoute(o::Ability::VoiceOut, v, [&](const o::AbilityRoute& r) {
        last = r.who;
        const o::Tried t = oneWay(r, text, mp3, s);
        refused = !t.ok && o::nextAttempt(t.status, t.code);
        return t;
      });
      if (closed && gone) gone();
      if (closed || !refused || last == o::Who::Auto || !ended) break;
      ended(last);
    }
    return mp3;
  }

  nimbus::orch::Tried oneWay(const nimbus::orch::AbilityRoute& r, const std::string& text, std::string& mp3,
                             agent::plainsend::VoiceSent& s) const {
    namespace o = nimbus::orch;
    const PaidAnswer a = postPaid(door, r, o::PaidSeam::Tts, request(r, o::voiceName(r, "", voice, voiceFor), text));
    const bool answered = a.end == PaidAnswer::End::Answered;
    const Sound heard = answered ? soundOf(r, text, a.resp.body) : Sound();
    // Billed by what the answer names, else by the length of the text; sent and never answered, it may have been billed too.
    if (answered || a.end == PaidAnswer::End::NoAnswer) o::meterSpeech(r, text.size(), heard.used);
    mp3 = read(r, text, a, heard, s);
    std::fprintf(stderr, "[nimbusd] spoken reply: %s %s, %zu characters: %zu bytes %s\n", o::whoSlug(r.who), r.model.c_str(),
                 text.size(), mp3.size(), s.why.c_str());
    return a.tried;
  }

  static std::string read(const nimbus::orch::AbilityRoute& r, const std::string& text, const PaidAnswer& a, const Sound& heard,
                          agent::plainsend::VoiceSent& s) {
    namespace o = nimbus::orch;
    using End = PaidAnswer::End;
    s.account = a.end == End::Parked || a.end == End::Refused;
    s.nothingSpeaks = a.end == End::Refused && o::nextAttempt(a.tried.status, a.tried.code);
    s.why.clear();
    // The words go as text, and the voice is there: hosted_send.h says so (nothingSpeaks without account).
    if (a.end == End::Answered && heard.otherWords) return s.nothingSpeaks = true, s.why = kNoSound, "";
    if (a.end == End::Answered) return whole(r, text, heard.mp3, a.resp.tooLong, s.why);
    if (a.end == End::Parked) s.why = a.parked;
    if (a.end == End::NotSent) s.why = "could not reach the voice provider";
    if (a.end == End::NoAnswer || a.end == End::TimedOut) s.why = "the voice provider did not answer in time";
    if (a.end == End::Refused) s.why = o::voiceRefusalWhy(a.tried.status, a.resp.body, a.tried.code);
    if (a.end == End::Refused && o::voiceRefusalKnown(a.tried.code)) s.why = o::placed(s.why.c_str());   // one of the table's own
    return std::string();
  }

  // Only a whole clip is sent: a cut one, or bytes that are no sound, are never passed on as the reply.
  static std::string whole(const nimbus::orch::AbilityRoute& r, const std::string& text, const std::string& mp3, bool tooLong,
                           std::string& why) {
    namespace o = nimbus::orch;
    o::ClipRead rd;
    rd.mistral = r.wire == o::AbilityWire::MistralSpeech;   // the one whose sound is not judged by its framing and its length
    rd.textChars = o::speechChars(text);
    o::ClipProbe probe(o::ClipFormat::Mp3);
    probe.feed(reinterpret_cast<const uint8_t*>(mp3.data()), mp3.size());
    rd.bytes = mp3.size();
    rd.writesOk = true;
    rd.endSeen = !tooLong;
    rd.shapeReadable = probe.readable();
    rd.shapeEnds = probe.endsOnBoundary();
    rd.clipMs = probe.durationMs();
    const bool isMp3 = mp3.compare(0, 3, "ID3") == 0 || (mp3.size() > 1 && mp3[0] == '\xFF' && (mp3[1] & '\xE0') == '\xE0');
    if (!isMp3 || !o::clipWhole(rd)) {
      why = isMp3 ? o::clipCutText(rd) : kNoSound;
      return std::string();
    }
    return mp3;
  }
};

}  // namespace nimbusd
