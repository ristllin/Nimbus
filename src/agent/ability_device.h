#pragma once
#include <cstdint>

// ability_device - the device side of the ability table (lane E2-ABL1; nimbus/orch/ability_route.h has the rules).
// Engine 2 only (tools/engine/engine2_only.txt). Every request of it runs on a task that holds the work TLS slot
// already, one connection after the other; it makes no task and no connection of its own.
namespace agent {
namespace ability {

// Cumulo's model list came with a 200 and its connection is CLOSED: now its list of abilities may be read
// (GET /router/abilities), in at most `budgetMs`. The caller holds the work slot. Called by provider_verify.cpp after a
// check of the key and after a refresh of the list alone, never from inside the list's reader: that would be a second
// TLS session at once.
void afterCumuloList(uint32_t budgetMs);

}  // namespace ability
}  // namespace agent
