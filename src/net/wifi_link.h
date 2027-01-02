#pragma once
#include <cstdint>
#include <string>

#include "nimbus/wifi/policy.h"

// wifi_link - the device seam that finally wires the portable failover state machine
// (nimbus::wifi::WifiPolicy) to the live radio. This is "step 8" the store + policy were
// built for (see known_networks.h / wifi_portal.cpp): without it the device relies on the
// Arduino core's WiFi.setAutoReconnect(true), which retries ONE SSID forever and never
// fails over to another saved network - so a device carried to a second location hunts a
// network that no longer exists (CUM-207).
//
// DESIGN - additive, engage-on-failure (deliberately NOT a full ownership swap).
//   The supervisor stays PASSIVE and lets the existing, bench-verified path (core
//   auto-reconnect + decideSetupAp, CUM-190) run untouched, EXCEPT in one narrow window:
//   Orchestrator mode, at least TWO saved networks, the link has been down past a short
//   grace, no manual join in flight, and nobody using the page over the setup AP.
//   Only then does it ENGAGE - stop the core hammering the dead SSID, and drive
//   WifiPolicy to scan and try the next saved network by signal. The moment a network
//   comes online it DISENGAGES and hands steady-state reconnection back to the core.
//   In every other state of a loss it only ends the core's endless retry after the same
//   grace (lane E2-NET1) and, with ONE network to look for, brings each search itself, on
//   a schedule: the setup AP shares the radio and is what a person with a new router needs.
//
// NO new task, NO concurrency (frozen invariant): tick() runs inline in loop(). The one
// WiFi.onEvent latch it registers runs on the existing Arduino WiFi event task and only
// sets flags; everything that acts on them runs in tick() on the main task. tick() also
// drives the network-up latch every consumer keyed on "has an IP" hangs off (CUM-504,
// setNetHook below).

namespace nimbus::net::link {

// A flattened read of the supervisor for the screen copy layer + the setup-AP reconciler.
struct Status {
  nimbus::wifi::LinkState state = nimbus::wifi::LinkState::Idle;
  bool        engaged = false;         // the supervisor is actively driving the radio
  bool        failoverActive = false;  // engaged AND scanning/joining across saved nets
  int         candIndex = 0;           // 1-based position being tried now (0 = n/a)
  int         candCount = 0;           // reachable saved networks this cycle
  std::string joiningSsid;             // the network being joined, when Joining
};

// Register the WiFi event latch + configure the policy. Call once, after net::begin().
void begin();

// ---- network-up (CUM-504) -------------------------------------------------------------
// Evaluated in tick() on the MAIN task from the LIVE station state (WL_CONNECTED and a
// non-zero localIP), never from having observed GOT_IP, so a station that joined before
// anything was listening reads as up on the first tick. Rule + rationale:
// nimbus/wifi/net_up.h (NetUpLatch).
struct NetReport {
  uint32_t nowMs    = 0;       // the tick's millis()
  bool     up       = false;   // an IP session is live (the latch verdict)
  bool     wentDown = false;   // a session ended since the last tick (handle first)
  bool     wentUp   = false;   // a session began since the last tick
};
using NetHook = void (*)(const NetReport& r);

// Install the consumer hook (main.cpp, once, in setup()). tick() calls it on EVERY
// Orchestrator tick, edge or not, so a consumer can also run a schedule off it (the SNTP
// backstop). The latch only advances while a hook is installed, so an edge is never
// consumed with nobody listening.
void setNetHook(NetHook hook);

// Mark the saved-network list changed (add / forget / reorder / connect). SAFE from any
// task, including the AsyncTCP web server: it only sets a flag, and the main-loop tick()
// re-seeds the policy from it. The policy itself is therefore only ever mutated on the
// main task, so there is no cross-task race on its vectors.
void markKnownDirty();

// Re-seed the policy from the known-networks store NOW. MAIN TASK ONLY (begin() and the
// loop). Web/menu callers use markKnownDirty() instead.
void refreshKnown();

// Drive one tick from loop(). `orchMode` and `onboarded` are the live gates; the rest is
// read from the radio + store internally. Cheap and safe to call every iteration.
void tick(uint32_t nowMs, bool orchMode, bool onboarded);

// True while the supervisor is cycling scan -> next saved network. Fed to decideSetupAp
// so "trying the NEXT network" reads as progress, not churn - the setup AP only returns
// once this clears (failover exhausted). See setup_ap.h.
bool failoverActive();

// True while only the supervisor may start the station: it drives the failover, or it has
// stopped the core's own retry and brings the next search itself. Asked by whoever stood
// the station down for a while (the page's network search). Safe from any task.
bool ownsStation();

// True when the join by hand that decideSetupAp watches was turned away at its last try (a
// wrong password). False for a network that is away: tick() goes on looking for that one.
bool joinRefused();

// Somebody has the page open (a request of its own, nimbus/wifi/copy.h isPageRequest): with a
// phone on the setup network no search for the next minutes. SAFE from any task: only a flag.
void notePageRequest();

// One log line about the link, with at most one number in it. In wifi_portal.cpp, not here:
// with agent_log.h in wifi_link.cpp the linker takes std::string's copy from the Matter
// library instead of from this file, and the image grows by 1.8 KB more.
void logLink(const char* fmt, unsigned long n = 0);

// Snapshot for liveLinkView() so the on-screen status can read "Joining <ssid> 2/3...".
Status status();

// The owner explicitly published the setup AP (or resumed): while held, the supervisor
// stays out of the way so it can never scan the setup network off the air.
// publishSetupNetwork()/cancelSetupHold() run on the MAIN task and call this directly.
void setManualHold(bool held);

// Release the manual hold from ANY task (safe): an explicit join through the wizard
// (saveAndConnect, on the AsyncTCP task) is the common continuation of the escape hatch,
// so it must clear the hold - otherwise failover stays silently disabled for the rest of
// uptime. Only sets a flag; the main-loop tick() applies it, keeping s_manualHold and the
// radio single-task.
void markManualHoldClear();

// True while nothing looks for the saved Wi-Fi until somebody resumes or joins: the setup network was published by hand, or a
// join by hand was refused. The page says it. Safe from any task (two flags).
bool paused();

}  // namespace nimbus::net::link
