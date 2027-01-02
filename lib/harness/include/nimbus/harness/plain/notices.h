#pragma once
// notices.h - what the device tells a person on its own, in that person's conversation (lane E2-NTC1, PRD v6.1.0 N1).
//
// Every device-authored message to a person (a refusal or parked-provider line, a spend or budget notice, the update
// notice, a status line, a download or rules notice...) is sent, then recorded in the chat it went to: a day-stream row
// (the durable record, tagged e2 so the earlier engine's import never adds it as an assistant item) and a device note
// (NoteClass::Notice) in that chat's transcript, which every request of the conversation carries until compaction folds
// it. The note is "[device sent <message stamp>] <the exact words>"; words from outside the device (a site, a file name,
// text a model wrote) sit inside the outside-content fence, so they never carry the device's authority (plain/rails.h
// itemOutside). A provider's own reason is not kept at all (E2-FIX610: deliver.h DeliverInput::statusKept, head_gate.h
// MessageGate::kept), so a failure line is the device's own words and taints nothing. The job engine says of each of its lines
// whose words it holds (JobEngine::deliversOutside, lane E2-UNA2): a sub-agent's findings and a provider's own reason are
// outside, a start refused, a stop or a job lost is not. The progress line is never recorded (deliver.h: it has no store).
//
// The row is what makes the note durable: a chat whose engine is not resident (another chat holds the one binding, a
// restart came first, the chat never booted) gets its notes at its next turn by replaying its notice rows newer than the
// transcript's delivered set (head.json n_rows); a /clear row ends what a later conversation
// takes. Notices raised on another task are copied into fixed staged slots (StagedNotices) and handled on the chat's task.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/orch/episodic.h"
#include "nimbus/orch/spend_guard.h"   // BreakerTrip

namespace agent {
namespace plain {

// The tag of every notice row, the tag that marks its words as from outside, and the one that carries its exact time
// ("at:<epoch seconds>"; a row's own time has hour resolution only).
inline constexpr char kNoticeTag[] = "ev:ntc";
inline constexpr char kNoticeAtTag[] = "at:";
// The own tag of the line that says the chat's unattended turns pause, by the kind of pause (orch::ChatBreaker; lane
// E2-FIX610): another kind has its own reason and length, so one told does not stand for the other.
inline const char* noticePauseTag(nimbus::orch::BreakerTrip why) {
  return why == nimbus::orch::BreakerTrip::SpendRate ? "ev:pause-spend" : "ev:pause-turns";
}
// A /clear row's tag (the earlier engine's conversation.h kClearBoundaryTag; engine 2 writes it, orchestrator_plain.cpp).
inline constexpr char kNoticeClearTag[] = "ev:clear";

// The row's tags: the caller's own (e.g. "ev:spend", "" for none), the notice tag, the time, the outside mark, "e2".
std::string noticeRowTags(const std::string& own, uint64_t at, bool outside);

// Lane E2-ASK2: the row of a card ("ask:<number>.<kind>", plain/asks.h). The person reads the card's words, which quote things
// from elsewhere; the conversation holds askNote alone: that it waits, and nothing it quotes, so a card taints no turn.
inline constexpr char kAskRowTag[] = "ask:";
std::string askRowTag(uint32_t n, unsigned kind);
// What the transcript says of a notice whose row has these tags and these words (PC-0880 for a card).
std::string noticeWords(const std::string& tags, const std::string& words);

// The tags of the row of a text the assistant sends to another chat, whose first conversation takes it in at its next start
// as sent from here (tx::kHeldTag; after a /clear it stays a day row, which search finds). Asked while the send runs: marked outside when the chat is another person's (`samePerson` false) and what
// the sending turn was shown holds outside content (rails.h dispatchShowsOutside), so that chat's next turn runs under the
// rails (lane E2-SML3).
const char* sentRowTags(bool samePerson);

// The note's text: "[device sent 2026-11-17 Tue 13:02] <words>", the words fenced when they came from outside.
std::string noticeNoteText(const std::string& words, uint64_t at, int16_t tzMinutes, uint16_t dayStartMin, bool outside);

// One notice to replay into a conversation.
struct NoticeRow {
  uint64_t id = 0;       // the day-stream row number (tx::rowIdNumber); 0: no row (RAM only)
  uint64_t at = 0;       // epoch seconds it went
  std::string text;      // the exact words
  bool outside = false;
  int16_t tzMinutes = 0;  // the zone offset at `at` (the caller's clock rule), for the note's stamp
};
// From a chat's day-stream rows, newest first (the store's query order), any roles: its notice rows after the newest
// /clear row (kNoticeClearTag: what came before is another conversation's), oldest first. Which of them a
// conversation is owed is ChatBinding::owes (the log's delivered set and what RAM shows).
std::vector<NoticeRow> noticesToReplay(const std::vector<nimbus::orch::EpisodicMessage>& newestFirst);

// Lane E2-SML2: the history row of a message the schedule sent outside any turn ("fire:<note id>,e2"). It is no notice:
// the transcript holds the routine note, so it is never replayed, never imported and never in a sub-agent's brief.
inline constexpr char kFireRowTag[] = "fire:";
inline std::string fireRowTags(const std::string& id) { return kFireRowTag + id + ",e2"; }
// Is the row of note `id` among `rows` (written before a restart, or before a failed append)?
bool fireRowThere(const std::vector<nimbus::orch::EpisodicMessage>& rows, const std::string& id);

// Is there a notice row with the own tag `tag` sent less than `withinS` seconds before `now` (epoch s; 0, or a row with
// no exact time or a later one, the clock being unset or set back: no)?
bool noticeSentWithin(const std::vector<nimbus::orch::EpisodicMessage>& rows, const char* tag, uint64_t now, uint32_t withinS);

// Notices raised on a task other than the chat's own: fixed slots, filled and taken by memcpy (the caller holds its
// spinlock around stage and take; nothing here allocates, logs or blocks). A full ring refuses (counted). Plain data:
// only ever zero-initialised (a static, or psramStatic).
template <size_t Slots, size_t TextBytes, size_t ChatBytes = 32>
class StagedNotices {
 public:
  struct Slot {
    char chat[ChatBytes];   // "" = the owner's chat (resolved on the chat's task)
    char text[TextBytes];   // cut at TextBytes - 1 bytes (taken: cut back to a character boundary)
    uint8_t outside;
    uint8_t block;
    uint8_t recordOnly;     // it went already (another task's send): only recorded
  };
  // Inside the caller's critical section.
  bool stage(const char* chat, const char* text, bool outside, bool block, bool recordOnly = false) {
    if (count_ == Slots) {
      ++refused_;
      return false;
    }
    Slot& s = slots_[(head_ + count_) % Slots];
    copy(s.chat, chat, ChatBytes);
    copy(s.text, text, TextBytes);
    s.outside = outside ? 1 : 0;
    s.block = block ? 1 : 0;
    s.recordOnly = recordOnly ? 1 : 0;
    ++count_;
    return true;
  }
  // Inside the caller's critical section: the oldest into `out` (a plain copy).
  bool take(Slot& out) {
    if (!count_) return false;
    std::memcpy(&out, &slots_[head_], sizeof(Slot));
    head_ = (head_ + 1) % Slots;
    --count_;
    return true;
  }
  bool pending() const { return count_ != 0; }
  // Refusals since the last call (read and cleared in the caller's critical section).
  uint32_t takeRefused() {
    const uint32_t n = refused_;
    refused_ = 0;
    return n;
  }

 private:
  static void copy(char* dst, const char* src, size_t cap) {
    size_t n = 0;
    if (src)
      while (n + 1 < cap && src[n]) ++n;
    if (n) std::memcpy(dst, src, n);
    dst[n] = 0;
  }
  // Plain data, no initialisers: it lives zeroed in static storage or in PSRAM (psramStatic, a static's zero fill).
  Slot slots_[Slots];
  size_t head_, count_;
  uint32_t refused_;
};

// A staged slot's text as the person got it, cut back to a whole UTF-8 character when the slot cut it.
std::string stagedText(const char* text, size_t cap);

}  // namespace plain
}  // namespace agent
