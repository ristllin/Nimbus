// tx/search.h - reading one chat's stored conversation back by words and by id (lane E2-SRCH).
#include "nimbus/orch/tx/search.h"

#include "nimbus/orch/tx/digest.h"   // spanIdsPrefixed (E2-Z59)
#include "nimbus/orch/media_label.h"   // kAttachedSuffix (E2-Z68 round two)

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#include "nimbus/orch/tx/old_engine.h"   // rowIdString

namespace nimbus {
namespace orch {
namespace tx {

namespace {

constexpr size_t kWindowMax = kMaxLineBytes + kSliceBytes;   // the widest backward window
constexpr char kSegPrefix[] = "seg-";
constexpr char kSegSuffix[] = ".jsonl";

char lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }
bool wordByte(unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80;
}

// Case-insensitive find of a lower-case needle in [hay, hay + n).
bool containsFolded(const char* hay, size_t n, const std::string& needle) {
  const size_t m = needle.size();
  if (m == 0) return true;
  if (m > n) return false;
  for (size_t i = 0; i + m <= n; ++i) {
    if (lower(hay[i]) != needle[0]) continue;
    size_t j = 1;
    while (j < m && lower(hay[i + j]) == needle[j]) ++j;
    if (j == m) return true;
  }
  return false;
}

bool allIn(const char* hay, size_t n, const std::vector<std::string>& words) {
  if (words.empty()) return false;
  for (const std::string& w : words)
    if (!containsFolded(hay, n, w)) return false;
  return true;
}

// The segment numbers of a chat, ascending. Io when the folder cannot be listed.
Status segmentsOf(TxFiles& files, const std::string& chatKey, std::vector<uint32_t>& out) {
  out.clear();
  std::string dir;
  if (!txDir(chatKey, dir).ok()) return Status::fail(Err::InvalidArgument, "tx::search.segments");
  std::vector<std::string> names;
  if (!files.list(dir, names)) return Status::fail(Err::Io, "tx::search.segments");
  const size_t pre = sizeof(kSegPrefix) - 1, suf = sizeof(kSegSuffix) - 1;
  for (const std::string& n : names) {
    if (n.size() != pre + 6 + suf || n.compare(0, pre, kSegPrefix) != 0 || n.compare(pre + 6, suf, kSegSuffix) != 0)
      continue;
    uint32_t v = 0;
    bool digits = true;
    for (size_t i = pre; i < pre + 6; ++i) {
      if (n[i] < '0' || n[i] > '9') digits = false;
      v = v * 10 + uint32_t(n[i] - '0');
    }
    if (digits && v >= 1 && v <= kMaxSegment) out.push_back(v);
  }
  std::sort(out.begin(), out.end());
  return Status::success();
}

// [from, from + want) of a file into `buf`, in kSliceBytes reads. false: a read was refused or the
// file is shorter than asked.
bool readSpan(TxFiles& files, const std::string& path, size_t from, size_t want, std::string& buf) {
  buf.resize(want);
  size_t done = 0;
  while (done < want) {
    size_t got = 0;
    const size_t slice = std::min(want - done, kSliceBytes);
    if (!files.readAt(path, from + done, &buf[done], slice, got) || got == 0) return false;
    done += got;
  }
  return true;
}

struct Line {
  const char* data = nullptr;
  size_t len = 0;            // with its '\n'
  uint32_t seg = 0;
  uint64_t start = 0, end = 0;
};

// The chat's lines, newest first. pos() is the cursor of the next line it would return: lines
// that end at or before (seg, off), and every older segment.
class Backward {
 public:
  Backward(TxFiles& f, const std::string& chatKey, std::vector<uint32_t> segs)
      : f_(f), key_(chatKey), segs_(std::move(segs)) {}

  // From the newest line (seg 0), or from a cursor.
  Status start(uint32_t seg, uint64_t off) {
    if (segs_.empty()) return Status::success();
    if (seg == 0) {
      idx_ = segs_.size() - 1;
      return openSeg(true, 0);
    }
    auto it = std::lower_bound(segs_.begin(), segs_.end(), seg);
    if (it == segs_.end() || *it != seg) {   // that segment is gone: start at the next older one
      if (it == segs_.begin()) {
        idx_ = 0;
        done_ = true;
        return Status::success();
      }
      idx_ = size_t(it - segs_.begin()) - 1;
      return openSeg(true, 0);
    }
    idx_ = size_t(it - segs_.begin());
    return openSeg(false, off);
  }

  // The next line, newest first; `none` when the conversation's start is reached.
  Status next(Line& out, bool& none) {
    none = false;
    while (true) {
      if (done_) {
        none = true;
        return Status::success();
      }
      if (spanAt_ > 0) {
        const auto& s = spans_[--spanAt_];
        out.data = win_.data() + (s.first - winStart_);
        out.len = s.second - s.first;
        out.seg = segs_[idx_];
        out.start = s.first;
        out.end = s.second;
        return Status::success();
      }
      Status st = refill();
      if (!st.ok()) return st;
    }
  }

  // The cursor of the next line next() would return.
  void pos(uint32_t& seg, uint64_t& off) const {
    if (done_ || segs_.empty()) {
      seg = segs_.empty() ? 1 : segs_.front();
      off = 0;
      return;
    }
    seg = segs_[idx_];
    off = spanAt_ > 0 ? spans_[spanAt_ - 1].second : end_;
  }
  bool atStart() const {
    if (done_ || segs_.empty()) return true;
    return spanAt_ == 0 && end_ == 0 && idx_ == 0;
  }
  // Lane E2-SRCH3: each segment opened at its end and its size then (what a read from the newest line covers).
  const std::vector<std::pair<uint32_t, uint64_t>>& opened() const { return opened_; }

 private:
  Status openSeg(bool atEnd, uint64_t off) {
    std::string path;
    if (!segmentPath(key_, segs_[idx_], path).ok()) return Status::fail(Err::InvalidArgument, "tx::search.seg");
    size_t n = 0;
    if (!f_.size(path, n)) return Status::fail(Err::Io, "tx::search.size");
    path_ = path;
    end_ = atEnd ? n : std::min<uint64_t>(off, n);
    if (atEnd) opened_.push_back({segs_[idx_], n});
    spans_.clear();
    spanAt_ = 0;
    return Status::success();
  }

  // The next window below end_ (or the next older segment).
  Status refill() {
    spans_.clear();
    spanAt_ = 0;
    if (end_ == 0) {
      if (idx_ == 0) {
        done_ = true;
        return Status::success();
      }
      --idx_;
      return openSeg(true, 0);
    }
    size_t w = 4 * kSliceBytes;   // read in kSliceBytes calls; one window keeps the line overlap small
    while (true) {
      const uint64_t from = end_ > w ? end_ - w : 0;
      if (!readSpan(f_, path_, size_t(from), size_t(end_ - from), win_)) return Status::fail(Err::Io, "tx::search.read");
      winStart_ = from;
      size_t first = 0;
      if (from > 0) {
        const size_t nl = win_.find('\n');
        if (nl == std::string::npos || nl + 1 >= win_.size()) {
          if (w < kWindowMax) {
            w = std::min(w * 2, kWindowMax);
            continue;
          }
          end_ = from;   // no line end in the widest window: not a stored line, nothing to read
          return Status::success();
        }
        first = nl + 1;
      }
      for (size_t at = first; at < win_.size();) {
        const size_t nl = win_.find('\n', at);
        if (nl == std::string::npos) break;   // a torn tail of the open segment
        spans_.push_back({from + at, from + nl + 1});
        at = nl + 1;
      }
      spanAt_ = spans_.size();
      end_ = from + first;
      return Status::success();
    }
  }

  TxFiles& f_;
  std::string key_;
  std::vector<uint32_t> segs_;
  size_t idx_ = 0;
  std::string path_;
  uint64_t end_ = 0;
  bool done_ = false;
  std::string win_;
  uint64_t winStart_ = 0;
  std::vector<std::pair<uint64_t, uint64_t>> spans_;
  size_t spanAt_ = 0;
  std::vector<std::pair<uint32_t, uint64_t>> opened_;
};

// Every line of one segment from `off`, oldest first, until `cap` bytes were read or `fn` stops.
template <typename Fn>
Status forwardLines(TxFiles& files, const std::string& path, size_t cap, Fn fn, size_t start = 0) {
  size_t size = 0;
  if (!files.size(path, size)) return Status::fail(Err::Io, "tx::search.size");
  std::string carry, slice;
  size_t at = start;
  while (at < size && at < cap) {
    const size_t want = std::min(kSliceBytes, size - at);
    if (!readSpan(files, path, at, want, slice)) return Status::fail(Err::Io, "tx::search.read");
    at += want;
    carry += slice;
    size_t from = 0;
    for (size_t nl = carry.find('\n'); nl != std::string::npos; nl = carry.find('\n', from)) {
      if (!fn(carry.data() + from, nl + 1 - from)) return Status::success();
      from = nl + 1;
    }
    carry.erase(0, from);
    if (carry.size() > kMaxLineBytes) carry.clear();   // not a stored line
  }
  return Status::success();
}

bool parseU64(const std::string& s, size_t from, size_t to, uint64_t& v) {
  if (from >= to || to - from > 19) return false;
  v = 0;
  for (size_t i = from; i < to; ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + uint64_t(s[i] - '0');
  }
  return true;
}

// ---- positions and cursors ------------------------------------------------------------------
// A position in the range, newest first: "t<seg>.<off>" (the transcript: the lines that end at or
// before off in seg, and every older segment), "o<token>~<k>" (the earlier engine's rows: the store's
// page at token, its first k rows considered), "z" (the start of the range: nothing older).
struct Pos {
  enum Kind : uint8_t { T = 0, O = 1, Z = 2 };
  Kind kind = Z;
  uint32_t seg = 0;
  uint64_t off = 0;
  std::string token;
  size_t skip = 0;
};
bool samePos(const Pos& a, const Pos& b) {
  if (a.kind != b.kind) return false;
  if (a.kind == Pos::T) return a.seg == b.seg && a.off == b.off;
  if (a.kind == Pos::O) return a.token == b.token && a.skip == b.skip;
  return true;
}
std::string posText(const Pos& p) {
  if (p.kind == Pos::T) return "t" + std::to_string(p.seg) + "." + std::to_string(p.off);
  if (p.kind == Pos::O) return "o" + p.token + "~" + std::to_string(p.skip);
  return "z";
}
Pos tPos(uint32_t seg, uint64_t off) {
  Pos p;
  p.kind = Pos::T;
  p.seg = seg;
  p.off = off;
  return p;
}
Pos oPos(const std::string& token, size_t skip) {
  Pos p;
  p.kind = Pos::O;
  p.token = token;
  p.skip = skip;
  return p;
}
bool oldTokenByte(char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || ch == 'm' || ch == ':'; }
bool parseOldPos(const std::string& c, Pos& out) {
  const size_t tilde = c.find('~');
  uint64_t k = 0;
  if (tilde == std::string::npos || !parseU64(c, tilde + 1, c.size(), k) || k > 4096) return false;
  out = oPos(c.substr(1, tilde - 1), size_t(k));
  return out.token.size() <= 32 && std::all_of(out.token.begin(), out.token.end(), oldTokenByte);
}
bool parseTPos(const std::string& c, Pos& out) {
  const size_t dot = c.find('.');
  uint64_t seg = 0, off = 0;
  if (dot == std::string::npos || !parseU64(c, 1, dot, seg) || !parseU64(c, dot + 1, c.size(), off)) return false;
  if (seg < 1 || seg > kMaxSegment) return false;
  out = tPos(uint32_t(seg), off);
  return true;
}
bool parsePos(const std::string& c, Pos& out) {
  if (c == "z") return out = Pos{}, true;
  if (c.empty()) return false;
  if (c[0] == 'o') return parseOldPos(c, out);
  return c[0] == 't' && parseTPos(c, out);
}

// A cursor: "<window start>,<window end>,<rank>"; the end is empty when it is not known yet (the
// next window: read until the window's budget).
struct Cursor {
  bool fresh = true;
  Pos start;
  bool haveEnd = false;
  Pos end;
  uint32_t rank = 0;
};
bool parseCursor(const std::string& c, Cursor& out) {
  out = Cursor{};
  if (c.empty()) return true;
  const size_t a = c.find(','), b = a == std::string::npos ? a : c.find(',', a + 1);
  uint64_t rank = 0;
  if (b == std::string::npos || !parsePos(c.substr(0, a), out.start) ||
      !parseU64(c, b + 1, c.size(), rank) || rank > kSearchRankedMax)
    return false;
  out.fresh = false;
  out.rank = uint32_t(rank);
  out.haveEnd = b > a + 1;
  return !out.haveEnd || parsePos(c.substr(a + 1, b - a - 1), out.end);
}
std::string cursorText(const Pos& start, const Pos* end, uint32_t rank) {
  return posText(start) + "," + (end ? posText(*end) : std::string()) + "," + std::to_string(rank);
}

bool searchedKind(ItemKind k) {
  return k == ItemKind::User || k == ItemKind::Assistant || k == ItemKind::DeviceNote || k == ItemKind::Digest ||
         k == ItemKind::Result;
}
bool ownResult(const std::string& n) { return n == "search" || n == "view"; }

HitSource sourceOf(ItemKind k) {
  switch (k) {
    case ItemKind::User: return HitSource::Person;
    case ItemKind::Assistant: return HitSource::Assistant;
    case ItemKind::DeviceNote: return HitSource::Device;
    case ItemKind::Digest: return HitSource::Summary;
    default: return HitSource::Tool;
  }
}

bool inRange(uint64_t t, const SearchAsk& a) {
  if (!a.fromT && !a.toT) return true;
  if (t == 0) return false;   // no clock: its date is unknown, never inside a range
  return (!a.fromT || t >= a.fromT) && (!a.toT || t <= a.toT);
}

void span(uint64_t t, uint64_t& from, uint64_t& to) {
  if (!t) return;
  if (!from || t < from) from = t;
  if (t > to) to = t;
}

// ---- matching and the excerpt ------------------------------------------------------------------
// Where `w` (lower case) first occurs in [from, to) of `text`, case-insensitive; npos when not.
size_t findFolded(const std::string& text, size_t from, size_t to, const std::string& w) {
  for (size_t i = from; i + w.size() <= to; ++i) {
    size_t j = 0;
    while (j < w.size() && lower(text[i + j]) == w[j]) ++j;
    if (j == w.size()) return i;
  }
  return std::string::npos;
}
// The words as one phrase: each after the one before with only non-word bytes between (at least one).
size_t phraseAt(const std::string& text, const std::vector<std::string>& words) {
  for (size_t at = findFolded(text, 0, text.size(), words[0]); at != std::string::npos;
       at = findFolded(text, at + 1, text.size(), words[0])) {
    size_t j = at + words[0].size();
    bool all = true;
    for (size_t w = 1; w < words.size() && all; ++w) {
      const size_t gap = j;
      while (j < text.size() && !wordByte((unsigned char)text[j])) ++j;
      all = j > gap && findFolded(text, j, std::min(text.size(), j + words[w].size()), words[w]) == j;
      j += words[w].size();
    }
    if (all) return at;
  }
  return std::string::npos;
}
// The line holding the most words (the first such) and where its first word begins.
size_t bestLine(const std::string& text, const std::vector<std::string>& words, size_t& count) {
  size_t best = 0;
  count = 0;
  for (size_t start = 0; start < text.size() && count < words.size();) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    size_t n = 0, first = std::string::npos;
    for (const std::string& w : words) {
      const size_t at = findFolded(text, start, end, w);
      if (at == std::string::npos) continue;
      ++n;
      first = std::min(first, at);
    }
    if (n > count) {
      count = n;
      best = first;
    }
    start = end + 1;
  }
  return best;
}

size_t charStart(const std::string& s, size_t i) {
  while (i > 0 && i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
  return i;
}

// The excerpt around `spot`, on one line, at most `cap` bytes.
// `pre` (E2-Z59 round five, a closed conversation's shown summary only): the window never opens or ends inside a
// prefixed id: its start backs off to the id's start, and an id the end would cut is left out whole.
void excerptOf(const std::string& text, size_t spot, size_t cap, SearchHit& h, const std::string& pre = std::string()) {
  const size_t from = shownIdStart(text, spot > cap / 4 ? charStart(text, spot - cap / 4) : 0, pre);
  size_t to = std::min(text.size(), from + cap);
  if (to < text.size()) to = shownIdStart(text, charStart(text, to), pre);
  h.excerpt.clear();
  for (size_t i = from; i < to; ++i) {
    const char c = text[i];
    h.excerpt += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
  }
  h.cutBefore = from > 0;
  h.cutAfter = to < text.size();
}

// ---- the ranked hits of one window, in bounded memory ------------------------------------------
// The best `keep` matches by (rank, then the order read: newest first), and the dates of every match
// not kept (ranked after them).
struct Ranked {
  size_t keep = 0;
  std::vector<std::pair<uint32_t, SearchHit>> top;   // (the order read, the hit), best first
  uint32_t matches = 0;
  uint64_t restFrom = 0, restTo = 0;
  static bool better(const std::pair<uint32_t, SearchHit>& x, const std::pair<uint32_t, SearchHit>& y) {
    return x.second.rank != y.second.rank ? x.second.rank > y.second.rank : x.first < y.first;
  }
  // A cheap test before the excerpt is cut: would a match of this rank, read in this order, be kept?
  bool wants(MatchRank r, uint32_t order) const {
    if (top.size() < keep) return true;
    if (!keep) return false;
    const auto& worst = top.back();
    return r != worst.second.rank ? r > worst.second.rank : order < worst.first;
  }
  void offer(uint32_t order, SearchHit&& h) {
    ++matches;
    if (!wants(h.rank, order)) {
      span(h.t, restFrom, restTo);
      return;
    }
    std::pair<uint32_t, SearchHit> e(order, std::move(h));
    top.insert(std::upper_bound(top.begin(), top.end(), e, better), std::move(e));
    if (top.size() > keep) {
      span(top.back().second.t, restFrom, restTo);
      top.pop_back();
    }
  }
  void count(uint64_t t) {   // a match too low to be kept: counted and dated only
    ++matches;
    span(t, restFrom, restTo);
  }
};

// The day rows the stored owner messages mirror (u.m), every segment read forward.
// Lane E2-Z72: with a memo, a segment read before is read again only from where it ended (segments only grow by
// whole lines appended; one that shrank or is new is read whole), so the calls of one search sequence (and of the
// turns after it) do not each read the whole transcript again before the earlier engine's rows.
// Closing round: the call's deadline as the mirror pass sees it (`at` 0: none); `cut` once it has passed.
struct Until {
  const std::function<uint32_t()>& now;
  uint32_t at = 0;
  bool cut = false;
  bool passed() { return at && now && int32_t(now() - at) >= 0 && (cut = true); }
};

// One segment's owner lines from `from` on (the ids of the day rows they mirror) into `ids`; `upTo` gets how far the
// whole lines read reach. Past the deadline it stops at a line boundary (closing round).
Status mirroredFrom(TxFiles& files, const std::string& path, size_t from, std::vector<uint64_t>& ids, size_t& upTo,
                    Until& until) {
  Item it;
  upTo = from;
  return forwardLines(files, path, SIZE_MAX, [&](const char* p, size_t n) {
    if (until.passed()) return false;
    LineHeader h;
    if (checkLine(p, n, h).ok() && h.kind == ItemKind::User && decodeLine(p, n, it).ok() && it.m) ids.push_back(it.m);
    upTo += n;
    return true;
  }, from);
}

// The memo's record of segment `seg` when it still holds (the same chat, the segment no shorter now); else null.
const MirrorMemo::Seg* memoSeg(const MirrorMemo* memo, const std::string& chatKey, uint32_t seg, size_t size) {
  if (!memo || memo->chatKey != chatKey) return nullptr;
  for (const MirrorMemo::Seg& s : memo->read)
    if (s.seg == seg && s.bytes <= size) return &s;
  return nullptr;
}

// Closing round (review claim 7): past the deadline (checked between lines) the memo keeps how far each segment up to
// the cut one was read and `until.cut` is set (the caller ends its window where it stands; the next call goes on from
// the memo; a later segment is read whole then, so every call moves on by at least what it read).
Status mirroredOf(TxFiles& files, const std::string& chatKey, std::vector<uint64_t>& out, MirrorMemo* memo,
                  Until& until) {
  out.clear();
  std::vector<uint32_t> segs;
  Status st = segmentsOf(files, chatKey, segs);
  if (!st.ok()) return st;
  MirrorMemo fresh;
  fresh.chatKey = chatKey;
  for (size_t i = 0; st.ok() && i < segs.size(); ++i) {
    std::string path;
    size_t size = 0;
    if (!segmentPath(chatKey, segs[i], path).ok()) continue;
    if (!files.size(path, size)) return Status::fail(Err::Io, "tx::search.size");
    fresh.read.emplace_back();
    MirrorMemo::Seg& seg = fresh.read.back();
    seg.seg = segs[i];
    const MirrorMemo::Seg* was = memoSeg(memo, chatKey, segs[i], size);
    if (was) seg.ids = was->ids;
    size_t upTo = 0;
    st = mirroredFrom(files, path, was ? was->bytes : 0, seg.ids, upTo, until);
    seg.bytes = until.cut ? upTo : size;
    if (until.cut) break;
    out.insert(out.end(), seg.ids.begin(), seg.ids.end());
  }
  if (st.ok() && memo) *memo = std::move(fresh);
  return st;
}

// Whether an item makes the answers of its turn outside content: one that is itself (`outside`), but not the result of a
// connector call the provider ran (lane E2-MCT1): the owner may look back at such an answer and give an order in the same
// message, and the recall brings it back, as before that result was stored. The result itself stays outside.
bool marksItsTurn(const Item& it, bool outside) { return outside && (it.kind != ItemKind::Result || !ranThere(it.cp)); }

// ---- one window ------------------------------------------------------------------------------
struct Scan {
  const SearchDeps& d;
  TxFiles& files;   // counted into out.card
  const SearchAsk& a;
  const std::vector<std::string>& words;
  SearchOutcome& out;
  Ranked ranked;           // the transcript's matches
  Ranked oldRanked;        // the earlier engine's (kept apart: a /clear row found later drops them all)
  Item it;                 // reused per line
  uint32_t order = 0;      // the order read (the transcript: newest first)
  uint32_t oldOrder = UINT32_MAX;   // the old rows are read oldest first: a later one is newer
  uint64_t consumed = 0;   // what the window has read (lines, payloads, rows): its budget
  bool haveStart = false;  // the window's start is known (a fresh search sets it past the open turn)
  Pos start{};
  bool haveEnd = false;
  Pos end{};
  std::vector<uint64_t> mirrored{};   // the day rows stored owner messages mirror (u.m): in the transcript
  std::vector<std::pair<uint32_t, uint64_t>> mirroredIn{};   // lane E2-SRCH3: (segment, row) of each, for the memo
  std::vector<uint32_t> taintedTurns{};   // turns holding an outside item
  uint32_t oldestTurn = 0;          // the turn of the oldest line the window read
  uint32_t newestTurn = 0;          // ... of the newest (a window that starts inside a turn reads part of it)
  bool wholeTranscript = false;     // this window read every line of the transcript (mirrored is whole)
  bool freshStart = true;           // the window starts at the conversation's newest line
  uint32_t startMs = 0;             // when the call began (the wall budget, lane E2-Z72)
  uint64_t lastOldT = 0;            // the stamp of the last earlier-engine row read (lane E2-Z73)
  uint64_t transcriptFromT = 0;     // lane E2-SRCH3: the oldest stamped transcript line the window read
  // E2-Z75: the newest earlier-engine row when known (UINT64_MAX: none to read), else 0 (no bound).
  uint64_t windowBound() const {
    if (!d.clears || !d.clears->known) return 0;
    return d.clears->bnd ? d.clears->bnd : UINT64_MAX;
  }
  bool continued = false;           // E2-Z75: the window came from a cursor with a known end or a rank
  bool hold = false;                // ... and its /clear scan is not done: no hits, the same cursor
  bool gapUpTo(uint64_t toT) {      // a span the store could not read, up to the row at `toT` (0: the end)
    if (out.gapCount >= kSearchGapsMax) return false;   // no room: the window ends at it
    out.gaps[out.gapCount++] = SearchOutcome::Gap{lastOldT, toT};
    return true;
  }
  uint32_t deadline() const { return d.nowMs && d.limits.wallMs ? (startMs + d.limits.wallMs) | 1u : 0; }
  bool pastDeadline() const { return deadline() && int32_t(d.nowMs() - deadline()) >= 0; }

  // Does the window end at `p`? Its known end, else its budget (the first call of a window).
  bool endsAt(const Pos& p) {
    if (haveEnd) return samePos(p, end);
    // A time budget ends a window only once it has read something (lane E2-Z72): the step into the earlier engine's
    // rows reads the transcript's owner lines first, and a budget spent there must not end the window where it
    // starts, or the cursor would never move.
    const bool timeUp = (d.nowMs && out.card.totalMs >= d.limits.cardMs) ||
                        (d.nowMs && d.limits.wallMs && d.nowMs() - startMs >= d.limits.wallMs);
    const bool over = consumed >= d.limits.windowBytes || (consumed > 0 && timeUp);
    if (over) {
      end = p;
      haveEnd = true;
    }
    return over;
  }
  void at(const Pos& p) {   // the first position a fresh search considers is its window's start
    if (haveStart) return;
    start = p;
    haveStart = true;
  }

  // One match into `into`: kept with its excerpt when it ranks high enough, else counted.
  void match(Ranked& into, uint32_t ord, const std::string& text, SearchHit&& h, bool shown = false) {
    size_t spot = 0;
    h.rank = rankOf(text, words, spot);
    if (h.rank == MatchRank::None) return;
    if (!into.wants(h.rank, ord)) return into.count(h.t);
    excerptOf(text, spot, d.limits.excerptBytes, h, shown ? d.idPrefix : std::string());
    into.offer(ord, std::move(h));
  }

  // The text of a decoded line: inline, or its bulk payload. `searched` false: a payload gone after 30
  // days (counted); not ok: the card refused.
  Status textOf(bool bulk, std::string& text, bool& searched) {
    searched = true;
    if (!bulk || it.handle.empty()) {
      text = it.kind == ItemKind::User ? ownerTextShown(it) : std::move(it.x);   // E2-Z68: a search excerpt
      return Status::success();
    }
    TxLog log(files, d.chatKey);
    const Status st = log.readBulk(it.handle, 0, kBulkMaxBytes, text);
    consumed += text.size();
    if (st.err == Err::NotFound || st.err == Err::InvalidArgument) {
      ++out.unreadBulk;
      searched = false;
      return Status::success();
    }
    return st;
  }

  bool outsideItem() const {
    return d.itemOutside ? d.itemOutside(it) : (it.kind == ItemKind::Result && it.cls == ResultClass::Outside);
  }

  SearchHit hitOfItem() const {
    SearchHit hit;
    hit.id = "r" + std::to_string(it.q);
    hit.t = it.t;
    hit.turn = it.turn;
    hit.source = sourceOf(it.kind);
    hit.hasTz = it.kind == ItemKind::User;
    if (hit.hasTz) hit.tzMinutes = it.tzMinutes;
    if (it.kind == ItemKind::Result) hit.tool = it.n;
    if (it.kind == ItemKind::Result) hit.cp = it.cp;   // lane E2-C2: shown only where its provider may get it
    hit.outside = outsideItem();
    return hit;
  }

  // The facts every line gives, matched or not: its date, its turn, whether it makes its turn outside,
  // the day row it mirrors. `decoded`: `it` holds the line.
  void note(const Line& ln, const LineHeader& h, bool& decoded) {
    span(h.t, out.readFromT, out.readToT);
    if (h.t && (!transcriptFromT || h.t < transcriptFromT)) transcriptFromT = h.t;
    if (h.turn && h.kind != ItemKind::DeviceNote) {   // by place (read newest first): a note's own number may be older (E2-CURG)
      oldestTurn = h.turn;
      if (!newestTurn) newestTurn = h.turn;
    }
    decoded = false;
    if (h.kind != ItemKind::Result && h.kind != ItemKind::DeviceNote && h.kind != ItemKind::User) return;
    if (!(decoded = decodeLine(ln.data, ln.len, it).ok())) return;
    if (marksItsTurn(it, outsideItem())) taintedTurns.push_back(h.turn);
    if (it.kind == ItemKind::User && it.m) mirrored.push_back(it.m), mirroredIn.push_back({ln.seg, it.m});
  }

  // Lane E2-C2 round 3: a result marked with a connector's provider ("cp") the caller withholds is decided before
  // any word is looked at: never matched, ranked or counted; the outcome only notes that the range held one.
  bool withheldLine(const Line& ln, const LineHeader& h, bool& decoded) {
    if (!d.withheld || h.kind != ItemKind::Result || !containsFolded(ln.data, ln.len, "\"cp\":")) return false;
    if (!decoded && !(decoded = decodeLine(ln.data, ln.len, it).ok())) return false;
    if (!d.withheld(it)) return false;
    out.withheldRead = true;
    return true;
  }

  // A line this search does not read: a kind it does not search (lane E2-SML5: SearchDeps::saidOnly), outside the range, or
  // (lane E2-C2) withheld, which is decided before any word is looked at.
  bool outOfScope(const Line& ln, const LineHeader& h, bool& decoded) {
    if (d.saidOnly && h.kind != ItemKind::User && h.kind != ItemKind::Assistant) return true;
    return !searchedKind(h.kind) || !inRange(h.t, a) || withheldLine(ln, h, decoded);
  }

  // The decoded line is a device sentence of common words the caller named, or an earlier answer of this very search.
  bool noMatch() const {
    if (it.kind == ItemKind::DeviceNote) return d.unsearched && it.x == d.unsearched;
    return it.kind == ItemKind::Result && ownResult(it.n);
  }

  // E2-Z59 (ruling 144): a closed conversation's summary is matched and cut from its text as shown.
  bool shownSummary(ItemKind k) const { return k == ItemKind::Digest && !d.idPrefix.empty(); }

  Status line(const Line& ln, const LineHeader& h) {
    bool decoded = false;
    note(ln, h, decoded);
    if (outOfScope(ln, h, decoded)) return Status::success();
    // A result's payload, or the rest of an assistant text over the message cap, lives in the bulk file.
    const bool bulk = (h.kind == ItemKind::Result || h.kind == ItemKind::Assistant) &&
                      containsFolded(ln.data, ln.len, "\"hdl\":");
    const bool shown = shownSummary(h.kind);   // E2-Z59: matched as shown
    if (!bulk && !shown && !allIn(ln.data, ln.len, words)) return Status::success();   // a word missing: no decode
    if (!decoded && !decodeLine(ln.data, ln.len, it).ok()) return Status::success();
    if (noMatch()) return Status::success();
    SearchHit hit = hitOfItem();   // before textOf takes the item's text
    std::string text;
    bool searched = false;
    const Status st = textOf(bulk, text, searched);
    if (shown) text = spanIdsPrefixed(text, d.idPrefix);   // the whole text first, then the excerpt is cut
    if (st.ok() && searched) match(ranked, order++, text, std::move(hit), shown);
    return st;
  }

  // One earlier-engine row, read oldest first. `answered`: the owner row this assistant row answers is in
  // the transcript (the import brought both over).
  void oldRow(DayRow& r, bool& answered) {
    span(r.t, out.readFromT, out.readToT);
    if (r.clearBoundary) return clearedBefore(answered);   // the person cleared everything before it
    if (r.ours || (r.role != RowRole::Owner && r.role != RowRole::Assistant) || imported(r, answered)) return;
    if (!hourInRange(r.t)) return;
    SearchHit hit;
    hit.id = rowIdString(r.id);
    hit.t = r.t;
    hit.hourOnly = true;
    hit.source = r.role == RowRole::Owner ? HitSource::OldPerson : HitSource::OldAssistant;
    hit.held = r.held;
    hit.outside = r.role == RowRole::Assistant || r.photo || ownerOutside(r);   // its class is not known: fail closed
    match(oldRanked, oldOrder--, d.oldText ? d.oldText(r.text) : r.text, std::move(hit));
  }
  // The rails' rule on a message the device answered itself: a forward is outside there too (E2-SML2 Y2).
  bool ownerOutside(DayRow& r) {
    if (!d.itemOutside) return false;
    it = Item{};
    it.kind = ItemKind::User;
    it.x.swap(r.text);
    const bool outside = d.itemOutside(it);
    it.x.swap(r.text);
    return outside;
  }
  void clearedBefore(bool& answered) {
    const size_t keep = oldRanked.keep;
    oldRanked = Ranked{};
    oldRanked.keep = keep;
    answered = false;
  }
  // In the transcript already: an owner row a stored owner message mirrors, and the answer to it.
  bool imported(const DayRow& r, bool& answered) const {
    if (r.role != RowRole::Owner) return answered;
    answered = std::binary_search(mirrored.begin(), mirrored.end(), r.id);
    return answered;
  }
  // A row's time is known to the hour: it is in range when that hour overlaps the range.
  bool hourInRange(uint64_t t) const {
    if (!a.fromT && !a.toT) return true;
    if (!t || (a.fromT && t + 3599 < a.fromT)) return false;
    return !a.toT || t <= a.toT;
  }

  Status transcript(const Pos& from, bool& finished);
  void keepMirror(const std::vector<std::pair<uint32_t, uint64_t>>& opened);
  Status step(const Line& ln, const Pos& here);
  Status oldRows(const Pos& from, bool& finished);
  Status clearedLater(uint64_t after);
  Status clearScan(bool& pending);
  void loadRecord(ClearMemo& m);
  Status oldStart(const Pos& from, uint64_t& after, bool& answered, bool& stop);
  Status clearPage(ClearMemo* m, uint64_t& at, uint64_t& read, bool& end, bool& found, uint64_t upTo = 0);
  Status mirrorStep(const Pos& from, bool& cut);
  Status oldPage(std::vector<DayRow>& rows, uint64_t& after, bool& answered, bool& stop);
  Status oldPages(uint64_t& after, bool& answered, bool& stop, bool& readAny);
};

// A date range on a fresh query: the segments that cannot hold it are not read. Lines are stored in
// time order, so a segment whose first line is stamped after `to` holds nothing at or before it, and
// once a segment whose first line is before `from` has been read, every older one is older still.
// Segment 1 is always read (the history import's own items open it, stamped with their rows' times),
// and a first line with no clock decides nothing.
Status firstStamps(TxFiles& files, const std::string& chatKey, const std::vector<uint32_t>& segs,
                   std::vector<uint64_t>& first) {
  first.assign(segs.size(), 0);
  for (size_t i = 1; i < segs.size(); ++i) {
    std::string path;
    if (!segmentPath(chatKey, segs[i], path).ok()) continue;
    const Status st = forwardLines(files, path, kWindowMax, [&](const char* p, size_t n) {
      LineHeader h;
      if (!checkLine(p, n, h).ok()) return true;
      first[i] = h.t;
      return false;
    });
    if (!st.ok()) return st;
  }
  return Status::success();
}
Status rangeSegments(TxFiles& files, const std::string& chatKey, const std::vector<uint32_t>& segs, const SearchAsk& a,
                     uint32_t& startSeg, uint32_t& stopBelow) {
  startSeg = 0;
  stopBelow = 0;
  if (segs.size() < 2) return Status::success();
  std::vector<uint64_t> first;
  const Status st = firstStamps(files, chatKey, segs, first);
  if (!st.ok()) return st;
  size_t start = segs.size() - 1;
  while (a.toT && start > 0 && first[start] && first[start] > a.toT) --start;
  if (start != segs.size() - 1) startSeg = segs[start];
  for (size_t i = start; a.fromT && i > 0 && !stopBelow; --i)
    if (first[i] && first[i] < a.fromT) stopBelow = segs[i];
  return Status::success();
}

// Where the transcript part starts and where a date range stops it: a fresh search (seg 0) from its
// newest line or the newest segment the range can reach; a range's oldest segment on every call.
struct TranscriptPlan {
  std::vector<uint32_t> segs;
  uint32_t seg = 0;
  uint64_t off = 0;
  uint32_t stopBelow = 0;   // segments below this one are older than the range (0: none)
};
Status planTranscript(TxFiles& files, const std::string& chatKey, const SearchAsk& a, const Pos& from,
                      TranscriptPlan& p) {
  p.seg = from.seg;
  p.off = from.off;
  Status st = segmentsOf(files, chatKey, p.segs);
  if (!st.ok() || (!a.toT && !a.fromT)) return st;
  uint32_t newest = 0;
  st = rangeSegments(files, chatKey, p.segs, a, newest, p.stopBelow);
  if (!from.seg && newest) {
    p.seg = newest;
    p.off = UINT64_MAX;   // from the end of that segment
  }
  return st;
}

// The transcript from `from` (T; seg 0: a fresh search). `finished` when its start (or the range's
// oldest segment) was reached inside the window.
Status Scan::transcript(const Pos& from, bool& finished) {
  finished = false;
  TranscriptPlan plan;
  Status st = planTranscript(files, d.chatKey, a, from, plan);
  Backward rd(files, d.chatKey, plan.segs);
  if (st.ok()) st = rd.start(plan.seg, plan.off);
  bool none = false;
  while (st.ok() && !none) {
    uint32_t seg = 0;
    uint64_t off = 0;
    rd.pos(seg, off);
    if (rd.atStart() || (plan.stopBelow && seg < plan.stopBelow)) break;
    const Pos here = tPos(seg, off);
    if (haveStart && endsAt(here)) return Status::success();
    Line ln;
    st = rd.next(ln, none);
    if (st.ok() && !none) st = step(ln, here);
  }
  finished = st.ok();
  wholeTranscript = finished && !from.seg && !a.fromT && !a.toT;
  if (wholeTranscript) keepMirror(rd.opened());
  return st;
}

// Lane E2-SRCH3: a window that read the whole transcript leaves what it learned of the owner lines in the memo, so the
// next window of the same call (it starts in the earlier engine's rows) does not read the transcript again for them.
void Scan::keepMirror(const std::vector<std::pair<uint32_t, uint64_t>>& opened) {
  if (!d.mirror) return;
  MirrorMemo fresh;
  fresh.chatKey = d.chatKey;
  for (auto at = opened.rbegin(); at != opened.rend(); ++at) {   // opened newest first: the memo is in segment order
    const auto& so = *at;
    MirrorMemo::Seg seg;
    seg.seg = so.first;
    seg.bytes = size_t(so.second);
    for (const auto& sm : mirroredIn)
      if (sm.first == so.first) seg.ids.push_back(sm.second);
    fresh.read.push_back(std::move(seg));
  }
  *d.mirror = std::move(fresh);
}

// One line of the transcript: the open turn's lines are passed before the window starts.
Status Scan::step(const Line& ln, const Pos& here) {
  LineHeader h;
  if (!checkLine(ln.data, ln.len, h).ok()) return Status::success();   // torn or garbage: never stored
  if (!haveStart && a.openTurn && h.turn == a.openTurn) return Status::success();   // the question's own turn
  at(here);
  consumed += ln.len;
  return line(ln, h);
}

// Before the old rows of a window: the /clear scan (round 3), the mirror pass, where the window starts (after the
// last /clear) and whether the row before it is answered. `stop`: the window ends where the old rows start.
Status Scan::oldStart(const Pos& from, uint64_t& after, bool& answered, bool& stop) {
  bool pending = false;
  Status st = clearScan(pending);
  if (!st.ok()) return st;
  if (pending && continued) return hold = true, stop = true, Status::success();   // E2-Z75: the same cursor again
  if (pending) {   // no old row's hit before the place of the last /clear is known: the next call goes on
    end = from;
    haveEnd = true;
    return stop = true, Status::success();
  }
  if (!(st = mirrorStep(from, stop)).ok() || stop) return st;
  std::sort(mirrored.begin(), mirrored.end());
  after = from.token.empty() ? 0 : rowIdNumber(from.token);
  answered = std::binary_search(mirrored.begin(), mirrored.end(), after);   // the row before the window
  if (d.clears && d.clears->lastClear > after) after = d.clears->lastClear, answered = false;   // cleared: unread
  return Status::success();
}

// One page of the earlier engine's rows into the window; `stop` when the window ended in it (the rest decided by
// clearedLater).
Status Scan::oldPage(std::vector<DayRow>& rows, uint64_t& after, bool& answered, bool& stop) {
  for (DayRow& r : rows) {
    if (r.id <= after) return Status::fail(Err::Io, "tx::search.old-order");   // the store went back
    const Pos here = oPos(after ? rowIdString(after) : std::string(), 0);
    at(here);
    if (endsAt(here)) return stop = true, clearedLater(after);
    if (r.gapBefore && !gapUpTo(r.t)) {   // round 3: a span past the names this call holds: the next call names it
      end = here;
      haveEnd = true;
      return stop = true, clearedLater(after);
    }
    consumed += r.text.size() + 64;
    after = r.id;
    if (r.t) lastOldT = r.t;
    oldRow(r, answered);
  }
  return Status::success();
}

// The earlier engine's rows from `from` (O: rows after its token, "" for every row of the chat),
// oldest first. `finished` when the store's newest row was reached.
Status Scan::oldRows(const Pos& from, bool& finished) {
  finished = false;
  if (haveEnd && samePos(from, end)) return Status::success();   // the window ends where the old rows start
  out.oldRead = true;
  uint64_t after = 0;
  bool answered = false, stop = false;
  Status st = oldStart(from, after, answered, stop);
  if (!st.ok() || stop) return st;
  bool readAny = false;   // round 2 (fallback-held-call:1): the trailing line only after this call's read
  if (!(st = oldPages(after, answered, stop, readAny)).ok() || stop) return st;
  if (readAny && d.old->gapPending()) gapUpTo(0);   // E2-Z75: a span named after the last row read, by position
  finished = true;
  return Status::success();
}

// The window's pages of old rows, up to the bound (E2-Z75: no row past it is read).
Status Scan::oldPages(uint64_t& after, bool& answered, bool& stop, bool& readAny) {
  std::vector<DayRow> rows;
  const uint64_t bound = windowBound();
  Status st;
  while (bound != UINT64_MAX && (!bound || after < bound)) {
    bool end = false;
    rows.clear();
    if (!(st = d.old->read(after, bound, kOldPageRows, rows, end, out.card)).ok()) return st;
    readAny = true;
    if (d.pace) d.pace();   // a page of the earlier engine's rows read (lane E2-Z72)
    if (!(st = oldPage(rows, after, answered, stop)).ok() || stop) return st;
    if (end || rows.empty()) break;
  }
  return Status::success();
}

// A window that ends inside the old rows: a /clear row after its end clears every row it read. With the memo the
// scan before the window found the last /clear and the window starts after it: none lies after its end (round 3,
// ruling 154: time never decides whether an old row's hit is returned). Without one the rest of the store is looked
// through for a /clear (rows only, bounded) before its hits are kept.
Status Scan::clearedLater(uint64_t after) {
  if (d.clears) return Status::success();
  bool answered = false;
  uint64_t at = after;
  uint64_t read = 0;
  for (bool end = false, found = false; !end;) {
    const Status st = clearPage(nullptr, at, read, end, found);
    if (!st.ok()) return st;
    if (found) return clearedBefore(answered), Status::success();
    if (read > 4 * kSearchWindowBytes) return Status::fail(Err::TooLarge, "tx::search.clear-scan");
  }
  return Status::success();
}

// Round 3 (ruling 154): the place of the chat's last earlier-engine /clear, before any old-row window returns a hit.
// Lane E2-Z75 (rulings 156 and 157): the chat's record is a checkpoint. Each call asks the store for the chat's
// newest row; rows the record has not looked at (below `unseen`, or past `seen`: engine 2's own appended since, or a
// return to engine 1) are read forward first, resumable through the memo, at least one page a call, learning a moved
// bound and a new /clear. `pending` when the call's deadline came first (the window ends where the old rows start, or
// a continued window keeps its cursor). With no record the read starts at the store's first row (the fallback).
// When it reaches the newest row, the caller writes the record if the bound or the /clear moved, if there was no
// record, or once kOldPageRows rows were read since the last write (a catch-up of a few rows is read again next boot
// rather than written): at most one card write a search call. No memo: nothing here (clearedLater decides).
Status Scan::clearScan(bool& pending) {
  pending = false;
  ClearMemo* m = d.clears;
  if (!m) return Status::success();
  if (!m->loaded) loadRecord(*m);
  uint64_t newest = 0;
  Status st = d.old->newest(newest);
  if (!st.ok()) return st;
  if (!m->unseen && m->seen >= newest) return m->known = true, Status::success();
  m->known = false;
  uint64_t read = 0;
  for (bool first = true;; first = false) {
    if (!first && pastDeadline()) return pending = true, Status::success();
    bool end = false, found = false;
    if (!(st = clearPage(m, m->scannedTo, read, end, found, m->unseen)).ok()) return st;
    if (!end) continue;
    if (!m->unseen) break;
    m->unseen = 0;   // the rows below the first import's start are looked at: on past `seen`
    m->scannedTo = std::max(m->scannedTo, m->seen);
    m->changed = true;
  }
  m->seen = std::max(m->seen, m->scannedTo);
  m->bnd = std::max(m->bnd, m->newestOld);
  m->known = true;
  m->dirty = m->dirty || m->changed || m->rows >= kOldPageRows;
  return Status::success();
}

void Scan::loadRecord(ClearMemo& m) {
  m.loaded = true;
  OldRecord r;
  if (!readOldRecord(files, d.chatKey, r)) return (void)(m.changed = true);   // none, or one that will not read
  m.bnd = r.bnd;
  m.lastClear = std::max(m.lastClear, r.clr);
  m.unseen = r.unseen;
  m.seen = r.seen;
  m.scannedTo = r.unseen ? 0 : r.seen;
}

// One page of the store after `at` (up to `upTo` when set) looked through for /clear rows (`found`; the memo keeps
// the newest one, how far it read, the newest earlier-engine row it met and whether either moved).
Status Scan::clearPage(ClearMemo* m, uint64_t& at, uint64_t& read, bool& end, bool& found, uint64_t upTo) {
  std::vector<DayRow> rows;
  const Status st = d.old->read(at, upTo, kOldPageRows, rows, end, out.card);
  if (!st.ok()) return st;
  if (d.pace) d.pace();
  if (rows.empty()) end = true;
  for (const DayRow& r : rows) {
    if (r.id <= at) return Status::fail(Err::Io, "tx::search.old-order");
    read += r.text.size() + 64;
    at = r.id;
    if (!m) {
      found = found || r.clearBoundary;
      continue;
    }
    ++m->rows;
    if (!r.ours && r.id > std::max(m->bnd, m->newestOld)) m->newestOld = r.id, m->changed = true;
    if (!r.clearBoundary || r.id <= m->lastClear) continue;
    m->lastClear = r.id;
    m->changed = found = true;
  }
  return Status::success();
}

// The mirror pass at the start of the old rows; `cut` when the call's deadline went on it: the window ends here and
// the next call goes on from the memo (closing round).
Status Scan::mirrorStep(const Pos& from, bool& cut) {
  if (wholeTranscript) return Status::success();
  Until until{d.nowMs, haveEnd ? 0u : deadline()};
  const Status st = mirroredOf(files, d.chatKey, mirrored, d.mirror, until);
  cut = until.cut;
  if (st.ok() && cut) {
    end = from;
    haveEnd = true;
  }
  return st;
}

// The window from `from` to its end: the transcript, then the old rows.
Status scanWindow(Scan& scan, const Pos& from) {
  Pos p = from;
  bool finished = false;
  Status st;
  if (p.kind == Pos::T) {
    st = scan.transcript(p, finished);
    if (!st.ok() || !finished) return st;
    p = scan.d.old ? oPos(std::string(), 0) : Pos{};
  }
  if (p.kind == Pos::O && scan.d.old) {
    st = scan.oldRows(p, finished);
    if (!st.ok() || !finished) return st;
  }
  scan.at(Pos{});
  scan.end = Pos{};   // the start of the range: the window is complete
  scan.haveEnd = true;
  return Status::success();
}

// Lane E2-ALB1 (review U6): a message sent here from another conversation is a day row and, once imported, an item of the
// transcript with the row's hour and words. It is shown and counted once, as the item: that ranks before its row.
bool importedSent(const Ranked& taken, const SearchHit& row) {
  if (!row.held || row.source != HitSource::OldAssistant) return false;
  for (const auto& e : taken.top)
    if (e.second.source == HitSource::Assistant && e.second.t / 3600 == row.t / 3600 && e.second.excerpt == row.excerpt) return true;
  return false;
}

// Both parts' matches as one ranking: by rank, the transcript before the old rows among equals (it is
// newer), each part in its own order.
void merge(Ranked& t, Ranked& o, Ranked& into) {
  into.matches = t.matches + o.matches;
  into.restFrom = t.restFrom;
  into.restTo = t.restTo;
  span(o.restFrom, into.restFrom, into.restTo);
  span(o.restTo, into.restFrom, into.restTo);
  size_t i = 0, j = 0;
  while (i < t.top.size() || j < o.top.size()) {
    const bool takeT = j >= o.top.size() || (i < t.top.size() && t.top[i].second.rank >= o.top[j].second.rank);
    auto& e = takeT ? t.top[i++] : o.top[j++];
    if (importedSent(into, e.second)) --into.matches;   // a day row only
    else if (into.top.size() < into.keep) into.top.push_back(std::move(e));
    else span(e.second.t, into.restFrom, into.restTo);
  }
}

// An assistant text of a turn that holds outside content is outside; a turn the window did not read
// whole (its oldest, when the window stopped inside the range) counts as one.
void markTaintedReplies(Scan& scan, std::vector<SearchHit>& hits) {
  std::sort(scan.taintedTurns.begin(), scan.taintedTurns.end());
  for (SearchHit& h : hits) {
    if (h.source != HitSource::Assistant || h.outside) continue;
    const bool partial = (scan.end.kind != Pos::Z && h.turn == scan.oldestTurn) ||   // its older lines unread
                         (!scan.freshStart && h.turn == scan.newestTurn);              // its newer lines unread
    h.outside = std::binary_search(scan.taintedTurns.begin(), scan.taintedTurns.end(), h.turn) || partial;
  }
}

// The returned page of a scanned window: ranks [rank, rank + maxHits), the count and dates of the
// rest, and the next cursor.
void finish(Scan& scan, uint32_t rank) {
  SearchOutcome& out = scan.out;
  Ranked r;
  r.keep = scan.ranked.keep;
  merge(scan.ranked, scan.oldRanked, r);
  out.matches = r.matches;
  out.rankFrom = rank;
  for (size_t i = rank; i < r.top.size(); ++i) out.hits.push_back(std::move(r.top[i].second));
  markTaintedReplies(scan, out.hits);
  const uint32_t through = rank + uint32_t(out.hits.size());
  out.further = r.matches > through ? r.matches - through : 0;
  out.furtherFromT = r.restFrom;
  out.furtherToT = r.restTo;
  out.complete = scan.end.kind == Pos::Z;
  // Lane E2-SRCH3: the earlier engine's rows are read oldest first, so a window that ends inside them has read their
  // oldest part and left the newer part (up to the transcript) unread: "searched to" their oldest date said the whole
  // range below was read. It names the oldest transcript line read (none: only "older unread").
  if (scan.end.kind == Pos::O) out.readFromT = scan.transcriptFromT;
  if (out.further && through < scan.d.limits.rankedMax) out.next = cursorText(scan.start, &scan.end, through);
  else if (!out.complete) out.next = cursorText(scan.end, nullptr, 0);
}

}  // namespace

Status RowSourceRows::read(uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out, bool& end,
                           ReadStats& stats) {
  const size_t badBefore = unreadable_ ? unreadable_() : 0;
  const uint32_t t0 = now_ ? now_() : 0;
  const Status st = src_.read(after, upTo, max, out, end);
  uint64_t bytes = 0;
  for (const DayRow& r : out) bytes += r.text.size();
  stats.add(now_ ? now_() - t0 : 0, bytes);
  if (!st.ok()) return st;
  if (unreadable_) stats.gaps += uint32_t(unreadable_() - badBefore);   // lane E2-Z73: skipped, said, not Io
  return Status::success();
}

bool ReadOnlyCounted::readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) {
  const uint32_t t0 = now_ ? now_() : 0;
  const bool ok = in_.readAt(path, offset, buf, want, got);
  st_.add(now_ ? now_() - t0 : 0, ok ? got : 0);
  if (pace_) pace_();   // a chunk boundary of the scan: the card lock is not held here
  return ok;
}

std::vector<std::string> queryWords(const std::string& query) {
  std::vector<std::string> out;
  std::string w;
  auto flush = [&] {
    if (!w.empty() && std::find(out.begin(), out.end(), w) == out.end()) out.push_back(w);
    w.clear();
  };
  for (char c : query) {
    if (wordByte((unsigned char)c)) w += lower(c);
    else flush();
  }
  flush();
  return out;
}

bool matchesAll(const std::string& text, const std::vector<std::string>& words) {
  return allIn(text.data(), text.size(), words);
}

bool matchesNear(const std::string& text, const std::vector<std::string>& words) {
  if (words.empty()) return false;
  size_t prev = 0;   // the start of the line before the current one
  for (size_t start = 0; start <= text.size();) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    if (allIn(text.data() + prev, end - prev, words)) return true;   // this line with the one before it
    if (end == text.size()) return false;
    prev = start;
    start = end + 1;
  }
  return false;
}

bool cursorOk(const std::string& cursor) {
  Cursor c;
  return parseCursor(cursor, c);
}

MatchRank rankOf(const std::string& text, const std::vector<std::string>& words, size_t& spot) {
  spot = 0;
  if (words.empty() || !allIn(text.data(), text.size(), words)) return MatchRank::None;
  const size_t phrase = phraseAt(text, words);
  if (phrase != std::string::npos) {
    spot = phrase;
    return MatchRank::Phrase;
  }
  size_t count = 0;
  spot = bestLine(text, words, count);
  if (count == words.size()) return MatchRank::Line;
  return matchesNear(text, words) ? MatchRank::Near : MatchRank::None;
}

namespace {
// A window continued from its cursor.
void restore(Scan& scan, const Cursor& c) {
  scan.freshStart = false;
  scan.start = c.start;
  scan.haveStart = true;
  scan.haveEnd = c.haveEnd;
  scan.end = c.end;
  scan.continued = c.haveEnd || c.rank > 0;
}
// Round 2 (fallback-held-call:2): a continued window whose /clear scan is not done gives the call's budget to the scan
// before the transcript part is read again; still not done (`pending`): held at once with the same cursor.
Status scanFirst(Scan& scan, bool& pending) {
  pending = false;
  return scan.continued && scan.d.old ? scan.clearScan(pending) : Status::success();
}
// E2-Z75 (z72-clear-scan:0): a continued window waiting on the /clear scan: no hits, the same cursor; never its end
// rewritten, nor its ranks.
void held(SearchOutcome& out, const std::string& cursor) {
  const ReadStats card = out.card;
  out = SearchOutcome{};
  out.card = card;
  out.held = true;
  out.next = cursor;
}
}  // namespace

namespace {
// One call's window from its cursor: the scan first for a continued one (round 2), then the window, then its page.
Status runWindow(Scan& scan, const Cursor& c, const std::string& before, SearchOutcome& out) {
  if (!c.fresh) restore(scan, c);
  bool pending = false;
  const Status ps = scanFirst(scan, pending);
  if (!ps.ok()) return out.next = before, ps;
  if (pending) return held(out, before), Status::success();
  const Pos from = c.fresh ? tPos(0, 0) : c.start;
  const Status st = (from.kind == Pos::O && !scan.d.old) ? Status::success() : scanWindow(scan, from);
  if (!st.ok()) {
    out.next = before;   // the same call again: nothing of a window is returned half-ranked
    return st;
  }
  if (scan.hold) return held(out, before), Status::success();
  finish(scan, c.rank);
  return Status::success();
}
}  // namespace

Status search(const SearchDeps& d, const SearchAsk& a, SearchOutcome& out) {
  out = SearchOutcome{};
  Cursor c;
  if (!d.files || !chatKeyOk(d.chatKey) || !parseCursor(a.before, c) || (!c.fresh && c.start.kind == Pos::Z))
    return Status::fail(Err::InvalidArgument, "tx::search");
  const std::vector<std::string> words = queryWords(a.query);
  if (words.empty()) return Status::success();
  try {
    ReadOnlyCounted files(*d.files, d.nowMs, out.card, d.pace);
    Scan scan{d, files, a, words, out, Ranked{}, Ranked{}, Item{}};
    scan.startMs = d.nowMs ? d.nowMs() : 0;
    scan.ranked.keep = std::min<size_t>(c.rank + d.limits.maxHits, d.limits.rankedMax + d.limits.maxHits);
    scan.oldRanked.keep = scan.ranked.keep;
    return runWindow(scan, c, a.before, out);
  } catch (const std::bad_alloc&) {
    return Status::fail(Err::TooLarge, "tx::search.memory");
  }
}

Status verbatimFloor(TxFiles& files, const std::string& chatKey, uint64_t& floor) {
  floor = 0;
  std::vector<uint32_t> segs;
  Status s = segmentsOf(files, chatKey, segs);
  if (!s.ok() || segs.empty()) return s;
  std::string path;
  if (!segmentPath(chatKey, segs.front(), path).ok()) return Status::fail(Err::InvalidArgument, "tx::verbatimFloor");
  Item it;
  return forwardLines(files, path, kVerbatimFloorScan, [&](const char* p, size_t n) {
    LineHeader h;
    if (!checkLine(p, n, h).ok() || h.kind != ItemKind::User) return true;
    if (!decodeLine(p, n, it).ok() || it.m == 0) return true;
    floor = it.m;
    return false;
  });
}

namespace {

// The q of a segment's first whole line (0: none).
Status firstQ(TxFiles& files, const std::string& path, uint64_t& q) {
  q = 0;
  return forwardLines(files, path, kWindowMax, [&](const char* p, size_t n) {
    LineHeader h;
    if (!checkLine(p, n, h).ok()) return true;
    q = h.q;
    return false;
  });
}

// The index of the last segment whose first line is at or below q (segments roll in q order); segs.size()
// when none is.
// E2-Z59: what segmentOf saw before the first real first id: that id is above q (below), and a segment with no whole
// first line was skipped before it (torn).
struct FrontProof {
  bool below = false, torn = false;
};
Status segmentOf(TxFiles& files, const std::string& chatKey, const std::vector<uint32_t>& segs, uint64_t q,
                 size_t& pick, FrontProof* proof = nullptr) {
  pick = segs.size();
  bool seenReal = false;   // a real first id read (torn segments before it prove nothing)
  for (size_t i = 0; i < segs.size(); ++i) {
    std::string path;
    uint64_t first = 0;
    if (!segmentPath(chatKey, segs[i], path).ok()) continue;
    const Status st = firstQ(files, path, first);
    if (!st.ok()) return st;
    if (first > q) {
      if (proof && !seenReal) proof->below = true;
      break;
    }
    if (first) pick = i, seenReal = true;
    else if (proof && !seenReal) proof->torn = true;
  }
  return Status::success();
}

// "b/<turn>.txb@<off>+<len>": the payload's length (0 when the handle has none).
uint64_t handleLen(const std::string& h) {
  const size_t plus = h.rfind('+');
  uint64_t v = 0;
  return plus != std::string::npos && parseU64(h, plus + 1, h.size(), v) ? v : 0;
}

// The owner message `ln` carries the photo `ref` (decoded into `owner`).
bool carriesPhoto(const Line& ln, const std::string& quoted, const std::string& ref, Item& owner) {
  LineHeader h;
  if (!checkLine(ln.data, ln.len, h).ok() || h.kind != ItemKind::User) return false;
  if (!containsFolded(ln.data, ln.len, quoted) || !decodeLine(ln.data, ln.len, owner).ok()) return false;
  return std::any_of(owner.parts.begin(), owner.parts.end(),
                     [&](const Part& p) { return p.kind == PartKind::Image && p.ref == ref; });
}

}  // namespace


namespace {
// E2-Z59: below the first real first id, with a torn segment before it (unreadable) or with segments before the
// front one gone (left; the first segment is 1).
ItemGone goneOf(const FrontProof& p, const std::vector<uint32_t>& segs) {
  if (!p.below) return ItemGone::No;
  if (p.torn) return ItemGone::Unreadable;
  return segs.front() > 1 ? ItemGone::Left : ItemGone::No;
}
}  // namespace

Status findItem(TxFiles& files, const std::string& chatKey, uint64_t q, Item& out, ItemGone* gone) {
  if (!chatKeyOk(chatKey) || q == 0) return Status::fail(Err::InvalidArgument, "tx::findItem");
  std::vector<uint32_t> segs;
  size_t pick = 0;
  Status st = segmentsOf(files, chatKey, segs);
  FrontProof proof;
  if (st.ok()) st = segmentOf(files, chatKey, segs, q, pick, &proof);
  if (!st.ok()) return st;
  if (gone) *gone = goneOf(proof, segs);
  bool found = false;
  for (size_t i = pick; i < segs.size() && !found && st.ok(); ++i) {
    std::string path;
    if (!segmentPath(chatKey, segs[i], path).ok()) continue;
    st = forwardLines(files, path, SIZE_MAX, [&](const char* p, size_t n) {
      LineHeader h;
      if (!checkLine(p, n, h).ok() || h.q != q) return true;
      found = decodeLine(p, n, out).ok();
      return !found;
    });
  }
  if (!st.ok()) return st;
  return found ? Status::success() : Status::fail(Err::NotFound, "tx::findItem");
}

namespace {
// The ref of the "[image k/n ref=<16 hex>]" or "[image k/n ref=<16 hex>, sent <time>]" bracket that ends right before
// `at` (its ']' at at - 1), "" when the text before `at` is no such bracket.
std::string bracketRefBefore(const std::string& x, size_t at) {
  if (at < 2 || x[at - 1] != ']') return std::string();
  const size_t tag = x.rfind("[image ", at);
  const size_t r = tag == std::string::npos ? tag : x.find("ref=", tag);
  if (r == std::string::npos || r + 20 > at - 1 || x.find(']', tag) != at - 1) return std::string();
  const size_t h = r + 4;
  for (size_t i = h; i < h + 16; ++i)
    if (!std::isxdigit((unsigned char)x[i])) return std::string();
  if (h + 16 != at - 1 && x.compare(h + 16, 7, ", sent ") != 0) return std::string();
  return x.substr(h, 16);
}
bool holdsImage(const Item& it, const std::string& hex) {
  for (const Part& p : it.parts)
    if (p.kind == PartKind::Image && p.ref.size() == hex.size() + 1 && p.ref[0] == 'p' && p.ref.compare(1, hex.size(), hex) == 0)
      return true;
  return false;
}
}  // namespace

std::string ownerTextShown(const Item& it) {
  if (it.kind != ItemKind::User || it.parts.empty()) return it.x;
  const std::string suffix = kAttachedSuffix;
  const std::string& x = it.x;
  std::string out;
  size_t from = 0;
  for (size_t at = x.find(suffix); at != std::string::npos; at = x.find(suffix, at + suffix.size())) {
    const std::string hex = bracketRefBefore(x, at);
    if (hex.empty() || !holdsImage(it, hex)) continue;   // the owner's own words
    out.append(x, from, at - from);
    from = at + suffix.size();
  }
  if (!from) return x;
  out.append(x, from, std::string::npos);
  return out;
}

Status itemText(TxFiles& files, const std::string& chatKey, const Item& it, const TextPage& page, std::string& out,
                size_t& total) {
  out.clear();
  total = 0;
  if (!it.handle.empty() && (it.kind == ItemKind::Result || it.kind == ItemKind::Assistant)) {
    total = size_t(handleLen(it.handle));
    TxLog log(files, chatKey);
    return log.readBulk(it.handle, page.offset, page.limit, out);
  }
  const std::string whole = it.kind == ItemKind::Call ? it.args : ownerTextShown(it);   // E2-Z68: a view of a message
  total = whole.size();
  if (page.offset < whole.size()) out = whole.substr(page.offset, page.limit);
  return Status::success();
}

namespace {
// The end of the prefixed id "<pre>r<digits>" that starts at `s` of `text`, else 0.
size_t prefixedIdEnd(const std::string& text, size_t s, const std::string& pre) {
  size_t e = s + pre.size() + 1;
  if (text.compare(s, pre.size(), pre) != 0 || e >= text.size() || text[e - 1] != 'r') return 0;
  if (!std::isdigit((unsigned char)text[e])) return 0;
  while (e < text.size() && std::isdigit((unsigned char)text[e])) ++e;
  return e;
}
}  // namespace

size_t shownIdStart(const std::string& text, size_t at, const std::string& pre) {
  if (pre.empty() || at == 0 || at >= text.size()) return at;
  size_t s = at;
  while (s > 0 && at - s < 12 && std::isalnum((unsigned char)text[s - 1])) --s;
  if (s > 0 && text[s - 1] != ' ' && text[s - 1] != '\n') return at;   // an id follows a space or opens a line
  return at < prefixedIdEnd(text, s, pre) ? s : at;
}

Status findPhoto(TxFiles& files, const std::string& chatKey, const std::string& ref, Item& owner, bool& found,
                 PhotoScan& scan) {
  found = false;
  if (!chatKeyOk(chatKey) || ref.size() < 2 || ref[0] != 'p') return Status::fail(Err::InvalidArgument, "tx::findPhoto");
  try {
    ReadStats stats;
    ReadOnlyCounted counted(files, scan.nowMs, stats);
    std::vector<uint32_t> segs;
    Status st = segmentsOf(counted, chatKey, segs);
    Backward rd(counted, chatKey, segs);
    if (st.ok()) st = rd.start(0, 0);
    const std::string quoted = "\"" + ref + "\"";
    bool none = false;
    uint64_t newest = 0;
    while (st.ok() && !found) {
      if (stats.bytes > kPhotoScanBytes || (scan.nowMs && stats.totalMs > scan.cardMs))
        return Status::fail(Err::TooLarge, "tx::findPhoto.budget");
      Line ln;
      st = rd.next(ln, none);
      if (!st.ok() || none) break;
      LineHeader h;
      if (checkLine(ln.data, ln.len, h).ok()) span(h.t, scan.readFromT, newest);
      found = carriesPhoto(ln, quoted, ref, owner);
    }
    return st;
  } catch (const std::bad_alloc&) {
    return Status::fail(Err::TooLarge, "tx::findPhoto.memory");
  }
}

namespace {
// One line read back while looking for turn `turn`: `past` once a line older than the turn follows it.
bool lineOfTurnOutside(const Line& ln, uint32_t turn, const std::function<bool(const Item& it)>& outside, Item& it,
                       bool& seen, bool& past) {
  LineHeader h;
  if (!checkLine(ln.data, ln.len, h).ok() || (h.turn != turn && !seen)) return false;
  past = h.turn != turn;
  seen = true;
  if (past || (h.kind != ItemKind::Result && h.kind != ItemKind::DeviceNote && h.kind != ItemKind::User)) return false;
  return decodeLine(ln.data, ln.len, it).ok() && marksItsTurn(it, outside(it));
}
}  // namespace

Status turnHoldsOutside(TxFiles& files, const std::string& chatKey, uint32_t turn,
                        const std::function<bool(const Item& it)>& outside, bool& holds) {
  holds = false;
  if (!chatKeyOk(chatKey) || !turn || !outside) return Status::fail(Err::InvalidArgument, "tx::turnHoldsOutside");
  try {
    std::vector<uint32_t> segs;
    Status st = segmentsOf(files, chatKey, segs);
    Backward rd(files, chatKey, segs);
    if (st.ok()) st = rd.start(0, 0);
    Item it;
    bool none = false, seen = false, past = false;
    while (st.ok() && !holds && !past) {
      Line ln;
      st = rd.next(ln, none);
      if (!st.ok() || none) break;
      holds = lineOfTurnOutside(ln, turn, outside, it, seen, past);
    }
    return st;
  } catch (const std::bad_alloc&) {
    return Status::fail(Err::TooLarge, "tx::turnHoldsOutside.memory");
  }
}

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
