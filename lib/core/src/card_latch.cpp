#include "nimbus/sys/card_latch.h"

#include <atomic>
#include <mutex>

namespace nimbus::card {
namespace {
CardLatch g_latch;
std::mutex g_mx;
#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
std::atomic<uint8_t> g_inject{0};
#endif
// E2-Z57: the op running now passed after a recovery (markRecovered). The card's calls are serialized (one FAT
// volume: FatFs holds its volume lock across each disk call), so one flag, read right after the op, is enough.
bool t_recovered = false;
}  // namespace

void markRecovered() { t_recovered = true; }

bool gate(Op op, void* ctx, Clock now, Sleep sleep) {
  {
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_latch.admit()) return false;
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
  const bool recovered = t_recovered;
  t_recovered = false;
  std::lock_guard<std::mutex> lk(g_mx);
  g_latch.note(ok, ok && recovered ? 0 : t1 - t0, t1);
  return true;
}

bool usable() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.usable(); }
bool heldUntilRestart() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.heldUntilRestart(); }
uint32_t closures() { std::lock_guard<std::mutex> lk(g_mx); return g_latch.closures(); }
bool probeDue(uint32_t nowMs) { std::lock_guard<std::mutex> lk(g_mx); return g_latch.probeDue(nowMs); }
bool beginProbe(uint32_t nowMs, bool now) { std::lock_guard<std::mutex> lk(g_mx); return g_latch.beginProbe(nowMs, now); }
void endProbe(bool ok, uint32_t nowMs) { std::lock_guard<std::mutex> lk(g_mx); g_latch.endProbe(ok, nowMs); }
void holdUntilRestart() { std::lock_guard<std::mutex> lk(g_mx); g_latch.holdUntilRestart(); }
CardLatch snapshot() { std::lock_guard<std::mutex> lk(g_mx); return g_latch; }

const char* stateName() {
  const CardLatch l = snapshot();
  if (l.state() == CardLatch::State::Open) return "open";
  if (l.state() == CardLatch::State::Probing) return "probing";
  return l.heldUntilRestart() ? "held" : "closed";
}

#if defined(NIMBUS_TEST) || defined(NIMBUS_NATIVE)
void setInject(Inject m) { g_inject.store(uint8_t(m)); }
Inject inject() { return Inject(g_inject.load()); }
void resetForTest() {
  std::lock_guard<std::mutex> lk(g_mx);
  g_latch = CardLatch();
  g_inject.store(0);
}
#endif

}  // namespace nimbus::card
