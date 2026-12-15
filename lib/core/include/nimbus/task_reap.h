#pragma once
#include <cstddef>

// task_reap - the book of worker tasks that ended and wait for another task to delete them (lane E2-M1).
//
// Why: a FreeRTOS task that deletes itself (vTaskDelete(NULL)) is cleaned up later by the idle task, on the
// idle task's own stack: its TCB and stack are freed and its thread-local deletion callbacks run there
// (pthread's key destructors, among them lwIP's per-thread semaphore free for any task that used a socket).
// IDLE0's stack is 1,024 B in the prebuilt libs (CONFIG_FREERTOS_IDLE_TASK_STACKSIZE), about 670 B of it
// usable below the coprocessor area. Crash c1efeadf (bench H2, 14 Dec 2026, test-e2 of 0883b2485): that
// clean-up reached multi_heap_free under sys_thread_sem_free, an interrupt landed there and switched context,
// and IDLE0's end-of-stack watchpoint fired: a panic and a restart.
// The rule now: a worker never deletes itself. It writes its handle here and suspends; the main loop
// (loopTask, about 2.5 KB free at its low water) deletes it with vTaskDelete(handle). A task that is not
// running is cleaned up at once in the caller, so the clean-up runs on the loop's stack, never the idle's.
//
// Portable (no FreeRTOS): handles are opaque pointers. The device guards the book with a spinlock and
// does nothing else inside it (src/sys/task_reaper.cpp).
namespace nimbus {
namespace sys {

class ReapBook {
 public:
  // A soft bound (round 2, finding E): every worker clears its busy flag before it parks, so a kind may start again
  // while its last one is still booked; the loop reaps once a pass and at the points it holds long (a factory erase,
  // the speech request, the end of setup). A full book never leads to a self-delete: the ninth worker waits (100 ms
  // steps) holding its own stack until the loop reaps.
  static constexpr size_t kMax = 8;

  // Book an ended task. False for a null handle, one already booked, or a full book (the caller waits
  // and asks again; it never deletes itself instead).
  bool add(void* h) {
    if (!h || n_ >= kMax) return false;
    for (size_t i = 0; i < n_; ++i)
      if (h_[i] == h) return false;
    h_[n_++] = h;
    return true;
  }
  // Take a deleted task out of the book (the others keep their order). False when it was not booked.
  bool remove(void* h) {
    for (size_t i = 0; i < n_; ++i) {
      if (h_[i] != h) continue;
      for (size_t j = i + 1; j < n_; ++j) h_[j - 1] = h_[j];
      h_[--n_] = nullptr;
      return true;
    }
    return false;
  }
  // The booked handles, oldest first, into `out` (at most kMax); returns how many.
  size_t copy(void* (&out)[kMax]) const {
    for (size_t i = 0; i < n_; ++i) out[i] = h_[i];
    return n_;
  }
  size_t size() const { return n_; }

 private:
  void* h_[kMax] = {};
  size_t n_ = 0;
};

}  // namespace sys
}  // namespace nimbus
