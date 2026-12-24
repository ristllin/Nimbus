#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/harness/plain/hooks.h"
#include "nimbus/harness/plain/turn.h"
#include "nimbus/orch/truth.h"

namespace nimbus {
namespace orch {
namespace tx {
class TxArena;
class TxFiles;
}  // namespace tx
}  // namespace orch
}  // namespace nimbus

// plain/truth.h - the truth check bound into the plain engine (PRD section 8.8; lane RB-G1). The
// check itself is lib/core's (nimbus::orch::truth, lane RB-G0: the measured probe, the facts item,
// the receipt line, the modes and their counters); this binds it to the engine's seams:
//
//   afterReply (HookSlot::Truth)       the reply is out (lane E2-LAT2: it never waits for its check):
//                                      this turn's effects and the chat's recent receipts are read
//                                      from the transcript (the arena's c and r items; RecentSource
//                                      for what is no longer resident) and the probe is asked. What it
//                                      finds is the turn's status line, a message of its own after the
//                                      reply: the failed-write receipt, or the one true line a flagged
//                                      reply gets (E2-Z30: nothing is held for another round).
//   afterDeliver (HookSlot::Truth)     the turn's check closes: counters, the mode move (nextMode),
//                                      the state saved; a shadow turn is queued.
//   idleStep (HookSlot::ShadowProbe)   shadow mode: one queued turn is probed after delivery;
//                                      counters only. It sends nothing and stores nothing.
//
// The probe never rewrites, drops or adds a stored item of its own: it reads the transcript. A
// probe request is not conversation: it goes through TruthDeps::probe (never the engine's
// transport), is counted in DeliverDecision::probes (the e item's probeRequests, their own column)
// and never in the head requests, the turn's tokens or the conversation's marks.
//
// Seam declared by lane RB-B0a; the body (plain_truth.cpp) is lane RB-G1's.
namespace agent {
namespace plain {

class ProgressReporter;

enum class TruthMode : uint8_t { Off = 0, ReceiptOnly = 1, Shadow = 2, Enforce = 3 };
inline const char* truthModeSlug(TruthMode m) {
  switch (m) {
    case TruthMode::Off: return "off";
    case TruthMode::ReceiptOnly: return "receipt";
    case TruthMode::Shadow: return "shadow";
    case TruthMode::Enforce: return "enforce";
  }
  return "off";
}

inline constexpr uint32_t kProbeTimeoutMs = nimbus::orch::truth::kProbeTimeoutMs;
// The recent receipts the probe is shown: the newest of the chat, as many as the old engine's ring.
inline constexpr size_t kRecentReceipts = nimbus::orch::fx::kRingEntries;

// One effect receipt read from the transcript: a c item of an effect tool and the r item that answers it.
struct Receipt {
  uint64_t q = 0;        // the r item
  uint32_t turn = 0;
  uint64_t epoch = 0;    // r.t (0: the clock was not set)
  std::string tool;      // the tool the call reached (a `more` call: its target)
  bool ok = false;
  std::string text;      // the result's first line (the receipt, or the tool's error)
  bool outside = false;  // `text` is an outside result's own words (its stub, the usual form, is the device's)
  bool routed = false;   // the call went through `more` (tool is the name it asked for)
  std::string target;    // E2-Z23 (G35): what the call changed (truth::targetOfArgs of its arguments)
  bool words = false;    // lane E2-CCH2: a send of text to the turn's own chat, where the reply arrives anyway
  bool list = false;     // lane E2-CCH2: the call only listed (schedule's): it changed nothing
};

// Receipts stored before the arena's oldest resident item (the card): the newest `want` of them
// with q < beforeQ, oldest first. `whole` says the list reaches the chat's first item (nothing older
// exists). False: the source could not read (the list is then unknown).
using RecentSource =
    std::function<bool(uint64_t beforeQ, size_t want, std::vector<Receipt>& out, bool& whole)>;

// What one turn's check did (TruthDeps::done): the parity rig's per-turn columns.
struct TruthReport {
  uint32_t turn = 0;
  nimbus::orch::truth::Truth mode = nimbus::orch::truth::Truth::ReceiptOnly;   // the turn's effective mode
  bool ringKnown = false;    // the recent receipts were the chat's whole record
  uint8_t probes = 0;        // probe requests sent for the reply
  bool held = false;         // the reply was held for one facts-only round
  bool retried = false;      // that round's reply went out
  bool receipt = false;      // a failed-write receipt went out
  bool shadowDue = false;    // queued for the idle step
  nimbus::orch::truth::Verdict first = nimbus::orch::truth::Verdict::Error;
};

struct TruthDeps {
  // The most the binding allows: Off registers nothing; ReceiptOnly never asks the probe; Shadow
  // and Enforce let the head's table row and stored state decide, up to that mode.
  TruthMode mode = TruthMode::Enforce;
  // The chat's arena (the engine's; required): this turn's effects and the recent receipts.
  const nimbus::orch::tx::TxArena* arena = nullptr;
  // Sends one probe request (the binding's transport and key: the device's TLS slot, nimbusd's
  // client, a test's script). Empty: no probe, every head receipt-only (counted as failures).
  nimbus::orch::truth::ProbeFn probe;
  // Every head's mode and counters (truth_state.json), shared by the chats; null: kept in RAM.
  nimbus::orch::truth::State* state = nullptr;
  std::function<void(const nimbus::orch::truth::State&)> save;   // after a turn changed it (optional)
  bool allowShadow = false;   // nextMode may move a head enforce -> shadow (PRD 8.8)
  RecentSource older;          // receipts older than the arena (optional; recentFromLog)
  std::function<int64_t()> now;   // epoch seconds (null: TurnCtx::startedAt)
  ProgressReporter* progress = nullptr;   // a hold ticks it (ProgressKind::ProviderWait)
  std::function<uint32_t()> nowMs;        // its clock (null: TurnCtx::startedMs)
  std::function<void(const TruthReport&)> done;   // each closed check (optional)
  // Does a name reach a tool (the registry's resolveName)? A `more` call to a name it does not reach
  // ran nothing and earns no receipt. Null: a name with a class row (orch::toolClassRow) reaches one.
  std::function<bool(const std::string& name)> resolves;
  // Lane E2-FIX610 (ruling 429): the chat is the owner's (null: it is). In any other a failed write whose error states
  // his account (ToolOutput::account, or a result of an earlier boot, whose mark is not kept) is named with no reason.
  bool (*ownerChat)(const void* ctx) = nullptr;   // a plain pointer: asked of the live binding, with no closure
  const void* ownerCtx = nullptr;
  // Lane E2-LAT2: called just before a probe goes out: the reply it is about is with the person, and the turn waits for
  // the answer from here on (up to kProbeTimeoutMs). A plain pointer, as ownerChat. Null: nobody to tell.
  void (*asking)(void* ctx) = nullptr;
  void* askingCtx = nullptr;
};

// Registers the three handlers. InvalidArgument (nothing registered) without an arena; Busy when a
// slot is taken; with mode Off nothing is registered.
Status installTruth(PlainHooks& hooks, const TruthDeps& deps);

// ---- the pieces, for the hosts and the tests -------------------------------------------------
// The receipt kind of an engine-2 tool (the noun of the receipt line): `effect` false is Read.
nimbus::orch::truth::Kind receiptKind(const std::string& tool, bool effect);
// The effect receipts of a sequence of items in q order (c and r items paired in their turn; any
// other kind is skipped): `out` gets one Receipt per answered effect call.
class ReceiptScan {
 public:
  void add(const nimbus::orch::tx::Item& it, std::vector<Receipt>& out);

 private:
  struct Open {
    uint32_t turn;
    std::string id, tool;
    bool effect, routed;
    std::string target;   // E2-Z23 (G35)
    bool words, list;     // Receipt::words, Receipt::list
  };
  std::vector<Open> open_;
};
// Lane E2-FBK1: what a turn had done before it failed, for the person, from its landed effect calls and their results (the
// engine's TurnState::writes): "\nAlready done: budget/week47.csv changed, a message sent."; "" when nothing was.
std::string doneLine(const std::vector<nimbus::orch::tx::Item>& writes);
// RecentSource over the chat's stored segments (TxFiles): reads whole segments backwards from the
// one before `beforeQ`, at most `maxSegments` of them (each one bounded read per slice).
RecentSource recentFromLog(nimbus::orch::tx::TxFiles& files, const std::string& chatKey, size_t maxSegments = 2);

}  // namespace plain
}  // namespace agent
