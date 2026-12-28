#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/compact.h"       // ChatFold
#include "nimbus/orch/episodic.h"      // EpisodicMessage, MsgQuery, EpiQueryInfo
#include "nimbus/orch/notes.h"         // Notebook
#include "nimbus/orch/tx/migrate.h"    // RowSource, DayRow, OldFold

// tx/old_engine.h - what engine 2 reads from the earlier engine at a chat's first start (lane
// E2-MIG). Read only: nothing here writes the episodic store, the fold record or the rules file,
// so the way back to the earlier image finds every byte it wrote.
//
//   EpisodicRowSource  tx::RowSource over the episodic store's forward query (MsgQuery::after,
//                      cold scan on): pages of at most `max` rows, oldest first, one chat. A cold
//                      page the store stops early (its read budget) is continued from the byte
//                      cursor it handed back, so the migration sees every row once, in id order.
//   dayRowOf           one EpisodicMessage as a migration row (the RB-MG1a mapping).
//   oldFoldOf          the fold record copied into tx::OldFold.
//   importRules        the earlier engine's active standing rules into the owner's notes, as
//                      pinned rules, once each (a marker records what was copied).
//
// Engine 2 only (tools/engine/engine2_only.txt). Portable, Arduino-free, host-tested
// (test/test_e2_migration).
namespace nimbus {
namespace orch {
namespace tx {

// "m0000a1f3" -> 0xa1f3 (0: not a row id).
uint64_t rowIdNumber(const std::string& id);
// 0xa1f3 -> "m0000a1f3".
std::string rowIdString(uint64_t n);

// Owner rows: role user (message, image, file, audio, transcript); assistant rows: role assistant
// kind message; tool rows: role tool or kind tool_output; everything else Other. `ours` is the
// "e2" tag. A photo row carries its description as text (photoRef stays empty: engine 2 on the
// device does not read the earlier engine's photo blobs yet).
DayRow dayRowOf(const EpisodicMessage& m);
// The tag list holds `tag` as one whole comma-separated entry.
bool hasTag(const std::string& tags, const char* tag);

// Lane E2-ALB1 (part 2): the tags a conversation row (role user or assistant) is stored with on an engine-2 build, at the
// store's one door (the device's memory::captureMessageAt, the hosted rig's capture). A row with neither tag is an
// earlier engine's, and only that: engine 2's import told its own untagged rows as turns "answered by the earlier
// engine", on instances where none ever ran.
//   "e2"   nothing to import: an engine-2 turn stored it, or a line the device wrote (a notice's note carries it);
//   "e2h"  held for the import, once: a person's message no turn stored, or one the assistant sent to another chat.
// A row that has one of the two keeps its tags; else a person's row gets "e2h" (its turn, or a device line, comes
// after it: markMedia decides a photo, file or voice row) and an assistant's "e2". The import runs in a chat's first
// conversation only (chat_binding.h importRunsHere): what is held after a /clear stays in the day rows, where search
// finds it.
inline constexpr char kStoredTag[] = "e2";
inline constexpr char kHeldTag[] = "e2h";
// Beside them on a row whose words may come from outside content (a notice's; lane E2-SML3: a held message's).
inline constexpr char kOutsideTag[] = "ev:out";
// Lane E2-MOV1: DayRow::summed, put on the rows of the summary's chat by the query of a source that reads several; never
// stored.
inline constexpr char kSummedTag[] = "in:sum";
std::string engine2RowTags(const std::string& role, const std::string& tags);

OldFold oldFoldOf(const ChatFold& f);

// The fold record's pointer names a row engine 2 wrote (its compaction mirrors its own digests
// into the record, so the earlier image reads them on the way back): it says nothing about the
// earlier engine's rows, which a first start must then not take as summarized. The pointers are
// cleared (the summary stays: digest 0 carries it) and true is returned; the import then reads
// every row of the chat, newest first within its budget. Reads one row; Io when the store did
// not answer.
Status dropMirroredPointer(RowSource& rows, OldFold& fold, bool& dropped);

// Lane E2-FIX2B (finding P5): engine 2 no longer writes the earlier engine's fold record. A build
// before it replaced a chat's record with its mirror (counters 0, the epoch field carrying
// ";m<row>", its own cumulative summary as the text). The caller has shown that the record's
// pointer names a row engine 2 wrote (dropMirroredPointer); the counters alone are also the earlier
// engine's after its own fold, so the text must parse as engine 2's summary (parseSummary). Then
// `out` is `blob` with that one record put back from `copy` (/mem/tx-pre-e2/chatsum.txt, the record
// as the earlier engine left it); every other record stays byte for byte. False, `out` empty:
// nothing to put back (no such record, another shape, or the copy has no record of the chat: a
// record is never removed). Pure.
bool restoreFoldRecord(const std::string& blob, const std::string& copy, const std::string& chatId, std::string& out);
// The same, from a read of the shared record file (lane E2-FIX3, finding R7): `blob` must be the
// file's full `fileSize`, since `out` replaces the whole file; a short read puts nothing back.
bool restoreFoldRecordFrom(const std::string& blob, size_t fileSize, const std::string& copy, const std::string& chatId,
                           std::string& out);

// The store's forward query, called under the binding's lock (the device takes the card lock
// around it).
using EpiQueryFn = std::function<std::vector<EpisodicMessage>(const MsgQuery& q, EpiQueryInfo& info)>;

class EpisodicRowSource : public RowSource {
 public:
  EpisodicRowSource(std::string sessionId, EpiQueryFn query) : sid_(std::move(sessionId)), query_(std::move(query)) {}
  Status read(uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out, bool& end) override;
  Status newest(uint64_t& id) override;
  // Store calls made, and spans the card would not give back (named in the device log).
  uint32_t queries() const { return queries_; }
  const std::vector<std::string>& unreadable() const { return unreadable_; }
  bool gapPending() const override { return gapPending_; }

  static constexpr uint32_t kMaxQueriesPerRead = 256;   // a read that gets no row this often: Io
  // Lane E2-Z46: the look past a page's last undecided media row for the row that decides whose it is.
  static constexpr uint32_t kFollowQueries = 4;
  static constexpr size_t kFollowPage = 16;

 private:
  // One store page from `cursor` into `out`; the cursor after it.
  std::string page(const std::string& cursor, uint64_t after, uint64_t upTo, size_t max, std::vector<DayRow>& out,
                   bool& end);
  // Lane E2-Z46: a person's photo rows the next deciding row shows are engine 2's get `ours`. E2-ALB1: his file and
  // voice rows too, which came back after every restart as a turn of the earlier engine.
  struct Decider {   // whose the row after a run of media rows is
    bool ours = false, held = false;
  };
  static bool undecidedMedia(const DayRow& r);
  static void decide(DayRow& r, const Decider& by);
  // The first row after `id` that decides a run of media rows, or (`note` set) the person's message that has the words of
  // that voice row; false: none within kFollowQueries store calls.
  bool followerOf(uint64_t id, const DayRow* note, Decider& by);
  void markMedia(std::vector<DayRow>& out);
  // The voice rows a page leaves held whose words one of his later messages holds: that message has them.
  void markSpoken(std::vector<DayRow>& out);
  std::string sid_;
  EpiQueryFn query_;
  uint64_t lastServed_ = 0;   // the newest row the previous read handed out
  std::string resume_;        // the store's continuation token after it ("" = the row id)
  uint32_t queries_ = 0;
  std::vector<std::string> unreadable_;
  // Lane E2-Z73: a span was named and the row after it is not handed out yet: the first row taken with an id from
  // gapId_ on gets gapBefore (UINT64_MAX: the span came after the page's rows, the next page's first row).
  bool gapPending_ = false;
  uint64_t gapId_ = 0;
  void markGap(const EpiQueryInfo& info, const std::vector<EpisodicMessage>& rows, std::vector<DayRow>& out,
               size_t was);
  static bool pastBound(const EpiQueryInfo& info, const std::vector<EpisodicMessage>& rows, uint64_t upTo);
};

// ---- the standing rules -----------------------------------------------------------------

// One active rule of the earlier engine (prefs.txt: not pending, moved or retired).
struct OldRule {
  uint32_t id = 0;     // its "p<id>"
  std::string text;
};

struct RulesImportOutcome {
  uint32_t added = 0;      // new pinned rule notes
  uint32_t updated = 0;    // a rule the earlier engine changed, the note untouched on engine 2
  uint32_t kept = 0;       // already copied, or the owner's note on engine 2 left as it is
  uint32_t removed = 0;    // the earlier engine no longer has the rule, the note untouched: removed (P6)
  uint32_t refused = 0;    // the notebook refused it (named in the log; tried again next start)
  std::string firstError;
  uint32_t unseen = 0;               // lane E2-SAY1: rules in no request for want of room: refused, or among the unpinned notes
  uint32_t unsaved = 0;              // ... and those whose write failed
  std::vector<std::string> moved;    // the notes that made room for a rule: unpinned now
  std::vector<notes::Note> gone;     // the removed copies whose words were not the rule's: nowhere else now
  std::vector<notes::Note> replaced; // the words of notes that stood under a rule's name and were no copy of it: as above
};

// The note key of a rule ("rule-p3").
std::string ruleNoteKey(uint32_t id);

// Copy the rules into the owner's notes. `marker` is the record of earlier copies (one line per
// rule: "p<id> <fnv1a-32 of the text copied, hex>"); `markerOut` is the record to keep, written
// by the caller after this returns. Per rule:
//   - copied before with the same text: nothing;
//   - the earlier engine changed its text: the note is set to the new text only when it still
//     holds the text that was copied (an edit or a removal on engine 2 is the owner's and stays);
//   - never copied: set as a pinned rule note. A note with its key that has other words gives its place up, and its words are
//     in `replaced` (lane E2-SAY1: it hid the owner's rule from the assistant).
// Lane E2-SAY1: a rule's note is pinned, whatever else is pinned (Notebook::roomForRule), also one that an earlier copy left
// among the unpinned notes. A refused set is not recorded, so the next start tries it again. Lane E2-FIX2B (finding P6): a
// copied rule the earlier engine no longer has active (deleted, retired, moved, evicted) takes its
// note away and leaves the record (it comes back as new if it is active again). Lane E2-SAY1: a note whose words were
// changed goes too, and they are in `gone`: the owner reads them (plain::rulesImportLine). A note he removed on
// engine 2 is never put back. A note under a rule's key that is no copy of one gets an ordinary key
// ("rule-p6" to "note-p6"), so that the owner sees it and can remove it.
void importRules(const std::vector<OldRule>& rules, const std::string& marker, notes::Notebook& nb,
                 const Principal& owner, std::string& markerOut, RulesImportOutcome& out);

// Lane E2-FIX3 (finding R5, ruling 116 item 2): the earlier engine's active rules as read from its
// file (/data/prefs.txt, the store's own parser), and whether the read is whole: the blob is the
// file's full length, within the store's cap, and every rule line in it is well formed (E2-FIX5: the
// lines' shape, not how many the parser kept; an active rule is never hidden by a retired one).
struct RulesRead {
  std::vector<OldRule> rules;
  bool whole = false;
};
RulesRead oldRulesFrom(const std::string& blob, size_t fileSize);
// importRules over a read: one that is not whole changes nothing and keeps the record as it is,
// since only a whole read can show a rule gone (and a cut line would read as a changed rule).
void importRules(const RulesRead& read, const std::string& marker, notes::Notebook& nb, const Principal& owner,
                 std::string& markerOut, RulesImportOutcome& out);

}  // namespace tx
}  // namespace orch
}  // namespace nimbus
