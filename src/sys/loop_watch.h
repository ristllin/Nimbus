#pragma once
#include <cstdint>

#include "nimbus/sys/loop_guard.h"

// loop_watch (device glue) - times every pass of the main loop against the task
// watchdog (the pure rules: lib/core nimbus/sys/loop_guard.h, host-tested).
//
//   notePass()   first thing in loop(): the time since the previous loop() entry is
//                one pass; a pass of kSlowPassMs or more is logged (rate limited), so
//                a stall that stays under the watchdog still names itself.
//   passes()     the monitor (test console LOOPGUARD?, the HIL stall leg).
//
// No task, no NVS, no allocation outside the log line.
namespace nimbus::loopwatch {

void notePass();
const sys::LoopPassMonitor& passes();

#ifdef NIMBUS_TEST
// Lane E2-Z72 (test builds only): the loop() line a pass is at (LOOP_AT), and a timer that prints
// "LOOPSTALL at=<line> age=<ms>" on the serial port while a pass runs past 1.2 s, every 0.5 s, so a
// stall shows where the loop waits before the watchdog fires. ets_printf from the timer task: no lock.
extern volatile uint16_t g_at;
void startStallWatch();
#endif

}  // namespace nimbus::loopwatch

#ifdef NIMBUS_TEST
#define LOOP_AT() (::nimbus::loopwatch::g_at = uint16_t(__LINE__))
#else
#define LOOP_AT() ((void)0)
#endif
