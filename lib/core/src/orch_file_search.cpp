// orch_file_search - nimbus/orch/file_search.h: the scan behind engine 2's search scope files, device and hosted (lane
// E2-SAY1). Engine-2 images and the host only (tools/engine/engine2_only.txt).
#include "nimbus/orch/file_search.h"

#include <algorithm>
#include <cstdlib>

#include "nimbus/orch/file_aids.h"   // detail::join
#include "nimbus/orch/lexical.h"
#include "nimbus/utf8.h"

namespace nimbus {
namespace orch {

namespace {

constexpr size_t kBefore = 40, kWidth = 160;   // the excerpt: bytes ahead of the word, and in all

enum class Read : uint8_t { Whole, NotText, CardError, Stopped };

bool blank(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

// One file's scan. A slice is searched up to its last blank and the rest goes in front of the next, so no word is cut in
// two; where no blank stands (one long line of data) the slices overlap by the longest word instead.
struct Scan {
  const FileEntry& e;
  const LexQuery& words;
  const FileSearchIo& io;
  LexTally tally;
  uint64_t firstAt = 0;   // the first matching word, a byte of the file

  void look(const std::string& buf, size_t end, uint64_t base) {
    const bool had = tally.mask != 0;
    lexTally(buf.data(), end, words, tally);
    if (!had && tally.mask) firstAt = base + lexFirstHit(buf.data(), end, words);
  }

  static size_t lastBlank(const std::string& buf) {
    const size_t stop = buf.size() > kTextSniffBytes ? buf.size() - kTextSniffBytes : 0;
    for (size_t i = buf.size(); i > stop; --i)
      if (blank(buf[i - 1])) return i;
    return 0;
  }

  Read run() {
    std::string buf, part;
    uint64_t base = 0;   // where in the file buf starts
    for (uint64_t at = 0; at < e.bytes;) {
      const size_t want = size_t(std::min<uint64_t>(kFileSearchSlice, e.bytes - at));
      part.clear();
      if (!io.read(e, at, want, part) || part.size() != want) return Read::CardError;
      if (at == 0 && !fileReadableAsText(e.name, part)) return Read::NotText;
      at += want;
      buf += part;
      const size_t cut = at < e.bytes ? lastBlank(buf) : buf.size();
      look(buf, cut ? cut : buf.size(), base);
      const size_t done = cut ? cut : buf.size() - std::min(buf.size(), size_t(kLexMaxTermLen));
      base += done;
      buf.erase(0, done);
      if (at < e.bytes && io.goOn && !io.goOn()) return Read::Stopped;
    }
    return Read::Whole;
  }

  // The window around the first matching word, on one line; "" when the card did not give it.
  std::string excerpt() const {
    const uint64_t from = firstAt > kBefore + 4 ? firstAt - kBefore - 4 : 0;
    std::string span;
    if (!io.read(e, from, size_t(std::min<uint64_t>(kBefore + kWidth + 8, e.bytes - from)), span)) return std::string();
    std::string s = utf8Window(span, size_t(firstAt - from), kBefore, kWidth);
    for (char& c : s)
      if (blank(c)) c = ' ';
    return s;
  }
};

// qsort's order (a fraction of std::sort's code): the newer file first, then by name.
int newerFirst(const void* a, const void* b) {
  const FileEntry &x = **static_cast<const FileEntry* const*>(a), &y = **static_cast<const FileEntry* const*>(b);
  if (x.createdAt != y.createdAt) return x.createdAt > y.createdAt ? -1 : 1;
  return x.name.compare(y.name);
}

// The files that could hold text, newest first.
std::vector<const FileEntry*> textFiles(const FileStore& store, const Principal& who, const std::string& project) {
  const bool shared = who.owner || who.perms().readShared;
  std::vector<const FileEntry*> docs;
  store.readablePage(project, 0, SIZE_MAX, [&](const FileEntry& e) {
    const FileKind k = fileKindForName(e.name);
    return k != FileKind::Image && k != FileKind::Audio && store.readableBy(e, who.ns, who.owner, shared);
  }, [&](const FileEntry& e) { docs.push_back(&e); });
  if (!docs.empty()) std::qsort(docs.data(), docs.size(), sizeof(docs[0]), newerFirst);
  return docs;
}

std::string pathOf(const FileEntry& e) { return aids::detail::join({e.project, "/", e.name}); }

void nameUnread(FileSearchFound& out, const FileEntry& e) {
  if (++out.unread > kFileSearchNamed) return;
  if (out.unread > 1) out.unreadNames += ", ";
  out.unreadNames += pathOf(e);
}

}  // namespace

bool namesPdf(std::string_view name) {
  const std::string_view end = name.size() < 4 ? std::string_view() : name.substr(name.size() - 4);
  return end.size() == 4 && end[0] == '.' && (end[1] | 32) == 'p' && (end[2] | 32) == 'd' && (end[3] | 32) == 'f';
}

bool holdsPdf(std::string_view bytes) { return bytes.substr(0, 1024).find("%PDF-") != std::string_view::npos; }

FileSearchFound searchFiles(const FileStore& store, const Principal& who, const std::string& project,
                            const std::string& query, const FileSearchIo& io) {
  FileSearchFound out;
  const LexQuery words = lexParse(query);
  const std::vector<const FileEntry*> docs = textFiles(store, who, project);
  out.candidates = docs.size();
  for (size_t i = 0; i < docs.size() && i < kFileSearchFiles; ++i) {
    const FileEntry& e = *docs[i];
    Scan scan{e, words, io, LexTally(), 0};
    const Read got = namesPdf(e.name) ? Read::NotText : scan.run();
    ++out.scanned;
    out.oldestT = e.createdAt;
    if (got != Read::Whole) nameUnread(out, e);
    if (scan.tally.mask) {   // to its place by the rank: the newer one before of two alike
      std::vector<FileSearchHit>& hits = out.hits;
      hits.push_back({pathOf(e), scan.excerpt(), lexRank(scan.tally), e.outside || !store.ownedBy(e, who.ns, false)});
      for (size_t k = hits.size() - 1; k && hits[k - 1].score < hits[k].score; --k) std::swap(hits[k - 1], hits[k]);
    }
    if (got == Read::Stopped || (io.goOn && !io.goOn())) break;
  }
  return out;
}

}  // namespace orch
}  // namespace nimbus
