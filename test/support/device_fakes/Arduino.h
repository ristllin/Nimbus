#pragma once
// Host stand-in for the Arduino core, only what the device files a native test compiles whole need
// (lane E2-SPD1: the spend store driven against a file in a test directory). Time is the test's.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#define PROGMEM   // flash-resident data is ordinary data here

namespace devfake {
inline uint32_t& nowMs() { static uint32_t ms = 1000; return ms; }
}  // namespace devfake

inline uint32_t millis() { return devfake::nowMs(); }
inline void delay(uint32_t ms) { devfake::nowMs() += ms; }

class String {
 public:
  String() = default;
  String(const char* s) : s_(s ? s : "") {}
  String(const std::string& s) : s_(s) {}
  String(char c) : s_(1, c) {}
  String(int v) : s_(std::to_string(v)) {}
  String(unsigned v) : s_(std::to_string(v)) {}
  String(long v) : s_(std::to_string(v)) {}
  String(unsigned long v) : s_(std::to_string(v)) {}
  String(long long v) : s_(std::to_string(v)) {}
  String(unsigned long long v) : s_(std::to_string(v)) {}
  String(double v, unsigned decimals) {
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", (int)decimals, v);
    s_ = b;
  }
  const char* c_str() const { return s_.c_str(); }
  unsigned length() const { return (unsigned)s_.size(); }
  bool isEmpty() const { return s_.empty(); }
  String& operator+=(const String& o) { s_ += o.s_; return *this; }
  String& operator+=(const char* o) { s_ += o ? o : ""; return *this; }
  String& operator+=(char c) { s_ += c; return *this; }
  friend String operator+(String a, const String& b) { a += b; return a; }
  friend String operator+(String a, const char* b) { a += b; return a; }
  bool operator==(const String& o) const { return s_ == o.s_; }
  bool operator==(const char* o) const { return s_ == (o ? o : ""); }
  bool operator!=(const String& o) const { return s_ != o.s_; }
  char operator[](unsigned i) const { return i < s_.size() ? s_[i] : 0; }
  bool startsWith(const String& p) const { return s_.rfind(p.s_, 0) == 0; }
  int indexOf(char c) const { const size_t i = s_.find(c); return i == std::string::npos ? -1 : (int)i; }
  int indexOf(const char* p) const { const size_t i = s_.find(p); return i == std::string::npos ? -1 : (int)i; }
  String substring(unsigned a, unsigned b = ~0u) const { return a >= s_.size() ? String() : String(s_.substr(a, b == ~0u ? std::string::npos : b - a)); }
  void trim() {
    const size_t a = s_.find_first_not_of(" \t\r\n");
    const size_t b = s_.find_last_not_of(" \t\r\n");
    s_ = a == std::string::npos ? std::string() : s_.substr(a, b - a + 1);
  }
  long toInt() const { return std::strtol(s_.c_str(), nullptr, 10); }
  const std::string& std() const { return s_; }
  // ArduinoJson writes and reads it as it does a std::string.
  using const_iterator = std::string::const_iterator;
  const_iterator begin() const { return s_.begin(); }
  const_iterator end() const { return s_.end(); }
  size_t write(uint8_t c) { s_ += (char)c; return 1; }
  size_t write(const uint8_t* b, size_t n) { s_.append((const char*)b, n); return n; }

 private:
  std::string s_;
};

struct FakeSerial {
  void print(const char*) {}
  void println(const char*) {}
  int printf(const char*, ...) { return 0; }
};
inline FakeSerial Serial;
