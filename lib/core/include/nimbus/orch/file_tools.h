#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "nimbus/orch/file_aids.h"       // the CSV scan, the line-picked edit, the append facts
#include "nimbus/orch/file_store.h"      // FileStore - the index, ownership and quotas
#include "nimbus/orch/path_rules.h"      // StorePath, PathRule - the path rule
#include "nimbus/orch/tool_registry.h"   // ToolRegistry, ToolResult, Principal
#include "nimbus/orch/tx/digest.h"       // RecentFile

// file_tools - the engine-2 plain file tools (PRD section 4): read_file, write_file,
// append_file, edit_file and list_files, and delete_file where the binding can remove (E2-VERB). Each does what its name says:
//   - read_file returns the whole file up to the head's read cap, with exact paging:
//     following next_offset rebuilds the file byte for byte at every cap, and every cut
//     falls on a UTF-8 boundary, after a line end when one sits in the page's second half;
//   - write_file creates a file, or replaces one only when if_exists=replace;
//   - append_file only appends (it never replaces, re-keys or skips a row);
//   - read_file with column/from/to/sum filters CSV rows and totals named columns on the
//     device (file_aids.h's scan: exact decimals, every row left out named by line);
//   - edit_file replaces exact text, and zero matches or several without all=true or line
//     are errors; line picks the whole-line match at that line (file_aids.h's editFile,
//     streamed, results with current line numbers);
//   - append_file writes a newline first when the file does not end in one, and names an
//     appended line identical to one of the file's last 64 lines;
//   - list_files lists newest first, 40 at a time, with the true remainder;
//   - delete_file removes one file the caller may write (behind more; lane E2-TOOLS);
//   - every write returns what changed; an unknown argument is an error naming the
//     accepted ones; paths follow path_rules.h; the one content refusal is a stub line
//     (tx::looksLikeStub, lane E2-VERB), which stands for text the request did not show.
//
// The library holds the rules; a binding (the device's file store, nimbusd's) supplies
// the card through FileToolsIo. Card time is bounded by construction, so no single
// card-lock hold exceeds the PRD's 150 ms gate at the content caps (Ruling 19):
//   - every raw card op runs inside locked(), and each locked() is one hold;
//   - reads go 8 KB per hold, part-file writes 4 KB per hold; an append is one op of at
//     most contentCap bytes; the swap and the index entry update share one commit hold;
//     the index rewrite (persistIndex) has a hold of its own.
// Portable, Arduino-free, host-tested (test_file_tools).
namespace nimbus::orch {

// Bytes per read hold and per part-file write hold.
inline constexpr size_t kFileReadSlice = 8192;
inline constexpr size_t kFileWriteSlice = 4096;
// The smallest read_file limit.
// The page floor (ruling 95): a read's limit under this is raised to it, so no read returns
// a uselessly small page (a 150 B page of a table holds a row or two).
inline constexpr size_t kFileReadFloor = 2048;

struct FileToolsConfig {
  // write_file content, append_file text, and edit_file old and new, per call: 12,000 B
  // on 120 s hosts, 4,096 B on 60 s hosts (PRD section 4), as write_file's schema states.
  size_t contentCap = 12000;
  // The most one read_file returns (the head's budget for one result).
  size_t readCap = 32768;   // one page, in bytes; a caller whose head takes less gets less (Principal::readPage)
  // The largest file edit_file rewrites.
  size_t editMax = 1048576;   // G95 (E2-Z8): engine 1's files.edit took 1 MB
  // Files up to this size get lines= in read_file and append_file results.
  size_t lineCountMax = 131072;
  // list_files entries per call.
  size_t listMax = 40;
};

// The card seam a binding supplies. The raw ops (readAt .. persistIndex) are called only
// inside locked(); a binding takes its card lock in locked() and never inside a raw op.
class FileToolsIo;

// What tells a stored file's content from another's under the same name (lane E2-ASK2). `read`: its checksum is known; one that
// the index does not know is read whole, a card hold a piece. False: no such file.
struct StoredSum {
  uint64_t bytes = 0, hash = 0;
  uint32_t at = 0;   // epoch seconds (0: not known)
  bool read = false;
};
bool storedSum(FileToolsIo& io, const std::string& path, StoredSum& out);

class FileToolsIo {
 public:
  virtual ~FileToolsIo() = default;
  // Run fn under the card lock: one hold. False when there is no store (no card); fn
  // did not run.
  virtual bool locked(const std::function<void()>& fn) = 0;
  // The file index. Valid inside locked() only.
  virtual FileStore& index() = 0;
  // Read at most len bytes of the stored file from offset into out (replacing it).
  virtual bool readAt(const std::string& project, const std::string& name, uint64_t offset, size_t len,
                      std::string& out) = 0;
  // Add bytes to the end of the stored file, creating it when it is missing. All or
  // nothing: on false the file is as it was (a torn append is cut back to the old size).
  virtual bool append(const std::string& project, const std::string& name, std::string_view bytes) = 0;
  // append, and on false how many of the bytes stayed at the file's end because the card
  // refused the cut back (0: the file is as it was). Default: append's all or nothing.
  virtual bool appendCounted(const std::string& project, const std::string& name, std::string_view bytes,
                             uint64_t& landed) {
    landed = 0;
    return append(project, name, bytes);
  }
  // Another writer of the same store holds it (a web upload in progress): no change starts
  // (the old engine refuses its own writes the same way). Called inside a hold.
  virtual bool writeBusy() { return false; }
  // The change the next raw op of this hold makes (lane E2-FSAFE, ruling 112): called inside
  // the commit hold right before the change's first byte. A binding with a journal notes it
  // here and drops the note once the index rewrite has landed. False: nothing was changed and
  // the change is refused. Default: no journal.
  struct Change {
    char op = 'w';            // 'w' write or replace (the part swap), 'a' append, 'd' delete
    std::string person;       // the caller's namespace (a new file's owner)
    std::string project, name;
    int64_t before = -1;      // the stored size before the change; -1: a new file
    uint64_t bytes = 0;       // an append's length; a write's or an edit's new size
  };
  virtual bool journal(const Change& c) {
    (void)c;
    return true;
  }
  // Write bytes to this file's part file (first: start it empty). The part file is the
  // file tools' own (never the web upload's), outside the index; one write per path runs
  // at a time (the binding serializes file tool calls, or names the part per call).
  virtual bool partWrite(const std::string& project, const std::string& name, std::string_view bytes,
                         bool first) = 0;
  // Put the finished part file in place of the stored file, with no moment where the
  // file is gone (file_swap.h). False: the stored file is as it was.
  virtual bool partSwap(const std::string& project, const std::string& name) = 0;
  // Remove the part file (after a refusal or a failed write).
  virtual void partDiscard(const std::string& project, const std::string& name) = 0;
  // Write index().dump() durably.
  virtual bool persistIndex() = 0;
  // Room for a file of `addBytes` at project/name; a binding may reclaim regenerable
  // copies here (FileStore::planEviction), each removal counting toward this one hold's
  // time. Default: the index's own rule.
  virtual bool roomFor(const std::string& project, const std::string& name, uint64_t addBytes, std::string& err) {
    return !index().wouldExceed(project, name, addBytes, err);
  }
  // Remove the stored file (the tools then drop its index entry). False: it is as it was.
  // Default: no delete on this host.
  virtual bool remove(const std::string& project, const std::string& name) {
    (void)project;
    (void)name;
    return false;
  }
  // Called at the top of every hold that reads the target's index entry. A binding whose
  // index can lag the bytes another writer stored brings the entry to the size on its card
  // here (never the bytes to the entry: ruling 112). Default: the index is the truth.
  virtual void sync(const std::string& project, const std::string& name) {
    (void)project;
    (void)name;
  }
  // Epoch seconds (0 = clock unknown).
  virtual uint32_t now() = 0;
  // The approved version of skill `id` (skills/<id>.md); false when there is none. Not
  // a card op of this seam: the binding reads its skill store (SkillStore::liveBody).
  virtual bool skillBody(const std::string& id, std::string& out) {
    (void)id;
    (void)out;
    return false;
  }
  // A listed time ("2026-11-17 13:02"); the default is UTC.
  virtual std::string timeText(uint32_t epoch);
};

// What the manifest shows for one tool.
struct FileToolDecl {
  std::string description;
  std::string schema;
};
using FileToolDeclFn = std::function<FileToolDecl(const char* tool)>;

// The arguments a tool accepts, in schema order (empty for a name that is not a file
// tool). A call with any other key is an error naming these; the manifest's schema for
// the tool must offer exactly these properties.
const std::vector<const char*>& fileToolArgs(const char* tool);

class FileTools {
 public:
  FileTools(FileToolsIo& io, const FileToolsConfig& cfg) : io_(io), cfg_(cfg) {}

  ToolResult read(ArduinoJson::JsonObjectConst args, const Principal& who);
  ToolResult write(ArduinoJson::JsonObjectConst args, const Principal& who);
  ToolResult append(ArduinoJson::JsonObjectConst args, const Principal& who);
  ToolResult edit(ArduinoJson::JsonObjectConst args, const Principal& who);
  ToolResult list(ArduinoJson::JsonObjectConst args, const Principal& who);
  ToolResult remove(ArduinoJson::JsonObjectConst args, const Principal& who);

  // Register the six tools (delete_file is declared behind more) with the description and schema the manifest shows for each
  // (RB-E2's plain::toolDecl and plain::declSchema; contentCap must be the cap that schema
  // states). The registry must not outlive this object.
  void registerInto(ToolRegistry& reg, const FileToolDeclFn& decl);

  const FileToolsConfig& config() const { return cfg_; }

 private:
  struct Target;
  struct Page;
  struct WriteMode;
  struct Stamp;
  struct AppendPlan;
  bool resolve(ArduinoJson::JsonObjectConst args, Target& t, std::string& err) const;
  bool lookup(Target& t, const Principal& who, int& state);
  bool readSpan(const Target& t, uint64_t from, uint64_t to, std::string& out);
  void countFile(const Target& t, Page& p);
  ToolResult readSkill(const Target& t, size_t offset, size_t limit);
  ToolResult readStored(Target& t, const Principal& who, uint64_t offset, size_t limit, const std::string& note);
  bool tailOffset(Target& t, const Principal& who, uint64_t rows, size_t limit, uint64_t& from, std::string& err);
  bool readTail(Target& t, const Principal& who, uint64_t rows, size_t limit, const std::string& note, ToolResult& out);
  ToolResult readTable(Target& t, const Principal& who, const aids::CsvQuery& q, const std::string& note);
  bool textFile(Target& t, const Principal& who, std::string& err);
  bool writeCheck(Target& t, const Principal& who, const WriteMode& m, uint64_t newBytes, std::string& err);
  bool writePart(const Target& t, const std::string& bytes);
  ToolResult writeBytes(Target& t, const std::string& bytes, const Principal& who, const WriteMode& m);
  ToolResult appendText(Target& t, const std::string& text, const Principal& who);
  bool appendRoom(Target& t, const Principal& who, uint64_t add, uint64_t& before, Stamp& seen, std::string& err);
  bool appendBytes(Target& t, const Principal& who, AppendPlan& a, std::string& err);
  ToolResult editText(Target& t, aids::EditRequest& e, const Principal& who);
  std::string linesNote(const Target& t, uint64_t size);
  std::string persisted();

  FileToolsIo& io_;
  FileToolsConfig cfg_;
};

// Does a read of this stored file by `who` bring words that are not his own: a file that was downloaded, or another person's
// he may read? One that is not there, or that he may not read, brings none. read_file marks a turn by it, whatever became of
// the read (lanes E2-FSAFE, E2-REP4, E2-ASK1); the folders others write in are the rails' rule (rails.h readsOutsidePath).
bool bringsOthersWords(const FileStore& s, const std::string& project, const std::string& name, const Principal& who);

// The files a request names under "Recent files" (tx::recentFilesList) for `who`: his own and the shared ones he may read,
// with their write times; the owner's list follows the same rule (lane E2-SML3), or his request would name another
// person's photos as if they were his. list_files shows him every file.
void recentFilesOf(const FileStore& s, const Principal& who, std::vector<tx::RecentFile>& out);

// ---- pure rules, exposed for the property tests -------------------------------------

// Where a page of `limit` bytes starting at `from` ends inside `window` (the bytes from
// `from`, at most limit of them; atEnd: the window reaches the end of the file). Returns
// the page length: the whole window at the end of the file; else after the last line end
// when it keeps at least half the limit; else the last UTF-8 boundary; never 0.
size_t pageCut(std::string_view window, size_t limit, bool atEnd);
// FNV-1a 64 continued over more bytes: fnvContinue(blob hash of A, B) is the blob hash
// of A+B (blob_store.h), so an append keeps the index hash without reading the file.
uint64_t fnvContinue(uint64_t hash, std::string_view bytes);
inline constexpr uint64_t kFnvBasis = 1469598103934665603ULL;
// The 8 hex a result shows for a content hash ("unknown" for 0).
std::string sha8Of(uint64_t hash);

}  // namespace nimbus::orch
