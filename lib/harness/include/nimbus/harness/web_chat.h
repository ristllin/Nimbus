#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/orch/psram_alloc.h"   // WorkingAllocator - reply text rides PSRAM on the device

// web_chat - per-turn reply pairing for the device web chat (CUM-482).
//
// The bug this replaces: GET /api/chat served ONE global slot that every
// delivery to chat "web" overwrote, so an async delivery (a sub-agent synthesis,
// a spawn ack, a raw fallback) that landed between two turns was handed to the
// NEXT turn's first poll as its reply - off by one from then on.
//
// The book pairs strictly by turn:
//   * POST /api/chat books the message under a fresh turn id (open) BEFORE it is
//     injected, and returns that id to the client;
//   * when tg_poll starts the web turn, begin() claims the booked turn(s) the turn
//     answers (a CUM-398 batch folds several POSTs into one turn);
//   * every delivery to chat "web" between begin() and end() is that turn's
//     reply; a delivery outside a claimed turn is ASYNC - it bumps asyncSeq() for
//     the history watcher and is never attached to any turn;
//   * GET /api/chat?turn=<id> reads view(id): queued / running / answered.
//
// Why a turn id and not the episodic user row id: the user row is captured on
// tg_poll when the turn starts, after POST has answered, and a batch folds
// several POSTs into one row - so POST cannot know a row id. The episodic rows
// keep their turn:<user row id> tags exactly as before (the chat history view
// pairs by those); this book only answers "what was THIS POST's reply".
//
// Portable and single-threaded by contract: the device calls every method under
// one mutex (POST/GET on the AsyncTCP task, begin/deliver/end on tg_poll).
// Bounded: at most kMaxTurns entries; answered turns are evicted oldest-first.
// The message probes and reply texts live behind the WorkingAllocator (PSRAM on
// the device), so retained answers never sit on the scarce internal heap.
namespace agent {

class WebChatBook {
 public:
  enum class State : uint8_t { Unknown = 0, Queued = 1, Running = 2, Answered = 3 };
  struct View {
    State state = State::Unknown;
    std::string reply;   // Answered only: every delivery the turn made, in order
  };

  static constexpr size_t kMaxTurns = 8;   // > the inbound queue a client can fill
  // A booked turn that never started (its message was lost) stops reading as
  // queued after this long - the same 12 min backstop the legacy slot used.
  static constexpr uint32_t kQueuedMaxMs = 12UL * 60UL * 1000UL;
  // Bytes of a message used to recognize it in the turn text. The inbound queue
  // carries at most 4 KB of a message, so only a prefix is ever comparable.
  static constexpr size_t kProbeBytes = 256;

  // `seed` makes turn ids unique across restarts (the device seeds from its RNG)
  // so a client still polling an old id can never read a new turn. reseed() is
  // for a seed that only becomes trustworthy later; call it before the first open.
  explicit WebChatBook(uint32_t seed = 0) : seq_(seed) {}
  void reseed(uint32_t seed) { seq_ = seed; }

  // POST: book `text` as a new turn. Returns its id, or "" when the book is full
  // of unanswered turns (the route answers busy instead of pretending success).
  // The caller books and injects under one lock, so bookings are in queue order:
  // turns run FIFO and each claims the oldest matching booking - its own.
  // `files`: the message brings files (lane E2-IN1): it runs as a turn of its own whose text opens with their labels
  // (media_label.h), its words after "They wrote: "; without words the labels are all there is.
  std::string open(const std::string& text, uint32_t nowMs, bool files = false);
  // POST failed to inject the booked message: forget it.
  void cancel(const std::string& id);

  // tg_poll: a web turn starts with this text (one message verbatim, or the
  // CUM-398 "Message 1 of N" batch render). Claims the booked turns it answers
  // and returns how many (0 = an unbooked turn, e.g. a test inject; its
  // deliveries count as async). Booked turns queued AHEAD of the claimed ones
  // never ran (lost): they are answered empty so their clients stop waiting.
  int begin(const std::string& turnText);
  // A delivery to chat "web" (tg_poll, inside or outside a turn).
  void deliver(const std::string& text);
  // A delivery that is never a turn's reply, whatever is running: it only bumps
  // asyncSeq() so an open page re-renders its history (a routine's output).
  void deliverAsync(const std::string& text);
  // tg_poll: the web turn ended. Its claimed turns become Answered.
  void end();
  // tg_poll: the running turn's reply is whole (lane E2-LAT2): its claimed turns are Answered with it now, while the
  // turn goes on (the reply's check, the files). What the turn still delivers is not in that reply; the page draws it,
  // and the turn's summary, from the history: end() moves asyncSeq() for it, once every row is written. A turn that
  // delivered nothing yet stays Running.
  void answered();

  View view(const std::string& id, uint32_t nowMs) const;
  uint32_t asyncSeq() const { return asyncSeq_; }

 private:
  using PsText = std::basic_string<char, std::char_traits<char>,
                                   nimbus::orch::WorkingAllocator<char>>;
  struct Entry {
    std::string id;      // "w%08x" - inside the small-string buffer, no allocation
    PsText probe;        // first kProbeBytes of the message
    bool whole = true;   // the probe IS the whole message (it fit)
    bool files = false;  // it brings files: see open()
    State state = State::Queued;
    uint32_t openedMs = 0;
    PsText reply;
  };
  bool claimable(const Entry& e, const std::string& turnText, bool batch) const;
  size_t firstClaimable(const std::string& turnText, bool batch) const;   // size() = none
  void evictForOpen(uint32_t nowMs);

  std::vector<Entry> turns_;     // oldest first
  PsText current_;               // deliveries of the running turn so far
  bool inTurn_ = false;          // begin() claimed at least one booked turn
  bool answeredEarly_ = false;   // answered() handed that turn's reply over before its end
  uint32_t seq_;
  uint32_t asyncSeq_ = 0;
};

// One delivery to chat "web" (the device's orchSendSink), so the host suite drives
// the real routing. Every delivery reaches the book: inside a claimed turn it is
// that turn's reply, otherwise it is async (asyncSeq moves and an open page
// re-renders its history, where captureAssistant already put the text). A
// routine's delivery (`routine`: a loop's scheduled turn is running) is ALWAYS
// async (CUM-505): nobody is waiting on it, so it is never a turn's reply. Returns
// true when the caller must also fill the legacy single slot (clients that poll
// without a turn id) - never for a routine, whose text the next legacy poll would
// otherwise show as the answer to the owner's next message.
bool deliverToWebChat(WebChatBook& book, const std::string& text, bool routine);

// The no-turn-id slot for legacy clients (HIL legs, bench scripts, a page whose
// POST answer carried no turn id): the LAST reply delivered to the web chat.
// A poll READS it; only a poll on an idle device RETIRES it.
//
// Bench F03 (v4.9.0): the reply is delivered while the turn is still wrapping
// up, the client's own loop keeps polling while `busy` is set (more may still
// arrive), its poll lands in that window, the slot was consumed on read, and
// the client's final poll (pending false, busy 0) read an empty slot - the
// reply was lost with no way back, three turns in a row. A busy-window poll is
// an interim peek, never the final read; an idle poll is the final read and
// consumes. The slot answers the same reply on every busy poll, so a drain
// (tests/hil/run_scenarios.py run_turn) records a delivery once by deduping
// the peek re-reads.
//
// Portable and single-threaded by contract: the device calls every method under
// the same mutex as the book's (deliver on tg_poll, poll on the web task).
class WebLegacySlot {
 public:
  // A non-routine delivery to chat "web" (deliverToWebChat returned true).
  void deliver(const std::string& text) {
    if (text.empty()) return;
    reply_ = text;
    pending_ = true;
  }
  // The poll's read: the reply, retired only when the device is idle (no turn
  // in flight, no active jobs - the same `busy` the poll's own body reports).
  std::string poll(bool idle) {
    if (!pending_) return std::string();
    if (idle) pending_ = false;
    return reply_;
  }
  bool pending() const { return pending_; }

 private:
  std::string reply_;
  bool pending_ = false;
};

// ---- the /api/chat route bodies (portable: test_harness_webchat drives the
// real decision; the device handlers only adapt the HTTP request) -------------

// POST /api/chat accepted the message: {"ok":true,"turn":"<id>"}.
std::string chatPostJson(const std::string& turn);
// POST /api/chat could not queue the message (503). Why, from what the device already knows (ruling 202): the
// turn task is up, so a full queue means a reply is being finished (Busy, the old line); the task is not up, its
// start has not concluded this boot and the boot is not degraded, so it is still starting (Starting); otherwise it
// will not come back without a restart: a degraded boot, a task that failed to start or was ended (NotRunning).
enum class ChatRefusal : uint8_t { Busy, Starting, NotRunning };
ChatRefusal chatRefusalState(bool turnTaskUp, bool turnTaskStartConcluded, bool bootDegraded);
std::string chatRefusedJson(ChatRefusal why);
// Lane E2-D1: the turn task is gone for good (its start concluded and it is not alive): a message must not be booked
// and queued, since nothing drains the queue; the send refuses at once and the route says NotRunning.
inline bool chatGoneForGood(bool turnTaskUp, bool turnTaskStartConcluded) { return turnTaskStartConcluded && !turnTaskUp; }

struct ChatGetRequest {
  bool hasTurn = false;   // ?turn=<id> - this turn's reply (idempotent)
  std::string turn;
  bool watch = false;     // ?watch=1 - activity only, consumes nothing
};
struct ChatGetDeps {
  std::function<WebChatBook::View(const std::string& turn)> view;   // null => legacy only
  std::function<std::string()> legacyPoll;   // reads the legacy slot (WebLegacySlot::poll)
  std::function<bool()> legacyPending;       // null => "pending while empty" (old inference)
  std::function<void(uint32_t& asyncSeq, int& busy)> activity;   // nullable
};
// GET /api/chat. With a turn id: {turn, reply, pending, done, gone} for THAT turn
// only (a delivery between turns is never in it). With watch: activity only.
// Neither: the legacy single slot {reply, pending}. Every body adds {async, busy}
// when activity is wired, so the page can pick up async results by itself.
std::string chatGetJson(const ChatGetRequest& rq, const ChatGetDeps& d);

}  // namespace agent
