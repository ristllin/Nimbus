#pragma once
#include <Arduino.h>

#include <cstdint>
#include <memory>
#include <string>

#include "nimbus/harness/providers.h"
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/provider_park.h"   // PaidSeam

// ability_device - the device side of the ability table (lane E2-ABL1; nimbus/orch/ability_route.h has the rules).
// Engine 2 only (tools/engine/engine2_only.txt). Every request of it runs on a task that holds the work TLS slot
// already, one connection after the other; it makes no task and no connection of its own.
namespace agent {
namespace ability {

// What the table is asked with now: the owner's setting, the keys, which of them are open on `seam`, Cumulo's list.
nimbus::orch::AbilityView view(nimbus::orch::PaidSeam seam = nimbus::orch::PaidSeam::Chat);
// The same for a search or a picture that is about to be asked for: the owner's monthly limits (tokens, calls) of those
// who could pay for it are in it. Only here: the ledger's lock can wait for a flash write, so no listing of the tools,
// no pass of the main loop and no press of hold to talk asks for them.
nimbus::orch::AbilityView viewToCall(nimbus::orch::Ability a);
nimbus::orch::AbilityState state(nimbus::orch::Ability a);
// deviceProviderDeps() with the table and the way to Cumulo in them: what a search runs on.
// On the heap: they are large, and a search runs deep in a turn.
std::unique_ptr<const providers::ProviderDeps> deps();

// Where a payer's requests go and with which key, for the calls that hold their own socket (pictures, voice).
struct Door {
  String host, key;
};
Door doorOf(nimbus::orch::Who who);

// Cumulo's last row for `a` was refused as not there: its route is closed until the next list.
void routeRefused(nimbus::orch::Ability a);

// The last row of an own key's voice was refused as not there: it is not asked again in this start, and the state and the
// page say so, until that key is replaced.
void voiceEnded(nimbus::orch::Who who);

// Lane E2-CURF. A free check of the saved key passed: a park for a refused key is over (provider_verify.cpp).
void keyAnswered(const String& provider);
// The memory's own provider refused its key and the Cumulo key works: the same model goes over Cumulo, which then pays.
bool embedsOverCumulo(const char* provider);

// Cumulo's model list came with a 200 and its connection is CLOSED: now its list of abilities may be read
// (GET /router/abilities), in at most `budgetMs`; with under 3 s of it nothing is asked. The caller holds the work slot. Called by provider_verify.cpp after a
// check of the key and after a refresh of the list alone, never from inside the list's reader: that would be a second
// TLS session at once.
void afterCumuloList(uint32_t budgetMs);

// The Cumulo key was replaced or removed: what Cumulo offered and charged was the other key's, so its list goes. Search
// and pictures over Cumulo stay closed until the new key's list came.
void cumuloKeyChanged();

// At boot, while memory is plentiful: the three locks' own memory (their first use would else ask for it on a full device,
// and a refusal there ends the program).
void begin();
// The main loop, once a second (model_refresh.cpp). From one minute after the start on: asks for the list, at most once an
// hour, while a Cumulo key has none and Cumulo did not say so, or while a route of it is refused; and looks whether
// something new waits to be told. No connection, no card.
void tick(uint32_t nowMs);
// The notice that names the price of what is new (design v6.5.0 B7), on the turn task between its turns.
bool noticePending();
void sendNotice();

// The body of GET /api/abilities.
std::string pageJson();

}  // namespace ability
}  // namespace agent
