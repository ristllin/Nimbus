#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "nimbus/net/tg_reply_drain.h"

// tg_kept_line - an engine-2 turn's memory line that Telegram did not take, kept and sent again (lane E2-M1).
//
// The turn that ran out of memory sends its line inline (telegram::sendPart); under the same squeeze that send can fail
// too, and the owner would hear nothing. Why not the reply queue's drain (tg_reply_drain.h): it keeps a part for
// kTgSendTries attempts only (minutes of squeeze use them up), it cannot take a queued part back when a later turn of
// the chat answers or the owner writes again (the line would arrive stale, after an answer), and it does not ask
// whether the chat is still allowed. So the line is kept here, with the drain's own rule where it applies:
//   - only a line that stands alone: the memory line (StatusLine::CrashNotice, with its note), never a cut, limit
//     or provider line whose answer was itself not delivered (the caller decides; this table takes what it is given);
//   - one entry a chat (the whole table is searched for the chat before an empty slot is taken); a full table
//     evicts the oldest, and says which (the caller logs it);
//   - cleared by any later turn of the chat that sent anything (a status line or a routine's report too) and by the
//     owner writing in that chat again;
//   - sent again every kRetryMs while Telegram does not take it (NotSent: the link or the device's memory) for at
//     most kKeepMs; dropped at once when Telegram refuses the text (Refused) or the chat is no longer allowed;
//   - a send whose answer was lost (Unconfirmed: the message may be in the chat) counts as the drain counts it
//     (afterTgSend's kTgUnconfirmedCopies, the first send included): at the cap the line is taken as delivered.
// The caller archives the line once (when the first send archived it, never again). Portable and host-tested
// (test_tg_kept_line); the device drives it from the poll pump (src/agent/orchestrator_plain.cpp).
namespace nimbus {
namespace net {

class KeptLines {
 public:
  static constexpr size_t kMax = 4;
  static constexpr uint32_t kRetryMs = 15000;
  static constexpr uint32_t kKeepMs = 15UL * 60UL * 1000UL;

  enum class Step : uint8_t { Kept, Sent, Retry, Dropped };
  struct Kept {
    bool evicted = false;   // a full table gave up another chat's line for this one
    std::string evictedChat;
  };

  // Keep `line` for `chat` after its first send proved `first` (the turn's own send). A first Ok or Refused keeps
  // nothing; a first Unconfirmed counts as one lost answer. Returns whether a line was kept (and any eviction).
  bool keep(const std::string& chat, const std::string& line, TgSend first, uint32_t nowMs, Kept& out) {
    out = Kept{};
    if (chat.empty() || line.empty() || first == TgSend::Ok || first == TgSend::Refused) return false;
    TgPartTries tries;
    if (first == TgSend::Unconfirmed && afterTgSend(first, tries) == TgDrainStep::LeaveAsSent) return false;
    Entry* slot = find(chat);
    if (!slot) slot = find(std::string());
    if (!slot) {
      slot = &e_[0];
      for (Entry& e : e_)
        if (e.at < slot->at) slot = &e;
      out.evicted = true;
      out.evictedChat = slot->chat;
    }
    *slot = Entry{chat, line, nowMs, nowMs, tries};
    return true;
  }
  // The chat answered or the owner wrote again: its line is stale. True when one was dropped.
  bool clear(const std::string& chat) {
    Entry* e = chat.empty() ? nullptr : find(chat);
    if (!e) return false;
    *e = Entry{};
    return true;
  }
  // One pass: each kept line that is due is sent once (`send(chat, line) -> TgSend`), unless `allowed(chat)` says
  // the chat may no longer be written to; `report(chat, Step, why)` hears every line that leaves the table.
  template <class Send, class Allowed, class Report>
  void pump(uint32_t nowMs, Send&& send, Allowed&& allowed, Report&& report) {
    for (Entry& e : e_) {
      if (e.chat.empty()) continue;
      if (!allowed(e.chat)) {
        leave(e, Step::Dropped, "the chat is no longer allowed", report);
        continue;
      }
      if (nowMs - e.tried < kRetryMs) continue;
      e.tried = nowMs;
      const TgSend r = send(e.chat, e.line);
      if (r == TgSend::Ok) leave(e, Step::Sent, "", report);
      else if (r == TgSend::Refused) leave(e, Step::Dropped, "Telegram refused it", report);
      else if (r == TgSend::Unconfirmed && afterTgSend(r, e.tries) == TgDrainStep::LeaveAsSent)
        leave(e, Step::Sent, "its answer was lost twice: taken as delivered", report);
      else if (nowMs - e.at >= kKeepMs) leave(e, Step::Dropped, "not taken for 15 min", report);
    }
  }
  size_t size() const {
    size_t n = 0;
    for (const Entry& e : e_) n += !e.chat.empty();
    return n;
  }
  bool holds(const std::string& chat) const {
    for (const Entry& e : e_)
      if (!chat.empty() && e.chat == chat) return true;
    return false;
  }

 private:
  struct Entry {
    std::string chat, line;
    uint32_t at = 0, tried = 0;
    TgPartTries tries;
  };
  Entry* find(const std::string& chat) {
    for (Entry& e : e_)
      if (e.chat == chat) return &e;
    return nullptr;
  }
  template <class Report>
  static void leave(Entry& e, Step s, const char* why, Report& report) {
    const std::string chat = e.chat;
    e = Entry{};
    report(chat, s, why);
  }
  Entry e_[kMax];
};

}  // namespace net
}  // namespace nimbus
