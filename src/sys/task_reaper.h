#pragma once

// task_reaper (device glue) - a worker task ends here instead of deleting itself, and the main loop
// deletes it (lane E2-M1; the rule and the crash it ends: lib/core nimbus/task_reap.h).
//
//   endThisTask()   last call of a worker: books the task and suspends it for good. Never returns.
//   reapEnded()     loopTask, once a pass: deletes every booked task that is suspended (vTaskDelete of a
//                   task that is not running cleans it up at once, on the caller's stack).
//
// No new task. The book's spinlock holds only the book (no log, no allocation inside it).
namespace nimbus::sysreap {

[[noreturn]] void endThisTask();
void reapEnded();
// Round 2 (finding E): at a point where the loop is about to hold a long pass (a factory erase, the speech request,
// the end of setup), wait up to `ms` (10 ms steps) for the task named `name`, which has published its end, to park,
// deleting it (and any other booked worker) as it does. True when no task of that name is left. The loop task only.
bool reapTaskWithin(const char* name, uint32_t ms);

}  // namespace nimbus::sysreap
