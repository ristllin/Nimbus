#pragma once
// Host stand-in for LittleFS over a real directory (lane E2-SPD1's spend store test): a path is taken
// under `root`, and `failOpen` makes an open of an existing file fail (the unreadable-file case).
#include <Arduino.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

#define FILE_READ "r"
#define FILE_WRITE "w"

class File {
 public:
  File() = default;
  File(const std::string& path, bool write) : path_(path), write_(write) {
    if (!write) {
      std::ifstream in(path, std::ios::binary);
      std::stringstream ss;
      ss << in.rdbuf();
      body_ = ss.str();
    }
    ok_ = true;
  }
  explicit operator bool() const { return ok_; }
  size_t size() const { return body_.size(); }
  String readString() { return String(body_); }
  int read(uint8_t* out, size_t max) {
    const size_t n = std::min(max, body_.size() - at_);
    std::memcpy(out, body_.data() + at_, n);
    at_ += n;
    return (int)n;
  }
  size_t write(const uint8_t* b, size_t n) { body_.append((const char*)b, n); return n; }
  size_t print(const char* s) { body_ += s; return std::strlen(s); }
  void close() {
    if (ok_ && write_) {
      std::ofstream out(path_, std::ios::binary | std::ios::trunc);
      out << body_;
    }
    ok_ = false;
  }

 private:
  std::string path_;
  std::string body_;
  size_t at_ = 0;
  bool write_ = false;
  bool ok_ = false;
};

struct FakeLittleFS {
  std::string root;
  std::set<std::string> failOpen;   // device paths whose open fails while they exist
  int opens = 0;                    // every open asked
  std::string at(const char* p) const { return root + p; }
  bool exists(const char* p) const { return std::filesystem::exists(at(p)); }
  bool mkdir(const char* p) { std::error_code ec; std::filesystem::create_directories(at(p), ec); return !ec; }
  bool remove(const char* p) { std::error_code ec; return std::filesystem::remove(at(p), ec); }
  bool rename(const char* a, const char* b) { std::error_code ec; std::filesystem::rename(at(a), at(b), ec); return !ec; }
  File open(const char* p, const char* mode = "r") {
    ++opens;
    const bool write = mode && mode[0] == 'w';
    if (!write && (!exists(p) || failOpen.count(p))) return File();
    return File(at(p), write);
  }
};
inline FakeLittleFS LittleFS;
