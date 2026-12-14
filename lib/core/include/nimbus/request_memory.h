#pragma once
#include <cstdint>

// request_memory - did the device's own memory fail THIS provider request? (lane E2-M1, round 2 finding E)
//
// Engine 2's transport marks a request that got no usable answer as the device's own memory failure
// (HttpResponse::localMemory): it is then sent to no other provider and the turn ends with the memory line.
// Round 1 read the device-wide failed-allocation count (any task, any region: a sound clip's tier probe
// counts a failure by design) or internal free under the floor on its own, so a real network outage that
// met an unrelated failure lost its fail-over. The evidence is now tied to the request:
//   - a failed allocation of the requesting task (the TLS client, its body and its parse run there) or of
//     the network stack's own tasks (lwIP's "tiT" and the Wi-Fi driver's "wifi": one TLS session at a time
//     on this device, so their failures during the request are this request's traffic), counted by the
//     device's allocation-failure hook while the request is open (src/sys/heap_watch.cpp requestBegin/End:
//     never overrun, round 3); or
//   - internal free under the floor both when the request started and when it returned: memory was short
//     for the whole request (engine 1's "started starved and still short" rule, on total free).
// Pure and host-tested (test_request_memory); the device reads the hook's count and the heap around each request
// (src/agent/orchestrator_plain.cpp MeasuredTransport) and logs every reading it decides on.
namespace nimbus::heapwatch {

struct RequestMemoryReading {
  uint32_t failsBefore = 0;   // the device-wide failure count when the request started (the log line only)
  uint32_t failsAfter = 0;    // ... and when it returned
  uint32_t tied = 0;          // failures during it by the requesting task or the network stack's tasks
  uint32_t freeBefore = 0;    // internal free when the request started
  uint32_t freeAfter = 0;     // internal free when it returned
  uint32_t floor = 0;         // the turn floor (ORCH_TURN_HARD_FLOOR on the device)
};

inline bool requestMemoryFailed(const RequestMemoryReading& r) {
  return r.tied > 0 || (r.freeBefore < r.floor && r.freeAfter < r.floor);
}

}  // namespace nimbus::heapwatch
