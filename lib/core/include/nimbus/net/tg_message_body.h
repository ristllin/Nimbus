#pragma once
// tg_message_body - what every message says to Telegram beside its text, on a device and on a hosted Nimbus, and the body of
// the device's sendMessage (src/agent/telegram.cpp, writeMessage), here so that a test on a computer sees its bytes
// (test_tg_hooks; the hosted daemon's: nimbusd/tests/test_telegram.cpp).
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace nimbus {
namespace net {

// No link preview. For one, Telegram's servers open an address in the text by themselves, without a tap, and whoever runs that
// address reads what stands in it. The same option twice: a member of the hosted daemon's JSON, a field of the device's form.
inline constexpr char kTgNoPreviewJson[] = "\"link_preview_options\":{\"is_disabled\":true}";
inline constexpr char kTgNoPreviewForm[] = "&link_preview_options=%7B%22is_disabled%22%3Atrue%7D";

// One message as a form, written in pieces: its head, the option above, then the text, percent-encoded as it goes out (no
// large block of the fragmented heap). The head and one chunk of the text, 96 bytes each, are all it holds.
// `keyboard`: the buttons under it, as JSON (tg_buttons.h; lane E2-ASK2), or null. `edits`: not a new message but the new text of
// that one (editMessageText), whose buttons go when `keyboard` is null.
class TgMessageForm {
 public:
  TgMessageForm(const char* chatId, bool html, int64_t replyTo, const char* keyboard = nullptr, int64_t edits = 0)
      : keyboard_(keyboard && *keyboard ? keyboard : nullptr) {
    const char* mode = html ? "&parse_mode=HTML" : "";
    headLen_ = edits > 0 ? std::snprintf(head_, sizeof head_, "chat_id=%s%s&message_id=%lld", chatId, mode, (long long)edits)
             : replyTo > 0 ? std::snprintf(head_, sizeof head_, "chat_id=%s%s&reply_to_message_id=%lld", chatId, mode, (long long)replyTo)
                           : std::snprintf(head_, sizeof head_, "chat_id=%s%s", chatId, mode);
  }
  bool fits() const { return headLen_ > 0 && (size_t)headLen_ < sizeof head_; }

  // The Content-Length.
  size_t length(const char* text) const {
    return (size_t)headLen_ + kOptionLen + kTextLen + encoded(text) + (keyboard_ ? kKeyboardLen + encoded(keyboard_) : 0);
  }

  // False when `sock` did not take every byte. In its caller's own frame, with put() and writeText(): on the device that is
  // writeMessage's, on the poll task's stack.
  template <class Sock>
  inline __attribute__((always_inline)) bool write(Sock& sock, const char* text) const {
    return put(sock, head_, (size_t)headLen_) && put(sock, kTgNoPreviewForm, kOptionLen) && writeText(sock, text);
  }

 private:
  static constexpr char kText[] = "&text=", kKeyboard[] = "&reply_markup=";
  static constexpr size_t kOptionLen = sizeof kTgNoPreviewForm - 1, kTextLen = sizeof kText - 1, kKeyboardLen = sizeof kKeyboard - 1;

  static bool safe(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
  }
  static size_t encoded(const char* text) {
    size_t n = 0;
    for (const char* p = text; *p; ++p) n += *p == ' ' || safe(*p) ? 1 : 3;
    return n;
  }
  template <class Sock>
  static inline __attribute__((always_inline)) bool put(Sock& sock, const char* s, size_t n) {
    return sock.write((const uint8_t*)s, n) == n;
  }
  // The text, then the keyboard: one chunk of stack for both.
  template <class Sock>
  inline __attribute__((always_inline)) bool writeText(Sock& sock, const char* text) const {
    const char* hex = "0123456789ABCDEF";
    char buf[96];
    size_t n = 0;
    for (int field = 0; field < (keyboard_ ? 2 : 1); ++field) {
      const size_t key = field ? kKeyboardLen : kTextLen;
      if (n + key > sizeof buf) {
        if (!put(sock, buf, n)) return false;
        n = 0;
      }
      std::memcpy(buf + n, field ? kKeyboard : kText, key);
      n += key;
      for (const char* p = field ? keyboard_ : text; *p; ++p) {
        if (n > sizeof buf - 3) {
          if (!put(sock, buf, n)) return false;
          n = 0;
        }
        if (*p == ' ' || safe(*p)) {
          buf[n++] = *p == ' ' ? '+' : *p;
          continue;
        }
        buf[n++] = '%';
        buf[n++] = hex[(uint8_t)*p >> 4];
        buf[n++] = hex[(uint8_t)*p & 0xF];
      }
    }
    return put(sock, buf, n);
  }

  const char* keyboard_;
  char head_[96];
  int headLen_;
};

}  // namespace net
}  // namespace nimbus
