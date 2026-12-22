#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

#include "nimbus/tg_archive.h"   // Reader, Source, Fs: the card and the download, as the archive sees them

// tg_item - an inbound photo, file or voice note brought into memory once (lane E2-LAT3, the new engine).
//
// It used to be copied into the device's internal flash and read back five times (its hash, the head's image, the file
// store, the chat's own copy twice), about 1.3 s for a photo of 82 KB and as much wear of the flash. One block in PSRAM
// serves them all: read once from the card when the archive holds the very file already, else downloaded into it. A card
// that refuses the read is asked no more: the item is downloaded. With no block that large the caller goes the old way
// over a file (NoMemory). Portable; the device's halves are src/agent/tg_archive.cpp and telegram.cpp.
namespace nimbus::net {

struct ItemMem {
  void* (*alloc)(size_t bytes);
  void (*release)(void* p);
};
struct TgItem {
  uint8_t* data = nullptr;   // the caller's to release
  size_t   len = 0;
};
enum class ItemGot : uint8_t { Ok, TooLarge, NoMemory, Failed };
struct ItemAsk {
  std::string held;     // the archive's own file of this item on the card ("": it holds none)
  std::string fileId;   // Telegram's name for it
  size_t      cap;      // this many bytes or more are too large
  ItemMem     mem;
};

constexpr size_t kItemSlice = 16 * 1024;   // one read: the card's lock is held for one slice, never for the file

// Bytes in memory, read as a file is.
class BytesReader : public tgarc::Reader {
 public:
  BytesReader(const uint8_t* data, size_t len) : at_(data), left_(len) {}
  int read(uint8_t* out, size_t cap) override {
    const size_t n = std::min(cap, left_);
    if (n) std::memcpy(out, at_, n);
    at_ += n;
    left_ -= n;
    return (int)n;
  }

 private:
  const uint8_t* at_;
  size_t         left_;
};

// `r` (a Reader or a Source) into one block of `size` bytes. All of them, or nothing kept. With `exact` false `size` is
// only the most there may be, and what came is the item.
template <class R>
ItemGot readItem(R& r, size_t size, bool exact, const ItemMem& mem, TgItem& out) {
  out = TgItem{};
  uint8_t* p = static_cast<uint8_t*>(mem.alloc(size));
  if (!p) return ItemGot::NoMemory;
  size_t at = 0;
  int n = 1;
  while (at < size && (n = r.read(p + at, std::min(kItemSlice, size - at))) > 0) at += (size_t)n;
  if (n < 0 || !at || (exact && at != size) || (!exact && at == size)) {
    mem.release(p);
    return !exact && at == size ? ItemGot::TooLarge : ItemGot::Failed;
  }
  out.data = p;
  out.len = at;
  return ItemGot::Ok;
}

// The archive's own file.
inline ItemGot heldItem(tgarc::Fs& card, const ItemAsk& ask, TgItem& out) {
  const int64_t size = ask.held.empty() ? -1 : card.size(ask.held);
  if (size <= 0) return ItemGot::Failed;
  if ((uint64_t)size >= ask.cap) return ItemGot::TooLarge;
  std::unique_ptr<tgarc::Reader> r = card.openRead(ask.held);
  return r ? readItem(*r, (size_t)size, true, ask.mem, out) : ItemGot::Failed;
}

// Telegram's file: twice at most (a download cut short is fetched again whole, never kept as a part).
inline ItemGot downloadItem(tgarc::Source& src, const ItemAsk& ask, TgItem& out) {
  ItemGot got = ItemGot::Failed;
  for (int t = 0; t < 2 && got == ItemGot::Failed; ++t) {
    const tgarc::OpenResult o = src.open(ask.fileId, 0);
    const bool known = o.total > 0;
    if (o.ok && known && (uint64_t)o.total >= ask.cap) got = ItemGot::TooLarge;
    else if (o.ok) got = readItem(src, known ? (size_t)o.total : ask.cap, known, ask.mem, out);
    src.close();
    if (o.permanent) break;
  }
  return got;
}

// Both, in that order.
inline ItemGot bringItem(tgarc::Fs& card, tgarc::Source& src, const ItemAsk& ask, TgItem& out) {
  const ItemGot got = heldItem(card, ask, out);
  return got == ItemGot::Failed ? downloadItem(src, ask, out) : got;
}

}  // namespace nimbus::net
