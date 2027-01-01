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
};

struct TgButtons {
  uint32_t n = 0;       // the card's number; 0: no buttons
  char tag[9] = "";     // the card's random tag, 8 characters
  uint8_t set = 0;      // TgButtonSet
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

// The reply_markup JSON of these buttons: "" with none.
inline std::string tgKeyboardJson(const TgButtons& b) {
  if (!b.any()) return std::string();
  const auto one = [&b](const char* text, char answer) {
    return std::string("{\"text\":\"") + text + "\",\"callback_data\":\"" + tgTapData(answer, b) + "\"}";
  };
  const bool run = b.set & kTgRun;
  std::string rows;
  if (b.set & (kTgYesNo | kTgRun)) rows = "[" + one(run ? "Run it" : "Approve", 'a') + "," + one(run ? "Drop it" : "Drop", 'd') + "]";
  if (b.set & kTgInstead) rows += (rows.empty() ? "[" : ",[") + one("Run this, drop the earlier one", 'i') + "]";
  if (b.set & kTgShow) rows += (rows.empty() ? "[" : ",[") + one("Show", 's') + "]";
  return "{\"inline_keyboard\":[" + rows + "]}";
}

}  // namespace net
}  // namespace nimbus
