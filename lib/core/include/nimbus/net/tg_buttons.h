#pragma once
// tg_buttons - the buttons under a message that asks the owner, and what a tap on one carries (lane E2-ASK2). One small value:
// a queued message keeps its buttons however long it waits, and the keyboard is written from it when the message goes out.
// Portable; the device and the hosted daemon write the same bytes (test_plain_asks, nimbusd/tests/test_telegram.cpp).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace nimbus {
namespace net {

enum TgButtonSet : uint8_t {
  kTgYesNo = 1,      // "Approve", "Drop"
  kTgRun = 2,        // "Run it", "Drop it": an action that waits
  kTgShow = 4,       // "Show": there is more to read
  kTgInstead = 8,    // "Run this, drop the earlier one"
  kTgDrop = 16,      // "Drop it" alone: he has not read all of it yet
};

struct TgButtons {   // plain memory (a slot of the device's reply queue): make one with {}
  uint32_t n;      // the card's number; 0: no buttons
  char tag[9];     // the card's random tag, 8 characters
  uint8_t set;     // TgButtonSet
  bool any() const { return n != 0 && set != 0; }
};

// What one button carries: the answer, the number and the tag, nothing else (Telegram takes at most 64 bytes).
struct TgTapData {
  char answer = 0;   // 'a' yes, 'd' no, 's' show, 'i' yes and drop the earlier one
  uint32_t n = 0;
  std::string tag;
};

inline std::string tgTapData(char answer, const TgButtons& b) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%c%lu:%s", answer, (unsigned long)b.n, b.tag);
  return buf;
}

// False: not one of ours.
inline bool parseTgTapData(const std::string& data, TgTapData& out) {
  const size_t colon = data.find(':');
  if (data.size() > 40 || colon == std::string::npos || colon < 2 || colon > 11 || data.size() != colon + 9) return false;
  out.answer = data[0];
  if (!std::strchr("adsi", out.answer)) return false;
  for (size_t i = 1; i < colon; ++i)
    if (data[i] < '0' || data[i] > '9') return false;
  const unsigned long long n = std::strtoull(data.c_str() + 1, nullptr, 10);
  if (n == 0 || n > 0xFFFFFFFFull) return false;
  out.n = (uint32_t)n;
  out.tag = data.substr(colon + 1);
  return true;
}

// A value of an address, percent-encoded.
inline std::string tgUrlValue(const std::string& s) {
  std::string out;
  for (const char c : s) {
    const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || std::strchr("-_.~", c);
    if (safe && c) {
      out += c;
      continue;
    }
    out += '%';
    out += "0123456789ABCDEF"[(uint8_t)c >> 4];
    out += "0123456789ABCDEF"[(uint8_t)c & 15];
  }
  return out;
}

// What answers a tap (answerCallbackQuery): the query's own number and the small line on the button, cut where the address
// would get too long for the device's request. "" when the number is none.
inline std::string tgTapAnswer(const std::string& queryId, const std::string& toast) {
  if (queryId.empty() || queryId.size() > 24 || queryId.find_first_not_of("0123456789-") != std::string::npos) return std::string();
  const std::string text = tgUrlValue(toast);
  return "callback_query_id=" + queryId + (text.empty() || text.size() > 220 ? std::string() : "&text=" + text);
}

// The reply_markup JSON of these buttons: "" with none.
inline std::string tgKeyboardJson(const TgButtons& b) {
  if (!b.any()) return std::string();
  const auto one = [&b](const char* text, char answer) {
    return std::string("{\"text\":\"") + text + "\",\"callback_data\":\"" + tgTapData(answer, b) + "\"}";
  };
  const bool run = b.set & kTgRun;
  std::string rows;
  if (b.set & (kTgYesNo | kTgRun)) rows = "[" + one(run ? "Run it" : "Approve", 'a') + "," + one(run ? "Drop it" : "Drop", 'd') + "]";
  if (b.set & kTgDrop) rows = "[" + one("Drop it", 'd') + "]";
  if (b.set & kTgInstead) rows += (rows.empty() ? "[" : ",[") + one("Run this, drop the earlier one", 'i') + "]";
  if (b.set & kTgShow) rows += (rows.empty() ? "[" : ",[") + one("Show", 's') + "]";
  return "{\"inline_keyboard\":[" + rows + "]}";
}

}  // namespace net
}  // namespace nimbus
