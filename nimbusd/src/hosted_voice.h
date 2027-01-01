#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <utility>

#include "hosted_abilities.h"   // hostedAbilityState
#include "hosted_paid.h"
#include "hosted_photos.h"                 // VoiceNote
#include "nimbus/audio_req.h"              // buildSttUpload, parseTranscription
#include "nimbus/harness/plain/forwarded.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/place_text.h"        // placed
#include "nimbus/orch/router_refusals.h"   // readRouterAnswer
#include "nimbus/orch/seam_meter.h"
#include "nimbus/orch/voice_route.h"       // voiceRefusalKnown, voiceRefusalStatus

// hosted_voice - a voice note a person sent in Telegram, written down (lane E2-HST1, design v6.5.0 B4, B8): the hosted
// twin of the device's src/agent/adapters/audio_stt.cpp and telegram.cpp processVoice. Whose key pays and for which model
// is nimbus/orch/ability_route.h's. The note itself is never stored. Engine thread only: it holds it for up to a minute.
namespace nimbusd {

// The largest note taken: with its form it stays under what Cumulo reads in one request (4 MiB). The device's limit is its
// memory's, 1 MB.
inline constexpr size_t kVoiceNoteMax = 4 * 1000 * 1000;

// What the person who sent the note reads when there is no transcript.
inline constexpr char kVoiceNotReceived[] = "Couldn't receive that voice message. Send it again, or type it instead.";
inline constexpr char kVoiceTooLong[] = "That voice message is too long, the limit is 4 MB. Send it in shorter parts.";
// The recording alone is to blame: it was heard, and nothing in it was understood.
inline constexpr char kVoiceNotHeard[] = "Couldn't make out that voice message. Send it again, or type it instead.";
inline constexpr char kVoiceNoNetwork[] = "Couldn't reach the service that listens to voice notes. Try again later, or type it instead.";
inline constexpr char kVoiceNoAnswer[] = "The service that listens to voice notes didn't answer in time. Send a shorter one, or type it instead.";
inline constexpr char kVoiceFault[] = "The service that listens to voice notes had a problem. Try again later, or type it instead.";
// Lane E2-DAY1: there is a key, and what it can do could not be asked.
inline constexpr char kVoiceNotAsked[] =
    "I can't listen to voice notes right now: Cumulo couldn't be asked what your key can do. Send it again in a minute, or type it instead.";
inline constexpr char kVoiceNobody[] = "I can't listen to voice notes yet. Please type it.";
inline constexpr char kVoiceNotNow[] = "I can't listen to voice notes right now. Please type it.";
// The same with its reason, which is the state of the owner's key or credit: for an Admin alone.
inline std::string voiceNotNow(const std::string& why) {
  return why.empty() ? std::string(kVoiceNotNow) : "I can't listen to voice notes right now: " + why + ". Please type it.";
}
// Lane E2-DAY1: `credit`: creditWords. To type it would not help either.
inline std::string voiceNoCredit(const std::string& credit) { return "I can't listen to voice notes right now: " + credit + "."; }
inline constexpr char kVoiceClosed[] = "I can't listen to voice notes right now: Cumulo has closed that for now. Please type it.";

struct HostedEar {
  // One clock over every try of one note: a minute, and for a long note as long as a picture may take.
  static uint32_t deadlineMs(size_t bytes) { return bytes > 1024 * 1024 ? 90000 : 60000; }
  static constexpr size_t kAnswerMax = 256u * 1024;

  PaidDoor door;
  std::function<nimbus::orch::AbilityView()> view;
  std::function<void()> gone;      // Cumulo refused its last way: closed until its next list
  std::function<std::string()> closed;   // why Cumulo's list has it closed, its own code ("": it has not); null: not known
  uint32_t againAfterMs = 1200;    // the device's wait before its second try

  struct Heard {
    std::string text;              // what was said; "" when it could not be heard
    std::string line;              // then: what the person is told
    std::string ownerLine;         // ... and an Admin, where a key or its credit stands in the way ("" = line)
    bool again = false;            // the try cost nothing, and a second one may go through
  };

  Heard hear(const std::string& note) const {
    namespace o = nimbus::orch;
    const o::AbilityState s = hostedAbilityState(o::Ability::VoiceIn, view());
    if (s == o::AbilityState::Paused) return paused();
    if (s != o::AbilityState::Ok) return no(s == o::AbilityState::NotRead ? kVoiceNotAsked : kVoiceNobody);
    const uint32_t start = paidNow();
    Heard h = walk(note, start);
    if (!h.again || paidNow() - start + againAfterMs + kPaidTryMinMs > deadlineMs(note.size())) return h;
    std::this_thread::sleep_for(std::chrono::milliseconds(againAfterMs));
    return walk(note, start);
  }

 private:
  static Heard no(const char* line) {
    Heard h;
    h.line = line;
    return h;
  }

  // Somebody could listen, were it not for a pause: the owner reads whose, and why. Without a row it is Cumulo that closed it,
  // by its list or by refusing the last one (whyNoRoute in orch_ability_route.cpp).
  Heard paused() const {
    namespace o = nimbus::orch;
    const o::AbilityRoute r = o::abilityRoute(o::Ability::VoiceIn, view());
    Heard h = no(kVoiceNotNow);
    if (!r.known) {
      const std::string credit = creditWords(closed ? closed() : std::string());
      h.ownerLine = credit.empty() ? kVoiceClosed : voiceNoCredit(credit);
      return h;
    }
    const char* payer = o::whoSlug(r.who);
    const o::ParkVerdict v = o::providerPark().peek(payer, o::PaidSeam::Stt, o::parkKeyFingerprint(door.key(r.who)), paidNow());
    const std::string credit = v.paused ? std::string() : creditWords(v.cause);
    h.ownerLine = credit.empty() ? voiceNotNow(o::parkWords(payer, v)) : voiceNoCredit(credit);
    return h;
  }

  Heard walk(const std::string& note, uint32_t start) const {
    namespace o = nimbus::orch;
    Heard h = no(kVoiceNotNow);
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
    const uint32_t used = paidNow() - start, limit = deadlineMs(note.size());
    if (used + kPaidTryMinMs > limit) return o::Tried();
    const PaidAnswer a = postPaid(door, r, o::PaidSeam::Stt, upload(r, note, limit - used));
    const char* payer = o::whoSlug(r.who);
    std::fprintf(stderr, "[nimbusd] voice note: %s %s, %zu bytes: %s HTTP %d %s\n", payer, r.model.c_str(), note.size(),
                 a.end == End::Answered ? "answered" : "not heard", a.resp.status, a.tried.code.c_str());
    // Answered, or sent and never answered: it was paid for or may have been, so it counts.
    if (a.end == End::Answered || a.end == End::NoAnswer)
      o::meterTranscription(r, a.end == End::Answered ? a.resp.body.c_str() : "", o::audioMsEstimate(note.size(), false));
    if (a.end == End::Answered) return answered(a.resp.body, h);
    const bool late = a.end == End::NoAnswer || a.end == End::TimedOut;
    h = a.end == End::NotSent ? no(kVoiceNoNetwork) : late ? no(kVoiceNoAnswer) : refused(a);
    h.again = a.end == End::NotSent || (a.end == End::Refused && a.resp.status >= 500 && !a.paused);
    return a.tried;
  }

  // Refused, or not even asked because of a pause. The reason by its code, never by its words.
  static Heard refused(const PaidAnswer& a) {
    namespace o = nimbus::orch;
    const std::string reason = o::readRouterAnswer(a.resp.body).reason;
    if (reason == "audio_duration_unknown" || reason == "unsupported_media_type") return no(kVoiceNotHeard);
    const int st = a.resp.status;
    if ((st >= 500 && !a.account) || (st == 413 && !reason.empty())) return no(kVoiceFault);   // 413: Cumulo is busy with large ones
    if (!a.account && !o::nextAttempt(st, a.tried.code)) {   // neither the account nor the model: the recording itself
      if (st == 413) return no(kVoiceTooLong);
      if (st == 400 || st == 415) return no(kVoiceNotHeard);
    }
    Heard h = no(kVoiceNotNow);
    h.ownerLine = o::voiceRefusalKnown(reason) ? std::string(o::placed(o::voiceRefusalStatus(reason).c_str()))
                                               : voiceNotNow(!a.parked.empty() ? a.parked : o::voiceRefusalWhy(a.resp.status, a.resp.body, a.tried.code));
    return h;
  }

  static nimbus::orch::Tried answered(const std::string& body, Heard& h) {
    bool readable = false;
    h.text = core::parseTranscription(body.c_str(), &readable);
    h.line = !h.text.empty() ? "" : readable ? kVoiceNotHeard : kVoiceFault;
    h.ownerLine.clear();
    nimbus::orch::Tried t;
    t.ok = true;
    return t;
  }
};

// The words a voice note brings to its turn: what was heard, as the device writes it (after the note's own words, when it
// had some). A forwarded note is another person's, so it goes in as data (E2-SML2 W1).
inline std::string voiceWords(const VoiceNote& n, const std::string& heard) {
  const std::string words = n.caption.empty() ? heard : n.caption + "\n\n(voice note) " + heard;
  return n.before + (n.forwarded ? agent::plain::forwardedAsData(n.from, words) : words);
}

}  // namespace nimbusd
