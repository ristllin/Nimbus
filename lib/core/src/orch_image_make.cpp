// orch_image_make - a picture over the ability table (lane E2-ABL1, design v6.5.0 B4): its request, its answer and what
// one without a usage counts. Pure; the device's socket (src/agent/adapters/image_make.cpp) and the hosted Nimbus send
// it. Engine-2 images and the host only (tools/engine/engine2_only.txt).
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "nimbus/orch/image_gen.h"

namespace nimbus {
namespace orch {

namespace {

// OpenAI's page of ended models (Dec 2026): everything before gpt-image-2.
constexpr const char* kEnded[] = {"gpt-image-1",   "gpt-image-1-mini",          "dall-e-2",
                                  "dall-e-3",      "gpt-image-1.5",             "gpt-image-1.5-2025-12-16",
                                  "chatgpt-image-latest"};

int b64Value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  return c == '+' ? 62 : c == '/' ? 63 : -1;
}

// The JSON string that starts at `from` (past its opening quote), decoded. "" when its end is missing: half a picture
// is none.
std::string decoded(const std::string& body, size_t from) {
  const size_t end = body.find('"', from);
  std::string out;
  if (end == std::string::npos) return out;
  out.reserve((end - from) / 4 * 3 + 3);
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = from; i < end; ++i) {
    const int v = b64Value(body[i]);
    if (v < 0) continue;   // padding, or the backslash of an escaped slash
    acc = (acc << 6) | uint32_t(v);
    bits += 6;
    if (bits < 8) continue;
    bits -= 8;
    out += char((acc >> bits) & 0xFF);
  }
  return out;
}

size_t pictureAt(const std::string& body) {   // past the opening quote of "b64_json"'s value, whatever the spacing
  static const char kField[] = "\"b64_json\"";
  const size_t key = body.find(kField);
  const size_t colon = key == std::string::npos ? key : body.find(':', key + sizeof(kField) - 1);
  const size_t quote = colon == std::string::npos ? colon : body.find_first_not_of(" \t\r\n", colon + 1);
  return quote == std::string::npos || body[quote] != '"' ? std::string::npos : quote + 1;
}

}  // namespace

AbilityRoute imageRouteFor(AbilityRoute route, const std::string& model) {
  const bool ended = std::any_of(std::begin(kEnded), std::end(kEnded), [&](const char* m) { return model == m; });
  if (!model.empty() && !ended && route.who != Who::Cumulo) route.model = model;
  return route;
}

bool eachImageRoute(const AbilityView& v, const std::string& asked, const std::function<Tried(const AbilityRoute&)>& one) {
  const AbilityRoute row = abilityRoute(Ability::ImageMake, v);
  const AbilityRoute named = imageRouteFor(row, asked);
  if (!named.known || named.model == row.model) return eachRoute(Ability::ImageMake, v, one);
  const Tried first = one(named);
  if (first.ok || !nextAttempt(first.status, first.code)) return false;
  return eachRoute(Ability::ImageMake, v, [&](const AbilityRoute& r) { return r.model == asked ? first : one(r); });
}

std::string imageQuality(const AbilityRoute& route, const std::string& asked) {
  for (const char* q : {"low", "medium", "high"})
    if (asked == q) return asked;
  return route.extra.empty() ? std::string("medium") : route.extra;
}

namespace {
constexpr char kDigits[] = "0123456789";
// Where the ratio in `s` begins ("16:9", "16 : 9"), or its first digit: a colon is one's only with a number on both sides.
size_t numbersAt(const std::string& s) {
  for (size_t colon = s.find(':'); colon != std::string::npos; colon = s.find(':', colon + 1)) {
    const size_t left = s.find_last_not_of(": ", colon), right = s.find_first_not_of(' ', colon + 1);
    if (left == std::string::npos || right == std::string::npos) continue;
    if (std::isdigit((unsigned char)s[left]) && std::isdigit((unsigned char)s[right])) return s.find_last_not_of(kDigits, left) + 1;
  }
  return s.find_first_of(kDigits);
}
}  // namespace

const char* imageSizeFor(const std::string& size) {
  static const struct { char word[11]; bool wide; } kWords[] = {
      {"landscape", true}, {"wide", true}, {"horizontal", true}, {"portrait", false}, {"tall", false}, {"vertical", false}};
  if (size == "auto") return "auto";
  std::string asked = size;
  for (char& c : asked) c |= 0x20;   // a letter's small form; digits and ':' stay
  int w = 1, h = 1;
  const size_t at = numbersAt(asked);   // a ratio counts before any other number ("1080p 9:16")
  const size_t gap = asked.find_first_not_of(kDigits, at), next = asked.find_first_of(kDigits, gap);
  if (at != std::string::npos && next != std::string::npos) {   // two numbers, whatever stands between them
    w = std::min(std::atoi(asked.substr(at, 5).c_str()), 9999);
    h = std::min(std::atoi(asked.substr(next, 5).c_str()), 9999);
  } else {
    for (const auto& k : kWords)
      if (asked.find(k.word) != std::string::npos) (k.wide ? w : h) = 2;
  }
  // Nearer to 3:2 than to a square from the ratio of their middle on (the root of 1.5).
  return 2 * w * w > 3 * h * h ? "1536x1024" : 2 * h * h > 3 * w * w ? "1024x1536" : "1024x1024";
}

std::string imageRequestBody(const AbilityRoute& route, const std::string& prompt, const std::string& size,
                             const std::string& quality) {
  ArduinoJson::JsonDocument d;
  d["model"] = route.model;
  d["prompt"] = prompt;
  d["n"] = 1;
  d["size"] = imageSizeFor(size);
  d["quality"] = imageQuality(route, quality);
  d["output_format"] = "jpeg";
  d["output_compression"] = 85;
  std::string out;
  nimbus::serializeStrictJson(d, out);
  return out;
}

ImageAnswer parseImageAnswer(const std::string& body) {
  ImageAnswer a;
  const size_t at = pictureAt(body);
  if (at != std::string::npos) a.bytes = decoded(body, at);
  ArduinoJson::JsonDocument filter, d;
  filter["usage"] = true;   // the picture itself is never copied into the document
  if (!deserializeJson(d, body, ArduinoJson::DeserializationOption::Filter(filter)) &&
      d["usage"].is<ArduinoJson::JsonObjectConst>())
    serializeJson(d["usage"], a.usageJson);
  if (!a.ok() && body.size() < 4096) a.errorCode = refusalCode(body);   // longer: a picture that was cut
  return a;
}

uint64_t routedImageMicro(const std::string& model, const std::string& quality) {
  const size_t slash = model.rfind('/');
  const std::string bare = slash == std::string::npos ? model : model.substr(slash + 1);
  const bool v25 = !bare.compare(0, 14, "gpt-image-2.5-"), v26 = !bare.compare(0, 14, "gpt-image-2.6-");
  if (!v25 && !v26) return 250000;   // gpt-image-2 at high is 210,720
  if (quality != "low" && quality != "medium") return 52680;   // 1,756 output tokens at 30 USD a million
  if (v25) return 13200;
  return quality == "low" ? 24720 : 43500;
}

}  // namespace orch
}  // namespace nimbus
