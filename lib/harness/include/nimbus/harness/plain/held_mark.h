#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// plain/held_mark.h - the restart line's mark (lane E2-BFIX1; lanes E2-Z34, E2-Z40, E2-Z58).
// A chat whose turn items the engine holds in RAM only is marked in RTC memory, which a restart, a crash or a
// watchdog keeps. The next boot tells the person once that the last exchange was not kept.
// E2-Z58 (board twelve, run ASH-43): the rule rests on no random boot id. At engine start, before anything of this
// boot can mark, the mark the last run left is copied into RAM (takeAtBoot): that copy alone is told, once, with the
// boot's first turn, whatever the card does. This boot's own marks go to the RTC slot (each with the next number),
// so they are never told in this boot, and an untold mark of the last run never stops this boot's marks. When the
// line went out, the RTC slot is cleared only if it still holds that same mark.

namespace agent {
namespace plain {

struct HeldMark {
  uint32_t magic;
  uint32_t seq;   // the mark's number: the next one each time a chat is marked
  char chat[40];
};
inline constexpr uint32_t kHeldMagic = 0x48454c44u;   // "HELD"

// After a turn or a flush step: mark the chat while it holds items in RAM only, clear its mark once none is left.
inline void markHeld(HeldMark& m, const std::string& chat, bool held) {
  const bool mine = m.magic == kHeldMagic && strncmp(m.chat, chat.c_str(), sizeof m.chat) == 0;
  if (!held) {
    if (mine) m.magic = 0;
    return;
  }
  if (chat.size() >= sizeof m.chat) return;   // never a chat id cut short
  strncpy(m.chat, chat.c_str(), sizeof m.chat);
  // A new number each time, also for a chat marked already: the last run's mark for the same chat, untold yet, is
  // then not this boot's, and telling it leaves this boot's mark in place. Any start value (RTC memory after a
  // power-on) works: only equality is ever asked.
  m.seq = m.seq + 1;
  m.magic = kHeldMagic;
}

// Once at engine start, before anything marks: the mark the last run left (magic 0 in `last` when none).
inline HeldMark takeAtBoot(const HeldMark& rtc) {
  HeldMark last = rtc;
  if (last.magic != kHeldMagic) last.magic = 0;
  last.chat[sizeof last.chat - 1] = '\0';
  return last;
}

// The chat to tell now, "" for none: the last run's mark, once.
inline std::string heldLostDue(const HeldMark& last) {
  return last.magic == kHeldMagic ? std::string(last.chat) : std::string();
}

// The line went out: the last run's mark is done (the RTC slot too, unless this boot marked since).
inline void heldLostTold(HeldMark& rtc, HeldMark& last) {
  if (rtc.magic == kHeldMagic && rtc.seq == last.seq && strncmp(rtc.chat, last.chat, sizeof rtc.chat) == 0)
    rtc.magic = 0;
  last.magic = 0;
}

}  // namespace plain
}  // namespace agent
