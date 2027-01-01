// orch_chat_speech - see nimbus/orch/chat_speech.h (lane E2-VOX651).
#include "nimbus/orch/chat_speech.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "nimbus/json_strict.h"

namespace nimbus {
namespace orch {

std::string chatSpeechBody(const std::string& model, const std::string& voice, const std::string& text) {
  std::string asData, body;
  {
    ArduinoJson::JsonDocument d;
    d["text"] = text;
    nimbus::serializeStrictJson(d, asData);
  }
  ArduinoJson::JsonDocument d;
  d["model"] = model;
  d["modalities"][0] = "text";
  d["modalities"][1] = "audio";
  d["audio"]["voice"] = voice;
  d["audio"]["format"] = "mp3";
  d["messages"][0]["role"] = "system";
  d["messages"][0]["content"] = kReadAloud;
  d["messages"][1]["role"] = "user";
  d["messages"][1]["content"] = asData;
  nimbus::serializeStrictJson(d, body);
  return body;
}

void JsonTextAt::inText(char c) {
  if (!escaped_ && c == '"') {
    text_ = false;
    return;
  }
  escaped_ = !escaped_ && c == '\\';
  if (word_.size() < 12) word_ += c;   // a longer one is no name looked for
}

bool JsonTextAt::feed(char c) {
  if (text_) {
    inText(c);
    return false;
  }
  switch (c) {
    case '"':
      if (value_ && at_ && depth_ == at_ && word_ == key_) return true;
      text_ = true;
      word_.clear();
      break;
    case ':':
      value_ = true;
      break;
    case '{':
      ++depth_;
      if (!at_ && (in_ ? value_ && word_ == in_ : depth_ == 1)) at_ = depth_;
      value_ = false;
      break;
    case '}':
    case ']':
      if (depth_ == at_) at_ = 0;
      --depth_;
      value_ = false;
      break;
    case '[':
      ++depth_;
      value_ = false;
      break;
    case ',':
      value_ = false;
      break;
    default:
      break;
  }
  return false;
}

SpokenAnswer spokenAnswer(ArduinoJson::JsonVariantConst d) {
  SpokenAnswer a;
  a.said = d["choices"][0]["message"]["audio"]["transcript"] | "";
  const ArduinoJson::JsonVariantConst u = d["usage"], details = u["completion_tokens_details"];
  const uint32_t all = u["completion_tokens"] | 0u;
  a.usage.textIn = u["prompt_tokens"] | 0u;
  a.usage.textOut = details["text_tokens"] | 0u;
  // What is not called text counts as sound, the dear one.
  a.usage.soundOut = std::max(details["audio_tokens"] | 0u, all > a.usage.textOut ? all - a.usage.textOut : 0u);
  return a;
}

SpokenAnswer spokenAnswer(const std::string& rest) {
  ArduinoJson::JsonDocument d;
  // What stood before the sound, as far as its objects go: with it the rest is whole JSON again.
  if (deserializeJson(d, "{\"choices\":[{\"message\":{\"audio\":{\"data\":\"\"" + rest)) return SpokenAnswer();
  return spokenAnswer(d.as<ArduinoJson::JsonVariantConst>());
}

namespace {

// One sign of UTF-8 at `i`, which moves behind it. A broken one counts as itself.
uint32_t signAt(const std::string& s, size_t& i) {
  const unsigned char c = (unsigned char)s[i++];
  const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
  uint32_t cp = more ? c & (0x3F >> more) : c;
  for (int k = 0; k < more && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; ++k) cp = cp << 6 | ((unsigned char)s[i++] & 0x3F);
  return cp;
}

enum class Sign : uint8_t { Letter, Digit, Alone, Skipped, Spoken, Between };

// Alone: of a script written without spaces (Thai, Chinese, Japanese), each sign a word of its own. Skipped: inside a
// word without being written everywhere (an apostrophe, Hebrew and Arabic vowel marks). Spoken: a mark that is read out.
Sign kindOf(uint32_t c) {
  if (c < 0x80) {
    if (c >= '0' && c <= '9') return Sign::Digit;
    if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') return Sign::Letter;
    if (c == '\'') return Sign::Skipped;
    return c && std::strchr("%&+=@/$#", int(c)) ? Sign::Spoken : Sign::Between;
  }
  if ((c >= 0x591 && c <= 0x5C7) || (c >= 0x64B && c <= 0x65F) || c == 0x2018 || c == 0x2019) return Sign::Skipped;
  if (c == 0x20AC || c == 0xA3 || c == 0xB0 || (c >= 0x1F000 && c < 0x20000)) return Sign::Spoken;   // euro, pound, degree, emoji
  if (c < 0xC0 || (c >= 0x2000 && c < 0x2E80) || (c >= 0x3000 && c < 0x3040) || (c >= 0xFE00 && c < 0x20000)) return Sign::Between;
  return c >= 0xE00 ? Sign::Alone : Sign::Letter;
}

struct Words {
  std::vector<uint32_t> at;   // each word as a number, in order; one with a digit is left out
  size_t room = 0;            // how many words it may take to say those and the marks
};

Words wordsOf(const std::string& s) {
  Words w;
  uint32_t hash = 0;
  bool digit = false;
  const auto end = [&] {
    if (digit) w.room += 5;
    else if (hash) w.at.push_back(hash);
    hash = 0;
    digit = false;
  };
  for (size_t i = 0; i < s.size();) {
    const uint32_t c = signAt(s, i);
    const Sign k = kindOf(c);
    if (k == Sign::Skipped) continue;
    if (k != Sign::Letter && k != Sign::Digit) end();
    if (k == Sign::Spoken) w.room += 2;
    if (k == Sign::Alone) w.at.push_back(c);
    digit = digit || k == Sign::Digit;
    if (k == Sign::Letter) hash = (hash ^ (c < 0x80 ? c | 0x20 : c)) * 16777619u + 1;
  }
  end();
  return w;
}

// How many words of `a` stand in `b` too, in the same order.
size_t inOrder(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
  std::vector<uint16_t> row(b.size() + 1);
  for (const uint32_t word : a) {
    uint16_t before = 0;   // the row above, one to the left
    for (size_t j = 0; j < b.size(); ++j) {
      const uint16_t above = row[j + 1];
      row[j + 1] = word == b[j] ? uint16_t(before + 1) : std::max(above, row[j]);
      before = above;
    }
  }
  return row.back();
}

}  // namespace

bool saidTheText(const std::string& text, const std::string& said) {
  if (said.empty()) return true;
  const Words t = wordsOf(text), s = wordsOf(said);
  const size_t few = 1 + t.at.size() / 6, more = few + t.room;
  if (s.at.size() > t.at.size() + more) return false;
  const size_t same = inOrder(t.at, s.at);
  return t.at.size() - same <= few && s.at.size() - same <= more;
}

}  // namespace orch
}  // namespace nimbus
