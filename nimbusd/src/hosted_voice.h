#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include "hosted_paid.h"
#include "hosted_photos.h"                 // VoiceNote
#include "nimbus/audio_req.h"              // buildSttUpload, parseTranscription
#include "nimbus/harness/plain/forwarded.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/voice_route.h"       // voiceRefusalKnown, voiceRefusalStatus

// hosted_voice - a voice note a person sent in Telegram, written down (lane E2-HST1, design v6.5.0 B4, B8): the hosted
// twin of the device's src/agent/adapters/audio_stt.cpp and telegram.cpp processVoice. Whose key pays and for which model
// is nimbus/orch/ability_route.h's. The note itself is never stored. Engine thread only: it holds it for up to a minute.
namespace nimbusd {

inline constexpr size_t kVoiceNoteMax = 1024 * 1024;   // the largest note taken, as on the device: several minutes

// What the person who sent the note reads when there is no transcript.
inline constexpr char kVoiceNotReceived[] = "Couldn't receive that voice message. Send it again, or type it instead.";
inline constexpr char kVoiceTooLong[] = "That voice message is too long. Send a shorter one, or type it instead.";
inline constexpr char kVoiceNotHeard[] = "Couldn't make out that voice message. Send it again, or type it instead.";
inline constexpr char kVoiceNobody[] = "I can't listen to voice notes yet. Please type it.";
inline constexpr char kVoiceNotNow[] = "I can't listen to voice notes right now. Please type it.";

struct HostedEar {
  static constexpr uint32_t kDeadlineMs = 60000;       // one clock over every try of one note
  static constexpr size_t kAnswerMax = 256u * 1024;

  PaidDoor door;
  std::function<nimbus::orch::AbilityView()> view;
  std::function<void()> gone;      // Cumulo refused its last way: closed until its next list
  uint32_t againAfterMs = 1200;    // the device's wait before its second try

  struct Heard {
    std::string text;              // what was said; "" when it could not be heard
    std::string line;              // then: what the person is told
    std::string ownerLine;         // ... and the owner, where the wallet is what stands in the way ("" = line)
    bool again = false;            // the try cost nothing, and a second one may go through
  };

  Heard hear(const std::string& note) const {
    namespace o = nimbus::orch;
    const o::AbilityState s = o::abilityState(o::Ability::VoiceIn, view(), /*hosted=*/true);
    if (s != o::AbilityState::Ok) return no(s == o::AbilityState::Paused ? kVoiceNotNow : kVoiceNobody);
    const uint32_t start = paidNow();
    Heard h = walk(note, start);
    if (!h.again) return h;
    std::this_thread::sleep_for(std::chrono::milliseconds(againAfterMs));
    return walk(note, start);
  }

 private:
  static Heard no(const char* line) {
    Heard h;
    h.line = line;
    return h;
  }

  Heard walk(const std::string& note, uint32_t start) const {
    namespace o = nimbus::orch;
    Heard h = no(kVoiceNotHeard);
    const bool closed = o::eachRoute(o::Ability::VoiceIn, view(), [&](const o::AbilityRoute& r) { return one(r, note, start, h); });
    if (closed && gone) gone();
    return h;
  }

  static PaidPost upload(const nimbus::orch::AbilityRoute& r, const std::string& note, uint32_t leftMs) {
    std::string boundary = "nimbusd-voice-0";
    while (note.find(boundary) != std::string::npos) boundary += "x";
    const core::Multipart m = core::buildSttUpload(boundary, r.model, "audio.ogg", "audio/ogg");
    PaidPost p;
    p.contentType = m.contentType;
    p.body = m.head + note + m.tail;
    p.timeoutMs = leftMs;
    p.maxBytes = kAnswerMax;
    return p;
  }

  // One row of the ability table.
  nimbus::orch::Tried one(const nimbus::orch::AbilityRoute& r, const std::string& note, uint32_t start, Heard& h) const {
    namespace o = nimbus::orch;
    using End = PaidAnswer::End;
    const uint32_t used = paidNow() - start;
    if (used >= kDeadlineMs) return o::Tried();
    const PaidAnswer a = postPaid(door, r, o::PaidSeam::Stt, upload(r, note, kDeadlineMs - used));
    const char* payer = o::whoSlug(r.who);
    std::fprintf(stderr, "[nimbusd] voice note: %s %s, %zu bytes: %s HTTP %d %s\n", payer, r.model.c_str(), note.size(),
                 a.end == End::Answered ? "answered" : "not heard", a.resp.status, a.tried.code.c_str());
    // Answered, or sent and never answered: it was paid for or may have been, so it counts.
    if (a.end == End::Answered || a.end == End::NoAnswer)
      o::meterTranscription(r, a.end == End::Answered ? a.resp.body.c_str() : "", o::audioMsEstimate(note.size(), false));
    h = no(kVoiceNotHeard);
    if (a.end == End::Answered) return answered(a.resp.body, h);
    h.again = a.end == End::NotSent || (a.end == End::Refused && a.resp.status >= 500 && !a.paused);
    if (a.end == End::Parked || a.account) h.line = kVoiceNotNow;
    const std::string reason = o::readRouterAnswer(a.resp.body).reason;
    if (o::voiceRefusalKnown(reason)) {
      h.line = kVoiceNotNow;
      h.ownerLine = o::voiceRefusalStatus(reason);
    }
    return a.tried;
  }

  static nimbus::orch::Tried answered(const std::string& body, Heard& h) {
    bool readable = false;
    h.text = core::parseTranscription(body.c_str(), &readable);
    if (!h.text.empty()) h.line.clear();
    nimbus::orch::Tried t;
    t.ok = true;
    return t;
  }
};

// The words a voice note brings to its turn: what was heard, as the device writes it (after the note's own words, when it
// had some). A forwarded note is another person's, so it goes in as data (E2-SML2 W1).
inline std::string voiceWords(const VoiceNote& n, const std::string& heard) {
  const std::string words = n.caption.empty() ? heard : n.caption + "\n\n(voice note) " + heard;
  return n.forwarded ? agent::plain::forwardedAsData(n.from, words) : words;
}

}  // namespace nimbusd
