// wifi_link - see wifi_link.h. The device seam for the multi-network failover machine.
#include "wifi_link.h"

#include <WiFi.h>
#include <time.h>

#include <atomic>
#include <vector>

#include <solide/memory.h>

#include "nimbus/wifi/net_up.h"      // NetUpLatch - the pure network-up edge rule (CUM-504)
#include "nimbus/wifi/supervise.h"   // decideSupervise() - the pure link-down decision

#include "../sys/config_nvs.h"   // nvsGetStr - an unsaved Wi-Fi slot reads quietly
#include "nimbus_config.h"   // NIMBUS_KEY_STA_SSID / _PASS - the boot-slot re-begin
#include "wifi_portal.h"     // msSinceJoinAttempt() - is a manual credential test in flight
#include "wifi_store.h"      // the known-networks list (count / snapshot / note a join)

namespace nimbus::net::link {

namespace {

using nimbus::wifi::Act;
using nimbus::wifi::Action;
using nimbus::wifi::Inputs;
using nimbus::wifi::KnownNet;
using nimbus::wifi::LinkState;
using nimbus::wifi::ScanHit;
using nimbus::wifi::WifiPolicy;

WifiPolicy s_policy;

bool     s_engaged      = false;
bool     s_manualHold   = false;
// Set from any task (the web server re-seeds after a list edit); consumed on the main
// loop so s_policy is only ever mutated there. volatile is enough: one flag, set-only
// off-task, cleared on-task, and a missed edit is re-picked the next tick.
volatile bool s_knownDirty = false;
// Same off-task-set / main-task-apply pattern for releasing the manual hold: an explicit
// join through the wizard (saveAndConnect) runs on the AsyncTCP task and must clear the
// hold that publishap set, without touching s_manualHold or the radio off the main task.
volatile bool s_manualHoldClearReq = false;
uint32_t s_downSinceMs  = 0;      // first tick the link was seen down; 0 = up / unknown
// An engaged->disengaged re-begin kick that a blocker (manual join, setup-AP client, or
// any ineligibility) made us skip. Remembered here so it is fired from the ineligible
// branch once the blocker clears with the link still down, instead of being consumed
// forever (CUM-294). Cleared on recovery (link up) and whenever we take the radio ourselves.
bool     s_kickOwed     = false;
// The core may not retry by itself (decideSupervise's `rest`, lane E2-NET1): the supervisor
// brings each search. s_searchedMs is when the last one of this loss began; 0 = none yet.
bool     s_rest         = false;
uint32_t s_searchedMs   = 0;
uint8_t  s_quickTries   = 0;      // searches made soon after one that was turned away
bool     s_unsaved      = false;  // the network just lost is not in the list (decideSupervise)
bool     s_joinRefused  = false;  // for setup_ap: the watched join was turned away
nimbus::wifi::ApQuiet s_apQuiet;  // since when nobody on the setup network asked the page anything
// What the log has been told about this loss, so a line comes with a change of state only.
nimbus::wifi::LinkNote s_note = nimbus::wifi::LinkNote::None;
uint32_t s_noteMs       = 0;      // ...and when
bool     s_wasUp        = false;  // the link was up since the last "lost" line
bool     s_tellBack     = false;  // the log has a line of this loss: say when it is over
bool     s_scanInFlight = false;
uint32_t s_scanStartMs  = 0;

// Event latch. GOT_IP / DISCONNECTED fire on the Arduino WiFi event task; the tick on the
// main task takes and clears them in one atomic exchange, so an event landing mid-drain
// is kept for the next tick instead of being cleared unseen. The tick also reads the live
// radio state, so nothing is stranded on a lost event.
std::atomic<bool> s_evGotIp{false};
std::atomic<bool> s_evDisc{false};
std::atomic<int>  s_evReason{0};
std::atomic<bool> s_evPage{false};   // a request to the page (the web server's task sets it)
bool              s_eventsBound = false;

// Network-up latch + its consumer hook (CUM-504). Main task only: set in setup() and
// advanced in tick(), both on the loop task.
nimbus::wifi::NetUpLatch s_netUp;
NetHook                  s_netHook = nullptr;

// Take over the radio from the core (which retries the dead SSID forever): stop it, seed
// the policy from the CURRENT list, and start a clean failover cycle.
void engage(uint32_t now) {
  refreshKnown();
  s_policy.reset();
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(/*wifioff=*/false, /*eraseap=*/false);
  s_scanInFlight = false;
  s_engaged = true;
  s_rest    = false;
}

// Hand steady-state reconnection back to the core. Never disconnects - if we are
// disengaging because a network came online, that connection must survive.
void disengage() {
  if (!s_engaged) return;
  if (s_scanInFlight) { WiFi.scanDelete(); s_scanInFlight = false; }
  WiFi.setAutoReconnect(true);
  s_engaged = false;
}

// Re-begin the boot-slot network. When we engaged we issued WiFi.disconnect() (raising
// ASSOC_LEAVE), and the Arduino core short-circuits that reason BEFORE auto-reconnect - so
// setAutoReconnect(true) alone does NOT bring the station back (documented trap). If we
// bow out of an engaged failover with the link still down and a network to try, the STA
// would otherwise sit idle until reboot (F2). Kicking the boot slot hands a live retry back
// to the core, which then maintains it.
// With one saved network this is also the search itself, one at a time (s_rest keeps the core
// from adding its own). It asks for the name, so a hidden network is found too. Nothing saved:
// the name the radio still has, as the core's own retry would.
// False when it must wait for the next tick: a search of the page or the menu is running (a
// join would abort it), or the station is on its network and only the address is missing.
bool rebeginBootSlot() {
  if (WiFi.STA.connected() || WiFi.scanComplete() == WIFI_SCAN_RUNNING) return false;
  const String ssid = nimbus::sys::nvsGetStr(NIMBUS_KEY_STA_SSID);
  if (!ssid.length()) { WiFi.begin(); return true; }
  const String pass = nimbus::sys::nvsGetStr(NIMBUS_KEY_STA_PASS);
  WiFi.begin(ssid.c_str(), pass.c_str());
  return true;
}

// One log line per change of what is being done about a lost link, never one per search.
void say(nimbus::wifi::LinkNote n, uint32_t now) {
  if (!nimbus::wifi::tellNow(n, s_note, now - s_noteMs)) return;
  s_note   = n;
  s_noteMs = now;
  if (n == nimbus::wifi::LinkNote::None) return;
  s_tellBack = true;
  logLink(nimbus::wifi::linkNoteLine(n));
}

// The link is up: the next loss starts afresh, with the core's quick reconnect armed.
void linkIsUp(uint32_t now) {
  if (s_rest) { s_rest = false; WiFi.setAutoReconnect(true); }
  if (s_tellBack) logLink("[net] Wi-Fi back after %lu s", (unsigned long)((now - s_downSinceMs) / 1000u));
  s_tellBack    = false;
  s_wasUp       = true;
  s_note        = nimbus::wifi::LinkNote::None;
  s_downSinceMs = 0;
  s_searchedMs  = 0;
  s_kickOwed    = false;   // recovered; a future edge starts fresh
  s_quickTries  = 0;
  s_apQuiet     = {};
}

// First tick of a loss. Remember since when, so the core gets its usual fast reconnect window
// before we take over. At start-up nothing was lost yet, so the log stays silent.
void linkIsDown(uint32_t now, int reason, int known) {
  if (s_downSinceMs != 0) return;
  s_downSinceMs = now;
  if (!s_wasUp) return;
  s_wasUp    = false;
  s_unsaved  = known == 0;
  s_tellBack = true;
  logLink("[net] Wi-Fi lost (reason %lu)", (unsigned long)reason);
}

// Step aside; hand a live retry back to the core if one is due (the wasEngaged edge, or an
// owed kick whose blocker just cleared), or make the one saved network's next search.
// The core's own retry is set every tick: a hand join arms it on the web task, the page's
// search may too, and neither may outlast what the decision allows.
void stepAside(const nimbus::wifi::SuperviseDecision& d, uint32_t now) {
  disengage();
  s_rest = d.rest;
  WiFi.setAutoReconnect(!d.rest);
  say(d.note, now);
  if (!d.fireRebegin) return;
  if (rebeginBootSlot()) s_searchedMs = now;
  else                   s_kickOwed   = true;
}

// Start an async scan for the policy. Never competes with an already-running scan (the
// web UI owns one too); a busy radio is reported to the policy as a failed scan, which it
// absorbs into its slow-retry schedule rather than starving the AP.
void startScan(uint32_t now) {
  if (s_scanInFlight || WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;
  const int r = WiFi.scanNetworks(/*async=*/true, /*show_hidden=*/true);
  if (r == WIFI_SCAN_FAILED) { s_policy.noteScanFailed(now); return; }
  s_searchedMs   = now;
  s_scanInFlight = true;
  s_scanStartMs  = now;
}

// Deliver a finished scan to the policy as ranked ScanHits, or a failure on timeout.
void pollScan(uint32_t now) {
  if (!s_scanInFlight) return;
  const int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    // Deliver a failure BEFORE the policy's own 12s scanTimeout (policy.h) fires, so the
    // seam and the policy stay ordered: the policy never times out a scan the seam still
    // thinks is in flight (which would block the next Unreachable retry on scanBusy).
    if ((uint32_t)(now - s_scanStartMs) > 10000u) {   // wedge guard (< policy scanTimeoutMs)
      WiFi.scanDelete();
      s_scanInFlight = false;
      s_policy.noteScanFailed(now);
    }
    return;
  }
  if (n == WIFI_SCAN_FAILED) {
    s_scanInFlight = false;
    s_policy.noteScanFailed(now);
    return;
  }
  std::vector<ScanHit> hits;
  hits.reserve((size_t)n);
  for (int i = 0; i < n; i++) {
    ScanHit h;
    h.ssid   = std::string(WiFi.SSID(i).c_str());
    h.rssi   = (int8_t)WiFi.RSSI(i);
    h.locked = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    hits.push_back(h);
  }
  WiFi.scanDelete();
  s_scanInFlight = false;
  s_policy.noteScanResults(hits, now);
}

void execute(const Action& a, uint32_t now);   // defined below; driveEngaged uses it

// We drove this join to success: record it so the list promotes the network that
// actually worked, then hand steady-state reconnection back to the core.
void recordJoinAndStepAside() {
  const std::string joined = s_policy.joiningSsid().empty() ? s_policy.onlineSsid()
                                                            : s_policy.joiningSsid();
  if (!joined.empty()) {
    const time_t t = time(nullptr);
    const uint32_t day = t > 0 ? (uint32_t)(t / 86400) : 0u;
    nimbus::net::wifistore::noteJoined(String(joined.c_str()), day);
  }
  disengage();
}

// One driven tick while engaged: deliver any scan, snapshot the world, run the policy. `held`: a
// phone is on the setup network and the next round must wait. (While its page is in use the
// supervisor does not drive at all.)
void driveEngaged(uint32_t now, int known, bool held, bool gotIp, bool disc, int discReas) {
  pollScan(now);
  Inputs in;
  in.nowMs        = now;
  in.staLinked    = false;
  in.apUp         = (uint32_t)WiFi.softAPIP() != 0u;
  in.apStations   = held;
  in.scanBusy     = s_scanInFlight;
  in.knownCount   = known;
  in.gotIp        = gotIp;
  in.disconnected = disc;
  in.lastReason   = discReas;
  execute(s_policy.tick(in), now);
  if (s_policy.state() == LinkState::Unreachable) say(nimbus::wifi::LinkNote::Failover, now);
}

void execute(const Action& a, uint32_t now) {
  switch (a.kind) {
    case Act::StartScan:
      startScan(now);
      break;
    case Act::Join:
      // Own the retries: drop any half-open association, then try this candidate. The
      // policy already picked the strongest reachable saved network and carries its
      // stored password, so the device never re-indexes.
      WiFi.disconnect(/*wifioff=*/false, /*eraseap=*/false);
      WiFi.begin(a.ssid.c_str(), a.pass.c_str());
      break;
    case Act::DropSta:
      WiFi.disconnect(/*wifioff=*/false, /*eraseap=*/false);
      break;
    case Act::EnterUnreachable:
    case Act::ReassertAp:
      // The setup/recovery AP has ONE authority: decideSetupAp() in loop() (CUM-190). It
      // sees failoverActive() go false the moment the policy reaches Unreachable and
      // brings the AP back then. Acting here too would fight it.
      break;
    case Act::None:
      break;
  }
}

// Advance the network-up latch from the live radio and hand the result to the consumer
// hook (CUM-504). No hook, no advance: an edge is never consumed with nobody listening.
void reportNet(uint32_t nowMs, bool staLinked, bool disc) {
  if (!s_netHook) return;
  const nimbus::wifi::NetEdges e = s_netUp.tick(staLinked, disc);
  NetReport r;
  r.nowMs    = nowMs;
  r.up       = s_netUp.up();
  r.wentDown = e.down;
  r.wentUp   = e.up;
  s_netHook(r);
}

}  // namespace

void markKnownDirty() { s_knownDirty = true; }

void refreshKnown() {
  std::vector<KnownNet> nets;
  nimbus::net::wifistore::all(nets);
  s_policy.setKnown(nets);
}

void begin() {
  if (!s_eventsBound) {
    WiFi.onEvent([](WiFiEvent_t ev, WiFiEventInfo_t info) {
      if (ev == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
        s_evGotIp.store(true);
      } else if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
        s_evReason.store((int)info.wifi_sta_disconnected.reason);   // before the flag
        s_evDisc.store(true);
      }
    });
    s_eventsBound = true;
  }
  refreshKnown();
}

void setNetHook(NetHook hook) { s_netHook = hook; }

void setManualHold(bool held) {
  s_manualHold = held;
  if (held) disengage();   // the owner wants the setup AP; get off the radio at once
}

void markManualHoldClear() { s_manualHoldClearReq = true; }

bool paused() { return s_manualHold || s_joinRefused; }

void notePageRequest() { s_evPage.store(true); }

bool ownsStation() { return s_engaged || s_rest; }

bool joinRefused() { return s_joinRefused; }

bool failoverActive() {
  return s_engaged && (s_policy.state() == LinkState::Scanning ||
                       s_policy.state() == LinkState::Joining);
}

Status status() {
  Status s;
  s.state          = s_policy.state();
  s.engaged        = s_engaged;
  s.failoverActive = failoverActive();
  s.joiningSsid    = s_policy.joiningSsid();
  // Only report candidate progress while actively scanning/joining. The policy keeps the
  // last cycle's candidate list after falling to Unreachable, so surfacing it there would
  // render a stale "trying N/M" for a network that is no longer being tried.
  if (s.failoverActive) {
    s.candIndex = s_policy.candidateIndex() + 1;   // 1-based for "2/3"
    s.candCount = s_policy.candidateCount();
  }
  return s;
}

void tick(uint32_t nowMs, bool orchMode, bool onboarded) {
  const uint32_t now = nowMs ? nowMs : 1;   // 0 is the "link up / unknown" sentinel below

  // Notifier keeps the radio off; nothing to supervise.
  if (!orchMode) { disengage(); s_downSinceMs = 0; s_kickOwed = false; return; }

  // Apply off-task requests on the MAIN task, keeping s_policy + s_manualHold + the radio
  // single-task (the no-concurrency rule). A wizard join clears any leftover manual hold.
  if (s_knownDirty) { s_knownDirty = false; refreshKnown(); }
  if (s_manualHoldClearReq) { s_manualHoldClearReq = false; s_manualHold = false; }

  // Drain the latched radio events for this tick, BEFORE reading the radio: an event that
  // lands after the drain is then seen next tick, never lost between the two reads.
  const bool gotIp    = s_evGotIp.exchange(false);
  const bool disc     = s_evDisc.exchange(false);
  const int  discReas = s_evReason.load();

  const bool staLinked = WiFi.status() == WL_CONNECTED && (uint32_t)WiFi.localIP() != 0u;
  reportNet(nowMs, staLinked, disc);   // CUM-504: every network-up consumer, every tick
  if (staLinked) {
    // Connected: steady state belongs to the core. If we drove this join, record it.
    if (s_engaged) recordJoinAndStepAside();
    linkIsUp(now);
    return;
  }

  const int known = nimbus::net::wifistore::count();
  linkIsDown(now, discReas, known);

  // The engage / bow-out / re-begin-kick decision is pure and host-tested - see
  // nimbus/wifi/supervise.h. This seam only reads the live radio + store into the snapshot
  // and runs the one returned action; the owed-kick flag is threaded back for next tick.
  nimbus::wifi::SuperviseInputs si;
  si.onboarded   = onboarded;
  si.engaged     = s_engaged;
  si.knownCount  = known;
  si.unsaved     = s_unsaved;
  si.manualHold  = s_manualHold;
  si.msSinceJoin = nimbus::net::msSinceJoinAttempt();
  si.apStations  = WiFi.softAPgetStationNum();
  si.apQuietMs   = s_apQuiet.tick(si.apStations, s_evPage.exchange(false), now);
  si.nowMs       = now;
  si.downSinceMs = s_downSinceMs;
  si.kickOwed    = s_kickOwed;
  si.searchedMs  = s_searchedMs;
  si.lastReason  = discReas;
  si.quickTries  = s_quickTries;
  const nimbus::wifi::SuperviseDecision d = nimbus::wifi::decideSupervise(si);
  s_kickOwed    = d.kickOwed;
  s_quickTries  = d.quickTries;
  s_joinRefused = d.joinRefused;

  switch (d.act) {
    case nimbus::wifi::SuperviseAct::WaitGrace:
      return;   // inside the core's fast-reconnect grace
    case nimbus::wifi::SuperviseAct::BowOut:
      stepAside(d, now);
      return;
    case nimbus::wifi::SuperviseAct::Engage:
      engage(now);
      driveEngaged(now, known, d.roundHeld, gotIp, disc, discReas);
      return;
    case nimbus::wifi::SuperviseAct::Drive:
      driveEngaged(now, known, d.roundHeld, gotIp, disc, discReas);
      return;
  }
}

}  // namespace nimbus::net::link
