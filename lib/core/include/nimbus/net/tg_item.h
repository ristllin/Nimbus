#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "nimbus/tg_archive.h"   // Reader, Source, Fs: the card and the download, as the archive sees them

// tg_item - an inbound photo, file or voice note brought into memory once (lane E2-LAT3, the new engine).
//
// It used to be copied into the device's internal flash and read back five times (its hash, the head's image, the file
// store, the chat's own copy twice), about 1.3 s for a photo of 82 KB and as much wear of the flash. It is downloaded
// into one block in PSRAM now, and that block serves them all. Portable; the device's half is src/agent/telegram.cpp.
namespace nimbus::net {

struct ItemMem {
  void* (*alloc)(size_t bytes);
  void (*release)(void* p);
};
struct TgItem {
  uint8_t* data = nullptr;   // the caller's to release
  size_t   len = 0;
};
enum class ItemGot : uint8_t { Ok, TooLarge, NoMemory, Failed, Stopped };
struct ItemAsk {
  std::string fileId;   // Telegram's name for it
  size_t      cap;      // this many bytes or more are too large
  ItemMem     mem;
  bool (*stop)() = nullptr;   // asked before each slice: true ends it, with nothing kept and no second try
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

// A block into a file, `put` being the file's write: in slices, for which the card takes one command each where a small
// buffer costs it one for every 4 KB. The bytes that landed.
template <class Put>
size_t putItem(const uint8_t* data, size_t len, Put put) {
  size_t at = 0;
  for (size_t n = 1; n && at < len; at += n) n = put(data + at, std::min(kItemSlice, len - at));
  return at;
}

// `r` (a Reader or a Source) into one block of `size` bytes. All of them, or nothing kept. With `exact` false `size` is
// only the most there may be, and what came is the item.
template <class R>
ItemGot readItem(R& r, size_t size, bool exact, const ItemAsk& ask, TgItem& out) {
  out = TgItem{};
  uint8_t* p = static_cast<uint8_t*>(ask.mem.alloc(size));
  if (!p) return ItemGot::NoMemory;
  size_t at = 0;
  bool stopped = false;
  for (int n = 1; n > 0 && at < size && !stopped;) {
    if (ask.stop && ask.stop()) stopped = true;
    else if ((n = r.read(p + at, std::min(kItemSlice, size - at))) > 0) at += (size_t)n;
    else if (n < 0) at = 0;
  }
  const bool full = at == size;
  if (stopped || !at || full != exact) {
    ask.mem.release(p);
    return stopped ? ItemGot::Stopped : full ? ItemGot::TooLarge : ItemGot::Failed;
  }
  out.data = p;
  out.len = at;
  return ItemGot::Ok;
}

// Telegram's file: twice at most (a download cut short is fetched again whole, never kept as a part).
inline ItemGot downloadItem(tgarc::Source& src, const ItemAsk& ask, TgItem& out) {
  ItemGot got = ItemGot::Failed;
  for (int t = 0; t < 2 && got == ItemGot::Failed; ++t) {
    const tgarc::OpenResult o = src.open(ask.fileId, 0);
    const bool known = o.total > 0;
    if (o.ok && known && (uint64_t)o.total >= ask.cap) got = ItemGot::TooLarge;
    else if (o.ok) got = readItem(src, known ? (size_t)o.total : ask.cap, known, ask, out);
    src.close();
    if (o.permanent) break;
  }
  return got;
}

// The items of a page that is still held (tg_settle.h), brought in while it waits: the wait costs the reply nothing then.
// One a poll cycle, each asked for once: what did not come is fetched again when its turn is made.
class ItemShelf {
 public:
  static constexpr size_t kMaxBytes = 1024 * 1024;   // no further item once it holds this much
  explicit ItemShelf(ItemMem mem) : mem_(mem) {}
  ~ItemShelf() { clear(); }
  ItemShelf(const ItemShelf&) = delete;
  ItemShelf& operator=(const ItemShelf&) = delete;
  // The next item of `page` to bring in: the first `wanted` one not asked for yet (null: none, or enough is held).
  template <class Wanted>
  const tg::Update* next(const std::vector<tg::Update>& page, Wanted wanted) const {
    if (bytes_ >= kMaxBytes) return nullptr;
    for (const tg::Update& u : page)
      if (!u.attachment.fileId.empty() && at(u.updateId) == kept_.size() && wanted(u)) return &u;
    return nullptr;
  }
  void put(int32_t updateId, const TgItem& item) {   // with no data: asked for, did not come
    kept_.push_back({updateId, item});
    bytes_ += item.len;
  }
  // The caller's from now on; false: not here.
  bool take(int32_t updateId, TgItem& out) {
    const size_t i = at(updateId);
    if (i == kept_.size() || !kept_[i].item.data) return false;
    out = kept_[i].item;
    kept_[i].item = TgItem{};
    bytes_ -= out.len;
    return true;
  }
  void clear() {
    for (const Kept& k : kept_)
      if (k.item.data) mem_.release(k.item.data);
    kept_.clear();
    bytes_ = 0;
  }

 private:
  struct Kept {
    int32_t updateId;
    TgItem  item;
  };
  size_t at(int32_t updateId) const {
    size_t i = 0;
    while (i < kept_.size() && kept_[i].updateId != updateId) ++i;
    return i;
  }
  ItemMem           mem_;
  std::vector<Kept> kept_;
  size_t            bytes_ = 0;
};

}  // namespace nimbus::net
