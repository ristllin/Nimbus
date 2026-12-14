#include "nimbus/orch/psram_alloc.h"

#include <atomic>

namespace nimbus {
namespace orch {

namespace {
void* defaultAlloc(std::size_t n) { return std::malloc(n); }
void  defaultFree(void* p)        { std::free(p); }
AllocFn g_alloc = defaultAlloc;   // malloc until the device installs PSRAM hooks
FreeFn  g_free  = defaultFree;
std::atomic<uint32_t> g_refused{0};   // lane E2-M1: refusals of workingAlloc, any task
}  // namespace

void setWorkingAllocators(AllocFn a, FreeFn f) {
  g_alloc = a ? a : defaultAlloc;
  g_free  = f ? f : defaultFree;
}

void* workingAlloc(std::size_t n) {
  void* p = g_alloc(n ? n : 1);
  if (!p) g_refused.fetch_add(1, std::memory_order_relaxed);
  return p;
}
uint32_t workingAllocRefusals() { return g_refused.load(std::memory_order_relaxed); }
void  workingFree(void* p)        { if (p) g_free(p); }

}  // namespace orch
}  // namespace nimbus
