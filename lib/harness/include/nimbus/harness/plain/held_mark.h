#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// plain/held_mark.h - the restart line's mark (lane E2-BFIX1; lane E2-Z34 item 2).
// A chat whose turn items the engine holds in RAM only is marked in RTC memory, which a restart, a crash or a
// watchdog keeps. The next boot tells the person once that the last exchange was not kept. The mark carries the
// id of the boot that set it: a mark this boot set is this boot's own (its items may still be stored, and it is
// cleared when they are) and is never told; only a mark the previous run left is, once a boot. Board session
// eleven: without the boot id the line went out on every poll pass of the same boot, with no restart.

namespace agent {
namespace plain {

struct HeldMark {
  uint32_t magic;
  uint32_t boot;   // the id of the boot that set it
  char chat[40];
};
inline constexpr uint32_t kHeldMagic = 0x48454c44u;   // "HELD"

// After a turn or a flush step: mark the chat while it holds items in RAM only, clear its mark once none is left.
inline void markHeld(HeldMark& m, uint32_t boot, const std::string& chat, bool held) {
  // E2-Z40 (review wave 6): a mark the previous run left stays until it is told (heldLostTold), whatever this boot's
  // first turns hold or store: a message in the boot's first drain runs before the first poll pass tells it.
  if (m.magic == kHeldMagic && m.boot != boot) return;
  if (!held) {
    if (m.magic == kHeldMagic && strncmp(m.chat, chat.c_str(), sizeof m.chat) == 0) m.magic = 0;
    return;
  }
  if (chat.size() >= sizeof m.chat) return;   // never a chat id cut short
  strncpy(m.chat, chat.c_str(), sizeof m.chat);
  m.boot = boot;
  m.magic = kHeldMagic;
}

// The chat to tell now, "" for none: a mark the previous run left, at most once a boot (`toldThisBoot`).
inline std::string heldLostDue(HeldMark& m, uint32_t boot, bool toldThisBoot) {
  if (toldThisBoot || m.magic != kHeldMagic || m.boot == boot) return std::string();
  m.chat[sizeof m.chat - 1] = '\0';
  return std::string(m.chat);
}

// The line went out: the previous run's mark is done (a mark this boot set since is kept).
inline void heldLostTold(HeldMark& m, uint32_t boot) {
  if (m.magic == kHeldMagic && m.boot != boot) m.magic = 0;
}

}  // namespace plain
}  // namespace agent
