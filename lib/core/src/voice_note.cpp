#include "nimbus/voice_note.h"

#include "nimbus/orch/billing_refusal.h"
#include "nimbus/orch/file_aids.h"   // join, Num
#include "nimbus/orch/media_label.h"
#include "nimbus/voice_flow.h"   // providerName

// voice_note - see the header (lane E2-IN1).
namespace nimbus::voice {

const char kNoteNotNow[] = "Voice is unavailable for now. Try again later, or type it instead.";

namespace {

constexpr char kNotMadeOut[] = "Couldn't make out that voice message. Send it again, or type it instead.";
constexpr char kTooLong[] = "That voice message is too long for this device (the limit is 1 MB). Send it in shorter parts.";
static_assert(kNoteBytesMax == 1048576);   // the words above name it

bool heardNothing(const std::string& text) { return text.find_first_not_of(" \t\r\n") == std::string::npos; }

// A refusal about the account, in the one cause decision's words (billing_refusal.h refusalWordsFor).
std::string accountLine(const SttResult& r) {
  namespace o = nimbus::orch;
  const o::RefusalWords w = o::refusalWordsFor(r.noCredit ? o::ParkKind::Billing : o::ParkKind::Auth, o::ParkCause::Unspecified, r.http, false);
  return o::aids::detail::join({"Couldn't listen to that voice message: ", providerName(r.provider), " ", o::refusalWhy(w), ". ",
                                o::refusalFix(w), ", or type it instead."});
}

std::string httpLine(const SttResult& r, bool owner) {
  if (r.http <= 0) return "The voice service didn't answer in time. Send a shorter message, or type it instead. (ref V01)";
  if (r.http == 413) return "That voice message is too long for the voice service. Send it in shorter parts.";
  if (r.noCredit || r.http == 401 || r.http == 403) return owner ? accountLine(r) : std::string(kNoteNotNow);
  if (r.http == 429) return "The voice service is busy right now. Send it again in a minute, or type it instead. (ref V03)";
  using namespace nimbus::orch::aids::detail;
  return join({"The voice service had a problem. Send it again later, or type it instead. (ref V04-", Num(r.http), ")"});
}

}  // namespace

std::string noteNotHeard(const SttResult& r, bool owner) {
  switch (r.kind) {
    case SttResult::Kind::Ok: return kNotMadeOut;
    case SttResult::Kind::NoNetwork:
      return "Couldn't reach the voice service. Check the internet connection and send it again, or type it instead.";
    case SttResult::Kind::Http: return httpLine(r, owner);
    case SttResult::Kind::Refused: return owner && !r.refusal.empty() ? r.refusal : std::string(kNoteNotNow);
    case SttResult::Kind::Busy: return "The device is busy right now. Send it again in a minute, or type it instead.";
    case SttResult::Kind::BadReply:
    case SttResult::Kind::NoAudio: break;
  }
  return "Something went wrong with that voice message. Send it again, or type it instead. (ref V05)";
}

std::string noteNotReceived(const char* why) {
  const std::string w = why ? why : "";
  if (w == nimbus::orch::kMediaTooLarge) return kTooLong;
  if (w == nimbus::orch::kMediaLowMemory) return nimbus::orch::mediaRefusedReply(w, false);
  return "Couldn't receive that voice message. Send it again, or type it instead.";
}

bool noteTryAgain(const SttResult& r) {
  switch (r.kind) {
    case SttResult::Kind::Ok: return heardNothing(r.text);
    case SttResult::Kind::Http: return r.http <= 0 || r.http >= 500;
    case SttResult::Kind::NoNetwork:
    case SttResult::Kind::Busy:
    case SttResult::Kind::BadReply: return true;
    case SttResult::Kind::Refused:
    case SttResult::Kind::NoAudio: break;
  }
  return false;
}

}  // namespace nimbus::voice
