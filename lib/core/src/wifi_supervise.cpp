// wifi_supervise - see nimbus/wifi/supervise.h. Pure, host-tested.
#include "nimbus/wifi/supervise.h"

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
      return "[net] saved Wi-Fi not found: one search every 30 s, the setup network is free in between";
    case LinkNote::SearchLater:
      return "[net] saved Wi-Fi still not found: one search every 60 s from now on";
    case LinkNote::Failover:
      return "[net] no saved Wi-Fi in reach: next search in 30 s, then at growing pauses up to 5 min";
    case LinkNote::PhoneOnAp:
      return "[net] no search for Wi-Fi while somebody is on the setup network";
    case LinkNote::Published:
      return "[net] no search for Wi-Fi while the setup network is published";
    case LinkNote::None: break;
  }
  return "";
}

namespace {

// With one saved network (nothing to fail over to) the search for it is the re-begin, one
// at a time and on a schedule. How long from one to the next, or 0 while none may come.
uint32_t searchEveryMs(const SuperviseInputs& in, bool blocked) {
  if (in.knownCount < 1 || blocked) return 0;
  const uint32_t downFor = in.nowMs - in.downSinceMs;
  return downFor < in.searchSoonForMs ? in.searchSoonMs : in.searchLaterMs;
}

LinkNote restNote(const SuperviseInputs& in, uint32_t everyMs) {
  if (in.knownCount < 1) return LinkNote::None;
  if (everyMs) return everyMs == in.searchSoonMs ? LinkNote::SearchSoon : LinkNote::SearchLater;
  if (in.apStations != 0) return LinkNote::PhoneOnAp;
  return in.manualHold ? LinkNote::Published : LinkNote::None;
}

// The core may keep trying by itself only inside its quick-reconnect grace and while a
// network somebody asked for by hand is still being waited for.
bool coreMustRest(const SuperviseInputs& in) {
  if (in.manualHold) return true;
  if (in.msSinceJoin != 0 && in.msSinceJoin < in.joinWatchMs) return false;
  return (uint32_t)(in.nowMs - in.downSinceMs) >= in.coreGraceMs;
}

// The supervisor steps aside. Who may search now: the core by itself (not at rest), this
// schedule (one saved network, each search a re-begin), or nobody.
SuperviseDecision bowOut(const SuperviseInputs& in, bool blocked) {
  SuperviseDecision d;
  d.act = SuperviseAct::BowOut;
  d.rest = coreMustRest(in);
  const uint32_t everyMs = d.rest ? searchEveryMs(in, blocked) : 0;
  if (d.rest) d.note = restNote(in, everyMs);
  const uint32_t from = in.searchedMs ? in.searchedMs : in.downSinceMs;
  const bool searchDue = everyMs != 0 && (uint32_t)(in.nowMs - from) >= everyMs;

  // A boot-slot re-begin is DUE this tick when the supervisor is bowing out of an engaged
  // failover (the classic engaged->disengaged edge) OR a kick from an earlier edge is
  // still owed OR the one saved network's next search has come - each with the link down
  // and at least one saved network to try. Without this hand-back the core sits idle after
  // our disconnect (it short-circuits auto-reconnect past our ASSOC_LEAVE) until a reboot
  // (CUM-207 F2).
  const bool due = (in.engaged || in.kickOwed || searchDue) && in.knownCount >= 1;
  if (!due) {
    d.kickOwed = in.kickOwed;   // nothing to hand back yet (no saved network): keep owing
    return d;
  }
  // Skip the kick while blocked (it would fight whoever owns the radio) but REMEMBER it -
  // firing it once the blocker clears is exactly the CUM-294 fix: a blocked edge is no
  // longer consumed forever.
  d.kickOwed    = blocked;
  d.fireRebegin = !blocked;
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
  // While the setup wizard is unfinished such a join is setup_ap's to end (ProtectAp), so
  // the supervisor leaves it alone until that publishes the setup network.
  const bool manualActive =
      in.msSinceJoin != 0 && (!in.onboarded || in.msSinceJoin < in.manualJoinHoldMs);

  // Someone else owns the radio, or the owner wants the setup AP up: the supervisor must
  // stand aside, and a boot-slot re-begin would fight them.
  const bool blocked = in.manualHold || manualActive || in.apStations != 0;

  // Take over only when there is somewhere to fail over TO and nobody else is driving.
  const bool eligible = in.knownCount >= 2 && !blocked;

  if (!eligible) return bowOut(in, blocked);

  // Eligible to run the failover supervisor ourselves - any owed kick is moot, we are
  // taking the radio. Let the core have its usual fast-reconnect window first.
  SuperviseDecision d;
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
