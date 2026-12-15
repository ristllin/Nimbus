#include "nimbus/orch/psram_alloc.h"

#include <atomic>

namespace nimbus {
namespace orch {

namespace {
void* defaultAlloc(std::size_t n) { return std::malloc(n); }
void  defaultFree(void* p)        { std::free(p); }
AllocFn g_alloc = defaultAlloc;   // malloc until the device installs PSRAM hooks
FreeFn  g_free  = defaultFree;
// Lane E2-M1: the registered task's refusals, monotonic; no per-task storage (psram_alloc.h).
TaskIdentityFn g_identity = nullptr;
std::atomic<void*> g_registered{nullptr};
std::atomic<uint32_t> g_refused{0};
void* currentIdentity() { return g_identity ? g_identity() : reinterpret_cast<void*>(1); }
}  // namespace

void setWorkingAllocators(AllocFn a, FreeFn f) {
  g_alloc = a ? a : defaultAlloc;
  g_free  = f ? f : defaultFree;
}

void* workingAlloc(std::size_t n) {
  void* p = g_alloc(n ? n : 1);
  if (!p) {
    void* r = g_registered.load(std::memory_order_relaxed);
    if (r && r == currentIdentity()) g_refused.fetch_add(1, std::memory_order_relaxed);
  }
  return p;
}
void setWorkingTaskIdentity(TaskIdentityFn id) { g_identity = id; }

void registerWorkingTask() { g_registered.store(currentIdentity(), std::memory_order_relaxed); }
uint32_t workingAllocRefusals() { return g_refused.load(std::memory_order_relaxed); }
void  workingFree(void* p)        { if (p) g_free(p); }

}  // namespace orch
}  // namespace nimbus
