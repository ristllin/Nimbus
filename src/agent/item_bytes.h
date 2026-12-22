#pragma once
#include <Arduino.h>
#include <LittleFS.h>

#include "nimbus/net/tg_item.h"

// item_bytes - an inbound item (a photo, a file, a voice note, a recording) as those who keep, hash or send it read it:
// a block in memory (lane E2-LAT3: one read of the card, no copy on the internal flash), else a staging file on
// LittleFS. A plain path is the file, so a caller with a file passes its path as before.
namespace agent {

struct ItemBytes {
  const char*    path = nullptr;   // on LittleFS, when `data` is null
  const uint8_t* data = nullptr;
  size_t         len = 0;
  ItemBytes(const char* lfsPath) : path(lfsPath) {}   // implicit on purpose
  ItemBytes(const uint8_t* d, size_t n) : data(d), len(n) {}
};

// Reads it from the start. The block or the file must outlive the reader.
class ItemReader {
 public:
  explicit ItemReader(const ItemBytes& b) : mem_(b.data, b.len), data_(b.data), len_(b.len), ok_(b.data != nullptr) {
    if (ok_ || !b.path || !b.path[0]) return;
    f_ = LittleFS.open(b.path, FILE_READ);
    ok_ = static_cast<bool>(f_);
    if (ok_) len_ = f_.size();
  }
  ~ItemReader() {
    if (f_) f_.close();
  }
  explicit operator bool() const { return ok_; }
  size_t size() const { return len_; }
  const uint8_t* data() const { return data_; }   // null: a file
  int read(uint8_t* out, size_t cap) { return f_ ? (int)f_.read(out, cap) : mem_.read(out, cap); }

 private:
  nimbus::net::BytesReader mem_;
  const uint8_t* data_;
  File   f_;
  size_t len_;
  bool   ok_;
};

// The item `src` was made for, not read yet, into `dst`; the bytes that landed. A staging file goes through a small buffer.
__attribute__((noinline)) inline size_t writeItem(ItemReader& src, File& dst) {
  if (src.data()) return nimbus::net::putItem(src.data(), src.size(), [&](const uint8_t* d, size_t n) { return dst.write(d, n); });
  size_t at = 0;
  uint8_t buf[512];
  for (int n; (n = src.read(buf, sizeof buf)) > 0; at += (size_t)n)
    if ((int)dst.write(buf, n) != n) break;
  return at;
}

}  // namespace agent
