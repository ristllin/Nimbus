#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "nimbus/orch/command.h"
#include "nimbus/orch/owner_first.h"
#include "posix_platform.h"
#include "rig.h"
#include "waiting_messages.h"

// engine_thread - the daemon's concurrency layer (the one genuinely new design
// in Phase 0, §3.1).
//
// The engine's documented invariant is single-context: every entry point is
// called from ONE thread. So the daemon runs the whole rig on a single engine
// thread and feeds it through a request MAILBOX. Producers (the Telegram poll,
// the local HTTP control surface) never touch the engine directly; they post a
// task and, for a mutating call, either fire-and-forget or wait on a future.
//
// The critical property: control-surface READS must not queue behind a turn (a
// turn can hold the engine ~120 s across rounds; the relay gives up on a tunneled
// request after 25 s, so naive serialization 504s the web UI whenever the
// assistant is thinking). So state/health reads are served from a SNAPSHOT the
// engine thread refreshes after each turn and each pump tick - they take a short
// mutex over a plain struct and never enter the engine. Mutating calls that
// arrive mid-turn get an explicit busy signal rather than blocking.
namespace nimbusd {

struct StateSnapshot {
  bool     running = false;
  bool     turnInFlight = false;
  uint32_t turnCount = 0;
  int      vectors = 0;
  int      episodicMessages = 0;
  uint32_t sessionTokensIn = 0;
  uint32_t sessionTokensOut = 0;
  uint32_t lastTokensIn = 0;     // the most recent turn's billed tokens
  uint32_t lastTokensOut = 0;
  bool     providerConfigured = false;  // any provider key present (CUM-211 honest state)
  std::string lastHost;
  std::string sessionsJson = "[]";      // running and queued sub-agents (device sessionsJson)
  int         activeJobs = 0;           // ...how many, for the page's watcher
  bool        lastFallback = false;     // served-by of the most recent turn (CUM-236)
  std::string lastServedBy;
  std::string devName;
  uint64_t startedEpoch = 0;
};

// Engine 2's owner chat (lane E2-HOST, main.cpp builds it when NIMBUSD_ENGINE=2): which message
// it takes, the turn itself, and its idle step. Unset (the default): every turn runs on engine 1.
struct Engine2Route {
  std::function<bool(const std::string& chat, const std::string& text, bool photos)> takes;
  // The message's photos ride the turn (lane E2-P-HOST1: engine 2 takes a photo message too).
  std::function<void(const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos)> say;
  // Lane E2-CURC: what comes before the turn of such a message (new abilities and their prices, a greeting). Its words are
  // messages of their own: on the page they belong to no turn, so the question never reads them as its answer.
  std::function<void(const std::string& chat, const std::string& text, const std::vector<PhotoIn>& photos)> opens;
  std::function<bool(bool ownerWaiting)> idle;   // true when it did work
  std::function<void(const nimbus::tg::Tap& t)> tap;   // lane E2-ASK2: a tap on a card's button (hosted_asks.h)
  // Lane E2-Z2 (G01): the park's re-check of a parked head and the "answering again" line, in place of engine
  // 1's recheckTick while engine 2 runs. True when it asked.
  std::function<bool()> recheck;
  // Lane E2-Z2 (G26): POST /mcp on engine 2's own tool registry (its notes, routines and files); null: engine 1's.
  std::function<std::string(const std::string& rpc, const nimbus::orch::Principal& who)> mcp;
  // Lane E2-MOV1: what this start answered to a turn of the owner's that a kill had cut; once.
  std::function<std::string()> bootAnswer;
  std::function<std::string()> bootRefused;   // ... or the line why it could not, which the page has already
  // Lane E2-MOV1: starts the conversation of another person's chat, which finishes a turn a kill had cut and tells that
  // chat, as start() does for the owner's.
  std::function<void(const std::string& chat)> bootMember;
  // Lane E2-HST1: the stop of the daemon cut the voice note `say` just took, before a word of it was known: nobody was
  // told anything. Asked right after say; once.
  std::function<bool()> cut;
};

class EngineThread {
 public:
  explicit EngineThread(NimbusdRig* rig) : rig_(rig) {}
  // Set once, before start().
  void setEngine2(Engine2Route r) { e2_ = std::move(r); }
  // Lane E2-ASK2: a tap on a button, run between turns. Any thread. False: nobody takes taps here (engine 1).
  bool postTap(const nimbus::tg::Tap& t) {
    if (!e2_.tap) return false;
    postWork([this, t] { e2_.tap(t); });
    return true;
  }
  // Lane E2-MOV1: where messages are kept until their turn is over (waiting_messages.h). Unset: in memory only.
  // `notKept`: told on the sender's thread when a message that has to wait could not be kept. Set once, before start().
  void keepWaitingIn(std::string dir, std::function<void(const std::string& chat)> notKept = nullptr) {
    std::lock_guard<std::mutex> lk(waitMu_);
    waiting_.setDir(std::move(dir));
    notKept_ = std::move(notKept);
  }
  // Lane E2-HST1: the newest Telegram update of `bot` among what that process left (0: none). Asked before resumeWaiting().
  int32_t newestLeft(int64_t bot) {
    std::lock_guard<std::mutex> lk(waitMu_);
    return waiting_.newestLeft(bot);
  }
  // Runs what the process before this one was stopped or killed over. Called once the replies have a way out.
  void resumeWaiting() {
    leftUpTo_ = rig_->newestRow();
    std::vector<WaitingMessage> left;
    {
      std::lock_guard<std::mutex> lk(waitMu_);
      left = waiting_.takeLeft();
    }
    for (WaitingMessage& m : left) post([this, msg = std::move(m)] { resume(msg); });
  }
  ~EngineThread() { stop(); }

  void start() {
    if (running_.exchange(true)) return;
    snap_.devName = rig_->settings().devName;
    snap_.startedEpoch = vclock::epoch();
    refreshSnapshot();
    thread_ = std::thread([this] { run(); });
  }

  void stop() {
    if (!running_.exchange(false)) return;
    { std::lock_guard<std::mutex> lk(mu_); cv_.notify_all(); }
    if (thread_.joinable()) thread_.join();
  }

  // Fire-and-forget: enqueue an owner message to be run as a turn. Producers
  // (Telegram) use this - the reply is delivered through the rig's deliver hook.
  // `webTurn` is the web chat surface's per-turn correlation id (its prompt-row
  // seq); it is published as currentWebTurn() for the duration of the turn so the
  // delivery hook can tag each reply with the turn it answers (CUM-293). It is 0
  // for non-web producers (Telegram, the /message control path).
  // A member's message that arrives while another person's sub-agent work is in
  // flight waits in held_ and runs once that work is reported (runOrHold).
  // `ended` runs on the engine thread once the turn has finished, whatever it delivered.
  // False: the message runs, but could not be kept on the volume (waiting_messages.h); a sender it waits for is told.
  bool postMessage(const std::string& chatId, const std::string& text, uint64_t webTurn = 0,
                   std::function<void()> ended = nullptr, std::vector<PhotoIn> photos = {}, TgUpdateId update = {}) {
    Held m{chatId, text, webTurn, std::move(ended), std::move(photos), std::string(), 0};
    {
      WaitingMessage w;
      w.chat = m.chat;
      w.text = m.text;
      w.at = vclock::epoch();
      w.row = rig_->newestRow();
      w.photos = m.photos;
      w.update = update;
      std::lock_guard<std::mutex> lk(waitMu_);
      m.kept = waiting_.add(w, vclock::now() * 1000);
    }
    const bool kept = !m.kept.empty();
    if (!kept && notKept_ && busy()) notKept_(chatId);
    post([this, msg = std::move(m)] { runOrHold(msg); });
    return kept;
  }

  // The web turn id currently being run, or 0 when the running task is not a web
  // turn. Read by the reply delivery hook (main.cpp) to tag each reply with its
  // turn, so the web chat surface matches replies to turns by id, not by ring
  // position - robust to a turn that delivers zero or several messages (CUM-293).
  uint64_t currentWebTurn() const { return curWebTurn_.load(std::memory_order_acquire); }

  // Enqueue a scheduled/routine turn.
  void postScheduled(const std::string& chatId, const std::string& prompt,
                     const std::string& name, bool quietOk) {
    post([this, chatId, prompt, name, quietOk] {
      rig_->scheduled(chatId, prompt, name, quietOk);
    });
  }

  // Whoever takes it first: the call that starts, or its caller, who does not wait any longer (E2-HST1).
  using McpTicket = std::shared_ptr<std::atomic<bool>>;
  // Synchronous MCP dispatch, run ON the engine thread (the registry + memory
  // engines are single-context). The caller (HTTP /mcp) waits on the future.
  // Returns "" via the future only if the daemon is stopping.
  std::future<std::string> dispatchMcp(const std::string& jsonRpc, const nimbus::orch::Principal& who,
                                       McpTicket ticket = nullptr) {
    auto prom = std::make_shared<std::promise<std::string>>();
    auto fut = prom->get_future();
    post([this, jsonRpc, who, prom, ticket] {
      if (ticket && ticket->exchange(true)) return;   // withdrawn: its caller was told that nothing ran
      answer_ = [prom, out = e2_.mcp ? e2_.mcp(jsonRpc, who) : rig_->registry().handleRpc(jsonRpc, who)]() mutable {
        prom->set_value(std::move(out));
      };
    });
    return fut;
  }

  // Run a READ on the engine thread and return its result through a future. The
  // memory stores (vectors, episodic, scratchpad, files) are single-context, so a
  // web panel that reads them must not touch them from the HTTP thread while a
  // turn mutates them. The caller awaits with a short timeout and reports an
  // honest "busy" (503) if a turn is holding the engine - the web UI's pollers
  // skip that cycle and retry, never blocking the relay's 25 s tunnel budget.
  std::future<std::string> dispatchRead(std::function<std::string()> fn) {
    auto prom = std::make_shared<std::promise<std::string>>();
    auto fut = prom->get_future();
    // The task runs on the engine thread with NO try/catch around it (run()), so a
    // throw from fn() (e.g. bad_alloc mid-serialize) would take the whole daemon
    // down via std::terminate. Contain it here: on any exception the promise still
    // resolves (empty), and the awaiting handler reports an honest 503.
    post([this, fn, prom] {
      try {
        answer_ = [prom, out = fn()]() mutable { prom->set_value(std::move(out)); };
      } catch (...) {
        answer_ = [prom, why = std::current_exception()] { prom->set_exception(why); };
      }
    });
    return fut;
  }

  // A write whose caller goes on with its answer (the name a file is kept under): true with the answer in `out`, or false
  // and it never runs. Whoever takes the ticket first decides; one that has begun when the wait is over is waited for.
  bool settledWrite(std::function<std::string()> fn, uint32_t waitMs, std::string& out) {
    const auto ticket = std::make_shared<std::atomic<bool>>(false);
    auto fut = dispatchRead([fn, ticket] { return ticket->exchange(true) ? std::string() : fn(); });
    if (fut.wait_for(std::chrono::milliseconds(waitMs)) != std::future_status::ready && !ticket->exchange(true)) return false;
    try {
      out = fut.get();
      return true;
    } catch (...) {
      return false;
    }
  }

  // Fire-and-forget background work ON the engine thread, serialized with turns the
  // way the device serializes its verify/probe on the single work slot (e.g. the
  // Mistral workspace probe after a key or connectors write). An exception is
  // contained here, so a failed job can never take the daemon down.
  // It is NOT a turn: the snapshot's turnInFlight stays false while it runs, so a
  // web write queued behind it waits its short budget instead of being refused.
  void postWork(std::function<void()> fn) {
    post([fn] {
      try { fn(); } catch (...) {}
    }, /*background=*/true);
  }

  // Flush all durable stores ON the engine thread and wait. Used by the backup
  // endpoint so it captures a CONSISTENT on-disk state (nimbusd owns the
  // tmp->rename + append discipline; a naive tar of a live volume races it).
  void flushNow() {
    auto prom = std::make_shared<std::promise<void>>();
    auto fut = prom->get_future();
    post([this, prom] {
      rig_->flush();
      answer_ = [prom] { prom->set_value(); };
    });
    fut.wait();
  }

  // A read served from the snapshot - never enters the engine, so it returns
  // immediately even mid-turn.
  StateSnapshot snapshot() const {
    const bool idleWork = idleWorks();
    std::lock_guard<std::mutex> lk(snapMu_);
    StateSnapshot s = snap_;
    s.turnInFlight = s.turnInFlight || idleWork;
    return s;
  }

  // The test clock (lane RB-VCa, NIMBUSD_TEST_CLOCK=1 only): move the clock forward
  // by `sec` ON this thread, between tasks, so no turn ever sees time jump under it,
  // then run one idle step (pumpPeriodic: jobs, fold, routines, drain, spend) before
  // the future resolves. False when vclock refuses (no flag, or past its cap).
  // Queued behind any turn already waiting; the run loop's own pump follows as usual.
  std::future<bool> advanceClock(uint64_t sec) {
    auto prom = std::make_shared<std::promise<bool>>();
    auto fut = prom->get_future();
    post([this, sec, prom] {
      bool ok = false;
      try {
        ok = vclock::advance(sec);
        if (ok) pumpPeriodic();
      } catch (...) {}
      answer_ = [prom, ok] { prom->set_value(ok); };
    }, /*background=*/true);
    return fut;
  }
  // Idle steps run since start (each pumpPeriodic pass): the test clock route reports it.
  uint64_t idleSteps() const { return idleSteps_.load(); }

  bool running() const { return running_.load(); }
  // True while the engine thread executes ANY task (a turn, a read, background work,
  // a routine). A step of a sub-agent job and engine 2's idle step count only once they
  // have lasted 50 ms. A web read checks it to answer an honest busy at once instead of holding the single HTTP
  // thread behind a long background probe.
  bool busy() const { return busy_.load() || idleWorks(); }

 private:
  void post(std::function<void()> task, bool background = false) {
    std::lock_guard<std::mutex> lk(mu_);
    queue_.push_back(Task{std::move(task), background});
    cv_.notify_one();
  }

  void run() {
    while (running_.load()) {
      Task task;
      {
        std::unique_lock<std::mutex> lk(mu_);
        // Wake on a queued task, on shutdown, or every 1 s to pump periodic work.
        cv_.wait_for(lk, std::chrono::seconds(1),
                     [this] { return !queue_.empty() || !running_.load(); });
        if (!running_.load() && queue_.empty()) break;
        if (!queue_.empty()) { task = std::move(queue_.front()); queue_.pop_front(); }
      }
      if (task.fn) {
        busy_.store(true);
        if (!task.background) snapInFlight(true);
        task.fn();
        if (!task.background) {
          snapInFlight(false);
          ownerFirst_.noteTurnEnd(vclock::steadyMs());
        }
        busy_.store(false);
        if (answer_) std::exchange(answer_, nullptr)();
      }
      if (running_.load()) pumpPeriodic();
      // Refresh the snapshot (cheap) so uptime/state stay current.
      refreshSnapshot();
    }
    // Tasks may be left. A person's message among them is on the volume and runs at
    // the next start (resumeWaiting); an MCP promise left unset simply resolves as the
    // future dies - the HTTP handler treats that as a 503.
  }

  // Periodic work between tasks: jobs, fold, routines, memory, spend, parked
  // recheck, held release. Each step is skipped while stopping.
  void pumpPeriodic() {
    idleSteps_.fetch_add(1);
    if (running_.load()) pumpJobs();   // never start a sub dispatch while stopping
    if (running_.load()) foldTick();   // the conversation fold, between turns
    if (running_.load()) engine2Idle();   // engine 2's compaction, between turns
    if (running_.load()) routinesTick();   // at most one due routine or wake-up
    if (running_.load()) rig_->drainTick();   // memory writes queued during an embedding outage
    if (running_.load()) rig_->spendTick();   // lane DEF: the month rollover and owed notices
    if (running_.load()) rig_->discoveryTick();   // lane E2-C1: the next spaced pass of a connector sweep
    // A parked provider nothing else is calling. It blocks this thread, so it waits for
    // a quiet moment: a client's next message comes first (device parity, owner_first.h).
    if (running_.load() && ownerFirst_.parkRecheckMayStart(false, vclock::steadyMs())) {
      if (e2_.recheck) (void)e2_.recheck();
      else rig_->recheckTick();
    }
    if (running_.load()) releaseHeld();
  }

  // Sub-agent jobs (device parity: the orchestrator's pollJobs on every loop pass):
  // one JobEngine pump step after each task and on each idle tick (<= 1 s apart).
  // A step can dispatch a synchronous sub-session or run the synthesis turn, so one that lasts reads as in flight (an honest
  // busy, never a stall). Mostly it only asks whether the sub-agent is done: no work to refuse a request for (list 244).
  void pumpJobs() {
    if (!rig_->jobsBusy()) return;   // nothing queued, running or awaiting synthesis
    idleFrom_.store(vclock::steadyMs());
    try { rig_->pumpJobs(); } catch (...) {}   // a failed step must not end the daemon
    idleFrom_.store(-1);
  }

  // The conversation fold (device compactTick, after the job pump). A fold that runs
  // is a paid call on this thread, so it is marked in flight like a turn.
  void foldTick() {
    const auto mark = [this](bool on) {
      busy_.store(on);
      snapInFlight(on);
    };
    try { rig_->foldTick(mark); } catch (...) { mark(false); }
    rig_->noteFoldPumpEnd();
  }

  // Engine 2's idle step (its compaction): a paid call may run, so one that lasts reads as in flight. It comes behind every
  // task and once a second and nearly always has nothing to do: a request of that instant waits for it, and is not refused.
  void engine2Idle() {
    if (!e2_.idle) return;
    bool waiting = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      waiting = !queue_.empty();
    }
    idleFrom_.store(vclock::steadyMs());
    try { (void)e2_.idle(waiting); } catch (...) {}
    idleFrom_.store(-1);
  }
  static constexpr uint32_t kInstantMs = 50;
  bool idleWorks() const {
    const int64_t from = idleFrom_.load();
    return from >= 0 && vclock::steadyMs() - uint32_t(from) > kInstantMs;
  }

  // Routines (device: loops::checkDue on the job pump). A fire is a turn on this thread.
  void routinesTick() {
    const auto mark = [this](bool on) {
      busy_.store(on);
      snapInFlight(on);
    };
    try { rig_->loopsTick(mark); } catch (...) { mark(false); }
  }

  // A turn runs now, or waits in held_ while another person's sub-agent work is in
  // flight (the rig's turnMustWait). Bounded: past kHeldMax the oldest waiting
  // message is dropped, with a log line and a line to its sender, rather than
  // growing without limit.
 public:
  struct Held {
    std::string chat, text;
    uint64_t webTurn = 0;
    std::function<void()> ended;   // the turn finished (the web chat stops waiting)
    std::vector<PhotoIn> photos;   // shown to the head as images
    std::string kept;              // its name on the volume until its turn is over (waiting_messages.h)
    int starts = 0;                // how many times an earlier process started its turn
    uint32_t startRow = 0;         // ... and the history's newest row when it did
  };
  static constexpr size_t kHeldMax = 64;
  struct HeldQueue {
    std::deque<Held> items;
    void push(const Held& m) {
      if (items.size() >= kHeldMax) {
        std::fprintf(stderr, "[nimbusd] held-turn queue full - dropped a message for %s\n",
                     items.front().chat.c_str());
        if (items.front().ended) items.front().ended();   // whoever waits on it stops waiting
        items.pop_front();
      }
      items.push_back(m);
    }
  };

 private:
  static bool isNote(const Held& m) { return !m.photos.empty() && m.photos[0].note; }
  // Its turn starts. A command has no row of its own in the conversation, so it is never run a second time (what stands
  // beside a voice note is none). False: it is not on the volume any more.
  bool starting(const Held& m) {
    std::lock_guard<std::mutex> lk(waitMu_);
    if ((isNote(m) || !nimbus::orch::parseCommand(m.text).isCommand) && waiting_.mark(m.kept, m.starts + 1, rig_->newestRow())) return true;
    waiting_.remove(m.kept);
    return false;
  }
  // A voice note where engine 2 does not run: nobody can hear it, and its own words run. A chat that lost its access hears
  // nothing.
  void unheard(const Held& m) {
    if (!rig_->telegramAccess().mayConverse(m.chat)) return;
    rig_->tellChat(m.chat, kVoiceNotReceived);
    if (!m.text.empty() && !nimbus::orch::parseCommand(m.text).isCommand) rig_->sayWithPhotos(m.chat, m.text, {});
  }
  void answer(const Held& m) {
    const bool byEngine2 = e2_.say && e2_.takes && e2_.takes(m.chat, m.text, !m.photos.empty());
    if (byEngine2 && e2_.opens) e2_.opens(m.chat, m.text, m.photos);
    curWebTurn_.store(m.webTurn, std::memory_order_release);
    rig_->photoRowsSince(m.starts ? int64_t(m.startRow) : -1);
    if (byEngine2) e2_.say(m.chat, m.text, m.photos);
    else if (isNote(m)) unheard(m);
    else rig_->sayWithPhotos(m.chat, m.text, m.photos);
    rig_->photoRowsSince(-1);
    curWebTurn_.store(0, std::memory_order_release);
  }
  void over(const std::string& kept) {
    std::lock_guard<std::mutex> lk(waitMu_);
    waiting_.remove(kept);
  }
  // A message an earlier process left.
  void resume(const WaitingMessage& m) {
    constexpr uint64_t kDay = 86400;
    constexpr int kMaxStarts = 2;
    if (m.chat != kWebChatId && rig_->telegramAccess().roleOf(m.chat) == nimbus::orch::Role::Unknown) return over(m.id);
    if (rig_->clearedAfter(m.chat, m.row, leftUpTo_)) return over(m.id);   // on the older release that ran in between
    if (m.starts && rig_->personRowAfter(m.chat, m.startRow)) return tellBootAnswer(m);
    if (vclock::epoch() <= m.at + kDay && m.starts < kMaxStarts)
      return runOrHold(Held{m.chat, m.text, 0, nullptr, m.photos, m.id, m.starts, m.startRow});
    // Older than a day, or its turn ended the process twice: it stands in the conversation without an answer. A voice
    // note that nobody wrote down has nothing to stand there (E2-HST1), nor has a photo, and a command is nothing a
    // person said to the assistant. Its sender is told why nothing comes.
    const bool unheard = !m.photos.empty() && m.photos[0].note;
    if (!m.text.empty() && !nimbus::orch::parseCommand(m.text).isCommand)
      (void)rig_->captureEngine2Row(m.chat, "user", m.text, std::string());
    if (unheard) tellSender(m.chat, kVoiceNotReceived);
    else tellSender(m.chat, vclock::epoch() > m.at + kDay ? kWaitedTooLongLine : kStoppedTwiceLine);
    over(m.id);
  }
  // A line of the instance's own about a message of that chat. The page draws its history, so there it is a row too.
  void tellSender(const std::string& chat, const char* line) {
    rig_->tellChat(chat, line);
    if (chat == kWebChatId) (void)rig_->captureEngine2Row(chat, "system", line, orch::tx::kStoredTag);
  }
  // The conversation has the message. When engine 2 finished its cut turn at this start, the answer went to the page
  // alone (no chat was running yet): it goes to the chat that asked. Another person's conversation starts now.
  void tellBootAnswer(const WaitingMessage& m) {
    if (m.chat != kWebChatId && !rig_->telegramAccess().principalFor(m.chat).owner) {
      if (e2_.bootMember) e2_.bootMember(m.chat);
      return over(m.id);
    }
    const std::string answer = e2_.bootAnswer ? e2_.bootAnswer() : std::string();
    const std::string refused = e2_.bootRefused ? e2_.bootRefused() : std::string();
    if (m.chat != kWebChatId && !answer.empty()) rig_->tellChat(m.chat, answer);
    else if (m.chat != kWebChatId && !refused.empty()) rig_->sendOnly(m.chat, refused);
    over(m.id);
  }
  void runOrHold(const Held& m) {
    // Lane E2-HST1: the daemon is told to stop, and every wait for a service ends at once: what is on the volume is not
    // begun any more, so that the next start answers all of it, in order.
    if (!m.kept.empty() && gDaemonStop.load()) {
      if (m.ended) m.ended();
      return;
    }
    // A chat with an earlier message still waiting queues behind it (order kept).
    const bool behind = std::any_of(held_.items.begin(), held_.items.end(),
                                    [&m](const Held& h) { return h.chat == m.chat; });
    if (behind || rig_->turnMustWait(m.chat)) {
      if (held_.items.size() >= kHeldMax) {   // the oldest leaves, and its sender knows
        over(held_.items.front().kept);
        rig_->tellChat(held_.items.front().chat, kTooManyWaitLine);
      }
      held_.push(m);
      return;
    }
    const bool kept = starting(m);
    answer(m);
    const bool cut = e2_.cut && e2_.cut();   // a voice note: with its mark it is heard at the next start
    if (cut && !kept) rig_->tellChat(m.chat, kVoiceNotReceived);
    if (!cut) over(m.kept);
    if (m.ended) m.ended();
  }
  // Re-queue, in arrival order, every held message that may run now (each becomes
  // an ordinary task, so it is marked in flight like any turn).
  void releaseHeld() {
    std::deque<Held> still;
    for (auto& m : held_.items) {
      if (rig_->turnMustWait(m.chat)) still.push_back(std::move(m));
      else post([this, msg = std::move(m)] { runOrHold(msg); });
    }
    held_.items.swap(still);
  }

  void snapInFlight(bool v) {
    std::lock_guard<std::mutex> lk(snapMu_);
    snap_.turnInFlight = v;
  }

  void refreshSnapshot() {
    StateSnapshot s;
    s.running = running_.load();
    // Session totals across engine rebuilds (a key or model save rebuilds the engine
    // and used to zero these, CUM-546).
    s.turnCount = rig_->turnCount();
    s.vectors = rig_->vectors().size();
    s.episodicMessages = rig_->episodic().messageCount();
    const nimbus::orch::TokenUsage su = rig_->sessionUsage();
    s.sessionTokensIn = su.promptTokens;
    s.sessionTokensOut = su.completionTokens;
    s.lastTokensIn = rig_->lastTurnUsage().promptTokens;
    s.lastTokensOut = rig_->lastTurnUsage().completionTokens;
    s.providerConfigured = rig_->anyProviderConfigured();
    // Served-by of the most recent turn (CUM-236). Read on the engine thread (the
    // only writer, via the onTurnEnd hook) and published under snapMu_, so the HTTP
    // thread never races a std::string mid-reassignment.
    s.lastFallback = rig_->lastFallback();
    s.lastServedBy = rig_->lastServedBy();
    s.devName = rig_->settings().devName;
    s.sessionsJson = rig_->sessionsJson();
    s.activeJobs = rig_->activeJobCount();
    {
      std::lock_guard<std::mutex> lk(snapMu_);
      s.turnInFlight = snap_.turnInFlight;  // preserve the in-flight flag
      s.startedEpoch = snap_.startedEpoch;
      snap_ = s;
    }
  }

  NimbusdRig* rig_;
  std::thread thread_;
  std::atomic<bool> running_{false};

  std::mutex mu_;
  std::condition_variable cv_;
  struct Task {
    std::function<void()> fn;
    bool background = false;   // postWork: runs serialized, but is not a turn
  };
  std::deque<Task> queue_;
  // Engine thread only. What the task that ran tells whoever waits for it: once the engine does not count as busy with it
  // any more, or that caller's next request would be refused as busy although nothing runs.
  std::function<void()> answer_;
  std::atomic<uint64_t> curWebTurn_{0};   // web turn id of the running task (0 = none)
  std::atomic<bool> busy_{false};          // any task / pump step executing now
  std::atomic<int64_t> idleFrom_{-1};      // when a job's step or engine 2's idle step began (steadyMs; -1: none runs)
  std::atomic<uint64_t> idleSteps_{0};     // pumpPeriodic passes (the test clock route)
  std::mutex waitMu_;
  std::function<void(const std::string& chat)> notKept_;
  WaitingMessages waiting_;         // every message whose turn is not over, on the volume (E2-MOV1)
  HeldQueue held_;                  // turns waiting on another namespace (engine thread)
  uint32_t leftUpTo_ = 0;           // the history's newest row when resumeWaiting was called
  Engine2Route e2_;                 // engine 2's owner chat (unset: engine 1 only)
  nimbus::orch::OwnerFirstGate ownerFirst_;   // engine thread only: the idle re-check waits for a quiet moment)

  mutable std::mutex snapMu_;
  StateSnapshot snap_;
};

}  // namespace nimbusd
