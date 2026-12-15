#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// psram_alloc - the seam that puts the memory WORKING SET in the 8 MB PSRAM instead
// of the ~300 KB internal SRAM (docs/orchestrator-storage.md §2). The portable core
// is Arduino-free and can't call heap_caps_malloc, so allocations route through a
// pair of global function-pointer HOOKS that default to malloc/free (host tests +
// no-PSRAM boards) and are overridden by the device at boot with PSRAM-backed
// versions (heap_caps_malloc(MALLOC_CAP_SPIRAM)). Only the VDB's hot storage (the
// int8 vector buffers + the entries array - the dominant cost) uses this allocator;
// the small SSO strings stay on the internal heap. Install the device hooks BEFORE
// the first vector is loaded/added so the whole working set lands in PSRAM.
namespace nimbus {
namespace orch {

using AllocFn = void* (*)(std::size_t);
using FreeFn  = void  (*)(void*);

// Install PSRAM-backed hooks (device) or leave the malloc/free default (host). Call
// once at boot before begin(). Passing null for either restores the default.
void  setWorkingAllocators(AllocFn a, FreeFn f);
void* workingAlloc(std::size_t n);
// Lane E2-M1: the refusals of workingAlloc made by the registered task, so that an engine-2 request whose own state
// could not be made (the exchange's or its planner's) reads as the device's memory, never as the provider's refusal.
// No per-task storage (a thread_local comes off every task's stack, the framework's 1 KB tasks included: Notifier mode
// crash-looped on the ipc0 canary for one 4-byte count, 15 Dec 2026). Two atomics: the registered task's identity and
// one count that only ever grows. The device names the calling task once at boot (setWorkingTaskIdentity, its FreeRTOS
// handle); with none installed every caller is the same one (host builds, the daemon). An exchange registers its own
// task and snapshots the count when it starts, and reads any growth past its snapshot as its own memory refusal.
// Nothing is reset or cleared, so an exchange nested inside another on the same task (the in-turn summary request)
// leaves the outer one's reading whole. Known and accepted: any refused working allocation by the exchange's task while
// the exchange is open (the nested summary request and the climb's own work included) followed by an unrelated size
// refusal of a render or plan reads as memory.
// A second task registering while the first is in an exchange would both hide the first's later refusals and lend its
// own to the first. No runner does it today: on the device every engine-2 exchange (owner turns, routines and
// wake-ups, sub-sessions, the summary request, the parked head's probe) runs on the tg_poll task (AGENTS.md, no
// on-device concurrency), and the daemon runs them all on its one engine thread.
using TaskIdentityFn = void* (*)();
void setWorkingTaskIdentity(TaskIdentityFn id);
void registerWorkingTask();          // count the calling task's refusals from now on
uint32_t workingAllocRefusals();     // the count (monotonic): compare with a snapshot
void  workingFree(void* p);

// Stateless STL allocator that routes through the working-set hooks. Applied to the
// VDB's internal containers; host-safe (default hook = malloc) so every VDB unit test
// runs unchanged, and the device gets PSRAM residency for free.
template <class T>
struct WorkingAllocator {
  using value_type = T;
  WorkingAllocator() noexcept = default;
  template <class U>
  WorkingAllocator(const WorkingAllocator<U>&) noexcept {}

  T* allocate(std::size_t n) {
    void* p = workingAlloc(n * sizeof(T));
    if (!p) {
#if defined(__EXCEPTIONS) || defined(__cpp_exceptions)
      throw std::bad_alloc();      // host: standard container contract
#else
      std::abort();                // device (-fno-exceptions): OOM is fatal, like ::operator new
#endif
    }
    return static_cast<T*>(p);
  }
  void deallocate(T* p, std::size_t) noexcept { workingFree(p); }

  template <class U> bool operator==(const WorkingAllocator<U>&) const noexcept { return true; }
  template <class U> bool operator!=(const WorkingAllocator<U>&) const noexcept { return false; }
};

// Small strings and their containers that outlive a turn (the photo queues, the photo
// row overlay): through the same hooks, so a 20-byte id lands in PSRAM on the device
// instead of the internal heap (malloc keeps anything under 128 B internal, where
// many small long-lived pieces cut the largest free block TLS needs).
using WorkingString = std::basic_string<char, std::char_traits<char>, WorkingAllocator<char>>;
template <class T>
using WorkingVector = std::vector<T, WorkingAllocator<T>>;

// Lane LINUXFIX: libstdc++ (g++ 12, the debian:12-slim nimbusd image) provides
// std::hash ONLY for basic_string with the default allocator; libc++ (macOS
// clang - the battery and the device build) provides it for any allocator. An
// unordered container keyed by WorkingString that names std::hash<WorkingString>
// (or omits the hasher and gets it by default) therefore compiles on every Mac
// and fails in the hosted image (release run 42832344608, job nimbusd-image).
// WorkingStringHash hashes the string CONTENT through std::string_view, which
// every standard library provides, so the key hashes identically on device,
// host tests and the hosted daemon. tools/check_custom_alloc_hash.py fails the
// battery if any unordered container keyed by a custom-allocator string ever
// relies on std::hash again.
struct WorkingStringHash {
  std::size_t operator()(const WorkingString& s) const noexcept {
    return std::hash<std::string_view>{}(std::string_view(s.data(), s.size()));
  }
};
// The one unordered-map shape keyed by a working-set string: explicit hasher,
// keys AND nodes on the working-set allocator.
template <class V>
using WorkingStringMap = std::unordered_map<
    WorkingString, V, WorkingStringHash, std::equal_to<WorkingString>,
    WorkingAllocator<std::pair<const WorkingString, V>>>;

inline WorkingString workingCopy(const std::string& s) { return WorkingString(s.data(), s.size()); }
inline std::string plainCopy(const WorkingString& s) { return std::string(s.data(), s.size()); }
inline bool sameText(const WorkingString& a, const std::string& b) {
  return a.size() == b.size() && a.compare(0, a.size(), b.data(), b.size()) == 0;
}

}  // namespace orch
}  // namespace nimbus
