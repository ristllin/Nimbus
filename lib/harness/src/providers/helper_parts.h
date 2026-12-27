#pragma once
#include <ArduinoJson.h>

#include <string>

#include "nimbus/harness/fabric.h"
#include "nimbus/harness/http.h"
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

// After serialization. False (logged) when a mark is not there: the request would name a file that it does not carry.
bool splice(std::string& body, const Directive& d, BodySplices& out);
// The characters a request without a usage answer is counted by: its body and its texts.
size_t requestChars(const std::string& body, const BodySplices& splices);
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
inline bool splice(std::string&, const Directive&, BodySplices&) { return true; }
inline size_t requestChars(const std::string& body, const BodySplices&) { return body.size(); }
#endif

}  // namespace helperparts
}  // namespace providers
}  // namespace agent
