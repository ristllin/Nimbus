#include "nimbus/orch/psram_alloc.h"

#include <atomic>

namespace nimbus {
namespace orch {

namespace {
void* defaultAlloc(std::size_t n) { return std::malloc(n); }
void  defaultFree(void* p)        { std::free(p); }
AllocFn g_alloc = defaultAlloc;   // malloc until the device installs PSRAM hooks
FreeFn  g_free  = defaultFree;
// Lane E2-M1: the watching task's own refusals (RefusalWatch); no per-task storage.
TaskIdentityFn g_identity = nullptr;
std::atomic<void*> g_watcher{nullptr};
std::atomic<uint32_t> g_watched{0};
void* currentIdentity() { return g_identity ? g_identity() : reinterpret_cast<void*>(1); }
}  // namespace

void setWorkingAllocators(AllocFn a, FreeFn f) {
  g_alloc = a ? a : defaultAlloc;
  g_free  = f ? f : defaultFree;
}

void* workingAlloc(std::size_t n) {
  void* p = g_alloc(n ? n : 1);
  if (!p) {
    void* w = g_watcher.load(std::memory_order_relaxed);
    if (w && w == currentIdentity()) g_watched.fetch_add(1, std::memory_order_relaxed);
  }
  return p;
}
void setWorkingTaskIdentity(TaskIdentityFn id) { g_identity = id; }

RefusalWatch::RefusalWatch() {
  g_watched.store(0, std::memory_order_relaxed);
  g_watcher.store(currentIdentity(), std::memory_order_relaxed);
}
RefusalWatch::~RefusalWatch() {
  if (g_watcher.load(std::memory_order_relaxed) == currentIdentity()) g_watcher.store(nullptr, std::memory_order_relaxed);
}
uint32_t RefusalWatch::refused() const { return g_watched.load(std::memory_order_relaxed); }
void  workingFree(void* p)        { if (p) g_free(p); }

}  // namespace orch
}  // namespace nimbus
