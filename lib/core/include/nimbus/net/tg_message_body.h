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
class TgMessageForm {
 public:
  TgMessageForm(const char* chatId, bool html, int64_t replyTo) {
    const char* mode = html ? "&parse_mode=HTML" : "";
    headLen_ = replyTo > 0 ? std::snprintf(head_, sizeof head_, "chat_id=%s%s&reply_to_message_id=%lld", chatId, mode, (long long)replyTo)
                           : std::snprintf(head_, sizeof head_, "chat_id=%s%s", chatId, mode);
  }
  bool fits() const { return headLen_ > 0 && (size_t)headLen_ < sizeof head_; }

  // The Content-Length.
  size_t length(const char* text) const {
    size_t n = (size_t)headLen_ + kOptionLen + kTextLen;
    for (const char* p = text; *p; ++p) n += *p == ' ' || safe(*p) ? 1 : 3;
    return n;
  }

  // False when `sock` did not take every byte. In its caller's own frame, with put() and writeText(): on the device that is
  // writeMessage's, on the poll task's stack.
  template <class Sock>
  inline __attribute__((always_inline)) bool write(Sock& sock, const char* text) const {
    return put(sock, head_, (size_t)headLen_) && put(sock, kTgNoPreviewForm, kOptionLen) && writeText(sock, text);
  }

 private:
  static constexpr size_t kOptionLen = sizeof kTgNoPreviewForm - 1, kTextLen = sizeof "&text=" - 1;

  static bool safe(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
  }
  template <class Sock>
  static inline __attribute__((always_inline)) bool put(Sock& sock, const char* s, size_t n) {
    return sock.write((const uint8_t*)s, n) == n;
  }
  template <class Sock>
  static inline __attribute__((always_inline)) bool writeText(Sock& sock, const char* text) {
    const char* hex = "0123456789ABCDEF";
    char buf[96];
    std::memcpy(buf, "&text=", kTextLen);
    size_t n = kTextLen;
    for (const char* p = text; *p; ++p) {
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
    return put(sock, buf, n);
  }

  char head_[96];
  int headLen_;
};

}  // namespace net
}  // namespace nimbus
