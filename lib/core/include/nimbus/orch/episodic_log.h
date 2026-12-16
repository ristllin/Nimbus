#pragma once
#include <climits>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nimbus/orch/episodic.h"
#include "nimbus/orch/psram_alloc.h"   // WorkingAllocator - route the recent-ring + index cache to PSRAM (CUM-185)

// episodic_log - the SD system-of-record backing for EpisodicStore
// (docs/orchestrator-storage.md §3). Replaces the in-RAM 500-ring whole-blob
// rewrite with append-only JSONL day-streams + an in-RAM offset index + a
// PSRAM recent-window cache:
//
//   /mem/episodic/2026-07-04.jsonl   one EpisodicMessage per line (append-only)
//   /mem/episodic/sessions.jsonl     one EpisodicSession row per change (LWW by id)
//
//   * addMessage is O(1): seek-end, write one line, push one index record. No
//     whole-file rewrite -> the 500-cap that protected the rewrite is lifted.
//   * query is index-first: session/kind/time filters run off the in-RAM index
//     (never opening an out-of-window day file); textContains streams only the
//     survivors up to `limit`. A history that fits the recent ring answers from
//     RAM with ZERO filesystem reads.
//   * the index is rebuilt at boot by scanning the day-streams (one
//     system-of-record; no separate index.bin to keep consistent with the log
//     under power loss - a truncated last line is simply skipped, same tolerant
//     philosophy as the vector deserialize).
//
// Portable + Arduino-free: the store talks to an abstract EpiFs byte-file seam,
// so host tests inject an in-memory FS (and count its reads/writes to prove the
// O(1)-append + zero-read-fast-path properties). The device backs EpiFs with
// LittleFS/SD. Query semantics are byte-for-byte the InMemoryEpisodicStore's, so
// the existing query tests transfer.
namespace nimbus {
namespace orch {

// Abstract byte-file seam. Paths are absolute ("/mem/episodic/2026-07-04.jsonl").
// The device implements this over fs::FS; tests over an in-memory map.
class EpiFs {
 public:
  virtual ~EpiFs() = default;

  // Append `bytes` to the file at `path` (creating it + parent as needed). Returns
  // the byte offset of the START of the appended region (i.e. the pre-append size),
  // or -1 on failure. This offset is what the index records so a later readRange
  // can pull exactly this record back.
  virtual long append(const std::string& path, const std::string& bytes) = 0;

  // Read the whole file; "" if absent. Used only at boot (index rebuild).
  virtual std::string readAll(const std::string& path) const = 0;

  // Read `len` bytes starting at `offset`; "" if absent/out-of-range. The hot read
  // path - pulls one indexed record without loading the whole day file.
  virtual std::string readRange(const std::string& path, long offset, long len) const = 0;

  // Size of the file at `path` in bytes; 0 if absent. The boot scan needs this to
  // read a large day-stream's TAIL instead of pulling the whole file into RAM.
  virtual long size(const std::string& path) const = 0;

  // Basenames of the regular files directly under `dir` (no recursion, no dirs).
  // Empty if `dir` is absent.
  virtual std::vector<std::string> list(const std::string& dir) const = 0;

  // Remove the file at `path`. Returns true iff it existed and was removed.
  virtual bool remove(const std::string& path) = 0;

  // True iff a file exists at `path`. Used by prune() to distinguish "delete
  // succeeded / file already gone" from "delete failed, file survives" - the bool
  // from remove() alone conflates them, and dropping index records for a file that
  // is still on disk would let hydrate() replay the "pruned" rows on reboot.
  virtual bool exists(const std::string& path) const = 0;

  // Lane E2-Z73 round 3: does the card answer now (its latch open), and its epoch, which moves each time the latch
  // reopens after a probe that answered or the card is mounted again. A failed read is remembered as a bad span only
  // while the card answers, and the memory is forgotten when the epoch moves. A store with no card: always, 0.
  virtual bool cardAnswers() const { return true; }
  virtual uint32_t cardEpoch() const { return 0; }
  // Lane E2-Z75: remounts that answered while the latch stayed open (the card may be another one): the bad-span
  // memory is forgotten whole.
  virtual uint32_t cardMounts() const { return 0; }

  // Visit the basename of every regular file directly under `dir` (no recursion,
  // no dirs) without building a list. Retention and the index backfill walk
  // directories that hold hundreds of entries; a materialized list of short
  // strings is hundreds of small allocations, which on the device land on the
  // scarce internal heap. The default delegates to list(); the device overrides
  // it with a directory read that neither opens each entry nor keeps its name.
  virtual void forEachName(const std::string& dir,
                           const std::function<void(const char* name)>& fn) const {
    for (const auto& n : list(dir)) fn(n.c_str());
  }
};

// PSRAM-routed string and vector types (host: malloc). Every container the
// retention pass and the index backfill build uses these, so a pass over
// thousands of rows or blobs never drains the internal heap in small pieces.
using EpiPsString = std::basic_string<char, std::char_traits<char>, WorkingAllocator<char>>;
template <class T>
using EpiPsVec = std::vector<T, WorkingAllocator<T>>;

// Boot-scan budget. Sized so the worst case stays well inside one watchdog period
// on the S3. The BYTE budget is the one that binds: real rows average ~600 B on
// the card (trace rows run near 1 KB), so 256 KB indexes roughly 400 rows and the
// row cap is a backstop for tiny rows only. What the boot scan leaves out is
// indexed after boot by backfillStep() in small slices, so the boot budget sets
// how fast the device starts, not how much history the index ends up holding.
inline constexpr int    kHydrateMaxRows  = 4000;
inline constexpr size_t kHydrateMaxBytes = 256u * 1024;
// Most this scan will read from any ONE day-stream. A single file can be
// megabytes on a busy device, so the per-file bound matters as much as the total.
inline constexpr size_t kHydrateFileWindow = 128u * 1024;
// The walk stops once less than this is left of the byte budget: a tail read
// that small holds a row or two and only costs another file open.
inline constexpr size_t kHydrateMinTail = 4u * 1024;

// INDEX BACKFILL. After a truncated boot scan the index converges to the whole
// card in bounded slices driven from the device's loop task, so the index is a
// function of what is on the card, not of when the device last restarted.
// One slice reads one backward window and decodes a bounded number of rows.
inline constexpr size_t kBackfillSliceBytes = 8u * 1024;
inline constexpr int    kBackfillSliceRows  = 32;
// A window grows (reading the earlier bytes once, never re-reading) up to this
// for a single long record. A record longer than this cannot be indexed whole;
// it is skipped and the index stays marked incomplete, so retention keeps
// deferring the blob sweep rather than trusting a partial index.
inline constexpr size_t kBackfillWindowMax = 128u * 1024;
// Hard cap on index rows (PSRAM, about 100 B each: ~2 MB at the cap). The
// backfill stops there and the index stays marked incomplete: cold queries
// still reach the rest and retention still defers the blob sweep.
inline constexpr int    kIndexMaxRows = 20000;
// Consecutive failed reads of a file that still exists before the backfill
// gives up for this boot (the index stays marked incomplete).
inline constexpr int    kBackfillMaxReadErrors = 8;
// Candidate 6 (bench crash on 2da4a52c, revised): the index grows in steps of this many rows
// (about 147 KB on the device, 72 B a row), never by doubling: past 16,384 rows the doubling
// asked for one 2.4 MB block while the old 1.2 MB one was held. The backfill asks for its room
// with a guarded reserve before it decodes anything (refused: no progress this step; after
// kBackfillMaxReadErrors refusals in a row, the stalled state), and a guarded top-up keeps
// kIndexFreeSlots free for live appends.
inline constexpr int    kIndexGrowRows = 2048;
inline constexpr int    kIndexFreeSlots = 1024;
// A refused top-up is tried again only after this many further live appends (S3).
inline constexpr int    kTopUpBackoffRows = 256;

// COLD-QUERY budget (v4.0.0). What the boot scan leaves unindexed is still on
// the card; an opt-in cold pass reads it back on demand. The budget is the
// safety property - this runs on `tg_poll` inside a turn, under the same 8 s
// watchdog, so a query can never walk a year of history in one call. It pages
// instead: each call reports the exact cursor to resume from.
// ⚠ The window is a HEAP allocation on whichever task is querying - the web
// task holds ~8 KB of stack and the device rests near 60 KB of free internal
// SRAM, so a big window is not a performance knob, it is a crash. A 128 KB
// window took the device off the LAN mid-query on the first hardware run.
// ⚠ The device callers (web + turn tasks) hold the shared `memory::Lock`
// across the whole query, so these budgets ALSO bound how long a deep search
// stalls the OTHER task. On the common ring-resident config the only SD work
// under the Lock is the cold pass (2 files / 128 KB ≈ sub-second, measured);
// the index-read cap below bounds the rarer large-history case. Dropping the
// Lock around the (immutable) day-file reads is a tracked follow-up.
inline constexpr int    kColdMaxFiles  = 2;
inline constexpr size_t kColdMaxBytes  = 128u * 1024;   // per call, all files
inline constexpr size_t kColdWindow    = 8u * 1024;     // one backward read
// A single record longer than the window would otherwise strand the rest of the
// file; the read escalates up to this before giving up on that window alone.
inline constexpr size_t kColdWindowMax = 32u * 1024;
// Card reads the INDEX pass will make in one call (a read is one row, or a block
// of neighbouring rows - see RecBlock). Each read is an open + seek + read + close; measured ~1 ms on the bench card (the 4000-row
// unbounded walk that this cap replaced was the real hazard - it wedged the web
// task). This loop runs UNDER the shared `memory::Lock`, so the cap also bounds
// how long a large-history search stalls the other task; past it the query
// stops and reports the cursor, exactly like the cold pass.
inline constexpr int    kIndexReadsPerCall = 120;
// Bytes the INDEX pass will pull off the card in one call. The index pass reads
// rows in blocks of up to kColdWindow (see RecBlock), so the read count alone no
// longer bounds the work; this keeps one call to the same order as the cold
// pass, whose 128 KB is the measured sub-second bound on the bench card (this
// runs under the shared memory::Lock). A single row bigger than this is still
// read (the first read of a call is always allowed), so a call always makes
// progress.
inline constexpr size_t kIndexBytesPerCall = kColdMaxBytes;

// Card reads (EpiFs::readRange calls) the calling task's SD log made so far, every store
// counted (lane H of the history fix): a turn's history read reports the difference, so a
// steady-state turn is seen to read none.
uint32_t epiCardReads();

// "2026-07-16.jsonl" -> epoch-day number (0 when the name is not a day-stream).
uint32_t dayNumFromName(const std::string& name);

// True when `name` is a day-stream in its canonical form ("YYYY-MM-DD.jsonl",
// the exact name dayFile() writes) and sets `day` (1970-01-01 is day 0, the file
// rows land in before the clock is set). Every walk of the episodic directory
// (boot scan, cold query, backfill, retention) uses this one rule, so a stray
// file is never indexed by one path and deleted by another.
bool parseDayStreamName(const char* name, uint32_t& day);

// Report from a retention pass. The name lists live in PSRAM: a first pass on a
// busy card removes hundreds of sidecars.
struct EpiPruneReport {
  EpiPsVec<EpiPsString> removedDayFiles;  // absolute paths of pruned day-streams
  EpiPsVec<EpiPsString> removedBlobs;     // basenames of pruned blob sidecars
  int  keptMessages = 0;                  // messages surviving in the index
  // The blob sweep did not run because the index does not yet cover every row
  // on the card: a blob referenced only by an unindexed row would read as an
  // orphan. It runs on a later pass once the index is complete.
  bool blobGcSkipped = false;
  int  blobsPresent = 0;                  // sidecars seen by the sweep (0 when skipped)
};

// Progress of the index backfill since the last hydrate().
struct EpiBackfillStats {
  int    rows = 0;          // rows added to the index
  int    slices = 0;        // steps that read the card
  size_t bytes = 0;         // bytes read off the card
  bool   complete = false;  // the index covers every row on the card
  bool   capped = false;    // stopped at the index cap (index stays incomplete)
  bool   stalled = false;   // stopped on repeated read errors or an over-long record
};

class AppendLogEpisodicStore : public EpisodicStore {
 public:
  // `dir` is the episodic directory ("/mem/episodic"); `recentCap` is the size of
  // the PSRAM recent-window cache (full messages kept resident for the zero-read
  // fast path). Construction does NOT touch the FS - call hydrate() once the FS is
  // mounted to rebuild the index/cache from the day-streams.
  AppendLogEpisodicStore(EpiFs& fs, std::string dir, int recentCap = 256)
      : fs_(fs), dir_(std::move(dir)), recentCap_(recentCap) {}

  // Rebuild the in-RAM index, recent-window cache and session table by scanning the
  // day-streams (chronological: day files sort by their YYYY-MM-DD name; within a
  // file, append order is chronological). Idempotent. Returns messages indexed.
  //
  // ⚠ BOUNDED, and it must stay that way. This runs inside setup(), on the task the
  // watchdog watches, BEFORE the device can serve anything. The unbounded version
  // read every day-stream whole and JSON-parsed every row: a board that had merely
  // ACCUMULATED enough history (~15 K rows, which a chatty month produces) could no
  // longer boot at all - the watchdog reset it mid-scan, forever, and no amount of
  // power-cycling helped. Retention prune could not save it either, because prune
  // runs after boot. A device must never be able to write itself into a state it
  // cannot start from.
  //
  // So: newest day FIRST, stop at `maxRows` / `maxBytes`, and call `yield` between
  // files so the caller can feed the watchdog. The walk also stops after the first
  // file it could read only part of (and when less than kHydrateMinTail of the
  // budget is left), so the boot index is always a CONTIGUOUS suffix of history:
  // no isolated older rows, no hole that a floor or a cursor would paper over.
  // Older rows stay on disk; backfillStep() indexes them after boot and the cold
  // query reaches them meanwhile. Passing 0 for a budget means "no limit" (host
  // tests, where there is no watchdog and determinism matters more).
  int hydrate(int maxRows = kHydrateMaxRows, size_t maxBytes = kHydrateMaxBytes,
              const std::function<void()>& yield = nullptr);

  // Index one more bounded slice of the history the boot scan left out: the
  // newest unindexed region first, one backward window (sliceBytes, growing
  // only for a single long record) and at most sliceRows rows. Returns true
  // while there is more to do; false once the index is complete (and then
  // hydrateTruncated() reads false), capped at the index cap, or stalled.
  // Safe to interleave with addMessage() and prune(). The device calls it from
  // its loop task, only while no turn is in flight.
  bool backfillStep(size_t sliceBytes = kBackfillSliceBytes,
                    int sliceRows = kBackfillSliceRows);
  const EpiBackfillStats& backfillStats() const { return bfStats_; }
  // Rows the last hydrate() indexed (the boot scan's share of the index).
  int bootIndexed() const { return bootIndexed_; }
  // The index holds every row on the card (the boot scan read everything, or the
  // backfill finished). Retention only sweeps blobs when this is true.
  bool indexComplete() const override { return !hydrateTruncated_; }
  // The backfill stopped because a file kept failing to read (not because of the
  // cap or an over-long record). resumeAfterReadErrors() clears that stop so a
  // later step retries where it left off; the device does so after a pause, as
  // a card that misread for a moment may read again. False when there was no
  // such stop.
  bool stalledOnReadErrors() const {
    return bfStats_.stalled && bfReadErrors_ >= kBackfillMaxReadErrors;
  }
  bool resumeAfterReadErrors() {
    if (!stalledOnReadErrors()) return false;
    bfStats_.stalled = false;
    bfReadErrors_ = 0;
    return true;
  }
  // Override the index cap (tests; the device keeps kIndexMaxRows).
  void setIndexCap(int rows) { indexCap_ = rows > 0 ? rows : kIndexMaxRows; }
  // Diagnostics for the tests: the backfill cursor (day position, end offset), the ring's
  // rows, the index's free slots and the bytes of one index row.
  std::pair<size_t, long> backfillCursor() const { return {bfPos_, bfEnd_}; }
  size_t ringRows() const { return recent_.size(); }
  std::vector<std::string> ringIds() const {
    std::vector<std::string> ids;
    for (const auto& c : recent_) ids.push_back(st(c.id));
    return ids;
  }
  // The backfill stopped because the index's growth was refused kBackfillMaxReadErrors times
  // in a row (the stalled state, for this boot): the device logs it as a memory stop (S4).
  bool stalledForMemory() const { return bfStats_.stalled && bfMemRefusals_ >= kBackfillMaxReadErrors; }
  size_t indexFreeSlots() const { return index_.capacity() - index_.size(); }
  static size_t indexRowBytes() { return sizeof(IdxRec); }
  // Read-only walk of the index, oldest first: each row's day, byte offset,
  // length and id suffix. For diagnostics and the convergence tests.
  void forEachIndexed(const std::function<void(uint32_t day, uint32_t offset, uint32_t len,
                                               uint32_t idSfx)>& fn) const {
    for (const auto& r : index_) fn(r.dayNum, r.offset, r.len, r.idSfx);
  }

  // ---- EpisodicStore ----
  void addSession(const EpisodicSession& s) override;
  bool setSessionStatus(const std::string& id, const std::string& status) override;
  void addMessage(const EpisodicMessage& m) override;
  std::vector<EpisodicSession> sessions(const std::string& status = "") const override;
  std::vector<EpisodicMessage> query(const MsgQuery& q) const override;
  std::vector<EpisodicMessage> query(const MsgQuery& q, EpiQueryInfo* info) const override;
  int messageCount() const override { return (int)index_.size() + unpersisted_; }

  // Oldest epoch-day present in the index - the floor of what a plain (hot)
  // query can see. 0 when the index is empty.
  uint32_t indexFloorDay() const;

  // Messages accepted into the RAM recent-window but NOT durably written (the FS
  // append failed - a mid-op SD loss). They stay queryable so the current
  // conversation's working set survives a card that vanished; older on-disk
  // history is what degrades. > 0 signals the device to demote the SD tier.
  int unpersistedCount() const { return unpersisted_; }

  // Held rows: every message whose append the card refused is also held, oldest
  // first, and written to its day-stream once the card answers again, so an outage
  // loses no history (only a restart before the card is back does). While any row
  // is held, a new message queues behind it and addMessage() moves up to
  // kInlineFlushRows held rows itself, so the day-streams keep the order the
  // messages arrived in. flushHeld() writes up to `maxRows` (the device's step
  // between turns) and stops at the first refused write; it returns rows written.
  // Past kHeldMaxRows the oldest held row is dropped and counted in heldDropped() (it
  // leaves unpersistedCount() too, which counts exactly the rows still held).
  static constexpr int kHeldMaxRows = 512;
  static constexpr int kInlineFlushRows = 2;
  int heldCount() const { return (int)held_.size(); }
  int heldDropped() const { return heldDropped_; }
  int flushHeld(int maxRows);
  // Did the card take the last addMessage()'s write (its own append, or a held row
  // it moved)? false = the card refused it: the device's demote signal.
  bool lastAppendOk() const { return lastAppendOk_; }

  // Highest numeric id suffix seen (the "m%08x" device scheme parses to this),
  // + 1, so the device resumes its id counter past ALL surviving history even
  // after a retention prune removed the oldest rows. 0 if the store is empty.
  uint32_t nextIdHint() const { return maxIdSuffix_ + (index_.empty() ? 0 : 1); }

  // Retention (§4): drop day-streams whose day is strictly older than
  // `cutoffDayNum` (days since the Unix epoch, i.e. tsHours/24), chosen by FILE
  // NAME so a day the index never saw still ages out; then, only when the index
  // is complete, reference-count-scan `blobDir` and delete blob sidecars no row
  // references. With an incomplete index the sweep is skipped and reported
  // (blobGcSkipped). Nothing under the Telegram archive root is ever removed
  // (isRetentionExempt). Every container it builds is PSRAM-routed.
  EpiPruneReport prune(uint32_t cutoffDayNum, const std::string& blobDir);

  // Path of the day-stream for a given epoch-day number ("/mem/episodic/Y-M-D.jsonl").
  std::string dayFile(uint32_t dayNum) const;
  // "YYYY-MM-DD" for an epoch-day number (civil calendar).
  static std::string civilDate(uint32_t dayNum);

 private:
  // CUM-185: the recent-window cache + index are the dominant Orchestrator-mode
  // internal-SRAM holder. On a busy device the ~512-row ring plus one IdxRec per
  // message hold hundreds of small (<128 B) std::strings, and the 128 B extmem
  // spill threshold keeps every one of them on the SCARCE internal heap - the
  // measured -53 KB off the largest contiguous internal block at Orchestrator
  // steady state (what a TLS handshake / AsyncTCP accept needs). PsString routes
  // those string bytes through the same PSRAM working-allocator seam the VDB uses
  // (host default = malloc, so host tests are unchanged; device = PSRAM), and the
  // two container buffers use WorkingAllocator too, so the whole cache lands in
  // the abundant 8 MB PSRAM. The public EpisodicMessage/EpisodicSession stay
  // std::string - conversion happens only at the ring boundary (transient, bounded
  // by the query limit), so the wire/query semantics are byte-identical.
  using PsString = std::basic_string<char, std::char_traits<char>, WorkingAllocator<char>>;

  // Every byte-range read goes through here: it counts toward epiCardReads().
  std::string readCard(const std::string& path, long offset, long len) const;

  struct IdxRec {
    uint32_t tsHours = 0;
    uint32_t dayNum = 0;     // tsHours / 24 (epoch-day, == the day-file identity)
    uint32_t offset = 0;     // byte offset of the JSON within its day file
    uint32_t len = 0;        // JSON length (bytes, excluding the '\n')
    uint32_t idSfx = 0;      // epiIdSuffix(id) - orders rows for the `before` cursor
    MsgKind  kind = MsgKind::Message;
    PsString sessionId;      // cheap pre-read session filter (PSRAM)
    PsString blobHash;       // blobHashOf(blobPath), "" if none - for the prune scan (PSRAM)
  };

  // PSRAM-resident mirror of EpisodicMessage for the recent-window cache. Same
  // fields; only the string storage differs (PsString -> PSRAM).
  struct CachedMsg {
    PsString id;
    PsString sessionId;
    uint32_t tsHours = 0;
    PsString role;
    MsgKind  kind = MsgKind::Message;
    PsString text;
    PsString blobPath;
    PsString tags;
  };

  // Ring-boundary conversions (defined in the .cpp). ps()/st() bridge the string
  // types; cacheOf()/msgOf() convert a whole message either way.
  static PsString      ps(const std::string& s);
  static std::string   st(const PsString& s);
  static CachedMsg        cacheOf(const EpisodicMessage& m);
  static EpisodicMessage  msgOf(const CachedMsg& c);

  // The index pass reads rows off the card in blocks: one read covers the row
  // being examined plus the older rows of the same day-stream directly below it
  // that the in-RAM filters keep, up to kColdWindow bytes. Dense matches cost
  // one read per window, not one open + seek per row; a lone survivor still
  // reads only itself. `buf` holds bytes [start, end) of day-stream `day`.
  struct RecBlock {
    std::string buf;
    uint32_t day = 0;
    long start = 0;
    long end = 0;
    bool covers(const IdxRec& r) const {
      return !buf.empty() && r.dayNum == day && (long)r.offset >= start &&
             (long)r.offset + (long)r.len <= end;
    }
  };
  using IdxRevIt = std::vector<IdxRec, WorkingAllocator<IdxRec>>::const_reverse_iterator;
  // Is `r` a candidate for `q` on the index fields alone (cursor, session, read
  // boundary, kind, time window)? No card read.
  bool indexRowPasses(const MsgQuery& q, const IdxRec& r, uint32_t beforeSfx) const;
  // Fill `blk` for the row at `it` (see RecBlock); returns the bytes requested.
  size_t loadRecBlock(const MsgQuery& q, IdxRevIt it, uint32_t beforeSfx, RecBlock& blk) const;
  // Decode the row `r` out of `blk`; false if the line is missing or garbage
  // (tolerant - a torn last line just drops out of results).
  static bool decodeFromBlock(const RecBlock& blk, const IdxRec& r, EpisodicMessage& out);
  // The index tier of query(): ring rows from RAM, older rows off the card in
  // blocks, inside the per-call budget. Sets `info.nextBefore` and returns true
  // when the budget stopped it; `examinedDay` is the day of the oldest row it
  // looked at (0 = none).
  bool queryIndex(const MsgQuery& q, EpiCollector& col, EpiQueryInfo& info,
                  uint32_t& examinedDay) const;

  // One backward window over [.., end) of a day-stream: whole records only (the
  // torn head record is dropped and left for the next, older window). The read
  // grows backward without re-reading while a single record spans it, up to
  // `maxWindow`. Shared by the cold query and the backfill so both apply one
  // torn-head rule.
  enum class WinRead : uint8_t { Ok, Empty, Stubborn };
  struct BackWindow {
    std::string buf;        // whole records, newline-separated
    long        start = 0;  // file offset the read began at
    long        first = 0;  // file offset of buf[0] (the oldest whole record)
    size_t      bytesRead = 0;
  };
  WinRead readBackWindow(const std::string& path, long end, size_t window, size_t maxWindow,
                         BackWindow& w) const;

  // Sorted day numbers of every day-stream in dir_ (PSRAM vector).
  EpiPsVec<uint32_t> dayStreams() const;
  // Oldest indexed offset in `day`'s file, or -1 when no row of that day is indexed.
  long indexFloorOf(uint32_t day) const;
  // Backfill: forget the cursor (hydrate() starts over).
  void resetBackfill();
  // Backfill: index one window of `day`'s unindexed region below bfEnd_.
  bool backfillWindow(uint32_t day, const std::string& path, size_t sliceBytes, int sliceRows);
  // Retention: the reference-count sweep of `blobDir` (index must be complete).
  void sweepBlobs(const std::string& blobDir, EpiPruneReport& rep);
  // Append one session row to sessions.jsonl (append-only; hydrate replays LWW).
  void appendSessionRow(const EpisodicSession& s);
  // True when the whole history is resident in the recent ring, so query can be
  // served from RAM with zero FS reads.
  bool ringResident() const { return (int)index_.size() <= recentCap_; }
  // Candidate 6 (revised): the index's growth. topUpIndex() keeps kIndexFreeSlots free with a
  // guarded reserve of one step (a refusal changes nothing); growForLiveRow() makes room for one
  // live row, a step at a time, unguarded as in v5.1.1 (both pools empty: the device restarts
  // and the boot scan rebuilds the index from the card); backfillRefused() counts a refused
  // backfill reserve toward the existing stalled state.
  void topUpIndex();
  void growForLiveRow();
  // S1: one growth step, min(kIndexGrowRows, size) rows (never more than v5.1.1's doubling),
  // and the free slots the top-up keeps, min(kIndexFreeSlots, size).
  size_t indexStep() const { return std::min<size_t>(kIndexGrowRows, std::max<size_t>(1, index_.size())); }
  size_t freeTarget() const { return std::min<size_t>(kIndexFreeSlots, std::max<size_t>(1, index_.size())); }
  int topUpBackoff_ = 0;   // live appends left before a refused top-up is tried again (S3)
  bool backfillRefused();
  bool backfillRoom(int sliceRows);   // the slice's room, asked for before anything is read
  int  bfMemRefusals_ = 0;

 public:
  // Did the boot scan stop at its budget? True means older rows are on disk but
  // not indexed - surfaced so "where did my old history go" has an answer.
  bool hydrateTruncated() const { return hydrateTruncated_; }
  size_t badSpanCount() const { return badSpans_.size(); }   // lane E2-Z73: the bad-span memory's entries

 private:
  // Offer every ring row (newest-first) to `col` until it says done. Returns the
  // day of the oldest row it examined (0 = none), for an honest searchedTo.
  uint32_t queryRing(const MsgQuery& q, EpiCollector& col) const;

  // Walk the day-streams BELOW the index (or below `cur`), newest record first,
  // offering matches to `col` until it is done (unranked: `limit` reached) or
  // the call budget runs out. Updates `info` with the floor reached and the
  // resume cursor. See the .cpp for the backward-window read (a record
  // straddling a window boundary is read whole by the next one).
  void queryCold(const MsgQuery& q, EpiCollector& col, EpiQueryInfo& info) const;

  // ---- the after cursor (MsgQuery::after, lane H of the history fix) -------------
  // Oldest first: the cold region forward from the cursor (coldScan only), then the
  // ring or the index forward, each under its own per-call budget.
  void queryAfter(const MsgQuery& q, std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const;
  // The ring, oldest first (the whole history is resident, or the card is failing).
  void queryAfterRing(const MsgQuery& q, const EpiAfterFilter& f, std::vector<EpisodicMessage>& out,
                      EpiQueryInfo& info) const;
  // The index forward: ring rows from RAM, older rows off the card in blocks that run
  // up over the newer rows of the same day-stream (loadRecBlockFwd).
  void queryAfterIndex(const MsgQuery& q, const EpiAfterFilter& f, std::vector<EpisodicMessage>& out,
                       EpiQueryInfo& info) const;
  // Lane E2-SRCH5: the indexed rows newer than `from` (the failing card's ring, the ring, or the index).
  void indexAfter(const MsgQuery& q, uint32_t from, std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const;
  // Lane E2-SRCH5: a page of the cold walk (`cold`, `whole` when it read to the cold region's end, `coldNext` its byte
  // cursor) and the indexed rows newer than the cursor (`idx`) served into `out` as one run in id order, none past the
  // last cold row read unless the walk was whole and no cold row at or past `horizon` (the first indexed row not
  // fetched); the cursor of the next page and the named span set to match.
  void mergeAfter(const MsgQuery& q, std::vector<EpisodicMessage>& cold, bool whole, const std::string& coldNext,
                  std::vector<EpisodicMessage>& idx, bool idxMore, uint32_t horizon, size_t coldSpanAt,
                  size_t idxSpanAt, std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const;
  // The smallest indexed id newer than `afterSfx` that `q` keeps, from RAM (UINT32_MAX: none).
  uint32_t firstIndexedAfter(const MsgQuery& q, uint32_t afterSfx) const;
  size_t loadRecBlockFwd(const MsgQuery& q, const EpiAfterFilter& f, size_t i, RecBlock& blk) const;
  // The cold region forward from the cursor. True when it was read to its end (the
  // index continues the page); false when the page filled or the budget ran out (the
  // byte cursor is set), or when a no-clock stream is still unindexed (named in
  // info.unreadable, nothing read: its ids interleave with the dated days').
  bool queryAfterCold(const MsgQuery& q, const EpiAfterFilter& f, uint32_t afterSfx,
                      const std::map<uint32_t, uint32_t>& floorOfDay, std::vector<EpisodicMessage>& out,
                      EpiQueryInfo& info) const;
  // Per day-stream, the offset of its oldest indexed row: the bytes below it are cold (unindexed).
  std::map<uint32_t, uint32_t> coldFloors() const;
  // Lane E2-SRCH5: whether an unindexed dated row may be newer than `afterSfx` (the newest cold row of the last day
  // that still has cold bytes, or unknown). Never the smallest id in the index: the device's own first rows (the
  // smallest ids, in the newest day) sit there while older rows are still unindexed.
  bool coldRowAfter(const EpiPsVec<uint32_t>& days, const std::map<uint32_t, uint32_t>& floorOfDay,
                    uint32_t afterSfx) const;
  // Where a day-stream's cold bytes end (its oldest indexed offset, or its size), and the
  // no-clock stream that still has some (true: named in `info`).
  long coldEndOf(uint32_t day, const std::map<uint32_t, uint32_t>& floorOfDay) const;
  bool noClockColdSpan(const EpiPsVec<uint32_t>& days, const std::map<uint32_t, uint32_t>& floorOfDay,
                       const MsgQuery& q, uint32_t afterSfx, EpiQueryInfo& info) const;
  uint32_t newestColdSfx(uint32_t day, long end) const;
  // The cold walk's parts: where it starts (a byte cursor, or coldAfterStart), one forward
  // window of whole records (false: the card would not give it back), and one day's cold
  // bytes (false: the walk stopped, its cursor set).
  void coldStart(const MsgQuery& q, const EpiPsVec<uint32_t>& days, const std::map<uint32_t, uint32_t>& floorOfDay,
                 uint32_t afterSfx, size_t& di, long& off, size_t& bytes) const;
  bool coldWindow(const std::string& path, long off, long end, std::string& buf, size_t& last, size_t& bytes) const;
  // One after read's page and what the store says about it.
  struct AfterPage {
    const MsgQuery& q;
    const EpiAfterFilter& f;
    std::vector<EpisodicMessage>& out;
    EpiQueryInfo& info;
    // Lane E2-Z73 round 3: an id cursor's walk may start in an earlier day; a span met before it passed the cursor
    // is held until the next record shows whether rows after the cursor can lie in it (a later record still at or
    // before the cursor: the span lies wholly before it and is not named).
    uint32_t afterSfx = 0;
    bool passed = true;
    struct Held {
      bool set = false;
      uint32_t day = 0;
      long from = 0, to = 0;
    } held;
  };
  // A span the walk could not read: named (one a page: a second one ends the page at it, true), or held (above).
  static bool spanMet(AfterPage& p, uint32_t day, long from, long to);
  static void heldDecided(AfterPage& p, uint32_t sfx);
  // The memory of bad spans (a span runs from `from` to the day-stream's cold end): where the known one of `day`
  // starts (-1: none), forgotten when the card's epoch moved; and a new one, kept only while the card answers.
  long badFrom(uint32_t day) const;
  long coldBound(uint32_t day, long end) const;   // `end`, or a known bad span's start before it
  long retryFrom(uint32_t day) const;              // a span tried once more after a reopening (-1: none)
  void forgetBad(uint32_t day) const;
  void rememberBad(uint32_t day, long from, bool answered, long to = LONG_MAX) const;
  long badTo(uint32_t day) const;
  bool badAt(uint32_t day, long off) const;
  bool coldDay(AfterPage& p, uint32_t day, long off, long end, size_t& bytes) const;
  static bool emitColdLines(AfterPage& p, const std::string& buf, size_t last, uint32_t day, long off);
  // The index tier's card reads within one call (the per-call budget), and its current block.
  struct AfterReads {
    int reads = 0;
    size_t bytes = 0;
    RecBlock blk;
    uint32_t failDay = UINT32_MAX;   // E2-Z75: the block that would not read, [failFrom, failTo) (named)
    long failFrom = 0, failTo = 0;
  };
  bool serveAfterRow(AfterPage& p, size_t pos, AfterReads& rd) const;
  bool indexSpan(AfterPage& p, const IdxRec& r, long from, long to, AfterReads& rd) const;
  bool loadBlock(AfterPage& p, size_t pos, AfterReads& rd, bool& go) const;
  bool blockRead(AfterPage& p, const IdxRec& r, long len, bool answered, AfterReads& rd, bool& go) const;
  long runEnd(const IdxRec& r) const;
  // The card is failing (rows held): the ring answers only when it covers the cursor.
  void queryAfterFailing(const MsgQuery& q, const EpiAfterFilter& f, uint32_t from,
                         std::vector<EpisodicMessage>& out, EpiQueryInfo& info) const;
  // The index rows an after read serves, in id order: the `want` smallest ids newer than the
  // cursor (id suffix, index position).
  using AfterCand = std::pair<uint32_t, size_t>;
  using AfterCands = std::vector<AfterCand, WorkingAllocator<AfterCand>>;
  AfterCands afterCandidates(const MsgQuery& q, const EpiAfterFilter& f, size_t want) const;
  // Where the cold walk for `afterSfx` starts: the first day-stream whose newest cold row is newer than it (or that has
  // no cold bytes left) and, inside its cold bytes, a record start at or before it (a binary search on byte offsets, a
  // few window reads). Lane E2-SRCH5: by the newest cold row, never the first record of a day (the device's own
  // first rows open the newest day with the smallest ids). Probe bytes join `bytes`.
  void coldAfterStart(const EpiPsVec<uint32_t>& days, const std::map<uint32_t, uint32_t>& floorOfDay, uint32_t afterSfx,
                      size_t& dayIdx, long& off, size_t& bytes) const;
  // The record that starts at or after `pos` in `path` (below `end`): its start and id
  // suffix. False when the card would not read it or no whole record starts there.
  bool probeRecordAt(const std::string& path, long pos, long end, long& start, uint32_t& idSfx,
                     size_t& bytes) const;

  EpiFs& fs_;
  std::string dir_;
  // Lane E2-Z73: a day-stream's span the card would not give back, from its first failed window to the stream's
  // cold end (the walk skips the rest of that day): not read again this boot, named again each time it is met.
  // Bounded (kBadSpansMax, one given up when full); a span on a day-stream re-created since is a different file and day.
  struct BadSpan {
    uint32_t day;
    long from;
    long to;           // round 2: LONG_MAX (the rest of the day-stream, the cold walk) or a failed block's end
    uint32_t epoch;    // the latch epoch it last failed in
    bool confirmed;    // E2-Z75 (ruling 156 item 4): it failed again, the card answering, after a reopening
  };
  static constexpr size_t kBadSpansMax = 8;
  mutable std::vector<BadSpan> badSpans_;   // one a day (the smallest `from`)
  mutable uint32_t badMounts_ = 0;
  int recentCap_;
  std::vector<IdxRec, WorkingAllocator<IdxRec>>       index_;   // one per message, oldest-first (PSRAM)
  std::vector<CachedMsg, WorkingAllocator<CachedMsg>> recent_;  // last <=recentCap_ full messages (PSRAM)
  std::vector<EpisodicSession> sessions_;  // LWW-by-id session table (small, internal ok)
  uint32_t maxIdSuffix_ = 0;               // high-water for nextIdHint()
  int unpersisted_ = 0;                    // recent_ entries the FS refused (SD loss); == held_.size()
  // A row the card refused: its encoded line and its index record (offset and len are
  // filled in when it is finally written).
  struct HeldRow {
    PsString line;
    IdxRec rec;
  };
  std::vector<HeldRow, WorkingAllocator<HeldRow>> held_;   // oldest first (PSRAM)
  int heldDropped_ = 0;
  bool lastAppendOk_ = true;
  // Index record for `m` (everything but offset and len).
  static IdxRec recordOf(const EpisodicMessage& m);
  // Refused write: keep `m` in the recent window (queryable) and hold its line.
  void holdRow(const EpisodicMessage& m, const std::string& line);
  bool hydrateTruncated_ = false;          // index does not hold every row on the card

  // Backfill cursor. The walk goes newest day first; inside a day it moves the
  // exclusive upper bound of the unindexed region (bfEnd_) down to 0. Days newer
  // than the current one are complete (wholly indexed at boot, or appended live).
  int  indexCap_ = kIndexMaxRows;
  int  bootIndexed_ = 0;
  bool bfInit_ = false;
  EpiPsVec<uint32_t> bfDays_;              // day-streams captured at the first step, newest first
  size_t bfPos_ = 0;                       // bfDays_ index of the day being walked
  long   bfEnd_ = -1;                      // unindexed region of that day is [0, bfEnd_); -1 = not computed
  int    bfReadErrors_ = 0;                // consecutive failed reads of a file that still exists
  bool   bfSkipped_ = false;               // a record too long to index was skipped
  EpiBackfillStats bfStats_;
};

// JSONL codec for one EpisodicMessage (shared with the device seam + tests). encode
// emits a single line WITHOUT a trailing newline; decode is tolerant (false on a
// torn/garbage line). Exposed for direct testing.
std::string encodeEpisodicLine(const EpisodicMessage& m);
bool        decodeEpisodicLine(const std::string& line, EpisodicMessage& out);
// Same, over a span (no copy of the line). The JSON document behind every
// decode uses the PSRAM working allocator, so reading history back (boot scan,
// cold query, backfill) does not churn the internal heap.
bool        decodeEpisodicLine(const char* data, size_t len, EpisodicMessage& out);

}  // namespace orch
}  // namespace nimbus
