#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/tx/item.h"
#include "nimbus/orch/tx/log.h"
#include "nimbus/orch/tx/migrate.h"   // DayRow, RowRole
#include "nimbus/orch/tx/status.h"

// tx/search.h - reading one chat's stored conversation back by words and by id (lane E2-SRCH;
// the engine-2 tools search and view, lib/harness plain/history.h).
//
// What is read:
//   - the chat's transcript segments (/mem/tx/<chatKey>/seg-*.jsonl): every item engine 2 ever
//     stored for that conversation, the spans compaction has summarized included (segments are
//     append-only, nothing leaves them), and the bulk payload of a result (TxLog::readBulk);
//   - optionally the earlier engine's day rows of the same chat (OldRows), every one in the range that
//     the import did not bring over word for word (lane E2-SRCH2): an owner row whose id a stored
//     owner message mirrors (u.m) is in the transcript, and so is the assistant row that answered it;
//     every other owner or assistant row is searched (the rows below the first import, the named rows
//     of a later re-entry batch). Rows engine 2 wrote ("e2") never; rows before the chat's newest
//     earlier-engine /clear (a row tagged ev:clear) never: the person cleared them.
// Which conversation is read is the caller's: chatKey and the OldRows of that chat. No argument a
// model writes picks one (a cursor only positions inside it, and is checked).
//
// tx::search reads only: TxFiles::readAt (at most kSliceBytes a call: each is one short card hold), size and
// list; nothing is moved or rebuilt. Lane E2-Z75 (ruling 157): the search TOOL may write one small file a call, the
// chat's record of its earlier-engine rows (tx::OldRecord, under 120 B, written by HistoryTools after tx::search
// when its read past the record's `seen` finished and moved the bound or the /clear, found no record, or read
// kOldPageRows rows since the last write). A slice the card refuses ends the call with Io, and the caller says so
// ("cannot read" is never "absent", ruling 116).
//
// Order of reading: newest first. The transcript is read backward in slices, then the old rows
// through their own newest-first cursor. Order of the hits (lane E2-SRCH2): by how well they match
// (MatchRank), newest first among equals, over a whole window (SearchOutcome); the cursor
// continues inside the window, then into the next one: every match of the range exactly once.
//
// Matching: every word of the query (a run of letters and digits, ASCII case folded; bytes over
// 0x7f count as letters) occurs as a substring, case-insensitive, within one line of the text or a
// line and the one before it (matchesNear: in a long result of many lines the words are near each
// other). A query with no word
// matches nothing. Results the search and view tools returned earlier are never searched (their
// text repeats what they found), nor the items of the open turn (the question itself).
// Engine 2 only (tools/engine/engine2_only.txt). Portable, host-tested (test_tx_search).
namespace nimbus {
namespace orch {
namespace tx {

inline constexpr size_t kSliceBytes = 8192;              // one readAt: one card hold
inline constexpr size_t kSearchMaxHits = 12;
// One window (lane E2-SRCH2), measured on unit F1: the transcript reads at about 1 MB a second (8 KB
// reads of under 11 ms each); the earlier engine's rows through the store's forward query at about
// 140 KB a second (2,006 rows, 505 KB in 3.6 s, the longest single store query 119 ms). The owner's month
// is about 1.8 MB of rows: about 13 s. So a window reads up to 6 MB or 20 s of card time, whichever
// comes first; past it the cursor goes on and the answer says which dates were read.
inline constexpr size_t kSearchWindowBytes = 6 * 1024 * 1024;
inline constexpr uint32_t kSearchCardMs = 20000;
inline constexpr size_t kSearchExcerptBytes = 160;
inline constexpr size_t kSearchRankedMax = 600;
inline constexpr size_t kVerbatimFloorScan = 256 * 1024; // verbatimFloor reads at most this much
inline constexpr size_t kOldPageRows = 64;
inline constexpr uint8_t kSearchGapsMax = 3;   // lane E2-Z73 round 3: unreadable spans one call names
inline constexpr size_t kPhotoScanBytes = 8 * 1024 * 1024;   // findPhoto reads at most this much (TooLarge)

// What the card cost a call (the bench's measure).
struct ReadStats {
  uint32_t reads = 0;       // readAt calls (and old-row store queries)
  uint64_t bytes = 0;       // bytes read
  uint32_t totalMs = 0;     // card time summed
  uint32_t longestMs = 0;   // the longest single read
  uint32_t gaps = 0;        // lane E2-Z73: spans of the earlier engine's rows the store could not read (skipped)
  void add(uint32_t ms, uint64_t b) {
    ++reads;
    bytes += b;
    totalMs += ms;
    if (ms > longestMs) longestMs = ms;
  }
};

// A TxFiles that counts every read into `stats` (ms from `nowMs`; null: no times). Writes are
// refused: nothing reached through it can change the card.
class ReadOnlyCounted : public TxFiles {
 public:
  ReadOnlyCounted(TxFiles& inner, std::function<uint32_t()> nowMs, ReadStats& stats, void (*pace)() = nullptr)
      : in_(inner), now_(std::move(nowMs)), st_(stats), pace_(std::move(pace)) {}
  bool append(const std::string&, const char*, size_t) override { return false; }
  bool readAt(const std::string& path, size_t offset, char* buf, size_t want, size_t& got) override;
  bool size(const std::string& path, size_t& out) override { return in_.size(path, out); }
  bool writeWhole(const std::string&, const std::string&) override { return false; }
  bool rename(const std::string&, const std::string&) override { return false; }
  bool remove(const std::string&) override { return false; }
  bool list(const std::string& dir, std::vector<std::string>& names) override { return in_.list(dir, names); }

 private:
  TxFiles& in_;
  std::function<uint32_t()> now_;
  ReadStats& st_;
  void (*pace_)();   // after each read (lane E2-Z72)
};

// ---- the earlier engine's rows of the chat ---------------------------------------------------
// Read forward (the store's `after` query, the path the history import reads every row through,
// ring and cold regions alike; lane E2-SRCH2): the newest-first page query stopped after one page on
// a ring-resident store.
class OldRows {
 public:
  virtual ~OldRows() = default;
  // At most `max` rows of this chat with id > after and, when upTo is set, id <= upTo (lane E2-Z75: nothing past
  // it is read), oldest first; `end` when none follows. Io when the
  // store did not answer. A span it would not read is skipped and counted in stats.gaps, the row after it
  // marked gapBefore (lane E2-Z73): the caller says so ("cannot read" is never "no rows").
  virtual Status read(uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out, bool& end,
                      ReadStats& stats) = 0;
  // Lane E2-Z75 (z73-span-naming:1): a span was named after the last row handed out (the trailing line).
  virtual bool gapPending() const { return false; }
  // Lane E2-Z75 (ruling 157): the chat's newest row id (0: none), engine 2's included.
  virtual Status newest(uint64_t& id) = 0;
};

// The binding over the import's row source (tx::RowSource; on the device EpisodicRowSource over the
// day streams): its reads timed into `stats`, and a span the store reports it could not read
// (`unreadable`, counted before and after) counted in stats.gaps (lane E2-Z73; it was Io before).
class RowSourceRows : public OldRows {
 public:
  RowSourceRows(RowSource& src, std::function<uint32_t()> nowMs, std::function<size_t()> unreadable = nullptr)
      : src_(src), now_(std::move(nowMs)), unreadable_(std::move(unreadable)) {}
  Status read(uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out, bool& end,
              ReadStats& stats) override;
  bool gapPending() const override { return src_.gapPending(); }
  Status newest(uint64_t& id) override { return src_.newest(id); }

 private:
  RowSource& src_;
  std::function<uint32_t()> now_;
  std::function<size_t()> unreadable_;
};

// ---- search ----------------------------------------------------------------------------------
struct SearchAsk {
  std::string query;
  uint64_t fromT = 0;        // inclusive, epoch seconds (0 = none)
  uint64_t toT = 0;          // inclusive (0 = none)
  std::string before;        // a cursor a previous call handed back ("" = a new search)
  uint32_t openTurn = 0;     // its items are not searched (0 = none)
};

enum class HitSource : uint8_t { Person = 0, Assistant, Device, Summary, Tool, OldPerson, OldAssistant };

// How well a text matches (lane E2-SRCH2): the query's words as one phrase, every word in one line,
// every word in a line and the one before it. Anything less is not a hit.
enum class MatchRank : uint8_t { None = 0, Near = 1, Line = 2, Phrase = 3 };

struct SearchHit {
  std::string id;            // "r<q>" (an item of the transcript) or "m<row>" (an earlier-engine row)
  uint64_t t = 0;            // epoch seconds (0 = unknown)
  int16_t tzMinutes = 0;     // the item's own offset when it has one (an owner message), else 0
  bool hasTz = false;
  HitSource source = HitSource::Person;
  std::string tool;          // a result: its tool
  MatchRank rank = MatchRank::None;
  std::string excerpt;       // the best spot on one line, at most SearchLimits::excerptBytes
  bool cutBefore = false;    // the excerpt starts inside the text
  bool cutAfter = false;     // ... ends inside it
  bool outside = false;      // taken from outside content (see SearchDeps::itemOutside)
  bool hourOnly = false;     // an earlier-engine row: its time is known to the hour only
  bool held = false;         // OldPerson, OldAssistant: engine 2's own day row (DayRow::held), not the earlier engine's
  uint32_t turn = 0;         // its turn (an item of the transcript)
  std::string cp;            // lane E2-C2: a connector's answer: its provider (Item::cp), else ""
};

struct SearchLimits {
  size_t maxHits = kSearchMaxHits;            // hits a call returns
  size_t windowBytes = kSearchWindowBytes;    // what one window may read (lines, bulk payloads, old rows)
  uint32_t cardMs = kSearchCardMs;            // card time one window may spend (a safety stop)
  size_t excerptBytes = kSearchExcerptBytes;
  size_t rankedMax = kSearchRankedMax;        // the deepest rank a cursor reaches inside one window
  // Lane E2-Z72: the wall time one call may take, card reads and the work between them (0: none). Past it the
  // window ends where the reading is, as at the card budget: the cursor goes on and the answer says which dates
  // were read. The device sets kSearchDeviceWallMs, well under its 8 s task watchdog.
  uint32_t wallMs = 0;
  // Lane E2-SRCH3: the wall time one search CALL of the history scope may take in all (0: one window, as before). A
  // call that has found nothing and has more to read reads on by itself, window after window, each one within
  // wallMs and paced, until it finds something, reaches the start of the range, or this much time has passed; the
  // model is never the one that has to page on after "no match".
  uint32_t totalMs = 0;
};
// Lane E2-Z72 (P-A): measured on the Nimbus Classic, a search of the whole stored history (1.0 to 1.2 MB, the
// transcript and the earlier engine's rows) took 5.2 to 6.6 s; one call now stops at 2.5 s and hands the cursor.
inline constexpr uint32_t kSearchDeviceWallMs = 2500;
// Lane E2-SRCH3: the device's whole call. Measured on the classic (lane E2-UPG, 15 Dec 2026): a 2.5 s window read
// 42 reads and 444 KB, about 175 KB a second overall. The worst call at the owner's size (1,800 rows, 690 KB, 1,200 of
// them the earlier engine's) is the first search after the move for a fact just below the import: the transcript, the
// /clear catch-up of every earlier row, then the earlier rows oldest first: 10.3 s on the host model, about 11 s on
// the classic (test_plain_history, srch3). 15 s holds it with room and reaches a fact at 25 days at twice that size
// (12.8 s host). Ten times the size takes several such calls (host: 5 of 15 s), each ending with its cursor.
inline constexpr uint32_t kSearchDeviceTotalMs = 15000;

// Lane E2-Z72: what a search learned of the transcript's owner lines (the day rows they mirror), kept by the caller
// between calls: per segment, how far it was read and the ids found. A search reads only what was appended since.
// Lane E2-Z72: a plain function, not a std::function (the image allowance): the device's is one tick.
using PaceFn = void (*)();

struct MirrorMemo {
  struct Seg {
    uint32_t seg = 0;
    size_t bytes = 0;
    std::vector<uint64_t> ids;
  };
  std::string chatKey;
  std::vector<Seg> read;   // in segment order (a chat has a few segments: a vector, not a map, for the image size)
};

// Lane E2-Z72: what a search learned of the earlier engine's /clear rows of a chat (kept by the caller between calls,
// one per chat): the store read from its first row up to row `scannedTo`; the newest /clear row met (0: none). Round
// 3 (ruling 154): old-row windows return hits only once the scan has reached the store's newest row, and start after
// `lastClear`.
// Lane E2-Z75 (ruling 156 item 1): with the chat's record (tx::OldRecord, read once) no scan runs and the windows end
// at its bound; without one (an import by an earlier build, or a record that will not read) the scan is the
// fallback, bounded at the record's `unseen` when it has one, and learns the bound itself; the caller writes the
// record when `dirty`.
// Ruling 157 item 1: the record is a checkpoint. Each call asks the store for the chat's newest row; rows past
// `seen` (or below `unseen`) are read forward first, and the windows return old hits only once that read is done.
struct ClearMemo {
  uint64_t scannedTo = 0;  // where the read stands (in the unseen part, or past seen)
  uint64_t lastClear = 0;
  bool loaded = false;     // the record was looked for
  bool known = false;      // read to the chat's newest row: the bound and the place of the last /clear are known
  uint64_t bnd = 0;        // the newest earlier-engine row looked at
  uint64_t unseen = 0;     // rows at or below it not yet looked at (0: none)
  uint64_t seen = 0;       // every row from `unseen` up to it was looked at
  uint64_t newestOld = 0;  // the newest earlier-engine row the read met
  uint32_t rows = 0;       // rows read since the record was last written
  bool changed = false;    // bnd or the /clear moved since then
  bool dirty = false;      // the caller writes the record (see Scan::clearScan for when)
};

struct SearchDeps {
  TxFiles* files = nullptr;
  std::string chatKey;
  OldRows* old = nullptr;          // null: the transcript only (a /clear generation, the daemon)
  // The rails' item rule (plain::itemOutside): a stored item that was outside content when stored.
  // Null: results of class Outside only. A hit from such an item, from a summary that holds a data
  // frame, from an assistant text of a turn that holds one (not counting the result of a connector call the
  // provider ran: lane E2-MCT1), or from an earlier engine's assistant or photo row (its class is not known:
  // fail closed) is outside.
  std::function<bool(const Item& it)> itemOutside;
  // Lane E2-C2 round 3 (ruling 158 A1 as amended): a stored item this call may not search at all (a connector's
  // answer the turn's head may not get). It is never matched, ranked or counted; the outcome only says the range
  // read held one (SearchOutcome::withheldRead). Null: none.
  std::function<bool(const Item& it)> withheld;
  // Lane E2-SML5: what a person or the assistant said, alone: of any other line (a result, a report, a summary) no word and no byte of
  // the bulk file is read, so it neither uses up the window nor takes a hit's place. The recall's.
  bool saidOnly = false;
  std::string (*oldText)(const std::string& text) = nullptr;   // lane E2-MOV1: an earlier-engine row's text as shown (null: stored)
  const char* unsearched = nullptr;   // lane E2-CCH2: a device note of exactly this text is no match (view shows it)
  std::function<uint32_t()> nowMs; // monotonic, the card time; null: none
  // Lane E2-Z72: called at the scan's chunk boundaries (after each card read, after each page of the earlier
  // engine's rows), never under the card lock. The device yields its task for one tick there, so the tasks below
  // it on the same core finish what they hold (the task watchdog's loop waited 7.8 s on the NVS lock a lower task
  // held while a search ran). Null: nothing.
  PaceFn pace = nullptr;
  MirrorMemo* mirror = nullptr;    // lane E2-Z72: kept between calls by the caller; null: read whole each call
  ClearMemo* clears = nullptr;     // closing round: kept between calls by the caller; null: none (no time bound there)
  SearchLimits limits;
  // E2-Z59 (ruling 144): a closed conversation's prefix ("c0"): its summary item is matched and cut from the text as
  // shown (spanIdsPrefixed on the whole stored text). Empty: the live conversation, stored text as it is.
  std::string idPrefix;
};

// One call reads a WINDOW of the conversation, newest first, from its start to its end: normally the
// whole range (the conversation, or the dates asked), else up to windowBytes (or cardMs), and ranks
// every match in it: Phrase, then Line, then Near, newest first among equals. It returns the ranks
// [k, k + maxHits). The cursor names the window (its start and end) and the next rank, so following
// cursors gives every match of a window once, then moves to the next window: every match of the range
// exactly once.
struct SearchOutcome {
  std::vector<SearchHit> hits;     // ranked: the best first
  uint32_t rankFrom = 0;           // the rank of hits[0] in its window (0: the first call of it)
  uint32_t matches = 0;            // every match in the window
  uint32_t further = 0;            // matches of the window ranked after the hits returned
  uint64_t furtherFromT = 0;       // the dates they span (0: unknown or none)
  uint64_t furtherToT = 0;
  uint64_t readFromT = 0;          // the oldest and newest stamped line the window read
  uint64_t readToT = 0;
  bool complete = false;           // the window reached the start of the range
  std::string next;                // the cursor of the next call ("" = nothing more)
  bool oldRead = false;            // the earlier engine's rows were reached
  uint32_t unreadBulk = 0;         // results whose stored text was gone (not searched)
  bool withheldRead = false;       // lane E2-C2: the range read held an item SearchDeps::withheld left unsearched
  // Lane E2-Z73: spans of the earlier engine's rows that could not be read, each between the row read before it and
  // the row read after it (0: none on that side). The hits around them stand. Round 3: every span is named; past
  // kSearchGapsMax in one call the window ends at the next one and the following call names it.
  struct Gap {
    uint64_t fromT = 0;
    uint64_t toT = 0;
  };
  Gap gaps[3];               // kSearchGapsMax (a fixed array: image size)
  uint8_t gapCount = 0;
  // Lane E2-Z75: a continued window whose /clear scan is not done: no hits, the same cursor (`next`).
  bool held = false;
  ReadStats card;
};

// Words of a query, as matching sees them (lower case). Pure.
std::vector<std::string> queryWords(const std::string& query);
// Every word occurs in `text` (case-insensitive substring). Pure.
bool matchesAll(const std::string& text, const std::vector<std::string>& words);
// Every word occurs within one line, or within a line and the one before it: in a long result of
// many lines the words must be near each other (a text of one line is matchesAll). What a hit is.
bool matchesNear(const std::string& text, const std::vector<std::string>& words);
// How `text` matches, and where its best spot begins (the phrase, else the line holding the most
// words). Pure.
MatchRank rankOf(const std::string& text, const std::vector<std::string>& words, size_t& spot);
// Is `cursor` one this module hands out ("" included)? Pure.
bool cursorOk(const std::string& cursor);

// One page of the search. InvalidArgument for a bad chat key, no files or a malformed cursor;
// Io when the card or the old store did not answer (the hits found so far stay in `out`, and
// out.next is where the next call starts again).
Status search(const SearchDeps& deps, const SearchAsk& ask, SearchOutcome& out);

// The oldest day row the import brought over verbatim: the m of the first owner message of the
// log that has one, reading segment 1 forward at most kVerbatimFloorScan bytes. 0: none found (no
// import item read): every earlier-engine row is below it.
Status verbatimFloor(TxFiles& files, const std::string& chatKey, uint64_t& floor);

// ---- view ------------------------------------------------------------------------------------
// These read through `files` as given: a caller that measures wraps it in ReadOnlyCounted.
// The stored item with this q (the first line of that q in file order). NotFound when the
// conversation holds none; Io when a read was refused.
// Lane E2-Z59: why an id below every real first id opens nothing. Left: segments before the oldest one still there
// are gone and none kept before the first real one is torn (a tier that lets segments go to free space). Unreadable:
// a torn segment sits before the first real one, so the id may have left or sit in it (round five).
enum class ItemGone : uint8_t { No = 0, Left, Unreadable };
Status findItem(TxFiles& files, const std::string& chatKey, uint64_t q, Item& out, ItemGone* gone = nullptr);
// Lane E2-Z59 (round five): in a closed conversation's shown summary `text`, the start of the prefixed id ("c0r52",
// `pre` "c0") that position `at` falls strictly inside, else `at` (a cut never opens inside such an id).
size_t shownIdStart(const std::string& text, size_t at, const std::string& pre);

// The whole text an item stands for: a result's bulk payload or inline text, a message's or a
// note's text, a call's arguments. `total` is its size; `out` holds [offset, offset + limit) of it.
// NotFound when a bulk payload is no longer stored (retention); Io when it could not be read.
struct TextPage {
  size_t offset = 0;
  size_t limit = 0;
};
Status itemText(TxFiles& files, const std::string& chatKey, const Item& it, const TextPage& page, std::string& out,
                size_t& total);

// E2-Z68 round two (PC-0574, ruling 137): an owner message's text as engine 2 shows it to any model. The receive
// path's label of an attached photo, "[image k/n ref=<16 hex>] (attached: the photo itself is in this message)", is
// true only in the request that carries the photo; everywhere else (a later request, a view or search of the message,
// the summarizer, the truth probe) it says a photo is there that is not. Its "(attached: ...)" is left out, the
// bracket kept, but only where the item holds an image part with that ref, so the owner's own words (a typed or
// quoted bracket) are never changed. Any other item: its text as stored.
std::string ownerTextShown(const Item& it);

// An owner message of this conversation that carries the photo `ref` ("p<ref8>"), newest first.
// found false: none in the conversation. Io when a read was refused; TooLarge past kPhotoScanBytes.
// TooLarge ("tx::findPhoto.budget") when kPhotoScanBytes or `cardMs` of card time (with `nowMs`) were
// read without finding it: `readFromT` then says how far back the reading went.
struct PhotoScan {
  std::function<uint32_t()> nowMs;   // null: bytes only
  uint32_t cardMs = kSearchCardMs;
  uint64_t readFromT = 0;            // out: the oldest stamped line read
};
Status findPhoto(TxFiles& files, const std::string& chatKey, const std::string& ref, Item& owner, bool& found,
                 PhotoScan& scan);

// Whether turn `turn` of this conversation holds an item `outside` says was outside content (its
// assistant texts are then outside too; the result of a connector call the provider ran does not count):
// read back from the newest line to that turn. Io when a read was refused.
Status turnHoldsOutside(TxFiles& files, const std::string& chatKey, uint32_t turn,
                        const std::function<bool(const Item& it)>& outside, bool& holds);

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
