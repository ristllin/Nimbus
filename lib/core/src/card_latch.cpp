#include "nimbus/sys/card_latch.h"

#include <atomic>
#include <mutex>

namespace nimbus::card {
namespace {
CardLatch g_latch;
std::mutex g_mx;
bool g_stopped = false;      // E2-Z63: a restart or a deep sleep stopped the gate (never reopened)
uint32_t g_inFlight = 0;     // calls inside the gate (the real driver call, the recovery's init and retry)
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
std::atomic<uint8_t> g_inject{0};
#endif
}  // namespace

bool gate(Op op, void* ctx, Clock now, Sleep sleep) {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_stopped || !g_latch.admit()) return false;
    ++g_inFlight;
  }
  const uint32_t t0 = now();
  bool ok = false;
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
  const Inject m = Inject(g_inject.load());
  if (m == Inject::Stall) sleep(kStallMs);
  if (m == Inject::Off) ok = op(ctx);
#else
  (void)sleep;
  ok = op(ctx);
#endif
  const uint32_t t1 = now();
  std::lock_guard<std::mutex> lk(g_mx);
  g_latch.note(ok, t1 - t0, t1);
  --g_inFlight;
  return true;
}

bool usable() { std::lock_guard<std::mutex> lk(g_mx); return !g_stopped && g_latch.usable(); }
bool heldUntilRestart() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.heldUntilRestart(); }
uint32_t closures() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.closures(); }
uint32_t epoch() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.epoch(); }
uint32_t mounts() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.mounts(); }
void noteRemounted() { std::lock_guard<std::mutex> lk(g_mx); g_latch.noteRemounted(); }
void rescanStarts() { std::lock_guard<std::mutex> lk(g_mx); g_latch.rescanStarts(); }
bool probeDue(uint32_t nowMs) { std::lock_guard<std::mutex> lk(g_mx); return !g_stopped && g_latch.probeDue(nowMs); }
bool beginProbe(uint32_t nowMs, bool now) {
  std::lock_guard<std::mutex> lk(g_mx);
  return !g_stopped && g_latch.beginProbe(nowMs, now);   // E2-Z63: no probe reopens a stopped gate
}
void endProbe(bool ok, uint32_t nowMs) { std::lock_guard<std::mutex> lk(g_mx); g_latch.endProbe(ok, nowMs); }
void holdUntilRestart() { std::lock_guard<std::mutex> lk(g_mx); g_latch.holdUntilRestart(); }
CardLatch snapshot() { std::lock_guard<std::mutex> lk(g_mx); return g_latch; }

void stop() { std::lock_guard<std::mutex> lk(g_mx); g_stopped = true; }
bool stopped() { std::lock_guard<std::mutex> lk(g_mx); return g_stopped; }
uint32_t inFlight() { std::lock_guard<std::mutex> lk(g_mx); return g_inFlight; }
bool waitIdle(uint32_t ms, Clock now, Sleep sleep) {
  const uint32_t t0 = now();
  for (;;) {
    if (inFlight() == 0) return true;
    if (now() - t0 >= ms) return false;
    sleep(5);
  }
}

const char* stateName() {
  const CardLatch l = snapshot();
  if (l.state() == CardLatch::State::Open) return "open";
  if (l.state() == CardLatch::State::Probing) return "probing";
  return l.heldUntilRestart() ? "held" : "closed";
}

#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
void setInject(Inject m) { g_inject.store(uint8_t(m)); }
Inject inject() { return Inject(g_inject.load()); }
void heldFromBootForTest() { std::lock_guard<std::mutex> lk(g_mx); g_latch.heldFromBootForTest(); }
void resetForTest() {
  std::lock_guard<std::mutex> lk(g_mx);
  g_latch = CardLatch();
  g_inject.store(0);
  g_stopped = false;
  g_inFlight = 0;
}
#endif

}  // namespace nimbus::card
