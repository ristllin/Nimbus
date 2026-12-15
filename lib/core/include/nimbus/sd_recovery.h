#pragma once
#include <cstdint>

// SdRecovery - what the device does about the memory card around an outage (the
// SdHealthTracker's Demote and Promote edges): when to remount it, when to write what it
// refused meanwhile, and when to tell the owner.
//
//   remount  only while lost, only once internal memory has recovered (a remount needs
//            fresh DMA memory for the card's setup and fails, leaving the card unmounted,
//            when memory is short), and at most once per kRetryEveryMs: the first one
//            kRetryEveryMs after the loss (a card that answers again is promoted by the
//            probe well before that, with nothing torn down).
//   flush    right after the recovery, step after step while each step makes progress,
//            then (rows still held, the card refusing them) at most once per kRetryEveryMs.
//            Owed vectors are written once per recovery, never on the timer: a card that
//            refuses them (full, failing) costs one attempt, not one per minute.
//   notice   once per outage, after kNoticeGraceMs (a blip that heals itself within the
//            grace loses nothing: writes are held and flushed on recovery, and the device
//            screen shows it); a card that keeps dropping is told about at most once per
//            kNoticeEveryMs.
//
// All times are millis() and wrap-safe (elapsed = now - then). Portable and pure, so the
// host suite drives every edge.

namespace nimbus {

class SdRecovery {
 public:
  static constexpr uint32_t kRetryEveryMs = 60u * 1000u;
  static constexpr uint32_t kNoticeGraceMs = 20u * 1000u;
  static constexpr uint32_t kNoticeEveryMs = 6u * 3600u * 1000u;

  // The demote edge: an outage starts.
  void onLost(uint32_t nowMs) {
    lost_ = true;
    lostAtMs_ = nowMs;
    lastRemountMs_ = nowMs;   // the first remount waits a full interval
    toldThisOutage_ = false;
  }
  // The promote edge: the outage ends, and what was held is written next.
  void onRecovered() {
    lost_ = false;
    afterRecovery_ = true;
  }

  bool lost() const { return lost_; }

  bool remountDue(bool memoryOk, uint32_t nowMs) const {
    return lost_ && memoryOk && nowMs - lastRemountMs_ >= kRetryEveryMs;
  }
  void noteRemount(uint32_t nowMs) { lastRemountMs_ = nowMs; }

  // rowsHeld: history rows wait for the card; vectorsOwed: the vectors' last persist failed.
  bool flushDue(bool rowsHeld, bool vectorsOwed, uint32_t nowMs) const {
    if (lost_) return false;
    if (afterRecovery_) return rowsHeld || vectorsOwed;
    return rowsHeld && nowMs - lastFlushMs_ >= kRetryEveryMs;
  }
  // Is this flush the one right after a recovery (the only one that writes owed vectors)?
  bool flushAfterRecovery() const { return afterRecovery_; }
  // One flush step ran. moreToDo: rows are still held and this step wrote some, so the
  // next step follows at once; otherwise the recovery's flush is over and a held row
  // waits for the timer (or a new row, which moves held rows itself).
  void noteFlush(uint32_t nowMs, bool moreToDo) {
    lastFlushMs_ = nowMs;
    if (!moreToDo) afterRecovery_ = false;
  }

  bool noticeDue(uint32_t nowMs) const {
    if (!lost_ || toldThisOutage_) return false;
    if (nowMs - lostAtMs_ < kNoticeGraceMs) return false;
    return !toldEver_ || nowMs - lastToldMs_ >= kNoticeEveryMs;
  }
  void noteNoticeSent(uint32_t nowMs) {
    toldThisOutage_ = true;
    toldEver_ = true;
    lastToldMs_ = nowMs;
  }

 private:
  bool lost_ = false;
  uint32_t lostAtMs_ = 0;
  uint32_t lastRemountMs_ = 0;   // the loss, then each remount attempt
  bool afterRecovery_ = false;
  uint32_t lastFlushMs_ = 0;
  bool toldThisOutage_ = false;
  bool toldEver_ = false;
  uint32_t lastToldMs_ = 0;
};

// The owner's one notice about an outage (plain words; the device screen and the web
// page show the live state).
inline const char* sdOutageNotice() {
  return "The device can't read its memory card right now, so older memories, history and files are out of reach, "
         "but not lost. New messages are kept and saved to the card once it works again. If this lasts, unplug the "
         "power and battery for ten seconds (turning it off from the menu isn't enough), then plug it back in. "
         "(ref S07)";
}

// The card stopped responding before memory opened (or while it loaded), so this boot runs
// without it and nothing of it is written over the card's own data (E2-Z10, PC-0445).
// E2-Z57 (PC-0557): a card that stops answering this way came back only after a power cycle on the bench, never after a
// restart alone, so the line names unplugging the power. The product's Power off is a deep sleep that keeps the card
// powered (enterPowerOffSleep in main.cpp), so it says that setting alone is not enough. True on both boards.
inline const char* sdHeldUntilRestartNotice() {
  return "The device couldn't read its memory card when it started, so older memories and files are out of reach "
         "and new ones aren't saved to it. Unplug the power and battery for a few seconds (turning it off from the "
         "menu isn't enough), then plug it back in. If that doesn't help, take the card out and push it back in, or "
         "replace it. (ref S08)";
}

// E2-Z17 (B3, ruling 133 item 1; PC-0473; E2-Z57 PC-0557: unplug the power, not a restart): the same boot on engine 2, which keeps what is new on its internal-flash
// tier and carries it to the card at the first restart where the card answers; the true reason and what to do.
inline const char* sdHeldFromBootNoticeE2() {
  return "The device couldn't read its memory card when it started. It keeps working and saves new things on the "
         "device for now, but files and older memories are out of reach. Unplug the power and battery for a few "
         "seconds (turning it off from the menu isn't enough), then plug it back in. If that doesn't help, take the "
         "card out and push it back in, or replace it. (ref S08)";
}

// E2-Z57 (PC-0564): the card stopped sending data after writes and the card recovery brought it back (an SPI-card board;
// nimbus/sys/card_recovery.h). Once per boot at most. True: it works, what is saved still goes to the card, and such a
// card is not reliable.
inline const char* sdRecoveryOnNotice() {
  return "The device's memory card is acting up. Everything is still being saved, but replace the card when you "
         "can. (ref S09)";
}

// E2-Z57 (PC-0563): the health page's line for the same card.
inline const char* sdRecoveryOnHealthLine() {
  return "acting up, but everything is still saved; replace the card when you can";
}

// Which of the four card notices goes out, as a value: the sender picks its log line from it, never from
// the words (the review of 15 Dec 2026: no decision by a message's text).
enum class SdNotice : uint8_t { Outage, HeldAtBoot, HeldAtBootE2, RecoveryOn };
inline const char* sdNoticeText(SdNotice k) {
  switch (k) {
    case SdNotice::HeldAtBoot: return sdHeldUntilRestartNotice();
    case SdNotice::HeldAtBootE2: return sdHeldFromBootNoticeE2();
    case SdNotice::RecoveryOn: return sdRecoveryOnNotice();
    case SdNotice::Outage: break;
  }
  return sdOutageNotice();
}

// E2-B4 (ruling 187): no card mounted at start. The card driver returns only "did not mount", so the device cannot
// tell an empty slot from a fitted card that set up and then could not be read (lane E2-B3: such a card answers its
// start-up and no read works until its power is cut). These lines never claim that no card is fitted: they say no
// card is answering and give both ways out in order, the power first. True with an empty slot too.
// The health row's detail (the Health page and system.health).
inline const char* sdNotAnsweringHealthLine() {
  return "no memory card is answering (memories are kept on the device). If a card is in it, unplug the power and "
         "any battery for ten seconds, then plug it back in; if that doesn't help, take the card out and push it "
         "back in, or replace it";
}

// The card check's hint (/api/sdprobe, shown on the Health page); it fits the probe's 288 B reply.
inline const char* sdNotAnsweringProbeHint() {
  return "no card answered: if one is in it, unplug power and any battery for ten seconds, then take it out "
         "and push it back in";
}

// The display's SD card row status ("SD card: " + this) when no card is mounted. Ruling 191 item 3: the value column
// holds 20 characters at 320 px, and a retry cannot reach a card that never mounted; the help pane has the ways out.
inline const char* sdMenuNotAnswering() { return "not answering"; }

// Ruling 191 item 4: the short form for the same state where a head or a page reads a refusal (the media label, the
// archive import, the web upload).
inline const char* sdNoCardAnsweringShort() { return "no memory card is answering"; }

// Ruling 193 item 1: the Memory page's store label when no card is mounted (it was "flash /data (no SD)").
inline const char* sdFlashStoreLabel() { return "flash /data (no card answering)"; }

// Ruling 193 item 4: the archive import's refusal after a storage erase that did not finish on a mounted card (the
// erase flag stays set until the restart that follows an erase); not "no card".
inline const char* sdEraseUnfinishedShort() { return "storage erase did not finish, restart the device"; }

// /api/memory's store label when a card seen before holds memories but none answered this start (CUM-405).
inline const char* sdNotAnsweringStoreLabel() { return "card not answering (it holds memories)"; }

// Engine 2's line to the person when the conversation is on internal flash (orchestrator_plain.cpp, G61; it was
// "No memory card is fitted ..."). What leaves first when it is full is unchanged (E2-Z24), and so is the carry to
// the card at the first start where one answers (carryFlashOnce).
// Ruling 191 item 4: engine 2's two other internal-memory lines (PC-0462, PC-0463) for the same state; they ended
// "A memory card keeps more from the time it is fitted." (a card may be fitted and not answering).
inline const char* sdFlashTierFullLineE2() {
  return "The device's memory for conversations is full, so the oldest messages of this conversation were deleted "
         "(the assistant keeps a summary of them). A memory card keeps more.";
}
inline const char* sdFlashTierClosedLineE2() {
  return "The device's memory for conversations is full, so earlier conversations you closed with /clear were "
         "deleted to keep this one. A memory card keeps more.";
}

inline const char* sdFlashTierLineE2() {
  return "The device isn't using a memory card, so it remembers less of your conversations. If there's a card in "
         "it, unplug the device (and its battery) for ten seconds, then take the card out and push it back in. What it "
         "keeps moves to the card once the card works. (ref S10)";
}

}  // namespace nimbus
