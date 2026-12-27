#pragma once
#include <ArduinoJson.h>

#include <string>

#include "nimbus/json_strict.h"
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/orch/ability_route.h"
#endif

// image_gen - the OpenAI image-generation wire, as pure portable helpers so the
// device adapter (src/agent/adapters/image_gen.cpp) and the host test agree on
// exactly one request shape. Response is always requested as base64 (never a URL
// to re-fetch) and stream-decoded to SD by the adapter - the device never holds
// a whole PNG in its ~266 KB internal heap.

namespace nimbus {
namespace orch {

// Normalize a requested size to one the model actually accepts, defaulting to the
// universally valid 1024x1024. gpt-image-1 (the default) takes 1024x1024 /
// 1536x1024 / 1024x1536 / auto; dall-e-3 takes 1024x1024 / 1792x1024 / 1024x1792;
// dall-e-2 takes 256x256 / 512x512 / 1024x1024. An unknown/blank size (or a size
// the model would 400 on) collapses to 1024x1024 rather than failing the call.
inline std::string normalizeImageSize(const std::string& model,
                                      const std::string& size) {
  if (model == "dall-e-2") {
    if (size == "256x256" || size == "512x512" || size == "1024x1024") return size;
    return "1024x1024";
  }
  if (model == "dall-e-3") {
    if (size == "1024x1024" || size == "1792x1024" || size == "1024x1792") return size;
    return "1024x1024";
  }
  // gpt-image-1 (and the default): square / landscape / portrait / auto.
  if (size == "1024x1024" || size == "1536x1024" || size == "1024x1536" || size == "auto")
    return size;
  return "1024x1024";
}

// Build POST /v1/images/generations body. `model` blank => gpt-image-1: it returns
// base64 image data NATIVELY, which the device streams straight to SD. dall-e-*
// only emit base64 via a `response_format` param the current API now REJECTS
// (400 "Unknown parameter: 'response_format'"), and otherwise return a URL this
// one-TLS-slot device can't re-fetch - so gpt-image-1 is the supported model and
// `response_format` is never sent. `quality` (gpt-image-1 only) defaults to "low":
// fast, small, and cheap - the right tier for a device that streams the whole PNG
// to SD over a single TLS socket with a bounded deadline.
inline std::string imageGenRequestBody(const std::string& prompt,
                                       const std::string& model,
                                       const std::string& size,
                                       const std::string& quality = "") {
  const std::string m = model.empty() ? std::string("gpt-image-1") : model;
  ArduinoJson::JsonDocument doc;
  doc["model"] = m;
  doc["prompt"] = prompt;
  doc["n"] = 1;
  doc["size"] = normalizeImageSize(m, size);
  // dall-e-* use a different quality vocabulary (standard/hd), so only set the
  // low/medium/high tier for gpt-image-1.
  if (m == "gpt-image-1") doc["quality"] = quality.empty() ? std::string("low") : quality;
  std::string out;
  nimbus::serializeStrictJson(doc, out);
  return out;
}

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
// Lane E2-ABL1 (design v6.5.0 B4): a picture over the ability table, for the device and the hosted Nimbus.
struct ImageAnswer {
  std::string bytes;      // the picture; "" when the answer holds none, or only a part of it
  std::string usageJson;  // the answer's usage object as sent ("" = none): what the meter counts
  std::string errorCode;  // the provider's or the router's error code
  bool ok() const { return !bytes.empty(); }
};
// The route with the picture model the assistant named: only with an own key, never over Cumulo, whose list names the
// one it has a price for. A model OpenAI ended (gpt-image-1, DALL-E) is never asked for: the route's own stands.
AbilityRoute imageRouteFor(AbilityRoute route, const std::string& model);
// eachRoute for a picture. A model the assistant named (`asked`) is asked for once and first; when it is not there, the
// table's rows follow with models of their own.
bool eachImageRoute(const AbilityView& v, const std::string& asked, const std::function<Tried(const AbilityRoute&)>& one);
// The quality asked for, else the route's, else medium.
std::string imageQuality(const AbilityRoute& route, const std::string& asked);
// The size asked for, else the nearest the models make (lane E2-SAY1): "1920x1080", "16:9" and "landscape" are
// 1536x1024; no size, or one that says nothing, is 1024x1024.
const char* imageSizeFor(const std::string& asked);
// The body of POST /v1/images/generations: one picture of the route's model, as a JPEG, in imageSizeFor's size.
std::string imageRequestBody(const AbilityRoute& route, const std::string& prompt, const std::string& size,
                             const std::string& quality);
// The kind of file asked for. The stored file's kind follows its bytes (plain/image_tool.h fileName).
inline const char* imageExt(const AbilityRoute&) { return "jpg"; }
// The whole answer: the picture out of its base64, else why there is none.
ImageAnswer parseImageAnswer(const std::string& body);
// What the limits count for a picture whose answer names no usage: the 2.5 and 2.6 families' own figures (an unknown
// quality as the highest), any other model 0.25 USD. `model` may carry its upstream ("openai/...").
uint64_t routedImageMicro(const std::string& model, const std::string& quality);
#endif

}  // namespace orch
}  // namespace nimbus
