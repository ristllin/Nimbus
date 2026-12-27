#include <unity.h>

#include <cstdint>
#include <cstdio>

// The pure policy behind CUM-447's low-memory verify deferral: the reason token +
// number decision, and the bounded self-retry backoff. Host-testable because the
// header carries no Arduino/hardware dependency (the device seam in
// provider_verify.cpp owns the per-provider clocks and the hardware calls).
#include "../../src/agent/provider_verify_retry.h"
// CUM-537 gate: the workspace probe's queue and its yield-to-a-turn fetch, driven
// through the same fake-exec seam the device wires to WiFiClientSecure.
#include "../../src/agent/workspace_probe.h"
#include "nimbus/orch/model_refresh.h"   // the refresh queue a deferred verify feeds (HFM)

#include <string>
#include <vector>

using agent::provider_verify::DeferralAsk;
using agent::provider_verify::DeferralEnd;
using agent::provider_verify::DeferralRetry;
using agent::provider_verify::deferralEndFor;
using agent::provider_verify::nextRefreshAsk;
using agent::provider_verify::deferReason;
using agent::provider_verify::WorkspaceProbeQueue;
using agent::provider_verify::FetchIo;
using agent::provider_verify::ProbeGate;
using agent::provider_verify::FetchResult;
using agent::provider_verify::SyncOutcome;

void setUp() {}
void tearDown() {}

static const uint32_t kFloor = 8000;   // mirrors VERIFY_MIN_MAX8

// ---- the status token: below the gate -> "low-memory", the number rides along ----
// The class, not one instance: EVERY block strictly under the floor defers with the
// low-memory token; everything at/above it does not. A new gate value with no matching
// guard would make this fail.
static void test_defer_reason_is_the_class_not_a_point() {
  for (uint32_t max8 = 0; max8 < kFloor; max8 += 500) {
    TEST_ASSERT_EQUAL_STRING("low-memory", deferReason(max8, kFloor));
  }
  // The exact boundary and above are sufficient: no deferral, empty token.
  TEST_ASSERT_EQUAL_STRING("", deferReason(kFloor, kFloor));
  for (uint32_t max8 = kFloor; max8 < kFloor + 40000; max8 += 1000) {
    TEST_ASSERT_EQUAL_STRING("", deferReason(max8, kFloor));
  }
}

// ---- the backoff grows 2, 4, 8, 16 min then holds at the 16 min cap --------------
static void test_backoff_sequence_is_bounded_and_capped() {
  DeferralRetry r;
  const uint32_t kFirst = DeferralRetry::kFirstDelayMs;   // 2 min
  const uint32_t kMax   = DeferralRetry::kMaxDelayMs;     // 16 min
  TEST_ASSERT_EQUAL_UINT32(120000u, kFirst);
  TEST_ASSERT_EQUAL_UINT32(960000u, kMax);

  uint32_t now = 1000;
  r.onDeferred(now);
  TEST_ASSERT_EQUAL_UINT32(kFirst, r.delayMs);
  TEST_ASSERT_EQUAL_UINT32(now + kFirst, r.nextAtMs);

  uint32_t prev = r.delayMs;
  // Ten more consecutive deferrals: each step at most doubles, never shrinks, never
  // passes the cap, and once at the cap it stays there.
  for (int i = 0; i < 10; ++i) {
    now += r.delayMs;
    r.onDeferred(now);
    TEST_ASSERT_TRUE_MESSAGE(r.delayMs >= prev, "backoff must never shrink");
    TEST_ASSERT_TRUE_MESSAGE(r.delayMs <= 2u * prev, "backoff at most doubles");
    TEST_ASSERT_TRUE_MESSAGE(r.delayMs <= kMax, "backoff never exceeds the cap");
    prev = r.delayMs;
  }
  TEST_ASSERT_EQUAL_UINT32(kMax, r.delayMs);   // saturated at the cap
}

// A fresh arm (after a clear) restarts at the first delay, not wherever it saturated.
static void test_clear_resets_the_streak() {
  DeferralRetry r;
  uint32_t now = 5000;
  for (int i = 0; i < 6; ++i) { r.onDeferred(now); now += r.delayMs; }
  TEST_ASSERT_EQUAL_UINT32(DeferralRetry::kMaxDelayMs, r.delayMs);
  r.clear();
  TEST_ASSERT_FALSE(r.armed);
  TEST_ASSERT_EQUAL_UINT32(0u, r.delayMs);
  r.onDeferred(now);
  TEST_ASSERT_EQUAL_UINT32(DeferralRetry::kFirstDelayMs, r.delayMs);   // back to 2 min
}

// ---- due(): fires only when armed, past the backoff, and the device is free ------
static void test_due_respects_backoff_and_gates() {
  DeferralRetry r;
  const uint32_t t0 = 100000;
  // Not armed -> never due.
  TEST_ASSERT_FALSE(r.due(t0, /*inTurn=*/false, /*online=*/true, /*busy=*/false));

  r.onDeferred(t0);
  const uint32_t fire = r.nextAtMs;
  // Before the backoff elapses: not due even when the device is idle and online.
  TEST_ASSERT_FALSE(r.due(fire - 1, false, true, false));
  // At/after the backoff, device free: due.
  TEST_ASSERT_TRUE(r.due(fire, false, true, false));
  TEST_ASSERT_TRUE(r.due(fire + 60000, false, true, false));
}

// The three gates that must hold the retry back even when the backoff is due.
static void test_due_is_skipped_during_a_turn_offline_or_busy() {
  DeferralRetry r;
  const uint32_t t0 = 200000;
  r.onDeferred(t0);
  const uint32_t fire = r.nextAtMs;
  TEST_ASSERT_TRUE(r.due(fire, false, true, false));         // baseline: would fire
  TEST_ASSERT_FALSE(r.due(fire, /*inTurn=*/true,  true,  false));  // a turn holds the TLS slot
  TEST_ASSERT_FALSE(r.due(fire, false, /*online=*/false, false));  // no network
  TEST_ASSERT_FALSE(r.due(fire, false, true, /*busy=*/true));      // a verify already queued
}

// ---- stuckFor(): the Memory health line only after the window ---------------------
static void test_stuck_window_tracks_the_first_defer_not_the_last() {
  DeferralRetry r;
  const uint32_t t0 = 300000;
  const uint32_t win = 1200000;   // 20 min, mirrors kStuckWindowMs
  r.onDeferred(t0);
  TEST_ASSERT_FALSE(r.stuckFor(t0, win));
  TEST_ASSERT_FALSE(r.stuckFor(t0 + win - 1, win));
  // Later deferrals in the same streak must NOT reset the "since first" clock.
  r.onDeferred(t0 + 130000);
  r.onDeferred(t0 + 400000);
  TEST_ASSERT_TRUE(r.stuckFor(t0 + win, win));
  // Once cleared, it is no longer stuck.
  r.clear();
  TEST_ASSERT_FALSE(r.stuckFor(t0 + win + 1000000, win));
}

// ---- router prices after an upgrade (per-model prices, 2026-10 bench) -------------
// Boot arms ONE Cumulo verify: it starts only with a verified Cumulo key and no router
// price stored, waits when storage cannot tell yet, and is done otherwise (every
// combination below); it fires no sooner than its delay and never during a turn or
// offline (the pump skips it while a verify holds the slot), is done once started or
// no longer wanted, and a start that failed (or could not tell) is retried on a slow
// clock a few times.
static void test_router_price_refill_once_after_boot() {
  using agent::provider_verify::RouterPriceRefill;
  using Next = RouterPriceRefill::Next;
  // price state: -1 cannot tell yet, 0 stored, 1 none stored
  TEST_ASSERT_EQUAL((int)Next::Start, (int)RouterPriceRefill::decide(true, true, 1));
  TEST_ASSERT_EQUAL((int)Next::Later, (int)RouterPriceRefill::decide(true, true, -1));
  TEST_ASSERT_EQUAL((int)Next::Done, (int)RouterPriceRefill::decide(true, true, 0));
  for (int8_t state = -1; state <= 1; ++state) {   // no key, or not verified: never
    TEST_ASSERT_EQUAL((int)Next::Done, (int)RouterPriceRefill::decide(false, true, state));
    TEST_ASSERT_EQUAL((int)Next::Done, (int)RouterPriceRefill::decide(true, false, state));
    TEST_ASSERT_EQUAL((int)Next::Done, (int)RouterPriceRefill::decide(false, false, state));
  }
  RouterPriceRefill r;
  TEST_ASSERT_FALSE(r.due(1000000, false, true));   // never armed: never due
  const uint32_t boot = 0xFFFF0000u;   // across the millis() wrap
  r.arm(boot, 150000);
  TEST_ASSERT_FALSE(r.due(boot + 149999, false, true));
  TEST_ASSERT_TRUE(r.due(boot + 150000, false, true));
  TEST_ASSERT_FALSE(r.due(boot + 150000, true, true));    // a turn runs
  TEST_ASSERT_FALSE(r.due(boot + 150000, false, false));  // offline
  r.startFailed(boot + 150000);
  TEST_ASSERT_FALSE(r.due(boot + 150001, false, true));
  TEST_ASSERT_TRUE(r.due(boot + 150000 + RouterPriceRefill::kRetryMs, false, true));
  r.startFailed(boot + 400000);
  r.startFailed(boot + 600000);   // the third failed start: given up for this boot
  TEST_ASSERT_FALSE(r.armed);
  r.arm(boot, 0);
  TEST_ASSERT_TRUE(r.due(boot, false, true));
  r.done();   // started (or no longer wanted): once per boot
  TEST_ASSERT_FALSE(r.due(boot + 10000000, false, true));
}

// ---- CUM-537 gate: the probe queue never loses a request ---------------------------
// (a) The pump used to clear the queued flag AFTER creating the worker; a worker that
// failed fast (low memory) and re-armed in between had its retry wiped. With the
// generation queue the pump writes nothing after the start: the worker's re-arm
// stands, two minutes out, with one try spent.
static void test_probe_rearm_before_the_starter_returns_is_kept() {
  WorkspaceProbeQueue q;
  q.request(1000, 0);
  TEST_ASSERT_TRUE(q.due(1000));
  const uint32_t gen = q.generation();   // the pump starts the worker...
  // ...which fails fast on its own task before the pump's next statement.
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry, (int)q.rearm(gen, 1001, true));
  TEST_ASSERT_TRUE(q.queued());
  TEST_ASSERT_FALSE(q.due(1002));
  TEST_ASSERT_EQUAL_UINT32(1001 + WorkspaceProbeQueue::kRetryMs, q.nextAt());
  TEST_ASSERT_EQUAL_UINT8(1, q.tries());
}

// Lane E2-FIX650, item 114: Refresh and Check on the Connectors page took 71 to 199 s when a page was loading at the moment
// of the start. The worker needs 24,576 B, the start was refused, and each refusal cost 2 minutes and one of three tries.
// The pump looks for the room now, once a second, and spends nothing while it waits.
static void test_fix650_a_start_waits_for_its_room_and_spends_no_try() {
  using Room = WorkspaceProbeQueue::Room;
  WorkspaceProbeQueue q;
  q.request(1000, 0);
  const uint32_t gen = q.generation();
  TEST_ASSERT_EQUAL((int)Room::Began, (int)q.look(gen, false));   // the one log line of this wait
  for (int s = 1; s < 5; ++s) TEST_ASSERT_EQUAL((int)Room::Wait, (int)q.look(gen, false));
  TEST_ASSERT_TRUE_MESSAGE(q.due(6000), "still due: the next look is a second away, not two minutes");
  TEST_ASSERT_EQUAL((int)Room::Start, (int)q.look(gen, true));
  TEST_ASSERT_EQUAL_UINT8(0, q.tries());
  // The room is there at once: no wait at all. A later step of the same sweep that finds none waits afresh.
  TEST_ASSERT_EQUAL((int)Room::Start, (int)q.look(gen, true));
  TEST_ASSERT_EQUAL((int)Room::Began, (int)q.look(gen, false));
}

// Two minutes without room: the start is tried as before, and its own refusal counts as before (three tries, then the slow
// clock). A new press begins its own wait.
static void test_fix650_a_wait_for_room_ends() {
  using Room = WorkspaceProbeQueue::Room;
  WorkspaceProbeQueue q;
  q.request(0, 0);
  uint32_t gen = q.generation();
  int waited = 0;
  while (q.look(gen, false) != Room::Start) TEST_ASSERT_TRUE(++waited <= WorkspaceProbeQueue::kRoomLooks);
  TEST_ASSERT_EQUAL(120, waited);
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry, (int)q.rearm(gen, 120000, true));
  TEST_ASSERT_EQUAL((int)Room::Began, (int)q.look(gen, false));
  for (int s = 0; s < 100; ++s) q.look(gen, false);
  q.request(300000, 0);
  gen = q.generation();
  waited = 0;
  while (q.look(gen, false) != Room::Start) ++waited;
  TEST_ASSERT_EQUAL_MESSAGE(120, waited, "a new press has its own two minutes");
}

// The pump asks before it starts, by the two figures the start itself is refused for. A pin: the seam is Arduino-only.
static void test_fix650_the_pump_looks_before_it_starts() {
  FILE* f = std::fopen("src/agent/provider_verify.cpp", "rb");
  TEST_ASSERT_NOT_NULL(f);
  std::string src(400000, 0);
  src.resize(std::fread(&src[0], 1, src.size(), f));
  std::fclose(f);
  const size_t two = src.find("  pumpDiscoverySlowClock(now);");
  const size_t look = src.find("if (!roomForDiscovery(gen)) return false;", two);
  const size_t start = src.find("if (!startTask(\"mistral\", /*wsOnly=*/true))", two);
  TEST_ASSERT_TRUE(two != std::string::npos && look != std::string::npos && start != std::string::npos && look < start);
  const size_t room = src.find("static bool roomForDiscovery(uint32_t gen) {");
  const std::string body = src.substr(room, src.find("\n}\n", room) - room);
  TEST_ASSERT_TRUE(body.find("spawnVerdict(kVerifyStackBytes, freeB, false)") != std::string::npos);
  TEST_ASSERT_TRUE(body.find("VERIFY_MIN_MAX8") != std::string::npos);
}

// (b) A save made while a fetch runs (the listing predates it) stays queued after
// that fetch lands; the fetch settles only the generation it read.
static void test_probe_save_during_a_fetch_stays_queued() {
  WorkspaceProbeQueue q;
  q.request(0, 0);
  const uint32_t gen = q.generation();   // the fetch begins
  q.request(5000, 0);                    // the owner saves a connector meanwhile
  q.served(gen);                         // the earlier fetch lands
  TEST_ASSERT_TRUE(q.queued());
  TEST_ASSERT_TRUE(q.due(5000));
  q.served(q.generation());              // the next fetch answers the save
  TEST_ASSERT_FALSE(q.queued());
}

// (c) The last try's drop never drops a save made after that try began, and a
// newer save keeps its own fresh clock instead of inheriting the retry spacing.
static void test_probe_drop_never_drops_a_newer_save() {
  WorkspaceProbeQueue q;
  q.request(0, 0);
  uint32_t gen = q.generation();
  for (int i = 0; i < WorkspaceProbeQueue::kMaxTries - 1; i++)
    TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry, (int)q.rearm(gen, 10, true));
  const uint32_t lastTry = q.generation();
  q.request(20, 0);   // a save lands while the last try runs
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Newer, (int)q.rearm(lastTry, 30, true));
  TEST_ASSERT_TRUE(q.queued());
  TEST_ASSERT_TRUE(q.due(30));            // the save's clock, not +2 min
  TEST_ASSERT_EQUAL_UINT8(0, q.tries());
  // Tries belong to their generation: those spent on an older request (including
  // the late write of a rearm that raced a save) never count for a newer one.
  WorkspaceProbeQueue r;
  r.request(0, 0);
  const uint32_t g0 = r.generation();
  r.rearm(g0, 1, true);
  r.rearm(g0, 2, true);                 // two tries spent on g0
  r.request(3, 0);                      // a save: a new generation
  TEST_ASSERT_EQUAL_UINT8(0, r.tries());
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Newer, (int)r.rearm(g0, 4, true));
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry, (int)r.rearm(r.generation(), 5, true));
  TEST_ASSERT_EQUAL_UINT8(1, r.tries());   // the save's first try, not g0's third
  // Exhausting the save's own tries drops it, and only then.
  gen = q.generation();
  for (int i = 0; i < WorkspaceProbeQueue::kMaxTries - 1; i++) q.rearm(gen, 40, true);
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Dropped, (int)q.rearm(gen, 50, true));
  TEST_ASSERT_FALSE(q.queued());
  // A running turn defers without spending a try, however often it happens.
  q.request(60, 0);
  gen = q.generation();
  for (int i = 0; i < 10; i++)
    TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry, (int)q.rearm(gen, 70, false));
  TEST_ASSERT_EQUAL_UINT8(0, q.tries());
  TEST_ASSERT_TRUE(q.queued());
}

// ---- CUM-537 gate: the probe gives the work slot back to a turn ---------------------
// The probe used to check for a turn only before taking the single TLS work slot,
// then hold it through the whole ~300 KB body; a turn that started meanwhile failed
// with "tls work-slot busy" and failed over to another provider. Now a turn seen
// after the connect or before any read aborts the fetch, the slot is released, the
// attempt reads "a turn is running" and re-arms two minutes out without a try spent.
struct FakeExec {
  int turnAtRead = -1;           // the read call index from which a turn is in flight
  bool turnBeforeConnect = false;
  bool turnAfterConnect = false;
  int reads = 0, closes = 0, acquires = 0, releases = 0;
  bool connected = false;
  uint32_t connectCostMs = 0;    // how long the connect itself takes
  std::vector<std::string> chunks;   // what successive reads return; then closed
  uint32_t ms = 0;
  bool turn() const {
    if (turnBeforeConnect) return true;
    if (connected && turnAfterConnect) return true;
    return turnAtRead >= 0 && reads >= turnAtRead;
  }
  FetchIo io() {
    FetchIo io;
    io.turnInFlight = [this] { return turn(); };
    io.connect = [this] { ms += connectCostMs; connected = true; return true; };
    io.read = [this](char* dst, size_t want) -> int {
      const int i = reads++;
      if (i >= (int)chunks.size()) return -1;
      const std::string& c = chunks[(size_t)i];
      const size_t n = c.size() < want ? c.size() : want;
      memcpy(dst, c.data(), n);
      return (int)n;
    };
    io.close = [this] { closes++; connected = false; };
    io.nowMs = [this] { return ms; };
    io.idle = [this] { ms += 2; };
    return io;
  }
  ProbeGate gate() {
    ProbeGate g;
    g.lowMemory = [] { return false; };
    g.turnInFlight = [this] { return turn(); };
    g.acquireSlot = [this] { acquires++; return true; };
    g.releaseSlot = [this] { releases++; };
    return g;
  }
};

static void test_probe_fetch_yields_to_a_turn_mid_body() {
  FakeExec f;
  f.chunks = {"HTTP/1.0 200 OK\r\n\r\n{\"items\":[", "{\"name\":\"gcal\"}", "]}"};
  f.turnAtRead = 1;   // the owner's message arrives after the first chunk
  FetchIo io = f.io();
  char buf[256];
  size_t len = 0;
  TEST_ASSERT_EQUAL((int)FetchResult::TurnStarted, (int)fetchBody(io, buf, sizeof buf, 25000, true, len));
  TEST_ASSERT_EQUAL(1, f.reads);    // stopped before the second read
  TEST_ASSERT_EQUAL(1, f.closes);
  // The whole attempt: the slot is released once, and the reason defers without a try.
  FakeExec g;
  g.chunks = f.chunks;
  g.turnAtRead = 1;
  FetchIo gio = g.io();
  const char* why = attemptProbe(g.gate(), [&] {
    char b[256];
    size_t n = 0;
    return fetchBody(gio, b, sizeof b, 25000, true, n) == FetchResult::TurnStarted
               ? SyncOutcome::TurnStarted : SyncOutcome::Landed;
  });
  TEST_ASSERT_EQUAL_STRING("a turn is running", why);
  TEST_ASSERT_FALSE(agent::provider_verify::countsAsTry(why));
  TEST_ASSERT_EQUAL(1, g.acquires);
  TEST_ASSERT_EQUAL(1, g.releases);
  WorkspaceProbeQueue q;
  q.request(0, 0);
  TEST_ASSERT_EQUAL((int)WorkspaceProbeQueue::Rearm::Retry,
                    (int)q.rearm(q.generation(), 100, agent::provider_verify::countsAsTry(why)));
  TEST_ASSERT_EQUAL_UINT32(100 + WorkspaceProbeQueue::kRetryMs, q.nextAt());
  TEST_ASSERT_EQUAL_UINT8(0, q.tries());
}

static void test_probe_fetch_checks_right_after_the_connect() {
  FakeExec f;
  f.chunks = {"HTTP/1.0 200 OK\r\n\r\n{}"};
  f.turnAfterConnect = true;
  FetchIo io = f.io();
  char buf[64];
  size_t len = 0;
  TEST_ASSERT_EQUAL((int)FetchResult::TurnStarted, (int)fetchBody(io, buf, sizeof buf, 25000, true, len));
  TEST_ASSERT_EQUAL(0, f.reads);    // not one body byte read
  TEST_ASSERT_EQUAL(1, f.closes);
  // A turn already running never takes the slot at all.
  FakeExec b;
  b.turnBeforeConnect = true;
  bool synced = false;
  TEST_ASSERT_EQUAL_STRING("a turn is running",
                           attemptProbe(b.gate(), [&] { synced = true; return SyncOutcome::Landed; }));
  TEST_ASSERT_FALSE(synced);
  TEST_ASSERT_EQUAL(0, b.acquires);
}

// The owner-initiated verify (yieldToTurn off) and an undisturbed probe read the
// whole body; the byte cap and the deadline still bound it, each reported as such,
// and the body's time budget starts after the connect (a slow connect never eats it).
// Lane E2-C1: with a sink, an answer far larger than the buffer streams through it whole, in
// order, never Truncated; a turn still stops it at the next read.
static void test_probe_fetch_streams_through_a_small_buffer_with_a_sink() {
  FakeExec f;
  f.chunks = {"HTTP/1.0 200 OK\r\n\r\n", std::string(300, 'a'), std::string(300, 'b')};
  FetchIo io = f.io();
  std::string got;
  io.sink = [&got](const char* p, size_t n) { got.append(p, n); };
  char buf[320];   // smaller than the whole answer: without a sink it would Truncate
  size_t len = 0;
  TEST_ASSERT_EQUAL((int)FetchResult::Ok, (int)fetchBody(io, buf, sizeof buf, 25000, true, len));
  TEST_ASSERT_EQUAL(19 + 600, (int)len);
  TEST_ASSERT_EQUAL_STRING(("HTTP/1.0 200 OK\r\n\r\n" + std::string(300, 'a') + std::string(300, 'b')).c_str(), got.c_str());
  TEST_ASSERT_EQUAL(1, f.closes);
}

// Review of E2-C1: a streamed answer is bounded by bytes too (as the model-list read is): past
// sinkMax the read stops as Truncated and the connection is closed.
static void test_probe_fetch_sink_is_bounded_by_bytes() {
  FakeExec f;
  for (int i = 0; i < 50; ++i) f.chunks.push_back(std::string(300, '['));
  FetchIo io = f.io();
  size_t got = 0;
  io.sink = [&got](const char*, size_t n) { got += n; };
  io.sinkMax = 1000;
  char buf[320];
  size_t len = 0;
  TEST_ASSERT_EQUAL((int)FetchResult::Truncated, (int)fetchBody(io, buf, sizeof buf, 25000, true, len));
  TEST_ASSERT_TRUE(got <= 1000);
  TEST_ASSERT_TRUE(f.reads < 10);
  TEST_ASSERT_EQUAL(1, f.closes);
}

static void test_probe_fetch_reads_the_body_and_stays_bounded() {
  FakeExec f;
  f.chunks = {"HTTP/1.0 200 OK\r\n\r\n", "{\"items\":[]}"};
  f.turnAtRead = 0;   // a turn runs, but this is the manual verify: no yield
  FetchIo io = f.io();
  char buf[64];
  size_t len = 0;
  TEST_ASSERT_EQUAL((int)FetchResult::Ok, (int)fetchBody(io, buf, sizeof buf, 25000, false, len));
  TEST_ASSERT_EQUAL_STRING("HTTP/1.0 200 OK\r\n\r\n{\"items\":[]}", buf);
  TEST_ASSERT_EQUAL(1, f.closes);
  FakeExec big;
  big.chunks = {std::string(100, 'x')};
  FetchIo bio = big.io();
  char small[16];
  TEST_ASSERT_EQUAL((int)FetchResult::Truncated, (int)fetchBody(bio, small, sizeof small, 25000, true, len));
  TEST_ASSERT_EQUAL(15, (int)len);
  TEST_ASSERT_EQUAL(0, (int)small[15]);
  TEST_ASSERT_EQUAL(1, big.closes);
  FakeExec slow;   // the peer sends nothing: the deadline ends it, reported as such
  slow.connectCostMs = 20000;   // a 20 s connect does not eat the 100 ms body budget
  FetchIo sio = slow.io();
  sio.read = [](char*, size_t) { return 0; };
  TEST_ASSERT_EQUAL((int)FetchResult::Deadline, (int)fetchBody(sio, buf, sizeof buf, 100, true, len));
  TEST_ASSERT_TRUE(slow.ms >= 20100);
  TEST_ASSERT_EQUAL(0, (int)len);
  TEST_ASSERT_EQUAL(1, slow.closes);
  // A connect that fails opens nothing, so nothing is closed.
  FakeExec down;
  FetchIo dio = down.io();
  dio.connect = [] { return false; };
  TEST_ASSERT_EQUAL((int)FetchResult::ConnectFailed, (int)fetchBody(dio, buf, sizeof buf, 100, true, len));
  TEST_ASSERT_EQUAL(0, down.closes);
}


// ---- row 43: re-arm on heap recovery, and the CUM-575 refresh retry ------------

// A deferral re-arms on RECOVERY: once the resting largest block is back at the
// floor, the retry is due on the next pump pass instead of minutes later on the
// backoff clock - but not inside the 30 s gap after the deferral, not during a turn,
// offline or busy, and only once per deferral.
static void test_recovery_rearms_once_per_deferral() {
  DeferralRetry r;
  const uint32_t t0 = 1000;
  TEST_ASSERT_FALSE(r.dueOnRecovery(t0, false, true, false, 20000, kFloor));   // nothing deferred
  r.onDeferred(t0);
  const uint32_t ok = t0 + DeferralRetry::kRecoverGapMs;
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok - 1, false, true, false, 20000, kFloor));   // inside the gap
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok, false, true, false, kFloor - 1, kFloor));  // still low
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok, true, true, false, 20000, kFloor));        // a turn
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok, false, false, false, 20000, kFloor));      // offline
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok, false, true, true, 20000, kFloor));        // busy
  TEST_ASSERT_TRUE(r.dueOnRecovery(ok, false, true, false, kFloor, kFloor));
  TEST_ASSERT_FALSE(r.due(ok, false, true, false));   // the backoff alone was not due yet
  r.onRecoveryFired();
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok + 60000, false, true, false, 20000, kFloor));   // once
  // A new low-memory deferral re-arms the recovery trigger; a verdict clears it all.
  r.onDeferred(ok + 1000);
  TEST_ASSERT_TRUE(r.dueOnRecovery(ok + 1000 + DeferralRetry::kRecoverGapMs, false, true, false, 20000, kFloor));
  r.clear();
  TEST_ASSERT_FALSE(r.dueOnRecovery(ok + 999999, false, true, false, 20000, kFloor));
}

// Absence of thrash: a resting block hovering at the floor for an hour (every pump
// pass sees it recover, every attempt defers again at the spawn gate) gives at most
// one attempt per 30 s gap, and the backoff never resets to its first step.
static void test_hovering_heap_never_storms_verifies() {
  DeferralRetry r;
  uint32_t now = 0;
  r.onDeferred(now);
  int attempts = 0;
  for (; now < 3600000u; now += 1000) {   // the pump's 1 s cadence
    const uint32_t resting = (now / 1000) % 2 ? kFloor + 500 : kFloor - 500;
    const bool rec = r.dueOnRecovery(now, false, true, false, resting, kFloor);
    if (!rec && !r.due(now, false, true, false)) continue;
    if (rec) r.onRecoveryFired();
    ++attempts;
    r.onDeferred(now);   // the attempt deferred again (low memory at the gate)
  }
  TEST_ASSERT_TRUE_MESSAGE(attempts <= 3600 / 30 + 1, "a hovering heap stormed the verify");
  TEST_ASSERT_TRUE(attempts > 0);
  TEST_ASSERT_EQUAL_UINT32(DeferralRetry::kMaxDelayMs, r.delayMs);   // backed off to the cap
}

// CUM-575: a low-memory deferral arms the retry for EVERY provider, a verified one
// included (a verify is how the model list and router prices refresh, and that
// refresh used to be dropped for good on a loaded device); the number for the badge
// is stored only when the badge shows it (provider not verified).
static void test_low_memory_defer_retries_verified_providers_too() {
  using agent::provider_verify::onLowMemoryDefer;
  TEST_ASSERT_TRUE(onLowMemoryDefer(true).armRetry);
  TEST_ASSERT_TRUE(onLowMemoryDefer(false).armRetry);
  TEST_ASSERT_FALSE(onLowMemoryDefer(true).storeNumber);
  TEST_ASSERT_TRUE(onLowMemoryDefer(false).storeNumber);
}

// HFM review, HIGH: Lumi's resting largest block (7,156 B) never reaches the full verify's
// 8,000 B, so every verify defers and the deferral retry fires at 2, 4, 8, 16, 16... min for
// good. Each deferral asks for the model list. The exact loop, three hours of it, for a key
// already verified: the list is refreshed ONCE (the hour holds a deferral's ask, and the
// refresh that lands ends the deferral), and the retry is disarmed after it.
static void test_a_deferred_verify_on_lumis_heap_refreshes_the_list_once() {
  using nimbus::orch::ModelRefreshQueue;
  DeferralRetry retry;
  ModelRefreshQueue q;
  int refreshes = 0, deferrals = 0;
  auto deferNow = [&](uint32_t now) {   // the memory gate refused the verify (7,156 < 8,000)
    ++deferrals;
    retry.onDeferred(now);
    const DeferralAsk a = nextRefreshAsk(retry, /*wasVerified=*/true);
    if (a != DeferralAsk::None) q.request("cumulo", true, now, a == DeferralAsk::Forced);
  };
  deferNow(150000);   // the boot router-price refill (or one Verify press) arms it
  for (uint32_t now = 151000; now < 3u * 3600u * 1000u; now += 1000) {
    if (retry.due(now, false, true, false)) deferNow(now);
    if (const char* due = q.due(false, true, false, true, now)) {
      q.started(due, now);
      ++refreshes;
      q.finished(due, false, now + 3000);   // the list GET answered 200 and the list was stored
      if (deferralEndFor(/*refreshOnly=*/true, /*result=*/1) == DeferralEnd::Streak) retry.endStreak();
    }
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, refreshes, "a deferral loop refetched the list");
  TEST_ASSERT_FALSE(retry.armed);
  TEST_ASSERT_EQUAL(1, deferrals);
}

// A key NOT verified yet (just saved: the web marks it -1) may see another list: the FIRST
// deferral of its streak forces the refresh past the hour; a verified key's asks keep the hour.
// A refresh that does not answer 200 (no list) ends nothing; a refused key ends everything.
static void test_a_new_key_forces_the_refresh_and_only_a_200_ends_the_deferral() {
  using agent::provider_verify::deferralRefreshAsk;
  TEST_ASSERT_TRUE(deferralRefreshAsk(false, 0) == DeferralAsk::Forced);
  TEST_ASSERT_TRUE(deferralRefreshAsk(true, 0) == DeferralAsk::Hourly);
  TEST_ASSERT_TRUE(deferralEndFor(true, 1) == DeferralEnd::Streak);
  TEST_ASSERT_TRUE(deferralEndFor(true, -1) == DeferralEnd::Keep);
  TEST_ASSERT_TRUE(deferralEndFor(true, 0) == DeferralEnd::All);
  TEST_ASSERT_TRUE(deferralEndFor(false, 1) == DeferralEnd::All);   // a full verify's verdict
  TEST_ASSERT_TRUE(deferralEndFor(false, 0) == DeferralEnd::All);
  TEST_ASSERT_TRUE(deferralEndFor(false, -1) == DeferralEnd::Keep);
}

// HFM round 3, LOW (review item 3): a key not verified yet whose list GET keeps failing (a
// 503, a timeout: no verdict) on a heap that never reaches the verify's floor. Before, every
// deferral (every 16 min, for good) forced a refresh past the queue's retry delay. Now only
// the first deferral of the streak forces; later ones ask within the hour (here: always while
// the queue's own retry is pending); after six asks none, so the refresh stops at the queue's
// retry cap (the start, six retries) and is left to the 6-hourly passive pass.
static void test_an_unverified_key_whose_list_never_lands_forces_one_refresh_a_streak() {
  using nimbus::orch::ModelRefreshQueue;
  DeferralRetry retry;
  ModelRefreshQueue q;
  int forced = 0, asks = 0, refreshes = 0;
  auto deferNow = [&](uint32_t now) {   // the memory gate refused the owner's verify of a new key
    retry.onDeferred(now);
    const DeferralAsk a = nextRefreshAsk(retry, /*wasVerified=*/false);
    if (a == DeferralAsk::None) return;
    ++asks;
    if (a == DeferralAsk::Forced) ++forced;
    q.request("zai", true, now, a == DeferralAsk::Forced);
  };
  deferNow(1000);
  for (uint32_t now = 2000; now < 6u * 3600u * 1000u; now += 1000) {
    if (retry.due(now, false, true, false)) deferNow(now);
    if (const char* due = q.due(false, true, false, true, now)) {
      q.started(due, now);
      ++refreshes;
      q.finished(due, true, now + 3000);   // the list GET answered 503: the list is still due
      if (deferralEndFor(/*refreshOnly=*/true, /*result=*/-1) != DeferralEnd::Keep) retry.clear();
    }
  }
  TEST_ASSERT_EQUAL_MESSAGE(1, forced, "a later deferral forced the refresh again");
  TEST_ASSERT_EQUAL_MESSAGE(6, asks, "the deferral kept asking past the cap");
  TEST_ASSERT_EQUAL_MESSAGE(7, refreshes, "the refresh went on past the queue's retry cap");
  TEST_ASSERT_TRUE(retry.armed);   // the verify itself still waits for memory
}

// HFM round 3, LOW (review item 4): a list refresh that answers 200 ends the deferral's
// streak (no more backoff retries), but the owner pressed Verify: the full verify (the
// selected-model probes, the Cumulo fallback sync, the Mistral connector sync) stays owed and
// runs once, when memory allows it.
static void test_a_refresh_that_ends_the_deferral_keeps_the_full_verify_owed() {
  DeferralRetry r;
  r.onDeferred(1000);   // the owner's verify, refused at Lumi's 7,156 B
  TEST_ASSERT_TRUE(r.fullOwed);
  TEST_ASSERT_TRUE(deferralEndFor(/*refreshOnly=*/true, /*result=*/1) == DeferralEnd::Streak);
  r.endStreak();
  TEST_ASSERT_FALSE(r.armed);
  TEST_ASSERT_FALSE(r.due(10u * 3600u * 1000u, false, true, false));   // no backoff retries
  TEST_ASSERT_TRUE_MESSAGE(r.fullOwed, "the owner's full verify was dropped");
  TEST_ASSERT_FALSE(r.owedDue(60000, false, true, false, 7156, kFloor));   // still fragmented
  TEST_ASSERT_FALSE(r.owedDue(60000, true, true, false, 9000, kFloor));    // a turn runs
  TEST_ASSERT_FALSE(r.owedDue(60000, false, false, false, 9000, kFloor));  // offline
  TEST_ASSERT_FALSE(r.owedDue(60000, false, true, true, 9000, kFloor));    // a verify runs
  TEST_ASSERT_FALSE(r.owedDue(20000, false, true, false, 9000, kFloor));   // inside the recovery gap
  TEST_ASSERT_TRUE(r.owedDue(60000, false, true, false, 9000, kFloor));    // memory allows it: run once
  r.onOwedFired();
  TEST_ASSERT_FALSE(r.owedDue(90000, false, true, false, 9000, kFloor));
  r.onDeferred(100000);   // refused again: owed again, with its own retries
  TEST_ASSERT_TRUE(r.fullOwed);
  TEST_ASSERT_TRUE(r.armed);
  r.clear();              // a full verify's verdict (or a refused key) ends both
  TEST_ASSERT_FALSE(r.fullOwed);
}

// HFM round 3, MEDIUM (review item 2): with no pinned Z.ai host the run on the Telegram task
// asks api.z.ai only (no host probe there). A 401/403 from it says nothing about a key issued
// by open.bigmodel.cn, so it records "couldn't verify", never REJECTED (which cleared the
// retries and stopped the refreshes for a working key). A pinned or probed host still rejects.
static void test_an_inline_zai_refresh_with_no_pinned_host_never_rejects_the_key() {
  using agent::provider_verify::zaiVerdict;
  TEST_ASSERT_EQUAL_INT8(-1, zaiVerdict(0, /*hostKnown=*/false));
  TEST_ASSERT_EQUAL_INT8(0, zaiVerdict(0, true));
  TEST_ASSERT_EQUAL_INT8(1, zaiVerdict(1, false));
  TEST_ASSERT_EQUAL_INT8(-1, zaiVerdict(-1, false));
  TEST_ASSERT_TRUE(deferralEndFor(true, zaiVerdict(0, false)) == DeferralEnd::Keep);   // nothing cleared
}

// HFM round 3, MEDIUM (review item 2 of round 2): a refresh on the Telegram task holds the
// task whose drain runs the owner's waiting message: it gives way (before it starts, once the
// work slot is held, and between the status line and the body). On its own task it does not.
static void test_the_inline_refresh_gives_way_to_a_waiting_owner_message() {
  using agent::provider_verify::inlineRefreshYields;
  TEST_ASSERT_TRUE(inlineRefreshYields(/*onPollTask=*/true, /*ownerWaiting=*/true));
  TEST_ASSERT_FALSE(inlineRefreshYields(true, false));
  TEST_ASSERT_FALSE(inlineRefreshYields(false, true));
}

// HFM review, MEDIUM: a refresh run on the Telegram poll task holds Telegram and every turn,
// so it has one hard budget across connect, handshake, status, body and pages: each wait is
// the smaller of its own cap and what is left, and nothing once it is spent (the clock wraps).
static void test_the_inline_refresh_has_one_hard_budget() {
  using agent::provider_verify::inlineWaitMs;
  TEST_ASSERT_EQUAL_UINT32(8000, inlineWaitMs(1000, 1000 + 15000, 8000));
  TEST_ASSERT_EQUAL_UINT32(3000, inlineWaitMs(13000, 1000 + 15000, 8000));
  TEST_ASSERT_EQUAL_UINT32(0, inlineWaitMs(16000, 1000 + 15000, 8000));
  TEST_ASSERT_EQUAL_UINT32(0, inlineWaitMs(20000, 1000 + 15000, 8000));
  const uint32_t nearWrap = 0xFFFFFFFFu - 2000u;
  TEST_ASSERT_EQUAL_UINT32(8000, inlineWaitMs(nearWrap, nearWrap + 15000u, 8000));
  TEST_ASSERT_EQUAL_UINT32(11999, inlineWaitMs(1000, nearWrap + 15000u, 20000));   // until wrapped to 12,999
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_fix650_a_start_waits_for_its_room_and_spends_no_try);
  RUN_TEST(test_fix650_a_wait_for_room_ends);
  RUN_TEST(test_fix650_the_pump_looks_before_it_starts);
  RUN_TEST(test_defer_reason_is_the_class_not_a_point);
  RUN_TEST(test_backoff_sequence_is_bounded_and_capped);
  RUN_TEST(test_clear_resets_the_streak);
  RUN_TEST(test_due_respects_backoff_and_gates);
  RUN_TEST(test_due_is_skipped_during_a_turn_offline_or_busy);
  RUN_TEST(test_stuck_window_tracks_the_first_defer_not_the_last);
  RUN_TEST(test_router_price_refill_once_after_boot);
  RUN_TEST(test_probe_rearm_before_the_starter_returns_is_kept);
  RUN_TEST(test_probe_save_during_a_fetch_stays_queued);
  RUN_TEST(test_probe_drop_never_drops_a_newer_save);
  RUN_TEST(test_probe_fetch_yields_to_a_turn_mid_body);
  RUN_TEST(test_probe_fetch_checks_right_after_the_connect);
  RUN_TEST(test_probe_fetch_reads_the_body_and_stays_bounded);
  RUN_TEST(test_probe_fetch_streams_through_a_small_buffer_with_a_sink);
  RUN_TEST(test_probe_fetch_sink_is_bounded_by_bytes);
  RUN_TEST(test_recovery_rearms_once_per_deferral);
  RUN_TEST(test_hovering_heap_never_storms_verifies);
  RUN_TEST(test_low_memory_defer_retries_verified_providers_too);
  RUN_TEST(test_a_deferred_verify_on_lumis_heap_refreshes_the_list_once);
  RUN_TEST(test_a_new_key_forces_the_refresh_and_only_a_200_ends_the_deferral);
  RUN_TEST(test_the_inline_refresh_has_one_hard_budget);
  RUN_TEST(test_an_unverified_key_whose_list_never_lands_forces_one_refresh_a_streak);
  RUN_TEST(test_a_refresh_that_ends_the_deferral_keeps_the_full_verify_owed);
  RUN_TEST(test_an_inline_zai_refresh_with_no_pinned_host_never_rejects_the_key);
  RUN_TEST(test_the_inline_refresh_gives_way_to_a_waiting_owner_message);
  return UNITY_END();
}
