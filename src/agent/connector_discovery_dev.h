#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/connectors.h"   // ConnectorFacts (lane E2-C2)
#include "nimbus/orch/connector_registry.h"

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
// Lane E2-C2: the request to send, extras first (GET /v1/whoami at a sweep's start, the page's checks: a tools
// GET, then one POST call), then the sweep's own (GET). beginAnswer, feed and finishAnswer route to the same one.
// Lane E2-C6: with the answer's time and byte bounds.
bool nextRequest(agent::plain::ConnectorRequest& q);
// Lane E2-C2: the page's Check of one account (owner only): queued for the next pass; false when the registry has
// no such account.
bool requestCheck(const std::string& connector, const std::string& cred);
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

// ---- lane E2-C2: the turn task's and the web task's access (the registry's own mutex, never held across I/O) --
// A copy of the registry now, true only when it belongs to the Mistral key stored now.
bool snapshot(nimbus::orch::ConnectorRegistry& out);
// Change the registry under its mutex (a turn's tool marks, an account's state, the stale mark, the owner's
// switch); persisted and published after.
void update(const std::function<void(nimbus::orch::ConnectorRegistry&)>& fn);
// What the head's line is built from: the last FINISHED sweep's registry (a sweep in progress never moves it)
// and the state of the search under the key stored now.
agent::plain::ConnectorFacts facts(std::vector<agent::plain::HandCard> cards);
// Section D: the Mistral key's organization and workspace names as the last sweep read them (GET /v1/whoami),
// false when none are known for the key stored now. Any task (no file is touched).
// Lane E2-Z79: `accepted`, the provider gave the key stored now an accepted answer (its registry's flag).
bool keyNames(std::string& org, std::string& ws, bool& accepted);
// The owner's switch (ruling 152 item 2): Mistral's connector answers may go to a head of another provider.
// Set from the web task: a flag the pump applies, persists and publishes (no file write on the web task).
// Lane E2-FBK1: until it is stored, json() and shareOtherHeads() give the value as put.
bool shareOtherHeads();
void setShareOtherHeads(bool on);
// Lane E2-FBK1: a Refresh or a Check waits for the pump (a turn runs): the page is told "checking" and reads on.
bool waiting();

}  // namespace discovery
}  // namespace agent
