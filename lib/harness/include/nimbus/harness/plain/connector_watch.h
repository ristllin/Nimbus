// connector_watch.h - which of the owner's connectors a request leaves out for now, and why (lane E2-CON1).
//
// A provider refuses every request that carries a connector whose server it cannot use (board, 23 Dec 2026: HTTP 400 at each
// message, for one connector). So a refused request is asked once more without them, and what the provider does then says
// whether they were the cause: a status and a behavior, never the refusal's words. A refused request is not billed and the
// answered one is the answer the turn needs anyway, so the search costs no paid request. What costs is a change of the tools: the
// conversation is written to the provider's cache anew. The rules keep those few, and a working connector in use.
//
//   who was refused                              what follows
//   one, for the first time                      out; tried again at the next message; nobody is told
//   one, again (its try), or in trouble within   out; it rests kRestMs of its own, then it is tried; the owner is told, once
//     the last kRestMs
//   several, none in trouble for a day           all out for this message; from the next one on one a message is tried
//   several, one in trouble within a day         looked for in this message: left out one at a time, the latest in trouble first,
//                                                kSingles at the most and one more when it is the last; then all out, as above
//   again without any                            another cause: they come back, and this turn asks no more (undo)
//   nobody: a try was answered                   in use again; the owner may be told, when he last heard that it was gone
//   a restart                                    each one that is out is tried, one a message
//
// The one tried is never one known dead while one that is not waits, and of those the longest without a try: a dead one at the head
// of the list keeps nobody out, however seldom he writes (reviews J2-1, J2-2: he may write once an hour, after every rest). For a
// day after an outage a refusal with another cause costs that search too: up to six refused requests more, none of them billed.
// With more than kSingles + 1 in use a search can still end with all of them out.
//
// A try is made only at a turn's first request: Claude binds its thinking to the tools it was made under, so a change inside a
// turn can be refused by itself. A connector that is switched off or removed is forgotten; one whose address or token changed is
// not known dead any more, so the next turn tries it, and it is told again when it is still dead. An OAuth sign-in made anew is not
// seen here (its token changes by itself): the next try finds it.
//
// What the owner hears is its own thing: one that comes and goes is one piece of news. A line is owed when what he last heard of a
// connector is not how it is now; the next one of the same connector comes kQuietS after the last at the earliest, and at most
// kLinesADay go before a day of silence. His own change of its address or token does not wait: he looks for the answer.
//
// One for the device, as its turns run one after the other. Plain data, so it costs no code at start. `load` and `save` keep who
// is out and what the owner heard over a restart, not the times of the tries.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/connectors_wire.h"

namespace agent {
namespace plain {

class ConnectorWatch {
 public:
  using Infos = std::vector<nimbus::orch::ConnectorInfo>;
  static constexpr uint32_t kRestMs = 30u * 60u * 1000u;
  static constexpr int kSingles = 3;   // the provider may wait for a server before it refuses
  static constexpr uint32_t kQuietS = 2 * 3600, kDayS = 24 * 3600;
  static constexpr int kLinesADay = 3;
  static constexpr size_t kMax = 24;   // as many as the connector stores hold

  // The host's small file (raw bytes): read once, at the first request that may carry a connector; written when it changes.
  std::string (*load)() = nullptr;
  bool (*save)(const std::string& bytes) = nullptr;
  // The host sends nothing more in this turn, though it answers that it did (the hosted daemon, once its ceiling refused a request):
  // a line that is told once waits for the next turn.
  bool hold = false;

  // At each render of a request that may carry the owner's connectors: switches off in `cs` those left out for now and says so at
  // the end of `text` (null: not to be read here), for those this head would carry. `first`: the turn's first request. True: it
  // carries one (what the wire leaves off is never the cause: orch::onProviderWire).
  bool look(Infos& cs, const nimbus::orch::BearerFn& bearer, const char* head, bool first, uint32_t nowMs, std::string* text);
  // The request just rendered was refused: who is left out of the next one.
  void refused(uint32_t nowMs);
  // Refused without them too: what refused() left out comes back.
  void undo();
  // The request just rendered was answered.
  void answered(uint32_t nowMs);
  // The next line the owner is owed at this wall clock (epoch seconds, 0: not set; false: none); told() once the channel took it.
  bool owed(const std::function<Infos()>& list, uint32_t nowS, char (&text)[256]);
  void told(uint32_t nowS);

 private:
  enum : uint16_t {
    kOut = 1,        // left out
    kDue = 2,        // ... and tried at the next message (else after its rest)
    kFound = 4,      // ... and it is the one: the owner may be told
    kTold = 8,       // he last heard that it is gone
    kChanged = 16,   // he changed its address or token since that line
    kLine = 32,      // two bits: the lines he read of it, up to kLinesADay
    kLines = kLine * kLinesADay,
    // Of this boot, never stored:
    kSeen = 128,      // `atMs` holds its last trouble or return
    kCarried = 256,   // the request just rendered carries it
    kAsked = 512,     // left out of the resend whose verdict is open
    kCleared = 1024,  // left out alone in this search, and refused without it
  };
  struct Entry {
    uint32_t id;          // the connector's name and provider
    uint16_t setUp;       // its address and token (a hash)
    uint16_t flags;
    uint32_t atMs;
    uint32_t saidS;       // when he read the last line of it (epoch seconds; 0: none, or the clock was not set)
  };
  // (Used once each: defined here, so that the compiler keeps no copy.) A line of it may go out now.
  static bool mayTell(const Entry& e, uint32_t nowS) {
    const uint32_t since = nowS - e.saidS;
    if (nowS && since >= kDayS) return true;   // the first one too
    if ((e.flags & kLines) == kLines) return false;
    return !e.saidS || (nowS && (since >= kQuietS || (e.flags & kChanged)));   // (0: said while the clock was not set)
  }
  static bool recent(const Entry& e, uint32_t nowMs, uint32_t within) { return (e.flags & kSeen) && nowMs - e.atMs < within; }
  // 0: in use, or its rest is not over. Else the more, the sooner it is tried: one not known dead before one that is, then the
  // longest without a try (review J2-1: the first of the list alone kept the others out). After a restart `atMs` is 0, before all.
  static uint32_t waits(const Entry& e, uint32_t nowMs) {
    if (!(e.flags & kOut) || (!(e.flags & kDue) && recent(e, nowMs, kRestMs))) return 0;
    return (e.flags & kFound ? 1 : 1u << 31) | (nowMs - e.atMs) >> 1;
  }
  void read();
  Entry* match(const Infos& cs, const nimbus::orch::BearerFn& bearer, const char* head, uint32_t nowMs);
  bool askOne(uint32_t nowMs);
  static void rest(Entry& e, uint32_t nowMs);   // `atMs` is now; not due before kRestMs
  void store();

  Entry all_[kMax] = {};
  uint32_t stored_ = 0;
  uint8_t n_ = 0, at_ = 0;
  bool read_ = false;
};

extern ConnectorWatch connectorWatch;

// What the owner reads, with the name he gave the connector.
inline constexpr char kConnectorGone[] =
    "The connector \"%.*s\" can't be reached, so answers go on without it. It is tried again in about 30 minutes. Check it "
    "under Connected apps on the web page, or switch it off there.";
inline constexpr char kConnectorBack[] = "The connector \"%.*s\" works again.";

}  // namespace plain
}  // namespace agent
