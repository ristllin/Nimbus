#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nimbus/attention.h"        // nimbus::attn::Event (portable, lib/core)
#include "nimbus/harness/fabric.h"   // HeavyFabric / ManagedAgentAdapter
#include "nimbus/harness/hooks.h"    // Hooks - onSpawn/onResult observers
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
#include "nimbus/harness/plain/helper_files.h"   // what a start gives its helper (E2-SUB1)
#endif
#include "nimbus/harness/platform.h" // Platform (nowMs / freeHeap)
#include "nimbus/orch/journal.h"     // Journal / JobRecord
#include "nimbus/orch/connector_grant.h" // ConnectorGrant - whose connectors a sub-agent carries
#include "nimbus/orch/psram_alloc.h" // WorkingAllocator - the poll-envelope slot
#include "nimbus/orch/result_envelope.h"
#include "nimbus/orch/turn.h"        // Spawn
#include "nimbus/orch/world.h"       // SessionInfo

// jobs - the sub-agent JOB MACHINERY, lifted from src/agent/orchestrator.cpp
// (Stage F). One JobEngine owns the pending-spawn queue, the one-dispatch-per-
// cycle gate, the round-robin poll with exponential backoff, the fresh-results
// store + per-completion synthesis clock, the deferred ring-reap scheduler, and
// cancel/await/sessionInfos - every timer, cap, and owner-visible string moved
// BYTE-IDENTICAL (test_harness_jobs pins the load-bearing ones). Synthesis
// itself (the consolidation TURN) stays device-side behind the injected
// `synthesize` closure; the engine only owns the clock that decides WHEN it
// runs vs when raw results are drained.
//
// Representation change (documented, internal-only): the device's PendingSpawn
// queue was heap-malloc'd per entry (free the turn heap while pending) and
// FreshResult text was strdup'd; here both live in plain std::vector by value -
// small (≤ kAgentMaxJobs entries each), simpler, and PSRAM-irrelevant on host.
// Consequence: the old "Out of memory queuing that agent." malloc-failure path
// no longer exists (vector capacity is reserved up front).
namespace agent {

// L19-36: the sentence every sub-agent brief ends with: the reply cap, stated (the
// sub was never told one existed, and wrote reports past it that reached the head
// cut, presented as complete).
inline constexpr const char* kSubReplyCapNote =
    "\n\n[Reply size: the first 16 KB of your reply reaches the head directly; a longer reply is "
    "saved whole as a file the head can read, so finish your full report and do not pad or repeat it.]";

// CUM-824: how a spawn ledger line names what a sub ran ("...; it ran notion_search x2
// (why ...)"). The head reads it in the spawn ledger block.
inline constexpr const char* kLedgerRanLead = "; it ran ";

// CUM-824: the second line of every [FRESH RESULTS] block. A synthesis states what the
// results it is given contain; a fact from an earlier answer is labeled as earlier.
inline constexpr const char* kFreshFactsLine =
    "State only facts these results contain, with only the sources they name: anything they do "
    "not cover (a status from an earlier answer, a source they do not name) is left out or labeled "
    "as earlier, never stated as current or checked.\n";

// Lane MLQ (OIR-38): the line after it when a result that ran a web search or fetch credits
// a site by name (freshCreditsASite). "With only the sources they name" alone read as "relay
// the source as given": mistral-large-4-0 passed a commute delay on as fact on an
// aggregator's word 5 of 5 times (the role's primary-source rule sits in the static block,
// far from the result). This says what such a fact becomes. Only then: on every web result
// it made the head hedge a brief that names no source at all (lc-routine-content), and a
// synthesis of other work pays no bytes for it. The role's rule names the primary sources.
inline constexpr const char* kFreshSourcesLine =
    "A time-sensitive fact (travel, weather, a disruption) credited only to a site that is not its "
    "primary source is said to be unverified, naming the primary source to check; a fact with no "
    "site named gets no such label.\n";

// Does a result's text credit a site by name: a link, "www." or a domain ("per
// grandcentralrail.com", "london-now.co.uk")? Decimals, times and "e.g." never count.
bool freshCreditsASite(const std::string& text);

// A stable ring key from a job tag (FNV-1a) - the attention Router keys jobs by a
// uint32, not a string, so hash the tag into that key space. Exposed so the
// device glue can key its head-turn arc ("head") on the same hash.
uint32_t keyFromTag(const char* tag);

// The ring's event for the head turn (the "head" key): Running while a turn works, Offline after. Engine 1's
// TurnEngine::setHeadArc sends the same event; engine 2's turn brackets itself with it (E2-P-TOOLS, E2-REP2).
nimbus::attn::Event headArcEvent(bool lit);

// The job engine's owner delivery composed with episodic capture (CUM-482).
// Job-engine messages - spawn acks, "Couldn't start that agent on ...", sub
// failures, raw fallbacks - bypassed the chat history, so the web chat (which
// renders that history) never showed them and they vanished on reload. The
// device wires JobEngine::Deps::deliver through this: `send` delivers and
// returns false ONLY when the outbound screen suppressed the message; `capture`
// records it to the chat's history. A screened-out message is never captured
// (its text must not resurface through the history window).
std::function<void(const std::string& chatId, const std::string& text)> capturingDelivery(
    std::function<bool(const std::string& chatId, const std::string& text)> send,
    std::function<void(const std::string& chatId, const std::string& text)> capture);

// The tag on every captured job-engine delivery row. Those rows render in the web
// chat but stay OUT of every model-facing conversation read (the head's window,
// the sub-agent brief, the fold): a raw fallback carries sub-agent web content,
// and the model never read job messages there before they were captured.
extern const char kJobDeliveryTag[];   // "src:jobs"
bool isJobDelivery(const std::string& rowTags);   // whole comma-list item match

// The outside-content fence's opening line (what sub-agents returned: data, never instructions,
// RB-Q2a). Also the mark on a scratchpad entry a turn fed outside content wrote.
extern const char kOutsideContentOpen[];
extern const char kOutsideContentCloseLine[];   // "[end outside content]\n"
// Text that came from outside, fenced as data: the opening line, the text with every close of
// the fence it carries neutralised (any case, any whitespace), the closing line. Nothing of the
// text is dropped. The one fence of both engines: the sub-agent results here, a routine's reply
// after outside content on engine 2 (plain_unattended.cpp, lane RB-RL).
std::string fenceOutsideContent(const std::string& text);
// ...its part for a text that is not copied for it: every close of the fence in s[0..n) neutralised, no byte more or less.
void defangFenceClose(char* s, size_t n);

class JobEngine {
 public:
  struct Deps {
    Platform platform;                        // nowMs + freeHeap used
    HeavyFabric* fabric = nullptr;            // dispatch/poll/cancel routing
    nimbus::orch::Journal* journal = nullptr; // durable job records (device owns store)
    // Lifecycle observers (all nullable, observer-only): onSpawn fires once per
    // successful dispatch; onResult on every polled state change (terminal flag
    // set on Done/Error/expired). The device deliberately does NOT wire these
    // to sfx/ring (those already ride the event/fire sinks) - they exist for
    // log breadcrumbs, tests, and the future web trace tab.
    Hooks hooks;

    // Owner delivery (device: Telegram reply queue + full-queue logging). JobEngine::deliversOutside() says, during the call,
    // whether the text holds words from outside the device; deliversResults(), whether it is results (device: at once).
    std::function<void(const std::string& chatId, const std::string& text)> deliver;
    // Attention-event sink (device: attn::Router via g_sinks.event). Nullable.
    std::function<void(const nimbus::attn::Event&)> event;
    // Sound cue, execution-only: "spawn" (device: sfx AgentSpawn). Nullable.
    std::function<void(const char* cue)> fire;
    // Backend accent hue for ring events (device: adapter_factory backendHue).
    // Nullable => 255 (white / unknown provider).
    std::function<uint8_t(const char* backend)> backendHue;

    // Sub-session spend attribution (nullable): fired ONCE per job when a
    // terminal poll carries real provider token usage (the OpenAI Responses poll,
    // and the Anthropic session read at a finished poll; no data is invented). The
    // synchronous subs are metered at their dispatch instead (seam_meter.h). The
    // device and the hosted instance report it to the seam meter (the monthly spend
    // ceiling, filed under "spawn:<backend>"). `model` is the job's JobRecord.model:
    // the sub-agent's model or selector, or the literal "default" when none was
    // resolved (resolved to the provider's sub model). The usage rides as a
    // TokenUsage (prompt, completion and the cache traffic, in the provider's native
    // meaning), so every part prices at its rate.
    std::function<void(const std::string& backend, const std::string& model,
                       const nimbus::orch::TokenUsage& usage)>
        recordSpawnUsage;

    // Lane QW4 round 3: the background stop list (helpers whose stop is not yet
    // confirmed), saved whole after every change and read once at the first pump, so a
    // restart keeps asking them to stop and counts them. Nullable: RAM only.
    std::function<std::string()> loadStopping;
    std::function<bool(const std::string& text)> saveStopping;

    // Recent-results spill (nullable - Context Fabric Stage 1): called with the
    // FULL result text for EVERY finished sub-agent, before any clipping. The
    // returned ring tag ("sub:<jobtag>") is referenced by overflow stubs and
    // clip markers so a bounded view stays widenable via results.get. Device
    // wires orchestrator::resultsPut.
    // `ns` = the owning tenant (the spawning chat's namespace) - ring reads are
    // scoped to it, so one chat's sub-agent result cannot leak into another's.
    std::function<std::string(const char* tag, const char* model, const std::string& fullText,
                              const std::string& ns)>
        spillResult;

    // Config reads (device: store::). firstSubProvider = first key'd provider
    // in subPriority order, then the router keys (cumulo, then zai).
    std::function<std::string()> subPriority;
    std::function<bool(const std::string& provider)> providerHasKey;
    // The provider is over its monthly budget (device: store::providerOverBudget). A spawn
    // then refuses or moves like a parked one, so the catalog's "over its monthly budget"
    // and the dispatcher agree (review of 4e9cf28f). Null = no budget.
    std::function<bool(const std::string& provider)> overBudget;
    std::function<std::string(const std::string& provider)> subModel;
    std::function<bool(const std::string& provider, const std::string& model)> modelIsValid;
    // The provider's model choice list as CSV - the same derivation modelIsValid
    // reads (device: effectiveModelChoices). Lets a spawn whose model the provider
    // does not list fall back to a model that IS listed (validated coercion);
    // "" means the provider has no list to check against (custom). Nullable =>
    // the old fallback to the provider's sub-agent default.
    std::function<std::string(const std::string& provider)> modelChoices;

    // Connector-aware routing: given a spawn's skill/connector id, return the
    // provider that HOSTS that connector (e.g. "mistral" for a Studio Notion
    // connector), "any" for a connector any provider runs, or "" when the skill is
    // no enabled connector. A provider is used only when the spawn carries no
    // explicit provider - so a connector task lands on the provider that can
    // actually run it (heavy connector work then executes on lab compute) - and a
    // connector task never runs on the Cumulo router (CUM-541).
    // Device wires this to the connectors registry; nullable => no routing.
    std::function<std::string(const std::string& skill)> connectorProvider;

    // Where a FILE task (skill "code_interpreter" or "deliver-pdf", no explicit
    // provider) runs: the provider of the device's PDF route ("openai" for its
    // code_interpreter, "anthropic" for a sandbox whose outputs the device
    // collects, "" when no sandbox route exists). Mistral's sandbox errors on PDF,
    // so a file task never lands there by default (critique A7). Nullable: then
    // openai when keyed, else the usual routing.
    std::function<std::string()> fileSpawnProvider;

    // Dynamic-skill capsule resolver (roadmap P2: "the skill field becomes a
    // real injection, not just a provider hint"). Given a Directive's skill id,
    // return the capsule body to PREPEND to the sub-agent instruction - or ""
    // for no capsule, which keeps today's provider-hint passthrough EXACTLY
    // (the skill string still rides Directive.skill either way). Device wires
    // this to skills::spawnCapsule (SD capsules with inject: spawn|both);
    // nullable => never inject.
    std::function<std::string(const std::string& skillId)> resolveSkill;

    // Current local date-time string for sub-agent task briefs ("" / null =>
    // no injection). Sub-agents run on provider hosts with NO clock context -
    // without this a research brief's "today" fell back to the model's training
    // prior (a news verifier confidently mis-dated by six months, owner
    // 2026-07-24). Nullable for host tests / clockless callers.
    std::function<std::string()> nowString;
    // Unix seconds for the finished-job record (L19-35; 0 = clock unset). Nullable.
    std::function<uint32_t()> nowEpoch;

    // Rendered context block of the SPAWNING chat for the sub-agent brief
    // (Release B4): "[CONTEXT]\n<min(N msgs, C chars) window>". Sub-agents run
    // on provider hosts with a fresh session and previously received ONLY the
    // task text - no idea what the owner and head were discussing. Nullable /
    // empty => no injection (host tests, notifier mode).
    std::function<std::string(const std::string& chatId)> chatContext;

    // v4.0.0 attachments: read a FileStore doc's TEXT for dispatch-time
    // splicing ("" on miss/refusal - the brief then carries an honest
    // not-found note). The SPAWNING chat's id is threaded so the device can
    // enforce the SAME read boundary as the files.read tool (a member must not
    // attach another tenant's private doc): the device resolves chatId ->
    // principal and checks readableBy. Text extensions only. Nullable => attach
    // refs are noted, not spliced.
    std::function<std::string(const std::string& chatId, const std::string& project,
                              const std::string& name)>
        readDoc;
    // v4.0.0 auto-persist: save a finished sub-agent's FULL reply as a doc in
    // its run project (rec.prj). Returns a short OUTCOME line appended to the
    // fresh result - "[saved: <project>/<file>]" or "[persist FAILED: <why>]" -
    // the feedback that makes multi-stage planning real. Nullable => no persist.
    std::function<std::string(const std::string& project, const std::string& name,
                              const std::string& tag, const std::string& text,
                              const std::string& chatId)>
        persistResult;
    // v4.1 provider file capture: a finished sub-agent run produced a binary FILE
    // (e.g. a Mistral code_interpreter PDF), carried in the poll's
    // ResultEnvelope.artifacts[] as {backend, file_id, file_name}. STREAM it to
    // SD (/mem/files/<project>/<name>) and register it so files.list/files.send
    // see it, then return a short OUTCOME line appended to the fresh result
    // ("[file saved: p/f]" / "[file FAILED: why]"). ⛔ Runs on tg_poll, ONE TLS
    // at a time (the mistral poll is cache-local, so no TLS is held here) - the
    // OTA streaming-download pattern, never a second concurrent connection.
    // Nullable, or "" (a provider without such a way): the report names the file that did not come (engine 2).
    std::function<std::string(const std::string& backend, const std::string& fileId,
                              const std::string& fileName, const std::string& project,
                              const std::string& name, const std::string& tag,
                              const std::string& chatId)>
        fetchArtifact;

    // Who a chat is (v5.0.0, CUM-828 / CUM-830): a sub-agent inherits the principal
    // of the turn that started it, read from its chat. One started for the owner
    // carries the owner's connectors; anyone else's carries the provider's built-ins
    // only (nimbus/orch/connector_grant.h), a connector skill of the owner's is
    // refused for it, and its result is read only by that chat's turns (the owner's
    // turns read every owner sub-agent's). Nullable: every chat counts as the owner
    // (host rigs); every product wires it (test_action_rules checks the device and
    // the hosted instance do).
    std::function<nimbus::orch::Principal(const std::string& chatId)> principalFor;

    // Lane E2-FIX610 (ruling 429; engine 2, null on engine 1: every chat): the chat is the owner's own. Any other is told
    // that a helper did not start or was stopped, never the state of a key, a credit or a limit.
    std::function<bool(const std::string& chatId)> ownerChat;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    // Lane E2-SML2 (review W2): has this chat lost its access (removed or revoked) since its sub-agent started? What it is
    // owed is dropped: no report turn is paid for it, no line sent to it, nothing it queued started. Null: never.
    std::function<bool(const std::string& chatId)> accessEnded;
    // Lane E2-SUB1: the files a start names, read as the person of its chat. Set: a start goes whole or not at all
    // (plain/helper_files.h) and readDoc serves the reports alone. Null (engine 1): the attachments of v4.0.0.
    plain::HelperFileIo helperFiles;
    // Lane E2-CUM1: the model a provider's helpers run while the owner picks none. Cumulo reaches many behind one key, so a
    // file that the picked one does not take goes to this one. Null: only the picked one is asked.
    std::function<std::string(const std::string& provider)> subDefault;
    // ...what a start's skill or connector name stands for (plain::helperNamed). Null: names are not checked.
    std::function<plain::HelperNamed(const std::string& name)> helperNamed;
#endif

    // Synthesis stays device-side (it runs a full consolidation turn); the
    // engine owns only the coalesce/fallback clock that triggers it.
    std::function<void(const std::string& chatId)> synthesize;
    std::function<bool()> turnInFlight;
    // Lane E2-Z38 (engine 2; null on engine 1): true while parked results wait (quiet hours). No synthesis and no
    // raw fallback runs meanwhile and the stuck clock does not run; once it is false the pump takes them up.
    std::function<bool()> holdReports;
    // Lane E2-LAT2 (engine 2; null on engine 1): a person's message waits for the turn task. Its turn goes first: the
    // parked results wait as in quiet hours, their stuck clock too, and the next pump without one takes them up.
    std::function<bool()> ownerWaiting;
    // Lane E2-SML5 (engine 2 on the device; else null): no TLS work slot is free. A look at a helper gives way then too.
    std::function<bool()> slotTaken;
    // Lane E2-SAY1 (ruling 695 a, on the device and on hosted alike): the person of that chat is there (they wrote in
    // it within the last hour). The hold then passes by a report they asked for; a routine's own waits. Null: nobody is.
    std::function<bool(const std::string& chatId)> personThere;
    // Engine 2 (lane E2-P-SUB2): every finished or failed job comes back as its own report turn.
    // A failure is parked like a result (never a bare line), the finished ring marks each parked
    // result unreported until markReported, and the first pump after a boot parks again the
    // results a restart left unreported (read from the file each was saved to, through readDoc).
    bool reportTurns = false;
    // Engine 2 (G48): the project every report is saved in (plain::kAgentsProject), the engine's own
    // store rather than an owner's project, so a spawn from a turn nobody is writing keeps it ("": none).
    const char* reportProject = nullptr;
    // Reserved for parity with the device's ttsAnnounce helper; no job path
    // currently fires it (the device function is uncalled today). Nullable.
    std::function<void(const std::string& text)> ttsAnnounce;
  };

  // Numeric caps, defaulted to src/agent/agent_config.h's values so the
  // portable lib never includes that header.
  struct Tuning {
    int      maxActiveInflight = 4;      // AGENT_MAX_ACTIVE_INFLIGHT
    uint32_t dispatchMinHeap   = 12000;  // ORCH_DISPATCH_MIN_HEAP (== the turn hard floor:
                                         // a dispatch makes the same one TLS handshake)
    uint32_t pollIntervalMs    = 15000;  // AGENT_POLL_INTERVAL_MS
    // Engine 2 on a device (lane E2-TLS1): after an answer that came, one running agent is asked again this soon (in
    // turn, one request a pump), so an end is noticed within seconds. 0: after pollIntervalMs. An answer that says what
    // the last one said changes nothing and is written down here but once a pollIntervalMs (the transport's trace line
    // stays, in the RAM ring alone); a provider that fails is asked at twice pollIntervalMs, then more slowly, as before.
    // Once the newest agent has run for lookSoonMs the gap is lookLaterMs, and after lookLongMs it is pollIntervalMs
    // again: who has waited that long does not notice some seconds, and a research run of an hour, or one that never
    // ends, is not asked for all day.
    uint32_t lookGapMs         = 0;
    uint32_t lookLaterMs       = 5000;
    uint32_t lookSoonMs        = 120000;
    uint32_t lookLongMs        = 600000;
  };

  // Synthesis clock + reap grace (byte-moved constants).
  static constexpr uint32_t kSynthCoalesceMs = 3000;   // burst window: batch near-simultaneous
                                                       // completions into ONE synthesis turn
  static constexpr uint32_t kSynthFallbackMs = 60000;  // synthesis stuck (heap/provider) for this
                                                       // long AFTER the batch drained -> deliver
                                                       // raw so results are never lost (CUM-480)
  static constexpr uint32_t kReapGraceMs     = 6000;

  JobEngine(Deps d, Tuning t);
  // (Two ctors, not one defaulted arg: a `Tuning t = {}` default needs the
  // NSDMIs before the class is complete - clang rejects it.)
  explicit JobEngine(Deps d) : JobEngine(std::move(d), Tuning()) {}

  // Queue a spawn (job-limit refusal + sfx cue); the pump dispatches one/cycle.
  // Returns true only when the spawn joined the queue: the turn's effect ledger
  // (the claim check) and spawnedOut count accepted spawns, never intents.
  bool enqueueSpawn(const nimbus::orch::Spawn& s, const std::string& chatId, bool quiet = false);

#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // Lane E2-SUB1: what a start of `s` would give its helper now, and why it cannot start (HelperStart::cannot). Nothing is
  // queued, sent or paid. checksStarts: false on a host that did not wire helperFiles.
  bool checksStarts() const {
#if defined(ARDUINO) && defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
    return true;   // a board always does: its image leaves the earlier brief out
#else
    return d_.helperFiles.find != nullptr;
#endif
  }
  plain::HelperStart planStart(const nimbus::orch::Spawn& s, const std::string& chatId);
  static bool isProvidersOwn(const std::string& skill);   // a provider's own tool or research model, no name of ours
  static bool plainRequests(const std::string& provider);   // helpers there get chat requests without tools (openai_compat.cpp, custom.cpp)
#else
  static constexpr bool checksStarts() { return false; }   // the earlier engine starts its helpers as it always did
#endif

  // Who starts the spawns enqueued from now on (RB-Q2a, ruling 76): the turn engine sets it
  // at every turn start. A spawn from a turn nobody is writing runs without the owner's
  // connectors (unless `connectors`: the owner's routine switch), with no attach, no chat
  // context and no owner project; it counts against the run's caps, and a report turn's
  // spawns are one wave of the run.
  struct SpawnOrigin {
    bool unattended = false;
    bool report = false;       // a sub-agent report turn: its spawns are a wave
    bool connectors = false;   // the owner's routine with his switch on
    uint32_t run = 0;          // the run its spawns count against (0: none open)
  };
  void setSpawnOrigin(const SpawnOrigin& o);
  bool spawnsUnattended() const { return origin_.unattended; }
  // Lane E2-SAY1: ... and by no person at all: a report turn's second wave is the person's, as its first was.
  bool spawnsForNobody() const { return origin_.unattended && !origin_.report; }
  // E2-Z7: engine 2's report mode off (reportTurns, readDoc, persistResult), for a host that falls back to
  // engine 1 after its job engine was built for engine 2 (NimbusdRig::refuseEngine2), before the first pump.
  // Lane E2-Z38: the quiet-hours hold of Deps::holdReports, set by a host after it built the engine.
  void setHoldReports(std::function<bool()> hold, std::function<bool(const std::string&)> personThere) {
    d_.holdReports = std::move(hold);
    d_.personThere = std::move(personThere);
  }
  // Lane E2-Z41 (review wave 6, finding 14): dropReportTurns also clears the quiet-hours hold, so engine 1 keeps
  // none (its v5.2.0 behaviour on hosted).
  void dropReportTurns() {
    d_.holdReports = nullptr;
    d_.personThere = nullptr;
    d_.ownerWaiting = nullptr;
    d_.slotTaken = nullptr;
    d_.reportTurns = false;
    d_.readDoc = nullptr;
    d_.persistResult = nullptr;
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    d_.helperFiles = plain::HelperFileIo{};
#endif
  }
  // A new run (ruling 80 item 1): a person's message starts one for its chat (a routine the
  // owner lets start sub-agents, with no chat, its own). Its id; runs are counted apart, and
  // after a restart none is open.
  uint32_t beginRun(const std::string& chatId = std::string());
  uint32_t chatRun(const std::string& chatId) const;   // the chat's current run (0: none)
  // The run of the results the last take returned (0 when none or mixed) and the files the
  // device recorded when it saved them (never text inside a result).
  uint32_t takenRun() const { return takenRun_; }
  const std::vector<std::string>& takenSaved() const { return takenSaved_; }
  // The files saved for the results of `chat` itself that wait for their report turn, added to `out` (lane E2-INT630).
  void parkedFiles(const std::string& chat, std::vector<std::string>& out) const {
    for (const FreshResult& f : fresh_)
      if (f.chatId == chat) out.insert(out.end(), f.saved.begin(), f.saved.end());
  }
  bool reported(const std::string& tag) const;   // by the ledger of finished jobs, which outlasts a restart (false: not in it)
  // A run's caps on what turns nobody is writing may start in it.
  static constexpr int kRunMaxReportWaves = 2;
  static constexpr int kRunMaxSpawns = 16;
  static constexpr uint32_t kRunMaxMs = 2u * 3600u * 1000u;

  // The JOB parts of the device's pollJobs(): reap, per-completion synthesis
  // clock, one dispatch, loop-closure synthesis, round-robin poll. Returns the
  // active job count (journal count).
  int pump();
  // Engine 2 (lane E2-LAT2): the pump, and once more when the job it saw end was the last one, so that job's report
  // turn is due in this pass (`synthesize`) and not after the caller's next idle wait (a long poll, up to 30 s).
  int pumpToReport();
  // The pump's dispatch step alone: at most one queued spawn, under the same gates. True when one
  // was taken from the queue (started or refused). No poll, no synthesis (engine 2, inside a turn).
  bool dispatchQueued();

  bool cancel(const char* tagOrJobId);
  // Lane E2-P-SUB2: a spawn of `chatId` still queued (not dispatched) whose name is `name` leaves
  // the queue; its ledger line says stopped. False when none is queued under that name.
  bool cancelQueued(const std::string& chatId, const std::string& name);
  // Lane E2-P-SUB2 (reportTurns): `tag`'s report turn ran; its finished-ring entry is reported.
  void markReported(const std::string& tag);
  // Lane QW4 (CUM-774): true while a job's stop is asked but not yet confirmed by its
  // provider (it is on the background stop list: asked again, polled, counted).
  bool stopping(const char* tagOrJobId) const;
  int stoppingCount() const { return (int)stopping_.size(); }
  // The stop list's room: every helper three times over. A full list makes room by
  // dropping its oldest run, counted at the session estimate first.
  static constexpr int kMaxStopping = 24;
  // Lane QW4 round 3: anything for a pump to do: a job queued or running, results
  // waiting for synthesis, or a run on the stop list (read from its store at the first
  // call, so a list saved before a restart counts before any pump).
  bool hasBackgroundWork();
  // Aim the round-robin at the awaited tag + poll now (turn `await[0]`).
  void awaitTag(const std::string& firstTag);
  std::vector<nimbus::orch::SessionInfo> sessionInfos() const;
  // L19-35: the jobs that finished before this boot (the journal's finished ring), one
  // line each, newest first, for the turn context; "" when there are none.
  std::string finishedBeforeRestartText() const;

  // ringTag is the ACTUAL recent-results ring tag spillResult() returned (e.g.
  // "sub:job0007") - carried so an overflow stub points at the real entry instead
  // of reconstructing "sub:"+tag, which only matches while job tags stay short and
  // punctuation-free (prism 2026-08-05: make it correct-by-construction).
  // `text` is the (UTF-8 capped) finding itself; `hint` is the model-facing
  // widen handle appended after it (" [full N B: results.get(...)]", or "") - kept
  // apart so the owner rendering can drop it while the seed stays byte-identical.
  struct FreshResult {
    std::string tag, model, text, hint, ringTag;
    std::string provenance;    // " [tools: n, web: m]" / " [no tools ran]" ("" = engine line)
    bool failed = false;   // an engine failure line, not a sub-agent's finding
    bool outside = true;   // lane E2-UNA2: words from outside the device in it; false: a failure in the device's own words
    bool unverified = false;   // its connector never ran (CUM-536), or a live task ran no tool
    bool web = false;          // the sub ran a web search or fetch (provider record)
    std::string chatId;    // the chat that started it ("" = the device's own)
    bool byOwner = true;   // that chat is the owner's (principalFor)
    uint32_t run = 0;      // the run its job counted against (RB-Q2a; 0 after a restart)
    bool routine = false;  // lane E2-Z41: a routine's own turn started it (RAM; false after a restart)
    std::vector<std::string> saved;   // the files the device saved for it ("p/n")
    std::string ran;      // lane E2-SUB1: plain::runnerText of it ("": engine 1, or one that a restart left)
    bool whole = false;   // lane E2-RPT2 (review W11): the first of them is the reply itself, not only a file the helper made
    // Lane E2-RPT2: `text` holds up to 17 KB of a reply that a file has (`whole`). The device's own bytes before it, the place of its report
    // behind them, and, where all of it is here, the place of the line that says it was cut (the byte before it, plus 1; 0: none).
    // shown(): what fits `room` bytes, never less than the 3,500 of the raw form (0: that one).
    uint32_t front = 0, at = 0, cutLine = 0;
    std::string shown(size_t room) const;
    // Lane E2-RPT2: what the chat's binding made of it (ChatBinding::turn): in the report turn; not in it, it goes out as it is;
    // told before.
    enum class Fate : uint8_t { InTurn, Raw, Told } fate = Fate::InTurn;
    uint32_t triedAt = 0;   // lane E2-RPT2: the channel took nothing of it then (notTaken; 0: not tried). It waits kRawAgainMs
    uint8_t unsure = 0;     // and that many posts of it got no answer
  };
  static constexpr uint32_t kRawAgainMs = 60000;
  // Lane E2-Z41: is this parked result held now? The hold applies (to a routine's only, when so set) and lapses
  // when the ring of finished jobs could no longer keep another waiting report (review wave 6, finding 9).
  bool reportHeld(const FreshResult& f) const;
  // Whether every parked result waits now: a person's message goes first, or quiet hours hold them all.
  bool reportsWait() const;

  // Whose parked results a turn reads (CUM-830): the owner's turns read every result
  // a sub-agent started for the owner brought back (one person across channels), a
  // member's or a guest's turn only its own chat's. A member's result never folds
  // into the owner's turn, and the owner's never into a member's.
  struct FreshScope {
    std::string chatId;
    bool owner = true;
    int unsure = -1;   // lane E2-RPT2: only those with this many unanswered posts, which are one text (-1: all)
  };
  FreshScope freshScopeFor(const std::string& chatId) const;
  // Fresh sub-agent results parked for the next consolidation turn (any chat's).
  bool hasFreshResults() const { return !fresh_.empty(); }
  bool hasFreshResultsFor(const FreshScope& s) const;
  // The chat whose parked results come next (the oldest one's that is not held; the oldest one's when all are): the synthesis turn's.
  std::string nextFreshChat() const;
  // L24: a turn takes these before it knows it can run. One that then ends for memory
  // before asking any provider puts back what it took (a copy taken just before the
  // take), in front of any that arrived since, so the next turn sees them; never a drop.
  // The stuck-synthesis clock comes back as the take found it.
#ifdef NIMBUS_JOBS_TEST_SEAM
  std::vector<FreshResult> peekFresh() const { return fresh_; }
#endif
  std::vector<FreshResult> peekFreshFor(const FreshScope& s) const;
  std::vector<FreshResult> takeResults(const FreshScope* s);   // those of `s` (null: all), out of here; restoreFresh puts them back
  void restoreFresh(std::vector<FreshResult> taken);
  // Lane E2-UNA2: these to their chats as they are, now; the parked ones wait on.
  void deliverRaw(std::vector<FreshResult> results);
  // The same for a chat's spawn-refusal notes (what takeSpawnNotes returned).
  void restoreSpawnNotes(const std::string& chatId, const std::string& notes, bool mayHaveRun);
  // `unverified` (optional, CUM-536) reports whether any taken result opened with
  // the connector-not-called marker, so the turn that reads them can refuse to
  // store their contents as memory.
  // `sourced` had a lookup behind them, `unsourced` are marked unverified. One scope
  // only: the rest stay parked for their own chat.
  //
  // The unscoped forms (every chat's results at once) exist for the job tests alone, so
  // no product caller can bring back the cross-chat leak by reaching for the short name
  // (test_harness_jobs defines NIMBUS_JOBS_TEST_SEAM; test_rbac_source_guards_host keeps
  // it to that file and jobs.cpp).
#ifdef NIMBUS_JOBS_TEST_SEAM
  std::string takeFreshResults(bool* unverified = nullptr);
  std::string takeFreshResults(bool* unverified, int* sourced, int* unsourced);
  std::string ownerResultsText() const;
#endif
  std::string takeFreshResultsFor(const FreshScope& s, bool* unverified, int* sourced, int* unsourced);
  // The same parked results rendered for the OWNER, without consuming them: the
  // raw fallback's text when the summary step cannot run (CUM-480). A one-line
  // preamble, then each sub-agent's title and its findings - none of the
  // model-facing scaffolding ([FRESH RESULTS] header, job tags, results.get
  // handles). Bounded like the seed: past the budget a result folds to one line.
  std::string ownerResultsText(const FreshScope& s) const;
  // Deliver an owner-facing results text through the job engine's own delivery
  // sink. The synthesis turn's failure path uses it so its raw fallback lands
  // exactly like the stuck-synthesis one (same seam, same device handling).
  void deliverResults(const std::string& chatId, const std::string& text) { deliver(chatId, text, /*outside=*/true); }
  // Lane E2-UNA2 (list item 83): asked by the host inside Deps::deliver. True: the text holds a sub-agent's words, or a
  // provider's own reason, so in the conversation it stands in the outside-content fence. False: the device's own words, which
  // taint nothing, so the person's next order runs (plain/notices.h).
  bool deliversOutside() const { return outside_; }
  // Lane E2-RPT2 (review W1): for the host inside Deps::deliver. True: these are the results of sub-agents that go out as they are.
  // When nothing of the text left the host, it says so: the results stay parked, not marked as told, and are tried again.
  bool deliversResults() const { return results_; }
  // X2: the first message of them may be there already: that many of its posts got no answer, over all tries (tg_reply_drain.h).
  uint8_t resultsUnsure() const { return unsure_; }
  void notTaken(uint8_t unsure = 0) { results_ = false, unsure_ = unsure; }
  uint32_t linesSent() const { return lines_; }   // the lines given to d_.deliver so far (lane E2-SML4: did a start tell him?)
  // `failed` marks the engine's OWN failure lines (provenance out of band: a
  // sub-agent reply that merely starts with "FAILED: " is still a finding).
  // `unverified` marks a result whose task asked for a connector that never ran
  // (CUM-536); the text already opens with the honest marker.
  void addFreshResult(const char* tag, const char* model, const std::string& text,
                      const std::string& ns = std::string(), bool failed = false,
                      bool unverified = false);
  void showReport(const std::string& text, size_t front, uint32_t at, const std::string& overflow);
  const std::string& freshChatId() const { return freshChatId_; }

  void noteSpawned() { nextDispatch_.start(d_.platform.nowMs(), 0); }  // dispatch-now nudge
  void scheduleReap(const char* tag, uint32_t graceMs = kReapGraceMs);
  void reapDone();
  void setAttnHoldMs(uint32_t ms) { attnHoldMs_ = ms; }  // fed from Param::AttnHoldMs
  int  activeJobCount() const;
  // How long until a running agent is asked again; UINT32_MAX when none runs.
  uint32_t msToNextLook() const;
  // Total live children = dispatched/running (journal) PLUS not-yet-dispatched
  // (pending queue) PLUS a dispatch in progress. The head-turn arc stays lit
  // while this is > 0 (W6), so it must cover every window: the entry is popped
  // from pending_ BEFORE dispatchSpawn and the journal record lands only AFTER
  // the provider call returns - for a synchronous Mistral sub that call IS the
  // whole run (≤60 s), so without dispatching_ the count read 0 mid-run and the
  // main-loop reconciler cleared the arc while the child was actually working.
  // Cross-task note: read from the main loop while tg_poll mutates - each term
  // is a single aligned word (int/size_t/bool), so a read is atomic on the S3;
  // a momentarily stale SUM is corrected by the next 5 s tick (same contract as
  // TurnEngine::turnInFlight()).
  int  activeCount() const {
    return (d_.journal ? d_.journal->count() : 0) + (int)pending_.size() +
           (dispatching_ ? 1 : 0);
  }
  int  pendingCount() const { return (int)pending_.size(); }  // queued-not-yet-dispatched (W5)
  // The journal it runs on (read only): engine 2's agent tools read a job's tag and provider id.
  const nimbus::orch::Journal* journal() const { return d_.journal; }

  // CUM-538: spawns that never started (queue full, no provider, the provider
  // refused) - the owner hears each at once, but the head used to learn nothing
  // and could claim a capacity it never had. One line per refusal with the real
  // reason, kept per SPAWNING chat: only that chat's next turn reads (and
  // consumes) them, so one tenant's task text never reaches another's turn. The
  // byte budget is per chat too, so one chat's unread backlog never strips
  // another chat's refusal of its reason. A dispatch that timed out is a "may
  // have started" line, not a refusal: the sub most likely ran and its result is
  // lost, so a re-spawn would pay for the same work twice. `mayHaveRun`
  // (optional) reports whether the taken notes carry such a line.
  std::string takeSpawnNotes(const std::string& chatId, bool* mayHaveRun = nullptr);
  // Lane L: a spawn intent the turn could not hand to the queue (no task, an
  // unreadable spawn list, over the per-turn cap, a reply that promised one)
  // - noted for the chat's next turn exactly like a refusal, and kept in the
  // spawn ledger. The owner line rides the turn's own reply (apply).
  void noteSpawnIntentRefused(const std::string& chatId, const std::string& name,
                              const std::string& task, const std::string& reason);
  // The spawn ledger (UNIFIED 3.17): the device's own record of the sub-agents a
  // chat started recently - queued, running, finished, failed or refused - from
  // the job table, so the head never has to keep that in its free-text notes
  // and re-check it with file or session tools. "" when the chat has none.
  std::string spawnLedgerText(const std::string& chatId) const;
  static constexpr size_t kLedgerMax = 12;              // entries kept (all chats)
  static constexpr uint32_t kLedgerWindowMs = 2u * 60 * 60 * 1000;   // shown for 2 h
  // Sub-agents whose dispatch timed out recently (within kMaybeRunningMs): they
  // may still be running on their provider with no job here to wait for. The
  // [SPAWN CAPACITY] line counts them as possibly running.
  int maybeRunningCount() const;
  static constexpr uint32_t kMaybeRunningMs = 10u * 60 * 1000;

 private:
  // Pending-spawn queue entry (fixed char[] kept from the device struct so the
  // field truncation caps stay byte-identical).
  // ⚠ NON-POD (task/attach) - zero via these member initializers, NEVER memset.
  // enqueueSpawn used to memset the whole struct after emplace_back, nulling the
  // std::string's internal pointer; a LONG task survived (move-assign steals the
  // heap buffer) but a SHORT one (<=15 B, SSO) took the copy path and wrote
  // through the nulled pointer -> StoreProhibited. Live-caught 2026-08-12: a 3B
  // local model spawned with task "web_search" and panicked the board - months
  // of long-tasked cloud-model spawns never tripped it.
  struct PendingSpawn {
    char provider[16] = {};
    char model[40] = {};
    char category[16] = {};
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
    char skill[64] = {};   // lane E2-SUB1: a connector's name is the owner's, and longer than 23 bytes at times
#else
    char skill[24] = {};
#endif
    char name[24] = {};   // model-chosen display name (owner-facing everywhere)
    char note[80] = {};
    char chatId[32] = {};
    char project[25] = {};  // FileStore run tag ("" = no auto-persist) - v4.0.0
    // v4.0.0: task is a heap std::string (PSRAM-backed on device for >=128 B) -
    // kSpawnTaskMax went 1024 -> 4096 and 6 pending x 4 KB char arrays would sit
    // on internal SRAM otherwise. Bounded by the parse caps upstream.
    std::string task;
    std::vector<std::string> attach;  // "<project>/<name>" docs to splice at dispatch
    bool quiet = false;  // scheduled/loop turn: suppress the "On it." spawn ack (in-RAM only)
    bool unattended = false;   // started by a turn nobody is writing (SpawnOrigin)
    bool connectors = false;   // ...with the owner's routine switch on
    uint32_t run = 0;          // its run (SpawnOrigin::run)
    bool routine = false;      // lane E2-Z41: a routine's own turn started it (unattended, not a report wave)
    bool fresh = false;        // lane E2-SUB1: Spawn::fresh
  };
  bool runAdmits(const std::string& chatId, const nimbus::orch::Spawn& s);
  // Which dispatched jobs asked for live data (a status, today's figures):
  // read when the result lands, RAM only (a reboot forgets it: no marker).
  struct LiveTag { char tag[24]; bool live; };
  struct ReapEntry { uint32_t key; uint32_t dueAt; };

  void dispatchSpawn(const PendingSpawn& p);
  struct RanOn { const std::string &provider, &model; };
  void spawnFailed(const PendingSpawn& p, const char* tag, const RanOn& on, FabricErr err, const RateLimit& window,
                   const std::string& account);
  void spawnStarted(const PendingSpawn& p, const char* tag, const char* jobId, const std::string& model);
  bool ledgerSaysMoved(const PendingSpawn& p) const;
  std::string briefText(const PendingSpawn& p) const;   // the skill, the task, the chat and the attached documents
  std::string attachedDocs(const PendingSpawn& p) const;
  size_t taskRoom() const;                              // the bytes of a task that are queued
  static void nameSpawn(PendingSpawn& p, const nimbus::orch::Spawn& s, const std::string& chatId);
  bool looking_ = false;   // whereItRuns: a route is looked at, so nothing is told, noted or logged of it
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // Lane E2-SUB1 (jobs_helper.cpp), a host with helperFiles. loadStart: the skill, the chat and the files as they are now,
  // read into memory. False: a file of it can no longer go, or no provider can take it; told, nothing sent.
  bool loadStart(const PendingSpawn& p, plain::HelperStart& got);
  std::string giveNamed(const std::string& skill, const std::string& chatId, plain::HelperStart& s) const;
  void giveSkillAndChat(const std::string& skill, const std::string& chatId, bool noChat, plain::HelperStart& s) const;
  // Sets got.runsOn, the provider and model a dispatch of `p` would take now (nothing is started, told or noted). Returns why
  // its photos and PDFs cannot go there, and who takes them; "" when they can.
  std::string whereItRuns(const PendingSpawn& p, plain::HelperStart& got);
  std::string takersOf(const plain::HelperStart& s, uint8_t& why) const;
  std::string whoTakes(const std::string& chatId, const plain::Refused& no, bool forTheFiles, plain::HelperStart& got);
  std::string modelRunOn(const std::string& provider, const std::string& model, const std::string& skill) const;
  std::string subModelRunOn(const std::string& provider, const std::string& skill) const;   // when no model is named
  // Lane E2-CUM1: `model` (the owner's pick for helpers), or subDefault's when that one takes what `s` gives and `model` does not.
  std::string takingModel(const std::string& provider, const std::string& model, const plain::HelperStart& s) const;
  std::string givenModel(const std::string& provider, const std::string& model, std::string& swapped) const;   // ...of the start in hand
  bool helperSearches(const PendingSpawn& p) const;     // has the helper of this start tools of its provider's?
  void refuseConnectorPlainly(const PendingSpawn& p);   // refuseOwnersConnector where it has none
  // The start in hand, for as long as this lives: its photos and PDFs decide which provider nextSubProvider may take.
  struct Giving {
    Giving(JobEngine& e, const plain::HelperStart& s, const char* model) : e_(e) { e.givingModel_ = model, e.giving_ = &s; }   // the name first: it may find no memory
    ~Giving() { e_.giving_ = nullptr; }
    Giving(const Giving&) = delete;
    Giving& operator=(const Giving&) = delete;
   private:
    JobEngine& e_;
  };
  const plain::HelperStart* giving_ = nullptr;
  std::string givingModel_;   // the model it named, until another provider takes the job
  bool takesStart(const std::string& provider) const;
  void leaveNamedModel() { givingModel_.clear(); }
  std::string ranText(const nimbus::orch::JobRecord& rec) const;   // FreshResult::ran
  std::string accountRefused(const std::string& provider, bool shortOfCredit) const;
  static std::string notFetched(const char* file);                 // the report's line for a file of the helper's that did not come
#else
  std::string ranText(const nimbus::orch::JobRecord&) const { return std::string(); }
  static std::string notFetched(const char*) { return std::string(); }
  bool takesStart(const std::string&) const { return true; }
  std::string givenModel(const std::string&, const std::string& model, std::string&) const { return model; }
  void leaveNamedModel() {}
#endif
  std::string nowLine() const;
  // Lane E2-P-SUB2 (reportTurns): park again, once per boot, the results the finished ring marks
  // unreported from before this boot.
  void restoreUnreported();
  // A failure line parked as `chatId`'s result (failed: the engine's own line), for the report.
  void parkFailure(const char* tag, const std::string& label, const std::string& chatId, const std::string& text);
  bool restoredUnreported_ = false;
  // Where a spawn runs: the provider (explicit hint, connector routing, then
  // firstSubProvider), its adapter and the model. A provider with no key of its
  // own runs on the Cumulo router when the router offers its model (CUM-541).
  // False when it cannot start; the owner was told why and the head noted it.
  bool routeSpawn(const PendingSpawn& p, std::string& provider, std::string& model,
                  ManagedAgentAdapter*& adapter);
  // L19-8: a provider the one park closed gets no spawn: move to the first open
  // sub provider, or refuse with the park's words. False when refused.
  bool moveOffClosedProvider(const PendingSpawn& p, const std::string& host, std::string& provider,
                             std::string& model);
  // L19-36: save a reply longer than the envelope whole to the card and end the
  // envelope with a marker naming the file and the real size. True when saved.
  bool spillWholeReply(const nimbus::orch::JobRecord& rec, const std::string& whole, size_t dropped,
                       std::string* savedPath = nullptr);
  // L19-35: the job reached a terminal state: keep it in the journal's finished ring
  // (with the file its result was saved to), then mark its record seen.
  void finishJob(const nimbus::orch::JobRecord& rec, const std::string& artifact,
                 nimbus::orch::JobState final,
                 const std::vector<std::string>* saved = nullptr);
  // SPAWN-JOURNAL-DURABILITY: the ack for a job whose record did not store.
  void deliverNotDurableAck(const PendingSpawn& p, const std::string& chatId, const std::string& suffix);
  std::string spawnProvider(const PendingSpawn& p) const;
  bool keylessToRouter(std::string& provider, std::string& model) const;
  // Validated coercion (subagents F5): the asked model when the provider lists
  // it, else the provider's sub default when listed, else the cheapest listed
  // model by the built-in price table, never the first (the priciest on most
  // lists). A substitution is named on the ledger line. False when no listed model
  // has a known price (the owner and the head are told why).
  bool coerceSpawnModel(const PendingSpawn& p, const std::string& provider, std::string& model);
  struct ModelChoice {
    std::string model;      // "" with `why`: nothing it lists can run
    std::string swapped;    // the ledger's words when it is not the one asked for
    std::string why;        // neither the asked model nor the sub-agent default can run
    bool coerced = false;   // not the asked one as it was asked
  };
  ModelChoice modelChoiceOn(const std::string& provider, const std::string& asked) const;
  // The provider's sub-agent default runs when the provider offers it: in its
  // model list, or accepted by the one validity check (a stored pick is never
  // refused - lane F2). Split out of coerceSpawnModel for the CCN ceiling.
  bool subDefaultIsRunnable(const std::string& provider, const std::string& sub,
                            const std::string& list) const;
  void refuseUnpricedModel(const PendingSpawn& p, const std::string& provider,
                           const std::string& asked, const std::string& sub,
                           const std::string& why);
  std::string routerOffer(const std::string& provider, const std::string& model) const;
  void refuseKeyless(const PendingSpawn& p, const std::string& provider, const std::string& model);
  std::string connectorHost(const PendingSpawn& p) const;
  void refuseConnector(const PendingSpawn& p, const std::string& provider, const std::string& host);
  bool hasKey(const std::string& provider) const {
    return d_.providerHasKey && d_.providerHasKey(provider);
  }
  std::string subModelOf(const std::string& provider) const {
    return d_.subModel ? d_.subModel(provider) : std::string();
  }
  // Whose a refusal's reason is (E2-SML2). Account: a key, a credit, a limit or a service's own refusal, so only the
  // owner's chats read it (accountWhy); the default, so a new refusal is never told by mistake. Anyone: the spawn's own
  // fault, or the device's. MayHaveRun: it most likely ran and its result will not arrive (every chat reads it).
  enum class Refusal : uint8_t { Account, Anyone, MayHaveRun };
  void noteSpawnRefused(const std::string& chatId, const char* name, const std::string& task,
                        const std::string& why, Refusal kind = Refusal::Account);
  // The Done text exactly as every copy must carry it (CUM-536 marker included).
  std::string deliveredReply(const nimbus::orch::JobRecord& rec, bool& unverified);
  // One entry per chat with unread notes (at most kSpawnNoteChats); `text` is that
  // chat's lines, bounded to kSpawnNotesMax bytes plus one fold line.
  struct SpawnNotes {
    std::string chatId, text;
    bool folded = false;       // budget spent: nothing more is listed for this chat
    bool mayHaveRun = false;   // a timed-out dispatch is among the lines
  };
  std::vector<SpawnNotes> spawnNotes_;
  // The spawn ledger (lane L). PSRAM-backed (WorkingAllocator): it is RAM-only
  // and bounded, and the JobEngine lives in internal SRAM on the device.
  enum class LedgerState : uint8_t { Queued, Running, Done, Failed, Refused, Cancelled };
  struct LedgerEntry {
    std::string chatId, name, task, tag, provider, model, asked, reason;
    std::string askedProvider;   // lane E2-SUB1
    std::string swapped;   // why the model that runs is not the one asked for ("" = none)
    std::string tools;     // what it ran, by name ("web_search x2, notion x0"; "" = unknown)
    LedgerState state = LedgerState::Queued;
    uint32_t atMs = 0;
    bool notDurable = false;   // its journal record did not store: a restart loses it
  };
  std::vector<LedgerEntry, nimbus::orch::WorkingAllocator<LedgerEntry>> ledger_;
  void ledgerQueued(const PendingSpawn& p);
  void ledgerStarted(const PendingSpawn& p, const char* tag, const std::string& provider,
                     const std::string& model, bool durable = true);
  void ledgerMoved(const PendingSpawn& p, const std::string& moved);
  void ledgerSwapped(const PendingSpawn& p, const std::string& why);
  LedgerEntry* queuedEntry(const PendingSpawn& p);   // this spawn's Queued row, or nullptr
  void ledgerRefused(const std::string& chatId, const std::string& name, const std::string& task,
                     const std::string& reason);
  void ledgerFinished(const char* tag, LedgerState st, const std::string& reason = std::string(),
                      const char* tools = "");
  const char* resultWords(const std::string& tag) const;
  std::string ledgerLine(const LedgerEntry& e, uint32_t now) const;
  // Found or added (bounded); nullptr when there is no room for a plain refusal.
  SpawnNotes* spawnNotesFor(const std::string& chatId, bool mayHaveRun);
  // Dispatch-timeout times, <= kAgentMaxJobs, none older than kMaybeRunningMs
  // (mutable: the const count drops expired entries too).
  mutable std::vector<uint32_t> timedOutAt_;
  void expireTimeouts() const;
  void noteDispatchTimeout();
  // `outside`: see deliversOutside(). Without it the text is the device's own words alone, with the names the head gave: a job's
  // or a connector's (at most 23 characters: a longer one is cut, JobRecord::name), a provider's (15) and a model's (39).
  void deliver(const std::string& chatId, const std::string& text, bool outside = false);
  bool outside_ = false, results_ = false;
  uint8_t unsure_ = 0;
  uint32_t lines_ = 0;
  mutable bool textOutside_ = false;   // the last ownerText holds words from outside (FreshResult::outside)
  // E2-FIX610: a line that names a key, a credit or a limit, or a step of the owner's: his chat's only (Deps::ownerChat;
  // spend_guard.h has the others'). `stopped`: of a helper that ran, else of one that did not start.
  void deliverAccount(const std::string& chatId, const std::string& ownersWords, bool stopped = false);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  bool ownersChat(const std::string& chatId) const { return !d_.ownerChat || d_.ownerChat(chatId); }
  bool accessEnded(const std::string& chatId) const { return d_.accessEnded && d_.accessEnded(chatId); }
  void dropEnded();   // the parked results and queued starts of the chats with no access (Deps::accessEnded)
#else   // the earlier engine: every chat reads the reason
  template <class Chat>
  static constexpr bool ownersChat(const Chat&) { return true; }
  template <class Chat>
  static constexpr bool accessEnded(const Chat&) { return false; }
  void dropEnded() {}
#endif
  // Lane E2-SML2: `why` as the assistant of `chatId` may read it (the refusal note, the ledger): whole in the owner's
  // chats; in any other "unknown error" and that it is not to be started again unasked (`other` holds that text). A
  // failed helper's report has that sentence as its hint (FreshResult::hint): its text goes to the person when no report
  // turn can run.
  const std::string& accountWhy(const std::string& chatId, const std::string& why, std::string& other) const;
  void emitJobState(const char* tag, const char* backend, nimbus::orch::JobState st);
  void emitJobCleared(uint32_t key);
  std::string firstSubProvider() const;
  // ...and the park's words for the first keyed provider it skipped as closed.
  std::string firstSubProvider(std::string* closedWhy) const;
  std::string nextSubProvider(const std::vector<std::string>& tried, std::string* closedWhy = nullptr) const;
  bool movedOffKeyless(const PendingSpawn& p, const std::string& host, std::string& provider, std::string& model,
                       ManagedAgentAdapter*& a);
  // A dispatch refused with `err` moves to the next open sub provider (CUM-887). On
  // success the attempt's provider, model and jobId name the run that started.
  struct SpawnAttempt {
    std::string& provider;
    std::string& model;
    Directive& d;
    char* jobId;
    nimbus::orch::ConnectorGrant grant;
  };
  bool spawnMayMove(const PendingSpawn& p, FabricErr err) const;
  bool spawnMoved(const PendingSpawn& p, FabricErr& err, SpawnAttempt& at);
  bool subProviderRuns(const std::string& provider, std::string* closedWhy) const;
  uint32_t nowMs() const { return d_.platform.nowMs ? d_.platform.nowMs() : 0; }
  uint32_t freeHeap() const { return d_.platform.freeHeap ? d_.platform.freeHeap() : 0xFFFFFFFFu; }

  Deps   d_;
  Tuning t_;

  uint32_t tagSeq_  = 0;
  bool     tagSeeded_ = false;           // tagSeq_ moved past every tag the journal holds
  SpawnOrigin origin_;                   // the turn in flight (RB-Q2a)
  struct Run {                           // one run: its start, sub-agents and report waves
    uint32_t id = 0, startMs = 0;
    uint8_t  spawns = 0, waves = 0;
  };
  Run      runs_[4];                     // the newest runs; an evicted or unknown id is closed
  uint32_t nextRun_ = 1;
  std::vector<std::pair<std::string, uint32_t>> chatRuns_;   // a chat's current run
  std::vector<std::pair<std::string, uint32_t>> tagRuns_;    // a dispatched job's run (RAM)
  std::vector<std::string> routineTags_;                      // lane E2-Z41: jobs a routine started (RAM)
  uint32_t takenRun_ = 0;
  std::vector<std::string> takenSaved_;
  Run* findRun(uint32_t id);
  uint32_t runOfTag(const std::string& tag) const;
  void noteSpawnStripped(const std::string& chatId, const nimbus::orch::Spawn& s);
  bool     waveCounted_ = false, capSaid_ = false;   // this turn's wave counted, its cap line said
  uint32_t notDurableNoteMs_ = 0;        // the last "will not survive a restart" line
  bool     notDurableNoted_ = false;
  int      rrIndex_ = 0;                 // round-robin poll cursor
  // A pause: when it began and how long it is. By the time that has passed, so neither the wrap of the 32-bit clock
  // after 49.7 days nor a month with nothing to do holds it closed (lane E2-TLS1, review J7).
  struct Pause {
    uint32_t from = 0, ms = 0;
    void start(uint32_t now, uint32_t length) { from = now, ms = length; }
    uint32_t left(uint32_t now) const { return now - from < ms ? ms - (now - from) : 0; }
  };
  Pause    nextPoll_;                    // global poll gate
  uint32_t pollBackoffMs_;               // lookGap() baseline
  uint32_t lookedMs_ = 0;                // when the last look at any job ended (0: none yet)
  void forgetOldFailures();
  uint32_t newestMs_ = 0;                // when the newest agent was started (this boot: or the boot itself)
  uint32_t lookGap() const {
    const uint32_t age = nowMs() - newestMs_;
    if (!t_.lookGapMs || age >= t_.lookLongMs) return t_.pollIntervalMs;
    return age < t_.lookSoonMs ? t_.lookGapMs : t_.lookLaterMs;
  }
  uint32_t gaveWayMs_ = 0;               // since when a look lets a person's message go first (0: it does not)
  bool lookGivesWay();
  bool nothingNew(const nimbus::orch::JobRecord& rec);

  // Stuck-job watchdog (RAM only - JobRecord is an NVS-persisted POD whose
  // layout must not change; a reboot resetting these clocks just restarts the
  // generous ceilings). Keyed by tag; entries clear on any terminal outcome.
  struct JobWatch { char tag[12] = {}; uint32_t firstErrMs = 0; bool parked = false; uint32_t toldMs = 0; };
  JobWatch watch_[nimbus::orch::kAgentMaxJobs];
  JobWatch& watchFor(const char* tag);   // find-or-claim (evicts a free/stale slot)
  void watchClear(const char* tag);

  // Lane QW4 (CUM-774, CUM-778; round 3, merge review 1-4): the background stop list (see
  // jobs.cpp). Saved fields: tag, jobId, backend, model, chatId, label, prepaid (the
  // session-estimate tokens already counted for it); the clocks are RAM.
  struct Stopping {
    std::string tag, jobId, backend, model, chatId, label;
    uint32_t prepaid = 0;
    uint8_t tries = 0;
    uint32_t cancelAtMs = 0, pollAtMs = 0, pollWaitMs = 0, firstErrMs = 0;
    uint32_t sinceMs = 0;   // when it joined the list (this run): the 15 min and 24 h limits
  };
  std::vector<Stopping> stopping_;
  bool stoppingLoaded_ = false;
  bool stopJob(const nimbus::orch::JobRecord& rec);   // true: confirmed or gone
  void markStopping(const nimbus::orch::JobRecord& rec);
  void finishStopped(const nimbus::orch::JobRecord& rec);
  void stoppedElsewhere(const nimbus::orch::JobRecord& rec);
  void endFailed(const nimbus::orch::JobRecord& rec);
  void toStopList(const nimbus::orch::JobRecord& rec, uint32_t cancelAtMs, uint8_t tries, uint32_t prepaid);
  bool keepStopping(Stopping e);
  void keepUnseenRun(const char* tag, const PendingSpawn& p, const std::string& model);
  void loadStopList();
  bool saveStopList();
  bool stopAgeLimits();
  void serviceStopList();
  void askStop(size_t i);
  void pollStop(size_t i);
  void stopUnreachable(size_t i);
  void countFinal(const Stopping& e);
  void countEstimate(const std::string& backend, const std::string& model);
  void endStop(size_t i);
  void stopFrozenHelpers();
  std::vector<nimbus::orch::JobRecord> frozenHelpers(bool ceiling) const;
  uint32_t frozenCheckedAt_ = 0;
  bool frozenChecked_ = false;

  std::vector<PendingSpawn> pending_;
  Pause    nextDispatch_;
  bool     dispatching_ = false;   // set around dispatchSpawn in pump (W6 arc gap)
  // A mark that stands while this lives, also when an exception (no memory) leaves the block: one left behind kept a
  // result's line from the person.
  struct While {
    explicit While(bool& mark) : mark_(mark) { mark_ = true; }
    ~While() { mark_ = false; }
    While(const While&) = delete;
    While& operator=(const While&) = delete;
   private:
    bool& mark_;
  };

  std::vector<FreshResult> fresh_;
  std::vector<LiveTag> liveTags_;   // capped (kLiveTagsMax), oldest dropped
  void noteLiveTag(const char* tag, bool live);
  bool liveFor(const char* tag) const;
  std::string freshChatId_;
  // The batch DRAINED (fresh results parked and no live/queued/dispatching
  // work) at drainedAtMs_. The stuck-synthesis clock runs from here, never from
  // the first result: a fan-out whose subs finish minutes apart is not "stuck"
  // just because its first result is old (CUM-480).
  bool     drained_ = false;
  uint32_t drainedAtMs_ = 0;
  // drained_ as the last take found it: restoreFresh puts it back with the results, so
  // a synthesis refused for memory on every pump still meets the stuck fallback (the
  // take re-arms the clock; without this the fallback never came).
  bool     drainedBeforeTake_ = false;
  void deliverOwnerFallback();           // the stuck-synthesis raw delivery
  bool rawText(const FreshScope& s, std::string& text) const;   // ownerResultsText; false: no memory for it
  // Who a chat is, for the sub-agents it starts (principalFor; no one's owner when unwired).
  bool chatIsOwner(const std::string& chatId) const;
  nimbus::orch::ConnectorGrant grantFor(const std::string& chatId) const;
  void refuseOwnersConnector(const PendingSpawn& p);
  static bool inScope(const FreshResult& f, const FreshScope& s);
  std::string takeFresh(const FreshScope* s, bool* unverified);
  std::string ownerText(const FreshScope* s) const;

  std::vector<ReapEntry> reap_;
  // Error arcs are calls-to-action: hold them for the tunable attention window
  // rather than Done's short grace - but NEVER forever.
  uint32_t attnHoldMs_ = 300000;         // 5 min default, mirrors the Param preset

  // 4 KB+ envelope: a member, NOT the poll-caller's stack (device: 16 KB task).
  // The poll envelope (16.5 KB with the v4 reply cap) - one PSRAM-backed slot
  // via WorkingAllocator, NOT an internal-SRAM member (the JobEngine is a
  // function-local static on the device).
  std::vector<nimbus::orch::ResultEnvelope,
              nimbus::orch::WorkingAllocator<nimbus::orch::ResultEnvelope>> envSlot_;
  nimbus::orch::ResultEnvelope& env_ref() { return envSlot_[0]; }
};

}  // namespace agent
