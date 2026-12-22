#pragma once
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

#include "nimbus/harness/plain/engine.h"

// plain/surface.h - what the web pages say about an engine-2 chat (lane E2-P-SURF): the turn inspector
// (/api/lastturn), the turn log (/api/trace) and the summary card (/api/fold/status). Text for a person,
// never for a model. Each reads the chat the engine holds, so each must run where the engine runs its
// turns (tg_poll): src/net/web_engine2.cpp stages the ask and the turn task answers it between turns.
namespace agent {
namespace plain {
namespace surface {

inline constexpr size_t kTextMax = 1500000;   // one page of text: longer is cut, and says so
inline constexpr size_t kItemTextMax = 1000;  // one item's text in the turn log

// The last closed turn's request (exchange `round`, 1-based; 0 = the last one) rendered again from the
// stored items, with the turn's figures above it. When the render is refused, one true line says why.
// `found` false: no turn has closed since boot (the page says so).
std::string lastTurnText(const PlainEngine& e, size_t round, nimbus::orch::tx::ArenaAllocFn alloc,
                         nimbus::orch::tx::ArenaFreeFn release, bool& found);

// The turn log of one turn: every item the turn stored, in order, and its e item's figures. `row` is the
// day-stream row the turn's message mirrors (the web chat's turn id "m<hex>"); 0 = the last closed turn.
// `found` false: that turn is not in memory (summarized or older); the text says so.
std::string turnLogText(const PlainEngine& e, uint64_t row, bool& found);

// The summary card's JSON (the shape the Summary panel reads; engine 2's own fields: engine, summary,
// lines). `chat` is the conversation the card is for; `held` whether the engine holds it now.
std::string foldStatusJson(const PlainEngine* e, const std::string& chat, bool held, uint64_t nowEpoch);

// The one line a fold panel that has no meaning on engine 2 shows instead of nothing.
// The owner's copy pass of 15 Dec 2026 (lane E2-COPYA): the person's words for this file's page lines.
inline constexpr char kFoldNote[] =
    "The assistant updates this summary by itself as the conversation grows. Summarize Now updates it right away.";

// ---- the chat's per-turn chip (lane E2-Z5 G57) -------------------------------------------------------
// A turn's summary row (engine 1's ev:turnend keys, as orch::turnEndRowJson writes them): the host, the model that answered, a
// fall-back, the tool calls, the tokens, ok or the cause. Its tags name the turn as the answer row does, so
// the chat shows the chip and the Turn anatomy button (/api/trace?turn=m<row>, engine 2's own turn log).
std::string turnEndRow(const TurnOutcome& out, const std::string& host, const std::string& model, bool ok);
std::string turnEndTags(uint64_t row);

// ---- Summarize now (lane E2-Z5 G92) ---------------------------------------------------------------
// The page's "Summarize now" for one chat: one slot staged by the web task, taken by the turn task
// between turns (orchestrator_plain.cpp pollJobs: compactChat), as /clear's handoff. "" = the resident chat.
class FoldSlot {
 public:
  // False while a staged run waits (the page answers 429).
  bool stage(const std::string& chat) {
    std::lock_guard<std::mutex> lk(mx_);
    if (full_) return false;
    chat_ = chat;
    full_ = true;
    return true;
  }
  bool take(std::string& chat) {
    std::lock_guard<std::mutex> lk(mx_);
    if (!full_) return false;
    chat = chat_;
    full_ = false;
    return true;
  }
  // Staged and not taken yet.
  bool waiting() {
    std::lock_guard<std::mutex> lk(mx_);
    return full_;
  }

 private:
  std::mutex mx_;
  std::string chat_;
  bool full_ = false;
};
FoldSlot& foldSlot();

// E2-Z15 item 13: the chat Summarize now runs for: the posted chat (the form field, else the query), the owner's
// when none is named; only the web chat or the owner's. "" refuses (404). The web chat is never replaced.
inline std::string foldRunChat(const std::string& form, const std::string& query, const std::string& owner) {
  const std::string chat = !form.empty() ? form : !query.empty() ? query : owner;
  if (chat == "web") return chat;
  return !owner.empty() && chat == owner ? chat : std::string();
}

// ---- the web page's ask, answered by the turn task ------------------------------------------------
// The engine's arena and log belong to the task that runs the turns. A web page stages one ask here; that
// task answers it between turns (orchestrator_plain.cpp pollJobs); the page asks again until the answer is there
// (poll), and is told when a turn keeps the task busy past kAskWaitMs. One ask at a time: a second says "busy".
enum class Ask : uint8_t { None = 0, LastTurn = 1, Trace = 2, Fold = 3 };
struct AskReq {
  Ask kind = Ask::None;
  uint64_t arg = 0;      // Trace: the turn's day-stream row (0 = the last turn)
  size_t round = 0;      // LastTurn: which request (0 = the last)
  std::string chat;      // Fold: the conversation the card is for ("" = the resident one)
  uint32_t id = 0;
};
struct AskAnswer {
  std::string body;
};
inline constexpr uint32_t kAskWaitMs = 8000;        // how long an ask waits for the turn task to take it
inline constexpr uint32_t kAskStaleMs = 12000;      // an ask nobody took or collected by then is dropped

class AskBox {
 public:
  // The turn task: the staged ask, once (false: none).
  bool pending(AskReq& out) {
    std::lock_guard<std::mutex> lk(mx_);
    if (!live_ || taken_) return false;
    taken_ = true;
    out = req_;
    return true;
  }
  // Staged and not taken yet.
  bool waiting() {
    std::lock_guard<std::mutex> lk(mx_);
    return live_ && !taken_;
  }
  // The turn task: its answer.
  void answer(uint32_t id, std::string body) {
    std::lock_guard<std::mutex> lk(mx_);
    if (!live_ || id != req_.id) return;
    ans_.body = std::move(body);
    answered_ = true;
  }
  // Lane E2-Z72 (P-B): one page request, never held open. The same ask answered: its answer (Ready, the box freed).
  // The same ask not answered yet: Waiting (staged now when the box was free or stale), or TurnBusy once it sat
  // untaken for kAskWaitMs (a turn keeps the task: the ask is dropped). Another ask live: Other. The page answers
  // each at once; the browser asks again (the held chunked response ended empty after about 5 s on the classic,
  // its filler never called again).
  enum class Poll : uint8_t { Ready, Waiting, TurnBusy, Other };
  Poll poll(const AskReq& q, uint32_t nowMs, AskAnswer& out) {
    std::lock_guard<std::mutex> lk(mx_);
    const bool same = live_ && sameAsk(req_, q);
    if (live_ && !same && nowMs - at_ < kAskStaleMs) return Poll::Other;
    if (same && answered_ && nowMs - at_ < kAskStaleMs) {   // closing round: never an answer gone stale
      out = std::move(ans_);
      live_ = false;
      return Poll::Ready;
    }
    if (same && !taken_ && nowMs - at_ >= kAskWaitMs) {
      live_ = false;
      return Poll::TurnBusy;
    }
    if (same && nowMs - at_ < kAskStaleMs) return Poll::Waiting;
    req_ = q;   // free, stale, or the same ask gone stale: staged afresh
    req_.id = ++seq_ ? seq_ : ++seq_;
    live_ = true;
    taken_ = answered_ = false;
    at_ = nowMs;
    ans_.body.clear();
    return Poll::Waiting;
  }
  // Round 3: a turn ended. An ask answered before it and not collected is dropped (its page named the turn that was
  // last then), so the next request stages it again; an ask not answered yet stays.
  void invalidate() {
    std::lock_guard<std::mutex> lk(mx_);
    if (!answered_) return;
    live_ = taken_ = answered_ = false;
    ans_.body.clear();
  }
  static bool sameAsk(const AskReq& a, const AskReq& b) {
    return a.kind == b.kind && a.arg == b.arg && a.round == b.round && a.chat == b.chat;
  }

 private:
  std::mutex mx_;
  AskReq req_;
  AskAnswer ans_;
  uint32_t seq_ = 0;
  uint32_t at_ = 0;
  bool live_ = false, taken_ = false, answered_ = false;
};
AskBox& askBox();

// Lane E2-Z72 (P-B, PC-0576): the page's line while the turn task prepares the answer (the browser asks again).
inline constexpr char kPreparingText[] = "Loading the details. One moment.\n";
// Lane E2-Z72 closing round (PC-0576): the summary card's waiting answer (the page asks again; it never claims a turn).
// Only engine, state and why: it goes with a 503 the page asks again on, and the card is drawn from the 200 after it.
inline constexpr char kPreparingFoldJson[] =
    "{\"engine\":2,\"state\":\"busy\",\"why\":\"Loading the summary. One moment.\"}";
// The page's line when the turn task did not answer in time (a turn is running).
inline constexpr char kBusyText[] = "The assistant is answering right now. Try again when it's done.\n";
inline constexpr char kBusyFoldJson[] =
    "{\"engine\":2,\"state\":\"busy\",\"lastOk\":false,\"running\":false,\"queued\":false,\"cooldownS\":0,"
    "\"canRun\":false,\"why\":\"The assistant is answering right now. The summary shows when it's done.\","
    "\"lines\":[\"The assistant is answering right now. The summary shows when it's done.\"],\"chats\":[],"
    "\"summary\":\"\"}";

// What the turn task answers for `q`: the page's whole body. `e` null: no chat is held on the device now.
std::string answerAsk(const AskReq& q, const PlainEngine* e, const std::string& residentChat, uint64_t nowEpoch,
                      nimbus::orch::tx::ArenaAllocFn alloc, nimbus::orch::tx::ArenaFreeFn release);

}  // namespace surface
}  // namespace plain
}  // namespace agent
