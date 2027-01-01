#pragma once
#include <cstdint>

// Wi-Fi failover SUPERVISOR policy - the PURE, host-tested decision for the link-DOWN
// tick of the multi-network supervisor (src/net/wifi_link.cpp). NO Arduino, NO WiFi.h:
// decideSupervise() takes a snapshot of the radio + saved-list state and returns ONE
// action for the seam to run this tick, plus the next value of the owed-kick flag.
//
// Why this exists (CUM-294, promoted from the CUM-207 independent re-review). The
// supervisor hands a live retry back to the core with a single WiFi.begin() "re-begin
// kick" when it bows out of an engaged failover with the link still down. That kick fired
// only on the engaged->disengaged EDGE, so an edge BLOCKED by a transient owner of the
// radio (a manual credential test in flight, a client on the setup AP, or any
// ineligibility) was consumed forever: the STA then sat idle until a scan, a manual join,
// or a reboot. Two shapes were traced, one live-reproduced (2026-09-02): a manual join to
// a hotspot that then vanished stranded the device for ~27 min because the
// msSinceJoinAttempt blocker never released the kick.
//
// The fix, encoded here:
//   - kickOwed: when a re-begin kick is DUE but a blocker holds, REMEMBER it rather than
//     drop the edge, and fire it from the ineligible branch once the blockers clear with
//     the link still down.
//   - The manual-join hold EXPIRES once the joined network is gone past a bounded grace.
//     msSinceJoin is measured from the credential test and is cleared to 0 the moment the
//     station connects, so a value that is non-zero AND older than manualJoinHoldMs means
//     the joined network never came up (or is gone). The old bow-out kick required
//     msSinceJoin == 0, which never became true after a never-landed join, so the kick was
//     consumed forever; here the same bounded window that gates engaging also releases the
//     owed kick. The owner asked for that network, not for permanent radio silence.
//
// The core's own retry has an end (lane E2-NET1, 1 Jan 2027). Left alone, the Arduino core
// searches every channel for the lost name again the moment the last try found nothing
// (STA.cpp: connect() from its own disconnect handler while auto reconnect is on). With one
// saved network nothing ever stopped that, and on the one shared radio four of five beacons
// of the setup network were gone: the person with a new router could not get in. So `rest`:
// after the short grace the core may not start a try by itself in ANY state the supervisor
// does not drive, and with one saved network the search comes from here, one WiFi.begin()
// at a time, on a schedule. See docs/wifi-resilience.md.
//
// No state is silent for good but the published setup network. A phone that once used the setup
// network joins it by itself after a power cut, before the router is up, and stays (ruling 741):
// so somebody on it stops the search only while the page is in use (ApQuiet). A join by
// hand in an unfinished setup used to end that way: setup_ap published the setup network after
// 30 s whatever the cause, so "Resume" with the router still off left the device offline for
// good. Now only a join that was turned away ends there (joinRefused); any other one is over
// after setupJoinHoldMs, and the search goes on with its pauses.

namespace nimbus {
namespace wifi {

// The one action the supervisor takes on a link-DOWN tick.
enum class SuperviseAct : uint8_t {
  WaitGrace = 0,  // link down but inside the core's fast-reconnect grace - do nothing
  Engage,         // take the radio and start/continue driving the failover cycle
  Drive,          // already engaged - run one driven tick of the policy
  BowOut,         // ineligible, or too soon after the last search - step aside (disengage);
                  // fireRebegin may hand a retry back
};
const char* superviseActName(SuperviseAct a);   // "wait"|"engage"|"drive"|"bowout"

// What the log says about the searches of a lost link. It changes with the state, never with
// a search, so the seam writes one line per change.
enum class LinkNote : uint8_t {
  None = 0,    // nothing to say: the core's own quick tries, a hand join, nothing saved
  SearchSoon,  // one saved network, the first minutes: a search every searchSoonMs
  SearchLater, // one saved network, a long loss: a search every searchLaterMs
  Failover,    // several saved networks, none in reach: the policy's growing pauses
  PhoneOnAp,   // no search while somebody uses the setup network
  Published,   // no search while the setup network is published
};
const char* linkNoteLine(LinkNote n);   // the whole log line; "" for None
// Whether the log gets `n` now: the first line of a loss at once, every other one a minute after
// the last at the earliest. A phone that joins and leaves all day would fill the durable log.
bool tellNow(LinkNote n, LinkNote told, uint32_t sinceToldMs);

// How long the people on the setup network have asked the page nothing: since the first of them
// came, or since the last request. 0 while nobody is there.
class ApQuiet {
 public:
  uint32_t tick(uint32_t stations, bool asked, uint32_t nowMs);

 private:
  uint32_t fromMs_ = 0;   // 0 = nobody is there
};

// A snapshot of the world on a link-DOWN tick. The seam has already handled Notifier mode
// and the link-UP path before calling this, so the link is always down here and
// downSinceMs is the (non-zero) first-down timestamp.
struct SuperviseInputs {
  bool     onboarded   = false;   // the setup wizard has finished (store::onboarded())
  bool     engaged      = false;  // the supervisor currently owns the radio
  int      knownCount   = 0;      // saved networks in the store
  bool     unsaved      = false;  // the network just lost is not in the store (forgotten while in
                                  // use): the radio still has its name, until a restart
  bool     manualHold   = false;  // the owner published the setup AP (escape hatch hold)
  uint32_t msSinceJoin  = 0;      // since the last manual credential test began; 0 = none
  uint32_t apStations   = 0;      // clients on the setup AP (someone is configuring)
  uint32_t apQuietMs    = 0;      // ...and how long they have asked the page nothing (ApQuiet)
  uint32_t nowMs        = 0;
  uint32_t downSinceMs  = 0;      // first tick the link was seen down (non-zero here)
  bool     kickOwed     = false;  // a re-begin kick was deferred by an earlier blocked edge
  uint32_t searchedMs   = 0;      // when the last re-begin of this loss was made; 0 = none yet
  int      lastReason   = 201;    // the driver's reason for the end of the last try
  uint8_t  quickTries   = 0;      // early re-begins made in a row (SuperviseDecision::quickTries)
  // Tunables - the failover timing constants (the seam leaves these at their defaults).
  uint32_t coreGraceMs      = 8000;    // let the core try first before engaging
  uint32_t manualJoinHoldMs = 20000;   // a manual join suppresses failover this long, then
                                       // the hold (and any owed re-begin kick) releases
  uint32_t joinWatchMs      = 30000;   // the core keeps trying a manual join this long: the page
                                       // and setup_ap (joinGraceMs) give it up at the same time
  uint32_t setupJoinHoldMs  = 35000;   // the same hold while setup is not finished: setup_ap ends a
                                       // refused join between 30 and 33 s (ProtectAp)
  // One saved network, start to start. One search takes the radio 2.84 s (bench, 1 Jan 2027).
  uint32_t searchSoonMs     = 30000;   // 2.84 s in 30 s: under a tenth of the time
  uint32_t searchSoonForMs  = 600000;  // ...for the first ten minutes of a loss
  uint32_t searchLaterMs    = 60000;   // after them, and with a quiet phone: under a twentieth
  uint32_t searchHeardMs    = 5000;    // the network is there but turned the try away (a router that
  uint8_t  heardTries       = 4;       // is still starting): again this soon, so often in a row
  uint32_t apQuietHoldMs    = 180000;  // somebody on the setup network stops every search until the
                                       // page has had no request for this long
};

struct SuperviseDecision {
  SuperviseAct act         = SuperviseAct::WaitGrace;
  bool         fireRebegin = false;   // seam calls rebeginBootSlot() this tick
  bool         kickOwed    = false;   // the owed-kick flag's next value (seam stores it)
  bool         rest        = false;   // BowOut only: the core may not retry by itself
  LinkNote     note        = LinkNote::None;   // BowOut only: what the log says now
  uint8_t      quickTries  = 0;       // the next tick's SuperviseInputs::quickTries
  bool         joinRefused = false;   // the join setup_ap watches was turned away (a wrong password)
  bool         roundHeld   = false;   // Drive: no new round yet, the last one began less than
                                      // searchSoonMs (later, and with a phone: searchLaterMs) ago
};

// Decide the single supervisor action for this link-down tick. See the header note.
SuperviseDecision decideSupervise(const SuperviseInputs& in);

}  // namespace wifi
}  // namespace nimbus
