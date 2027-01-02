#pragma once
// file_search - the words of a query inside the stored files one person may read (engine 2's search scope files; lane
// E2-SAY1, ruling 693). One scan for the device and a hosted Nimbus: each file is read to its end, in slices, and every
// file read_file takes for text is searched, whatever its ending. What was not searched is named: a file that holds no
// text (a PDF, an office file) or that the card did not give. Pictures and recordings are no text and are not counted.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "nimbus/orch/file_store.h"
#include "nimbus/orch/tool_registry.h"   // Principal

namespace nimbus {
namespace orch {

inline constexpr size_t kFileSearchFiles = 512;        // the newest files one search reads
inline constexpr size_t kFileSearchSlice = 32 * 1024;  // bytes per read
inline constexpr size_t kFileSearchNamed = 3;          // files named among those not searched

struct FileSearchHit {
  std::string path;      // project/name
  std::string excerpt;   // the window around the first matching word, on one line
  int score = 0;
  bool outside = false;  // another person's file, or one that holds outside content (its folder: plain::outsideFolder)
};
struct FileSearchFound {
  std::vector<FileSearchHit> hits;       // best first, the newer one before of two alike
  size_t scanned = 0, candidates = 0;    // files done with, of those that could hold text
  uint64_t oldestT = 0;                  // the oldest file done with, epoch seconds (0: unknown)
  size_t unread = 0;                     // of the scanned: not searched, or not to the end
  std::string unreadNames;               // the first kFileSearchNamed of them: "docs/a.pdf, docs/b.docx"
};
struct FileSearchIo {
  // `len` bytes of the file from `at` (all inside its size); false when the card did not give them all.
  std::function<bool(const FileEntry& e, uint64_t at, size_t len, std::string& out)> read;
  // Asked after each slice; false ends the search there (null: it runs to its end).
  std::function<bool()> goOn;
};

// A PDF by its name: it can pass for text by its first bytes, and holds none that can be read here.
bool namesPdf(std::string_view name);
// One by its bytes: the head of a PDF stands at its start, or a few bytes behind it (E2-CURA).
bool holdsPdf(std::string_view bytes);

// `project` "" = every project. Holds pointers into the store while it runs: the caller holds the store's lock.
FileSearchFound searchFiles(const FileStore& store, const Principal& who, const std::string& project,
                            const std::string& query, const FileSearchIo& io);

}  // namespace orch
}  // namespace nimbus
