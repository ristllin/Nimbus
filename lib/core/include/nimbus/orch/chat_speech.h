#pragma once
// chat_speech - a text read aloud over OpenAI's chat address (lane E2-VOX651). OpenAI ends its speech models on 6 January
// 2027; an audio model over POST /v1/chat/completions is what stays on plain HTTPS. That model talks, it does not read: the
// instruction and the text as a JSON value keep it to the words (measured 1 January 2027: 8 of 8 texts word for word,
// texts that give orders among them), and what it says it said is compared with the text all the same.
// The sound is base64 inside the answer's JSON, always MP3. Pure: one copy for the device, which decodes the sound as it
// comes, and for a hosted Nimbus, which also reads what stands beside it (spokenAnswer, saidTheText: about 3 KB of a
// device's image, so not there). Engine-2 images and the host only (tools/engine/engine2_only.txt).
#include <ArduinoJson.h>

#include <string>

#include "nimbus/orch/seam_meter.h"   // SpeechUsage

namespace nimbus {
namespace orch {

// The request: the instruction, and the text as the one value of a JSON object. `model`: a table's id, no other text.
std::string chatSpeechBody(const std::string& model, const std::string& voice, const std::string& text);

// Whether an answer, read up to here (`head`: without its blanks), has just opened the text that is its sound: "data" of its
// "audio" object, and of no other one; `chat` false: Mistral's "audio_data".
bool atTheSound(const std::string& head, bool chat);

// A whole answer: its sound, and what stands beside it.
struct SpokenAnswer {
  std::string sound;    // MP3 as base64; "" = none
  std::string said;     // the words of the sound as the model wrote them down; "" = not known
  SpeechUsage usage;
};
SpokenAnswer spokenAnswer(ArduinoJson::JsonVariantConst answer);

// False when `said` is clearly not a reading of `text`: an answer to it, a refusal, half of it. A few other words are none
// of that in a text of six words or more, nor are "Dr." as "doctor" and a number in words. Nothing said that is known: true.
bool saidTheText(const std::string& text, const std::string& said);

}  // namespace orch
}  // namespace nimbus
