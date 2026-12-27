#pragma once
#include <ArduinoJson.h>

#include <string>

#include "nimbus/harness/fabric.h"
#include "nimbus/harness/http.h"
#include "nimbus/orch/reply_text.h"   // messagesContentText, chatContentText
#include "wire.h"

// helper_parts - the files of a helper's start in each provider's request (lane E2-SUB1, engine 2). INTERNAL to the provider
// files, like wire.h. Directive::instruction holds the typed brief with a mark for each text; a photo or a PDF is a part of its
// own, behind a line that names it, and the brief comes last. The bytes never become a JSON string: the request holds their
// marks, and splice() cuts them out of the finished body and records where the transport writes the bytes (http.h BodySplice).
// A start without photos and PDFs sends the brief as it always did, one string.
namespace agent {
namespace providers {
namespace helperparts {

enum class Wire : uint8_t { Anthropic, Responses, Chat, Conversations };

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// A photo or a PDF goes along: the user's content is a list of parts.
bool parted(const Directive& d);
// The parts: for each photo and PDF its line and its bytes' mark, then `brief`.
void putParts(ArduinoJson::JsonArray parts, const Directive& d, const std::string& brief, Wire w);
// `content` of a user message: the brief as a string, or the parts.
void putContent(ArduinoJson::JsonObject message, const Directive& d, const std::string& brief, Wire w);

// What the provider's sandbox needs said, into the brief of a helper: before its files' texts, which run to its end.
void hintBeforeTexts(std::string& brief, const Directive& d, const char* hint);

// After serialization. False (logged) when a mark is not there: the request would name a file that it does not carry.
bool splice(std::string& body, const Directive& d, BodySplices& out);
// The characters a request without a usage answer is counted by: its body and its texts.
size_t requestChars(const std::string& body, const BodySplices& splices);
// The predicted upload of the photos and PDFs on the device link, the assistant's own rule for its photos (plain_exchange.cpp
// photoUploadMs): 0 without one or on a server link. A service that runs the helper inside its request has one limit for both ways,
// so this goes on top of the answer's time.
uint32_t uploadMs(const BodySplices& splices);

// Step 3b: Claude's wire asks for a room for the answer. The model's own, as the head's (output_caps.h), inside `ms`: at 1,024
// tokens a report ended in the middle of a sentence and passed for a whole one.
uint32_t answerRoom(const Directive& d, const std::string& model, uint32_t ms);
// Why an answer is not whole, by the provider's own stop_reason or finish_reason; "" for one that is.
std::string cutBy(const Directive& d, const char* reason);
// The answer a poll finds: its text, then the `cut` bytes of cutBy()'s reason, as the note behind it, or as the error when nothing
// was written.
void putAnswer(ResultEnvelope& env, const std::string& kept, uint8_t cut);
#else   // engine 1 gives its helpers no photos: the requests as they always were
inline bool parted(const Directive&) { return false; }
inline void putContent(ArduinoJson::JsonObject message, const Directive&, const std::string& brief, Wire) {
  wire::putFieldStr(message["content"], brief, "the sub-agent task");
}
inline void putParts(ArduinoJson::JsonArray parts, const Directive&, const std::string& brief, Wire) {
  ArduinoJson::JsonObject t = parts.add<ArduinoJson::JsonObject>();
  t["type"] = "text";
  wire::putFieldStr(t["text"], brief, "the sub-agent task");
}
inline void hintBeforeTexts(std::string&, const Directive&, const char*) {}
inline bool splice(std::string&, const Directive&, BodySplices&) { return true; }
inline size_t requestChars(const std::string& body, const BodySplices&) { return body.size(); }
inline uint32_t uploadMs(const BodySplices&) { return 0; }
inline uint32_t answerRoom(const Directive&, const std::string&, uint32_t) { return 1024; }
inline std::string cutBy(const Directive&, const char*) { return std::string(); }
inline void putAnswer(ResultEnvelope& env, const std::string& kept, uint8_t) {
  env.state = JobState::Done;
  wire::ReplyWriter(env.reply, sizeof(env.reply)).append(kept);   // cut UTF-8-safe with the visible 16 KB marker
}
#endif

// The answer of a run that lives inside its one POST, on Claude's wire or as a chat completion; `cut` is cutBy()'s.
inline std::string answerOf(const Directive& d, const ArduinoJson::JsonDocument& out, bool claude, std::string& cut) {
  cut = cutBy(d, claude ? out["stop_reason"] | "" : out["choices"][0]["finish_reason"] | "");
  return claude ? nimbus::orch::messagesContentText(out["content"])
                : nimbus::orch::chatContentText(out["choices"][0]["message"]["content"]);
}

}  // namespace helperparts
}  // namespace providers
}  // namespace agent
