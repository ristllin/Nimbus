#pragma once
// tg_message_body - the body of the device's sendMessage (src/agent/telegram.cpp, writeMessage), here so that a test on a
// computer sees its bytes (test_tg_hooks).
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace nimbus {
namespace net {

// One message as a form, written in pieces: its head, then the text, percent-encoded as it goes out (no large block of the
// fragmented heap). The head and one chunk of the text, 96 bytes each, are all it holds.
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
    size_t n = (size_t)headLen_ + kTextLen;
    for (const char* p = text; *p; ++p) n += *p == ' ' || safe(*p) ? 1 : 3;
    return n;
  }

  // False when `sock` did not take every byte.
  template <class Sock>
  bool write(Sock& sock, const char* text) const {
    return put(sock, head_, (size_t)headLen_) && writeText(sock, text);
  }

 private:
  static constexpr size_t kTextLen = 6;   // "&text="

  static bool safe(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
  }
  template <class Sock>
  static bool put(Sock& sock, const char* s, size_t n) {
    return sock.write((const uint8_t*)s, n) == n;
  }
  template <class Sock>
  static bool writeText(Sock& sock, const char* text) {
    static const char hex[] = "0123456789ABCDEF";
    char buf[96] = "&text=";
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
