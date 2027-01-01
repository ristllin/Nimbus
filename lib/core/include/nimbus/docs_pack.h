#pragma once
// Docs pack (W13) - the device's OWN documentation, embedded in the firmware
// image so the Orchestrator model can consult it (docs.list / docs.search /
// docs.read) instead of guessing what it can or cannot do.
//
// The tables live in the GENERATED nimbus/docs_pack_gz.h (tools/gen_docs_pack.py -
// edit docs/, re-run; the pack rides firmware.bin, so OTA updates it and it can
// never version-skew). The bodies ride as gzip blocks of up to kDocsBlockMax bytes
// (lane E2-SIZE1: the text was the second largest piece of the image); ids and
// titles stay plain. nimbus/docs_pack_data.h holds the same pack as readable text,
// for the tests and the text lints: no image links it.
//
// This module is the portable, host-tested access layer. A call that needs a body
// unpacks one block into working memory (PSRAM on the device), uses it and gives it
// back before it returns: nothing is kept, so calls from different tasks never meet.

#include <cstddef>
#include <cstdint>
#include <string>

namespace nimbus {
namespace docs {

// The most text one block unpacks to.
inline constexpr size_t kDocsBlockMax = 16 * 1024;

// One gzip member in flash.
struct DocBlock {
  const uint8_t* gz;
  uint32_t gzLen;
};

// One `##` section of a curated doc, split at BUILD time so every body fits
// under the head-loop's per-tool-result clamp. id = "<file-slug>#<heading-slug>".
// The body is bytes at .. at+len of the unpacked block.
struct DocSection {
  const char* id;
  const char* title;
  const DocBlock* block;
  uint16_t at;
  uint16_t len;
};

// One section as readable text (nimbus/docs_pack_data.h).
struct DocText {
  const char* id;
  const char* title;
  const char* body;
};

// One curated doc file: its sections are the contiguous run
// kDocsSections[first .. first+count) - cheap grouped listing, no runtime scan.
struct DocFile {
  const char* slug;
  const char* title;
  unsigned short first;
  unsigned short count;
  const char* path = nullptr;  // in the repository (docs.online reads it there)
};

size_t sectionCount();
const DocSection& section(size_t i);
size_t fileCount();
const DocFile& file(size_t i);

// Exact-id lookup; nullptr when unknown.
const DocSection* find(const std::string& id);
// The file whose slug matches; nullptr when unknown.
const DocFile* findFile(const std::string& slug);

// Appends the section's body to `out`. False, and `out` as it was, when there is
// no working memory for its block right now.
bool appendBody(const DocSection& s, std::string& out);

// Ranked keyword search over title+body, by the shared word rule
// (nimbus/orch/lexical.h, CUM-515): a section matches when ANY counted word of
// the query occurs; sections holding more of the words rank first, then more
// occurrences, then table order. Fills out[0..n) best-first; returns n (never
// more than max, and at most 16), or kUnread when there is no working memory to
// read the bodies right now (never "no match" for text it did not read).
//
// Every hit comes with its snippet, one line around the earliest occurrence of any
// counted query word in the body (title fallback: the body's first line), <= ~160
// bytes, trimmed at UTF-8 boundaries. It is taken while the walk has the section's
// block unpacked, so one search unpacks each block once, however many hits it has.
struct DocHit {
  const DocSection* section = nullptr;
  std::string snippet;
};
inline constexpr size_t kUnread = SIZE_MAX;
size_t search(const std::string& query, DocHit* out, size_t max);

// For an honest unknown-id error: up to max near-miss ids (same file prefix,
// or ids containing the heading part), comma-separated; empty when none.
std::string nearMisses(const std::string& id, size_t max);

#if defined(NIMBUS_DOCS_SWITCHABLE)
// The hosted daemon only (lane E2-Z9): the pack every call above reads from now on (engine 2's, when the
// instance runs engine 2). Call before any other thread reads the pack.
void usePack(const DocSection* sections, size_t sectionCount, const DocFile* files, size_t fileCount);
#endif

}  // namespace docs
}  // namespace nimbus
