#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/notes.h"
#include "nimbus/orch/tool_registry.h"
#include "nimbus/orch/tx/search.h"

// plain/history.h - the engine-2 tools search and view (lane E2-SRCH; PRD section 4 tools 7 and 9,
// the subset that makes the device's own texts true: "search finds them" on the omission line, the
// import's notes and the summary; "view id=r<q>" on stubs; "view id=p<ref>" on photos).
//
//   search {query, scope?: history|notes|files|memories, from?, to?, before?}
//     history (default): this conversation's stored transcript and, for a chat's first conversation,
//     the earlier engine's rows the import did not bring over verbatim (tx/search.h), all words,
//     the whole range in one window when it fits (lane E2-SRCH2), ranked (the phrase, then one line,
//     then two lines; newest first among equals), at most twelve hits, each "id when who: excerpt",
//     then how many more matches and their dates, or how far the reading went, with the cursor
//     (before=...), or that it read to the start;
//     notes: the person's unpinned notes, all words, five at a time (before=n<index>);
//     files (lane E2-P-MEM): words inside the person's stored text files, engine 1's files.search scan
//     and rank, eight at a time (before=f<index>), then how far the scan read;
//     memories (lane E2-P-MEM): the earlier engine's long-term memories, read only, engine 1's
//     memory.search answer whole (by meaning, or its keyword match with the one line saying why).
//   view {id, offset?, limit?}
//     r<q>: any stored message, note, summary, call or result of this conversation, its whole text
//     paged like read_file (next_offset and the bytes left); m<row>: one earlier-engine row of this
//     chat; p<ref>: a photo of this conversation, whose pixels the request shows inside this result
//     while its turn is open (the wire, viewedPhoto).
//
// The conversation is the turn's: TurnCtx::chatKey and TurnCtx::who, never an argument. A member's
// turn reads only its own chat (who.ns names the chat); a generation /clear started (<chat>_c<n>) has
// no earlier-engine rows, and a cleared conversation's transcript is another key, never read. The
// tools are answered through the turn (answer(), called from the binding's dispatch before the
// registry); the registry entries only carry the declarations and refuse every other route (the LAN,
// a direct dispatch with no turn). A result taken from outside content is outside again
// (ToolOutput::outside), so the rails see it as they saw it first.
//
// Reads only; each read is one short card hold. The result is a few KB at most (twelve excerpts of
// tx::kSearchExcerptBytes; a view page of at most the read_file cap). One line per call goes to the log with the
// card time and bytes.
namespace agent {
namespace plain {

inline constexpr size_t kViewPageMax = 32768;    // read_file's cap
inline constexpr size_t kViewPageFloor = 2048;   // read_file's floor (ruling 95)
inline constexpr size_t kNotesPerPage = 5;
inline constexpr size_t kFilesPerPage = 8;   // engine 1's files.search showed its best 8

// Lane E2-P-MEM: one stored text file that holds the words (engine 1's files.search scan).
struct FileHit {
  std::string path;      // project/name
  std::string excerpt;   // the window around the first matching word, on one line
  bool outside = false;  // inbox/, agents/ or another person's file: outside content
};
struct FileSearch {
  std::vector<FileHit> hits;   // best first
  size_t scanned = 0;          // text files read (the newest first)
  size_t candidates = 0;       // readable text files in all
  uint64_t oldestT = 0;        // the oldest file read, epoch seconds (0: not known)
};

struct HistoryDeps {
  nimbus::orch::tx::TxFiles* files = nullptr;   // the transcripts (/mem/tx)
  // The earlier engine's rows of one chat (generation 0 only); null or a null answer: none.
  std::function<nimbus::orch::tx::OldRows*(const std::string& chatId)> oldRows;
  // The person's unpinned notes; null: scope notes answers that none are kept.
  std::function<bool(const nimbus::orch::Principal& who, std::vector<nimbus::orch::notes::Note>& out)> notes;
  // The local offset at an instant, minutes east of UTC (stamps and the date bounds); null: UTC.
  std::function<int16_t(uint64_t epoch)> tzAt;
  std::function<uint32_t()> nowMs;   // card time; null: bytes only
  // Whether a photo's stored copy can be shown again (the binding's photo hook); null: never.
  std::function<bool(const std::string& ref)> photoReadable;
  // Lane E2-P-MEM, scope files: the words inside the person's stored text files (the device binds engine
  // 1's files.search scan, files::searchText); false: the store could not be read. Null: scope not valid.
  std::function<bool(const nimbus::orch::Principal& who, const std::string& query, FileSearch& out)> fileSearch;
  // G95 (E2-Z8): the same in one project (engine 1's files.search project); null: project is not read.
  std::function<bool(const nimbus::orch::Principal& who, const std::string& query, const std::string& project,
                     FileSearch& out)>
      fileSearchIn;
  // Lane E2-P-MEM, scope memories: the earlier engine's long-term memories, read only, answered by its
  // memory.search (orch::searchMemories), its account mark with it (E2-SML2). Null: scope not valid.
  std::function<nimbus::orch::ToolResult(const nimbus::orch::Principal& who, const std::string& query)> memories;
  // Lane E2-Z6 G38: memory.edit, one earlier-engine memory changed by id through engine 1's own handlers
  // (op delete: memory.delete; pin, unpin: memory.pin; replace: memory.update with text; restore:
  // memory.archive restore), under the memory lock: true with the handler's answer, false with its error.
  // Owner only; the rails hold it on a tainted turn (an effect), and a routine's registry never holds it.
  // Null: memory.edit is not registered.
  std::function<bool(const nimbus::orch::Principal& who, const std::string& op, const std::string& id,
                     const std::string& text, std::string& out)>
      memoryEdit;
  // Lane E2-SRCH: a test or a host may lower the card budget of one search call.
  nimbus::orch::tx::SearchLimits limits;
  // Lane E2-Z72: SearchDeps::pace, at the scan's chunk boundaries (the device: one tick). Null: nothing.
  nimbus::orch::tx::PaceFn pace = nullptr;
  // Lane E2-C2 (ruling 158 A1): may a connector's stored answer from `provider` be shown on this turn (the turn's
  // head is that provider, or the owner's switch is on: plain/connectors.h connectorAnswerShown)? Null: never.
  std::function<bool(const std::string& provider, const TurnCtx& turn)> connectorShown;
};

class HistoryTools {
 public:
  explicit HistoryTools(HistoryDeps d) : d_(std::move(d)) {}

  // The declarations of search and view on `reg` (plain::toolDecl); their registry handlers refuse
  // in one line: these tools run only through answer(). With memoryEdit, memory.edit too (a registry tool,
  // behind more, owner only).
  void registerInto(nimbus::orch::ToolRegistry& reg) const;
  // True when `call` is search or view: `out` is its answer. False: not one of these tools.
  bool answer(const ToolCall& call, const TurnCtx& turn, ToolOutput& out);

  // What the last call read (the bench's figures).
  const nimbus::orch::tx::ReadStats& lastCard() const { return card_; }

 private:
  // Lane E2-Z72: SearchDeps::mirror and ::clears, kept between calls; two chats' (closing round: the web chat's and
  // the owner's both stay when they take turns), the older one given up for a third.
  struct Memos {
    nimbus::orch::tx::MirrorMemo mirror;
    nimbus::orch::tx::ClearMemo clears;
  };
  Memos memos_[2];
  uint8_t memoNext_ = 0;
  Memos& memosFor(const std::string& chatKey);
  nimbus::orch::tx::SearchDeps depsFor(const TurnCtx& turn, bool own, uint32_t g, size_t hitsLeft, uint32_t wallMs);
  ToolOutput search(const ToolCall& call, const TurnCtx& turn, ArduinoJson::JsonObjectConst a);
  bool connectorHeld(const std::string& cp, const TurnCtx& turn) const;
  std::string withheldLine(bool held) const;
  bool heldOwn_ = false;   // the last search held back an answer of connector_call's (E2-MCT1)
  bool filesFound(const TurnCtx& turn, const std::string& project, const std::string& query, FileSearch& found) const;
  nimbus::orch::tx::Status searchFrom(const TurnCtx& turn, bool chained, uint32_t g, nimbus::orch::tx::SearchAsk ask,
                                      nimbus::orch::tx::SearchOutcome& all, uint32_t wallMs);
  nimbus::orch::tx::Status readOn(const TurnCtx& turn, bool chained, nimbus::orch::tx::SearchAsk ask, uint32_t t0,
                                  nimbus::orch::tx::SearchOutcome& all, nimbus::orch::tx::Status st);
  bool askOf(const TurnCtx& turn, ArduinoJson::JsonObjectConst a, nimbus::orch::tx::SearchAsk& ask) const;
  void keepRecord(nimbus::orch::tx::SearchDeps& sd);
  std::string gapLine(const nimbus::orch::tx::SearchOutcome::Gap& g) const;
  std::string answerText(const nimbus::orch::tx::SearchOutcome& o, const nimbus::orch::tx::Status& st,
                         bool afterClear) const;
  ToolOutput searchNotes(const TurnCtx& turn, ArduinoJson::JsonObjectConst a, const std::string& query);
  ToolOutput searchFiles(const TurnCtx& turn, ArduinoJson::JsonObjectConst a, const std::string& query);
  ToolOutput searchMemories(const TurnCtx& turn, const std::string& query);
  ToolOutput view(const ToolCall& call, const TurnCtx& turn, ArduinoJson::JsonObjectConst a);
  // `cleared`: the "c<g>" of an earlier conversation's item ("" for the turn's own).
  ToolOutput viewItem(const TurnCtx& turn, uint64_t q, size_t offset, size_t limit, const std::string& cleared = "");
  ToolOutput viewOld(const TurnCtx& turn, uint64_t row, size_t offset, size_t limit);
  ToolOutput viewPhoto(const TurnCtx& turn, const std::string& ref);
  nimbus::orch::tx::Status photoSent(const TurnCtx& turn, const std::string& ref, std::string& when, bool& found,
                                     nimbus::orch::tx::PhotoScan& scan);
  nimbus::orch::tx::Status oldPhoto(const TurnCtx& turn, const std::string& hash, std::string& when, bool& found);
  nimbus::orch::tx::OldRows* oldFor(const TurnCtx& turn) const;
  int16_t tz(uint64_t t) const { return d_.tzAt ? d_.tzAt(t) : 0; }
  uint32_t nowMs() const { return d_.nowMs ? d_.nowMs() : 0; }
  bool cursorAt(const TurnCtx& turn, bool chained, const std::string& cursor, uint32_t& g, std::string& own) const;
  // Lane E2-CARD1: "c<g>" then `sep` naming a conversation of the turn's chat other than its own, below it or among
  // the closed ones above it (never past the highest of those); `rest` the text after it.
  bool earlier(const TurnCtx& turn, const std::string& s, char sep, uint32_t& g, std::string& rest) const;

  HistoryDeps d_;
  nimbus::orch::tx::ReadStats card_;
};

// The ref a view result names when it is a photo line (kViewPhoto + "p<ref>" + ...), else "".
// The wire reads it to show that photo's pixels inside the result while its turn is open.
std::string viewedPhoto(const std::string& toolName, const std::string& resultText);

// Lane E2-MOV1: an earlier-engine row's text with its photo labels naming view (plain_plan.cpp engine1Labels).
std::string oldRowText(const std::string& text);

}  // namespace plain
}  // namespace agent
