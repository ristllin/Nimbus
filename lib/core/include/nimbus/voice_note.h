#pragma once
#include <cstddef>
#include <string>

#include "nimbus/stt_result.h"

// voice_note - what the sender of a Telegram voice note reads when nobody could hear it (lane E2-IN1). The microphone's
// own lines (voice_flow.h) are for a hold on the button; here the same outcomes end with what a sender can do. Person-
// facing, never model-facing. Portable, Arduino-free, host-tested (test_voice_note_words).
namespace nimbus::voice {

// The longest note the device takes, in bytes: about 5 minutes of Telegram's speech.
inline constexpr size_t kNoteBytesMax = 1048576;

// While listening is paused: said before the download when it is known by then, and to anybody but the owner after it.
extern const char kNoteNotNow[];

// The line for a note that came whole and was not heard. `owner`: the device's owner, who can act on a key, a credit or a
// limit, and reads a refusal's own line; anybody else reads only that it does not work now.
std::string noteNotHeard(const SttResult& r, bool owner);
// The line for a note that did not come: `why` is the download's reason (media_label.h kMedia..., or its own words).
std::string noteNotReceived(const char* why);
// Whether the same note, sent at once again to the service, may be heard: never after a refusal, which stays one.
bool noteTryAgain(const SttResult& r);

}  // namespace nimbus::voice
