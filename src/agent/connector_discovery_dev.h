#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// connector_discovery_dev - the device's one discovery job and registry (lane E2-C1; the portable
// job is nimbus/orch/connector_discovery.h). The job is touched by two parties that never run at
// once: the main loop's verify pump (only while no verify task exists) and the self-deleting
// verify task that runs one discovery request (provider_verify.cpp runDiscoveryStep). Every other
// task only raises a flag (start, key changed) the next of those two applies, or reads the
// published copy under a short mutex (the web route). Nothing here blocks on the network.
//
// Stored as /data/conn_reg.txt on the flash's file area (never NVS, never the card, so a device
// with no card keeps it), at most nimbus::orch::kRegistryMaxBytes, under the Mistral key's tag:
// a changed or removed key empties it.
namespace agent {
namespace discovery {

// Ask for a sweep (a key saved or verified, once after boot, the page's Refresh). Applied by the
// pump; false when no Mistral key is set. Safe from any task.
bool requestSweep();
// The Mistral key changed or was removed: the registry and any sweep are dropped at once (the
// page stops showing the old key's connectors before the pump runs). Safe from any task.
void onKeyChanged();
// Main loop pump or the step task only: apply the raised flags (loads the file once). True
// when a sweep was started or the registry emptied: the pump then queues a pass.
bool applyFlags();
// A sweep or a tools ask is in progress (step task or pump only).
bool active();
// The step task only: the request to send, then the answer, as in DiscoveryJob.
bool nextPath(std::string& path);
void beginAnswer();
void feed(const char* p, size_t n);
// Returns true while the job still wants another request.
bool finishAnswer(int status, bool complete, uint32_t keyGeneration);
// The last finishAnswer's answer was taken by the job (not a retry, not a stop): a 403 or 404
// on a credentials scope is such an answer. The next pass is paced by it.
bool answerTaken();
// Published copy, any task: the JSON GET /api/connectors serves under discovered.mistral
// ("null" before the registry is loaded or after a key change).
std::string json();

}  // namespace discovery
}  // namespace agent
