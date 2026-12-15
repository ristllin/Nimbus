#pragma once

// card_format - what the device does around the driver's full-card format (lane E2-F1, rulings 207 and 208).
//
// FatFs's f_mkfs writes the new boot sector and FSInfo first and the partition table last, so a format that fails
// partway can leave the card altered: the old partition table can point into new sectors and the card then no longer
// mounts, or mounts over a partly cleared table. The driver does not say whether a failed try wrote anything (a try
// can also fail before its first write: no memory for the work buffer, a card that does not initialize), so after a
// failed try the card MAY have changed: it is tried again (each try is a whole f_mkfs from scratch, so a later try
// repairs what an earlier one left), and every end that tried restarts the device so nothing runs over a half-made
// volume. A request is refused before anything is written when no card is mounted, when the card answers but does not
// open, or when the card's gate is closed (the card stopped answering this boot).
//
// Portable (no Arduino, no FatFs): the device glue (src/main.cpp, src/sys/card_format_state.cpp, src/net/webui.cpp)
// binds the steps and keeps the record in RTC memory across the restart; test_card_format holds the outcomes, the
// record's once-only reading and the words.
#include <cstdint>
#include <cstdio>
#include <string>

#include "solide/storage_format.h"

namespace nimbus::sys {

// How a Format card request ended. Stored in the RTC record as its number: append only.
enum class CardFormatEnd : uint8_t {
  None = 0,
  Formatted,          // formatted and mounted again
  FormattedNoMount,   // formatted, but the mount after it failed
  Failed,             // every try started failed: the card may have changed
  NoCard,             // refused: no card answers; nothing written
  Busy,               // refused: the card lock was not had in time; nothing written
  NotAnswering,       // refused: the card's gate is closed (it stopped answering this boot); nothing written
  DoesNotOpen,        // refused: a card answers but does not mount; nothing written
  NotStarted,         // after the card's other users were stopped, the card stopped answering before the first try
                      // (the gate closed, or the driver no longer had it mounted): nothing written; restarts
};

// Three tries in all. One write error made the bench's format fail (ruling 207), and the same f_mkfs succeeded
// minutes later; a second and a third try cover that error twice over, and more would run long on a large card.
// A try counts only when the card's gate admitted it (a try STARTED: the driver does not say whether it reached the
// card's sectors; it can fail before its first call, on its work buffer): the card latch (three failed or slow calls
// in 10 s) can close inside a try, and then the next try would be refused at the gate without touching the card.
// Before each retry the gate is made to admit again by the tree's own probe (one bounded read); when it still
// refuses, the format stops there.
inline constexpr uint8_t kCardFormatTries = 3;
// The pause between tries: the card's own busy time after a failed write (the SD spec allows 500 ms).
inline constexpr uint32_t kCardFormatRetryGapMs = 1000;
// How long the format waits for the card lock (a turn may hold it across a tool): the loop is off the watchdog then.
inline constexpr uint32_t kCardFormatLockWaitMs = 10000;
// How long it waits for card calls already inside the gate (another task's) to end before the first try.
inline constexpr uint32_t kCardFormatIdleWaitMs = 3000;
// How long it waits for the sound task's card use in progress to end, after it was told to stop (sfx::stopCardUse):
// a use is one card call or one short group of them (a clip played from the card, one written download chunk, a
// rescan's reads), never a network wait, so it ends within one HTTP chunk; past the bound the format does not start
// (Busy). The format's end unmounts the card, and a call of that task still inside the card then panicked the device
// (the bench, 14 Dec 2026 18:23Z: _lock_close in esp_vfs_fat_unregister_path from SD.end).
inline constexpr uint32_t kCardFormatSoundWaitMs = 20000;

struct CardFormatRun {
  CardFormatEnd end = CardFormatEnd::None;
  uint8_t tries = 0;   // tries started (the card's gate admitted them)
};

// The card before anything is queued or written: mounted, the gate admitting, and whether a card answered since the
// last rescan (CardLatch::answeredSinceRescan; this boot when no rescan ran) (a call succeeded since, so a card is
// in the slot even when it does not mount).
struct CardNow {
  bool mounted = false;
  bool gateAdmits = false;
  bool answered = false;
};
// The refusal for this card (None: the format may start).
inline CardFormatEnd cardFormatRefusal(const CardNow& c) {
  if (!c.mounted) return c.answered ? CardFormatEnd::DoesNotOpen : CardFormatEnd::NoCard;
  if (!c.gateAdmits) return CardFormatEnd::NotAnswering;
  return CardFormatEnd::None;
}

// The format with its retries. `format()` is one driver format (solide::storage::FormatResult). `ready(i)` runs
// before try i (0-based): for a retry it waits the gap and probes a closed gate; true when the gate admits the try.
// A try the gate would refuse is not made: before the first, the request was refused untouched (NotAnswering); after
// a failed try, the format ends there (Failed). A NoCard after a failed try is not a refusal: the card was tried.
template <typename FormatFn, typename ReadyFn>
CardFormatRun runCardFormat(FormatFn format, ReadyFn ready, uint8_t maxTries = kCardFormatTries) {
  using FR = solide::storage::FormatResult;
  CardFormatRun run;
  for (uint8_t i = 0; i < maxTries; ++i) {
    if (!ready(i)) {
      run.end = run.tries == 0 ? CardFormatEnd::NotAnswering : CardFormatEnd::Failed;
      return run;
    }
    ++run.tries;
    const FR r = format();
    if (r == FR::Ok) { run.end = CardFormatEnd::Formatted; return run; }
    if (r == FR::RemountFailed) { run.end = CardFormatEnd::FormattedNoMount; return run; }
    if (r == FR::NoCard) { run.end = run.tries == 1 ? CardFormatEnd::NoCard : CardFormatEnd::Failed; return run; }
  }
  run.end = CardFormatEnd::Failed;
  return run;
}

// A refusal: nothing was written and the device keeps running.
inline bool cardFormatRefused(CardFormatEnd e) {
  return e == CardFormatEnd::NoCard || e == CardFormatEnd::NotAnswering || e == CardFormatEnd::DoesNotOpen;
}
// The end of a run that began after the card's other users were stopped (the poll task joined, the sound task
// stopped): a refusal from inside it can no longer keep the device running, so it is NotStarted (restarts, nothing
// written).
inline CardFormatEnd cardFormatEndAfterStop(CardFormatEnd e) {
  return cardFormatRefused(e) ? CardFormatEnd::NotStarted : e;
}
// The run as the record and the log keep it: a refusal from inside is NotStarted with no try (the driver's own
// refusal on try 1, NoCard, wrote nothing, so no try started). The device's glue passes every run through this
// (src/main.cpp runCardFormatNow).
inline CardFormatRun cardFormatRunAfterStop(CardFormatRun run) {
  if (cardFormatRefused(run.end)) {
    run.end = CardFormatEnd::NotStarted;
    run.tries = 0;
  }
  return run;
}
// Every end but a refusal restarts the device (Busy too: the poll task was stopped for the format).
inline bool cardFormatRestarts(CardFormatEnd e) { return e != CardFormatEnd::None && !cardFormatRefused(e); }
// The card may have been written to (a held turn must not be stored back onto it by the restart).
inline bool cardFormatWrote(CardFormatEnd e) {
  return e == CardFormatEnd::Formatted || e == CardFormatEnd::FormattedNoMount || e == CardFormatEnd::Failed;
}
// Whether the run lowers the store's barrier before its restart: only the barrier THIS run raised (it was down when
// the first try was admitted), and only when nothing was written. A barrier a failed factory reset or Erase Storage
// left up on purpose stays up, so the restart stores nothing onto a partly erased store.
inline bool cardFormatLowersBarrier(bool raisedByThisRun, CardFormatEnd e) {
  return raisedByThisRun && !cardFormatWrote(e);
}

// The machine tag /api/state serves as files.format (the page words it) and the durable log carries.
inline const char* cardFormatSlug(CardFormatEnd e) {
  switch (e) {
    case CardFormatEnd::Formatted: return "formatted";
    case CardFormatEnd::FormattedNoMount: return "formatted-no-mount";
    case CardFormatEnd::Failed: return "failed";
    case CardFormatEnd::NoCard: return "no-card";
    case CardFormatEnd::Busy: return "busy";
    case CardFormatEnd::NotAnswering: return "not-answering";
    case CardFormatEnd::DoesNotOpen: return "does-not-open";
    case CardFormatEnd::NotStarted: return "not-started";
    case CardFormatEnd::None: break;
  }
  return "";
}

// The display's lines (AGENTS.md section 6: what happened, then the one next step). The line before a restart cannot
// know whether the card will open, so it names no place to format it again; the boot line after does.
// A FAT32 format writes the file table, about one sector per 8,192 of the card (4 bytes per 32 KB cluster): 3,800 on
// 16 GB, 15,200 on 64 GB, at 4 MHz about 1 ms each before the card's own busy time, so up to three tries on a large
// card take minutes, not seconds.
inline constexpr const char* kCardFormatProgressLine = "Formatting the SD card. This can take a few minutes.";
inline const char* cardFormatScreenLine(CardFormatEnd e) {
  switch (e) {
    case CardFormatEnd::Formatted: return "SD card formatted. Restarting.";
    case CardFormatEnd::FormattedNoMount: return "SD card formatted, but it did not open. Restarting.";
    case CardFormatEnd::Failed: return "The SD card format did not finish. The card may have changed. Restarting.";
    // R522 (the released line): no card latch tells an empty slot from a card that answers but does not mount, so
    // this line is true for both (engine 2: "no SD card found. Insert one and try again.").
    case CardFormatEnd::NoCard: return "Couldn't format: no SD card opens. Insert one, or format it on a computer.";
    case CardFormatEnd::Busy: return "Couldn't format: the SD card was busy. Nothing was erased. Restarting.";
    case CardFormatEnd::NotAnswering:
      return "Couldn't format: the SD card is not answering. Nothing was erased. Restart and try again.";
    case CardFormatEnd::DoesNotOpen: return "Couldn't format: the SD card does not open. Format it on a computer.";
    case CardFormatEnd::NotStarted:
      return "Couldn't format: the SD card stopped answering. Nothing was erased. Restarting.";
    case CardFormatEnd::None: break;
  }
  return "";
}
// After the restart, the display's line while the card is still what the format left (null: no line). The device
// itself has no format control: the display names its web page (Danger zone).
inline const char* cardFormatBootLine(CardFormatEnd e, bool mountedNow) {
  if (e == CardFormatEnd::Failed)
    return mountedNow ? "The SD card format did not finish; the card may have changed. Format it again from the web page or on a computer."
                      : "The SD card format did not finish and the card does not open. Format it on a computer.";
  if ((e == CardFormatEnd::Formatted || e == CardFormatEnd::FormattedNoMount) && !mountedNow)
    return "The SD card was formatted but does not open. Format it on a computer.";
  return nullptr;
}
// The Danger zone's note for this boot's event (the page shows the device's own words): what the format did, and
// the next step by whether the card is mounted now. A refusal's note is its screen line (the route answers with it).
inline const char* cardFormatNote(CardFormatEnd e, bool mountedNow) {
  if (e == CardFormatEnd::Formatted || e == CardFormatEnd::FormattedNoMount)
    return mountedNow ? "The SD card was formatted before this restart."
                      : "The SD card was formatted but does not open. Format it on a computer.";
  if (e == CardFormatEnd::Failed)
    return mountedNow ? "The SD card format did not finish; the card may have changed. Check its files, or format it again here or on a computer."
                      : cardFormatBootLine(e, false);
  if (e == CardFormatEnd::Busy) return "Couldn't format: the SD card was busy. Nothing was erased. Try again.";
  if (e == CardFormatEnd::NotStarted)
    return "Couldn't format: the SD card stopped answering. Nothing was erased. Try again.";
  return cardFormatScreenLine(e);
}
// The note asks for the card to be formatted again (shown in the danger color).
inline bool cardFormatNoteCritical(CardFormatEnd e, bool mountedNow) {
  return e == CardFormatEnd::Failed || (!mountedNow && cardFormatWrote(e));
}

// The record kept in RTC memory across the restart (a power cycle fails the magic and reads None). It is read once,
// at the first boot after the format, and cleared there: what the format did is an event of that boot, not the
// card's state (a card formatted on a computer afterwards must not keep a "failed" note).
struct CardFormatRecord {
  uint32_t magic;
  uint8_t end;
  uint8_t tries;
  uint16_t pad;
  uint32_t ms;   // how long the tries took
};
inline constexpr uint32_t kCardFormatMagic = 0xF0C4F0A8u;
struct CardFormatEvent {
  CardFormatEnd end = CardFormatEnd::None;
  uint8_t tries = 0;
  uint32_t ms = 0;
};
inline CardFormatRecord cardFormatRecord(const CardFormatRun& run, uint32_t ms) {
  return CardFormatRecord{kCardFormatMagic, uint8_t(run.end), run.tries, 0, ms};
}
inline CardFormatEnd cardFormatEndOf(const CardFormatRecord& r) {
  if (r.magic != kCardFormatMagic || r.end == 0 || r.end > uint8_t(CardFormatEnd::NotStarted)) return CardFormatEnd::None;
  return CardFormatEnd(r.end);
}
// At boot: the event the record holds, and the record cleared (a second boot reads None).
inline CardFormatEvent takeCardFormatRecord(CardFormatRecord& rtc) {
  CardFormatEvent ev;
  ev.end = cardFormatEndOf(rtc);
  if (ev.end != CardFormatEnd::None) {
    ev.tries = rtc.tries;
    ev.ms = rtc.ms;
  }
  rtc.magic = 0;
  return ev;
}
// A refusal's event: this boot's only (no record: no restart follows).
inline CardFormatEvent cardFormatRefusalEvent(CardFormatEnd e) {
  CardFormatEvent ev;
  ev.end = e;
  return ev;
}
// The durable log's line for an event (the filesystem's own code is on the serial line only: the driver prints it).
inline std::string cardFormatLogLine(const CardFormatEvent& ev, bool mountedNow) {
  char b[160];
  if (!cardFormatWrote(ev.end))   // a refusal, Busy or NotStarted: no try started
    std::snprintf(b, sizeof b, "card format: %s; nothing was written", cardFormatSlug(ev.end));
  else
    std::snprintf(b, sizeof b, "card format: %s; %u %s started in %lu ms; card %s",
                  cardFormatSlug(ev.end), unsigned(ev.tries), ev.tries == 1 ? "try" : "tries", (unsigned long)ev.ms,
                  mountedNow ? "mounted" : "not mounted");
  return b;
}

}  // namespace nimbus::sys
