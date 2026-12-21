#pragma once
#include <string>
#include <vector>

#include "nimbus/orch/tx/card_files.h"

// tx_store_device - the device binding of engine 2's transcript storage (lane E2-DEV, the RB-I3
// minimum): nimbus::orch::tx::CardTxFiles (tx/card_files.h) over the memory card at /mem/tx,
// under the card lock (memory::Lock), with the effect ring's write guards (a card, a task that may
// touch a file, no injected card fault) and the internal memory floor. With no card every call
// answers false and the chat's transcript runs in RAM. Engine 2 only (tools/engine/engine2_only.txt).
namespace agent::txdev {

nimbus::orch::tx::CardTxFiles& cardTxFiles();
// Lane E2-SCHED: the same card's /mem/routines (each routine's state file, each chat's outbox of
// routine notes), with the same guards.
nimbus::orch::tx::CardTxFiles& cardRoutineFiles();
// Lane E2-Z5 G13: with no card, the routine files on internal flash (LittleFS /mem/routines), at most 64 KB
// in all (ruling 130 item 6); a write past it is refused whole.
nimbus::orch::tx::CardTxFiles& flashRoutineFiles();
// Is the card usable now (today memory::haveSd; lane E2-Z10's card question replaces this one line)?
bool cardUsable();
// The routine files of the tier in use now (one rule, schedule::routineTier): the card's while it is usable,
// the flash tier's on a device with no card fitted at boot, else none (a fitted card that is lost or latched:
// a routine waits as "no card", its outbox and state untouched).
bool noCardAtBoot();
// E2-Z15 item 12 (ruling 133): a card held from boot (never answered in this boot) is no card for this boot:
// flashThisBoot() is the one question every engine-2 store asks (conversation, routines, a member's notes).
bool cardHeldFromBoot();
bool flashThisBoot();
nimbus::orch::tx::TxFiles* routineFilesOrNull();
// Lane E2-Z8 G61 (ruling 130 item 6): with no card fitted at boot, the conversations on internal flash
// (LittleFS /mem/tx) in at most 384 KB, segments rolled at 48 KB, the oldest summarised segment first out
// (tx/flash_tier.h). flashTierLeft: the summarised bytes that left it since boot.
nimbus::orch::tx::CardTxFiles& flashTxFiles();
uint64_t flashTierLeft();
// E2-Z15: of them, the bytes of conversations /clear closed (they leave first).
uint64_t flashTierClosedLeft();
// E2-Z24 (review item 3): the live conversations' bulk payloads (attachments, long tool results) that left it.
uint32_t flashTierBulkLeft();
// E2-Z17 (B4): the tier in use for this boot and, on flash, its bytes and cap ("tier=card" or
// "tier=flash used=<B> cap=<B> left=<B free under the cap> evicted=<B> files=<n> closed=<n>"), for the test
// console's E2STATE?.
std::string tierLine();
// The conversation folders the flash tier holds (names under /mem/tx), for the carry to the card.
std::vector<std::string> flashFolders();
// Lane E2-FIX610: the conversation folders of the tier in use for this boot; false: it does not answer now.
bool txFolders(std::vector<std::string>& out);

}  // namespace agent::txdev
