#pragma once
#include <cstddef>
#include <iterator>
#include <list>
#include <string>

// staged_batch - changes one task stages and another applies (lane E2-FIX650): the web page's changes of routines and
// wake-ups, staged on the web task, applied on the Telegram task between two turns. The page reads the list back after a
// change. A change that was taken but not applied yet has to count as waiting, or the page takes the old list for the result.
//
// So the changes stay in the list until they are applied. The stager only links a node in behind them (a node never moves and
// its text never changes), so the applying task reads its own part without the lock: open() and close() are called under the
// lock both share, next() outside it. Neither makes or frees memory.
namespace nimbus {
namespace orch {

class StagedBatch {
 public:
  // Under the lock: what is staged now is this batch.
  void open(const std::list<std::string>& staged) {
    left_ = staged.size();
    at_ = staged.begin();
    opened_ = left_ != 0;
  }
  // The next change of the batch, in the order staged; nullptr at its end.
  const std::string* next() {
    if (!left_) return nullptr;
    if (begun_) ++at_;   // the node behind it is of this batch: the stager is done with this one's link
    begun_ = true;
    --left_;
    return &*at_;
  }
  // Under the lock, when every change was applied: the batch leaves the list, into `done` (freed outside the lock).
  void close(std::list<std::string>& staged, std::list<std::string>& done) {
    if (opened_) done.splice(done.end(), staged, staged.begin(), std::next(at_));
    opened_ = false;
  }

 private:
  std::list<std::string>::const_iterator at_;
  size_t left_ = 0;
  bool begun_ = false, opened_ = false;
};

// An answer's JSON object with "queued":true as its first member, when a change waits (GET /api/wakeups).
inline std::string withQueued(std::string object, bool queued) {
  if (queued && object.size() > 2 && object[0] == '{') object.insert(1, "\"queued\":true,");
  return object;
}

}  // namespace orch
}  // namespace nimbus
