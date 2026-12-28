#include "nimbus/orch/media_label.h"

#include "nimbus/mem_cap.h"
#include "nimbus/orch/msg_batch.h"   // batchBodyStart: where the writer puts a tag (E2-P2)

#include <algorithm>
#include <string>

// The one inbound media label (see media_label.h). Pure string building; no I/O.
namespace nimbus {
namespace orch {

namespace {

const char* kindWord(MediaKind k) { return k == MediaKind::File ? "file" : "image"; }

bool startsWith(const std::string& s, const char* p) {
  for (size_t i = 0; p[i]; ++i)
    if (i >= s.size() || s[i] != p[i]) return false;
  return true;
}

// The description, cut on a character boundary when it is over the item's share (`n`: the message's items, 0 unnumbered).
std::string capped(const MediaLabel& l) {
  const size_t share = l.n > 0 ? kMediaTextsMax / (size_t)l.n : kMediaTextMax;
  const size_t room = l.words > kMediaWordsMax ? kMediaTextMin : std::clamp(share, kMediaTextMin, kMediaTextMax);
  if (l.detail.size() <= room) return l.detail;
  const int keep = nimbus::utf8CapLen(l.detail.data(), (int)l.detail.size(), (int)room);
  return l.detail.substr(0, (size_t)keep) + kMediaCutMark;
}

}  // namespace

bool validRef(const std::string& ref) {
  if (ref.size() != 16) return false;
  for (char c : ref)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

std::string mediaTag(const MediaLabel& l) {
  std::string out = "[";
  out += kindWord(l.kind);
  if (l.k > 0 && l.n > 0) out += " " + std::to_string(l.k) + "/" + std::to_string(l.n);
  if (validRef(l.ref)) out += " ref=" + l.ref;
  if (!l.sentAt.empty()) out += ", sent " + l.sentAt;
  out += "]";
  return out;
}

namespace {
// The decimal number at `i` (1 to 9999), its end in `i`; 0 when there is none.
int numberAt(const std::string& s, size_t& i) {
  int v = 0;
  const size_t from = i;
  while (i < s.size() && i - from < 4 && s[i] >= '0' && s[i] <= '9') v = v * 10 + (s[i++] - '0');
  return i > from ? v : 0;
}
bool takeLit(const std::string& s, size_t& i, const char* lit) {
  const size_t n = std::char_traits<char>::length(lit);
  if (s.compare(i, n, lit) != 0) return false;
  i += n;
  return true;
}
}  // namespace

namespace {
// " k/n" when the tag numbers its item (both, 1 <= k <= n <= kMediaTagMaxN); nothing read is fine.
bool readCount(const std::string& text, size_t& i, MediaLabel& out) {
  size_t j = i;
  if (!takeLit(text, j, " ") || j >= text.size() || text[j] < '0' || text[j] > '9') return true;
  out.k = numberAt(text, j);
  if (!takeLit(text, j, "/")) return false;
  out.n = numberAt(text, j);
  if (out.k < 1 || out.n < out.k || out.n > kMediaTagMaxN) return false;
  i = j;
  return true;
}
// " ref=<16 hex>" and ", sent <time>", each when present.
bool readRefSent(const std::string& text, size_t& i, MediaLabel& out) {
  if (takeLit(text, i, " ref=")) {
    if (i + 16 > text.size() || !validRef(out.ref.assign(text, i, 16))) return false;
    i += 16;
  }
  if (!takeLit(text, i, ", sent ")) return true;
  const size_t close = text.find(']', i);
  if (close == std::string::npos || close == i || text.find('\n', i) < close) return false;
  out.sentAt = text.substr(i, close - i);
  i = close;
  return true;
}
}  // namespace

bool readMediaTag(const std::string& text, size_t at, MediaLabel& out) {
  size_t i = at;
  if (!takeLit(text, i, "[")) return false;
  if (takeLit(text, i, "image")) out.kind = MediaKind::Image;
  else if (takeLit(text, i, "file")) out.kind = MediaKind::File;
  else return false;
  out.k = out.n = 0;
  out.ref.clear();
  out.sentAt.clear();
  return readCount(text, i, out) && readRefSent(text, i, out) && takeLit(text, i, "]");
}

namespace {
// The next tag the device wrote in `text` at or past line start `at`: a bracket that is a tag at a body's start
// (batchBodyStart). Its offset (npos when there is none); the tag in `l`.
size_t nextDeviceTag(const std::string& text, size_t at, MediaLabel& l) {
  for (; at < text.size(); at = text.find('\n', at), at = at == std::string::npos ? at : at + 1)
    if (text[at] == '[' && batchBodyStart(text, at) && readMediaTag(text, at, l)) return at;
  return std::string::npos;
}
}  // namespace

bool mediaTagFor(const std::string& text, const std::string& ref, size_t nth, int& k, int& n) {
  MediaLabel l;
  for (size_t at = nextDeviceTag(text, 0, l); at != std::string::npos; at = nextDeviceTag(text, at + 1, l))
    if (l.ref == ref && nth-- == 0) {
      k = l.k;
      n = l.n;
      return true;
    }
  return false;
}

int mediaTagOrder(const std::string& text) {
  MediaLabel l;
  int n = -1, k = 0;   // n: the first tag's n (-1 before it); k: the previous tag's k
  for (size_t at = nextDeviceTag(text, 0, l); at != std::string::npos; at = nextDeviceTag(text, at + 1, l)) {
    if (!l.n) return n < 0 && nextDeviceTag(text, at + 1, l) == std::string::npos ? 1 : -1;   // one item, no k/n
    if (n > 0 && (l.n != n || l.k <= k)) return -1;
    n = l.n;
    k = l.k;
  }
  return n < 0 ? 0 : 1;
}

const char kAttachedSuffix[] = " (attached: the photo itself is in this message)";
const char kMediaNoCard[] = "no memory card is answering";   // ruling 191 item 4 (was "no memory card in the device")
const char kMediaTooLarge[] = "too large";
const char kMediaOverQuota[] = "over the sender's storage limit";
const char kMediaLowMemory[] = "device low on memory";

// The owner's copy pass of 15 Dec 2026 (lane E2-COPYA). The full-space line takes the member's words for everyone:
// the reply has no role to choose by (deferred row turn:media.over_quota).
std::string mediaRefusedReply(const std::string& why, bool many) {
  if (why == kMediaNoCard)
    return "Can't take photos or files right now: the device's memory card isn't working. Describe it in words "
           "instead. (ref S06)";
  if (why == kMediaTooLarge)
    return many ? "Those files are too large to take. Send smaller ones."
                : "That file is too large to take. Send a smaller one.";
  if (why == kMediaOverQuota)
    return "Your file space on this device is full. Delete something first, or ask the person who set up this device "
           "for more space.";
  if (why == kMediaLowMemory) return "The device is short of memory right now. Try again in a minute.";
  return many ? "Couldn't download those files. Try sending them again." : "Couldn't download that file. Try sending it again.";
}

const char kSeenSuffix[] = " (seen in its turn; image.look shows it again)";

namespace {
// `detail`, or `fallback` when it is empty.
std::string orElse(const std::string& detail, const char* fallback) { return detail.empty() ? fallback : detail; }

std::string notedSuffix(const MediaLabel& l) {
  return l.detail.empty() ? std::string(kSeenSuffix) : " (seen; note: " + capped(l) + ")";
}

std::string transcribedSuffix(const MediaLabel& l) {
  std::string out = " (transcribed";
  if (!l.by.empty()) out += " by " + l.by;
  out += ")";
  if (!l.detail.empty()) out += " " + capped(l);
  return out;
}
}  // namespace

std::string mediaSuffix(const MediaLabel& l) {
  switch (l.cls) {
    case MediaClass::Described:
      return l.detail.empty() ? std::string(" (couldn't be described)") : " " + capped(l);
    case MediaClass::NotDescribed:
      return " (couldn't be described)";
    case MediaClass::FetchFailed:
      return " (could not be fetched" + (l.detail.empty() ? std::string() : ": " + l.detail) + ")";
    case MediaClass::Stored:
      return " " + orElse(l.detail, "attachment");
    case MediaClass::Attached:
      return kAttachedSuffix;
    case MediaClass::Transcribed:
      return transcribedSuffix(l);
    case MediaClass::NotRead:
      return " (not read: " + orElse(l.detail, "no provider could read it") + ")";
    case MediaClass::Pending:
      return " (kept; image.look shows it)";
    case MediaClass::Seen:
      return kSeenSuffix;
    case MediaClass::Noted:
      return notedSuffix(l);
    case MediaClass::NotShown:
      return " (" + l.detail + ")";
    case MediaClass::Count:
      break;
  }
  return std::string();
}

std::string mediaSegment(const MediaLabel& l) { return mediaTag(l) + mediaSuffix(l); }

bool lateItem(int64_t nowEpoch, int64_t date) {
  constexpr int64_t kClockSet = 1577836800LL;   // 2020-01-01
  return nowEpoch >= kClockSet && date > 0 && nowEpoch - date > kLateItemS;
}

bool mediaLabelHead(const std::string& text, MediaKind& kind) {
  // "[image" or "[file" followed by the end of the bracket, a space (k/N, ref) or a
  // comma (a sent time with no number, as the history renders it).
  for (MediaKind k : {MediaKind::Image, MediaKind::File}) {
    const std::string head = std::string("[") + kindWord(k);
    if (!startsWith(text, head.c_str()) || text.size() <= head.size()) continue;
    const char next = text[head.size()];
    if (next != ']' && next != ' ' && next != ',') continue;
    kind = k;
    return true;
  }
  return false;
}

}  // namespace orch
}  // namespace nimbus
