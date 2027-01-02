#include <unity.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/wifi/policy.h"
#include "nimbus/wifi/setup_ap.h"
#include "nimbus/wifi/supervise.h"

using nimbus::wifi::decideSupervise;
using nimbus::wifi::LinkNote;
using nimbus::wifi::linkNoteLine;
using nimbus::wifi::SuperviseAct;
using nimbus::wifi::SuperviseDecision;
using nimbus::wifi::SuperviseInputs;
using nimbus::wifi::WifiPolicy;

void setUp() {}
void tearDown() {}

// A tiny driver that threads the seam's carried state (engaged + kickOwed) across ticks
// exactly as src/net/wifi_link.cpp does, so a test reads like the live loop: decideSupervise
// is pure, and the flag it returns is stored back for the next tick.
struct Sim {
  bool     engaged      = false;
  bool     kickOwed     = false;
  uint32_t downSinceMs  = 1;    // link down since t=1 (non-zero sentinel)
  int      rebeginCount = 0;

  SuperviseDecision tick(uint32_t now, int known, bool manualHold, uint32_t msSinceJoin,
                         uint32_t apStations, bool onboarded = true) {
    SuperviseInputs in;
    in.onboarded   = onboarded;
    in.engaged     = engaged;
    in.knownCount  = known;
    in.manualHold  = manualHold;
    in.msSinceJoin = msSinceJoin;
    in.apStations  = apStations;
    in.nowMs       = now;
    in.downSinceMs = downSinceMs;
    in.kickOwed    = kickOwed;
    const SuperviseDecision d = decideSupervise(in);
    kickOwed = d.kickOwed;
    if (d.fireRebegin) ++rebeginCount;
    switch (d.act) {
      case SuperviseAct::Engage: engaged = true; break;
      case SuperviseAct::BowOut: engaged = false; break;
      case SuperviseAct::Drive:      /* stays engaged */ break;
      case SuperviseAct::WaitGrace:  /* nothing */ break;
    }
    return d;
  }
};

// ---- byte-identical guards (must pass on the pre-fix and post-fix logic alike) --------

// Single saved network, never engaged: bow out with NO kick (nothing to fail over to).
static void test_single_network_bowout_no_kick_unchanged() {
  Sim s;
  const SuperviseDecision d = s.tick(9000, /*known=*/1, false, 0, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d.act);
  TEST_ASSERT_FALSE(d.fireRebegin);
  TEST_ASSERT_FALSE(s.kickOwed);
}

// First run / no saved networks: bow out, quiescent.
static void test_first_run_no_networks_quiescent() {
  Sim s;
  const SuperviseDecision d = s.tick(9000, /*known=*/0, false, 0, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d.act);
  TEST_ASSERT_FALSE(d.fireRebegin);
  TEST_ASSERT_FALSE(s.kickOwed);
}

// Two networks, link just dropped: hold for the core's fast-reconnect grace, then engage.
static void test_core_grace_before_engage() {
  Sim s;
  s.downSinceMs = 1000;
  const SuperviseDecision d1 = s.tick(2000, 2, false, 0, 0);   // 1 s down < 8 s grace
  TEST_ASSERT_EQUAL(SuperviseAct::WaitGrace, d1.act);
  const SuperviseDecision d2 = s.tick(9500, 2, false, 0, 0);   // 8.5 s down
  TEST_ASSERT_EQUAL(SuperviseAct::Engage, d2.act);
}

// Engaged and eligible: keep driving the failover cycle.
static void test_engaged_eligible_drives() {
  Sim s;
  s.engaged = true;
  const SuperviseDecision d = s.tick(9000, 2, false, 0, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::Drive, d.act);
}

// ---- the CUM-294 fix: an owed kick is never consumed by a blocked edge ----------------

// SHAPE 1: mid-failover the owner's phone associates to the setup AP (kick correctly
// skipped), the owner forgets down to one saved network and disconnects. The blocked edge
// must NOT be consumed forever - the re-begin fires once the AP client leaves.
static void test_shape1_forget_to_one_after_ap_client() {
  Sim s;
  s.engaged = true;                                            // failing over across 2 nets
  const SuperviseDecision d1 = s.tick(12000, 2, false, 0, /*ap=*/1);
  TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d1.act);
  TEST_ASSERT_FALSE(d1.fireRebegin);                           // correctly skipped
  TEST_ASSERT_TRUE(s.kickOwed);                                // ...but remembered
  const SuperviseDecision d2 = s.tick(13000, /*known=*/1, false, 0, /*ap=*/1);
  TEST_ASSERT_FALSE(d2.fireRebegin);                           // still blocked, still owed
  TEST_ASSERT_TRUE(s.kickOwed);
  const SuperviseDecision d3 = s.tick(14000, 1, false, 0, /*ap=*/0);
  TEST_ASSERT_TRUE(d3.fireRebegin);                            // owed kick finally fires
  TEST_ASSERT_FALSE(s.kickOwed);
  TEST_ASSERT_EQUAL(1, s.rebeginCount);
}

// SHAPE 2 (live-reproduced 2026-09-02): a manual join to a hotspot that then vanished. The
// old bow-out kick required msSinceJoin == 0, which a never-landed join never reached, so
// the kick was consumed forever. msSinceJoin GROWS (nothing re-arms it); once it ages past
// its bounded window the hold releases and the owed kick fires the hand-back to the core.
static void test_shape2_manual_join_died_then_owed_kick_fires() {
  Sim s;
  s.engaged = true;                                          // failing over across 2 nets
  // The owner hit Connect: a manual credential test is in flight (young). The supervisor
  // correctly stands aside AND defers its re-begin edge rather than consuming it.
  const SuperviseDecision d1 = s.tick(12000, /*known=*/2, false, /*msSinceJoin=*/3000, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d1.act);
  TEST_ASSERT_FALSE(d1.fireRebegin);
  TEST_ASSERT_TRUE(s.kickOwed);
  // The joined network never comes up and the list is down to that one entry; msSinceJoin
  // has aged past its window (it grows, it is never pinned). The hold releases.
  const SuperviseDecision d2 = s.tick(40000, /*known=*/1, false, /*msSinceJoin=*/25000, 0);
  TEST_ASSERT_TRUE(d2.fireRebegin);                          // owed kick hands back to core
  TEST_ASSERT_FALSE(s.kickOwed);
  TEST_ASSERT_EQUAL(1, s.rebeginCount);
}

// COUNTER-TEST (the regression the outage-clock version would have shipped): a manual join
// begun LATE in a long outage must keep its full bounded window. The hold is keyed to the
// JOIN clock (msSinceJoin), not the outage age, so the supervisor never stomps the network
// the owner just asked for - even when the link has been down far longer than any window.
static void test_manual_join_late_in_outage_keeps_its_window() {
  Sim s;
  s.downSinceMs = 1;   // link down since t=1 (a very long outage)
  const SuperviseDecision d = s.tick(/*now=*/300000, /*known=*/2, false,
                                     /*msSinceJoin=*/2000, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d.act);   // stands aside, does not engage over it
  TEST_ASSERT_FALSE(d.fireRebegin);
}

// CLASS RULE: whatever blocker deferred the kick (escape-hatch hold, manual join, or a
// setup-AP client), the owed kick fires EXACTLY once when that blocker clears with the
// link still down and a network to hand back. A blocker with no guard here would fail.
static void test_owed_kick_fires_for_every_blocker_class() {
  enum { HOLD = 0, MANUAL = 1, APCLIENT = 2 };
  for (int b = HOLD; b <= APCLIENT; ++b) {
    Sim s;
    s.engaged = true;
    const bool     hold = (b == HOLD);
    const uint32_t mj   = (b == MANUAL) ? 3000u : 0u;
    const uint32_t ap   = (b == APCLIENT) ? 1u : 0u;
    // Blocked engaged->disengaged edge, dropped to one network (nothing to fail over to).
    const SuperviseDecision d1 = s.tick(9000, /*known=*/1, hold, mj, ap);
    TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d1.act);
    TEST_ASSERT_FALSE(d1.fireRebegin);        // deferred
    TEST_ASSERT_TRUE(s.kickOwed);             // remembered
    s.tick(9500, 1, hold, mj, ap);            // still blocked
    TEST_ASSERT_TRUE(s.kickOwed);             // not consumed
    const SuperviseDecision d3 = s.tick(10000, 1, false, 0, 0);   // blocker clears
    TEST_ASSERT_TRUE(d3.fireRebegin);
    TEST_ASSERT_FALSE(s.kickOwed);
    TEST_ASSERT_EQUAL(1, s.rebeginCount);     // exactly once, per blocker class
  }
}

// No-thrash: once the owed kick fires it is not re-issued while the link stays down with a
// single saved network - one hand-back to the core, not a storm of WiFi.begin() calls.
static void test_kick_fires_once_no_thrash() {
  Sim s;
  s.engaged = true;
  s.tick(9000, 1, false, 0, /*ap=*/1);        // blocked edge, owed
  s.tick(10000, 1, false, 0, 0);              // fires once
  TEST_ASSERT_EQUAL(1, s.rebeginCount);
  for (uint32_t now = 11000; now <= 30000; now += 1000)
    s.tick(now, 1, false, 0, 0);
  TEST_ASSERT_EQUAL(1, s.rebeginCount);       // still exactly once
}

// Engaging to drive the failover ourselves makes any owed kick moot (we take the radio).
static void test_engage_clears_owed_kick() {
  Sim s;
  s.engaged = true;
  s.tick(9000, 1, false, 0, /*ap=*/1);        // owe a kick (known=1, AP client)
  TEST_ASSERT_TRUE(s.kickOwed);
  // A second network reappears, nothing blocking, link still down past grace -> engage.
  const SuperviseDecision d = s.tick(10000, /*known=*/2, false, 0, 0);
  TEST_ASSERT_EQUAL(SuperviseAct::Engage, d.act);
  TEST_ASSERT_FALSE(s.kickOwed);
}

// CLASS INVARIANT over the full (engaged, kickOwed, known, blocker) cross-product: a
// re-begin may fire ONLY on the ineligible branch, ONLY when a kick is due (engaged or
// owed, with a network to hand back), and ONLY when nothing is blocking; a due-but-blocked
// kick is always remembered, never dropped; and with no network there is no kick but the
// debt is kept. The `fired > 0` guard proves the sweep is not vacuously passing.
static void test_kick_invariants_over_cross_product() {
  int fired = 0;
  for (int engaged = 0; engaged < 2; ++engaged)
    for (int owed = 0; owed < 2; ++owed)
      for (int known = 0; known < 3; ++known)
        for (int blk = 0; blk < 4; ++blk) {   // 0 none, 1 hold, 2 manual join, 3 AP client
          SuperviseInputs in;
          in.onboarded   = true;
          in.engaged     = engaged;
          in.kickOwed    = owed;
          in.knownCount  = known;
          in.manualHold  = (blk == 1);
          in.msSinceJoin = (blk == 2) ? 3000u : 0u;
          in.apStations  = (blk == 3) ? 1u : 0u;
          in.nowMs       = 30000;
          in.downSinceMs = 1;                 // grace long past
          const SuperviseDecision d = decideSupervise(in);
          const bool blocked = (blk != 0);
          const bool due = (engaged || owed) && known >= 1;
          if (d.fireRebegin) {
            TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d.act);
            TEST_ASSERT_TRUE(due);
            TEST_ASSERT_FALSE(blocked);
            ++fired;
          }
          if (due && blocked) TEST_ASSERT_TRUE(d.kickOwed);      // remembered, not dropped
          if (known == 0 && owed) {                              // no network: keep owing
            TEST_ASSERT_FALSE(d.fireRebegin);
            TEST_ASSERT_TRUE(d.kickOwed);
          }
        }
  TEST_ASSERT_TRUE(fired > 0);
}

// ---- lane E2-NET1: no state searches without a pause ----------------------------------
//
// The loss as the board lived it (two boards, 1 Jan 2027): the core asks for the lost name
// on every channel, 2.84 s a time, and starts the next try the moment the last one found
// nothing, for as long as its auto reconnect is on. This is that radio, the core's rule and
// the tick of src/net/wifi_link.cpp around the two real machines (decideSupervise and, with
// several networks, WifiPolicy), so a test can count what the setup network has left.

static constexpr uint32_t kTickMs   = 100;
static constexpr uint32_t kSearchMs = 2840;    // one name on all channels, measured
static constexpr uint32_t kScanMs   = 4200;    // every name on all channels (up to 300 ms each)
static constexpr uint32_t kMinuteMs = 60000;

struct Loss {
  // the world
  int      known       = 1;
  int      home        = 0;            // which saved network the device was on
  bool     hidden      = false;        // ...and it does not tell its name
  bool     hiddenNear  = false;        // a stranger's network without a name is in reach
  bool     onboarded   = true;
  bool     hold        = false;        // the setup network is published
  uint32_t apStations  = 0;
  uint32_t asksEveryMs = 0;            // ...and how often the page in the phone asks something; 0 = never
  uint32_t joinedAtMs  = 0;            // a manual join began then; 0 = none
  bool     netUp       = false;        // the home network is on the air
  int      refusals    = 0;            // ...but it turns this many tries away first
  int      refusedWith = 203;          // the driver's reason for that
  bool     memoryOk    = true;         // setup_ap may start the setup network
  bool     apUp        = true;
  bool     apStarts    = true;         // the radio can start it
  // the radio and the core
  bool     autoReconnect = true;       // as wifi_portal::begin() leaves it
  bool     busy          = false;
  bool     scanning      = false;      // the search at hand is a scan for every name
  uint32_t busyUntil     = 0;
  bool     linked        = false;
  std::string asking     = "net0";     // the name in the driver's settings
  std::vector<uint32_t> starts;        // when each search began
  std::vector<uint32_t> rounds;        // ...and, with several networks, each scan for all of them
  uint64_t busyMs        = 0;
  // the seam's own state
  bool     engaged = false, kickOwed = false, rest = false, unsaved = false, joinRefused = false;
  uint8_t  quickTries = 0;
  uint32_t downSinceMs = 0, searchedMs = 0, toldMs = 0, reconciledMs = 0, askedMs = 0;
  nimbus::wifi::ApQuiet apQuiet;
  uint32_t apQuietMs = 0;
  LinkNote note = LinkNote::None;
  std::vector<LinkNote> lines;         // what the log got
  WifiPolicy policy;
  bool     evDisc = false;
  int      reason = 0;
  uint32_t now = 0;

  static std::string name(int i) { return "net" + std::to_string(i); }
  void search(uint32_t forMs, bool scan) {
    busy = true;
    scanning = scan;
    busyUntil = now + forMs;
    starts.push_back(now);
  }
  // The link goes (or the device starts without its network): the core is already searching.
  void lose(uint32_t at) {
    now = at;
    linked = false;
    asking = name(home);
    search(kSearchMs, false);
  }
  // saveAndConnect() and cancelSetupHold(): the owner asks for the home network by hand.
  void askByHand() {
    hold = false;
    autoReconnect = true;
    asking = name(home);
    joinedAtMs = now;
    busy = false;
    search(kSearchMs, false);
  }
  // publishSetupNetwork(): a try in flight ends by itself.
  void publish() {
    joinedAtMs = 0;
    hold = true;
    engaged = false;
    autoReconnect = false;
  }
  void endOfSearch() {
    busy = false;
    if (scanning) {
      std::vector<nimbus::wifi::ScanHit> hits;
      nimbus::wifi::ScanHit h;
      h.ssid = "Neighbour";
      h.rssi = -40;
      hits.push_back(h);
      h.ssid = hidden ? "" : name(home);      // the driver lists it with an empty name
      if (netUp) hits.push_back(h);
      h.ssid = "";
      if (hiddenNear) hits.push_back(h);
      policy.noteScanResults(hits, now);
      return;
    }
    const bool heard = netUp && asking == name(home);
    if (heard && refusals == 0) { linked = true; return; }
    if (heard) --refusals;
    evDisc = true;
    reason = heard ? refusedWith : 201;
    if (autoReconnect) search(kSearchMs, false);
  }
  void say(LinkNote n) {
    if (!nimbus::wifi::tellNow(n, note, now - toldMs)) return;
    note = n;
    toldMs = now;
    if (n != LinkNote::None) lines.push_back(n);
  }
  void drive(bool begin, bool held) {
    if (begin) {
      policy.reset();
      std::vector<nimbus::wifi::KnownNet> nets((size_t)known);
      for (int i = 0; i < known; ++i) nets[(size_t)i].ssid = name(i);
      policy.setKnown(nets);
      autoReconnect = false;
      busy = false;                           // engage() drops the join in flight
      engaged = true;
      rest = false;
    }
    nimbus::wifi::Inputs in;
    in.nowMs = now;
    in.apStations = held;
    in.scanBusy = busy && scanning;
    in.knownCount = known;
    in.disconnected = evDisc && !begin;
    in.lastReason = reason;
    const nimbus::wifi::Action a = policy.tick(in);
    if (a.kind == nimbus::wifi::Act::StartScan) {
      search(kScanMs, true);
      rounds.push_back(now);
      searchedMs = now ? now : 1;
    }
    if (a.kind == nimbus::wifi::Act::Join) { asking = a.ssid; search(kSearchMs, false); }
    if (policy.state() == nimbus::wifi::LinkState::Unreachable) say(LinkNote::Failover);
  }
  uint32_t sinceJoin() const { return joinedAtMs ? now - joinedAtMs + 1 : 0; }
  SuperviseInputs inputs() const {
    SuperviseInputs in;
    in.onboarded   = onboarded;
    in.engaged     = engaged;
    in.knownCount  = known;
    in.unsaved     = unsaved;
    in.manualHold  = hold;
    in.msSinceJoin = sinceJoin();
    in.apStations  = apStations;
    in.apQuietMs   = apQuietMs;
    in.nowMs       = now ? now : 1;
    in.downSinceMs = downSinceMs;
    in.kickOwed    = kickOwed;
    in.searchedMs  = searchedMs;
    in.lastReason  = reason;
    in.quickTries  = quickTries;
    return in;
  }
  // rebeginBootSlot(): the driver takes no new settings while a try is running.
  void rebegin() {
    searchedMs = now ? now : 1;
    if (busy) return;
    if (known) asking = name(0);
    search(kSearchMs, false);
  }
  // The setup network's own rule, asked by main.cpp every 3 s.
  void reconcile() {
    if (now - reconciledMs < 3000) return;
    reconciledMs = now;
    nimbus::wifi::SetupApInputs ap;
    ap.orchestrator   = true;
    ap.apAddressed    = apUp;
    ap.onboarded      = onboarded;
    ap.msSinceJoin    = sinceJoin();
    ap.joinRefused    = joinRefused;
    ap.failoverActive = engaged && (policy.state() == nimbus::wifi::LinkState::Scanning ||
                                    policy.state() == nimbus::wifi::LinkState::Joining);
    ap.memoryOk       = memoryOk;
    const nimbus::wifi::SetupApAct act = nimbus::wifi::decideSetupAp(ap);
    if (act == nimbus::wifi::SetupApAct::RestoreAp) apUp = apStarts;
    if (act == nimbus::wifi::SetupApAct::ProtectAp) publish();
  }
  void tick() {
    if (busy) busyMs += kTickMs;
    if (busy && (int32_t)(now - busyUntil) >= 0) endOfSearch();
    if (linked) return;
    if (downSinceMs == 0) { downSinceMs = now ? now : 1; unsaved = known == 0; }
    const bool asks = apStations != 0 && asksEveryMs != 0 && now - askedMs >= asksEveryMs;
    if (asks) askedMs = now;
    apQuietMs = apQuiet.tick(apStations, asks, now);
    const SuperviseDecision d = decideSupervise(inputs());
    kickOwed = d.kickOwed;
    quickTries = d.quickTries;
    joinRefused = d.joinRefused;
    if (d.act == SuperviseAct::BowOut) {
      engaged = false;
      rest = d.rest;
      autoReconnect = !d.rest;
      say(d.note);
      if (d.fireRebegin) rebegin();
    } else if (d.act != SuperviseAct::WaitGrace) {
      drive(d.act == SuperviseAct::Engage, d.roundHeld);
    }
    evDisc = false;
    reconcile();
  }
  void run(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !linked; t += kTickMs, now += kTickMs) tick();
  }
  // The home network is back: how long until the device is on it (`within` at most).
  uint32_t backAfter(uint32_t within) {
    netUp = true;
    const uint32_t returned = now;
    run(within);
    return linked ? now - returned : 0xFFFFFFFFu;
  }
  // The shortest time between two starts from `fromMs` on (0xFFFFFFFF: fewer than two).
  uint32_t tightest(uint32_t fromMs) const { return tightestOf(starts, fromMs); }
  static uint32_t tightestOf(const std::vector<uint32_t>& began, uint32_t fromMs) {
    uint32_t gap = 0xFFFFFFFFu, last = 0;
    for (uint32_t s : began) {
      if (s < fromMs) continue;
      if (last && s - last < gap) gap = s - last;
      last = s;
    }
    return gap;
  }
  int startsIn(uint32_t fromMs, uint32_t toMs) const {
    int n = 0;
    for (uint32_t s : starts) n += s >= fromMs && s < toMs;
    return n;
  }
};

static constexpr uint32_t kLostAt = 1000;
// One more search and the ticks around it, on top of a pause.
static constexpr uint32_t kFoundMs = kSearchMs + 3 * kTickMs;
// Somebody is on the setup network and the page has had no request for this long.
static constexpr uint32_t kQuietMs = 3 * kMinuteMs;
// The failover's longest pause and the longest round after it: a scan, then five names.
static constexpr uint32_t kFailoverMs = 5 * kMinuteMs + kScanMs + 5 * (kSearchMs + kTickMs) + 500;

// The board's case: setup finished, one network saved, and it is gone.
static void test_one_network_setup_finished_searches_with_a_pause() {
  Loss l;
  l.lose(kLostAt);
  l.run(10 * kMinuteMs);
  TEST_ASSERT_TRUE(l.starts.size() > 10);                        // it does not give up
  TEST_ASSERT_TRUE(l.tightest(kLostAt + 8000 + kTickMs) >= 29000);
}

// Setup not finished, but the network was joined once (or the device restarted in it), so
// no join is being watched and setup_ap has nothing to end.
static void test_one_network_setup_unfinished_searches_with_a_pause() {
  Loss l;
  l.onboarded = false;
  l.lose(kLostAt);
  l.run(10 * kMinuteMs);
  TEST_ASSERT_TRUE(l.starts.size() > 10);
  TEST_ASSERT_TRUE(l.tightest(kLostAt + 8000 + kTickMs) >= 29000);
}

// THE class rule, over every state the tick knows: saved networks 0 to 5, setup finished or
// not, the setup network published or not, somebody on it or not, a manual join that never
// lands or none, memory for the setup network or none, a hidden network of a stranger or none,
// a phone that uses the page or one that only is there. Past the grace (and a manual join's own
// window) the radio is in use for under a tenth of every ten minutes, and unless the setup
// network is published or its page in use the search never ends.
static void test_no_state_searches_without_a_pause() {
  int states = 0;
  uint64_t dearest[6] = {};
  for (int known = 0; known <= 5; ++known)
    for (int bits = 0; bits < 128; ++bits) {
      Loss l;
      l.known = known;
      l.onboarded = bits & 1;
      l.hold = bits & 2;
      l.apStations = (bits & 4) ? 1 : 0;
      l.joinedAtMs = (bits & 8) ? kLostAt : 0;
      l.memoryOk = !(bits & 16);
      l.hiddenNear = bits & 32;
      l.asksEveryMs = (bits & 64) ? 3000 : 0;
      l.lose(kLostAt);
      l.run(40000);                            // the grace, a manual join's 30 s, one search
      for (int part = 0; part < 6; ++part) {
        const uint64_t before = l.busyMs;
        l.run(10 * kMinuteMs);
        const uint64_t busy = l.busyMs - before;
        char where[80];
        snprintf(where, sizeof where, "known=%d state=%d part=%d busy=%lu ms", known, bits, part,
                 (unsigned long)busy);
        // With a hidden network in reach every saved name is asked for, each round: four and
        // five names take more than a tenth of the first ten minutes (15 % with five).
        const bool longRounds = l.hiddenNear && known > 3 && part == 0;
        TEST_ASSERT_TRUE_MESSAGE(busy <= (longRounds ? 90000 : kMinuteMs), where);
        if (busy > dearest[known]) dearest[known] = busy;
        if (l.hold || (l.apStations && l.asksEveryMs))
          TEST_ASSERT_TRUE_MESSAGE(busy == 0, where);        // no search at all
        else
          TEST_ASSERT_TRUE_MESSAGE(busy > 0, where);         // and never for good
      }
      ++states;
    }
  TEST_ASSERT_EQUAL(768, states);
  for (int known = 0; known <= 5; ++known) {
    char line[64];
    snprintf(line, sizeof line, "%d saved, the dearest ten minutes: %lu ms", known,
             (unsigned long)dearest[known]);
    TEST_MESSAGE(line);
  }
}

// How soon the device is back: the network returns at any moment of the loss. One saved
// network: found within 30 s in the first ten minutes, within 60 s later (the search that
// finds it takes its 2.84 s on top, and the last tick).
static void test_one_network_is_found_soon_after_it_returns() {
  for (int onboarded = 0; onboarded < 2; ++onboarded)
    for (uint32_t back = 500; back < 30 * kMinuteMs; back += 7300) {
      Loss l;
      l.onboarded = onboarded;
      l.lose(kLostAt);
      l.run(back);
      const uint32_t allowed = back < 10 * kMinuteMs - 30000 ? 30000 : 60000;
      TEST_ASSERT_TRUE(l.backAfter(2 * kMinuteMs) <= allowed + kFoundMs);
    }
}

// The network is on the air again but turns the first tries away (a router that is still
// starting): a few more tries 5 s apart, then the schedule again. Not so for a network that
// only ever refuses (its password was changed): four early tries a loss, no more.
static void test_a_network_that_refuses_is_asked_again_soon() {
  for (int reason : {2, 4, 15, 200, 202, 203, 205})
    for (int refusals = 1; refusals <= 4; ++refusals)
      for (uint32_t away : {100000u, 20 * kMinuteMs}) {
        Loss l;
        l.lose(kLostAt);
        l.run(away);
        l.refusals = refusals;
        l.refusedWith = reason;
        const uint32_t first = away < 10 * kMinuteMs ? 30000 : 60000;
        TEST_ASSERT_TRUE(l.backAfter(10 * kMinuteMs) <= first + refusals * (5000 + kTickMs) + kFoundMs);
      }
  Loss changed;
  changed.lose(kLostAt);
  changed.run(100000);
  changed.refusals = 1000000;
  changed.refusedWith = 15;
  const uint32_t from = changed.now;
  TEST_ASSERT_EQUAL(0xFFFFFFFFu, changed.backAfter(60 * kMinuteMs));
  TEST_ASSERT_TRUE(changed.startsIn(from, changed.now) <= 20 + 50 + 4);
  // It was away again in between: the early tries are there again.
  changed.netUp = false;
  changed.run(2 * kMinuteMs);
  changed.refusals = 3;
  TEST_ASSERT_TRUE(changed.backAfter(10 * kMinuteMs) <= 60000 + 3 * (5000 + kTickMs) + kFoundMs);
}

// A network without a name on the air among several saved ones: no scan shows which it is, so
// a round asks for the saved names it did not see, whether setup was finished or not.
static void test_a_hidden_network_among_several_is_found() {
  for (int onboarded = 0; onboarded < 2; ++onboarded)
    for (int known = 2; known <= 5; ++known)
      for (int home = 0; home < known; ++home)
        for (uint32_t away : {500u, 90000u, 30 * kMinuteMs}) {
          Loss l;
          l.onboarded = onboarded;
          l.known = known;
          l.home = home;
          l.hidden = true;
          l.lose(kLostAt);
          l.run(away);
          TEST_ASSERT_TRUE(l.backAfter(20 * kMinuteMs) <= kFailoverMs);
        }
}

// millis() starts again at 0 after 49.7 days. A loss that begins just before, and one that
// lasts longer than that: the search goes on and the device comes back as at any other time.
static void test_the_search_goes_on_when_the_clock_wraps() {
  for (uint32_t before : {100u, 5000u, 20000u, 10 * kMinuteMs})
    for (int known = 1; known <= 2; ++known)
      for (uint32_t away : {1000u, 25000u, 15 * kMinuteMs, 40 * kMinuteMs}) {
        Loss l;
        l.known = known;
        l.lose(0u - before);
        l.reconciledMs = l.now;
        l.run(away);
        TEST_ASSERT_TRUE(l.backAfter(20 * kMinuteMs) <= (known == 1 ? 60000 + kFoundMs : kFailoverMs));
      }
  Loss l;                                      // the last 20 min of the 49.7 days, and 30 more
  l.downSinceMs = kLostAt;
  l.reason = 201;
  l.now = l.downSinceMs - 20 * kMinuteMs;
  l.searchedMs = l.reconciledMs = l.now;
  for (int part = 0; part < 40; ++part) {      // at the wrap the 8 s grace comes once more
    const size_t before = l.starts.size();
    l.run(kMinuteMs + 8000 + 2 * kTickMs);
    TEST_ASSERT_TRUE(l.starts.size() > before);
  }
  TEST_ASSERT_TRUE(l.backAfter(2 * kMinuteMs) <= 60000 + kFoundMs);
}

// The radio's share over an hour of loss, and in its dearest ten minutes.
static void test_radio_share_over_an_hour_of_loss() {
  Loss l;
  l.lose(kLostAt);
  l.run(10 * kMinuteMs);
  const uint64_t first = l.busyMs;
  l.run(50 * kMinuteMs);
  char line[96];
  snprintf(line, sizeof line, "one network: first 10 min %lu ms, the hour %lu ms",
           (unsigned long)first, (unsigned long)l.busyMs);
  TEST_MESSAGE(line);
  // The 8 s grace is the core's; the rest of the first ten minutes stays under a tenth.
  TEST_ASSERT_TRUE(first <= 11000 + (10 * kMinuteMs) / 10);
  TEST_ASSERT_TRUE(l.busyMs * 15 <= uint64_t(60) * kMinuteMs);     // under 7 % of the hour
  Loss two;
  two.known = 2;
  two.lose(kLostAt);
  two.run(60 * kMinuteMs);
  snprintf(line, sizeof line, "two networks: the hour %lu ms", (unsigned long)two.busyMs);
  TEST_MESSAGE(line);
  TEST_ASSERT_TRUE(two.busyMs * 40 <= uint64_t(60) * kMinuteMs);   // today's schedule
  // ...with its first pause of 30 s: the 60 s between rounds are for a phone that is there.
  TEST_ASSERT_TRUE(Loss::tightestOf(two.rounds, kLostAt) < 30000 + kScanMs + 1000);
}

// A short blip stays the core's own business: until the grace is over nobody else touches
// the station, whatever is saved.
static void test_quick_reconnect_of_the_core_is_untouched() {
  for (int known = 1; known <= 3; ++known) {
    Loss l;
    l.known = known;
    l.lose(kLostAt);
    l.run(4000);
    TEST_ASSERT_TRUE(l.autoReconnect);
    TEST_ASSERT_FALSE(l.engaged);
    TEST_ASSERT_EQUAL(0, (int)l.searchedMs);
    TEST_ASSERT_EQUAL(0, (int)l.lines.size());
    l.netUp = true;
    l.run(kSearchMs + 2 * kTickMs);
    TEST_ASSERT_TRUE(l.linked);
  }
}

// A phone joins the setup network in the middle of the loss and its page asks something now and
// then: from the next moment no search begins, for as long as it stays, and one comes at once
// when it has gone.
static void test_no_search_while_a_phone_uses_the_page() {
  for (int known = 1; known <= 3; ++known)
    for (uint32_t at = 20000; at < 60000; at += 1700) {
      Loss l;
      l.known = known;
      l.lose(kLostAt);
      l.run(at);
      l.apStations = 1;
      l.asksEveryMs = at % 3400 ? 3000 : kQuietMs - 1000;   // an open page, and a slow reader
      const uint32_t joined = l.now;
      l.run(15 * kMinuteMs);
      TEST_ASSERT_EQUAL(0, l.startsIn(joined, l.now));
      TEST_ASSERT_TRUE(l.lines.back() == LinkNote::PhoneOnAp);
      l.apStations = 0;
      const uint32_t left = l.now;
      l.run(1000);
      TEST_ASSERT_EQUAL(1, l.startsIn(left, l.now));
    }
}

// The first clock of that rule: from the first one's coming, or from the last request.
static void test_the_quiet_time_of_the_setup_network() {
  nimbus::wifi::ApQuiet q;
  TEST_ASSERT_EQUAL(0, (int)q.tick(0, false, 5000));
  TEST_ASSERT_EQUAL(0, (int)q.tick(0, true, 6000));        // the page over the home network
  TEST_ASSERT_EQUAL(0, (int)q.tick(1, false, 10000));      // somebody comes
  TEST_ASSERT_EQUAL(4000, (int)q.tick(1, false, 14000));
  TEST_ASSERT_EQUAL(5000, (int)q.tick(2, false, 15000));   // a second phone changes nothing
  TEST_ASSERT_EQUAL(0, (int)q.tick(2, true, 16000));       // a request
  TEST_ASSERT_EQUAL(9000, (int)q.tick(1, false, 25000));
  TEST_ASSERT_EQUAL(0, (int)q.tick(0, false, 26000));
  TEST_ASSERT_EQUAL(0, (int)q.tick(1, false, 90000));      // and comes back: from the start
  TEST_ASSERT_EQUAL(2000, (int)q.tick(1, false, 92000));
  nimbus::wifi::ApQuiet wrap;                              // millis() starts again at 0
  TEST_ASSERT_EQUAL(0, (int)wrap.tick(1, true, 0u - 1000u));
  TEST_ASSERT_EQUAL(1001, (int)wrap.tick(1, false, 0));    // (0 counts as 1)
  TEST_ASSERT_EQUAL(3000, (int)wrap.tick(1, false, 2000));
  TEST_ASSERT_EQUAL(0, (int)wrap.tick(1, true, 0));
  TEST_ASSERT_EQUAL(499, (int)wrap.tick(1, false, 500));
}

// After a power cut the router starts later than the device, and a phone that once used the
// setup network joins it by itself and stays, without a request to the page. For three minutes
// nobody searches; then one search every 60 s, and the device is back on its network at most
// 3 min and 63 s after the phone came, whenever the router is there.
static void test_a_quiet_phone_does_not_keep_the_device_offline() {
  for (int onboarded = 0; onboarded < 2; ++onboarded)
    for (uint32_t joins : {3000u, 20000u, 55000u, 9 * kMinuteMs, 25 * kMinuteMs})
      for (uint32_t back = 0; back < 14 * kMinuteMs; back += 11300) {
        Loss l;
        l.onboarded = onboarded;
        l.lose(kLostAt);
        l.run(joins);
        l.apStations = 1;
        const uint32_t came = l.now;
        l.run(back);
        const uint32_t quiet = back < kQuietMs ? kQuietMs - back : 0;
        TEST_ASSERT_TRUE(l.backAfter(10 * kMinuteMs) <= quiet + kMinuteMs + kFoundMs);
        // The core's own quick tries end 8 s after the loss; a try in flight ends by itself.
        const uint32_t from = joins < 8000 ? kLostAt + 8000 + kSearchMs + kTickMs : came;
        TEST_ASSERT_EQUAL(0, l.startsIn(from, came + kQuietMs));
      }
  Loss l;
  l.lose(kLostAt);
  l.run(20000);
  l.apStations = 1;
  l.run(kQuietMs);
  const uint32_t from = l.now;
  l.run(60 * kMinuteMs);
  TEST_ASSERT_TRUE(l.tightest(from) >= kMinuteMs);              // also in the first ten minutes
  TEST_ASSERT_TRUE(l.startsIn(from, l.now) >= 59);              // and it does not give up
}

// A request to the page stops the searches for another three minutes, each time, also while a
// round with several networks runs; then they go on.
static void test_a_request_to_the_page_stops_the_search_for_three_minutes() {
  for (int known = 1; known <= 3; ++known)
    for (uint32_t at = 0; at < 2 * kMinuteMs; at += 2300) {
      Loss l;
      l.known = known;
      l.lose(kLostAt);
      l.run(20000);
      l.apStations = 1;
      l.run(kQuietMs + 5 * kMinuteMs + at);
      TEST_ASSERT_TRUE(l.startsIn(20000 + kQuietMs, l.now) > 0);
      for (int again = 0; again < 2; ++again) {
        l.asksEveryMs = 1;                                      // one request
        l.run(kTickMs);
        l.asksEveryMs = 0;
        const uint32_t asked = l.now;
        l.run(kQuietMs - 2 * kTickMs);
        TEST_ASSERT_EQUAL(0, l.startsIn(asked, l.now));
      }
      l.run(1000);
      TEST_ASSERT_EQUAL(1, l.startsIn(l.now - 1200, l.now));
    }
}

// Several saved networks and a quiet phone: the same rounds with their growing pauses, but never
// two within 60 s, and the device finds home, hidden or not.
static void test_several_networks_with_a_quiet_phone() {
  for (int known = 2; known <= 5; ++known)
    for (int home : {0, known - 1})
      for (int hidden = 0; hidden < 2; ++hidden)
        for (uint32_t away : {1000u, 4 * kMinuteMs, 30 * kMinuteMs}) {
          Loss l;
          l.known = known;
          l.home = home;
          l.hidden = hidden;
          l.hiddenNear = hidden;
          l.lose(kLostAt);
          l.run(20000);
          l.apStations = 1;
          const uint32_t came = l.now;
          l.run(away);
          const uint32_t quiet = away < kQuietMs ? kQuietMs - away : 0;
          TEST_ASSERT_TRUE(l.backAfter(20 * kMinuteMs) <= quiet + kFailoverMs);
          TEST_ASSERT_EQUAL(0, l.startsIn(came, came + kQuietMs));
          TEST_ASSERT_TRUE(Loss::tightestOf(l.rounds, came) >= kMinuteMs);
        }
  Loss l;
  l.known = 2;
  l.lose(kLostAt);
  l.run(20000);
  l.apStations = 1;
  const uint32_t from = l.now + kQuietMs;
  l.run(kQuietMs + 60 * kMinuteMs);
  int rounds = 0;
  for (uint32_t r : l.rounds) rounds += r >= from;
  TEST_ASSERT_TRUE(rounds >= 13 && rounds <= 16);               // 60, 60, 120, 240, 300 s ...
  TEST_ASSERT_TRUE(l.lines.back() == LinkNote::Failover);
}

// What a quiet phone does not change: nothing is searched while the setup network is published,
// or quiet after a wrong password in an unfinished setup; a join by hand has the radio for
// itself; and a network that refuses gets its one try a minute, no early ones.
static void test_a_quiet_phone_does_not_wake_what_must_be_silent() {
  for (int known = 1; known <= 3; ++known) {
    Loss published;
    published.known = known;
    published.apStations = 1;
    published.lose(kLostAt);
    published.run(10 * kMinuteMs);
    published.publish();
    const uint32_t from = published.now;
    published.run(60 * kMinuteMs);
    TEST_ASSERT_EQUAL(0, published.startsIn(from, published.now));
    TEST_ASSERT_TRUE(published.lines.back() == LinkNote::Published);

    Loss wrong;
    wrong.onboarded = false;
    wrong.known = known;
    wrong.apStations = 1;
    wrong.netUp = true;
    wrong.refusals = 1000000;
    wrong.refusedWith = 15;
    wrong.now = kLostAt;
    wrong.askByHand();
    wrong.run(40000);
    TEST_ASSERT_TRUE(wrong.hold);
    const uint32_t ended = wrong.now;
    wrong.run(60 * kMinuteMs);
    TEST_ASSERT_EQUAL(0, wrong.startsIn(ended, wrong.now));

    for (int onboarded = 0; onboarded < 2; ++onboarded) {
      SuperviseInputs in;                                       // from the device's own screen
      in.onboarded   = onboarded;
      in.knownCount  = known;
      in.apStations  = 1;
      in.apQuietMs   = 10 * kMinuteMs;
      in.downSinceMs = 1;
      in.searchedMs  = 1;
      in.nowMs       = 20 * kMinuteMs;
      for (uint32_t since = 1; since < (onboarded ? 20000u : 35000u); since += 500) {
        in.msSinceJoin = since;
        const SuperviseDecision d = decideSupervise(in);
        TEST_ASSERT_EQUAL(SuperviseAct::BowOut, d.act);
        TEST_ASSERT_FALSE(d.fireRebegin);
      }
    }
  }
  Loss refusing;
  refusing.apStations = 1;
  refusing.netUp = true;
  refusing.refusals = 1000000;
  refusing.refusedWith = 203;
  refusing.lose(kLostAt);
  refusing.run(30 * kMinuteMs);
  TEST_ASSERT_TRUE(refusing.startsIn(kLostAt + kQuietMs, refusing.now) >= 26);
  TEST_ASSERT_TRUE(refusing.tightest(kLostAt + kQuietMs) >= kMinuteMs);
}

// A network the owner asked for by hand keeps the core's endless tries for as long as the
// page waits for it, whatever the state.
static void test_manual_join_keeps_its_window() {
  for (int onboarded = 0; onboarded < 2; ++onboarded)
    for (uint32_t phone = 0; phone < 2; ++phone) {
      Loss l;
      l.onboarded = onboarded;
      l.apStations = phone;
      l.lose(kLostAt);
      l.run(5 * kMinuteMs);
      l.askByHand();
      l.run(29000);
      TEST_ASSERT_TRUE(l.autoReconnect);
      TEST_ASSERT_TRUE(l.startsIn(l.joinedAtMs, l.now) >= 10);
      l.run(2000 + kSearchMs);
      TEST_ASSERT_FALSE(l.autoReconnect);      // the window is over
      TEST_ASSERT_FALSE(l.hold);               // and nobody has published the setup network
    }
}

// A wrong password while setup is not finished: about 30 s of tries, then the setup network has
// the radio for itself until the owner does something, for every reason the driver gives.
static void test_wrong_password_in_setup_leaves_the_setup_network_quiet() {
  for (int reason : {2, 15, 202, 204, 205})
    for (int known = 1; known <= 3; ++known)
      for (uint32_t phone = 0; phone < 2; ++phone) {
        Loss l;
        l.onboarded = false;
        l.known = known;
        l.apStations = phone;
        l.netUp = true;
        l.refusals = 1000000;
        l.refusedWith = reason;
        l.now = kLostAt;
        l.askByHand();
        l.run(40000);
        TEST_ASSERT_TRUE(l.hold);
        l.apStations = 0;                      // also when the phone has gone
        const uint32_t from = l.now;
        l.run(60 * kMinuteMs);
        TEST_ASSERT_EQUAL(0, l.startsIn(from, l.now));
      }
}

// The same 30 s without an answer because the network is away: after "Publish" and "Resume", or
// a join by hand, the search goes on with its pauses and the device comes back. Also when the
// setup network can't be protected: too little memory to start it, or the radio does not.
static void test_unfinished_setup_goes_on_when_the_network_is_away() {
  for (int known = 1; known <= 3; ++known)
    for (int published = 0; published < 2; ++published)
      for (int trouble = 0; trouble < 3; ++trouble)
        for (uint32_t away : {40000u, 3 * kMinuteMs, 20 * kMinuteMs}) {
          char where[80];
          snprintf(where, sizeof where, "known=%d published=%d trouble=%d away=%lu", known, published,
                   trouble, (unsigned long)away);
          Loss l;
          l.onboarded = false;
          l.known = known;
          l.memoryOk = trouble != 1;
          l.apUp = l.apStarts = trouble != 2;
          l.lose(kLostAt);
          l.run(kMinuteMs);
          if (published) { l.publish(); l.run(kMinuteMs); }
          l.askByHand();
          l.run(away);
          TEST_ASSERT_FALSE_MESSAGE(l.hold, where);
          const uint64_t before = l.busyMs;
          l.run(10 * kMinuteMs);
          TEST_ASSERT_TRUE_MESSAGE(l.busyMs - before <= kMinuteMs, where);
          const uint32_t back = l.backAfter(60 * kMinuteMs);
          TEST_ASSERT_TRUE_MESSAGE(back <= (known == 1 ? 60000 + kFoundMs : kFailoverMs), where);
        }
}

// Once the search goes on, a try that is turned away (the router is still starting) does not
// end it: only the join itself is judged.
static void test_a_late_refusal_does_not_silence_an_unfinished_setup() {
  for (int known = 1; known <= 2; ++known) {
    Loss l;
    l.onboarded = false;
    l.known = known;
    l.lose(kLostAt);
    l.run(kMinuteMs);
    l.askByHand();
    l.run(3 * kMinuteMs);
    l.refusals = 7;
    l.refusedWith = 2;
    TEST_ASSERT_TRUE(l.backAfter(60 * kMinuteMs) != 0xFFFFFFFFu);
    TEST_ASSERT_FALSE(l.hold);
  }
}

// Published: silent until "Resume" or a join, for hours, also when something (the page's own
// search, a console command) has armed the core again: one try at most.
static void test_published_setup_network_stays_silent() {
  for (int known = 0; known <= 3; ++known) {
    Loss l;
    l.known = known;
    l.hold = true;
    l.now = kLostAt;
    l.autoReconnect = false;                   // as publishSetupNetwork() leaves it
    l.run(kTickMs);
    TEST_ASSERT_FALSE(l.autoReconnect);        // from the first tick: no grace for the core
    l.run(2 * 60 * kMinuteMs);
    TEST_ASSERT_EQUAL(0, (int)l.starts.size());
    l.autoReconnect = true;
    l.search(kSearchMs, false);
    l.run(10 * kMinuteMs);
    TEST_ASSERT_EQUAL(1, (int)l.starts.size());
  }
}

// The only saved network is forgotten while the device is on it, and then goes away: "the
// device won't rejoin it after a restart", says the page, so until then it is looked for like
// a saved one (the core did so without end). Forgotten after the loss, or never joined: silence.
static void test_forgotten_network_is_looked_for_until_a_restart() {
  Loss inUse;
  inUse.known = 0;
  inUse.lose(kLostAt);
  inUse.run(3 * kMinuteMs);
  TEST_ASSERT_TRUE(inUse.tightest(kLostAt + 8000 + kTickMs) >= 29000);
  TEST_ASSERT_TRUE(inUse.backAfter(2 * kMinuteMs) <= 30000 + kFoundMs);
  Loss later;
  later.lose(kLostAt);
  later.run(3 * kMinuteMs);
  later.known = 0;
  const uint32_t from = later.now + kSearchMs;
  later.run(60 * kMinuteMs);
  TEST_ASSERT_EQUAL(0, later.startsIn(from, later.now));
}

// Several networks and a setup that was never finished: the same failover as after setup, but
// not while a join is being watched (setup_ap ends a refused one within 33 s).
static void test_several_networks_in_an_unfinished_setup() {
  Sim s;
  TEST_ASSERT_EQUAL(SuperviseAct::WaitGrace, s.tick(2000, 2, false, 0, 0, false).act);
  TEST_ASSERT_EQUAL(SuperviseAct::Engage, s.tick(9000, 2, false, 0, 0, false).act);
  TEST_ASSERT_EQUAL(SuperviseAct::Drive, s.tick(9250, 2, false, 0, 0, false).act);
  Sim watched;
  for (uint32_t since = 1; since < 34000; since += 500)
    TEST_ASSERT_EQUAL(SuperviseAct::BowOut, watched.tick(9000 + since, 2, false, since, 0, false).act);
  TEST_ASSERT_EQUAL(SuperviseAct::Engage, watched.tick(45000, 2, false, 36000, 0, false).act);
}

// A phone that joins the setup network and leaves it again all day: a line a minute at most.
static void test_a_restless_phone_does_not_fill_the_log() {
  Loss l;
  l.lose(kLostAt);
  for (int i = 0; i < 360; ++i) {
    l.apStations = i & 1;
    l.run(10000);
  }
  TEST_ASSERT_TRUE(l.lines.size() <= 61);
  l.apStations = 1;
  l.run(2 * kMinuteMs);
  TEST_ASSERT_TRUE(l.lines.back() == LinkNote::PhoneOnAp);   // the last word is the true one
  // It stays and asks nothing: one line says that the search goes on, and no more come.
  l.run(2 * kMinuteMs);
  TEST_ASSERT_TRUE(l.lines.back() == LinkNote::SearchLater);
  const size_t told = l.lines.size();
  l.run(60 * kMinuteMs);
  TEST_ASSERT_EQUAL((int)told, (int)l.lines.size());
}

// A phone that comes to the setup network and goes again all the time (weak signal, an old
// password in its memory): each time it goes, the next search waits until the last one is as old
// as it must be for one network, 30 s, later 60 s, however many networks are saved.
static void test_a_restless_phone_does_not_speed_up_the_search() {
  for (int known = 1; known <= 5; ++known)
    for (uint32_t period : {1000u, 4000u, 10000u, 30000u, 70000u}) {
      Loss l;
      l.known = known;
      l.lose(kLostAt);
      l.run(12000);                            // the core's own quick tries, or the first round
      uint64_t busy[2] = {};
      for (int part = 0; part < 2; ++part) {
        const uint64_t before = l.busyMs;
        const uint32_t from = l.now;
        for (uint32_t t = 0; t < 10 * kMinuteMs; t += period) {
          l.apStations = 0;
          l.run(period / 2);
          l.apStations = 1;
          l.run(period / 2);
        }
        busy[part] = l.busyMs - before;
        char where[96];
        snprintf(where, sizeof where, "known=%d period=%lu part=%d busy=%lu ms", known,
                 (unsigned long)period, part, (unsigned long)busy[part]);
        const uint32_t pace = part ? kMinuteMs : 30000;
        // (the second ten minutes of the walk begin 12 s before the later pace does)
        const std::vector<uint32_t>& began = known > 1 ? l.rounds : l.starts;
        TEST_ASSERT_TRUE_MESSAGE(Loss::tightestOf(began, from + (part ? kMinuteMs : 0)) >= pace, where);
        TEST_ASSERT_TRUE_MESSAGE(busy[part] <= (part ? 60000u : 90000u), where);
      }
      l.apStations = 0;                        // it has gone for good: the wait is no longer than that
      const uint32_t left = l.now;
      l.run(kMinuteMs + kTickMs);
      TEST_ASSERT_TRUE(l.startsIn(left, l.now) >= 1);
      TEST_ASSERT_TRUE(l.backAfter(20 * kMinuteMs) <= kFailoverMs);
    }
}

// The same wait after a join by hand that came right after a round: the core's own tries for it
// end after 30 s all the same, and the next round comes.
static void test_a_wait_for_the_next_round_gives_the_core_no_more_time() {
  for (int known = 2; known <= 5; ++known)
    for (uint32_t lostFor : {5 * kMinuteMs, 20 * kMinuteMs})
      for (uint32_t after = 0; after < 40000; after += 1300) {
        Loss l;
        l.known = known;
        l.lose(kLostAt);
        l.run(lostFor);
        const size_t rounds = l.rounds.size();
        while (l.rounds.size() == rounds) l.run(kTickMs);
        l.run(after);
        l.askByHand();
        l.run(31000);
        TEST_ASSERT_FALSE(l.autoReconnect);
        l.run(kMinuteMs);
        TEST_ASSERT_TRUE(l.rounds.back() > l.joinedAtMs);
      }
}

// The log: one line a change of state, none a search; every line is one line of plain ASCII.
static void test_the_log_gets_one_line_per_change() {
  Loss one;
  one.lose(kLostAt);
  one.run(60 * kMinuteMs);
  TEST_ASSERT_EQUAL(2, (int)one.lines.size());
  TEST_ASSERT_TRUE(one.lines[0] == LinkNote::SearchSoon);
  TEST_ASSERT_TRUE(one.lines[1] == LinkNote::SearchLater);
  Loss two;
  two.known = 2;
  two.lose(kLostAt);
  two.run(60 * kMinuteMs);
  TEST_ASSERT_EQUAL(1, (int)two.lines.size());
  TEST_ASSERT_TRUE(two.lines[0] == LinkNote::Failover);
  for (LinkNote n : {LinkNote::SearchSoon, LinkNote::SearchLater, LinkNote::Failover,
                     LinkNote::PhoneOnAp, LinkNote::Published}) {
    const char* line = linkNoteLine(n);
    TEST_ASSERT_TRUE(std::strncmp(line, "[net] ", 6) == 0);
    for (const char* c = line; *c; ++c) TEST_ASSERT_TRUE(*c >= 0x20 && *c < 0x7F);
  }
  TEST_ASSERT_EQUAL_STRING("", linkNoteLine(LinkNote::None));
  // The lines name the schedule: they change with it or this fails.
  const SuperviseInputs in;
  const nimbus::wifi::PolicyCfg cfg;
  TEST_ASSERT_EQUAL(30000u, in.searchSoonMs);
  TEST_ASSERT_EQUAL(60000u, in.searchLaterMs);
  TEST_ASSERT_EQUAL(180000u, in.apQuietHoldMs);
  TEST_ASSERT_EQUAL(30000u, cfg.unreachableFirstMs);
  TEST_ASSERT_EQUAL(300000u, cfg.unreachableMaxMs);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_single_network_bowout_no_kick_unchanged);
  RUN_TEST(test_first_run_no_networks_quiescent);
  RUN_TEST(test_core_grace_before_engage);
  RUN_TEST(test_engaged_eligible_drives);
  RUN_TEST(test_shape1_forget_to_one_after_ap_client);
  RUN_TEST(test_shape2_manual_join_died_then_owed_kick_fires);
  RUN_TEST(test_manual_join_late_in_outage_keeps_its_window);
  RUN_TEST(test_owed_kick_fires_for_every_blocker_class);
  RUN_TEST(test_kick_fires_once_no_thrash);
  RUN_TEST(test_engage_clears_owed_kick);
  RUN_TEST(test_kick_invariants_over_cross_product);
  RUN_TEST(test_one_network_setup_finished_searches_with_a_pause);
  RUN_TEST(test_one_network_setup_unfinished_searches_with_a_pause);
  RUN_TEST(test_no_state_searches_without_a_pause);
  RUN_TEST(test_one_network_is_found_soon_after_it_returns);
  RUN_TEST(test_a_network_that_refuses_is_asked_again_soon);
  RUN_TEST(test_a_hidden_network_among_several_is_found);
  RUN_TEST(test_the_search_goes_on_when_the_clock_wraps);
  RUN_TEST(test_radio_share_over_an_hour_of_loss);
  RUN_TEST(test_quick_reconnect_of_the_core_is_untouched);
  RUN_TEST(test_no_search_while_a_phone_uses_the_page);
  RUN_TEST(test_the_quiet_time_of_the_setup_network);
  RUN_TEST(test_a_quiet_phone_does_not_keep_the_device_offline);
  RUN_TEST(test_a_request_to_the_page_stops_the_search_for_three_minutes);
  RUN_TEST(test_several_networks_with_a_quiet_phone);
  RUN_TEST(test_a_quiet_phone_does_not_wake_what_must_be_silent);
  RUN_TEST(test_manual_join_keeps_its_window);
  RUN_TEST(test_wrong_password_in_setup_leaves_the_setup_network_quiet);
  RUN_TEST(test_unfinished_setup_goes_on_when_the_network_is_away);
  RUN_TEST(test_a_late_refusal_does_not_silence_an_unfinished_setup);
  RUN_TEST(test_published_setup_network_stays_silent);
  RUN_TEST(test_forgotten_network_is_looked_for_until_a_restart);
  RUN_TEST(test_several_networks_in_an_unfinished_setup);
  RUN_TEST(test_a_restless_phone_does_not_fill_the_log);
  RUN_TEST(test_a_restless_phone_does_not_speed_up_the_search);
  RUN_TEST(test_a_wait_for_the_next_round_gives_the_core_no_more_time);
  RUN_TEST(test_the_log_gets_one_line_per_change);
  return UNITY_END();
}
