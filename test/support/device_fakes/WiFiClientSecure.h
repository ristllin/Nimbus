#pragma once
// Host stand-in for the TLS client (lane E2-ABL1's picture test): what is written is kept, what is read is a script, and
// the server closes at its end.
#include <Arduino.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "nimbus/net/tls_connect.h"   // kKeepTimeout
#include "sys/tls_resume.h"           // GoOn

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
  int read(uint8_t* out, size_t max) {
    const size_t n = std::min(max, size_t(available()));
    std::memcpy(out, script.data() + at, n);
    at += n;
    return int(n);
  }
  size_t print(const char* s) { return sent += s, std::strlen(s); }
  size_t print(const String& s) { return print(s.c_str()); }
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

// sys/net_util.h's three, answered by the test.
void tlsSetup(WiFiClientSecure& c);
void tlsClose(WiFiClientSecure& c);
bool connectHost(WiFiClientSecure& c, const char* host, int port);
bool connectHost(WiFiClientSecure& c, const char* host, int port, int32_t timeoutMs, nimbus::tlsresume::GoOn goOn);
