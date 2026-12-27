#pragma once
// Host stand-in for the TLS client (lane E2-ABL1's picture test): what is written is kept, what is read is a script, and
// the server closes at its end.
#include <Arduino.h>

#include <cstdarg>
#include <cstdio>
#include <string>

class WiFiClientSecure {
 public:
  std::string sent, script;
  size_t at = 0;
  bool open = false;
  void setHandshakeTimeout(unsigned long) {}
  void setConnectionTimeout(uint32_t) {}
  int available() const { return open ? int(script.size() - at) : 0; }
  bool connected() const { return open && at < script.size(); }
  int read() { return available() ? (unsigned char)script[at++] : -1; }
  size_t print(const char* s) { return sent += s, std::strlen(s); }
  size_t printf(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sent += buf;
    return size_t(n);
  }
};
