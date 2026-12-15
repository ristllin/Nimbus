#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "nimbus/attention.h"           // nimbus::attn::Event (head Running/Offline arc)
#include "nimbus/harness/apply.h"       // ApplyDeps / ApplyState / applyTurn (Stage E)
#include "nimbus/harness/compose.h"     // ComposeInputs / composeInstructions (Stage D)
#include "nimbus/harness/config.h"      // HarnessConfig
#include "nimbus/harness/head_tools.h"  // HeadTools (mid-turn tool loop context)
#include "nimbus/harness/hooks.h"       // Hooks / TurnDebugEv
#include "nimbus/harness/jobs.h"        // JobEngine (fresh results + keyFromTag)
#include "nimbus/harness/platform.h"    // Platform (nowMs / freeHeap / delayMs)
#include "nimbus/harness/conv_cache.h"     // ConvCache - the chat's rows after thru between turns
#include "nimbus/harness/conversation.h"   // FoldSlice - the history fold slice (histV2)
#include "nimbus/orch/budget.h"            // ContextBudget - the head's history marks
#include "nimbus/harness/fold_ladder.h"    // FoldResult / FoldRung - the fold's ladder
#include "nimbus/harness/skill_attach.h"   // AttachPick - the [ACTIVE SKILLS] picks (F1)
#include "nimbus/orch/owner_prefs.h"     // lane QFIX: renderMemoryRoutingHint
#include "nimbus/orch/request_budget.h"  // SendFloorCounts - the send floor rounds (RB-BGb)
#include "nimbus/orch/episodic.h"       // EpisodicMessage (historyRows)
#include "nimbus/orch/failure_chain.h"  // FailureChain - the turn's causes
#include "nimbus/orch/fallback_rules.h" // ErrorClass - the pending [FALLBACK] note's class
#include "nimbus/orch/loops.h"          // FireOutcome (scheduled-turn result)
#include "nimbus/orch/token_usage.h"
#include "nimbus/orch/turn_spend.h"     // TurnSpend - the turn's per-host spend
#include "nimbus/orch/tool_registry.h"  // ToolRegistry::Spec (toolSpecs closure)
#include "nimbus/orch/truth.h"          // truth::Binding, TurnCheck - the truth check (RB-G0)
#include "nimbus/orch/unattended_policy.h"   // TurnClass - what an unattended turn may do (RB-Q2a)

// engine - the TURN ORCHESTRATION, lifted from src/agent/orchestrator.cpp
// (Stage G, the final lift). One TurnEngine owns the full turn pipeline: the
// TurnGuard (in-flight flag + head ring arc), associative recall, World-prompt
// composition, host pick + per-host "host|convId" conversation state, the
// per-provider token-budget failover, the head tool-loop wiring, the
// retry/failover ladder (same-host fresh-conv retry, priority walk, the
// no-retry-once-a-tool-ran guard), usage/turn-counter accounting, parse +
// reply SALVAGE, and the portable applyTurn threading - plus maybeConsolidate
// (auto-synthesis), handleMessage's turn core, injectScheduledTurn, and the
// stuck-turn reaper. Every owner-visible string and log line moved
// BYTE-IDENTICAL (test_harness_turn pins the load-bearing ones). The device
// keeps only glue: sinks, NVS/PSRAM surfaces, the Telegram /loops intercept,
// and thin public-API forwards.
namespace agent {

// One stateful head-orchestrator turn on a provider host: send system
// (instructions) + user (inputs), get the strict orch_turn JSON back. convId is
// in-out (provider conversation continuity; "" = fresh). tools non-null =>
// run the bounded multi-turn tool-use loop instead of the single shot. The
// DEVICE registers three String<->std::string wrappers around the existing
// orchTurn* adapters (adapters themselves untouched); tests register fakes.
using ProviderTurnFn = std::function<bool(
    std::string& convId, const std::string& instructions, const std::string& inputs,
    std::string& outJson, std::string& err, const HeadTools* tools,
    nimbus::orch::TokenUsage* usage)>;

// The engine-owned multi-provider fabric loop (Stage 2 phase 5): the device
// registers providers::runFabricLoop bound to its ProviderDeps. hostList is the
// priority-ordered, pre-filtered (keyed + in-budget) host set; notify fires once
// per mid-turn provider switch (from, to) for the owner notice. `spend` (lane T)
// receives what EACH host billed, filed under its own model - a TurnSpend, not a
// summed TokenUsage, so a caller that still passes a sum does not compile.
using FabricLoopFn = std::function<bool(
    const std::vector<std::string>& hostList, const std::string& instructions,
    const std::string& inputs, std::string& outJson, std::string& err,
    const HeadTools& ht, nimbus::orch::TurnSpend* spend,
    const std::function<void(const std::string& fromHost,
                             const std::string& toHost)>& notify)>;

namespace providers {
struct HostPark;   // why a host is parked (providers.h)
}

// Registry: host name -> ProviderTurnFn. An unknown host fails with the same
// "host 'X' unavailable" error the device lambda produced, so it fails over.
class ProviderHosts {
 public:
  // Lane K's billing and auth park on the paths outside the fabric loop: the
  // single-shot ladder and the context fold skip a parked host and feed the park
  // with every answer and failure, so a refused host is asked once per episode on
  // every path, not once per turn. `parked` is a read, never a claim of the re-check: the
  // wire claims it when the request leaves. The device binds these to providers::hostParked,
  // noteHostFailed and unparkHost over its ProviderDeps (the park's key and model
  // fingerprint is the fabric's). Unset = no host is ever parked.
  std::function<bool(const std::string& host, providers::HostPark* why)> parked;
  std::function<void(const std::string& host, nimbus::orch::StepErr kind, int httpStatus)> failed;
  std::function<void(const std::string& host)> answered;
  bool isParked(const std::string& host, providers::HostPark* why = nullptr) const {
    return parked && parked(host, why);
  }
  // A failed request there, typed from its error line (classifyStepError).
  void noteFailed(const std::string& host, const std::string& err) const;
  void noteAnswered(const std::string& host) const {
    if (answered) answered(host);
  }

  // Optional fabric loop - when set AND cfg.loop.midTurnFailover() is true, the
  // engine routes LOOP turns here; ProviderTurnFn stays the single-shot (and
  // gate-off) path.
  FabricLoopFn fabric;
  // Which hosts the fabric can actually drive (device wires
  // providers::fabricSupports). Absent = every registered host. Without this
  // gate a CUSTOM head entered the fabric, whose step table only knows the
  // three cloud providers, and the turn failed "unknown host" with zero HTTP
  // (2026-08-12 regression - the head-on-custom path was unreachable under
  // default knobs since the fabric landed).
  std::function<bool(const std::string&)> fabricSupports;

  void add(std::string host, ProviderTurnFn fn) { hosts_[std::move(host)] = std::move(fn); }
  bool has(const std::string& host) const {
    auto it = hosts_.find(host);
    return it != hosts_.end() && (bool)it->second;
  }
  bool run(const std::string& host, std::string& convId, const std::string& instructions,
           const std::string& inputs, std::string& outJson, std::string& err,
           const HeadTools* tools, nimbus::orch::TokenUsage* usage) const {
    auto it = hosts_.find(host);
    if (it == hosts_.end() || !it->second) {
      err = "host '" + host + "' unavailable";
      return false;
    }
    return it->second(convId, instructions, inputs, outJson, err, tools, usage);
  }

 private:
  std::map<std::string, ProviderTurnFn> hosts_;
};

// Per-chat provider-conversation map (Release B2). The NVS value holds
// "chat=host|convId;chat2=host|convId;..." (legacy single "host|convId" values
// carry no chat key and are DISCARDED - one fresh conversation per chat at
// upgrade, the same reset a failover does routinely). Bounded at 8 entries,
// oldest dropped first. Pure string ops - host-tested.
std::string convMapGet(const std::string& raw, const std::string& chat,
                       const std::string& host);
std::string convMapSet(std::string raw, const std::string& chat,
                       const std::string& host, const std::string& convId);

// CUM-404: may a chat/turn be admitted, given the internal-heap facts? BOTH the
// total-free starvation backstop AND the largest-contiguous-block guard must clear -
// fragmentation, not total free, is what fails a turn's mbedTLS handshake allocation,
// so a device that is fragmented-but-ample (free high, largest low) is correctly
// refused while a healthy-but-low-total device is admitted. Pure + host-tested; a
// largestBlock of 0xFFFFFFFF (the harness sentinel for an unwired closure) makes the
// largest-block half a no-op, so a test or host build with no largest hook behaves as
// a total-free gate only. Mirrors nimbus::cloud::relayCanDial's two-floor shape.
inline bool turnHeapOk(uint32_t freeInternal, uint32_t largestBlock,
                       uint32_t freeFloor, uint32_t largestFloor) {
  return freeInternal >= freeFloor && largestBlock >= largestFloor;
}

// CUM-523: tools that can only deliver over Telegram (reply.telegram, files.send).
// A turn that cannot deliver over Telegram (HarnessConfig::telegramDeliverable)
// is never offered them.
bool isTelegramOnlyTool(const std::string& name);

// histV2: where a chat's verbatim history starts (row ids; "" = none).
struct HistoryMarks {
  std::string thru;        // the newest row the fold summary covers
  std::string softStart;   // the overflow shift: rows up to it are hidden until a fold
  uint32_t foldEpoch = 0;  // the chat's fold count, for a cache that must drop on a fold (0 = unknown)
  uint32_t foldUnix = 0;   // when the summary was last written (unix seconds; 0 = never or no clock)
};

// What one turn's history read cost (the context line's "hist ... ms ... card reads lock
// ... ms"): wall time of the whole read, card reads the store made for it, and time inside
// the store reads (memory::Lock is held there).
struct HistoryReadStats {
  uint32_t ms = 0;
  uint32_t lockMs = 0;
  uint32_t cardReads = 0;
};

// histV2: one read of a chat's conversation rows (Deps::historyRows): at most `limit`,
// newest first and strictly older than `before` ("" = from the newest); or, when `after`
// is set, strictly newer than it and OLDEST first (MsgQuery::after: the fold's forward
// read from thru, and the conversation cache's read of what is newer than it holds).
struct HistoryQuery {
  HistoryQuery() = default;
  explicit HistoryQuery(size_t lim, std::string beforeId = std::string(), std::string afterId = std::string())
      : limit(lim), before(std::move(beforeId)), after(std::move(afterId)) {}
  size_t limit = 0;
  std::string before;
  std::string after;
  // Where the binding puts what the store says about the page (nullptr = not wanted):
  // above all, for an after read, that newer rows remain past a page the store's read
  // budget cut short (newerExists, nextAfter; an EMPTY page can carry it) and a span the
  // card would not give back (unreadable). Bindings pass it to EpisodicStore::query.
  nimbus::orch::EpiQueryInfo* info = nullptr;
};

class TurnEngine {
 public:
  struct Deps {
    HarnessConfig cfg;
    Platform platform;      // nowMs + freeHeap + delayMs (the 400 ms retry pause)
    Hooks hooks;            // onTurnDebug -> the device's /api/lastturn PSRAM capture
    JobEngine* jobs = nullptr;  // fresh results + sessionInfos ([ACTIVE SESSIONS])
    ProviderHosts hosts;
    ApplyDeps apply;        // the device-built execution table (Stage E)

    // Owner delivery (device: Telegram reply queue + full-queue logging).
    std::function<void(const std::string& chatId, const std::string& text)> deliver;
    // CUM-826: asked right after a delivery to `chatId` returned (apply's or the
    // engine's): true when it queued no content of its own and the chat's history row
    // is the owner's copy (the device: the web chat while a routine fires, whose page
    // re-renders its history; a full reply queue). The fire spoke only once that row
    // is written. Null = every delivery queues its content.
    std::function<bool(const std::string& chatId)> deliveryNeedsRow;
    // The owner's switch (RB-Q2a, ruling 76 item 7): his routines may use his connectors and
    // start sub-agents. Null or false: a routine reads, sets its follow-up and replies.
    std::function<bool()> routineGrants;
    // Attention-event sink (device: attn::Router via g_sinks.event). Nullable.
    std::function<void(const nimbus::attn::Event&)> event;
    // Sound cue, execution-only: "turnstart" (device: sfx TurnStart). Nullable.
    std::function<void(const char* cue)> fire;

    // Associative recall for the user's message (device: memory::recallFor -
    // embed + VDB search; when embeddings cannot serve it, a keyword scan that
    // says so in RecallOut::degraded). Nullable => no recall.
    std::function<nimbus::orch::RecallOut(const std::string& userText,
                                          const nimbus::orch::Principal& who)> recall;
    // Notes for this chat from the pending-embed drain ("[MEMORY] queued mem_write
    // ... -> now stored"), taken once; they join the turn's MEMORY RESULTS.
    // Nullable => none.
    std::function<std::string(const std::string& chatId)> memNotes;
    // Gather the LIVE prompt inputs (devName/hostLabel/directive/running
    // memory/HAL+fault hardware manifest/sessions/scratchpad). The engine
    // fills tools/loopOn/recalled itself so "advertised == callable" is a
    // structural property, then calls agent::composeInstructions.
    // chatId = the turn's routing chat, so the device can fill the per-chat
    // RECENT CONVERSATION window (Release B1). Pseudo-chats (web/serial/voice)
    // get their own windows for free.
    std::function<ComposeInputs(const std::string& chatId)> composeInputs;
    // Registry tool advertisements for THIS turn's caller (device:
    // memory::registry().toolSpecsFor(who)). W14: principal-scoped - an
    // admin-only tool is not advertised to a member/guest turn, because it
    // would refuse at dispatch anyway ("advertised == callable"). The engine
    // passes the same Principal it uses for recall + dispatch.
    std::function<std::vector<nimbus::orch::ToolRegistry::Spec>(
        const nimbus::orch::Principal&)> toolSpecs;
    // One MCP JSON-RPC request -> response (device: memory::handleMcp - the
    // SAME Lock + dispatch + persist path external MCP clients use).
    std::function<std::string(const std::string& jsonRpcRequest,
                              const nimbus::orch::Principal& who)> mcpDispatch;
    // Per-provider capability + connector catalog (device: connectors::catalog).
    // `headCallsTools`: the config's tool loop is on and the head runs one (the
    // models.list rule), so the head's own web.search may be offered.
    std::function<std::string(bool headCallsTools)> connectorsCatalog;
    // What holds a provider off for SUB-AGENTS (the Spawn seam; device:
    // orchestrator::providerPause): [SPAWN CAPACITY] and the [AVAILABLE PROVIDERS]
    // marking read it, so they agree with the catalog. Null = no park is known (only
    // the budget check): never the head's Chat read (check of c962b5d0).
    std::function<nimbus::orch::HeadPause(const std::string& provider)> spawnPause;
    // Does a head on `host` run the tool loop (orch::headRunsToolLoop)? Decides whether
    // the catalog offers the head's own web.search. Null = hosts.fabricSupports.
    std::function<bool(const std::string& host)> headRunsTools;
    // W15: the ambient [SKILLS] index (device: skills::indexText) - one line per
    // capsule so the model can PULL a playbook with skill.get. A skill the
    // per-turn context never NAMES is a skill the model will never reach for.
    std::function<std::string()> skillsIndex;
    // F1 attach (lane I): the skills that ride this chat's turns. picksFor(chat)
    // returns the pinned + sticky picks (the device's RAM AttachTable over its
    // SkillStore); body(id) returns the text that runs (the approved version).
    // The engine renders the [ACTIVE SKILLS] block (portable skillsAttachText)
    // into the per-turn INPUT - never the static prompt, whose bytes must not
    // change with a read (the provider cache keeps working).
    std::function<std::vector<AttachPick>(const std::string& chatId)> skillsPicks;
    std::function<std::string(const std::string& id)> skillBody;
    // The engine calls this after a head-loop skill.get succeeded, with the
    // chat the turn runs in: the device notes (chat, id) in its attach table.
    std::function<void(const std::string& chat, const std::string& id)> skillUsed;
    // Model choice list per provider for the [AVAILABLE MODELS] block. MUST be the
    // same derivation the spawn validator accepts (device: the shared
    // nimbus::orch::effectiveModelChoices over the harvested list - CUM-486), so
    // the head is never offered a model that validation coerces away.
    std::function<std::string(const std::string& provider)> modelChoices;
    // How fresh that list is, appended after it ("(list from 2026-10-22, may miss newer
    // models)"; device: the model store's fetch date). Nullable: no note, the line is
    // byte-identical to before (lane F, honest freshness).
    std::function<std::string(const std::string& provider)> modelListNote;
    // A pending one-time owner notice about the model lists ("" for none; device: a
    // stored pick a fresh list no longer names). Taken at the start of an owner-facing
    // turn and held like a switch notice. Nullable.
    std::function<std::string()> takeModelNotice;
    // Episodic auto-capture of the owner's message (session row + user row with
    // the engine-sanitized "from:<name>" tag). Nullable.
    std::function<void(const std::string& chatId, const std::string& text,
                       const std::string& fromTag)> episodicCaptureUser;
    // The first allow-listed chat (scheduled-turn default target).
    std::function<std::string()> firstAllowedChat;
    // Journal compaction after a consolidation turn (device: g_journal.gc()).
    std::function<void()> journalGc;
    // Recent-results spill for clamped tool results (Context Fabric, nullable):
    // full text -> the results ring; returns the results.get handle the
    // truncation marker embeds. Device: orchestrator::resultsPut("tool", ...).
    // `ns` is the OWNING tenant (the turn Principal's namespace) - reads of the
    // ring are scoped to it, so a clamped result cannot leak across chats.
    std::function<std::string(const std::string& name, const std::string& fullText,
                              const std::string& ns)> spillResult;

    // ---- histV2: the turn-structured history (conversation.h) --------------
    // All nullable. histV2 is on only when the switch says so AND rows can be
    // read and the user row's id comes back; otherwise the device's window and
    // the previous capture stay byte-identical.
    std::function<bool()> histV2;
    // The chat's conversation rows (message and media kinds), newest first, the
    // read HistoryQuery describes (strictly older than `before`, at most `limit`).
    std::function<std::vector<nimbus::orch::EpisodicMessage>(const std::string& chatId, const HistoryQuery& q)>
        historyRows;
    // Ruling 90 (RB-Q2b): the stored conversation searched by words, the search memory.episodic
    // uses (the store's lexical rule; the RAM ring, then at most kEarlierCardReads card reads; no
    // paid call). Null = the
    // turn carries no earlier-conversation recall.
    std::function<std::vector<nimbus::orch::EpisodicMessage>(const nimbus::orch::MsgQuery& q)> searchStore;
    // Capture the owner's row (text = what the sender sent, tags = from:, att:,
    // src:, sent:) and return its id: the in-flight turn the window leaves out.
    std::function<std::string(const std::string& chatId, const std::string& text,
                              const std::string& tags)> captureUserRow;
    // A seedless turn's trigger row (role system), written just before the
    // turn's first assistant row, so a silent routine leaves nothing.
    std::function<void(const std::string& chatId, const std::string& text,
                       const std::string& tags)> captureTrigger;
    // The chat's fold anchor and overflow shift ({thru, softStart}), and the
    // shift's advance (persisted with the turn).
    std::function<HistoryMarks(const std::string& chatId)> historyMarks;
    std::function<void(const std::string& chatId, const std::string& softStart)> noteHistoryShift;
    // Lane CTXR1, a head with room: the rendered bytes of the window a turn just built (the
    // conversation after thru the request carries), so the fold trigger compares the soft
    // mark with the history after thru as the window measures it (FoldStore::noteHistoryBytes).
    std::function<void(const std::string& chatId, size_t bytes)> noteHistoryBytes;
    // The automatic fold's byte trigger, as the fold driver reads it (its triggerBytes hook:
    // the owner's Compact threshold over the head's budget). An owner's trigger below the
    // head's soft mark makes the fold slice keep a tail in proportion; unwired or 0 = the
    // head's own marks.
    std::function<uint32_t()> foldTriggerBytes;
    // The prompt as this fabric's requests send it, for a request refitted inside a head's own
    // loop (the hosted Virtual Nimbus rewrites its device wording). Unwired = as composed.
    std::function<std::string(const std::string& instructions)> requestPrompt;
    // Lane POL2: observe a completed owner-facing turn for the open-question list
    // (open_questions.h observeOpenQ: a reply that mentions an item marks it
    // raised, the owner's message re-opens or withdraws one). The chat rides along
    // so the wiring observes only the owner's own turns - a member's message
    // must not re-open or suppress the owner's items. Returns a log
    // line, "" when nothing changed. Unwired = no open list on this host.
    std::function<std::string(const std::string& chatId, const std::string& ownerText,
                              const std::string& reply)> openqObserve;
    // Minutes east of UTC for day markers and send times (unwired = UTC).
    std::function<int32_t()> utcOffsetMin;
    // The same, valid at a unix time: DST and zone changes apply to each row at its own
    // time. Unwired = utcOffsetMin for every row.
    OffsetAt utcOffsetAt;
    // RB-REC5: the device's day start in minutes past local midnight (setting day_starts,
    // orch/day_start.h): before it the per-turn clock line names the day still running.
    // Unwired = 04:00.
    std::function<uint16_t()> dayStartMin;

    // RB-G0: the truth check's binding (the probe, the chat's ring, the stored modes). Null:
    // no check (host tests, a build without it).
    nimbus::orch::truth::Binding* truth = nullptr;
    // RB-Q3a: the chat's effects ring (RB-FX) behind the recent-actions source; its newest
    // receipts ride every turn's per-turn block (compose.h renderRecentActions). nullptr =
    // no block. Must outlive the engine.
    RecentActionsSource* recentActions = nullptr;
  };

  // Heap floors, defaulted to src/agent/agent_config.h's values so the
  // portable lib never includes that header. (CUM-404: total-free floors are a
  // conservative starvation backstop; turnMinLargestBlock is the real gate.)
  struct Tuning {
    uint32_t turnHardFloor      = 12000;  // ORCH_TURN_HARD_FLOOR (total-free backstop)
    uint32_t recallMinHeap      = 12000;  // ORCH_RECALL_MIN_HEAP (== the turn hard floor)
    uint32_t autoTurnMinHeap    = 14000;  // ORCH_AUTO_TURN_MIN_HEAP (+2000 above the interactive floor)
    uint32_t loopMinHeap        = 12000;  // ORCH_LOOP_MIN_HEAP
    uint32_t turnMinLargestBlock = 5000;  // ORCH_TURN_MIN_LARGEST_BLOCK (largest contiguous
                                          // internal block a turn's mbedTLS handshake needs;
                                          // CUM-404 v2 == relay_heap.h kRelayHeapFloorLargest,
                                          // CYD-safe. NOT provider_verify's one-shot 8000)
  };

  TurnEngine(Deps d, Tuning t);
  // (Two ctors, not one defaulted arg: a `Tuning t = {}` default needs the
  // NSDMIs before the class is complete - clang rejects it.)
  explicit TurnEngine(Deps d) : TurnEngine(std::move(d), Tuning()) {}

  // Run ONE orchestrator turn: recall for the user's message, assemble the
  // World prompt, pick the host (with same-host retry + cross-host failover),
  // parse the turn, apply its fields. userText is the raw owner message (empty
  // for synthesis turns) - used only to drive associative recall.
  bool runTurn(const std::string& inputs, const std::string& chatId,
               const std::string& userText);

  // The TURN CORE of the device's handleMessage (the /loops owner-command
  // intercept, clearAsk and drainStaged stay device-side, called before this).
  void handleMessage(const std::string& text, const std::string& fromName,
                     const std::string& chatId);

  // Run a Local Loops scheduled turn (mirrors the auto-synthesis turn but with
  // a [SCHEDULED LOOP] preamble; recall runs for the prompt). loopId (optional,
  // additive) feeds the spend-attribution tag "loop:<id>"; empty => "loop".
  // quietOk (additive; a quiet routine): an all-empty turn delivers nothing -
  // the bare "Done." fallback is suppressed (ApplyState.quietFallback), and every
  // engine notice is held. (The nightly dream is not a turn: it makes no model call.)
  // once (W20): a self-set single wakeup - renders a [WAKEUP] preamble instead
  // (calling a one-shot the model armed for itself a "recurring task" is a lie
  // the honesty rails would then have to argue with). ownerReminder (W22): the
  // one-shot was set by the OWNER via /remind - [REMINDER] framing, since "you
  // scheduled this for yourself" would be false. selfWakeup (owner design,
  // 9/11 Nov): a self-wakeup record (id prefix "sw") - renders a [SELF-WAKEUP]
  // preamble carrying the note, one short turn under read-only tools (nothing this
  // turn does may change anything); the note is re-checked before it is sent.
  // Every fire runs under the unattended policy of its class (unattended_policy.h).
  nimbus::orch::FireOutcome injectScheduledTurn(const std::string& chatId,
                                                const std::string& prompt,
                                                const std::string& name,
                                                const std::string& loopId = "",
                                                bool quietOk = false,
                                                bool once = false,
                                                bool ownerReminder = false,
                                                bool selfWakeup = false);

  // A message the harness already sent to a chat with no model call (the fixed update
  // notice, RB-Q2a): stored as the chat's assistant row, so later turns know it was said.
  // Its row carries no effect or skill tags of the turn before it.
  void recordNotice(const std::string& chatId, const std::string& text);
  // The configured head is not where a turn would run now: it is over its token
  // budget, parked or paused, so the turn fails over to another provider.
  bool headOnFallback() const;

  // The auto-synthesis (consolidation) turn - wired as the JobEngine's
  // synthesize closure by the device.
  void maybeConsolidate(const std::string& chatId);

  // Stuck-turn reaper: if a turn has been in flight longer than the loop
  // budget + 2 min margin, presume the turn task dead - free the head arc +
  // clear the flag. Returns true when it fired (caller repaints).
  bool reapStuckTurn(uint32_t nowMs);

  // v3.6.0 context fold (plans/compaction-plan.md, prism-revised design): ONE
  // single-shot summarization call for a chat. Deliberately NOT a turn - no
  // delivery, no recall, no tool loop, no conv-map read/write, no assistant
  // capture, no turnInFlight/ring state, and it never touches lastTurnUsage_
  // (Local Loops metering isolation; its spend is ledgered as "compact").
  // The caller (device pump, on tg_poll) supplies the previous anchored summary
  // and the episodic digest, stores the returned summary FIRST, then resets the
  // chat's provider chain via clearChatConv. Fail-soft: false on heap/budget
  // gate, provider failure, or an empty/unparseable summary - the caller's
  // breaker decides what happens next.
  // Deferred = a gate (heap/budget/turn-in-flight) said "not now" - retry on a
  // later pump pass, and the caller must NOT count it against the breaker (a
  // low-heap window after a turn burned the breaker as if the provider failed -
  // live-caught by the L15 degraded-fold row). Failed = a real attempt failed.
  // The values and Pending (a paced cycle with rungs left) are fold_ladder.h's.
  using FoldResult = agent::FoldResult;

  // TRUE when a fold could run right now (heap, keyed host, budget, no turn in
  // flight). The caller MUST check this before doing anything visible or
  // expensive: runFold's own gates fire after the notice + digest would already
  // have been paid, and a persistent defer (low heap, month-long budget cap)
  // otherwise repeats them every pump pass - an owner-visible notice loop.
  bool canFoldNow() const;
  // The idle re-check: when a parked provider's re-check is due, one small real request
  // on the caller's task (the fold pump: the same single task, the same one TLS slot).
  // True when a request went out. Cheap when nothing is due, so a pump may call it often.
  bool recheckParkedHost();
  // Keyed, in-budget fold hosts (orchHost first, then priority; <=3). Public so
  // tests can pin the ladder order without scripting a provider.
  std::vector<std::string> foldHostCandidates() const;
  // A whole fold cycle in one call (tools and tests): every rung of foldRungs() in
  // order until one answers. The device and the VN pace a cycle with FoldDriver.
  // `producedBytes`, when given, receives the model's raw summary size before
  // capSummary trimmed it (L19-27: the ev:compact row reports both).
  FoldResult runFold(const std::string& chatId, const std::string& prevSummary,
                     const std::string& digest, std::string& outSummary,
                     size_t* producedBytes = nullptr);
  // The fold's ladder (fold_ladder.h), in the order a cycle tries it, each rung's
  // model resolved (no (host, model) twice).
  std::vector<FoldRung> foldRungs() const;
  // ONE rung of a fold: runFold's gates, then its attempt on `rung.host` alone (on
  // `rung.model` when set and the host is a direct one, through
  // providers::ScopedModelOverride), metered and read as runFold reads it. A host the
  // ladder does not hold now (unkeyed, over budget, parked) defers, as an empty ladder
  // does. `report`, when given, says what came of it (`model`: "" = the host's own).
  FoldResult runFoldRung(const std::string& chatId, const std::string& prevSummary,
                         const std::string& digest, const FoldRung& rung, std::string& outSummary,
                         FoldRungReport* report = nullptr);

  // Reset ONE chat's provider conversation (fold write-order step 2; also the
  // reactive-overflow recovery). Other chats' threads stay intact - unlike the
  // web convReset, which clears the whole map.
  void clearChatConv(const std::string& chatId);

  // P6: the tool loop is the default turn path, but it must have headroom above
  // the single-TLS + per-round floor. This single predicate decides BOTH what
  // the prompt advertises (composeInstructions) and whether the loop actually
  // runs (runTurn), so "advertised == callable" holds even when memory pressure
  // forces a single-shot turn.
  bool loopActiveNow() const;
  // CUM-523: the Telegram answer sampled for the turn in flight (the last turn's when none
  // is). The turn's tool list, channel hint, compose wording and capability line
  // all follow it; device text served mid-turn (skill bodies, tool results)
  // reads it too, so one turn never disagrees with itself.
  bool turnTelegram() const { return turnTelegram_; }
  // CUM-523: files.send for the turn in flight - its Telegram sample AND a chat
  // files.send can deliver to (a public-mode guest turn has the first only).
  bool turnFileSend() const { return turnFileSend_; }
  // The same gate against a supplied heap reading - runTurn gates on the
  // turn-ENTRY heap so recall's transient dip can't defer the loop (see the
  // rationale at the top of runTurn).
  bool loopActiveAt(uint32_t heap) const;

  // CUM-211: is ANY orchestrator provider actually routable right now - a
  // registered host (openai/anthropic/mistral, or a configured custom/LAN
  // endpoint) that also has a key? Budget-agnostic on purpose: an over-budget
  // provider IS configured and has its own honest reply, so it must not read as
  // "no provider". handleMessage checks this BEFORE running a paid/failing turn,
  // so an unroutable chat gets a deterministic local "no provider set up" reply
  // instead of a silent drop or a misleading 401 - on every channel, and
  // precisely when nothing else works (a local message, no round-trip needed).
  bool anyProviderConfigured() const;

  bool turnInFlight() const { return turnInFlight_; }
  uint32_t headJobKey() const { return keyFromTag("head"); }
  bool inScheduledTurn() const { return scheduledTurn_; }
  // The class of the turn in flight for the unattended policy (RB-Q2a): Attended for a
  // person's turn, else the fire's class or SubagentReport. A scheduled turn whose class
  // was never set reads as a Routine (fail closed).
  nimbus::orch::TurnClass unattendedClass() const {
    if (turnSource_ == TurnSource::Synthesis) return nimbus::orch::TurnClass::SubagentReport;
    if (!scheduledTurn_) return nimbus::orch::TurnClass::Attended;
    return fireClass_ == nimbus::orch::TurnClass::Attended ? nimbus::orch::TurnClass::Routine : fireClass_;
  }
  // What the unattended policy reads about the turn in flight (ruling 76).
  nimbus::orch::UnattendedFacts unattendedFacts() const;
  // Lane J: did this turn read outside content (a media row folded in, or an
  // external-tainted tool result)? Read-only, for the device's prefs taint rail.
  bool externalContentSeen() const { return externalContentSeen_; }
  const std::string& lastInstructions() const { return lastInstructions_; }
  const std::string& currentChat() const { return curChat_; }
  // A mid-loop reply.telegram/reply.speak already answered THIS turn's chat -
  // applyTurn then suppresses its bare "Done." fallback (device sendToChat
  // reports it here). The reply reached the owner, so the fire spoke too.
  // `text` is what it sent to this chat (kept, bounded, so a tts that fails later in the turn
  // never sends the same words a second time).
  void noteToolReplied(const std::string& text = std::string()) {
    toolReplied_ = true;
    spoke_ = true;
    if (!text.empty() && toolReplyTexts_.size() < kToolReplyKeep)
      toolReplyTexts_.emplace_back(text.data(), text.size() < kToolReplyBytes ? text.size() : kToolReplyBytes);
  }
  // CUM-826: the model's text reached the owner on a path the engine does not see (a
  // tool sent it to another allowlisted chat of the owner). Called once the send was
  // handed over (queued or delivered), never before.
  void noteSpoke() { spoke_ = true; }

  // The last turn's billed total, on EVERY exit (a failed turn's spend too): a
  // scheduled fire reports its own spend, never a previous turn's.
  nimbus::orch::TokenUsage lastTurnUsage() const { return lastTurnUsage_; }
  // The effect ledger of the current (or last) turn: what it really did.
  const nimbus::orch::TurnEffects& turnEffects() const { return turnFx_; }
  // The tags of the assistant row being captured now: S's fx: tag, and under
  // histV2 its out: kind (reply / ask / tts).
  std::string assistantRowTags() const;
  // histV2 on for this engine (the switch and the seams it needs are wired).
  bool histV2On() const;
  // H3: the next fold's slice of this chat - the turns after the fold anchor, read
  // forward from it (oldest first, the cold region included), beyond the verbatim tail
  // the fold keeps (the head's historyKeepBytes; v5.1.1's low water and day on the floor
  // branch), rendered up to `capBytes` (conversation.h foldSlice). Empty = nothing worth
  // a summary.
  FoldSlice historyFoldSlice(const std::string& chatId, size_t capBytes, bool manual);
  // Lane H: one page of the conversation cache's newest-first fill (the chat filled last,
  // still short of its anchor), for the idle pump: after a boot the chat's rows reach the
  // cache a page a pass. False = nothing to fill (or a turn is running).
  bool historyIdleStep();
  // The history read of the turn in flight (or the last one): what it cost and found.
  const HistoryReadStats& historyRead() const { return histRead_; }
  // The window the turn in flight (or the last one) sent: kept turns, the shift, and the
  // live rows after thru it does not carry (HistoryWindow::leftOut).
  const HistoryWindow& lastHistoryWindow() const { return lastWindow_; }
  // The last turn's earlier-conversation recall: lines added and the search's wall time.
  uint32_t lastEarlierLines() const { return earlierLines_; }
  uint32_t lastEarlierMs() const { return earlierMs_; }
  // Engine notices a quiet background turn held back since boot (never delivered).
  uint32_t quietNoticesHeld() const { return quietNoticesHeld_; }
  nimbus::orch::TokenUsage sessionUsage() const { return sessionUsage_; }
  uint32_t turnCount() const { return turnCount_; }

  // W6: paint/clear the "head" ring arc from OUTSIDE a turn (the main-loop
  // reconciler), so the orchestrator's arc persists while its children run.
  // Running (blue comet) when lit, Offline when cleared.
  void setHeadArc(bool lit);

 private:
  // runTurn with the turn's one Telegram sample: handleMessage and the scheduled
  // turn sample before they write their hint / delivery line into the inputs.
  bool runTurn(const std::string& inputs, const std::string& chatId,
               const std::string& userText, bool telegram);
  // L24: what is left of a turn a failed allocation unwound (runTurn's handler): its
  // spend metered once, its inputs put back if it asked nobody, the owner told once,
  // the end hook paired. May itself throw (the handler swallows a second failure).
  void endTurnAfterFailedAllocation(const std::string& chatId);
  // CUM-523: the live Telegram predicate for a turn on `chatId`
  // (HarnessConfig::telegramDeliverable; unset = true). Sampled ONCE, at turn
  // entry; everything after reads turnTelegram().
  bool telegramOn(const std::string& chatId) const;
  // This chat's parked [MEMORY RESULTS] block ("" when none), consumed.
  std::string takePendingMemResults(const std::string& chatId);
  // After a turn: keep this chat's freshly parked results (stamped with the park
  // order) or drop its empty slot, then evict the oldest parked chats past the cap.
  void parkMemResults(const std::string& chatId);
  // CUM-538: this chat's "[SPAWN REFUSED]" block ("" when none).
  std::string takeSpawnNotes(const std::string& chatId);
  // The [SPAWN REFUSED] block around a chat's refusal lines.
  static std::string refusedBlock(const std::string& notes, bool mayHaveRun);
  // Lane L: the [SPAWN CAPACITY] sentence on how keyed providers run subs.
  std::string syncCapacityText() const;
  // A billing refusal's owner notice: once per episode (billingNoticeDue, shared
  // with the embedding seam), held without taking the latch on a quiet turn.
  bool recheckableHost(const std::string& host) const;   // recheckParkedHost's gates
  // One fold request on `host` (a rung's), gated, metered and read; `report` says what came of it.
  FoldResult runFoldOn(const std::string& chatId, const std::string& prevSummary, const std::string& digest,
                       const std::string& host, std::string& outSummary, FoldRungReport& report);
  void askParkedHost(const std::string& host);           // its one small request
  void deliverBillingNotice(const std::string& chatId, const std::string& host,
                            const std::string& text);
  // L19-13 d: a provider-switch notice raised while a turn runs is HELD, not sent:
  // a turn that fails folds what it held into its ONE final notice (the owner got
  // three messages per failed turn on 19 Oct), a turn that is served sends it just
  // before its reply. `latchHost` names the provider of a refusal notice (out of
  // credit, or a refused key: `kind` Billing or Auth): its once-per-episode latch is
  // taken when it is held (a quiet turn leaves it armed).
  void holdNotice(const std::string& text, const std::string& latchHost = std::string(),
                  nimbus::orch::StepErr kind = nimbus::orch::StepErr::None);
  void flushHeldNotices(const std::string& chatId);
  // The held notices' share of a failed turn's final notice: one next-step line per
  // provider that refused, by the one cause decision ("Anthropic: Check the account on their
  // website.", "OpenAI: Update the key under Assistant > Models."; "" when none). Clears the hold.
  std::string foldHeldNotices();
  // L19-13 d/e, L19-14: the one owner message of a failed turn: `head` ("That didn't
  // finish - <cause>."), then "Your message was not answered." when nothing ran, or
  // what the turn already did, then the running-helpers line with `advice`, then the
  // folded notices.
  void deliverFailure(const std::string& chatId, const std::string& head, int activeJobs,
                      const std::string& advice, bool nothingRan);
  // Lane PARK: the reply to a turn that failed at `host` out of credit or on a refused
  // key (`kind` Billing or Auth; a refusal, or the park's refusal with no request):
  // the notice once per episode, then one short answer, then nothing
  // (orch::refusalTurnAnswer).
  void deliverParkedRefusal(const std::string& chatId, const std::string& host, nimbus::orch::StepErr kind,
                            int activeJobs, bool nothingRan);
  // An answer that was not applied (cut or unreadable) whose raw text carries a spawn
  // item: nothing in it ran, so the head hears that its spawns did not start (the ledger
  // line and a [SPAWN REFUSED] note). Read from the answer's structure, never its words.
  void noteUnappliedSpawns(const std::string& chatId, const std::string& rawAnswer);
  std::string buildDynamicContext(const std::string& chatId);
  // RB-Q3a (day_context.cpp): the chat's recent actions into the per-turn block
  // (Deps::recentActions); no ledger block and no keyword playbook ride any prompt.
  void applyRecentActions(ComposeInputs& ci) const;
  // modelsTool: the CONFIG's loop toggle is on, models.list is registered and the
  // head runs a tool loop, so [AVAILABLE MODELS] is the one pointer line instead
  // of the per-provider lists. Config-keyed, never this turn's heap gate: the
  // catalogs ride the CACHED static block (prism row 1).
  std::string buildStableCatalogs(bool modelsTool = false, bool headCallsTools = true);
 public:
  // The head the next turn will run on - the ONE resolution runTurn and the
  // [THIS TURN RUNS ON] line's "asked for" use (explicit orchHost, else the first keyed priority
  // host, else the verified router head). The device sizes the RECENT
  // CONVERSATION window for this head (CUM-485) instead of a store-side guess
  // that does not know the router fallback.
  std::string headHost() const;
 private:
  std::string jobsSummaryText() const;
  static const char* channelOf(const std::string& chatId);
  void emitHead(uint8_t ringStatus);
  // One seam for every ENGINE notice (failure replies, provider-switch and budget
  // notices, the pre-turn local replies). True when the owner received it (false:
  // a quiet turn held it), and a delivered notice is also the chat's history row -
  // a device with no armed Telegram channel drains-and-discards its reply queue,
  // so the row is the one channel an unarmed owner (the web page, the episodic
  // reads) ever sees (storm finding 2, 24 Oct). `modelText`: the text is the
  // model's own (a salvaged answer), so the fire spoke once it is handed over.
  bool deliver(const std::string& chatId, const std::string& text, bool modelText = false);
  uint32_t nowMs() const { return d_.platform.nowMs ? d_.platform.nowMs() : 0; }
  uint32_t freeHeap() const { return d_.platform.freeHeap ? d_.platform.freeHeap() : 0xFFFFFFFFu; }
  // Largest contiguous free INTERNAL block (CUM-404). Unwired => 0xFFFFFFFF, so the
  // largest-block guard is a no-op on a host/test build that does not script it.
  uint32_t largestFreeBlock() const {
    return d_.platform.largestFreeBlock ? d_.platform.largestFreeBlock() : 0xFFFFFFFFu;
  }

  Deps   d_;
  Tuning t_;
  // R3 (G1): the turn-start gaps per chat, for the Anthropic TTL table
  // (prompt_layout.h). RAM only (a restart starts over on 5 minutes).
  layout::TurnGaps turnGaps_;

  volatile bool turnInFlight_ = false;
  volatile uint32_t turnStartMs_ = 0;   // nowMs() at TurnGuard ctor (stuck-turn reaper)
  std::string curChat_;                 // routing chatId of the in-flight turn
  volatile bool toolReplied_ = false;   // a mid-loop reply already answered this turn
  // CUM-826: the one "spoke" fact of a fire - model text reached the owner (apply's
  // delivery or speech, a salvaged answer, a tool's send), set only after the hand-over
  // returned. A quiet turn's held text does not count. Cleared at fire entry and at
  // each turn's start; FireOutcome.answered reads it.
  volatile bool spoke_ = false;
  bool fireServed_ = false;   // the fire's runTurn returned true (recorded before its bookkeeping)
  static constexpr size_t kToolReplyKeep = 8;
  static constexpr size_t kToolReplyBytes = 2048;
  decltype(ApplyState::toolReplyTexts) toolReplyTexts_;   // ...and what it said (this turn)
  volatile bool turnTelegram_ = true;   // CUM-523: this turn's one Telegram sample (read cross-task)
  volatile bool turnFileSend_ = true;   // CUM-523: and whether files.send can deliver on it
  bool scheduledTurn_ = false;          // a Local Loops / synthesis (unattended) turn is running
  bool quietTurn_ = false;              // a quiet routine: suppress the bare-"Done." fallback this turn
  bool selfWakeupTurn_ = false;         // a self-wakeup record is firing: read-only tools, one short turn
  // Lane ECHO (owner design, 9/11 Nov): a background turn's reply captured during
  // quiet hours instead of delivered at night - rides TurnEndEv.wakeReply so the
  // onTurnEnd glue arms ONE self-wakeup for the end of quiet hours.
  std::string wakeReply_;
  // F1 (lane I): this turn's skills - what buildDynamicContext attached (the
  // picks) and what a head skill.get read. The ids join the assistant row's
  // skills: tag, so a later turn answers "did you use the skill?" from the row.
  std::vector<AttachPick> attachPicks_;
  std::vector<std::string> skillsUsed_;
  void noteSkillUsed(const std::string& id);   // dedup, at most 4 ids
  uint32_t quietNoticesHeld_ = 0;       // engine notices a quiet turn held back (tests, diagnostics)
  struct HeldNotice {
    std::string text;
    std::string latchHost;   // "" = a switch notice; else the provider whose refusal (credit or key) it tells
    nimbus::orch::StepErr kind = nimbus::orch::StepErr::None;   // Billing or Auth when latchHost is set
  };
  std::vector<HeldNotice> heldNotices_;   // this turn's switch notices (L19-13 d)
  std::string keylessPinTold_;            // HOST-FALLBACK: the keyless pin the owner was told about
  // True while a quiet scheduled turn runs: every engine notice is held (deliver)
  // and the one-notice billing latch is left armed (lane M x lane K).
  bool holdingNotices() const { return scheduledTurn_ && quietTurn_; }
  // CUM-536: this turn's [FRESH RESULTS] include a result whose connector never
  // ran. Set by the entry wrappers from takeFreshResults; while set, the turn's
  // memory writes (mem_write[] and the loop's memory.write tool) are refused.
  bool unverifiedTurn_ = false;
  // Lane L: the entry wrappers fold sub-agent results into this turn (external
  // content); runTurn seeds externalContentSeen_ from it, and a tool whose
  // output is external (orch::toolTaint) sets it mid-turn. The leak-repair gate
  // keeps recovered actions only while it is false.
  bool freshInTurn_ = false;
  bool externalContentSeen_ = false;
  bool lastTurnSpoke_ = false;   // the last applied turn delivered a reply, an ask or a tool reply
  // Spend-attribution tag + hook source for the CURRENT turn, set by the entry
  // wrappers (handleMessage "turn"/Owner, maybeConsolidate "synthesis",
  // injectScheduledTurn "loop:<id>") and reset to the owner default after.
  std::string attribution_ = "turn";
  TurnSource  turnSource_ = TurnSource::Owner;
  // The class of the scheduled fire in flight (injectScheduledTurn); Attended otherwise.
  nimbus::orch::TurnClass fireClass_ = nimbus::orch::TurnClass::Attended;
  uint8_t wakeHops_ = 0;                   // unattended wakeup fires since the owner last wrote
  std::vector<std::string> artifacts_;     // files the report turn's results name ([saved: ...])
  uint32_t routineRun_ = 0;                // the run of a routine fire the owner's switch lets spend
  void noteWrote(const std::string& chatId, bool owner);   // a person's message: its chat's run

  nimbus::orch::TokenUsage sessionUsage_;   // running sum of billed tokens since boot
  uint32_t                 turnCount_ = 0;  // non-empty turns since boot
  nimbus::orch::TokenUsage lastTurnUsage_;  // real usage of the last completed turn (loops)
  std::string lastReply_;               // the last delivered reply (loop repeat-hash)
  // Owner-visible protection-override note for THIS turn - appended to the
  // delivered reply so a risk flip can never be silent (cleared per turn).
  std::string riskNote_;

  // The most recent composed World system prompt (for PROMPT? / diagnostics).
  std::string lastInstructions_;
  int freshSourced_ = 0;            // sub-agent results folded into this turn: with a lookup
  int freshUnsourced_ = 0;          // ...and live-data ones with none (set by the entry wrappers)
  // The most recent tool-loop transcript brief (Glass Box P3) - filled by
  // HeadTools::onBrief, consumed by the TurnDebugEv snapshot. Empty for a
  // single-shot turn that never entered a loop.
  std::string lastBrief_;
  // mem_query[] results from a chat's previous turn, parked for THAT chat's next
  // turn (deferred-result pattern). Keyed by chat id (lane M): an engine-global
  // slot leaked one principal's memory results into another chat's turn. At most
  // kPendingMemChats chats park results at once.
  struct PendingMem {
    std::string body;
    uint32_t seq = 0;   // park order: the oldest parked chat is evicted first
  };
  std::map<std::string, PendingMem> pendingMemResults_;
  uint32_t pendingMemSeq_ = 0;
  static constexpr size_t kPendingMemChats = 8;
  // A fallback switch recorded on the previous turn, surfaced to the model as a
  // one-line context note on the next turn (CUM-41). Consumed by buildDynamicContext,
  // which labels it with whose turn it was and how long ago (lane T): the 18 Oct
  // dream's unlabelled note was read by the next owner turn as about itself.
  std::string pendingFallbackPath_;    // "anthropic -> openai -> mistral" ("" = none)
  nimbus::orch::ErrorClass pendingFallbackReason_ = nimbus::orch::ErrorClass::None;
  std::string pendingFallbackWhose_;   // "routine 'X'", "owner message", ...
  uint32_t    pendingFallbackMs_ = 0;  // nowMs() when it was recorded
  std::string loopName_;               // the scheduled turn in flight (its routine name)

  bool rawResultsFollow_ = false;   // a failed synthesis: the raw results are the message
  // histV2 (conversation.h): the in-flight user row, a seedless turn's trigger
  // row (written before its first assistant row), and the out: kind of the
  // assistant row being captured.
  std::string curUserRowId_;
  std::string triggerText_, triggerTags_;
  bool triggerPending_ = false;
  std::string outKind_;
  bool nextSpoken_ = false;            // apply's speak() just ran: the next capture is the tts line
  bool replyPending_ = false;          // the turn has a reply apply has not captured yet
  void setTrigger(const std::string& text, const std::string& src);
  // The capture of a turn's own owner row (H1 tags, H7 duplicate source).
  // False = a delivery already in the history: the turn is dropped.
  bool captureOwnerRow(const std::string& chatId, const std::string& text, const std::string& fromTag);
  // The history budget of a head (lane H): the derived marks (fold before shift), or on
  // the floor branch v5.1.1's window with (lane CTX) the owner's local day as its floor.
  HistoryBudget historyBudgetOf(const nimbus::orch::ContextBudget& cb, const std::string& host,
                                const std::string& model) const;
  // The same for the head the next turn runs on.
  HistoryBudget headHistoryBudget() const;
  // The chat's verbatim history fitted to that budget (the overflow shift noted, the live
  // rows it does not carry named in HistoryWindow::leftOut), from the conversation cache.
  HistoryWindow historyWindow(const std::string& chatId, const HistoryBudget& b);
  // R3 (G1): the same turns as real messages (renderHistory - the summary pair
  // first), for the providers' history items. `summary` is the chat's fold
  // summary, its header line stripped when the caller sent a rendered block.
  std::vector<HistMsg> historyMessages(const std::string& chatId, const HistoryBudget& b,
                                       const std::string& summary);
  // The conversation cache's read of a chat (Deps::historyRows, timed and counted into
  // histRead_), and an access through it: `fill` lets it read fill pages within the turn's
  // one page of card reads (a turn's reads), none when false (the fold's look at the tail).
  ConvCache::ReadFn cacheReader(const std::string& chatId);
  ConvCache::View cachedRows(const std::string& chatId, const HistoryMarks& marks, const HistoryBudget& b, bool fill);
  // The fold slice's parts (lane CTXR1: every step says Ready, Nothing, Wait or Unread, and
  // only a read that reached its bound may say Nothing). The kept tail's size; where the
  // forward read stops (the tail's first row, or the soft start while the tail is unknown)
  // and the conversation bytes the cache holds after thru; the read's start (thru, else
  // after the chat's newest /clear); and the forward read itself.
  struct FoldBounds {
    std::string keepFrom;   // the read stops before this row ("" = no tail)
    std::string stopAt;     // the read stops after this row ("" = no bound)
    // Conversation rows the cache holds after thru: id suffix and text bytes (derived heads).
    std::vector<std::pair<uint32_t, uint32_t>> held;
  };
  struct FoldRead {
    enum class End : uint8_t { Tail, Last, Full, Wait, Unread };
    End end = End::Last;
    std::string lastSeen;     // the newest row the read examined, kept or not
    std::string clearAt;      // the newest /clear it met ("" = none)
    bool progressed = false;  // the read moved past rows a later attempt need not read again
  };
  // Per chat, where the fold's forward read goes on from between passes (RAM): a read budget
  // that found none of the chat's rows, and the scan for the newest /clear of a chat with no
  // anchor. Keyed by the anchor it was made for: a fold that moves thru starts it over.
  struct FoldCursor {
    std::string chat;
    std::string anchor;    // marks.thru when this was recorded
    std::string resume;    // the read starts here instead of at its start ("" = the start)
    std::string scanAt;    // no anchor: the scan for the newest /clear goes on after this
    std::string clearAt;   // the newest /clear the scan met ("" = none)
    bool scanned = false;  // the scan reached the read's bound: the start is known
  };
  size_t foldKeepBytes(const HistoryBudget& b) const;

 public:
  // The chat's automatic fold waits: its last turn sent a round at the send floor (RB-BGb).
  bool foldDeferredAtFloor(const std::string& chatId) const {
    for (const std::string& c : floorChats_)
      if (c == chatId) return true;
    return false;
  }

 private:
  // Lane RB-BGb (ruling 83 item 9 (a)): chats whose last turn sent a round at the send floor (a
  // fragmented pool). Their automatic fold waits until a turn's rounds all go above the floor:
  // a fold now would keep the head's tail, which the floor cuts again, so its oldest rows would
  // be in neither the request nor the summary. Each floor request names what it leaves out (the
  // LEFT OUT note). A few chats, RAM only.
  std::vector<std::string> floorChats_;
  nimbus::orch::SendFloorCounts floorAtTurn_;   // orch::sendFloorCounts() at the turn's start
  void noteFloorSend(const std::string& chatId);
  SliceState foldBounds(const std::string& chatId, const HistoryMarks& marks, const HistoryBudget& b,
                        const HistoryOptions& o, bool hidden, FoldBounds& out);
  // What a slice knows before it reads (planFold): the budget, the marks, the bounds, the
  // read's start (`known` false: no anchor, and only a read to its bound may be folded).
  struct FoldPlan {
    HistoryBudget b;
    HistoryMarks marks;
    HistoryOptions o;
    bool hidden = false;
    FoldBounds bounds;
    std::string from;
    bool known = true;
    FoldSlice s;   // state, keptBytes and progressed so far
  };
  struct FoldReadPass;
  void planFold(const std::string& chatId, bool manual, FoldPlan& p);
  SliceState deferAtFloor(const std::string& chatId, FoldPlan& p);
  SliceState foldStart(const std::string& chatId, FoldPlan& p);
  FoldSlice sliceWithoutDigest(const std::string& chatId, FoldPlan& p, const FoldRead& r, bool nothingToSummarize);
  static void noteHeld(const ConvCache::View& view, const HistoryBudget& b, FoldBounds& out);
  FoldRead readFoldRows(const std::string& chatId, const std::string& from, const FoldBounds& bounds, size_t capBytes,
                        std::vector<nimbus::orch::EpisodicMessage>* fwd);
  FoldCursor& foldCursor(const std::string& chatId, const std::string& anchor);
  std::vector<FoldCursor> foldCursors_;   // a few chats, oldest first
  // H7's duplicate check: `src` is among the chat's newest rows (the cache's, else the store's).
  bool sourceInHistory(const std::string& chatId, const std::string& src);
  ConvCache convCache_;
  HistoryReadStats histRead_;
  HistoryWindow lastWindow_;
  uint32_t earlierLines_ = 0, earlierMs_ = 0;   // ruling 90: the last turn's earlier-conversation recall
  // The turn's budget line (lane H): "budget: <host>/<model> window <W>K target <T>K tok (<B> KB)
  // hist <max>/<soft>/<keep> KB (auto|owner)"; returns the request's body budget.
  uint32_t logBudgetLine(const std::string& host, const std::string& model, const nimbus::orch::ContextBudget& b,
                         bool owner) const;
  // The turn's input with the seed's coverage line in front of it (historyCoverageLine).
  std::string coverageSeed(const std::string& chatId, bool hasSummary, const std::string& inputs) const;
  // Which history is today's, and the zone the [LEFT OUT] note tells times in.
  struct FitContext fitContextNow() const;
  // The turn's history messages and its fit, built out of runTurn's frame (the poll task's
  // stack keeps its floor: lane STACK).
  std::vector<HistMsg> turnHistory(const std::string& chatId, const nimbus::orch::ContextBudget& cb,
                                   const std::string& host, const std::string& model, const std::string& summary);
  class TurnFit* newTurnFit(ComposeInputs& ci, const std::string& seed, HeadTools* tools) const;
  // The turn's context line (lane H): "context: sent k/n live rows (today t/T), cut c (B B),
  // summary age h, round0 <bytes> B / budget <B> B, hist <ms> ms <n> card reads lock <ms> ms".
  void logContextLine(const ComposeInputs& ci, const class TurnFit& fit, uint32_t budgetBytes, size_t round0Bytes,
                      const std::string& chatId) const;
  // Capture one assistant row with its out: kind (and the trigger row first).
  void captureAssistantRow(const std::string& chatId, const std::string& text, const char* outKind);
  void flushTrigger(const std::string& chatId);   // the pending trigger row, once
  struct ApplyCapture;   // swaps apply's capture and speak hooks for one applyTurn

  // Lane T: the turn's spend per host and its failure chain - one allocation per
  // boot (large enough to land in PSRAM on the device), reset at every turn start.
  struct TurnFacts {
    nimbus::orch::TurnSpend    spend;
    nimbus::orch::FailureChain chain;
    bool                       metered = false;   // the spend reached the ledger
    bool                       switched = false;  // this turn recorded a [FALLBACK] switch
  };
  std::unique_ptr<TurnFacts> facts_;
  TurnFacts& facts();
  // Meter `spend` under `tag` through BudgetConfig::recordSpend (or, unwired, each
  // slot through recordTokens) - the one way spend reaches a ledger.
  void meterSpend(const nimbus::orch::TurnSpend& spend, const std::string& tag);
  // The model-facing label of the turn in flight ("routine 'X'", ...).
  std::string turnLabel() const;
  // Lane S: this turn's effect ledger (turn_effects.h). The turn state holds it: runTurn
  // resets it and records the fresh results and every head tool call, apply records the
  // final turn's outcomes (ApplyState::effects), and the checks read it. Last member, so the
  // members the turn code reads keep their offsets (RB-Q1a: tg_poll stack).
  nimbus::orch::TurnEffects turnFx_;
  void startTurnLedger();   // runTurn's start: turnFx_ reset, the fresh results recorded
  // RB-G0: this turn's truth check (PRD section 8 rail 8), on the heap; its steps out of line
  // so runTurn's frame does not grow.
  std::unique_ptr<nimbus::orch::truth::TurnCheck> truth_;
  size_t truthMark_ = 0;   // turnFx_ entries before the ones apply records
  std::string truthHeld_;  // the answer a hold replaced, until the turn ends
  bool truthRescued_ = false;   // the held answer ended the turn (its round gave none)
  void truthRescue(bool& ok, std::string& outJson);
  void startTruth(const std::string& chatId, const std::string& userText);
  // Ruling 90 (RB-Q2b): this turn's earlier-conversation recall (conversation.h earlierBullets),
  // appended to `into` after the memory facts. The store's ring and index (a bounded card read); no paid call.
  void earlierRecall(const std::string& chatId, const std::string& text, const std::string& summary,
                     std::vector<std::string>& into);
  // E2-Z23 (G35): `argsJson` names the call's target, so a failed write stands until the same target lands.
  void noteTruthEffect(const std::string& tool, bool isError, const std::string& output, const std::string& argsJson);
  std::string truthAtFinal(const std::string& finalTurn, bool prose, const std::string& host);
  void truthFinishAndSend(const std::string& chatId, const std::string& reply, const std::string& host,
                          bool captureWakeReply);
};

}  // namespace agent
