#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

// read_bounce - small reads through a buffer the reader can fill directly (lane E2-LAT2).
//
// The flash driver reads straight into internal memory only. For a destination in PSRAM it takes a buffer from the
// internal heap for every single read, and looks for the largest free block first: a walk over the whole heap, 210 of
// the 264 us a 128-byte read took on a board (54 us into internal memory). The file system's own buffers are in PSRAM
// (main.cpp's malloc threshold), and a turn makes about 17,000 such reads. So its reads go through one small internal
// buffer here, and are copied on.
//
// A read over kWorth goes direct: by then one walk is cheaper than the pieces.
//
// One user at a time: the caller's own lock keeps readers apart (the file system's), and `busy_` makes sure of it: a
// second reader is not made to wait, it reads the way it did before.
// Portable (host-tested in test_read_bounce); src/sys/lfs_read_bounce.cpp is the device's use.
namespace nimbus::sys {

template <size_t kBytes>
class ReadBounce {
 public:
  static constexpr size_t kWorth = 4 * kBytes;

  // Reads `n` bytes at `off` into `dst`: `read(off, buffer, bytes)` answers 0, or an error that ends the read and is
  // returned. More than kWorth, or the buffer in use: one direct read.
  template <class Read>
  int read(uint32_t off, void* dst, size_t n, Read&& read) {
    if (n > kWorth || busy_.exchange(true, std::memory_order_acquire)) return read(off, dst, n);
    int err = 0;
    for (size_t at = 0; at < n && !err; at += kBytes) {
      const size_t part = n - at < kBytes ? n - at : kBytes;
      err = read(off + static_cast<uint32_t>(at), buf_, part);
      if (!err) std::memcpy(static_cast<uint8_t*>(dst) + at, buf_, part);
    }
    busy_.store(false, std::memory_order_release);
    return err;
  }

 private:
  alignas(4) uint8_t buf_[kBytes] = {};   // initialized: a static one costs no constructor at the start
  std::atomic<bool> busy_{false};
};

}  // namespace nimbus::sys
