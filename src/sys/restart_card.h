#pragma once

// restart_card - the one shutdown handler every software restart passes (lane E2-Z58; both engines).
// ESP.restart() and esp_restart() run it on the restarting task before the reset: engine 2's step that stores turns
// held in RAM (5 s at most, set through setBeforeRestart), then the card part (nimbus/sys/restart_quiesce.h, 3 s in
// all, the watchdog fed): the card lock, the durable log closed and sent to RAM only, the card gate stopped and the
// calls in flight awaited; nothing torn down (E2-Z63). A watchdog, a panic, a brownout or a power cut runs no handler.
namespace nimbus::sys {

// Once, in setup(). Both engines: the card does not care which engine resets it.
void installRestartHandler();

// Engine 2: its held-turns step, run first (null: none).
void setBeforeRestart(void (*fn)());

// E2-Z58 round 3, E2-Z63: the card step alone (the card lock, the durable log closed, the gate stopped, the calls in
// flight awaited; 3 s in all), for a restart's handler and just before a deep sleep (a wake is a chip reset with the
// card still powered). Neither path returns, so the stopped gate is never reopened.
void quiesceCardNow();

// E2-Z58 review A: the card was just formatted (or wiped): the restart that follows stores no held turns back onto it.
void skipHeldStoreOnRestart();
bool heldStoreSkipped();

}  // namespace nimbus::sys
