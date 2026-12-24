#pragma once
// tg_reply_drain - the reply queue's send rules (lane RB-TS1): what one sendMessage
// attempt proved, when a part is sent again, and a reply's parts queued all or none.
//
// The device sends each reply part as one sendMessage POST (src/agent/telegram.cpp).
// Before v5.2.0 any answer other than "ok":true counted as a failure: a part whose
// answer was lost (the request written, then a timeout) was resent plain at once and
// then up to five more times, so one part could reach the chat a dozen times. And
// send() queued a long reply part by part, so a full queue kept the first parts and
// refused the rest. The rules here bound both, and they are the same for the drain
// that runs inside the turn and the one at the bottom of the poll loop. Portable and
// host-tested with a fake transport (test_tg_reply_drain).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace nimbus {
namespace net {

// What one sendMessage POST proved.
enum class TgSend : uint8_t {
  Ok,           // Telegram answered 2xx: the message is in the chat
  Refused,      // Telegram answered with a 4xx other than 429: it did not take this text
                // (for HTML: the entities); nothing was delivered
  NotSent,      // the request never reached Telegram whole (no connection, a short write),
                // or Telegram answered 429 (it refuses before it sends): try again later
  Unconfirmed,  // the request was written whole and no status line came back, or a 5xx
                // came back (a gateway may answer after Telegram took it): the message
                // may be in the chat
};

// What the device saw of one POST.
struct TgSendSeen {
  bool connected = false;   // the TLS session to api.telegram.org opened
  bool wroteAll = false;    // every byte of the request was written
  int status = 0;           // the HTTP status of the answer; 0 when no status line was read
};

inline TgSend classifyTgSend(const TgSendSeen& s) {
  if (!s.connected || !s.wroteAll) return TgSend::NotSent;
  if (s.status <= 0) return TgSend::Unconfirmed;
  if (s.status >= 200 && s.status < 300) return TgSend::Ok;
  if (s.status == 429) return TgSend::NotSent;
  if (s.status >= 500) return TgSend::Unconfirmed;
  return TgSend::Refused;
}

// Whether a send left the device (lane E2-PROG1): Telegram took it (Ok), refused it (Refused) or its answer was
// lost (Unconfirmed). NotSent never reached Telegram whole, or Telegram answered 429 before it took it.
inline bool tgSendLeftDevice(TgSend r) { return r != TgSend::NotSent; }

// One part out: HTML first, the plain text only after Telegram refused the HTML. Any
// other HTML outcome is final for this attempt: a part that may already be in the chat
// (Unconfirmed) is never followed by its plain copy. `raw(html)` makes one POST.
template <class Raw>
TgSend sendTgPart(Raw&& raw) {
  const TgSend h = raw(true);
  return h == TgSend::Refused ? raw(false) : h;
}

// Attempts for one part (as before v5.2.0), and the copies at most of a part whose
// answer was lost: one resend, so an owner sees a reply at most twice and a network
// break never drops it silently.
constexpr uint8_t kTgSendTries = 6;
constexpr uint8_t kTgUnconfirmedCopies = 2;

// The drain's bookkeeping for the part at the front of the queue.
struct TgPartTries {
  uint8_t tries = 0;         // failed attempts so far
  uint8_t unconfirmed = 0;   // of them, the ones whose answer was lost
  bool stays = false;        // a part that did not leave stays (kTgKeepRoom); the caller says so before each drain
};

// Lane E2-RPT2 (review W1), engine 2's drain: a part that did not reach Telegram (no connection, a short write, a 429) stays in front
// for as long as it takes; nothing but the network, Telegram's rate or a connection the whole device cannot open brings that answer. It
// uses up none of the tries, but they stand above 0, so no send() inside a turn tries it. With fewer slots than these free it is given
// up after its tries as on the earlier engine: a line that comes late in an outage is still taken.
constexpr size_t kTgKeepRoom = 4;

enum class TgDrainStep : uint8_t {
  Sent,        // delivered: take it off the queue
  Retry,       // leave it at the front; the next drain sends it again
  GiveUp,      // Telegram kept refusing or could not be reached: dropped, logged
  LeaveAsSent, // its answer was lost kTgUnconfirmedCopies times: taken off as probably delivered
};

inline TgDrainStep afterTgSend(TgSend r, TgPartTries& t) {
  if (r == TgSend::Ok) return TgDrainStep::Sent;
  if (r == TgSend::NotSent && t.stays) return t.tries += !t.tries, TgDrainStep::Retry;
  ++t.tries;
  if (r == TgSend::Unconfirmed && ++t.unconfirmed >= kTgUnconfirmedCopies) return TgDrainStep::LeaveAsSent;
  return t.tries < kTgSendTries ? TgDrainStep::Retry : TgDrainStep::GiveUp;
}

// One drain of the reply queue. The part stays IN the queue while it is sent (peek,
// then pop once it is done with), so a failed part keeps its place in front of the
// parts after it and a producer filling the queue meanwhile can never push it out.
// Stops at the first part to retry (the next drain resends it). `tries` belongs to
// the part at the front; it is reset whenever that part leaves the queue.
//   peek(Item&) -> bool    the oldest part, left in the queue (false: empty)
//   pop(TgDrainStep)       remove that part (Sent, GiveUp or LeaveAsSent: why it leaves)
//   send(const Item&) -> TgSend
//   note(const Item&, TgDrainStep, const TgPartTries&)  the log line of a part that did
//                          not simply go out (called for every step but Sent)
// Returns the parts taken off the queue.
template <class Item, class Peek, class Pop, class Send, class Note>
size_t drainTgReplies(Item& slot, TgPartTries& tries, Peek&& peek, Pop&& pop, Send&& send, Note&& note) {
  size_t taken = 0;
  while (peek(slot)) {
    const TgDrainStep step = afterTgSend(send(slot), tries);
    if (step != TgDrainStep::Sent) note(slot, step, tries);
    if (step == TgDrainStep::Retry) break;
    pop(step);
    tries = TgPartTries{0, 0, tries.stays};
    ++taken;
  }
  return taken;
}

// ---- one part's close tries (lane E2-PAR1, parity audit media-send-retry) -------------------------------------
// Engine 2 sends a reply's parts from the turn, on tg_poll, with no queue (the coordinator's ruling of 15 Dec 2026:
// no queue in the reply path). A part that meets a momentary failure (a TLS or connect failure, a lost answer, a
// 429) is tried again at once, in the same call: up to kTgSendTries tries in all, kTgPartPauseMs apart (the released
// connect retry's own pause, telegram.cpp tlsConnect), and no try starts once kTgPartBoundMs have passed since the
// part's first. Classified by TgSend and the HTTP status, never by text: a 4xx other than 429 is Telegram's refusal of
// this content (sendTgPart already sent its plain copy) and is not tried again; a lost answer at most
// kTgUnconfirmedCopies times in all (afterTgSend); a 429 waits Telegram's retry_after only when it fits inside what is
// left of the bound, and a 429 whose retry_after could not be read (no response buffer) ends there (no blind try). A device-memory failure is a std::bad_alloc thrown by `once` (a type, never a TgSend): it is not
// caught here and leaves at once for the engine's memory end (lane E2-M1). One part holds the caller for at most
// kTgPartBoundMs plus one try.
constexpr uint32_t kTgPartPauseMs = 400;
constexpr uint32_t kTgPartBoundMs = 20000;

struct TgTry {
  TgSend r = TgSend::NotSent;
  int status = 0;             // the HTTP status, 0 when none was read
  uint32_t retryAfterS = 0;   // a 429's parameters.retry_after
};

enum class TgPartEnd : uint8_t {
  Sent,         // in the chat
  LeftAsSent,   // its answer was lost kTgUnconfirmedCopies times: probably in the chat (as the released drain)
  Refused,      // Telegram refused this content: not tried again
  GaveUp,       // kTgSendTries tries failed
  Bound,        // kTgPartBoundMs passed before the count
  RateLimited,  // a 429 whose retry_after does not fit inside the bound
};

// A 429 answer's parameters.retry_after (seconds; 0 when the body does not carry it), read from the JSON field by its
// key (Telegram's documented ResponseParameters), never from the description text. The body is NUL-terminated.
inline uint32_t tgRetryAfterS(const char* body) {
  static const char kKey[] = "\"retry_after\":";
  const char* p = body ? std::strstr(body, kKey) : nullptr;
  if (!p) return 0;
  p += sizeof(kKey) - 1;
  while (*p == ' ') ++p;
  uint32_t v = 0;
  for (; *p >= '0' && *p <= '9' && v < 100000u; ++p) v = v * 10u + (uint32_t)(*p - '0');
  return v;
}

// What one POST proved, from what the device saw: the class, the status as soon as its line was read, and a 429's
// retry_after when the body could be read (`body` null: the response buffer could not be had).
inline TgTry tgTryOf(const TgSendSeen& seen, const char* body) {
  TgTry t;
  t.r = classifyTgSend(seen);
  t.status = seen.status;
  t.retryAfterS = seen.status == 429 && body ? tgRetryAfterS(body) : 0;
  return t;
}

//   once() -> TgTry      one POST (HTML, then the plain copy after a refusal: sendTgPart)
//   nowMs() -> uint32_t  the platform's monotonic clock
//   waitMs(uint32_t)     the pause (the device keeps its poll watch fed while it waits)
template <class Once, class Now, class Wait>
TgPartEnd sendTgPartTried(Once&& once, Now&& nowMs, Wait&& waitMs, TgPartTries& t) {
  const uint32_t start = nowMs();
  for (;;) {
    const TgTry a = once();
    if (a.r == TgSend::Refused) return TgPartEnd::Refused;
    const TgDrainStep step = afterTgSend(a.r, t);
    if (step == TgDrainStep::Sent) return TgPartEnd::Sent;
    if (step == TgDrainStep::LeaveAsSent) return TgPartEnd::LeftAsSent;
    if (step == TgDrainStep::GiveUp) return TgPartEnd::GaveUp;
    const bool rate = a.status == 429;
    if (rate && !a.retryAfterS) return TgPartEnd::RateLimited;   // no retry_after read: no blind try into the flood
    const uint32_t pause = rate && a.retryAfterS * 1000u > kTgPartPauseMs ? a.retryAfterS * 1000u : kTgPartPauseMs;
    const uint32_t spent = nowMs() - start;
    if (spent >= kTgPartBoundMs || pause > kTgPartBoundMs - spent) return rate ? TgPartEnd::RateLimited : TgPartEnd::Bound;
    waitMs(pause);
  }
}

// A reply's parts go into the queue together or not at all. The caller holds the
// producers' lock across each room check and the pushes after it, and the one
// consumer only takes parts out, so the room it saw is there for every push.
//   room() -> size_t       free slots now
//   push(size_t i) -> bool queue part i
//   wait() -> bool         wait a little for room (false: stop waiting); on the device
//                          it gives the lock up while it waits, so other producers
//                          never wait behind a full queue
inline bool tgPartsFit(size_t room, size_t parts) { return parts <= room; }

template <class Room, class Push, class Wait>
bool queueTgParts(size_t parts, Room&& room, Push&& push, Wait&& wait) {
  if (parts == 0) return true;
  while (!tgPartsFit(room(), parts))
    if (!wait()) return false;
  for (size_t i = 0; i < parts; ++i)
    if (!push(i)) return false;   // not reached under the lock (the room was checked)
  return true;
}

// ---- one part of an answer Telegram cannot be reached for (lane E2-FBK1, item 98) --------------------------------------
// It waits in the reply queue, once and in order, as a sub-agent's results do: a part that did not get out, and every later one of
// its chat while one waits. Not one Telegram refused, and not a report turn's (`mayWait` false: there the results follow). RAM only:
// a restart answers no message twice, and loses a part that still waited.
//   waiting() -> bool                    a part of an answer to the same chat waits in the reply queue (TgHeldChats)
//   drain()                              what waits goes out first, as far as it does
//   once(uint8_t& unsure) -> TgPartEnd   this part now, with its close tries (unsure: its posts with no answer)
//   hold(uint8_t unsure) -> bool         this part into the reply queue (false: no place there)
// The chats of the parts that wait, oldest first (the queue's own order).
template <size_t N>
struct TgHeldChats {
  char chat[N][32];
  uint8_t n;
  bool has(const char* to) const {
    for (uint8_t i = 0; i < n; ++i)
      if (!std::strcmp(chat[i], to)) return true;
    return false;
  }
  void add(const char* to) {
    if (n < N) std::strncpy(chat[n], to, sizeof(chat[n]) - 1), chat[n++][sizeof(chat[0]) - 1] = 0;
  }
  void left() {
    if (n) std::memmove(chat[0], chat[1], --n * sizeof(chat[0]));
  }
};
enum class TgAnswerPart : uint8_t { Out, Waits, Lost };
template <class Waiting, class Drain, class Once, class Hold>
TgAnswerPart sendTgAnswerPart(bool mayWait, Waiting&& waiting, Drain&& drain, Once&& once, Hold&& hold) {
  if (waiting()) {
    drain();
    if (waiting()) return mayWait && hold(0) ? TgAnswerPart::Waits : TgAnswerPart::Lost;
  }
  uint8_t unsure = 0;
  const TgPartEnd end = once(unsure);
  if (end == TgPartEnd::Sent || end == TgPartEnd::LeftAsSent) return TgAnswerPart::Out;
  return end != TgPartEnd::Refused && mayWait && hold(unsure) ? TgAnswerPart::Waits : TgAnswerPart::Lost;
}

// Lane E2-RPT2: the parts of a sub-agent's results that go out as they are. The first goes out at once, and the next ones behind it;
// from the first that does not, the rest passes the reply queue. False: nothing of them left, and the caller keeps them all: the first
// part did not get out, or (X6) the queue had no room for those behind it, which would be lost with it told. `unsure`: the first part's
// posts with no answer, over all tries. X7: where the memory runs out behind the first part, that counts there too: it goes out once
// more, for the rest, and not again.
//   room() -> size_t                                    free places of the reply queue
//   send(size_t i, bool& left, uint8_t& unsure) -> bool part i now (left: Telegram has it, or refused it)
//   queue(size_t from)                                  the parts from there on into the reply queue
template <class Room, class Send, class Queue>
bool sendTgResultParts(size_t parts, uint8_t& unsure, Room&& room, Send&& send, Queue&& queue) {
  if (parts > 1 && !tgPartsFit(room(), parts - 1)) return false;
  size_t i = 0;
  bool left = true;
  try {
    uint8_t later = 0;
    while (i < parts && send(i, left, i ? later : unsure)) ++i, later = 0;
    if (!i && !left) return false;
    if (i < parts) queue(i);
  } catch (const std::bad_alloc&) {
    return i && ++unsure >= kTgUnconfirmedCopies;
  }
  return true;
}

}  // namespace net
}  // namespace nimbus
