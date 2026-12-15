#pragma once
#include <cstddef>
#include <cstdint>

// task_reaper (device glue) - a worker task ends here instead of deleting itself, and the main loop
// deletes it (lane E2-M1; the rule and the crash it ends: lib/core nimbus/task_reap.h).
//
//   endThisTask()   last call of a worker: books the task and suspends it for good. Never returns.
//   reapEnded()     loopTask, once a pass: deletes every booked task that is suspended (vTaskDelete of a
//                   task that is not running cleans it up at once, on the caller's stack).
//
// No new task. The book's spinlock holds only the book (no log, no allocation inside it).
// Where the loop holds a long pass without reaping, a worker that ends meanwhile keeps its stack until the pass
// returns: a hold-to-talk recording (up to 60 s), the touch calibration (up to four 30 s waits), a card format and
// the factory reset's own steps after their join. The loop reaps after the processing frame and before the speech
// request (VoicePort::linkUp), after the poll task's join in both factory-reset paths and in the card format
// (runCardFormatNow), and at the end of setup.
namespace nimbus::sysreap {

[[noreturn]] void endThisTask();
void reapEnded();
// Round 2 (finding E): at a point where the loop is about to hold a long pass (a factory erase, the speech request,
// the end of setup), wait up to `ms` (10 ms steps) for the task named `name`, which has published its end, to park,
// deleting it (and any other booked worker) as it does. True when no task of that name is left. The loop task only.
bool reapTaskWithin(const char* name, uint32_t ms);

}  // namespace nimbus::sysreap
