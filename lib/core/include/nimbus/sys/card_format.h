#pragma once

// card_format - what the device does around the driver's full-card format (lane E2-F1, ruling 207).
//
// FatFs's f_mkfs writes the new boot sector and FSInfo first and the partition table last, so a format that fails
// partway has ALTERED the card: the old partition table can point into new sectors and the card then no longer
// mounts, or mounts over a partly cleared table. A failed format is therefore never "the card was not touched": it
// is tried again (every step of f_mkfs is a rewrite from scratch, so a second try repairs what the first left), and
// whatever the end, the device restarts so nothing runs over a half-made volume. Only a refusal before anything is
// written (no card, or the card lock not had) leaves the card as it was.
//
// Portable (no Arduino, no FatFs): the device glue (src/main.cpp) binds `format` to solide::storage::format() and
// keeps the record in RTC memory across the restart; test_card_format holds the outcomes and the words.
#include <cstdint>

#include "solide/storage_format.h"

namespace nimbus::sys {

// How a Format card request ended. Stored in the RTC record as its number: append only.
enum class CardFormatEnd : uint8_t {
  None = 0,
  Formatted,          // formatted and mounted again
  FormattedNoMount,   // formatted, but the mount after it failed
  Failed,             // every try failed: the card is altered and not usable until formatted again
  NoCard,             // refused: no card mounted; nothing written
  Busy,               // refused: the card lock was not had in time; nothing written
};

// Three tries in all. One write error made the bench's format fail (ruling 207), and the same f_mkfs succeeded
// minutes later; a second and a third try cover that error twice over. More would not help a card that fails every
// time (the card latch closes after three failed calls in 10 s and then refuses the rest) and would run past the
// minute the screen promises (one try is about 3,900 sectors).
inline constexpr uint8_t kCardFormatTries = 3;
// The pause between tries: the card's own busy time after a failed write (the SD spec allows 500 ms).
inline constexpr uint32_t kCardFormatRetryGapMs = 1000;
// How long the format waits for the card lock (a turn may hold it across a tool): the loop is off the watchdog then.
inline constexpr uint32_t kCardFormatLockWaitMs = 10000;

struct CardFormatRun {
  CardFormatEnd end = CardFormatEnd::None;
  uint8_t tries = 0;
};

// The format with its retries. `format()` is one driver format (solide::storage::FormatResult); `between()` runs
// before each try after the first. A NoCard after a failed try is not a refusal: the card was already written.
template <typename FormatFn, typename BetweenFn>
CardFormatRun runCardFormat(FormatFn format, BetweenFn between, uint8_t maxTries = kCardFormatTries) {
  using FR = solide::storage::FormatResult;
  CardFormatRun run;
  for (;;) {
    if (run.tries > 0) between();
    ++run.tries;
    const FR r = format();
    if (r == FR::Ok) { run.end = CardFormatEnd::Formatted; return run; }
    if (r == FR::RemountFailed) { run.end = CardFormatEnd::FormattedNoMount; return run; }
    if (r == FR::NoCard) { run.end = run.tries == 1 ? CardFormatEnd::NoCard : CardFormatEnd::Failed; return run; }
    if (run.tries >= maxTries) { run.end = CardFormatEnd::Failed; return run; }
  }
}

// Only the refusals leave the device running: every other end restarts it.
inline bool cardFormatRestarts(CardFormatEnd e) { return e != CardFormatEnd::NoCard && e != CardFormatEnd::None; }
// The card was written to (a held turn must not be stored back onto it by the restart).
inline bool cardFormatWrote(CardFormatEnd e) {
  return e == CardFormatEnd::Formatted || e == CardFormatEnd::FormattedNoMount || e == CardFormatEnd::Failed;
}

// The machine tag /api/state serves as files.format (the page words it) and the durable log carries.
inline const char* cardFormatSlug(CardFormatEnd e) {
  switch (e) {
    case CardFormatEnd::Formatted: return "formatted";
    case CardFormatEnd::FormattedNoMount: return "formatted-no-mount";
    case CardFormatEnd::Failed: return "failed";
    case CardFormatEnd::NoCard: return "no-card";
    case CardFormatEnd::Busy: return "busy";
    case CardFormatEnd::None: break;
  }
  return "";
}

// The display's lines (AGENTS.md section 6: what happened, then the one next step).
inline constexpr const char* kCardFormatProgressLine = "Formatting the SD card. Up to a minute.";
inline const char* cardFormatScreenLine(CardFormatEnd e) {
  switch (e) {
    case CardFormatEnd::Formatted: return "SD card formatted. Restarting.";
    case CardFormatEnd::FormattedNoMount: return "SD card formatted, but it did not open. Restarting.";
    case CardFormatEnd::Failed: return "Couldn't format the SD card. Format it again, here or on a computer. Restarting.";
    case CardFormatEnd::NoCard: return "Couldn't format: no SD card found. Insert one and try again.";
    case CardFormatEnd::Busy: return "Couldn't format: the SD card was busy. Nothing was erased. Restarting.";
    case CardFormatEnd::None: break;
  }
  return "";
}
// After the restart, the display's line while the card is still what the format left (null: no line). A format
// that failed always gets one, even when the card mounts: its file table may be partly cleared.
inline const char* cardFormatBootLine(CardFormatEnd e, bool mountedNow) {
  if (e == CardFormatEnd::Failed) return "The SD card format did not finish. Format the card again, here or on a computer.";
  if (e == CardFormatEnd::FormattedNoMount && !mountedNow) return "The SD card was formatted but does not open. Format it on a computer.";
  return nullptr;
}

// The record kept in RTC memory across the restart (a power cycle fails the magic and reads None).
struct CardFormatRecord {
  uint32_t magic;
  uint8_t end;
  uint8_t tries;
  uint8_t logged;   // the durable log has its line
  uint8_t pad;
  uint32_t ms;      // how long the tries took
};
inline constexpr uint32_t kCardFormatMagic = 0xF0C4F0A7u;
inline CardFormatRecord cardFormatRecord(const CardFormatRun& run, uint32_t ms) {
  return CardFormatRecord{kCardFormatMagic, uint8_t(run.end), run.tries, 0, 0, ms};
}
inline CardFormatEnd cardFormatEndOf(const CardFormatRecord& r) {
  if (r.magic != kCardFormatMagic || r.end == 0 || r.end > uint8_t(CardFormatEnd::Busy)) return CardFormatEnd::None;
  return CardFormatEnd(r.end);
}

}  // namespace nimbus::sys
