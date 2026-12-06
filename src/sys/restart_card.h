#pragma once

// restart_card - the one shutdown handler every software restart passes (lane E2-Z58; both engines).
// ESP.restart() and esp_restart() run it on the restarting task before the reset: engine 2's step that stores turns
// held in RAM (5 s at most, set through setBeforeRestart), then the card part (nimbus/sys/restart_quiesce.h; its lock
// wait 3 s at most, the watchdog fed once the lock is had): the card lock, the durable log closed and sent to RAM only, solide::storage::end(). A watchdog, a panic, a
// brownout or a power cut runs no handler.
namespace nimbus::sys {

// Once, in setup(). Both engines: the card does not care which engine resets it.
void installRestartHandler();

// Engine 2: its held-turns step, run first (null: none).
void setBeforeRestart(void (*fn)());

// E2-Z58 round 3: the card step alone (the card lock, the durable log closed, solide::storage::end(); the lock wait 3 s at most),
// for a restart's handler and just before a deep sleep (a wake is a chip reset with the card still powered).
void quiesceCardNow();

// E2-Z58 review A: the card was just formatted (or wiped): the restart that follows stores no held turns back onto it.
void skipHeldStoreOnRestart();
bool heldStoreSkipped();

}  // namespace nimbus::sys
