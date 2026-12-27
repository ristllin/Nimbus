#pragma once
// media_out - a file or photo on its way to a Telegram chat (lane E2-SAY1, ruling 693): what fits beside it as its
// caption, and one waiting item of the device's send queue, filled whole or refused. Nothing here cuts in silence: a
// caption over Telegram's limit comes back as the part that fits and the rest, which the caller sends as text.
// Portable and header-only; test/test_media_out.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace nimbus {
namespace net {

// Telegram's limit for a caption, in UTF-16 units, and the most bytes that many units take in UTF-8.
inline constexpr size_t kTgCaptionUnits = 1024;
inline constexpr size_t kTgCaptionBytes = kTgCaptionUnits * 3;

struct CaptionCut {
  std::string head;   // goes with the file
  std::string rest;   // goes after it, as text ("" when the caption fits)
};

namespace detail {
inline bool wordEnd(char c) { return c == ' ' || c == '\n'; }
// The bytes of `text` that fit into the limit, and in `space` the last word's end in the second half of them (0: none).
inline size_t captionFits(const std::string& text, size_t& space) {
  size_t units = 0, i = 0;
  space = 0;
  while (i < text.size()) {
    const unsigned char c = (unsigned char)text[i];
    const size_t len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    units += len == 4 ? 2 : 1;
    if (units > kTgCaptionUnits) return i;
    if (wordEnd(text[i]) && units > kTgCaptionUnits / 2) space = i;
    i += len;
  }
  return text.size();
}
}  // namespace detail

// Cut at a line's or a word's end in the second half of what fits, else between two characters. Only the white space at
// the cut is left out.
inline CaptionCut cutCaption(const std::string& text) {
  size_t space = 0;
  const size_t fits = detail::captionFits(text, space);
  if (fits >= text.size()) return {text, std::string()};
  const size_t cut = detail::wordEnd(text[fits]) || !space ? fits : space;   // the limit may lie at a word's end
  const size_t from = text.find_first_not_of(" \n", cut), to = text.find_last_not_of(" \n", cut ? cut - 1 : 0);
  return {text.substr(0, to == std::string::npos ? cut : to + 1), from == std::string::npos ? std::string() : text.substr(from)};
}

// How the send queue took an item.
enum class MediaTake : uint8_t {
  Queued,
  NotSetUp,   // no bot token
  Full,       // the queue holds as many as it can
  Invalid,    // no path, an unknown kind, or something that doesn't fit whole
};

// One item of the queue: plain bytes, copied whole.
struct MediaItem {
  char chatId[32];
  char kind[12];   // "document" | "photo" | "voice" | "audio"
  char path[96];   // the source file (LittleFS, or the card when sd)
  char caption[kTgCaptionBytes + 1];
  bool sd;
};

namespace detail {
template <size_t N>
inline bool putWhole(char (&to)[N], const char* from) {
  const size_t n = from ? strlen(from) : 0;
  if (n >= N) return false;
  memcpy(to, from ? from : "", n + 1);
  return true;
}
}  // namespace detail

// False: a field doesn't fit (or the path or the kind is missing or unknown), and the item must not be sent.
inline bool fillMediaItem(MediaItem& m, const char* chatId, const char* kind, const char* path, const char* caption, bool sd) {
  if (!path || !path[0] || !kind) return false;
  bool known = false;
  for (const char* k : {"document", "photo", "voice", "audio"}) known = known || !strcmp(kind, k);
  m.sd = sd;
  return known && detail::putWhole(m.chatId, chatId) && detail::putWhole(m.kind, kind) && detail::putWhole(m.path, path) &&
         detail::putWhole(m.caption, caption);
}

}  // namespace net
}  // namespace nimbus
