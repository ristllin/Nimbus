#pragma once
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
// The routine files of the tier in use now: the card's, else the flash tier's.
nimbus::orch::tx::CardTxFiles& routineFilesNow();

}  // namespace agent::txdev
