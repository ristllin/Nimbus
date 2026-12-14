#pragma once
#include <cstdint>
#include <cstring>

#include "nimbus/heap_watch.h"

// request_memory - did the device's own memory fail THIS provider request? (lane E2-M1, round 2 finding E)
//
// Engine 2's transport marks a request that got no usable answer as the device's own memory failure
// (HttpResponse::localMemory): it is then sent to no other provider and the turn ends with the memory line.
// Round 1 read the device-wide failed-allocation count (any task, any region: a sound clip's tier probe
// counts a failure by design) or internal free under the floor on its own, so a real network outage that
// met an unrelated failure lost its fail-over. The evidence is now tied to the request:
//   - a failed allocation of the requesting task (the TLS client, its body and its parse run there) or of
//     the network stack's own tasks (lwIP's "tiT" and the Wi-Fi driver's "wifi": one TLS session at a time
//     on this device, so their failures during the request are this request's traffic), among the ring's
//     records written during the request; or
//   - internal free under the floor both when the request started and when it returned: memory was short
//     for the whole request (engine 1's "started starved and still short" rule, on total free).
// Pure and host-tested (test_request_memory); the device reads the ring and the heap around each request
// (src/agent/orchestrator_plain.cpp MeasuredTransport) and logs every reading it decides on.
namespace nimbus::heapwatch {

struct RequestMemoryReading {
  uint32_t failsBefore = 0;   // the ring's total when the request started
  uint32_t failsAfter = 0;    // ... and when it returned
  uint32_t tied = 0;          // failures in between by the requesting task or the network stack's tasks
  uint32_t freeBefore = 0;    // internal free when the request started
  uint32_t freeAfter = 0;     // internal free when it returned
  uint32_t floor = 0;         // the turn floor (ORCH_TURN_HARD_FLOOR on the device)
};

inline bool sameTask(const char* a, const char* b) { return std::strncmp(a, b, kTaskNameLen - 1) == 0; }
inline bool networkTask(const char* t) { return sameTask(t, "tiT") || sameTask(t, "wifi"); }

// The failures written during the request (ring totals `before` to `after`) by `self` or the network stack.
// The ring keeps the newest kRingSize records: older ones of a longer burst are not seen (the free reading
// still decides then).
inline uint32_t tiedFails(const FailRing& ring, uint32_t before, uint32_t after, const char* self) {
  if (after <= before) return 0;
  const uint32_t first = after - before > kRingSize ? after - (uint32_t)kRingSize : before;
  uint32_t n = 0;
  for (uint32_t k = first; k < after; ++k) {
    const FailRecord& r = ring.rec[k % kRingSize];
    if (sameTask(r.task, self) || networkTask(r.task)) ++n;
  }
  return n;
}

inline bool requestMemoryFailed(const RequestMemoryReading& r) {
  return r.tied > 0 || (r.freeBefore < r.floor && r.freeAfter < r.floor);
}

}  // namespace nimbus::heapwatch
