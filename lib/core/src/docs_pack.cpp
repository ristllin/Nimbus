#include "nimbus/docs_pack.h"

#include <cstring>
#include <utility>

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "nimbus/docs_pack_e2_gz.h"   // GENERATED: engine 2's pages only (CURATED_E2, lane E2-Z3)
#else
#include "nimbus/docs_pack_gz.h"   // GENERATED tables (tools/gen_docs_pack.py)
#endif
#include "nimbus/inflate.h"
#include "nimbus/orch/lexical.h"      // the shared word-match rule (CUM-515)
#include "nimbus/orch/psram_alloc.h"  // workingAlloc: PSRAM on the device

namespace nimbus {
namespace docs {
#if defined(NIMBUS_DOCS_SWITCHABLE)
// Lane E2-Z9: the hosted daemon (nimbusd) is one binary for both engines, so it links the pack above and
// switches to engine 2's at start when engine 2 runs (usePack). A device image is built for one engine and
// never defines NIMBUS_DOCS_SWITCHABLE: the names below then are the table's own, byte for byte.
namespace {
const DocSection* gSections = kDocsSections;
size_t gSectionCount = kDocsSectionCount;
const DocFile* gFiles = kDocsFiles;
size_t gFileCount = kDocsFileCount;
}  // namespace
void usePack(const DocSection* sections, size_t sectionCount, const DocFile* files, size_t fileCount) {
  gSections = sections;
  gSectionCount = sectionCount;
  gFiles = files;
  gFileCount = fileCount;
}
#define NIMBUS_DOCS_SECTIONS gSections
#define NIMBUS_DOCS_SECTION_COUNT gSectionCount
#define NIMBUS_DOCS_FILES gFiles
#define NIMBUS_DOCS_FILE_COUNT gFileCount
#else
#define NIMBUS_DOCS_SECTIONS kDocsSections
#define NIMBUS_DOCS_SECTION_COUNT kDocsSectionCount
#define NIMBUS_DOCS_FILES kDocsFiles
#define NIMBUS_DOCS_FILE_COUNT kDocsFileCount
#endif


namespace {

// One unpacked block in working memory, for the length of one call. The sections of a
// block follow each other in the table, so a walk over the pack unpacks each block once.
class BlockReader {
 public:
  BlockReader() : mem_(static_cast<Mem*>(orch::workingAlloc(sizeof(Mem)))) {}
  ~BlockReader() { orch::workingFree(mem_); }
  BlockReader(const BlockReader&) = delete;
  BlockReader& operator=(const BlockReader&) = delete;

  // The section's body (s.len bytes, no terminator), good until the next call; nullptr
  // when there is no memory (or the block is damaged, which the generator's check and
  // the image's own hash rule out).
  const char* body(const DocSection& s) {
    if (!mem_) return nullptr;
    if (s.block != held_) {
      size_ = gz::unpack(s.block->gz, s.block->gzLen, mem_->text, sizeof mem_->text, mem_->tables);
      held_ = s.block;
    }
    return (size_t)s.at + s.len <= size_ ? reinterpret_cast<const char*>(mem_->text) + s.at : nullptr;
  }

 private:
  struct Mem {
    gz::Tables tables;
    uint8_t text[kDocsBlockMax];
  };
  Mem* mem_;
  const DocBlock* held_ = nullptr;
  size_t size_ = 0;
};

// Rank of one section for a parsed query: title + body scanned in place, never joined
// into a heap copy. Words held first, then words in the title (lane E2-KNOW1: a short page
// about a thing beats a long one that names it often), then occurrences. 0 = no counted word occurs.
int sectionRank(const DocSection& s, const char* body, const orch::LexQuery& q) {
  orch::LexTally t;
  orch::lexTally(s.title, std::strlen(s.title), q, t);
  const int inTitle = t.coverage();
  orch::lexTally(body, s.len, q, t);
  const int r = orch::lexRank(t);
  return r ? r + inTitle * 1000 + t.coverage() * 8000 : 0;
}

// Insert a hit with rank `r` into the best-first top list out[0..n) (capacity max), which has
// room for it (takes()). Ties keep table order: a later section never displaces an equal one.
void insertRanked(DocHit* out, int* ranks, size_t& n, size_t max, DocHit&& hit, int r) {
  if (n < max) n++;          // room to grow; else the worst entry is overwritten
  size_t at = n - 1;
  while (at > 0 && ranks[at - 1] < r) {
    out[at] = std::move(out[at - 1]);
    ranks[at] = ranks[at - 1];
    at--;
  }
  out[at] = std::move(hit);
  ranks[at] = r;
}

bool takes(const int* ranks, size_t n, size_t max, int r) { return r > 0 && (n < max || r > ranks[n - 1]); }

// Most hits one search ranks (the tools ask for 8). Bounds the rank scratch.
constexpr size_t kSearchMax = 16;

// Back a byte offset up to the start of a UTF-8 code point.
size_t utf8Floor(const char* s, size_t pos) {
  while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
  return pos;
}

std::string trimmed(const char* s, size_t n) {
  while (n && (*s == ' ' || *s == '\t')) s++, n--;
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
  return std::string(s, n);
}

// The one-line snippet of a body (search() in docs_pack.h says which line).
std::string snippetOf(const char* body, size_t bodyLen, const orch::LexQuery& q) {
  size_t pos = orch::lexFirstHit(body, bodyLen, q);
  if (pos == std::string::npos) pos = 0;   // words only in the title -> first line
  // The line containing the hit (scanned in the unpacked body, no lowered copy).
  size_t a = pos;
  while (a > 0 && body[a - 1] != '\n') a--;
  size_t b = pos;
  while (b < bodyLen && body[b] != '\n') b++;
  // Bound to ~160 bytes around the hit, cut at UTF-8 boundaries. The end is
  // clamped to the line BEFORE it is floored, so the floor never reads past it.
  const size_t kMax = 160;
  if (b - a > kMax) {
    size_t start = (pos > a + 40) ? utf8Floor(body, pos - 40) : a;
    size_t end = start + kMax;
    end = (end >= b) ? b : utf8Floor(body, end);
    a = start;
    b = end;
  }
  return trimmed(body + a, b - a);
}

// "What can you do" holds common words alone, and those rank no section: its hits are the first ones of the page that answers it
// (docs/plain/help.md, in engine 2's pack).
size_t helpHits(const orch::LexQuery& q, DocHit* out, size_t max) {
  const DocFile* const f = findFile("help");
  if (!f) return 0;
  const size_t n = f->count < 3 ? f->count : 3;
  BlockReader blocks;
  size_t at = 0;
  for (; at < n && at < max; at++) {
    const DocSection& s = section(f->first + at);
    const char* body = blocks.body(s);
    if (!body) return kUnread;
    out[at] = DocHit{&s, snippetOf(body, s.len, q)};
  }
  return at;
}

}  // namespace

size_t sectionCount() { return NIMBUS_DOCS_SECTION_COUNT; }
const DocSection& section(size_t i) { return NIMBUS_DOCS_SECTIONS[i]; }
size_t fileCount() { return NIMBUS_DOCS_FILE_COUNT; }
const DocFile& file(size_t i) { return NIMBUS_DOCS_FILES[i]; }

const DocSection* find(const std::string& id) {
  for (size_t i = 0; i < NIMBUS_DOCS_SECTION_COUNT; i++)
    if (id == NIMBUS_DOCS_SECTIONS[i].id) return &NIMBUS_DOCS_SECTIONS[i];
  return nullptr;
}

const DocFile* findFile(const std::string& slug) {
  for (size_t i = 0; i < NIMBUS_DOCS_FILE_COUNT; i++)
    if (slug == NIMBUS_DOCS_FILES[i].slug) return &NIMBUS_DOCS_FILES[i];
  return nullptr;
}

bool appendBody(const DocSection& s, std::string& out) {
  BlockReader r;
  const char* body = r.body(s);
  if (!body) return false;
  out.append(body, s.len);
  return true;
}

size_t search(const std::string& query, DocHit* out, size_t max) {
  if (max > kSearchMax) max = kSearchMax;
  if (max == 0) return 0;
  const orch::LexQuery q = orch::lexParse(query);
  if (q.onlyCommonWords()) return helpHits(q, out, max);
  int ranks[kSearchMax];
  size_t n = 0;
  BlockReader blocks;
  for (size_t i = 0; i < NIMBUS_DOCS_SECTION_COUNT; i++) {
    const DocSection& s = NIMBUS_DOCS_SECTIONS[i];
    const char* body = blocks.body(s);
    if (!body) return kUnread;
    const int r = sectionRank(s, body, q);
    if (takes(ranks, n, max, r)) insertRanked(out, ranks, n, max, DocHit{&s, snippetOf(body, s.len, q)}, r);
  }
  return n;
}

std::string nearMisses(const std::string& id, size_t max) {
  const size_t hash = id.find('#');
  const std::string fileSlug = (hash == std::string::npos) ? id : id.substr(0, hash);
  const std::string head = (hash == std::string::npos) ? id : id.substr(hash + 1);
  std::string out;
  size_t n = 0;
  auto push = [&](const char* sid) {
    if (n >= max) return;
    if (!out.empty()) out += ", ";
    out += sid;
    n++;
  };
  // Same file first (the most likely mistake is a wrong heading slug)...
  for (size_t i = 0; i < NIMBUS_DOCS_SECTION_COUNT && n < max; i++) {
    const char* sid = NIMBUS_DOCS_SECTIONS[i].id;
    if (std::strncmp(sid, fileSlug.c_str(), fileSlug.size()) == 0 &&
        sid[fileSlug.size()] == '#')
      push(sid);
  }
  // ...then any id containing the heading part.
  if (!head.empty()) {
    for (size_t i = 0; i < NIMBUS_DOCS_SECTION_COUNT && n < max; i++) {
      const char* sid = NIMBUS_DOCS_SECTIONS[i].id;
      if (std::strncmp(sid, fileSlug.c_str(), fileSlug.size()) == 0 &&
          sid[fileSlug.size()] == '#')
        continue;   // already offered above
      if (std::strstr(sid, head.c_str())) push(sid);
    }
  }
  return out;
}

}  // namespace docs
}  // namespace nimbus
