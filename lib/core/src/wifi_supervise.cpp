// wifi_supervise - see nimbus/wifi/supervise.h. Pure, host-tested.
#include "nimbus/wifi/supervise.h"

#include "nimbus/wifi/policy.h"   // classifyReason - what a driver's reason means

namespace nimbus {
namespace wifi {

const char* superviseActName(SuperviseAct a) {
  switch (a) {
    case SuperviseAct::Engage: return "engage";
    case SuperviseAct::Drive:  return "drive";
    case SuperviseAct::BowOut: return "bowout";
    case SuperviseAct::WaitGrace: break;
  }
  return "wait";
}

const char* linkNoteLine(LinkNote n) {
  switch (n) {
    case LinkNote::SearchSoon:
      return "[net] no Wi-Fi yet: one search every 30 s";
    case LinkNote::SearchLater:
      return "[net] no Wi-Fi yet: one search every 60 s";
    case LinkNote::Failover:
      return "[net] no saved Wi-Fi in reach: searches 30 s to 5 min apart";
    case LinkNote::PhoneOnAp:
      return "[net] no Wi-Fi search while the setup network is in use";
    case LinkNote::Published:
      return "[net] no Wi-Fi search while the setup network is published";
    case LinkNote::None: break;
  }
  return "";
}

bool tellNow(LinkNote n, LinkNote told, uint32_t sinceToldMs) {
  return n != told && (told == LinkNote::None || sinceToldMs >= 60000);
}

uint32_t ApQuiet::tick(uint32_t stations, bool asked, uint32_t nowMs) {
  const uint32_t now = nowMs ? nowMs : 1;
  if (stations == 0) { fromMs_ = 0; return 0; }
  if (asked || fromMs_ == 0) fromMs_ = now;
  return now - fromMs_;
}

namespace {

// Is there a network to look for: a saved one, or the one in use that was not in the list.
bool anyToSeek(const SuperviseInputs& in) { return in.knownCount >= 1 || in.unsaved; }

// Somebody came to the setup network or asked the page something not long ago. A phone that is
// only there (it joined by itself) does not count after that: it may stay for good.
bool apInUse(const SuperviseInputs& in) {
  return in.apStations != 0 && in.apQuietMs < in.apQuietHoldMs;
}

// With one network (nothing to fail over to) the search for it is the re-begin, one at a time
// and on a schedule. How long from one to the next, or 0 while none may come.
uint32_t searchEveryMs(const SuperviseInputs& in, bool blocked) {
  if (blocked || !anyToSeek(in)) return 0;
  const uint32_t downFor = in.nowMs - in.downSinceMs;
  return downFor < in.searchSoonForMs && in.apStations == 0 ? in.searchSoonMs : in.searchLaterMs;
}

LinkNote restNote(const SuperviseInputs& in, uint32_t everyMs) {
  if (!anyToSeek(in)) return LinkNote::None;
  if (everyMs) return everyMs == in.searchSoonMs ? LinkNote::SearchSoon : LinkNote::SearchLater;
  if (in.manualHold) return LinkNote::Published;
  return apInUse(in) ? LinkNote::PhoneOnAp : LinkNote::None;
}

// The core may keep trying by itself only inside its quick-reconnect grace and while a
// network somebody asked for by hand is still being waited for.
bool coreMustRest(const SuperviseInputs& in) {
  if (in.manualHold) return true;
  if (in.msSinceJoin != 0 && in.msSinceJoin < in.joinWatchMs) return false;
  return (uint32_t)(in.nowMs - in.downSinceMs) >= in.coreGraceMs;
}

// The last try was answered, but not with a link: the network is there. A few tries soon after
// one another, until one finds nobody again or they are used up. None while a phone is on the
// setup network: it gets a search a minute and no more.
bool askAgainSoon(const SuperviseInputs& in) {
  return in.lastReason != 201 && in.quickTries < in.heardTries && in.apStations == 0;
}

// The supervisor steps aside. Who may search now: the core by itself (not at rest), this
// schedule (one saved network, each search a re-begin), or nobody.
SuperviseDecision bowOut(const SuperviseInputs& in, bool blocked) {
  SuperviseDecision d;
  d.act = SuperviseAct::BowOut;
  d.rest = coreMustRest(in);
  uint32_t everyMs = d.rest ? searchEveryMs(in, blocked) : 0;
  if (d.rest) d.note = restNote(in, everyMs);

  const bool heard = askAgainSoon(in);
  d.quickTries = in.lastReason == 201 ? 0 : in.quickTries;
  if (everyMs && heard) everyMs = in.searchHeardMs;
  const uint32_t from = in.searchedMs ? in.searchedMs : in.downSinceMs;
  const bool searchDue = everyMs != 0 && (uint32_t)(in.nowMs - from) >= everyMs;

  // A boot-slot re-begin is DUE this tick when the supervisor is bowing out of an engaged
  // failover (the classic engaged->disengaged edge) OR a kick from an earlier edge is
  // still owed OR the one saved network's next search has come - each with the link down
  // and at least one network to try. Without this hand-back the core sits idle after
  // our disconnect (it short-circuits auto-reconnect past our ASSOC_LEAVE) until a reboot
  // (CUM-207 F2).
  const bool due = (in.engaged || in.kickOwed || searchDue) && anyToSeek(in);
  if (!due) {
    d.kickOwed = in.kickOwed;   // nothing to hand back yet (no network): keep owing
    return d;
  }
  // Skip the kick while blocked (it would fight whoever owns the radio) but REMEMBER it -
  // firing it once the blocker clears is exactly the CUM-294 fix: a blocked edge is no
  // longer consumed forever.
  d.kickOwed    = blocked;
  d.fireRebegin = !blocked;
  if (d.fireRebegin && heard) ++d.quickTries;
  return d;
}

}  // namespace

SuperviseDecision decideSupervise(const SuperviseInputs& in) {
  // A manual credential test (the user hit Connect, or the escape-hatch wizard) suppresses
  // failover so the supervisor never scans the network the owner is asking for off the air.
  // That hold is BOUNDED: msSinceJoin is measured from the credential test and is cleared
  // to 0 the instant the station connects, so a value that is non-zero AND aged past the
  // window means the joined network never came up (or is gone). The owner asked for that
  // network, not for permanent radio silence - so the hold, and the owed re-begin kick it
  // gated, both release once the window passes. The old bow-out kick required
  // msSinceJoin == 0, which a never-landed join never reached, consuming the kick forever
  // (CUM-294 live repro). Keyed on the join clock, not on down-time, so a manual join
  // issued while the link is already down still gets its full window instead of none.
  // While the setup wizard is unfinished the hold is longer: a join that was turned away is
  // setup_ap's to end (ProtectAp publishes the setup network). One that nobody answered, or that
  // setup_ap could not end (no memory, no setup network), is over after it, and the search goes
  // on with its pauses: before, nobody ever looked for that network again.
  const bool manualActive =
      in.msSinceJoin != 0 &&
      in.msSinceJoin < (in.onboarded ? in.manualJoinHoldMs : in.setupJoinHoldMs);

  // Someone else owns the radio, or the owner wants the setup AP up: the supervisor must
  // stand aside, and a boot-slot re-begin would fight them.
  const bool blocked = in.manualHold || manualActive || apInUse(in);

  // No round sooner after the last search than one network's next one would come. The failover's
  // own pauses are longer; this is for a phone on the setup network, and for one that comes and
  // goes: each time it went a new round began at once, half of the radio's time and more.
  const bool tooSoon = in.searchedMs != 0 &&
                       (uint32_t)(in.nowMs - in.searchedMs) < searchEveryMs(in, false);

  // Take over only when there is somewhere to fail over TO and nobody else is driving.
  const bool eligible = in.knownCount >= 2 && !blocked && (in.engaged || !tooSoon);

  if (!eligible) {
    SuperviseDecision d = bowOut(in, blocked || in.knownCount >= 2);
    d.joinRefused = manualActive && classifyReason(in.lastReason) == JoinFail::AuthReject;
    return d;
  }

  // Eligible to run the failover supervisor ourselves - any owed kick is moot, we are
  // taking the radio. Let the core have its usual fast-reconnect window first.
  SuperviseDecision d;
  d.roundHeld = tooSoon;
  if (in.engaged)
    d.act = SuperviseAct::Drive;
  else if ((uint32_t)(in.nowMs - in.downSinceMs) < in.coreGraceMs)
    d.act = SuperviseAct::WaitGrace;
  else
    d.act = SuperviseAct::Engage;
  return d;
}

}  // namespace wifi
}  // namespace nimbus
