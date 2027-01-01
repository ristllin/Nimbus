#pragma once
#include "nimbus/orch/file_aids.h"   // CsvQuery: tableReadNow
#include <Arduino.h>

#include <FS.h>                            // fs::FS - the streaming save source
#include "nimbus/net/media_out.h"         // MediaTake: how a file went out (E2-SAY1)
#include "nimbus/orch/fetch_policy.h"     // FetchReq - fetchTakeOutcomes (E2-OWN1)
#include "nimbus/orch/tool_registry.h"   // Principal - the per-caller data boundary
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "nimbus/harness/plain/image_tool.h"   // makeImage (lane E2-ABL1)
#endif
#include "nimbus/orch/file_search.h"     // FileSearchFound (E2-SAY1)
#include "nimbus/orch/file_tools.h"      // FileToolsIo - engine 2's file tools seam (E2-TOOLS)
#include "nimbus/orch/tx/digest.h"       // tx::RecentFile - the recent-files source
#endif

#include <string>
#include <vector>

namespace agent::plain {
struct AskThing;
}

// files_subsystem - device glue for E1 "Files + artifacts" (docs/ROADMAP.md).
//
// The SD card's /mem/files/<project>/<name> tree is the owner's PRIVATE durable
// artifact store: the browser uploads into it (web_files.cpp), the model writes
// artifacts into it (artifact.save), and both serve from it (downloads,
// files.send -> Telegram). The portable nimbus::orch::FileStore owns the index
// + path safety + quotas (host-tested); this layer owns the SD I/O, the index
// persistence (atomic .index writes), the single streaming-upload session, and
// the agent tools.
//
// Concurrency contract (matches the rest of the memory system): ALL SD I/O and
// index mutations happen under memory::Lock, held only for SHORT operations -
// per-chunk during streamed uploads/downloads, never across a network wait.
// SD-only by design: with no card the store reports absent (no silent tiny
// LittleFS quota - honest degradation, same philosophy as the memory tiering).

namespace agent {
struct ItemBytes;   // item_bytes.h
}
namespace agent::files {

#ifdef NIMBUS_TEST
// CUTARM (test builds only; lane RB-REC7 bench, ruling 87): the next write of the named kind panics at its cut
// point, the bench's stand-in for a power cut it cannot switch: Append after `at` bytes of a files.append's bytes
// reached the card; Part after `at` bytes of a files.edit's part file; Swap before the `at`-th card operation
// (0-based) of the next whole-file swap. None disarms.
enum class TestCut : uint8_t { None, Append, Part, Swap };
void testArmCut(TestCut where, uint32_t at);
// ALLOCREFUSE heap (test builds only): the next files.append's plan has its first heap block of at least
// `minBytes` refused (operator new throws std::bad_alloc on that task, inside that window only). The working
// allocator half of ALLOCREFUSE lives in the test console. Returns how many were refused so far.
void testArmHeapRefuse(size_t minBytes);
long testHeapRefused();
#endif

// Mount/scan the store (call AFTER memory::begin resolved the SD tier). Loads
// /mem/files/.index, or rebuilds it by scanning the tree when missing. Also
// registers the agent tools (files.list / files.stat / artifact.save /
// files.send) into memory::registry(). Safe no-op without SD.
void begin();
// Create the fetch queue's lazily initialized mutex now (begin() calls it).
void primeFetchLock();

// True when the store is usable NOW (SD mounted and not demoted).
bool available();

// Stats for device.status. The byte figures are whole: a card holds more than 32 bits count.
void stats(bool& present, uint32_t& count, uint64_t& bytes, uint64_t& freeBytes);

// CUM-7: the full storage truth for the files payload. `quota` = card - 512 MB
// reserve (0 when the card is unsupported); `cardTotal`/`cardFree` are the raw
// card numbers; `unsupported` is set when a mounted card is below the 1 GB
// minimum. All bytes.
struct StorageTruth {
  bool     present     = false;
  bool     unsupported = false;
  uint32_t files       = 0;   // uint32: no wrap at 65,536 (lane FSCAP review fix)
  uint64_t used        = 0;
  uint64_t quota       = 0;
  uint64_t cardTotal   = 0;
  uint64_t cardFree    = 0;
};
StorageTruth storageTruth();

// ---- a full store, said once (nimbus/orch/store_full.h) ----
// A save the owner did not watch fail (an inbound Telegram photo or file, an
// assistant save) was refused with `err`. True when the store is full: the first such
// refusal of an episode raises its one owner notice; the episode ends when files are
// removed and the store has room again. A web upload is never noted here (the page
// shows its refusal).
bool noteRefusal(const std::string& err);
// The episode's owner notice, once (the Telegram poll task sends it).
bool takeFullNotice();
// Lane DEGRADE: the store is REFUSING saves for room (from a full refusal until the store has
// room again). A routine lane-FSCAP reclaim, which saves anyway, is not this. Lock-free: any
// task, the main loop included.
bool storeFullActive();
// Lane FSCAP: the episode's reclaim notice, once - the store's byte quota was
// reached and the oldest regenerable copies were reclaimed (never the owner's
// own files). The Telegram poll task sends it like the full notice.
bool takeReclaimNotice();
// The refusal an assistant save hands the head: a full store notes the episode
// (noteRefusal) and adds that the owner is told and how much to say; any other
// refusal is returned unchanged.
std::string refusalForHead(const std::string& err);

// ---- streaming upload session (web_files.cpp) ----
// Single concurrent session (an ESP32 has no business running parallel SD
// uploads): beginWrite() -> false if busy/refused (reason in err - quota, path,
// no SD). Chunks stream to "<project>/.part" and the content hash accumulates;
// finishWrite(true) renames into place + commits the index + persists it.
// finishWrite(false) (or abortWrite on disconnect) deletes the partial.
uint32_t writeGen();               // id of the live upload session (0 = none)
void abortWriteGen(uint32_t gen);  // abort ONLY if `gen` still owns the session
bool beginWrite(const std::string& project, const std::string& name,
                size_t expectedBytes, std::string& err);
// Binary register seam (v4.1): open a streaming write like beginWrite, but stamp
// WHOSE file this is (ownerNs, v3.7.0 data boundary) - the provider file-fetch
// path streams a code_interpreter-produced binary straight to SD, then commits
// it via writeChunk + finishWrite. Same single-session slot as beginWrite (so it
// serializes with web uploads); pass expectedBytes=0 when the size is unknown up
// front (finishWrite does the real quota check). NOT model-reachable.
bool binaryWriteBegin(const std::string& project, const std::string& name,
                      size_t expectedBytes, const std::string& ownerNs, std::string& err);
bool writeChunk(const uint8_t* data, size_t len);
bool finishWrite(bool ok, std::string& err);
void abortWrite();
bool writeBusy();

// The session a caller opened, aborted on every path out unless finished: the one
// upload slot must not stay taken when an exception unwinds (a turn catches
// std::bad_alloc, L24). Construct right after a successful begin; call finished()
// just before handing the session to finishWrite.
class OpenWrite {
 public:
  OpenWrite() : gen_(writeGen()) {}
  ~OpenWrite() {
    if (open_) abortWriteGen(gen_);
  }
  void finished() { open_ = false; }
  OpenWrite(const OpenWrite&) = delete;
  OpenWrite& operator=(const OpenWrite&) = delete;

 private:
  uint32_t gen_;
  bool open_ = true;
};

// ---- direct ops (tools + endpoints) ----
// Persist a (bounded) text artifact from a turn. Overwrites same project/name.
// ownerNs (v3.7.0) stamps WHOSE artifact this is; empty = the device owner.
// Store an inbound item (item_bytes.h: a block in memory, or a staging file on LittleFS,
// STREAMED rather than held in memory the way saveText does). Goes through the same index, so an inbound photo counts against the
// sender's storage limit, appears in Memory & Files, and can be shared -
// instead of landing in a blob directory nothing accounts for. `contentHash` (the blob
// hash in hex, "" = unknown): a copy this sender already keeps in `project` is not
// stored or charged a second time, and the call succeeds.
bool saveStream(const std::string& project, const std::string& name, const ItemBytes& staged, std::string& err,
                const std::string& ownerNs, const std::string& contentHash = std::string());
// Does this sender already keep these bytes in chat `chatId`'s project?
bool holdsSameContent(const char* chatId, const std::string& contentHash, const std::string& ns);

bool saveText(const std::string& project, const std::string& name,
              const std::string& text, std::string& err,
              const std::string& ownerNs = "");

// Store a BINARY buffer (e.g. a generated image already decoded in PSRAM) directly
// into the artifact store, under the memory Lock. The write is brief (~1 s for ~1 MB)
// so it serializes against the non-re-entrant SD bus WITHOUT the long hold that a
// stream-during-download would need. Verifies the bytes persisted (a flaky SD can
// accept a write it doesn't keep) before committing the index.
// ---- W18 files.fetch (URL downloads under the owner trust policy) ----------
// Pump: ONE action per call, on tg_poll (single-TLS discipline): sends the
// owner-approval Telegram, or executes the next Ready request (direct download,
// or quarantine+scan+promote under policy scan). Mutex-guarded queue - the web
// approve/deny runs on the AsyncTCP task.
void tickFetch();
// The handlers of files.stat, files.share, files.fetch and image.generate with engine 1's arguments
// ({project, name, ...}): engine 1 registers them, engine 2 reaches them through its own names
// (lane E2-P-OUT2, tools_plain_files.cpp). One copy for both engines.
nimbus::orch::ToolResult statTool(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult shareTool(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult fetchTool(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult imageTool(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Engine 2's picture (lane E2-ABL1): the paid call over the ability table, then the store, under a name that follows the
// bytes. A turn only: it takes up to two minutes. The words are plain/image_tool.h's.
plain::image_tool::Made makeImage(const plain::image_tool::Ask& ask, const nimbus::orch::Principal& who);
#endif
std::string fetchQueueJson();     // [{id,url,project,name,state,by,err,bytes}]
bool fetchApprove(uint32_t id);
bool fetchDeny(uint32_t id);
int  fetchPendingCount();
void fetchWaiting(std::vector<agent::plain::AskThing>& out);   // the requests that wait for the owner, as cards (E2-ASK2)
// E2-OWN1 (B2c): the fetch requests that ended since the last call, each once (FetchQueue::takeOutcomes).
std::vector<nimbus::orch::FetchReq> fetchTakeOutcomes();

bool saveBytes(const std::string& project, const std::string& name,
               const uint8_t* data, size_t len, std::string& err,
               const std::string& ownerNs = "");
// Absolute SD path for an indexed file ("" if unknown/absent) - for downloads
// and Telegram sends. Callers stream it under memory::Lock per chunk.
std::string absPath(const std::string& project, const std::string& name);
// E2-OWN1 (B2a): a stored file `who` may read: its absolute path on the data store, "" when it is missing, not
// theirs to read, or there is no store; and the audio files (by kind) `who` may read, "project/name", at most `max`.
std::string readablePath(const std::string& project, const std::string& name, const nimbus::orch::Principal& who);
std::vector<std::string> audioFiles(const nimbus::orch::Principal& who, size_t max);
// files.send's delivery, shared by engine 1's files.send and engine 2's send (lane E2-P-OUT1):
// the file as `who` may read it, to an allowlisted Telegram chat (an image as a photo, else a
// document). photoOnly: a file that is not an image is NotImage. Queued: Telegram has it (engine 1:
// it waits on the media lane). Full, NotSetUp, Refused, Unsure (E2-SAY1): net::MediaTake's. A picture
// goes as the file itself unless photoOnly asks for a photo (engine 1: always as a photo).
enum class StoredSend : uint8_t { Queued, NotFound, NotImage, NoTarget, Busy, Full, NotSetUp, Refused, Unsure };
StoredSend storedSend(nimbus::net::MediaTake take);
StoredSend sendStored(const std::string& project, const std::string& name, const String& chatId,
                      const nimbus::orch::Principal& who, bool photoOnly, const String& caption);

// ---- v4.0.0 fan-out plumbing ------------------------------------------------
// Read a TEXT doc's content for attach splicing ("" on miss / non-text /
// oversize / NOT READABLE BY `who`). Device-internal seam (the JobEngine reads
// on the spawning chat's behalf) - enforces the same read boundary as the
// files.read tool, so an attach ref can't cross a tenant boundary.
std::string readDocText(const std::string& project, const std::string& name,
                        const nimbus::orch::Principal& who);
// Auto-persist a finished sub-agent's reply as <project>/<name>-<tag>.md.
// Sanitizes the agent-assigned name (validSegment, fallback = tag), enforces a
// per-project cap, stamps ownerNs. Returns the outcome line for the fresh
// result: "[saved: p/f]" or "[persist FAILED: why]".
std::string persistSubResult(const std::string& project, const std::string& name,
                             const std::string& tag, const std::string& text,
                             const std::string& ownerNs);
bool removeFile(const std::string& project, const std::string& name);
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
bool dropUnsentPhoto();   // one photo of the page no message took goes (chat_attach.h unsentPhoto); false when none went
#endif
// The last files.read scan (the CSV form or the day total): its 4 KB reads and the longest
// card-lock hold of one read, in microseconds (RB-REC4's bench row reads it: AIDREAD).
void lastScanStats(uint32_t& reads, uint32_t& longestUs);
// files.read's CSV form on this task, as the tool runs it (the test console's AIDREAD: the loop
// task's stack is too small for the whole tool dispatch). out: the reply or the error.
bool tableReadNow(const std::string& project, const std::string& name, const nimbus::orch::aids::CsvQuery& q,
                  std::string& out);
// Delete an entire project (folder) and its files. Returns the count removed,
// or -1 if the project is unknown/empty. Owner surface only (web Danger action).
int  removeProject(const std::string& project);

// Would storing `bytes` more for `ns` exceed that principal's file-storage
// limit? The media lane asks BEFORE downloading an attachment - a quota checked
// only after the bytes have landed is a quota that lets every first offender
// through. Returns false (allowed) when there is no limit or no index yet.
bool wouldExceedQuota(const nimbus::orch::Principal& who, uint32_t bytes);
// JSON array of entries (project filter optional) - for GET /api/files.
// ns/owner (v3.7.0) bound what the caller may see; the web Files browser is the
// token-authenticated owner surface, so it passes owner=true.
// Lane FSCAP: the listing is bounded per call - one paging bundle keeps the
// function under the argument ceiling. `limit`/`offset` bound the page
// (0/0 = the default page); `shownOut`/`totalOut` (optional) receive the page
// size and the filter-aware total, so the caller can build paging fields
// (nextOffset/more) from STORE rows only - before any archive rows are appended.
struct ListPage {
  size_t limit = 0, offset = 0;
  size_t* shownOut = nullptr;
  size_t* totalOut = nullptr;
};
String listJson(const String& project, const std::string& ns = "", bool owner = true,
                bool mayReadShared = true, const ListPage& page = {});

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// ---- engine 2 (lane E2-TOOLS): the plain file tools' card over this store ----
// The FileToolsIo (nimbus/orch/file_card_io.h CardFilesIo) over g_store and the SD card, under memory::Lock: the
// old engine's append (at the size on the card), its swap and boot recovery, its index write. A lagging index
// entry is brought to the card's size; nothing stored is ever cut. file_tools_device.cpp binds the library to it.
nimbus::orch::FileToolsIo& toolsIo();
// The file tools' card lock holds since the last reset: count, longest and total (microseconds), for the
// bench's per-tool figures. Turn task only.
struct ToolsHolds {
  uint32_t n = 0, maxUs = 0, totalUs = 0;
};
ToolsHolds toolsHolds(bool reset);
// EngineDeps::recentFiles for one person (tx::RecentFilesBlock::Source): nimbus::orch::recentFilesOf
// over the card's index. False with no card.
bool recentFiles(const nimbus::orch::Principal& who, std::vector<nimbus::orch::tx::RecentFile>& out);
// Lane E2-FSAFE: nimbus::orch::bringsOthersWords for the stored file at `path` (project/name as the tools read it): another
// person's that `who` may read, or a downloaded one. False with no card.
bool readsOthersFile(const nimbus::orch::Principal& who, const std::string& path);
#endif

// files.search's scan (engine 1's tool, and engine 2's search scope files, lane E2-P-MEM): the newest
// 512 text docs `who` may read (under `project` when not empty), the ones holding a word of `query`,
// best first, each with a one-line snippet around its first matching word. False: no store.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
// Lane E2-SAY1: every text file to its end, and the names of those not searched (nimbus/orch/file_search.h).
// It ends after `wallMs`; what was left is told.
bool searchText(const std::string& query, const std::string& project, const nimbus::orch::Principal& who,
                nimbus::orch::FileSearchFound& out, uint32_t wallMs = 20000);
#else
struct TextHit {
  std::string project, name, snippet;
  int score = 0;
};
struct TextSearch {
  std::vector<TextHit> hits;
  size_t scanned = 0, candidates = 0;
  uint32_t oldestAt = 0;   // the oldest doc scanned, epoch seconds (0: unknown)
};
bool searchText(const std::string& query, const std::string& project, const nimbus::orch::Principal& who,
                TextSearch& out);
#endif

}  // namespace agent::files
