# The Agentic Harness (`lib/harness`)

This page maps the Orchestrator's policy and orchestration layer, shipped as a
standalone, host-testable PlatformIO library. Read it before changing
`lib/harness/` or `src/agent/`: it covers what loads at boot, which task runs
what, the shape of one turn, the self-driving layers, the contract set and the
invariants that must not regress.

Companion deep-dives: [turn-anatomy.md](turn-anatomy.md) (the exact prompt the
head model sees + how to dump it raw), [sub-sessions.md](sub-sessions.md) (the
sub-agent protocol, brief template, and persistence),
[provider-wire.md](provider-wire.md) (structured-output enforcement, tool-loop
wire rules, and failure handling per provider), and
[orchestrator-storage.md](orchestrator-storage.md) (storage tiers + no-SD
degradation). The lifecycle sections below are the high-level map that ties them
together.

## Lifecycle 1 - what loads when (Orchestrator boot)

Order matters; each step is in `src/main.cpp::setup()` or
`orchestratorBegin()`:

1. **`otaupd::bootGuard()`** - the first line: it burns one A/B boot attempt and
   self-reverts a bad OTA image after 3 boots (before any driver can crash it).
2. Board bring-up (`solide::begin`: SD, NVS, screen/LED tasks, battery),
   then two memory reroutes that everything downstream depends on: **mbedTLS →
   PSRAM** (TLS handshakes don't fit internal SRAM) and **malloc ≥128 B →
   PSRAM** (String/JSON churn).
3. Task watchdog configured (8 s, panic), but the main loop subscribes only at
   the end of setup: a slow SD or Wi-Fi boot must not watchdog-loop the device.
4. Config and mode from NVS (mode is resolved at boot; switching modes restarts
   the device). In Orchestrator mode the Bluetooth controller RAM is released and
   Bluetooth never starts.
5. Orchestrator starts Wi-Fi (station plus the setup access point; a TFT drops
   the access point while the station is connected). Notifier instead keeps
   Wi-Fi off and starts Bluetooth. Then
   **`memory::begin()`** (inside `beginWeb`) loads the vector DB from SD/LittleFS
   into PSRAM, scratchpad +
   retrieval config from NVS, and the episodic **hydrate** - day-stream JSONL
   files on SD are indexed and the last 512 messages rebuilt into the PSRAM hot
   ring, so per-chat context survives a restart with zero flash reads at runtime.
   A boot timeline row (`ev:boot` with reset reason, OTA result, and the crash
   summary after a crash boot) is captured. The boot record itself is the first
   line of the durable log, written before any of this runs
   ([orchestrator storage](orchestrator-storage.md#boot-record-and-crash-report)).
6. **`orchestratorBegin()`**: provider fabric + adapters, sinks, the job
   **journal restore from NVS** (active sub-agents re-attach and resume
   polling), running-memory load (LittleFS), routines load
   (`/data/loops.json`, every `nextRun` recomputed from now), the dream loop
   ensured (insert-if-missing; an owner pause survives), and finally
   `telegram::begin` spawns **`tg_poll`** - the task every turn runs on. The
   task spawns even with no Telegram token, because web/serial/voice turns are
   injected through the same queue.
7. The timezone (NVS) is applied in `loops::begin`, before any wall-clock math.
   SNTP arms from the network-up latch: the first main-loop tick that finds the
   station holding an IP kicks it, however early the join landed, and every
   reconnect kicks it again; while the link is up and the clock is still unsynced
   a backstop re-kicks on a doubling backoff (3 min up to 30 min, after lwIP's own
   retries). The latch reads the live link state, never the GOT_IP event, because
   a fast join on stored credentials fires GOT_IP before `setup()` has finished
   (see `nimbus/wifi/net_up.h`). The main task is the only SNTP producer
   ("Sync now" only requests a kick) and never touches TZ. Until first sync: the
   prompt says the time is UNKNOWN, wall-clock loops can't fire, dream maintenance
   is skipped, and pre-sync episodic rows are held and restamped at first sync.

## Lifecycle 2 - who runs what (task topology)

| task | watchdog | runs |
|---|---|---|
| main loop (core 1) | **8 s panic WDT** | rendering, ring, touch, battery/thermal/OTA ticks, staged device actions, `reapStuckTurn`, retention prune (6 h) |
| **`tg_poll`** (core 0) | **none, deliberately** (its long-poll blocks ~25 s) | everything agentic, single-writer: Telegram long-poll, every LLM turn (owner, synthesis, scheduled, post-OTA), the loops tick (20 s gate), the dream firing, the sub-agent dispatch/poll pump (every pass of the task), staged-mutation drains |
| AsyncTCP | none | all `/api/*` + `/mcp` handlers - they **stage** mutations and read snapshots, never touch agentic state directly |
| screen / leds / sfx | none | rendering + input + audio |

The single-writer rule is the concurrency model: anything that wants to mutate
orchestrator state from another task goes through a staged mailbox (spinlock'd
slot or PSRAM queue) drained on `tg_poll`, and anything that wants to read it
gets a snapshot rebuilt on `tg_poll`. Cross-task device actions (LED, config)
stage the other way - `tg_poll` → main loop. Because turns run synchronously on
`tg_poll`, a wedged turn freezes Telegram, routines and `/update`. The safety
net is therefore the head-loop caps and the per-round socket-budget clamp, plus
a main-loop reaper that collapses the ring arc after `deadline+120 s`.

## Lifecycle 3 - one turn (summary; full detail in turn-anatomy.md)

```
entry (owner msg | sub-agents finished | loop fired | post-OTA)   [tg_poll]
  → heap gate (12 K total-free floor + 5 K largest-block guard) → episodic user row (durable-first)
  → vector recall (embed + composite score + MMR)
  → composeInstructions: role/contract → identity+time → directive+running-memory
    → capabilities (live manifest + tool list) → running sessions
    → RECENT CONVERSATION (per-chat, one exchange per turn, append-only between
      boundaries, every turn after the fold anchor up to the head's history budget,
      read from the per-chat conversation cache: no card read on a steady-state turn)
      → scratchpad → recall (its own byte bound, and a per-turn floor so it always
      has room) → memory-howto
  → input: [MEMORY RESULTS] + [FRESH RESULTS] + [ACTIVE SESSIONS] + providers/models
    /connectors digest + [CHANNEL]/[USER] (or [SYSTEM]/[SCHEDULED LOOP])
  → host pick (resolveHeadHost: a keyed orchHost, else the first keyed provider) + per-chat conv chain
  → budget gate → head tool loop (≤8 rounds / 600 s wall clock / heap re-gate
    / byte budgets; each round's socket timeout clamped to the REMAINING budget;
    a round whose request would outgrow its body budget gives up, in one order
    (turn_fit.h), the arguments of calls that already ran and the older tool
    rounds, then recall and the attached skills, history before
    today and today's beyond the newest exchange - each named in the request's
    [LEFT OUT] note - and only then the newest round's results, the ones the
    model has not seen yet; nothing goes before a real refusal, and the summary
    pair and the newest exchange never go - so a long loop or a big write still
    answers)
      round: model → tool calls → registry dispatch (memory.*, web.search,
      device.control, files.*, loop.*, session terminate…) → results fed back;
      thinking + merged tool rows captured to episodic (glass box)
  → terminal orch_turn → parse (lenient) → applyTurn:
      memory (per-chat) → device[] (validated; protected keys refused;
      scheduled-turn rails) → mem_write/mem_query → session_ops spawn/terminate
      → reply/ask delivery → episodic assistant rows
  → retry/failover ladder ONLY if zero tools executed (side-effect replay ban)
  → turn end, once on EVERY exit: each host's billed usage, filed under that host and
    the model it billed with (TurnSpend), metered in one ledger write (attribution:
    turn/synthesis/loop:<id>); a failed turn's billed rounds included; the failure
    chain (each failing host's first cause, in order) rides the turn-end event
```

**Spend and causes per turn.** Every billed response is filed once, under the
provider and model that billed it, on every exit path: the fabric gives each host
its own counter, the legacy ladder each attempt, and the engine meters the whole
table once at turn end (`BudgetConfig::recordSpend`; one NVS ledger write per turn
on the device). `nimbus::orch::ledgerDelta` is the one place that knows what each
provider's counts mean: Anthropic leaves cache reads and writes out of its input
count, OpenAI, Mistral and Z.ai include them (so their input is split into uncached,
cached and cache-written, each at the model's own rate, else 0.1x and 1.25x of the
input rate), Cumulo splits by its upstream in the same way (`kCumuloCacheSplit`: it
bills the cached input of an OpenAI, Mistral or Z.ai model at the cache price; a
router that does not bill Claude's cache reads and writes leaves that count over the bill),
and a custom endpoint is billed at the input rate. A failed turn keeps a bounded
failure chain (at most three hosts, each host's first error and its attempt count,
160 bytes each): the owner notice names the first cause, and the turn-end row, the
error timeline row, the routine record (`lastErr`) and
`device.status.lastFail` all carry it. The next turn's `[FALLBACK]` note says whose
turn switched, how long ago, the whole provider path and why.

Prompt v2: the system prompt has two variants, selected by the NVS `orchPromptV2`
flag (default off). v1 is the historical prompt. v2 compresses
the inlined orch_turn field docs to their essentials plus the rules a JSON schema
cannot enforce, de-duplicates the memory-tier explainer, and keeps every safety
rail; the wire schema (`ORCH_SCHEMA_BODY`) is unchanged. v2 is about a third
smaller (the default-fixture goldens `test/golden/orch_prompt_default.txt` and
`orch_prompt_v2_default.txt` are about 14.8 KB and 9.8 KB) and, in the A/B eval run
when v2 was introduced (`tools/eval_prompt_ab.py`), reached
task-success parity with v1 on Anthropic and OpenAI while billing roughly 1,200
to 1,900 fewer input tokens per turn. It stays OFF until enabled per device;
`composeInstructions` reads it from `ComposeInputs::promptV2` (wired from
`HarnessConfig::promptV2`). See `docs/proposals/harness-prompt-audit.md` for the
comparison and findings, and `tools/harness_prompt_cost.py` for the size
measurement.

Model routing: the head host is `orchHost` while it has a key, else the first
keyed provider in `providerPriority`, else the keyed router (Cumulo, then Z.ai),
else any other keyed provider (`resolveHeadHost`, the one rule the screen and the
web page also use). A pinned host whose key was removed is skipped, and the owner
is told once; with no key anywhere every turn answers "No AI provider has a key:
add one under AI." without a request. The model can switch its own
host and model via the `orch_model` action (validated by the one model check, key
required; a miss answers `not in <provider> list cached <date>; refresh queued` and
queues one list refresh, at most one per provider an hour; a switch away from a head
that is paused, out of credit or over its budget is refused with the reason, since the
failover is already automatic and temporary, unless the owner asks again by name), but
keys, priority order and routing stay owner-only, both structurally (no setter
exists in the config contract) and by protected-key refusal. Failover walks up
to 2 keyed alternates; a fresh provider thread each time. A failed turn sends the
owner ONE message (switch notices are held and folded into it).

**One gate per provider for every paid seam.** Before any request, the chat head,
sub-agent spawns, embeddings, the photo caption step, speech, the download scan and
image generation ask the one per-provider park
(`nimbus::orch::providerPark().available(provider, seam, ...)`, or `peek` for a read
that may send nothing): a provider closed by a billing refusal or a refused key -
learned on any seam - or held by the pause switch gets no request. The Cumulo router
closes it only for the reasons its refusal contract says park
([provider wire](provider-wire.md)). The park lives in `lib/core` and is saved to a flash file by
the device (`src/agent/provider_gate.cpp`), so it survives a restart; the spend
ceiling freezes paid calls through the same pause switch.

**Daily spend warning.** Each provider has a default daily warning threshold: the
larger of 5 USD and three times its median spending day over the last 30 days of
the usage history (a fresh device: 5 USD), or the owner's own cents limit when one
is set. Each day counts at what its requests cost; "other models" whose cost is only
a guess (those of days up to the update to version 6.5.1, or with a model that has no
known price) are left out of the median. The turn's
budget gate checks it, and when a day's spend at a provider
crosses it the owner gets one plain message for that provider that day (never from
a quiet background turn; the next owner turn says it).

## Lifecycle 4 - the self-driving layers

- **Compaction (the fold)** (see [compaction.md](compaction.md) and
  [architecture/fold-ladder.md](architecture/fold-ladder.md)): one shared fold
  driver on the tg_poll pump (the engine thread on the VN) summarizes a chat when the
  history after its anchor reaches the head's soft mark (the 48 KB default follows the
  model; on the 85 KB floor it is v5.1.1's 48 KB), after 200 messages, or when a shift
  hid rows; `/compact` and Summarize Now on demand. One rung a pass down the ladder
  (the head, the owner's priority list, the router only on a router-only device, the Sub
  model); a
  failed cycle retries 15 min, 1 h, 4 h, then every 12 h and never pauses for good;
  12 paid automatic requests a local day. A slice whose rows cannot be read yet waits
  and the anchor never moves past a row no summary took. Anchored summary, then the
  provider-thread reset, then the `## CONVERSATION SUMMARY` prompt section; state is
  rollback-safe on LittleFS.
- **Sub-agents** (see [sub-sessions.md](sub-sessions.md)): fire-and-forget
  background workers on provider fabrics; ≤6 tracked / 4 in-flight; asked again
  1.5 s after an answer, 5 s once the newest has run for two minutes, 15 s after
  ten (every 15 s on engine 1 and on a hosted instance); once every sub has finished, one unattended synthesis turn reports
  (raw-delivery fallback 60 s after that drain, so results are never lost).
- **Routines**: owner- or agent-created `{schedule, prompt}`
  records fire scheduled turns. The fire decision is a pure, hard-coded gate
  table (enabled → approved → breaker → clock → due → chat-allowed → per-loop
  fires/tokens → device window/tokens) - never LLM-judged. At-most-once:
  `nextRun` advances and persists before the fire; no backfill after downtime.
  Auto-pause (with one owner alert) on repeated failures, daily token cap,
  chat de-allowlisting, or 5 identical results. Agent-created routines start
  unapproved and cannot fire until the owner approves, with one deliberate
  exception: a **one-time wakeup** (`wakeup.set`, schedule kind `once`,
  2 min–7 days out) is auto-approved, because it is a bounded single fire
  under the same daily fire/token governor, visible in `/loops` and the web
  Routines tab, and cancellable like any routine. It retires after firing
  (one 5-min retry if the turn itself failed, then an owner alert); at most
  4 armed at once; only an admin's conversation can arm one.
  **Delivery** (`nimbus/orch/loop_delivery.h`): a routine remembers the
  chat it was created from (an explicit `chat_id` wins, else the creating
  turn's chat: `web`, a Telegram chat, `voice`) and the fire is aimed at a
  resolved target, never `""`. No remembered chat means the owner's Telegram
  chat (owners list, else first allowlist entry) when a bot token is set, else
  the web chat. When the bot token is gone, the owner's own Telegram routine falls
  back to the web chat and the reply opens with a sentence saying so; any other
  unreachable Telegram chat (removed, tenant revoked, allowlist emptied, a
  member's chat) pauses, because a fallback turn runs as the web chat (admin).
  A loop's web-chat output is written to the web history and counted as an
  async delivery (`agent::deliverToWebChat`): an open web chat re-renders its
  history within its idle watch (every 30 s), and the output is never any turn's
  reply nor the legacy single-slot `GET /api/chat` reply (either would hand it to
  the owner's next message). A loop turn never fabricates a "Done.".
- **The nightly memory upkeep** (the "dream" loop): a reserved, undeletable (pause-only)
  daily loop at 03:30 local (the device timezone - Settings → Mode & identity). It makes no
  model call (v5.2.0, lane RB-Q2b: the reflection turn that wrote memories, the running
  summary and the scratchpad from yesterday's conversation is gone, and with it every token
  the night spent; the conversation itself is untouched, and the head's own turns still
  write memories, the running summary and the scratchpad). What the reflection used to copy into memory facts is
  read by code instead (ruling 90): at turn open, beside memory recall, the store's word search (the one
  `memory.episodic` uses: the RAM ring with no read, older indexed rows with at most 16 record-block reads, never
  the cold pass, and no paid call) finds the owner's own earlier lines of the
  chat for the new message; up to 3 (320 B each) that are older than the history window and not in the summary
  ride the recall block verbatim and dated, inside the recall budget, gated like recall
  (`TurnEngine::earlierRecall`, `agent::earlierBullets`). The night is one pure pipeline,
  `dream::runNight` (`lib/harness/src/dream.cpp`, host-tested); the device glue only binds
  its seams. First, memory writes the day's turns queued during an embedding outage are
  stored (up to 10, 30 s). Then vector decay + expiry prune + windowed dedup + persist, at
  most once per local day, skipped if the clock never synced.
  - **Outcome.** The `ev:dream` row says what happened: `ok` with the maintenance counts,
    `skipped` (maintenance done earlier today, or the clock not set) or `skipped tonight`
    (the busy gate deferred it until 07:00, so that day has no maintenance; a fire caught
    up after a restart past 07:00 inside the boot's quiet window ends the same way). The
    breaker never disables the loop. The stored record takes this firmware's name and
    prompt at every boot (`orch::refreshReservedText`); the owner's pause and the schedule
    stay.
  - **Gate.** 10 min quiet + no jobs + heap, deferring 15 min otherwise. Busy defers
    are capped at 12 per night; the heap floor is not.
  - **State.** `/data/dream.json` (LittleFS): the maintenance day. A file earlier firmware
    wrote (attempts, streak, the quiet-night hash, an in-flight marker) loads with those
    fields ignored. The file is read once per boot; after that RAM holds the day and each
    save is for the next boot, so a file area that is not mounted or refuses writes cannot
    rerun maintenance. Such a night is not written at all when the file area is not
    mounted, and its row ends `state not saved (storage not mounted)` or `(storage write
    failed)`. `/api/state` reports `fsMounted` and the last night (`dream`: `last`,
    `cause`, `stateSaved`, `stateWhy`), and the health report has an internal-storage row.
  - `DREAM` console fires it now. The console replies `DREAM queued`; the night runs on the
    turn task and logs `DREAM fired ok=<0|1> detail=<...>` when it ends. Maintenance still
    runs at most once per local day, so a second drill that day writes a `skipped` row.
- **Self-wakeups.** Nothing is ever held for the owner's next message. When a background
  turn (a routine, a loop, a sub-agent result) has something worth telling the owner during
  quiet hours (22:00 until the owner's quiet-hours-end setting, default 09:00 local), it
  arms ONE self-wakeup through the routines scheduler: a one-time loop record, created
  without approval, at most one pending per kind, due at the end of quiet hours (within
  24 h), listed with the routines and cancellable like any of them, gone after it fires,
  and persisted so it survives a restart. Its only job is one short turn with no tools that
  change anything: at wake time the note is re-checked - dropped when stale (its window
  passed, e.g. a brief about delays that ended) or already delivered by a routine -
  otherwise sent in plain words saying what it is and when it was noticed ("Noticed at
  HH:MM:").
- **Quiet background turns** (a quiet routine): every
  engine notice - failure replies, provider-switch and budget notices - is held
  back and logged instead of sent; the outcome is recorded where the owner reads
  it later (the timeline row, the routine's last error). A turn's own reply still
  delivers if the model decides the owner must see it.
- **The update notice is a fixed string**
  (`nimbus/orch/unattended_policy.h` `updateNoticeText`, `TurnEngine::recordNotice`): "Updated to
  <version>" and the release's one-line note, with no model call and no tools (v5.2.0, lane RB-Q2a: the
  model-written post-update turn rewrote a day the owner had just corrected). The OTA hook stages the text;
  the poll task resolves the owner's chat, sends it and writes its history row at once, with no effect tags.
  On a device with routines it adds one line naming `/loop grants on`.
- **Background work waits for the owner** (`nimbus/orch/owner_first.h`): an automatic fold waits
  for two quiet minutes, but at most 6 turns or 10 minutes, then starts right
  after a reply went out (a fold a context overflow queued runs at once). A
  message that arrives while either is already running waits for it to finish
  (the turn task is single by design).
- **The unattended policy** (`nimbus/orch/unattended_policy.h`, v5.2.0, ruling 76): one table,
  one row per class of turn nobody asked for (routine, owner reminder, the assistant's own wakeup,
  self-wakeup, sub-agent report, the update notice), says which classes of tool it
  may call; `docs/security.md` has the table. A refused call is answered with one plain "Not run: ..."
  line at the registry's access seam on every route; the turn is offered only what its row allows; its
  end-of-turn fields are cut to the row (logged); its requests carry the provider's built-ins only where
  the row may spend and nothing where it may not. Sub-agents such a turn starts carry no owner connector,
  attach, chat context or project, inside a run's caps (`JobEngine::setSpawnOrigin`, `beginRun`).
- **Unattended-turn rails** (routines, wakeups, sub-agent results
  synthesis alike): the caller rule table
  (`nimbus/orch/action_rules.h`) refuses them every owner-attended action - the main
  model, `reboot`, the voice, provider-routing, safety-override and device-name
  knobs, routines, skills, people, standing-rule changes, stopping sub-agents and the
  owner's connected tool servers - at both the apply layer and the tool-dispatch
  seam, because sub-agent results and routine prompts are untrusted-content
  injection surfaces. The same table refuses members, guests and the LAN endpoint
  everything that changes the owner's device.

## Lifecycle 5 - interrupts (what device life does to the harness)

- **Mode switch / restart**: hard restart, no teardown. Routines can't double-fire
  (persist-before-fire) and daily cost counters can't be reset (rollover is
  clock-gated), which is exactly why scheduled turns may not restart the device.
- **OTA install**: runs alongside the live poller (stopping it once crashed the
  device mid-install); the ring becomes the progress bar; voice is refused;
  every phase writes a timeline row; after the post-update boot validates, a
  staged system turn tells the model what changed (release notes persisted
  across the restart in NVS), bounded and once the owner has been quiet for two
  minutes (see the quiet background turns above).
- **Voice hold-to-talk**: blocks the main loop (WDT suspended around record and
  STT); `tg_poll` keeps running and the transcript is injected as a normal turn.
  A waiting injected turn (voice, web or serial) ends `tg_poll`'s idle waits
  early (`nimbus/net/tg_poll_sched.h`): it cuts a long-poll that is
  still waiting for its answer short (offset untouched, so nothing is lost),
  ends the inter-cycle pause or a poll-error backoff, and skips the next
  cycle's poll - never two running: the cycle after a skip checks Telegram
  first with an immediate getUpdates, so Telegram is never starved. Same
  single task and TLS session. Once `tg_poll` reaches one of those waits the
  turn starts within a few tens of milliseconds instead of waiting out the
  ~30 s long-poll; it still queues behind a running turn, outbound sends and
  a poll reconnect that are already under way. On the new engine what a web page
  staged for this task ends the idle waits the same way: a routine change, the
  question behind Turn anatomy or the summary card, Summarize now, Clear
  conversation. The next pass takes it, so one item ends one wait.
  A finished agent needs no wait at all: the pass that sees the last one end runs
  the report turn, after the turn of a person's message that already waits. To see that
  end, the device asks one running agent in each pass, in turn, and beside running agents
  the long poll lasts a second instead of 18: one agent's end is noticed within about
  3 seconds, four agents' within about 10. Once the newest agent has run for two minutes
  the poll lasts 5 seconds and an end is noticed within about 7, after ten minutes 15
  seconds and within about 17. It costs about 23 requests a minute to the provider and as
  many to Telegram in the first two minutes, then about 9, then 4 (3 before) and none when
  none runs. An answer that says nothing new is not written down by the engine but once in
  15 seconds; the transport's trace line of each exchange stays in the RAM ring and on
  serial. A question lets a person's message that waits go first, and whatever holds the TLS work slot the question would
  wait for, for 15 seconds at most. That is what is said by hold to talk while it is on its way, and also a large page sent
  through Cumulo: while one loads, a helper's end may be noticed up to about 15 seconds later.
  A provider that fails is asked every 30 seconds, then more slowly. Still one connection at
  a time. A run that somebody stopped on its provider is over, and its report says so.
  A job whose questions all fail for 15 minutes is given up; time in which the device had no
  Wi-Fi and asked nobody does not count.
- **Low-battery deep sleep**: full stop; config persisted; wake by the 5-minute
  timer. All
  loop state re-derives at the next boot (no backfill), and the first 10 min
  post-wake never dream.

## Layering

```
src/agent (device glue: NVS, TLS, FreeRTOS, sinks)      ~thin
   ↓ injected contracts
lib/harness (agent::) - POLICY + ORCHESTRATION           host-tested
   ↓ composes
lib/core (nimbus::orch::) - MECHANISMS                   host-tested
   (turn contract, head loop, tool registry, memory engines, journal, loops)
```

Rules: `lib/harness` never includes Arduino, `src/`, or device headers; every
device dependency arrives through a contract at construction. `lib/core` never
includes `lib/harness`. Model-visible strings live in the harness (or below)
and are golden-pinned - never device-side.

## The device seam's files

The device glue between `agent::orchestrator::` and the engine is split in three, with
no behavior change (lanes RB-SEAM1a and RB-SEAM1b), so a second engine can be bound beside
the old one:

- `src/agent/orchestrator.h` is the one header the device's other files include. It
  declares the engine-neutral calls and includes `src/agent/engine_api.h`.
- `src/agent/orchestrator_common.cpp` defines every call `orchestrator.h` itself declares:
  job glue, ring arcs, voice, the tenant table, the session snapshot and staged terminates,
  the status getters, the reply sinks and the recent-results ring.
- `src/agent/engine_api.h` lists the calls an engine seam defines: turn entry, status for
  the web, last-turn data, the fold status, clearing the conversation, and the few calls
  the common half asks of the engine. `src/agent/orchestrator_e1.cpp` defines them for the
  old engine and is the only device file that includes `nimbus/harness/engine.h`.
- `src/agent/orchestrator_common.h` is private to the two `.cpp` files.

`test/test_engine_api_seam` pins the split.

Every other device file that used an old-engine header is fenced off from an engine-2 build
(lane RB-SEAM2, no behavior change: no build defines `NIMBUS_ENGINE` yet, so every build is
engine 1):

- `tools/engine/list_engine1_includes.py` lists each device file that includes an
  old-engine header (the old turn engine, its prompt machinery, the built-in skills, the
  dream turn and the engine-1-only tool headers), directly or through another header.
- `tools/engine/guard_files.txt` records the decision per file: `guard` (the include and
  its uses sit inside `#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1`), `engine1_only`
  (the whole file is engine 1, such as the seam, the dream subsystem and the old skill
  store's glue), or `neutral` (it reaches what it needed through `engine_api.h`).
  `--check` fails on any includer the file does not cover;
  `tools/release_gate/test_list_engine1_includes.py` runs it on the tree.
- `src/agent/engine_tools.h` declares the tool families an engine registers on the shared
  registry; `src/agent/tools_e1.cpp` defines them for the old engine (memory, prefs.edit,
  openq.edit, models.list). Registrations whose descriptions live in a subsystem file stay
  there, behind the guard.

The engine-2 device images (lane RB-I0) are the `*-e2` envs of `platformio.ini`
(`esp32s3-e2`, `esp32s3-cyd-e2`, `esp32s3-cyd-35-e2`, `esp32s3-cyd-40-e2`, `test-e2`,
`test-cyd-e2`). Each is its engine-1 twin plus `custom_nimbus_engine = 2` and the engine's own flags
(`[engine2] engine_flags`: `-DNIMBUS_ENGINE=2` and two wraps of the linker: littlefs's flash read goes to
`src/sys/lfs_read_bounce.cpp`, the TLS handshake to `src/sys/tls_resume.cpp`, see [security.md](security.md));
the engine-1 envs are unchanged.

- `tools/engine/engine1_only.txt` lists the engine-1 sources (the old seam and glue, and the
  library sources behind the old-engine headers); `tools/engine_filter.py` drops them from an
  engine-2 build.
- `src/agent/orchestrator_plain.cpp` is the engine-2 seam: it defines every call of
  `engine_api.h`. Until RB-I1 and RB-I2 bind the engine it is a stub that answers every
  message with one fixed line, as device copy, and calls no model. `src/agent/tools_plain.cpp`
  defines the `engine_tools.h` hooks; the stub registers no tool.
- No old-engine tool registers on engine 2: every registration in a neutral device file sits
  inside the engine-1 guard. `tools/engine/list_tool_registrations.py --check` fails on one that
  does not; an engine-2 binding registers its tools from a file on its
  `ENGINE2_REGISTRATION_FILES` list.
- `tools/engine/e1_symbols.txt` (generated by `tools/engine/gen_e1_symbols.py` from the
  engine-1 builds) lists the symbols only engine-1 objects define;
  `tools/release_gate/check_elf_symbols.py --engine1-absent` fails when an engine-2 ELF
  defines one.
- The size, stack and static-RAM gates cover the e2 images: `check_image_size.py` (slot fit;
  the per-lane allowance once the baseline records them), `check_tg_poll_stack.py` (rows with
  `"engine": 2` in `tg_poll_stack.d/RB-E2.json`) and `check_static_dram.py` (the `engine2`
  table of `static_dram_ceilings.json`). `tools/build_all.sh` builds all six and runs the
  gates; CI's `engine-images` job builds `esp32s3-cyd` and `esp32s3-cyd-e2`.

## The contract set

| Contract | Header | Device impl | Test fake |
|---|---|---|---|
| Platform (clock/heap/delay/PSRAM alloc) | `nimbus/harness/platform.h` | closures over `millis`/`ESP` (orchestrator_e1.cpp) | `test/support/fake_platform.h` |
| HarnessConfig (provider/loop/budget/tts) | `nimbus/harness/config.h` | `src/agent/store_config.cpp` over NVS `store::` | `test/support/fake_config.h` |
| HttpTransport (whole-body request/response) | `nimbus/harness/http.h` | `src/agent/transport_tls.cpp` (TLS, arbiter, CA policy) | `test/support/fake_http.h` (scripted exchanges); `test/support/scripted_provider/` (a scripted model in each wire dialect) |
| Channel (send/speak/allowlist) | `nimbus/harness/channel.h` | Telegram + TTS sinks | `test/support/fake_channel.h` |
| Fabric (sub-agent backends) | `nimbus/harness/fabric.h` | provider adapters via `adapter_factory` | `test/support/fake_fabric.h` |
| Tools | `nimbus/orch/tool_registry.h` + one MCP-dispatch closure | `memory::handleMcp` (Lock + persist) | inline recorders |
| Hooks (lifecycle observers) | `nimbus/harness/hooks.h` | SFX / lastturn capture / log breadcrumbs | recorders |
| hlog (log seam) | `nimbus/harness/log.h` | `alog` ring (`GET /api/log`) | `LogCapture` |

**Security rails are structural**: `HarnessConfig` has NO setter for provider
keys, `providerPriority`, or `orchHost` (human-only surfaces). Who may run each
device action and config knob (the caller rule table, `nimbus/orch/action_rules.h`)
and risk-note composition are portable policy in `apply.cpp`, pinned by
`test_harness_apply` and `test_action_rules` - the injected execution closures
contain no policy branches.

## Threading invariant

The harness is **single-task by construction**: every entry point
(handleMessage, pump/pollJobs, injectScheduledTurn) must be called from ONE
context - on the device that is the `tg_poll` task. Cross-task writes ride the
staged-mailbox pattern; cross-task reads use fixed-buffer echoes. The memory
`Lock` (recursive FreeRTOS mutex) stays in `src/agent/memory_subsystem.cpp`;
the harness reaches tools only through the injected dispatch closure, which the
device wraps in the Lock (`withMemoryLock`).

## Test pyramid

- **Unit/contract (host)** - `test/test_harness_*` (Unity, `pio test -e native`):
  fabric routing, config boundary, compose + PROMPT GOLDENS
  (`test/golden/orch_prompt_*.txt`), apply security rails, jobs state machine,
  schema/field-docs goldens (`orch_schema.json`). Golden workflow:
  `GOLDEN_UPDATE=1 pio test -e native -f <suite>` re-blesses; a missing golden
  is a FAILURE; drift dumps to `test/golden/out/` for a plain `diff`.
- **Integration (host)** - full-turn Rig suites (compose → provider →
  parse → apply against scripted fakes) and the day-in-the-life timeline.
- **E2E (hardware)** - HIL L5/L8/L10 (live providers, real keys) and
  **L12 mock-LLM** (`tests/hil/mock_llm.py` + `test_l12_mock_llm.py`): the
  device's keyless custom adapter pointed at a LAN mock OpenAI server -
  deterministic on-device turns through the real lwIP/TLS-arbiter stack, no
  provider cost.

Shared fakes are header-only in `test/support/` (PlatformIO compiles each test
dir separately - include them relatively).

## Engine 2 seams (the rebuild)

The plain engine of the harness rebuild is built beside the current one. The engine-2
device images (the `*-e2` envs, above) link its seam as a stub until RB-I1 and RB-I2 bind it.

The host builds (`pio test -e native`, nimbusd, harness-lab) compile both engines. A
device env compiles one: `tools/engine_filter.py`, a pre-script every `[s3]` env runs,
drops each source listed in `tools/engine/engine2_only.txt` from an engine-1 build (the
env option `custom_nimbus_engine`, 1 when absent). Leaving the files unreferenced is not
enough: the device link loads every lib/core and lib/harness object, and `--gc-sections`
keeps the unwind tables of one whose code it drops (an engine-2 image drops those too:
`tools/unwind_tables.py`). A lane that adds a lib/core
`orch_tx_*`, lib/harness `plain_*` or `providers/plain_wire_*` source lists it there in
the same commit; `tools/release_gate/check_engine_filter.py` fails otherwise, and on any
built engine-1 `firmware.map` that names an engine-2 object.

The seams are declared up front so each lane fills one body:

- `lib/core/include/nimbus/orch/tx/` - the transcript: items and their line codec
  (`item.h`), the RAM arena (`arena.h`), the log on storage over a `TxFiles` interface
  (`log.h`), the stub rules (`rules.h`), profiles and budgets (`budget.h`), digests
  (`digest.h`) and migration (`migrate.h`). Every function returns a typed
  `tx::Status`; a body not written yet answers `Err::NotImplemented` with its own name.
- `lib/harness/include/nimbus/harness/plain/` - the engine (`engine.h`), one exchange
  (`exchange.h`), the per-dialect wire interface (`wire.h`, reached through
  `plain::wireFor`), request composition (`request.h`), guards, delivery, and one header
  per module that hooks in (resume, compaction, rails, media, routines, agents, truth,
  documents).
- `plain/hooks.h` - the seven seams the engine calls: `beforeDispatch`, `afterResult`,
  `beforeDeliver`, `afterDeliver`, `idleStep`, `bootResume`, `afterReply`. Modules register into a
  fixed `HookSlot`; a seam runs its handlers in slot order, never registration order,
  and a slot holds one handler.

### Transcript lines and the arena

Every transcript item is stored as one line and never rewritten (`orch_tx_item.cpp`):
a JSON object with short keys, the kind letter `k` first and the sequence number `q`
always, then only the kind's own fields that differ from their defaults, and last
`"z":"<crc32>"` over every byte before it. The tail has a fixed width, so a line cut by a
power loss, glued to the next append or damaged in one bit fails its crc and is dropped,
never repaired; a line is at most 60,000 B with its newline, and a longer one is refused
whole. Strings are kept byte for byte (renderers repair UTF-8), with control bytes
escaped so a line never holds a raw newline. Readers skip keys they do not know, so the
format only grows. `checkLine` reads a line's kind, `q`, turn and time without decoding
its text, for the restart fill and for scans. `messageStamp` writes the send-time stamp
every rendered message carries, with the year and the weekday (`[2026-11-17 Tue 13:02]`),
from the device's one stamp function (`orch::day::stamp`, `day_start.h`, which engine 1's
per-turn clock line uses too). Between midnight and the device's day start (setting
`day_starts`, default 04:00) it also names the day still running:
`[2026-11-18 Wed 00:30 (day 2026-11-17 until 04:00)]`. With no clock it says
`[time unknown]`, never a 1970 date.

`TxArena` (`orch_tx_arena.cpp`) is the RAM side of one chat: a single block from the
allocator it is given (PSRAM on the device, 576 KB for a chat, sized to the full profile), records of a 32-byte
header and the stored line growing up, a table of 4-byte offsets growing down. Appends,
the restart fill (`appendLine`), lookups by `q`, reads of a line and dropping the items a
compaction folded all work inside that block: `test/test_tx_arena` counts every
`operator new` and proves 1,000 appends take none. `get` decodes into the caller's item.
`TxArenaPool` keeps three chats resident, least recently used first out, and reuses each
slot's block. `test/test_tx_item` round-trips every kind with every field set and drops
every cut and every flipped bit of a line.

### The transcript log

`TxLog` (`orch_tx_log.cpp`) keeps a chat's transcript on storage under
`/mem/tx/<chatKey>/`: append-only segment files `seg-000001.jsonl` rolled at 1 MB,
`head.json`, and bulk payloads in `b/<turn>.txb`. Storing an item is exactly one append of
its whole line, and nothing in a segment is ever rewritten. A power cut that tears an
append leaves bytes that readers drop (no line end, or a failed crc); the next append
after a restart starts with `~` and a line end, so it is never glued onto them and a tail that lacked only its line end is never completed.
`head.json` is only a cache with its own crc: at open it is trusted when the line it says
ends the open segment is there, then the lines written after it are caught up; when it is
missing, torn or stale it is rebuilt from the segments (newest segment first, until the
newest digest, pointer move, owner message and turn open are found). A cut between its
temp write and the rename leaves a state open accepts.

The restart fill is one sequential read in 8 KB slices from just past the newest digest's
`thru` to the end of the open segment, into the chat's arena; when the arena cannot hold it
all, the oldest turns are given up and reported, so the newest stay. `store` is the persist
point the engine calls for every item: into the arena, then the arena's bytes to storage.
When storage refuses (no card, lock, memory floor), the item stays in RAM flagged not
stored and the turn goes on; it is never written later. Chat keys are lower-case letters, digits,
`_` and `-` only, and a bulk handle (`b/<turn>.txb@<offset>+<length>`) names a turn number
and offsets, never a path, so nothing reaches outside the chat's folder.
`test/test_tx_log` covers reopening, the head cache, a cut at every append, torn and
partial writes, the bounded fill and the paths over every byte.

`test/support/scripted_provider/` is the scripted model these suites run against. It
sits at the `HttpTransport` seam, answers each request with the next scripted step in
the request's dialect (Anthropic Messages, OpenAI Responses, chat completions), records
every request and reads it back into one view per dialect, with prefix and pairing
checks. Running out of script fails the request. The same JSON script drives the
reference loop through `scripted_provider.py`, so one script can run both arms of a
parity check offline. `test/test_scripted_provider` proves the old engine's parsers read
its answers; `test/test_plain_seams` pins the stubs and the hooks registry.

### What a request shows: the stub rule

`orch_tx_rules.cpp` (`rules.h`) holds the rules that decide what the model is shown. Each is
a pure function of stored facts (no clock, no file, no global state), so a restart renders
the same request, and none of them drops anything without a line that names it.

- **Stub texts** are computed once when a result is captured and stored on its `r` line
  (`stubText`). Internal results: `[stub <tool> r<q> <bytes>B <lines>L <HH:MM>] (removed from this
  history after you read it in full and replied; view id=r<q> shows it again)`, with
  `path=` and `sha8=` for file tools, and no preview of the result (lane E2-FIX9: a head read the first
  200 B as all the tool had returned); with no storage card the first 200 B stay, since nothing else
  of the result is kept. Outside results (web,
  fetch, connectors): `[stub removed from this history after you read it in full and replied:
  <tool>(<args, 120 B>) r<q> outside content; view id=r<q> shows it again]`, built from the call
  only, so outside content cannot ride into later turns through a stub. The facts come first and
  there is no byte count (lane E2-BFIX3: Haiku read "<n>B outside content, not shown" as a call that
  had returned nothing, and the count, the tool's whole output, as proof its quoted answer was made up). A connector's
  result whose end the device never held (an answer over 256 KB) says so instead of "in full": `... after you read it and
  replied: <tool>(<args>) r<q> outside content, <n>B of it not kept; view id=r<q> shows the kept part again]`. Every stub is one line of valid UTF-8 of at most 400 B.
  `longArgStub`, `photoStub` and `omissionLine` write the other three shapes; `stubTime`,
  `photoWhen` and `omissionDates` write their times, with the year in every date.
- **No default stubbing** (lane E2-VERB, owner rulings 81, 82 and 106): under the head's due
  mark a request replays every earlier call and result whole, as a simple agent loop does; the
  bulk payloads are read back from the bulk file at render time. The pointer moves only on the
  overflow path: compaction (its slice, then its tool fold, which lists the oldest closed turns'
  results and then their long call arguments in an `x` item, why `tools`) and the ladder (rung 1
  raises it for one request). At or below it only tier-2 bulk, outside results and long
  arguments render as stubs; receipts stay verbatim until compacted (`showResult`,
  `shownArgs`). Outside results still render as their stub once their own turn closes.
- **A stub says what is true and names its way back** (lane E2-FIX9, the words in `tx/result_text.h`
  and `tx/photo_text.h`): an internal result's stub ends `(shown in full earlier in this conversation; not
  attached to this request; view id=r<q> shows it again)` when view is bound, else a file read's
  `read_file path=<p> offset=<o> limit=<n> shows it again` (`wayBack`), a long argument's says
  `an argument sent earlier, not content`, and the write tools refuse a stub line as content
  (`looksLikeStub`).
- **Superseded reads** (`supersededBy`): a successful file write marks earlier reads of the
  same path stale; no other tool supersedes anything, whatever it stores. Each stale read is
  listed once, in the `sup` list of an `x` item (why `superseded`): a change point only, the
  stale read still renders whole (`stubList`).
- **Photos** (`visiblePhotos`, lane E2-FIX4): a photo the head was shown stays shown as pixels
  on every later request, as the rest of the conversation does, until compaction's pointer
  passes its turn or the caps push it out: the arrival turn's own (at most 4) first, then the
  earlier ones newest first while the count and the stored bytes stay within the head's caps
  (4 photos and 600,000 stored bytes on every head: measured on the bench, four 120 KB photos
  add about 2.4 s to a request and three of 200 KB about 3.3 s; every engine-2 head is inline
  today, no uploader is bound). The oldest falls out first. No clock, idle time or restart takes
  part. The device reads an earlier photo back from the card once per turn, in 32 KB slices of
  the card lock. Against the head's body cap a photo counts as the
  text its tokens would be (`kPhotoCapBytes`), never its base64. A photo out of view renders
  as `[photo p<ref> <date>: shown earlier in this conversation; not attached to this request]`
  (the words in `tx/photo_text.h`); only when the engine has bound `view` (`photoStub`'s
  `viewBound`) it adds `; view id=p<ref> shows it again`.
  Lane E2-PHO1 (v6.1.0, the owner: photos stay real images, the line is the fallback): a host that gives
  `ViewCapacity::earlierCount` (the device) gives the earlier photos their own budget beside the arrival
  turn's (`PhotoFacts::arrivalsApart`: an album never pushes an earlier photo out in its own turn, and no photo that
  left view comes back), newest message first, a message's photos in their order, with no reorder by last use. The
  budget by form: by provider file id on a direct Anthropic or OpenAI key, 20 photos (the count is the bound: a photo as
  Telegram sends it is about 640 window tokens, a large one up to 4,784 at Claude and 3,000 at OpenAI with detail high,
  so 20 are about 13,000 and at most 96,000 or 60,000), and while the cache is warm (its last request within
  the lifetime, on the same head) the photos in view at the last open stay, none leaving and none coming back, up to 30
  (`fileRefWarmCount`, `PhotoFacts::keep`): the set is trimmed to 20 at the next cold open, so a photo changes form
  only when nothing cached names it. Another head than the last turn's opens cold (lane E2-PHO2), so the first message
  after a change of provider has at most 20 photos with no copy: 600,000 B of them go as bytes and the rest are uploaded
  first ("Bytes or a copy" below), by the link model up to about a minute; inline (the photos re-sent with each request, so their upload time dominates)
  the oldest leave the budget the turn after an album (one cache write, the intended trade); (Mistral, a head whose
  uploads are not taken) the owner's setting `e2_photos_in_view` (2 to 6, default 6), 250,000 stored bytes a place (6: 1,500,000 B; never under
  the 4 photos and 600,000 B of before); a routed head also at most 980,000 B (so the router's 4,194,304 B always holds
  a whole album beside them and never sheds one); a floor head (its history at the marks of an 85,000 B body: a routed one, a few Mistral rows) keeps at most 4 earlier photos (fewer when the
  setting is lower) and at most
  `tx::kFloorPhotosMax` (10, 60,000 B of its cap: the album of ten it took before) with the album, so an album of nine
  leaves one earlier photo in view in its own turn. A request where no photo can go by
  id (a fall-back head, a route without file ids: `RenderInput::inlineOnly`), or one photo whose upload failed,
  holds the earlier photos to the inline budget without reading the rest. A blind head (Z.ai, custom) and a device
  with no card read the line. With an earlier budget the seen line's way back reads only facts that hold on the route
  (view bound, the copy readable, a format and size the row and the host's view bytes take, inside the route's real
  bytes): never the turn's placements or this request's room, so a line already sent keeps its bytes.
- **Does the model take photos** (`plain/photo_sight.h`, lane E2-FBK1): one answer, `plain::seesPhotos`, for the
  message's parts, a fall-back's target and the request's own row (`resolveRow`), direct and over the router: the
  provider's stored list where it says yes or no (over the router, where that says nothing, the router's own list: a row
  of it without `vision` says nothing), then the model's own row in the compiled table, then the name rule.
  A model with no row of its own keeps the careful limits of its provider's last row (4 images, JPEG or PNG; at OpenAI's
  own key no file ids, so its photos go as bytes and no copy is uploaded: `photoHomeOfHead`). Nothing is
  remembered of a model that refused photos: a refusal is the photo's and the turn's, as below. A main head that takes
  none reads each photo's line; when a backup that does takes its turn (the main one held at the start, or failed in the
  middle), the backup gets the photos in view as images (`Turn::unseen`), the earlier ones within the inline budget.
  A new photo that the model does not take as an image, past its row's photos a request or in a format the row does not
  name, comes with its description. The hosted daemon installs no lookup of the stored lists: there the compiled table and
  the name rule answer alone, so a model that only its provider's list says sees photos gets the descriptions.
- **A photo's description** (lane E2-SAY1): the turn the photo came with carries the whole reading (900 tokens at most;
  one message's readings together 24,000 bytes, a photo past them its first 270 bytes with a mark and how it is read
  again). A message is one stored line of 60,000 bytes at most, counted with its escapes: beside a very long text fewer
  readings are whole (`fitPhotoNotes`), so a message is not refused for its photos' readings. A photo the board had no
  room to attach has its reading in the message's text: those together 20,480 bytes, so up to five are whole and ten
  have 2,048 bytes each, with a mark; beside words of more than 16,384 bytes each has 2,048. A later turn's line
  has the first 270 bytes, says "(description cut)" where there is more, and names the photo's id: `view` gives a model
  without sight the whole reading again. A model that sees gets the photo itself, also where the result stands in the
  bulk file: a long reading, or one that came with a forwarded message.
- **What a tool says it did** (lane E2-SAY1): a search in files reads every file to its end within 20 seconds and names
  the ones it could not read ("not searched: docs/plan.pdf"); a picture is asked for in the size nearest to the one
  wanted, and its line names the size and the model used; a setting that is not taken carries the device's reason; a
  voice the speaking provider does not have is refused with the names it has; a light pattern says how long it holds.
- **Photos and a backup** (lane E2-FBK1): when a message brings photos, the backups that see them are asked before those
  that do not, each group in the owner's order (`FailoverAsk::photos`, at the start past a held head and inside a turn).
  Photos of an earlier message change nothing in it. When the answer came from a backup whose request did not carry
  every photo of the message, the device says so behind the answer, whatever the model wrote ("Heads-up: a backup
  answered without seeing your photo. ...", or how many of them it had); a member reads it without the word backup. Not
  for a photo that came with its description, because the owner's own pick takes none: a backup that takes none either
  reads the same description.
- **Nobody answers** (lane E2-FBK1, `plain/no_answer.h`): a turn asks the main service and at most three others
  (`kMaxFailovers`, a start past a held head counted), each once, and starts none once it has waited three minutes
  (`kServicesWaitMs`) for services that gave nothing. A backup that refuses the conversation for its size is passed over
  too. When none answered, one message says all of it: the line of the service asked last with its one step, then one
  sentence for each of the owner's other services with a key, in his order ("No other service answered. Anthropic is at
  the monthly limit you set. Mistral gave no answer in time. Cumulo Nimbus can't take a conversation this long."), then
  what the turn had done, from its stored calls, those before a restart too ("Already done: budget/week47.csv changed,
  notes/old.md deleted, a message sent."). By the class and
  status of each answer and the device's own state (`serviceStateOf`: limits, pauses, refusals), never by a message's
  words, and no service's own text is in it. A member's chat gets the neutral line and what was done. With
  "Switch providers mid-task if one fails" off, a service that nothing closes was not asked by his choice and is not
  named. The owner's message to a held service with no backup open gets its line every time, with the same sentences; any other chat gets
  its neutral line at most once per ten minutes (a refusal) or once a pause (a limit), as before. The status card of a
  held provider says "No other provider can answer right now." where none can (`DegradedFacts::otherAnswers`).
- **The switch for Mistral connector answers** (lane E2-FBK1): what the page posted holds at once, for the page's list and
  for the assistant's calls, those of a running turn too (`shareAsWished`, `applyFlags`; hosted `connectorSnapshot`), and it
  is asked once more when a call's answer arrives. The hosted daemon differs in the page's Check of one account: it waits
  behind a running turn, and until it runs the list does not say "checking", so the page stops reading and shows the result
  after the next reload. Refresh says it there too.
- **Photo refusals** (lane E2-PHO1, by status and behavior, never the message's words): a 400 or 422 on a request
  that carried photos sends the round once more with every photo it carried as its line, for this turn only and once
  a turn (the resend is a request like any, inside the turn's spend cap). Answered by the same head: the photos new
  to the head (this turn's own, never answered) stay refused in `head.json` (bounded) only when exactly one photo was
  new to it (several: this turn only, none kept); an answered resend whose photos
  were all earlier ones keeps nothing and forgets no file id (a lost id is a 404, below; a 400 says nothing of the
  copies): while such a photo stays in view each message pays one refused request and uploads nothing. Refused again, or answered by another head after a
  fall-over: nothing kept, and that head gets the photos as images again, with one such resend of its own (lane E2-FBK1).
  What a backup refuses is never kept, a single new photo neither: while it serves and the photo is in view, each
  message pays one refused request, and the chat's own head gets the photo as an image again (lane E2-FBK1).
  A refusal no status explains asks the account only after this check.
- **The photo rung** (`ClimbAsk::photoRung`, asked through the caller's ladder only when the request carries a
  photo): a provider's size refusal (a 413, a window marker) on a request with photos sends every photo it carried as
  its line ("over the model limit") before any history rung, once a turn for each head (a head that takes over after
  a fall-over gets its own), and the exchange's history climb stays for the next size refusal (photos first, history
  after). A size bound is proposed then and set only when that resend is answered by the same head with the history
  untouched (the photos were the cause): the photos' stored bytes halved, never under max(600,000 B, the newest
  earlier photo's bytes), bound the earlier photos on that head ("host/model") until a restart; a fall-over clears the
  proposal (`takeHead`), and a later answered request of that head whose photo bytes actually sent inline
  (`PlanPhotos::sentBytes`, the arriving album's included) pass the bound lifts it. A body over its cap with no history
  rung left sheds the oldest photo it carries, one at a time: a turn never fails because of its photos. A 404 on a
  request that named file ids forgets every id it named (by status alone) and is sent once more with fresh ids; a
  second 404 on that resend is the model's (marked unusable), as is a 404 on a request that named none, and one whose
  body has a typed code (OpenAI's `model_not_found`; a lost file has none there). Anthropic answers a gone model and a
  gone file alike, so a head that names ids is remembered (`imageparts::goneHead`): its next 404 is asked once more with
  the photos as their lines, nothing forgotten and nothing uploaded; an answer to that says the ids were the cause, and
  they are forgotten then; a head that takes over instead gets the photos (lane E2-PHO2).
- **The overflow ladder** (`nextRung`, one rung at a time): stub closed turns' bulk, oldest first and
  only as far as the body is over its cap (lane E2-FIX9, ruling 81; a later climb goes further), stub this
  turn's older bulk, omit the oldest whole turns as one named line (`omissionSpan` never
  reaches the newest 6 owner turns), then the size guard.

`test/test_tx_stub_rule` checks each rule over its class (every byte value, every write tool
and ledger shape, the photo table per head kind, every split of turns for the ladder).

### One exchange: the body writer, the cap and the retry policy

`plain_exchange.cpp` (`exchange.h`) sends one request of a turn and reads its answer;
`providers/plain_body.h` is the writer every plain wire renders its body with.

- **The body writer** (`body::BodyWriter`) writes JSON straight into the body string, with no
  JSON document in between. Every string is UTF-8-repaired, escaped strictly (no raw byte
  under 0x20) and held to 60,000 B of text: over it, system and owner text refuses the body
  (`Over::Refuse`, nothing is sent) and tool results, arguments and replayed prose are cut on
  a character boundary with a visible `[cut: kept K of N bytes]` note (`Over::Clip`). Stored
  JSON (schemas, call arguments, signed thinking) goes through `raw()`: read by a strict JSON
  grammar (one object or array, valid escapes, matched brackets), else refused.
  Photos are spliced into a string at send time (`splice()`), never copied into it.
- **The output cap** is main's load-aware cap (`output_caps.h`) for the real body inside the
  time the turn has left; the caller's `maxTokens` is never what is sent.
- **The budget**: a body over the head's cap is never sent; the caller's ladder climbs a rung
  (told the body's size and the cap, `ClimbAsk`) and the body is rendered again, or the exchange
  ends with nothing sent.
- **The check**: no body leaves with a string over 60,000 B or with invalid UTF-8.
- **Errors, by class**: no answer, 5xx and 429 send the same request again after 2 s, then
  8 s (at most two retries, each only when its wait and a request fit the turn's wall clock);
  a context refusal climbs the ladder to rung 3 and sends once more; a billing or key refusal
  parks the host; a cut answer is asked once more at the retry cap, then delivered with its
  status line, and none of its calls is dispatched (a retry with no more room than the cut
  request is not sent; one that already holds connector calls the provider ran is not asked again
  here, because the same request would not show them: "Endings" below); a 400 or 404 on a request that named a file is handed to the caller's
  `refusedRef`; engine 2 answers by status alone (`imageparts::forgetFileIdsOn404`: a 404 forgets every id
  the request named, no word of the answer read; a second 404 on the resend, every id fresh, marks the model) and the same state is rendered and sent once
  more, the photo uploaded again from the card; anything else is one plain line. Lane E2-PHO1: the transport's one clock covers the connect, the
  body and the answer, so a request carrying photo splices is given the read window plus their predicted upload on
  the device link (`photoUploadMs`, the pacing model of `request_budget.h`); the router's deadline header names the
  answer's part only. A custom host that speaks
  the Messages API takes its output cap from Anthropic's table (that API requires `max_tokens`). A routed head follows the router's
  refusal contract, and a routed 401 to 403 that names no reason never parks the router. A retry renders the same stored state, so it
  never runs a tool again.
- **Who may answer instead** (`pickFallback`, `qualifiedTargets`): a fallback host answers
  only a fresh attempt with no effect run and the head parked, and only a head the
  qualification table qualifies for the engine; ladder targets the table does not qualify
  are skipped.

`test/test_plain_exchange` injects every error class through the scripted provider with a
scripted clock.

### The plain loop

`plain_engine.cpp` (`engine.h`) is the engine-2 turn: the simplest agent loop, with
durability around it and nothing that reads, edits or appends to the model's text.

- **Turn open**: a call an earlier turn stored with no result (the turn stopped while it ran)
  gets an "outcome unknown" result first, so every request stays paired, and is never run
  again; then the owner message (u), the turn header (t) and the stub pointer's move (x), all
  stored before the first request. The binding's `TurnSetup` gives the registry, notes, head
  and wire once; the system text and the tools are composed once and kept for every round.
- **The loop**: render the stored transcript, post it (`runExchange`: retries, the cap and the
  ladder live there; rung 2 follows the open turn's rounds, rung 3 omits only the oldest turns
  the body needs to drop, sized by what each turn renders, and climbs again while still over; every omissible one only after a
  provider's size refusal), store what the model said (k, a, c) before anything runs. No call: that
  text is the reply. Each call: `beforeDispatch`, an intent item for an effect tool (the tool
  runs only when the intent is stored), one dispatch, the result stored (tier 1 inline, tier 2
  to the bulk file, its stub computed once) before the next request, `afterResult`.
- **Limits** (`plain/guards.h`, `plain_guards.cpp`; lanes RB-E1b and RB-X3): the only guards,
  scaled to the head from `TurnSetup::storedRounds` and `TurnSetup::cost` (the binding fills it
  with `guardCostFor(budget, rates)` at the profile in force, full by default). Guards stop
  runaways, never honest work (owner ruling 82 item 5, ruling 84 items 2 and 9).
  - Unattended turns (no person's message started them: a routine, an agent report, a notice)
    keep today's limits: 16 rounds (a stored orchLoopRnds of 8 or less reads as 16, 9 to 32 is
    honoured), the time guard at 240 s with the last round inside 420 s.
  - Attended turns (`personTrigger`: owner, console, resume): those 16 rounds and 240 s are soft,
    checked again every 16 rounds and every 240 s. At a soft check a turn that is progressing goes
    on (event `soft:rounds` or `soft:time`, and a `ProgressKind::SoftGuard` event through
    `EngineDeps::progress`, the status-line class); one that is not stops there. The hard guards
    are 64 rounds and the time guard at 1,020 s, so the last round ends inside 1,200 s.
  - Progressing (`GuardProgress`): since the last check at least one call that suppression did
    not answer and that did not fail with the same error text as the previous attempt of the same
    call (tool and arguments) in this turn, or text beside the calls the turn had not written
    before. A loop: three tool rounds in a row without such a call; it trips at once, on every
    turn.
  - Size: prompt tokens summed over the turn's rounds, cached ones included, at most max(4 x the
    head's aim, R x its request at the due mark; 24,000 tokens when the head does not say). Spend,
    priced per request from the head's rates (the one price lookup, `orch::priceFor` through
    `orch::priceOf`: the owner's and the router's prices and the signed price file's rows included
    (the order: docs/ota.md, "The price file"), the same figure the ledger
    charges; cache reads, 5-minute and 1-hour writes at the model's own prices, else its
    provider's stated share of the input price), at most max(0.50 USD, R warm requests plus one
    cold). A warm request reads 90% of the due mark from the cache; on the Anthropic wire a cold one
    writes the whole due mark at the write price of the lifetime its requests mark (`longCacheMarks`:
    1 hour on a person's chat whose owner chose 1 hour, else 5 minutes); on every other wire it is the
    due mark at the input price (no write premium). With a monthly ceiling set, the cap is
    the smaller of that and 5% of the ceiling, but never under 0.50 USD (so below a 10 USD
    ceiling the cap is 0.50 USD, more than 5%). R is 64 on an attended turn and 16 on an
    unattended one. The head's price is read again at every turn's start, so an owner price edit
    reaches the next turn's cap and the spend-rate breaker's cap without a restart. Compaction
    runs on the idle step, outside every turn, so the per-turn cap cannot see it: its requests
    count in the spend-rate breaker's hour (unattended spend) and in the monthly ceiling. A head with no rates is not priced: the spend guard measures nothing
    there (the e item's USD stays 0). An answer that reports no usage at all still counts, toward
    size and spend and in what the turn files (lane E2-UNA1): both ways at 3.5 bytes a token, with the event
    `usage:missing`. So does a request that went out and got no whole answer (no response, headers or body cut;
    `orch::sentWithoutAnswer`, a 2xx that does not parse): the exchange (`countIfLost`, plain_exchange.cpp) adds an
    estimate for each to its usage, which every reader takes from there: the guards, `pendingSpend`, the filed turn, a
    compaction's count. The estimate goes by `LastRequest`, what the conversation's last answered request was billed
    for (RAM, beside the chat's state): its cached part as cache reads inside `cacheLifeS`, the rest and what is new at
    the write or input price, 740 tokens of output or the last answer's. Without one (a restart, another model, a body
    more than an eighth smaller) the body's size decides. A counted request is itself the last one from then on where it marks
    its cache or the last answer showed one, so what it brought (a photo: 3,000 tokens) is new once and the next one reads it
    (a summary's request marks none: each counts whole). The heads a round moves to have a record of their own
    (`ChatState::lastRequest[1]`): a backup's answer leaves the own head's figures as they are. When an answer of the same exchange writes to the cache
    itself, an eighth of what a lost try was counted for or more, or the provider refuses the same request (a 4xx that is no
    key, credit or rate refusal), that try had written nothing: its tokens move to the reads
    (`lostWroteNothing`, lane E2-UNA2), so a cold conversation counts whole once. `ExchangeResult::lost` and
    `TurnOutcome::lost` carry the estimated prompt and output tokens apart, for the readers that count use and not money. An estimate never sets `maxRequestIn`, so it is not the size a compaction starts on. A turn
    that a restart cuts files nothing. Inside a hosted chat turn the ceiling counts the answered requests, and the lost
    ones when the turn is over.
  - Between turns, per chat (`orch::ChatBreaker`, lib/core `spend_guard.h`): a turn no person started
    (a wake-up, an owner's reminder, a sub-agent's report) does not start once such turns and the
    chat's compaction cost more than `spendRateCapMicro` in the rolling hour, or 20 of them started
    within ten minutes. The pause ends by itself when its own window is at half its limit or less
    (lane E2-FIX610); half, so as much must be used again before the next one. Meanwhile a wake-up is
    tried again every five minutes, a reminder goes out as its stored text and a report as the raw
    result after a minute; a person's message always runs, and an ordinary routine never asks (it
    runs isolated under its own limits). The chat's person is told once a pause, with the minutes
    left (`ChatBinding::tellPause`; the amount only in the owner's chat); the state is in RAM, so a
    restart or another chat's turn ends it, and within an hour of a line (its row's tag, `ev:pause-spend`
    or `ev:pause-turns`) a new binding does not tell a pause of the same kind again.
  - Checked at each round boundary in the order loop, rounds, time, spend, size, then the soft
    check. A trip is the honest stop: one `[device] limit reached (<slug>): no tool runs now; say
    what is done and what is left.` item (slugs rounds, time, spend, size, loop), one last round
    with tool choice none, its text delivered; on an attended turn the owner's line says why in
    plain words and how to go on, "Stopped partway (this is a big job). Reply "continue" for the
    rest." (rounds, time and size; "it kept repeating itself" for loop, "it reached its cost limit"
    for spend), also when the last round only called tools or failed (cause `limit:<slug>`). The next attended turn
    continues from the log: the stub pointer does not move past the turn before the stopped one,
    so its results stay whole. The last round takes no hold.
  - The time limit bounds every request and no call starts past it; the last round may run to the
    turn's hard wall. One exchange, its retries included, ends inside 450 s (`kExchangeMaxMs`): a
    hung read is a stall, not honest work (ruling 85 item 3).
- **Identical-call suppression** (`installSuppression`, HookSlot::Suppression): inside one turn,
  a call to a pure tool (by the class of the tool a `more` call reaches) with the same arguments
  as an earlier successful call is answered "not run again ..." instead of running, while that
  earlier result stays whole after this round's ladder step (a receipt always; a bulk result only
  while it is inside the newest two rounds) and no call that is not pure has been made since (a
  write, a poll, the clock: the world may have moved). Never across turns or attempts of a turn,
  never for a call whose arguments are relative to now (since, before, recent, hours, days, ...),
  never for a tool that is not pure, never from an error or outside result.
- **Deferred effects**: a tool asks for a restart, an install or a head switch by setting
  `ToolOutput::deferred` (and `deferredArg`); the loop never acts on it. It is reported in
  `TurnOutcome::deferred` when the call's result was stored on the card as a success (its bit set
  only once its argument is copied), and the binding runs
  them in `Deferred` order (head switch, install, restart) after `runTurn` returns, the reply
  delivered and the d and e items stored.
- **Endings**: a failed exchange ends the turn with its one plain line; a cut answer is
  delivered with the cut line and its calls are answered "not run". A cut answer that holds connector
  calls the provider ran is first stored as a round, and the same head goes on from their results with
  the retry's larger limit, once a turn (`goOn`, lane E2-MCT1). `beforeDeliver` may hold
  the reply once (one device item, one more round). Then the reply, the d item, `afterReply` (the
  truth check), the turn's one status line, `afterDeliver`, the superseded reads (x), the e item (cause, counts, tokens, per-exchange sizes, change
  points, prompt and manifest hashes) and head.json. A result pairs with the OLDEST open call of
  its id (the loop and every wire alike).
- **Through `more`**: every rule keyed on the tool (effect class and intent, outside content and
  taint, the recent-files rebuild, superseded reads) sees a `more` call as the tool it reaches with
  that tool's arguments; the stored c item keeps the model's own call, which the next request
  renders and the result pairs with. A router call that reaches nothing knowable reads as outside
  and as an effect.
- **Tier 1 at capture**: a string argument over 1,024 B is stored as its long-argument stub (the
  call runs with the whole argument; the whole arguments go to the bulk file), assistant text
  over 12,288 B is stored as a stub with the text in the bulk file while the delivered reply stays
  whole. Results pair with their calls by the call's q, never by id alone.
- **The holding seam**: `beforeDeliver` asks every handler, also on a held turn and on a cut answer;
  the loop takes a Hold at most once a turn and never on a cut, and sends a handler's status line
  when the turn has none of its own. A held reply whose extra round fails is delivered with the
  failure's line. No handler of the product registers there.
- **The truth seam** (lane E2-LAT2): `afterReply` runs once a turn, with the reply already at the
  person's and its d item stored, so a restart inside a slow check never sends the reply again. The
  line a handler gives (the failed-write receipt, the note on a flagged reply) takes its rank among
  the lines of the turn's end as if it had been asked first, and goes out in the one status message
  after the reply. A channel that refused the reply is not asked for it a second time.
- **Nothing to deliver**: an answer with no text and no call (empty content, a refusal) gets the
  exchange's plain line for a person; a routine's empty text stays its silence.
- **The day start** (RB-REC5) rides the turn: `TurnSetup::dayStartMin` from the host fills
  `TurnCtx::dayStartMin`, and a wire passes `in.turn->dayStartMin` to `tx::messageStamp` for
  every stamp.
- **Compaction** (RB-C2) shares the engine's head state, digests and restart omission
  (`head()`, `digests()`, `omittedThru()`); before each turn the engine takes its next q from the
  largest of its own, head.nextQ and the arena's last q + 1, so a digest stored between turns
  never collides with the turn's first item.
- **Storage**: every item goes through `TxLog::store`, with one exception: the gap note owed for an
  episode is first shown in RAM (stored like any item, not stored on the card); once storage is
  back, one more gap note goes to the card only (`TxLog::append`) so the stored transcript names
  the hole. That card item has no arena twin; its q is taken from the chat's q space, so the card
  holds a q RAM never had (RB-C2 and RB-X1 must not pair card and arena by q). An item the card
  refused stays in RAM; the model sees one device note at the next round boundary and the owner
  one storage line, once per episode. With no card the chat runs from RAM and no effect tool runs.
- **A full arena** (ruling 60): the loop never calls the summarizer to make room. At turn open
  (free bytes under the turn's reserve, min(32 KB, a half of the arena)) and between rounds (the
  arena refused a store) the oldest closed resident turn leaves RAM, with any late result of it;
  never an item of the open turn. Storage keeps it; one omission line names every dropped turn
  until a digest covers them; `omittedThru()` rises to the last dropped q, so the compaction
  driver (idle step only) folds them from storage.
- **What the owner gets** is decided in one place at the end of a turn: the reply, else a reply
  held before a failed or empty extra round, else one plain line (the limit line when the last
  allowed round only called tools, the provider's line for an empty answer). At most one status
  line, by precedence: a failed-write receipt is never replaced; then the device's own failure;
  then the turn's end (provider, cut, limit); then the storage line.
- **Exceptions**: a tool handler that throws (anything but a refused allocation) is an error result
  for that one call and the turn goes on; nothing wider is caught.
- **Memory**: a refused allocation anywhere in the turn is a designed state: the reply in hand
  (moved out of the exchange before anything is stored, never copied on its way out: delivery
  reads it by pointer) goes out with the memory line, which was built at boot and needs no
  allocation; nothing already sent is sent again (delivery records each part as it goes out and a
  retry starts after it); when the reply's own step is refused again, the memory line goes alone.
  Then the d item (tried once) and afterDeliver (once, whatever the d item did), the e item and
  head.json where storage allows; no refusal leaves `runTurn`. An item over the stored line's
  limit has its own true line (an owner message its own, and one with more parts or update ids
  than a line holds another, cause `too-many-parts`, reported in `TurnOutcome::end.cause` since no e
  item can be stored), a full arena with nothing left to drop the memory line. The e item is tried
  once, also on the refusal path. A drop bounded by a dangling call keeps that call's whole turn. The d item
  and afterDeliver run before the superseded-read scan. Proof: an allocator hook refuses
  allocation k and every one after it, and every allocation of S bytes or more, over five turn
  shapes (`test_a_refused_allocation_from_any_point_on_still_reaches_the_owner`). The turn's state lives on the heap; `runTurn`'s own frame is 240 B on the device
  compiler. A refused allocation ends the turn with a status, never an abort.
- **A request the device's own memory failed** (lane E2-M1): the transport marks it `HttpResponse::localMemory` by
  behaviour, never by its error text (`nimbus/request_memory.h`): a failed allocation of the requesting task or of the
  network stack's tasks during the request (counted by the allocation hook while the request is open), or internal
  free under the turn floor (12,000 B) both when it started and when it returned. Each such request logs `e2: req
  failed: memory= af= tied= free=`. It counts for a request with no answer, or one whose answer could not be read;
  the request's own refused state (the exchange's, its planner's, the render's, the parse's) counts by its status
  code, the planner's by a count of the exchange task's refused working allocations past the count when the exchange
  began, on the first request and on every resend (known and accepted: any refused working allocation by the exchange's
  task while the exchange is open, the nested summary request and the climb's own work included, followed by an
  unrelated size refusal of a render or plan, reads as memory). The exchange sends it again once, to the same host, only when internal free is back at that floor after the
  first 2 s wait (that resend's read capped at 30 s), never after a read that hung for its whole window, and never
  moves it to another head; otherwise the turn ends with the memory line and cause `memory` (after effects that
  landed, the line names them in the same message; a held reply that goes out is the answer, with no line). A summary
  request that failed so keeps its rung and its failure count; a parked head's re-check that failed so gives its
  probe back. The limit: the memory line is sent once, as any status line. On Telegram, when the device is so short
  of memory that even that one-line send fails, the owner gets no line for that turn; the web chat's history and the
  turn row show the memory end, and a message sent again is answered once memory is back. Proof: the `test_e2m1_*`
  cases of `test_plain_chat_binding`, `test_plain_conformance`, `test_plain_compact`, `test_unattended` and
  `test_request_memory`. A turn's chat row (`ev:turnend`) reads `ok` only when the turn delivered its answer (cause
  `reply`, `cut`, or a guard's last round that delivered one).

`test/test_plain_conformance/engine_tests.h` drives scripted turns on each dialect's stand-in
wire (`test/support/tx_battery/stub_wire.h`, replaced by the real wire as each lands).

### Delivery, the turn-end item and the dossier by reference

`plain_deliver.cpp` (`plain/deliver.h`, lane RB-E3) is the seam between the loop and a chat.

- **Delivery** (`deliverTurn`): the reply goes out as `nimbus::orch::telegramParts` makes it (the
  markup sanitiser, then the split at 4,000 B, at most 8 parts): the function the device's Telegram
  send and nimbusd call, so the host suites see the device's bytes. Each part is one
  `Channel::send`, in order; nothing is added to or removed from the model's text. A reply with no
  `<` that fits one part goes out as the engine's own string, with no copy, so a refused allocation
  never costs a short reply. Progress is recorded as each part goes out and a retry starts after
  `fromPart`. A part the channel refuses ends the reply there. A binding sends each part with
  `telegramPart` (HTML, plain resend), never through `telegramParts` again.
- **An answer Telegram cannot be reached for** (lane E2-FBK1, `sendTgAnswerPart`, on the device): a part that did not
  get out after its close tries waits in the reply queue, the later parts and the status line behind it, then the next
  message's answer in the same chat; they go out once, in order, when Telegram can be reached, and a sub-agent's results
  to that chat after them. Another chat's answer does not wait for them. A
  post whose answer was lost counts, so a part goes out twice at most. Not for a text Telegram refused, nor for a
  report turn (there the results follow by themselves). The queue holds 16 parts in RAM, and four of the places are kept
  for sub-agents' results and notices: while fewer than four are free, the oldest part that waits is given up after six
  more tries, so past twelve waiting parts a long outage loses the oldest first. A restart answers no message twice but
  loses what still waited. The conversation keeps every answer.
- **The status-line class**: after the reply, at most one harness-written message, as its own
  message, and only under a name of `kAllStatusLines` (the closed list of PRD section 8 item 9); a
  line under any other name is never sent (`test_delivery_bytes` sweeps the whole table).
- **The e item** (`turnEndItem`): the turn's facts, bounded so the line always encodes (an e item
  that cannot be stored leaves its turn open): lists capped at 256 entries with `events:cut` and
  `exchanges:cut` naming the cut, the oldest references, then the oldest exchanges, shed first when
  the line would pass 60,000 B. An omission line repeated by later exchanges is kept once.
- **The dossier by reference**: the e item keeps each request as a reference, not a copy: the
  turn's prompt and manifest hashes and, per exchange, the item range it rendered (every item the
  engine held, oldest to newest, with their count), the stub pointer, the ladder's state and
  omission line, the output cap, tool choice none, the effort and an fnv1a-32 of the path, body and
  spliced bytes (never a header). `rebuildRequest` copies exactly that range, line for line, from
  any arena that holds it (the live one, or one filled from the card), renders it through the same
  wire and checks the hash: the result is the request as sent, byte for byte. It refuses
  (NotFound) when the system text or tools no longer hash to the stored ones or the items miss any
  of the range, and (Torn) when the render differs; it never renders less (owner ruling 81). A full
  arena with nothing closed left to drop sheds the references (`shedReference`, event
  `dossier:shed`) before it would refuse the e item: they never cost a resident turn.
- **Progress on a long turn** (owner ruling 82 item 6; `ProgressReporter`, `installProgress`): a
  turn a person started that runs long says it is still working, in plain words with no tool name
  and no step count ("Still working on it...", from two minutes on "Still working on it (3 min so
  far)..."; a soft guard and the summary each say so in words; the owner's copy
  pass of 15 Dec 2026, lane E2-COPYA). The first line goes out after 20 s with no visible update;
  where the channel can edit, the same message is edited at most every 10 s when its words change
  and reads "Done." when a reply went out, "Stopped." when none did (the time and the steps go to the log); where it cannot, one
  line a turn (lane E2-PAR1, as the released engine). Today only Telegram shows the line, as one new message (a
  reply to the person's message) that is never edited: no "Done." or "Stopped." on any channel yet; the web, serial
  and voice chats show none. A send that reached Telegram is the turn's one line, even when Telegram refused it or
  its answer was lost; a send Telegram did not take (it never left the device, or Telegram answered 429) gets one more
  try, no sooner than 10 s, and a turn tries at most twice. The engine numbering the turn (0 when the binding opens
  it, then the engine's number, which it sets once when it opens the turn) never reopens the line, and the same number
  again keeps it (lane E2-PROG1). A turn no person started (a wake-up, a reminder, a sub-agent's report)
  shows no line and no typing: the binding holds the reporter quiet and tells the device's hook
  (`ProgressEvent::person`), which still acknowledges a message that arrives meanwhile. Progress lines are their own class: they go through the binding's `ProgressDeps`, never
  through `deliverTurn`, are never stored as transcript items, never count as the answer or as
  the one status line after a turn, and never shorten a turn's work. `installProgress` ticks on
  each tool result and closes after delivery; the engine reports the provider wait before each
  request and a soft guard a progressing turn passed through `EngineDeps::progress`; a soft guard
  is shown at once where the line is edited in place.

### The truth check on engine 2 (lane RB-G1)

`installTruth(hooks, TruthDeps)` (plain/truth.h, plain_truth.cpp) binds lib/core's truth check
(RB-G0: the measured probe, the facts item, the receipt line, the modes and their counters) to three
seams. Nothing it does reads the reply for words, rewrites a stored item or adds one of its own.

- **Inputs from the transcript**: at `afterReply` (HookSlot::Truth) this turn's effects and the
  chat's recent receipts are read from the arena: each c item of an effect tool (`eff`) paired with
  the r item that answers it in its turn (by id, else in order; a `more` call is named by its
  target). Recent receipts are the successful ones of earlier turns, the newest 50, cleaned to the
  ring's 160 B; the binding keeps them across turns, so a receipt compaction takes out of the arena
  stays. They count as the chat's whole record (the probe may run) only with 50 of them, when the
  arena reaches the chat's first item, or when `TruthDeps::older` (`recentFromLog` over the card's
  segments) says so; otherwise the turn is receipt-only.
- **Mode**: `startMode(provider slug, model, e2)` and the head's stored state
  (`truth_state.json` through `TruthDeps::state` and `save`); a tainted turn is receipt-only;
  `TruthDeps::mode` caps it (Off registers nothing).
- **The reply never waits for its check** (E2-Z30, lane E2-LAT2): the reply goes out as written,
  then the probe is asked (up to 8 s; most take one to two). Nothing is held and no round is added.
  What the check finds is the turn's status line, a message of its own after the reply: the
  failed-write receipt, or the one true line of a flagged reply ("Heads-up: nothing was saved this
  turn. ..."). `ChatBindingDeps::replied` is called just before the probe goes out (or with the
  turn's last delivery when none does): the device writes the reply's history row there and hands
  the reply to the web page that waits for it (`WebChatBook::answered`), while the turn goes on.
  The check's line, the turn's summary row and anything else that turn still delivers reach the page
  from the history, once the turn ended.
- **A failure is told once** (lane E2-SML4). A start of a sub-agent that the job engine refuses has the device's own line
  in the chat, so no failed-write receipt repeats it (`ToolOutput::told`, `receiptLine`), also when the check cannot ask
  because that very refusal paused the provider. Under a reply that claims the start, the receipt still comes.
- **Shadow runs from the idle step**: a shadow turn is delivered as it is and queued;
  `idleStep` (HookSlot::ShadowProbe) probes it once and writes counters only.
- **A probe request is not conversation**: it goes through `TruthDeps::probe`, never the engine's
  transport; `DeliverDecision::probes` adds up in the e item's `probeRequests`, never in the head
  requests, the turn's tokens or the marks compaction reads.
- **Parity columns**: `tests/evals/refloop/graders/false_claim.py` and `device_lines.py` report
  false-claim, interim-stop, held-turn and device-line rates per head and arm, status lines and
  probe requests in their own columns (a request whose system text is the probe prompt, whatever
  model answers it).

### Crash resume: intents, one resume, stored-not-sent replies

`plain_resume.cpp` (`plain/resume.h`, lane RB-X1) registers in the `bootResume` seam
(`HookSlot::Resume`); the rules it reads are portable (`nimbus/orch/intents.h`,
`lib/core/src/orch_intents.cpp`). The loop's own rule makes them possible: an effect call runs
only once its intent item (i) is stored after its call (c), and every result is stored before
the next request leaves. At boot, after the engine filled the arena from the card:

1. **Every call with no stored result is answered, and never run again.** Its intent is stored:
   "outcome unknown" (it may have taken effect). No intent (an effect that never started, or a
   pure or read call): "no result: the device restarted before this call finished; it changed
   nothing" (`texts::tool_results::kRestartedBeforeRun`). The model reads which and decides.
2. **The newest turn gets one action** (`intents::bootAction`):

| What is stored for the newest turn | Action |
|---|---|
| its e item | nothing |
| its d item, no e item | close it: the e item only (cause `resume:closed`) |
| the final answer (a, fin), no d item, an attempt left | send it with no model call, then d and e (cause and event `resume:sent-stored`); any turn, a routine's included. A blank answer sends the words written beside its calls |
| no final answer, a turn no person started (a routine, an agent report, a notice) | close it, never resumed; an agent report then runs once more as a new turn, and cut again its results go out as they are |
| no final answer, a person's turn | one automatic resume: trigger `resume`, the same turn number, attempt + 1, through the engine's own `runTurn` (tainted when the turn already read outside content; its own items are never dropped to make room) |
| no attempt left, or the stored answer is only its stub, or it is blank with no words beside its calls | a person's turn: the plain crash notice (`nimbus::orch::crashNotice`) as the one status line, then the e item (cause `resume:notice`); any other: close it |

An attempt is left while fewer than one was made, or when exactly one was made and the stored
answer is that resume's own: at most one resume and one boot send per turn, then the notice.

- **The counter is written ahead**: before a resume or a send the attempt goes to head.json
  (`open_turn`, `attempts`), so a cut inside the resume itself is counted and the next boot
  sends the notice. When head.json cannot be written the boot sends the notice: never a resume
  it cannot count. A boot send the channel refused (nothing reached the owner) gives its attempt
  back and leaves the turn open; so does a refused notice: a later boot tries again. The RTC
  record is not used (a power cut empties it) and its layout is unchanged.
- **Little room**: with under 4 KB free in the arena after the fill, the boot stores no result in
  it (the engine's own turn open answers the open calls, dropping and naming closed turns as it
  does) and its d and e items go to the card only.
- **Twice, named**: the boot cannot tell a cut just before the send from one just after it when
  the d item did not reach the card. A reply that went out just before such a cut goes out again;
  the e item's event `resume:sent-stored` names every boot send.
- **Everything stored is carried** (owner ruling 81): the resumed turn renders the whole arena,
  so its first request carries every item stored before the cut (`test_tx_crash` asserts it at
  every append of the turn, clean and torn).
- **Deferred effects** (restart, install, head switch) run only after a turn's reply is sent and
  its e item stored, so a restart they cause is never resumed, and the boot never runs a deferred
  effect of a turn it closes. A resumed turn's own deferred effects come back in
  `ResumeReport::outcome.deferred` (`ResumeDeps::done`), which the binding runs after boot.
- The items the boot stores take their q above head.json's next q, the arena and the log (a
  card-only gap note keeps its q), and the engine counts a turn the boot closed as the last
  closed turn at its next open.

### What another chat is told of the owner's accounts

A key, a credit, a limit and a service's own refusal are the owner's to know. In any other chat (a member, a group, a
second admin) such a text is replaced once, where it enters the chat and before it is stored, so the person, the
assistant, a receipt and every later turn hold the neutral words only (lane E2-SML2):

- **A tool's answer:** `ChatBinding::forOthers`. The tool marks the text (`ToolResult::failAccount`, `okAccount`) and may
  bring the words for others; without them a failure reads "tool unavailable: <tool>". `system.health` leaves out its
  Providers row, a search in memories the reason for the keyword match, a voice note or a web search the service's
  refusal (a text over the limit or a busy network is said in every chat).
- **A helper:** `JobEngine::accountWhy`. The reason reads "unknown error"; beside it, for the assistant alone, that it is
  not to be started again unasked. That is what a refused start reads unless its place says that everybody may know
  (`Refusal::Anyone`: no task, a full queue, the run's caps, the owner's connector). That it may have run is said in
  every chat. A result never has the provider's words about an error: "its provider had an error during this run".
- **A photo's "not read" note:** `vision::notReadWords`, by the typed cause.
- **A status line:** the neutral line (`plain::accountWords`) or the member's sentence, always `(ref A08)`.

Each replacement writes one device log line with the chat and the true cause (`account: not said in chat ...`). What a
role opens stays as the role has it: a second admin reads the state of the accounts in `/usage`, `/budget`,
`device.status`, `device.log`, `memory.edit` and the connector tools, in his own chat too.
`tools/release_gate/check_account_words.py` fails a new place that builds a text from these words without the mark, and a
file that has fewer marks than it had.

### Routines on engine 2: isolated runs and held delivery

`plain_unattended.cpp` (`plain/unattended.h`, lane RB-U1a) runs a routine fire on its own engine and
its own transcript, `routine-<id>` (a chat key holds `[a-z0-9_-]` only, so not `routine:<id>`).

- **Zero bytes of the owner's chat.** The fire's engine has its own log and arena, no recent-files
  list, no digests and no recall. Its request is the system core, the person's notes, its last
  outputs (its state, at most three in 2 KB: `nextRoutineState`, the file the schedule lane binds)
  and its instruction under the fire's message stamp. Each fire starts from that state alone:
  before boot its log's `thru` moves to its last item, so earlier fires stay on the card and out
  of the request.
- **Only its own tools.** The names its definition lists (default `web_search`, `read_file`,
  `send`) cut by RB-Q2a's policy row for a routine (`unattendedMayList`): `send` is never offered
  (its reply is what reaches the owner), `web_search` only with the owner's `/loop grants on`, a
  write tool only when the definition lists paths. The request's registry is the device's with
  every other tool removed; every call is checked again with its arguments in `HookSlot::Policy`
  (`unattendedRefusal`): a write reaches only a listed path, a call to any other name is refused
  and never runs, and nothing schedules after outside content.
- **Its own limits** (`TurnSetup::ceiling`, `routineCeiling`): the owner's round setting (default 8)
  and loop deadline (default 600 s) as on the released engine, never under 6 rounds and 180 s; the
  tool rounds run to the deadline, as on the released engine, and the last round, with no tools, may
  run at most 90 s past it (PRD section 6's gap between its 90 s guard and its 180 s wall); 0.25 USD a fire as a runaway stop (ruling 84 item 9; lane
  E2-PAR1). A fire that reaches one ends honestly: one last round with
  no tools, and what reaches the owner carries "Stopped partway (<limit>)." after the routine's text
  (alone when the text is empty), never silence. The owner's own limits (the daily cap, the monthly
  one, a provider's) are read before each further request of the fire too (`RoutineDeps::paidHeld`):
  one it crossed stops it there with no last round, and the owner reads one line that names the
  routine and the reason (`FireReport::ownerLine`), whatever chat the routine writes to. That line
  speaks for the run alone when the routine's own stop fell on the same request. The run is not taken
  up again; its fire and tokens count, and its record says skipped (`FireOutcome::cut`). So does the record of a run whose provider never
  answered (lane E2-UNA2): it is no failure of the routine. A routine's tokens are those of its answered requests; the lost
  ones are filed as money. The hosted
  daemon does the same at its monthly ceiling.
- **Held delivery.** The fire's reply is stored first in the outbox (`HeldStore`, the binding's
  file), then sent to the owner's chat and appended **whole** to his transcript as one device note,
  `[routine <name> 2026-11-17 Tue 06:00] <text>` (`appendOwnerNote`; owner ruling 81: isolation
  bounds what the routine sees, never what the owner's later requests carry). In quiet hours
  (22:00 to the owner's end, default 09:00) the note is held with an expiry (12 h, or the
  routine's own) and sent as stored by the owner engine's idle step (`HookSlot::Routines`) when
  they end; it is dropped unsent when it expired or the same text was already delivered, and a
  note marked sent before a cut is only appended, never sent again. No second model turn.
  An empty reply with no limit reached is silence.
- **Device notices (lane E2-NTC1).** Every message the device itself sends a person (a
  `sayInstead` line, the spend, budget and daily warnings, the update notice, a status line, a
  crash, battery, download, rules or billing notice) goes through one route
  (`src/agent/device_notice.h`: `notice::toOwner`, `toChat`, `record`, `recordRow`; one owner
  resolver, `notice::ownerChat`). It is sent as before, then recorded in the chat it went to: a
  day-stream row tagged `ev:ntc`, its exact time (`at:<epoch>`) and `e2` (so the import never adds
  it as an assistant item), and a `NoteClass::Notice` note `[device sent 2026-11-17 Tue 06:00]
  <exact words>` (`plain/notices.h`), appended at the end of the transcript (`appendNote`, never a
  byte before it rewritten). A chat that is resident and idle takes it at once; any other chat
  (another chat holds the one binding, a restart came first) replays the notice rows it still owes
  at its next turn, once (`ChatMessage::owed`: the turn reloads a stored conversation that could not
  be loaded first, then appends them before the message; while it still cannot, they ride that turn
  as its notes); a `/clear` row ends what a later conversation takes. A row is delivered only once
  its note is stored: the log keeps a set of delivered rows (`head.json` `n_rows`, the newest 64,
  folded at open as a union with the notice lines after `head.json`, never a highest mark; a rollback
  to v6.0.1 rewrites `head.json` without it, so after upgrading again within the 7-day replay window
  a notice whose note a digest folded away can be added once more), so a row
  whose note the card refused stays owed; a note held in RAM or given up is shown this boot, never
  added twice, and owed again after a restart. A status line, an owner line, the park's line and
  the compaction's answer are recorded where they went out (`ChatBinding::sendDevice`,
  `deliverRecorded`): a line that did not go out is not recorded. A notice's row is no
  one's words: a sub-agent's brief skips it and the import reads it as neither the person's nor
  the assistant's (`dayRowOf`). Every line that went out is recorded, repeats included; a chat
  that cannot converse records nothing. The update notices quote the release
  manifest's notes unfenced: the manifest is signed by the project's own key, the same trust as the
  firmware that shows it. Words from outside the device are fenced
  (`fenceOutsideContent`), so the note counts as outside content (`itemOutside`) and taints the
  first turn that carries it. A line goes into the conversation as it
  went, less a sentence that quotes the service's own words (lane E2-FIX610: the fact is set where
  the words are put in, and the line without them is built beside it: `DeliverInput::statusKept`,
  `MessageGate::kept`), so a failure is the device's own words and the person's next message ("use
  OpenAI instead") is not read as after outside content. Nor is a line of the job engine: a start that was
  refused, a stop, a job that was lost (lane E2-UNA2). It says of each line whose words it holds
  (`JobEngine::deliversOutside`), and only a sub-agent's findings or a provider's own reason in a failure are
  fenced, and screened as a reply is (the owner's output rules, the outbound screen of a guest's chat). A failed write's receipt that quotes a result
  from outside stays fenced (`statusOutside`, from the result's own mark: only when its bulk file
  took nothing, else the receipt holds its stub). A notice raised on another task is copied into fixed PSRAM slots
  under a spinlock (`StagedNotices`) and sent and recorded on tg_poll. The progress line is never
  recorded. `tools/release_gate/check_notice_route.py` fails a send site in `src/` or `lib/` that
  skips the route without a `// notice-route: <reason>` marker, member calls of `deliver` and
  `sendPart` included.

### The schedule tool and loops2.json (lane RB-U1b)

`orch_schedule_tool.cpp` (`nimbus/orch/schedule_tool.h`) is engine 2's `schedule` tool: `op`
create, update, delete or list; `kind` reminder or routine; `id`, `when` ("YYYY-MM-DD HH:MM",
local), `text`, `every` ("daily 07:00", "weekly mon,thu 18:30", "every 30 min", "every 2 h"). The
device binds it in `src/agent/schedule_device.cpp`, nimbusd in `hosted_loops.h`
(`attachSchedule`, `scheduleDispatch`).

- **Storage.** Every entry is a record of `/data/loops.json`, written and read by v5.1.1's own
  codec (`dumpLoops`, `loadLoops`; `orch_loops.cpp` is not touched), so engine 1 lists and fires
  what engine 2 made. What engine 1 does not know lives in `/data/loops2.json`, keyed by loop id:
  `{"v":1,"loops":[{"id","kind","tools","paths","holdS","outsideAt","outside"}]}`. An id with no entry is an
  old record: a one-time record the owner made (`/remind`) is a reminder, every other record a
  routine with the default tools and no paths. A create or update writes loops2.json first, a
  delete loops.json first; an entry whose record is gone is ignored and dropped by the next write.
- **Nothing is cut.** A text over 2,048 B is refused with the limit named (owner ruling 81); the
  name is a label made from the text's first words (24 B).
- **Who may do what.** A person's own turn may do all four. A turn no person started (and a call
  with no turn bound yet) may list and set a reminder, nothing else; a tainted turn's change never
  reaches the tool (the rails keep it). A routine the assistant creates or changes waits for the
  owner's approval; a reminder is approved at once unless "Wake-ups: ask me first" is on. On
  engine 2 reminders count against the eight entries, not against engine 1's four armed wakeups.
- **A reminder's fire makes no model call.** Its stored text goes to the owner byte for byte
  through the routine delivery (`deliverHeld`), never held for quiet hours, and his transcript
  gets the routine note; where that chat cannot start, what went is kept as a device notice with the same
  mark (`bareOwnerSink`). A reminder keeps its wall-clock time across a restart and the clock sync.
- **Shown once in the chat's history (lane E2-SML2).** A routine's note, a note held for quiet hours, a
  reminder sent as text and a stop line are also kept as one history row of their chat (`OwnerSink::shown`,
  tag `fire:<note id>`): the web page draws history rows only, so without it nobody saw them there. The row is
  written after the send and before the append, and again only if a restart came before it (found by its
  id). In a chat whose replies the outbound screen judges, a note finished in a later pass gets no row: whether the
  screen let it through is no longer known, and a row never says that a withheld text was delivered. The assistant never reads it: his transcript has the routine note, and the row is no notice, is not
  imported and is left out of a sub-agent's brief.
- **The answer to create and update says when it really comes (lane E2-SAY1, ruling 695).** `schedule::Host::rules`
  gives the host's facts: the end of quiet hours, whether a wake-up waits for it (the device; on hosted it runs at its own
  time), the owner's switch, the runs a day and the standing rules. The answer then adds, only where it holds: the moment a
  routine's note arrives when its time lies in quiet hours, how long the runs of a day last at that interval, the standing
  rule that stops it and on which days, and what the entry cannot use today (read from the row of the unattended policy,
  never a list of its own).
- **A reminder is the person's own words (ruling 695 c).** No standing rule stops it, it runs when the runs or tokens of
  the day are used up, and it counts toward neither (`schedule::DueReminders`, `reminderDecision`, `claimDue`). A routine
  or wake-up that a standing rule holds is tried again within the hour while its day lasts, else at its next slot; `list`
  marks it as last held. The rule is asked about the day of its slot as well as
  the day it is (`ruleHolds`), so a slot that nobody checked before midnight never runs on the next day. The person is told
  once per hold, and only where the rules leave it no day of the week
  (`holdByRule`), with the command that removes the rule (`heldByRuleLine`). A rule's own topic is judged without the short
  function words ("the", "and", "out"), which most routines hold (`ruleVetoWords`).
- **A rule's copy in the notes** (`rule-p<id>`) is changed by the import alone (`Notebook::addRule`, `dropRule`): the note
  tool refuses every key of that form and says that `/prefs` and the page change a rule. A rule that is gone takes its copy
  along, edited or not. A note of that key that is no copy gives its place to the rule; one with neither a rule nor a record
  gets an ordinary key (`note-p<id>`). Words that went and were not the rule's are told to the owner whole, once
  (`rulesImportLine`), as is a rule that made room among the pinned notes or found none; on a hosted instance the line has a
  row in the history, on the device it waits until it could be sent.
- **A new time zone** moves the daily and weekly entries only (`movesWithTimeZone`, the device and hosted): an entry set
  for one moment keeps it.
- **A routine's fire** runs through `runRoutine` with its definition from both files and its state
  at `/mem/routines/<id>.state` (temp and rename; a cut leaves the old file or a whole temp). A fire
  that read outside content marks its output in `outsideAt`, and the next fire opens tainted while
  that output is in the state. With no card a routine is skipped (`lastErr` "no card").
- **Where it fires (lane E2-SCHED).** On an engine-2 device `pollJobs` runs the loops tick
  (`loops::checkDue`), and its fire hook (`injectScheduledTurn`) boots the chat the entry delivers to
  and builds the fire with `plain::fireBindingFor` (`nimbus/harness/plain/schedule_binding.h`): the
  chat binding's channel and transcript, a routine on the small model (`store::subModel`) with the
  binding's registry, cost and ceiling, its outbox `/mem/routines/held-<chat>.json` (a quiet-hours
  note goes when they end) and its state beside it. A routine waits while the monthly limit holds; a
  reminder still goes. Engine 1's nightly upkeep record runs nothing on engine 2. On nimbusd with
  `NIMBUSD_ENGINE=2`, `Engine2Host` attaches the tool to the owner chat and the routines tick fires
  through `Engine2Host::fire` (state and outbox in `<data>/mem/routines/`).
- **Old records.** A routine engine 1 wrote has no loops2.json entry and fires as a routine with the
  default tools (web_search, read_file; `send` is not registered on engine 2), nothing else: none of
  engine 1's connectors (calendar, mail), sub-agents, memory or file writes. Firing it rewrites
  nothing; loops.json changes only by the tick's own counters, which engine 1 reads.
- **Files on their way out (lane E2-SAY1).** In a turn `telegram::sendMediaSd` uploads the file inside the call, on the
  device as on hosted, and Telegram's answer is the result (`nimbus/net/media_out.h` mediaTaken): taken, refused, not
  reached, or not confirmed. What the turn does next, such as a delete or a restart, finds the file in the chat. A failure
  in the call is told to the assistant alone. A file from another task, or one asked for while the card is held, waits in
  a queue of 8 in PSRAM (filled whole or refused); the turn task sends what waits, oldest first, before a file or a reply
  and once a poll cycle, and one that fails there gets a line in the chat. `send` with kind file uses `sendDocument`, kind
  photo `sendPhoto`. A caption over Telegram's 1,024 characters is cut at a word (`cutCaption`), its rest follows as text
  behind a file that was taken, and the result says so, or how much of it did not go.
- **A download that ends unsaved is told** (`fetchFailedLine`, by the class of its reason alone), as a saved one is.
- **Commands.** `/loops` and `/loop approve|deny|off|on|delete|grants` act on the same table as on
  engine 1 (`/loop approve <id>` is how a routine the assistant made gets approved on engine 2;
  `/loop delete` also removes its state file). `/remind <when> <what>` makes the reminder through
  `schedule::call` as the owner's (`CallCtx::owner`: created by the owner, approved).

### The Anthropic wire: what a request carries

`providers/plain_wire_anthropic.cpp` renders one Messages API request from the stored
transcript (lane RB-W1a) and reads the answer (lane RB-W1b); `wireFor` hands the engine the
complete wire. Render is a
pure function of `RenderInput`: the same items and facts give the same bytes every time and
after a restart.

- **Envelope**: `model`, `max_tokens` (required: a render with no output cap is refused),
  `output_config.effort` when the head sets one, the three system blocks as given (an empty
  block is left out), the tools exactly as given, `tool_choice` auto, or none on the guard's
  last round. Headers: `x-api-key` (a routed head sends a bearer token instead), the API
  version, and the Files beta only when a photo goes by file id. No key rides a cleartext
  socket.
- **Messages** come from the items after the newest digest's `thru`, in stored order. An
  owner message opens its own user message: its stamped text, then each photo, as pixels
  when the open turn's `t` item lists it as visible, else its stub line. Assistant text,
  calls and the open turn's signed thinking go in the assistant message; results and device
  notes in the user message after it. Closed turns' thinking, whitespace-only text and the
  bookkeeping items (`t i x s d e`) are not sent. A block joins the message before it only
  in the same role and turn, so a later item never rewrites a message already sent.
- **Pairing, whatever was stored**: a call is sent only with its one result and a result
  only after its call; dangling calls, orphan or second results and repeated ids are left
  out; the results of a round open the next user message, and anything stored between a
  call and its result waits until they are sent. Arguments that are not one JSON object (a
  cut call) are sent as `{}`. An id the API cannot take is sent in a mapped form, the same on
  the call and its result.
- **Four cache points**: the end of the notes block (the core when there are no notes), the
  end of the system, the last block of the previous turn and the moving last block; never on
  a thinking block. Bytes before a point do not change when a later item is appended.
- **Stubs and the ladder**: results render whole or as their stored stub by `tx::showResult`.
  The pointer is the highest of `RenderInput::stubPointer`, the newest `x` item's and the
  engine's `LadderState::closedThrough` (rung 1); `stubThrough` is rung 2; rung 3 leaves out
  every whole turn after `thru` whose items are all at or below `omitThrough` (never the open
  turn) and sends `omissionLine` (the engine's `tx::omissionLine` text) in their place, only
  when that line is set; the line opens the request whenever the ladder names one, also when the
  turns it names were already dropped from RAM by a full arena. The wire writes no text of its own.
- **A helper's report under the ladder** (lane E2-RPT2, `noteShown`): at or below
  `LadderState::closedThrough`, the note of a report that is saved whole shows its first line only,
  which names the agent, its id and the file. The plan, the three wires, what the climb counts as
  freed and what rung 3 counts all ask that one function. A report without a saved file stays as it
  is, and so does a note an older version joined from several reports. The stored pointer and the tool
  fold do not touch a report: while a request fits, every report shows as it did when it came in, but for
  rung 1's line: it stays from turn to turn until a summary is stored or the device restarts, whichever head it was moved
  for. After one message that a stand-in with a smaller limit answered, the owner's head reads the older reports as
  their first line too, as it reads the older tool results as stubs, though its own request would hold them. A line that
  fell for the larger head would leave the stand-in without an answer in an outage: what the head refuses would be too long for it.
  A report turn that runs once more tells a note of an earlier turn (`TurnInput::untold`): every request
  of that turn holds this note and what stands behind it whole. No rung goes past it, and a full arena
  does not drop it. Where it does not fit, or where a summary takes it as the turn starts, no request goes out.
  A report is cut once, for the head its turn starts on (`JobEngine::FreshResult::shown`; the room is
  a sixth of that head's compaction mark for all reports of the turn, and at most a quarter of it less the reports that the
  conversation holds already: `ChatBinding::reportRoom`). Where the owner's head is held and the turn starts on a stand-in, the
  smaller mark of the two counts. A stand-in that the turn moves to, or a head chosen later, reads the stored note as it is. Compaction counts a report whole.
- **Thinking on the guard round** (its last request, tool choice none): the model's row in
  `tools/model_caps/models.toml` says what is sent, never a model name in code. `thinking = adaptive`
  sends `{"type":"disabled"}`, `between_tools` sends that type, both at effort high or below; `always_on`
  sends no thinking field (Opus and Sonnet 5.6 answer either setting with a 400, and with the engine's
  limit line after the results they answer in text). A Claude model with no row of its own is sent none.
- **Signed thinking under the ladder**: once any rung is applied in a turn (an omission line
  naming turns a full arena dropped counts), none of the open turn's thinking is sent. A thinking block's signature binds every byte before it; a rung
  changes those bytes, and where the API enforces that check it refuses the request ("bound to a
  different conversation"), while the same request without the open turn's thinking is
  accepted (measured live, lanes/RB-W1b/evidence/LIVE-CONFORMANCE.md).
- **Signed thinking and what came before it** (lane E2-MDL1; rows with `thinking_bound` in
  `tools/model_caps/models.toml`): Opus and Sonnet 5.6 and Fable 5.2 always refuse a request
  whose earlier content changed after the thinking it carries, and the 5.5 models may. A photo
  can change its form inside a turn: refused or too large (its line), a lost file (another id,
  or its bytes: even a second file id of the same photo counts), a view that gives its place up.
  The planner hashes what each block holds, the thinking left out, and compares the blocks the
  turn's last answered request sent; when one differs, this request and the rest of the turn
  send no thinking (`TurnPhotos::thinkingOff`). For any other cause a plain 400 on a request
  that carried such thinking is asked once more without it, after the photo and file rules, by
  the status and what the request carried; the paid account check waits for that resend. A turn
  resumed after a restart has no answered request to compare with: with a photo in the
  conversation it sends no thinking, without one it sends what the cut turn thought. A fall-back
  head starts with its own thinking. Other rows keep their bytes. The next turn thinks as
  before: a closed turn's thinking is never sent.
- **A refused request that carried the owner's connectors** (lane E2-CON1; `plain/connector_watch.h`): a 400, 422 or 424 with
  no class of its own is asked once more without them, before the photos and the paid account check, because a server the
  provider cannot use makes it refuse every request. The header has the whole table of what follows: a first refusal of one is
  tried again at the next turn, its second one is told and starts a rest of 30 minutes, each connector with its own time; several
  go together and come back one a turn, never one known dead before one that is not, then the longest without a try; one in
  trouble again within a day is looked for in the same turn, at most three alone, and a fourth when it is the last. So over three
  hours with one connector that fails now and then the tools change at most 12 times in 36 messages, and a change is what costs:
  the conversation is cached anew. With one message an hour a healthy one rides in nine of ten from the third on, beside a dead
  one or one that comes and goes (tests hold both). Refused without them too: another cause, they come back and the turn asks no more on their account, unless its photos go as their lines after that. A try is made at a turn's first
  request only: thinking is bound to the tools it was made under, so inside a turn the open turn's thinking is left out alone
  first, and goes with the connectors after that. A fall-over leaves the verdict open. Who rode is read from what the codec wrote.
  `providerTools` leaves the connector out and says so after the last tool's description (`kConnOut`, for those this head would
  carry), so a refused try leaves the cached prefix byte for byte as it was. Every turn of his chat has that fact, a report
  too, though it carries no connector: it stands ahead of the conversation, and the watch learns only from a request that
  carried one. That fact and the owner's lines (`ChatBinding::tellConnectors`, at the turn's end) stand in his own chats alone (`HeadEndpoint::ownersChat`); a second admin's
  chat and a group have neither, nor that Mistral refused his key. He hears of one connector two hours after its last line at the
  earliest and three times a day at the most, when it is not as he last heard; his own change of it does not wait. That memory
  is by the wall clock and in the file, so a restart does not shorten it. Helpers on OpenAI keep the full list: no recorded answer shows what a dead
  server does to them.
- **Where photo copies live** (lane E2-PHO2): a home is the account an upload lands in, one entry of `kFileHomes`
  (`providers/image_parts.cpp`: the key's slug, the host, the auth header, the upload's form fields): Anthropic (0) and
  OpenAI (1), each on a direct key, and the same two through the Cumulo router (2, 3: next point).
  `plain::photoHomeOfHead` is the one place that says whether a head has one; the others are sent bytes. Every kept id holds its home and a mark (a hash of the upload's host,
  base path and key with its lifetime). `openIds` at a turn's open sets the home, the account and the cache life in
  force: from there on only that home's ids are named, kept, renewed and given room, 48 places each and 96 in all, what `head.json` can name (E2-PHO4: past
  that the copy used longest ago goes at any home, its deletion queued, never one the turn in flight names), and an
  id of another account of it is let go, deleted under the key in use. A restore and the end of a conversation cover
  every home, on every head; a photo gone from the card ends its copies, at every home, when a head with a home would name
  it (on any other head they wait for that, a summary or a /clear). Deletions are one queue: each goes to its own home with that home's key; the wait
  after a failure and the bound of 64 are per home, so one that is down holds back only its own.
- **Copies through the Cumulo router** (lane E2-PHO4; the router's side is its refusal contract, "Photo copies",
  `tools/router_contract/router-refusal-contract-cloud.md`): the copy lies in Cumulo's account at Anthropic or OpenAI under a
  number that is good for one Cumulo account. Upload and deletion are the same two calls, rewritten by `wire::applyRouter`
  (`/router/<provider>/v1/files`, the Cumulo key); the head's wire says which provider it reaches. The mark is the router's
  host, not the key: another key of the account names the same numbers, another account's is answered 404. A copy ends 28
  days after its upload there (30 on a direct key), so its number is not named past that. No upload is made inside a
  turn there (`mayUploadNow`): a photo with no copy goes as bytes, which a routed request always had room for, and its copy
  is made after the reply; so a request sent again after a refused number names none. The router's typed answers count by
  `reason`, `retryable` and `retryAfterMs`, never by words: a 403 (`photo_copies_off`; a router of before the copies:
  `endpoint_not_allowed`) or a 402 closes the home for a day or until the key changes; a refusal it calls retryable, a 429 and
  a 5xx wait as after a failed deletion (60 s, doubling to 30 minutes) and never less than it says; a 502 or 504 on an upload is no answer. A request refused
  with 404 `image_file_unknown`, or by a router of before with 400 `image_source_not_allowed`, forgets the numbers it named
  and goes once more with the photos as bytes (`TurnRun::lostIds`); with any other reason they stay, and `image_file_unknown` is never read as a refused model
  (`router_refusal::classifyRefusal`), so no model choice moves for a photo. What is shown does not
  change: a routed head's photos in view are those it had before (`ViewCapacity::routedIds` only lets its requests name
  copies; the hosted daemon leaves it off and sends bytes). As released the router keeps no copies: then every request is
  byte for byte what it was, and one upload a day is refused at each provider. An
  entry of `head.json` with a home a release does not know is skipped.
- **An upload is not a model call** (lane E2-PHO2; `fileCall` in `providers/image_parts.cpp` sends it, not
  `wire::exchange`): POST and DELETE `/v1/files` are never counted or refused as spend, take no re-check of a parked
  provider and park none. The short answer is read whole and parsed when the request is over: an upload runs while the
  request is built, the deepest point of a turn on `tg_poll`'s stack. An upload taken (2xx) whose answer is cut or names no
  file counts as no answer, so no more go up in that turn. A 401, 403, 404 or 405, or the typed
  code `storage_quota_exceeded`, closes that home for uploads until its key changes, a restart, or 24 hours; a photo
  refused by itself (another 4xx) is not tried again until then either. Each home remembers its own: a turn on the other
  provider changes nothing. By status and code only, never by a message. While a home is closed its turns are inline turns
  from their open (`Turn::inlineOnly`: the owner's budget, 6 photos, and the view tool for the rest). A photo in view that
  its message cannot carry (past that budget, its upload refused) takes a place when it is viewed (`leftAtItsMessage`).
- **The turn a restart cut** is resumed inside the boot of its chat; the device opens the photo ids around that boot too
  (`PhotoIdsTurn`), so it names the copies it has and holds no photo it has an id for. After a power cut the clock may not
  be set yet: then the ids stay closed, its newest photos go as bytes and nothing is uploaded. The resume's own state is on the
  heap (a whole turn runs below it on `tg_poll`); with no memory for it no turn runs either: the person gets the crash
  notice and the cut turn is closed (`bootOnStack`).
- **Bytes or a copy** (lane E2-PHO3): the reply goes first and the copy is made after it. The turn's open reads two fields
  of the home's provider row (`tools/model_caps/models.toml`, KB of 1,000 B; `imageparts::openForms`) and
  `providers::TurnPhotoIds::form` gives each photo one form for the whole turn: (1) the photos in view, while together at
  most `photo_stay_kb` (OpenAI 400, Anthropic 0; a photo of unknown size counts as 250,000 B), are bytes in every request and
  get no copy (one that cannot be read goes by a copy it has); (2) else a held copy goes by
  id; (3) else bytes, for all photos with no copy together up to `photo_first_kb` (600 at both), new and earlier ones alike;
  (4) else the photo is uploaded before the request. The board sends about 300 KB/s of body (90 to 220 KB/s from 1.5 MB on)
  and an upload takes 1.2 s and 4 ms a KB; by id OpenAI's first byte comes about 1.5 s later, Anthropic's 0 to 0.4 s. So
  bytes cost each request of the turn, uploads cost once: 4 new photos of 80 KB take 1.4 s a request as bytes against 6 s of
  uploads first, 3 of 190 KB 2.5 s against 5.9 s. Uploading first would win at Anthropic from the fifth request of a turn on
  with those of 80 KB and from the third with those of 190 KB; at OpenAI never with those of 80 KB, from the sixth with those of
  190 KB. Most turns with a new photo have one or two. One form a turn, because a head
  whose thinking is bound to the request refuses the open turn's thinking after a photo before it became an id or bytes;
  between turns the form may change: those heads are sent no closed turn's thinking (`replay_scope = open_turn`), and both
  providers' caches take a photo as the same whatever its form (probed 21 Dec 2026).
  The host's room for bytes stands beside the planner's inline budget: a photo it gives as bytes with `inlineOk` set is taken.
- **The order around a reply** on the device's one Telegram task (lanes E2-LAT2 and E2-PHO3; test_plain_chat_binding,
  "the order around a photo's reply"): the reply; the web page and the crash journal's end; the check of the reply and the
  line it may add; the turn stored; its cost, and the spend files written once; then Telegram is asked at once, without a
  long poll (`nimbus/net/tg_poll_sched.h`, `AfterTurnLook`: a message sent there during the turn is known to nobody
  before); then the photos' copies, one a pass, with Telegram asked between two. A waiting message goes before each copy.
- **The copy after the reply** (lane E2-PHO3): the open notes the photos in view as wanted (`ChatState::want`, none in case
  1) and the host's idle step makes one copy a pass (`PlainEngine::photoCopyStep`; the device in the poll task's staged slot,
  after a due deletion and never while a message waits; the hosted daemon in its idle step), passing over a photo that has
  one, was refused, or left the card. Its id is in `head.json` at once, and its 30 days run from then. A 429 or a 5xx: it
  stays wanted and that home waits as after a failed deletion. No answer (20 s and 1 s a 10,000 B, at most 60 s): the home waits
  too, but the photo is passed over, for the provider may hold a file nobody can name or delete. The list is in RAM and belongs
  to the chat's binding: a restart, another chat, a /clear, lost access, another key or provider and a fall-back head end it
  (`dropWantedCopies`), and a summary or a refusal takes its photos off it; nothing is lost, for the next message sends a photo
  with no copy as bytes again and notes it anew.
- **How long a cache lives** (`plain::cacheLifeS`): 30 minutes on OpenAI's models with explicit cache marks (gpt-5.6 and
  later, its documented minimum), else what the marks ask for (5 minutes, or the owner's hour). One figure for the photo
  set, the renewal of ids and the frozen system part.
- **Photos by file id across turns**: the photo function answers a kept id only while the
  provider still holds it (`imageparts::heldFileId`: younger than the provider's expiry less 20 minutes, whenever it
  was last used; lane E2-FIX610). Lane E2-PHO1: the photo hook's whole composition is
  `providers::TurnPhotoIds` (the device, the hosted daemon and the tests run the same code): a photo with no held id goes as
  bytes or is uploaded from its card copy ("Bytes or a copy" above; a held id needs no card read, only the check that its
  file is still there); the turn's first photo fixes the renewal cutoff for the whole
  turn (`KeptRenew`: at a cold open, when no request named the chat's ids within the cache lifetime, every id kept
  before now less that age plus the lifetime is renewed; never on a later request of the turn); every id the turn
  names is pinned (the table, 48 at a home and 96 in all, evicts this chat's unnamed ids first, then another chat's, never a
  pinned one; full of pinned ids it uses the new id for the turn without keeping it); after no answer, a 429 or a 5xx no upload for any photo that turn; with no id and no room for its bytes the card copy stays only within the
  planner's inline budget (`PhotoBytes::inlineOk`), else it is dropped and the photo reads its line. Each chat's ids
  ride `head.json` (`kept_ids`, Anthropic's first, then OpenAI's, each the most recently used first and at most 48; past 48
  in all the rest go in `kept_more`, which an older release skips; an entry too long for `head.json` left out;
  `restoreKeptIds` at the first turn after a boot with the clock set; with the clock unset nothing is restored and the
  stored list is kept). A restore fills FREE slots only, in that order, never evicting: a chat whose ids find no room
  gets none back (those copies are deleted) and its photos are copied again. While the cache stays warm the set grows to 30; past
  that the oldest leaves with no cold open. An id that finds no room in the table serves its turn and its deletion is
  queued when the turn ends. A copy lives until the photo leaves the conversation, at most 30 days
  (`kUploadExpiryE2S`, set at the upload itself; engine 1's 2 hours), so the first message after a break of days
  names the copies it has and uploads none. Once a compaction's summary is stored (`HeadState::thru` moved, never before),
  `endLeftCopies` drops every id whose photo no resident message after the summary carries, on any head, and once more at the first
  turn after a restart; a photo past the window of 20 or 30 keeps its copy (it comes back when a newer one is refused or
  a view asks for it). An id whose file is gone from the card is dropped when a request would name it
  (`PhotoIo::gone`; only a positive "no such file", `photoFileGone`). `head.json`'s ids go back into the table
  once a boot for each chat, and after that the table is the truth. A conversation that is over keeps none (`plain/photo_copies.h`): a /clear
  and a chat that lost its access queue the deletion of every copy, the table's and those only its `head.json` names;
  the idle step deletes one a pass (the hosted daemon does so for a /clear, and leaves a removed member's copies to their
  expiry), and after one that failed (no answer, a 429, a 5xx) waits 60 s, then twice as long
  each time, at most 30 minutes (`UploadDeleteBackoff`, the device's and the hosted daemon's); a /clear or a lost access sets the wait back to zero at each
  home that still has a copy of that conversation to delete, so it is asked at once, and another home's wait stays; a copy past its 30 days
  leaves the queue with no request. After a changed key no id is named again and each is deleted under the new key: files
  belong to the workspace or project, so only a key of another one leaves them to the expiry. The queue is in RAM: a restart
  leaves the rest to the expiry, as do a factory reset, a torn `head.json` and a power cut between an upload made before
  a request and that request's answer (`head.json` is written then). An entry ends with its mark and its home. v6.1.0 wrote no home
  (Anthropic was the only one) and requires its own mark, so it reads its own ids of a newer record and skips OpenAI's,
  whose copies then go at their expiry; an entry with no mark (a build whose uploads lived 2 hours) or of a home this
  release does not know is left out, never named and never asked for. Ages are unsigned differences of the
  uptime clock (right to 49.7 days) and are checked against the wall clock at a turn's open (`openIds`). Engine 1's
  delete queue keeps its bound of 32; engine 2's ids queue with
  room for 64. A refusal naming a file is forgotten and the request sent once more (above); the
  engine binds that resend whenever the turn has a photo function. Known limit: such a resend
  changes bytes before any thinking the open turn already carries, so on an account that
  enforces the prefix check it can still be refused once.
- A refused allocation answers `TooLarge` with nothing rendered (ruling 30).

Reading the answer (`parse`): a strict JSON reader of the wire's own, with no JSON document
(no 65,535 B string limit: a signed block of 157 KB has come back live), fills a step that
reaches the loop only when the whole body was read; a body cut by the transport, malformed, an
error body or a status outside 2xx fills nothing. Text blocks join in order. A `tool_use` is a
call; it runs only when the answer stops with `tool_use` and its input comes back as written (a
JSON object no deeper than the body writer takes, each of its keys once). A cut answer
(`max_tokens`, `model_context_window_exceeded`: a cut call came back live as a closed object
missing its long argument), or any other stop, answers its calls without running them; a call
without an id or a name fails the body. A refusal keeps its text, drops every call and names its
reason from `stop_details`. Signed thinking (`thinking` with a signature, `redacted_thinking`
with data) is kept byte for byte as served, before the call it preceded, only while every block
before it comes back byte for byte in the round as stored (one text, then the calls) and only
when its k line fits 60,000 B (about 24,000 thinking tokens); the first block that would come
back otherwise ends the run and no later thinking of that answer is kept. The next request of
the turn goes without what was not kept, which the API accepts. Deep values are read without
recursion.
Usage: `input_tokens` (Anthropic leaves cache reads and writes out of it), the cache read and
write and the write's 1-hour part, `output_tokens`, the served model; the loop sums them into
the e item.

`test/test_plain_wire_anthropic` checks every body against a strict local model of the
API's request shape (counter-tested), over random transcripts with stored faults.

`test/test_route_goldens` pins the wire's bytes as they are, before the provider router moves
its generic half into a shared planner (the prompt cache holds only while request bytes do not
move). Fixed stored transcripts, with their own small system text and two tools rather than the
live prompt, render to the request goldens in `test/support/goldens/wire/<signature>/*.req`;
every recorded answer reads to a parse golden (`*.parse`: the parsed step, then what the
exchange makes of it). A difference names the golden and its first differing byte offset.
`python3 tools/router/refresh_goldens.py` rewrites them and prints what moved; a change that
moves a golden names each moved file in its PR.

### The battery's property suites (layer L1)

Nine suites state what the plain engine must keep true before it exists:
`test_tx_prefix` (request N+1 extends request N except at a named change point),
`test_tx_pairing` (every call keeps exactly one result), `test_tx_coverage` (no stored
item is dropped silently; compaction leaves no row uncovered), `test_tx_stub_rule`,
`test_tx_log`, `test_tx_crash` (one reply, no effect twice), `test_tx_overhead` (bytes
around messages are bounded), `test_plain_conformance` (the loop per dialect) and
`test_delivery_bytes` (the reply arrives as the model wrote it).

A case that waits for an implementation starts with
`TXB_WAITS_FOR("PENDING RB-<lane>", <dependency lanes>)` from
`test/support/tx_battery/pending.h`: while a sentinel body of one of those lanes still
answers `NotImplemented`, the case reports `TEST_IGNORE_MESSAGE("PENDING RB-<lane>")` and
is listed in `test/pending_roster.txt`. Once every body it needs exists the case runs by
itself, and `tools/release_gate/check_pending_roster.py` fails until its roster line is
removed, so the roster only shrinks. Built with `-DTXB_FORCE_PENDING`, every pending case
fails at its first stub, naming it. Each property is a pure checker in
`test/support/tx_battery/props.h`, counter-tested on hand-built good and bad inputs (and a
reference renderer with ten wrong variants in `toy_render.h`), so each one is shown to go
red. The rest of `test/support/tx_battery/` is plumbing (a scripted chat through the
engine in `driver.h`, cuttable storage in `mem_files.h`, a fake tool registry in
`world.h`) that the implementing lanes complete; they do not edit the properties.

`tools/battery2.sh --tier free` runs the whole native suite, the roster gate over it, the
host builds and the static gates, each with its real exit status, and lists gates whose
lane has not landed as `PENDING <lane>`; the `live` and `bench` tiers say which lane
builds them. CI runs the roster gate after `pio test -e native` (`checks.yml`).

### Tool classes and `more`

Every tool has a class in the registration spec (`lib/core/include/nimbus/orch/tool_groups.h`):
its group (empty for the always-on list, otherwise the group behind `more`), the taint
of its output and its effect class (`pure`, `read` or `effect`). The engine's rails read
the class, never the tool's name: a turn that saw an outside result is tainted, only a
pure tool may be answered by identical-call suppression, and only an effect tool gets an
intent item first. `ToolRegistry::classOf(name)` is the one query. It reads a class
declared with `setClass` (a tool registered at runtime), else the class table in
`lib/core/src/orch_tool_groups.cpp` for the group and effect class and the taint table
(`orch_tool_taint.cpp`) for the taint. A tool with no row reads as group `connectors`,
outside content, with effects.

`more({group, name, args})` lists a group's tools with their arguments, lists the groups
when called with nothing, or calls one tool by name. `registerMore(reg)` adds it; nothing
in the old engine does yet. A call through it is a full `ToolRegistry::dispatch` with
the caller's own Principal (policy, access rules with the real arguments, live gates,
the handler's checks and the unknown-argument note), and an admin-only tool is neither
listed nor callable for a non-admin, so a person can never reach through `more` a tool
they could not call directly (`test/test_tool_groups` proves it for every registered
tool and caller class). A group's listing is at most 2,048 B; the tools index
(`toolsIndex`) is at most 512 B and names each tool with its required arguments; an
unknown name gets back the callable names, at most 640 B. The before-dispatch seam reads
`callClass` or `moreTarget` to see the tool a `more` call reaches.

#### The old engine's request ceiling (RB-Q3b)

The old engine keeps every tool in its tools array in v5.2.0. RB-Q3b measured hiding sixteen admin
tools behind `more` (2,400 live episodes on claude-haiku-5-5 and gpt-5.6-luna): only two groups met
the 95% first-call bar, so ruling 65 kept the manifest as it is; the parity runner measures `more`
for engine 2.

The request's weight is held by `tools/release_gate/check_prompt_ceiling.py`: the native suite
`test_e1_request_ceiling` sends an owner text turn of a synthetic twin of a busy owner device
(`test/support/fixtures/lumi_state_prompt`) through the real engine and Anthropic adapter and
pins the figures in `test/golden/e1_request_ceiling.txt`. The gate holds five of them at the
measured figure plus 128 B: prompt (the system blocks and the per-turn input), prompt_demand (the
same at the largest context budget an owner can set, where nothing is clipped), text (prompt and
history), tools (registry tool declarations) and tools_wire (the tools array as sent); the prompt
also stays under its 30 KB cap. It proves every description and
schema in the fixture's `device_tools.json` matches the source's `add(` argument exactly (literals
fixed, run-time pieces as holes) and that every tool the device registers is held. A lane that adds
bytes on purpose adds `tools/release_gate/prompt_ceiling.d/<lane>.json` (`lane`, `why`, and
`<figure>_bytes` for each figure it grows; over 1,024 B a `ruling`) in the same commit.

### The rails: tainted turns and the one exemption table (lane RB-RL)

`lib/harness/src/plain_rails.cpp` (`plain/rails.h`) is the PRD section 8.1 rail on engine 2,
registered with `installRails(hooks, deps)` in `HookSlot::Rails` (before suppression). It reads
no reply for words.

- **Taint is a property of each item** (`itemOutside`): a result of class outside, an owner
  message with a document part (`PartKind::File`) or with a forwarded message in it (its
  words stand in the fence, below), a sub-agent's report (the `agent` device note). His own
  photos, voice and typed text never taint. The engine opens a turn tainted
  when its input carries one (`inputOutside`), sets the flag when an outside result is
  stored, and a resumed turn reads every item of its turn with the same rule; compaction's
  data frame uses it too. A read of a device-written folder whose content came from outside
  (`inbox/`, `chat/`, `agents/`, any letter case; `readsOutsidePath`) stores an outside result whatever
  the tool's class. The four tools that write files count as reading nothing. That holds for a refusal too (lane
  E2-ASK1): a refused `edit_file` quotes the line it was pointed at only from the caller's own file. For a file in one
  of these folders, a downloaded one wherever it is kept, or another person's, it names the line and the count, and
  none of its words (`EditRequest::noQuote`). A refused `read_file` may quote (a `column` that is not in the table brings
  its first line), so a read of such a file marks the turn whatever became of it (`nimbus::orch::bringsOthersWords`),
  called by its own name or through `more`: a device marks inside the tool, a hosted Nimbus asks first which tool the
  call reaches (`reachedCall`, `nimbusd/src/engine2_parity.h`). Another person's file that the caller may not read
  answers as a missing one does, and leaves the turn as a missing one does.
- **An outside result leaves after its turn, what was copied from it stays.** The result shows whole only inside its own
  turn; the next turn's request carries its stub, which names it and its `view id=r<q>`
  (`tx::showResult`). Words the assistant itself copied from it stay in the conversation, in its answer and in the
  arguments of its calls (a file it wrote, for example), and carry no mark that they came from outside: a later turn
  that has only these does not open tainted. Open: a mark for such words is planned, not built. Owner and assistant
  text are never removed (ruling 81).
- **A forwarded message is another person's** (lane E2-SML2, `plain/forwarded.h`): a text, a
  caption or a voice note's transcript that was forwarded enters the turn under one label, whole
  inside the same fence, after the name of who wrote it. The fence is the mark: it is stored with
  the message, so a kept message, a turn a restart cut, the summary and a search see it too. One
  the device answered with a line of its own (a held head) enters the conversation by the import;
  the next turn is the first whose request carries it, and opens tainted (`lastRunQ`); a search
  or a view of its row in the day stream is outside content too. The intake's own rows beside a
  turn hold no bare words: a voice note's has no text, a forwarded file's is fenced, and the
  import takes neither (`EpisodicRowSource::untaggedMedia`). The
  hosted daemon does the same (`tg_inbound.h`).
- **What a message replies to stands before its words** (lane E2-IN1, `tg::replyLine` and
  `plain::beforeReply`): one line with the time, whose message it was, a photo's ref when it is
  known, and at most 300 bytes of it, or the part the sender picked. The assistant's and the
  sender's own words stand in the line; another person's, a forward's included, go into the same
  fence and mark the turn as a forward does. So do the words and addresses of a message's buttons.
- **What comes with a web message goes with it** (lane E2-IN1, `nimbus/orch/chat_attach.h`): the page uploads to the
  project `chat` and sends `att` (the stored names, one per line, at most 10) with `POST /api/chat`. A picture stands in
  the turn as one from Telegram does, any other file as `[file 1/1] chat/<name>`. Such a message is a turn of its own on
  the device (`ranAlone`), and its web booking is claimed by the words after "They wrote:". One text is at most
  `kWebChatTextMax` (32 KB); a longer one is answered 413 and never cut. The earlier engine takes the words alone.
- **A voice note nobody could hear is answered with the reason** (`nimbus/voice_note.h`), and the service is asked a
  second time only when the first ask was not a refusal. A stored document's line has the name its sender gave when the
  path holds another (`net::receivedDocument`).
- **A web message that waits and could not be kept says so** (lane E2-PAGE2): on a hosted instance the answer to
  `POST /api/chat` then carries `note` (`kNotKeptLine`, `waiting_messages.h`), and the page shows it in the place of the
  reply until the reply comes.
- **Every kind of Telegram message has one row** in `kRows` (`lib/core/src/orch_tg_kinds.cpp`), for
  the device and for a hosted Nimbus: it reaches the assistant as words (a text, a location, a
  place, a contact, a poll), as a picture, as a file or as a voice note, or it is told: the turn
  names it as not read and its sender reads one sentence that says so. A kind the parser does not
  know is `Other`, which is told. The compiler refuses a kind without a row, and `test_tg_kinds`
  walks every kind on both sides.
- **A routine's reply after outside content** (RB-U1a's `HeldNote::outside`) enters the owner's
  transcript whole inside the same fence the sub-agent results use (`fenceOutsideContent` in
  `jobs.h`: the opening line, the text with any close of the fence neutralised, the closing line).
  Such a note is outside content by the item rule, and the owner's next turn, the first whose
  request carries it, opens tainted, as the turn a sub-agent's report arrives in does. A routine
  that read nothing outside appends plain text and taints nothing. A turn that ended before any of its requests was
  answered (a refusal, a limit, a restart) carried nothing to the model: what it brought in, a report too, taints
  the next turn that is answered (`lastRun`, lane E2-SML4).
- **A text sent to another person takes the mark along** (lane E2-SML3). A turn that reads outside
  content may not send to another chat at all (the table below); the person's next message ("send it to
  Ana") may, and the text can carry what was read. So the row in the other chat is tagged `ev:out` when
  that chat is another person's (`plain::samePerson`: the owner's web page, voice, serial and Telegram chat
  are one person's, a member, a group and a second admin are not; on an instance every Admin chat is one
  conversation, so one person's) and what the sending turn was shown holds outside content, from that turn or an earlier one: a result, a
  forward, a document, a report, the end of a turn that a connector at the provider answered (one stored
  before lane E2-MCT1 has no result item; `turnItemOutside`, which the summary's slice reads too), a framed line of the summary
  (`dispatchShowsOutside`, `sentRowTags`). The import (a chat's first conversation takes such a row, a cleared one
  does not) makes it an `a` item of class outside, which the item rule reads: that
  chat's next turn opens tainted, a search or a view of it is outside content, and a text sent on from
  there is marked too. In a sub-agent's brief its words stand inside the fence (`briefContext`). Sent
  from a chat that held none, or between the owner's own chats, it marks nothing: in the chat it came from
  the assistant's own answer is unmarked one message later too. One gap is known: an old answer from a
  connector at the provider that comes back by `search`, `view` or the recall (after a /clear) reads as the
  assistant's own words, so what is passed on from there is not marked.
- **So does an entry of the schedule** (lane E2-SML3): the call that makes a reminder, a routine or a
  wake-up for another person's chat, or gives it a new text, marks it (`outside` in loops2.json) by the same
  rule; one for a chat of his own is never marked (`schedule::Host::samePerson`). A reminder is words: its note
  is fenced where it arrives, and that chat's next turn opens tainted. A routine and a wake-up are
  tasks: the text stays the task of the turn and the turn runs under the rails from its start
  (`ChatMessage::outside`; the wake-up's note carries `"out":true`, which the item rule reads). The person
  reads what was not done where the reply may say otherwise (below, "a refused try"), and a routine's own run, which
  has no reply check, ends in `kRailRoutineLine`.
- **A note kept for approval is said** (lane E2-SML3) at the end of a turn nobody writes, today a hosted sub-agent
  report's alone (the next point): one line for the turn, "Waiting for approval: change a note." with where the owner sees it, in
  another person's chat "Waiting for the owner's approval: ..." (`railKeptLine`). A kept
  `skill_save` has its own message to the owner and gets no second one.
- **A note that is saved waits no longer** (lane E2-SML4): when a `note` call runs, by his yes in the chat, in
  `/prefs` or on the Rules page, every kept call of the same person that would change nothing any more leaves the list
  (`Notebook::run`): the same operation, key and words, and a kind and a shelf left out or as they stand now. A rule
  waits on beside a fact with its words, and another text under that key keeps waiting. Two approvals of one pass of
  the page whose notes are alike are both done.
- **The owner hears of a note kept in another person's chat** (lane E2-ASK2, before it E2-SML4): its card comes to him
  as every other does (`plain/asks.h`), within 30 s and outside his quiet hours, and names that chat. A card that his
  own command asked for (`/ok 2` on what he has not seen yet, typed in his chat or on the page) goes out in quiet hours
  too (`AskCard::asked`, lane E2-CURF); another Admin's command asks for none (`AskDesk::answer`, `here`). In the other
  chat the model reads that only the owner can approve the note, and not there (`kApprovedElsewhere`).
- **Only what the turn may do waits for approval** (lane E2-CCH2). Before a call goes to the shelf the rails ask
  the registry's access rules with the call's arguments (`RailsDeps::registry`); what they refuse is refused with
  their words. So on the device a note, a skill or a routine's entry is refused in a report turn, a wake-up or a
  reminder, tainted or not (the unattended policy closes them), and in a turn that read outside content the attempt
  stands on the Safety tab. A hosted report turn, whose rules leave a note open, keeps it for approval as before, and so
  does a person's own turn.
- **One table decides a tainted turn.** Each call (a `more` call as the tool it reaches) is
  classed by the unattended policy's `toolUseFor` and matched against `kTaintExemptions`,
  first row wins, and a call no row names is refused:

| Class | Tool | Arguments | Verdict |
|---|---|---|---|
| read | more | a listing | allow |
| read | more | a call whose target is unknown | refuse |
| spend | agent_start | any | pending |
| read, write, spend, ambient | any | any | allow |
| send | any | this chat only (`chat`, the argument send and schedule read, names none or this one, nor does `chat_id`; keys kind, path, ref, text, caption, ask) | allow |
| schedule | schedule | `op: list` | allow |
| schedule | schedule | a new fixed-text reminder to this chat | allow |
| schedule | schedule | any other create or update to this chat (an update's id may name a routine) | pending |
| memory, scratch | any | any | pending |
| control | skill_save | any | pending |
| anything else | | | refuse |

  Pending never runs the tool: once the access rules allow the call in this turn, the binding's
  `RailsDeps::pending` keeps it for the
  owner's approval and the model reads `kRailPending` (in another person's chat with `kApprovedElsewhere` behind it); with no store, or a store that fails,
  the call is refused (`kRailNoPending`). A refusal reads the access rules' words where they close the
  call to this person or this turn too, else `kRailRefused` (lane E2-SML4). An untainted turn
  is never touched by the rails.

### The cumulative summary, day digests, the archive and the chatsum mirror

`lib/core/include/nimbus/orch/tx/digest.h` (body `orch_tx_digest.cpp`, lanes RB-C1 and RB-C3)
holds what keeps a long conversation in the request. After a compaction the request carries ONE
cumulative structured summary of everything before thru (owner rulings 105 and 106), stored as an s
item whose text is several lines ending with a line end (a day digest, the earlier shape, is one
line and never does). Its sections, each line with an id that is the section's letter and a number:

- Facts and standing preferences (F), Decisions (D), Quantities and dates as stated (Q), Open
  items (O): written by the summarizer;
- Files changed (P): the device's own, from the successful file-change calls of the summarized
  turns (their path argument, plain or routed by `more`; a delete drops the line), never the model's;
- one device line when older lines were archived.

A compaction UPDATES the summary: the summarizer answers only changes (`+F text` adds, `=Q3 text`
replaces a line the person changed, `-O4` drops one that is done or no longer true, `=` changes
nothing; `parseSummaryEdits`) and code applies them (`applySummaryEdits`), so a line no change names
stays byte for byte and the summary is never rebuilt from nothing. An answer with no change (prose,
a rewrite) is a failed attempt. Lines added from turns that read outside content are stored inside
the data frame. Over its budget (the owner's setting, default 4,000 tokens on the head's wire;
hard cap 32,768 B) lines leave by section share (facts 30%, decisions 20%, quantities 25%, open
items 15%, files 10%): the section furthest over its share loses its oldest line first
(`fitSummary`). Every line that leaves, dropped, replaced or over budget, is appended to
`/mem/tx/<chatKey>/digests-YYYY-MM.md` as "<day header>: <id> <text>" before the summary is kept
(`archiveSummaryLines`); the verbatim conversation stays in the stored log for search and the recall
of the owner's earlier lines.

The block the request shows is the newest summary alone (`digestBlock`). Day digests a chat still
holds (an rb-main chat, a migration's digest 0) are read once by the first update as dated lines,
archived before the first summary is stored, and `settleDigests` then drops them and every older
summary from the live list; until a chat has a summary the day digests show as before (the newest
that fit the profile's cap, oldest first). After a restart `loadDigests` reads the segments newest
first and stops at the newest summary (or, with none, at the newest archived digest).

The recent-files list (`recentFilesList`, at most 600 B) is the device's own: path and
last write, newest first, of the person's own files and the shared ones he may read
(`recentFilesOf`; the owner's list too: `list_files` shows him every file). `RecentFilesBlock` rebuilds it at a cold turn open and at the
close of a turn that moved or deleted a file (`changesFileSet`), and keeps it byte for
byte otherwise; in a person's chat the list is part of the frozen start of the request (below, lane E2-CCH2). `mirrorChatsum` (the v5.1.1 FoldStore format) stays in the library, but no device
binding calls it: engine 2 never writes the earlier engine's `/data/chatsum.txt` (lane E2-FIX2B,
finding P5, ruling 115 item 3). A flash back to v5.2.x finds its own summary and pointer as it left
them.

### Which picture is which (lane E2-ALB1)

Every picture a request carries has its label directly before it, on every wire: `[photo 2 of 3]` as a
text block before a message's picture (sent as bytes or by file id), `[photo p<ref> 2 of 3]` before
a viewed picture where the wire sends the pictures after the round's results (Responses and chat
completions; on Messages it sits in its result, after the result's line). A picture sent as its line names
its place in that line. The label is made from the stored message, so a request repeats the bytes of
the one before it. A picture the device could not take says so in its message: `(not shown to you: this
picture is over 512 KB, the most the device takes. The person can send it as a photo, not as a file, or a
smaller one)`, one reason per `orch::PhotoRefusal`, also when its size was refused before the download;
the figures come from the limits' constants.

### Photo notes in the later-turn stub (lane RB-H81)

No note-writing tool comes back on engine 2. A photo part may carry a note (`tx::Part::note`, at
most 270 B): the head's note a migration carried over (a photo row whose ref the binding gives,
`DayRow::photoRef`) or a blind host's transcription. Once the photo leaves view its line keeps the
note: `[photo p<ref8> <when>: <note>; shown earlier in this conversation; not attached to this
request]` (`tx::photoStub` with a note; the view pointer only when `view` is bound). The
summarizer sees the note beside the photo marker.

### Long call arguments (lane RB-H81)

A call's string argument over 1,024 B is whole while its own turn is open, up to the head's
bulk-whole bound (`tx::HeadBudget::bulkWholeCap`, 36,500 B on Sonnet): the c item keeps the
model's arguments and, in `st`, their stub form (each long string as
`[stub <N>B sha:<sha8>: an argument sent earlier, not content; ...]`). Since lane E2-VERB every
later request shows the arguments whole too; the stub form renders only on the overflow path
(ladder rung 1 or 2, or a compaction tool fold; `tx::shownArgs`). An argument over the bound is
its stub form at once. The whole arguments go to the bulk file first.

### Long replies and pastes (lane RB-H81)

An assistant text over the inline limit keeps at least the head's v5.1.2 message cap inline
(`tx::HeadBudget::messageCap`, never under 12,288 B), cut on a character, then one line
`[text continues: <N>B more: view id=r<q>]` (`tx::longTextHead`, `rules.h`). The whole text goes
to the bulk file first and the a item names it by its handle (`hdl`), so a later view and a resume
after a crash read the whole (`plain_resume.cpp` sends a stored, unsent long reply whole from it,
and the crash notice when the bulk file cannot give it back; never the head as the reply). A saved owner paste takes the same form with
`read_file path=<path>` (`tx::pathPointer`); the binding that saves it uses the head's message cap,
never the first 4,096 B. With no storage card the text stays whole when its line fits, else the
line says the rest was not kept. The owner always gets the whole reply.

### Compaction: when, the summarizer, the swap

`lib/harness/include/nimbus/harness/plain/compact.h` (body `plain_compact.cpp`, lanes
RB-C2 and RB-C3) takes the oldest whole turns into the cumulative summary when the transcript
after thru outgrows its budget. `CompactDriver::step` is one unit of idle work (registered on the
idle seam's Compaction slot by `installCompaction`): at most one summarizer exchange and its swap.
An idle step never runs while an owner message waits.

When: the bytes a request renders of the transcript after thru (each owner, assistant, call,
result and device-note item as it shows, a result whole or as its stub, plus its wire framing;
not the stored lines) are above H, the whole prompt of the last turn's last request (the e item's
`lp`: input plus cache reads and writes in each provider's meaning, never the turn's sum) reached
the head's due mark in tokens (`tx::budgetFor`: the aim, about 100,000 tokens, less the next
request's growth; see [transcript budgets](reference/transcript-budgets.md)), the arena's room is
short, or `/compact` asks. No hour makes it due (owner ruling 81, ruling 83 item 8). The marks are
those of the head that answered the newest turn (its t item, read at every step;
`CompactDeps::headKey` when none is resident) at the stored profile: a smaller profile counts only
with its pin marker (`pin:<slug>`; `tx::headProfileSlug`, `tx::profileOfHead`); with no head named
nothing is compacted automatically. An automatic step also needs 120 s of quiet and a request left
in its idle window (four per window; a window ends at a turn or after an hour). Once due, it runs
on slice by slice until what stays is the recent part. An engine with no compaction installed
refuses to boot, with one log line, unless its binding names why (`EngineDeps::noCompaction`).

What it keeps (rulings 105 and 106): the system prompt, the summary and the newest whole turns up
to the recent part, L, the owner's setting in tokens (default 10,000) as bytes on the head's wire;
never fewer than the newest six owner turns while they fit under H. A slice (`planSlice`) is whole
turns from thru forward, at most 40 KB of summarizer input, and only while what stays is at least
L; it may span days (the input shows a day line where the day changes; the day starts at 04:00 by
default) and today's turns go like any other. Never a turn after an open turn, an intent with no
result or a running agent job: thru never jumps over a turn. v5.1.2's text keep binds only an
owner's recent part that reaches it: then a due slice held only by it folds the tools instead
(`planToolFold`: the oldest closed turns' results render as their stubs, one x item, why `tools`).
The arena's room is the one limit besides the request: while it is short a slice may leave under L,
with one log line. Turns that left RAM are read back from the card and summarized first.

Ahead of time (ruling 106 item 3): once the last request reached 80% of the due mark, an idle step
(the same quiet and windows) updates a pending summary in RAM over the turns already older than the
recent part, without swapping it; at the due mark it is swapped in with no request
(`CompactStep::Swapped`). A restart forgets it (the next update asks again).

Compaction first (rulings 98 item 1, 105 item 3, 106 item 4): the engine asks the Compaction slot
itself (`PlainHooks::runIdleSlot`, `IdleCtx::urgency`), at most once a turn each way. At turn open
(`Urgency::IfDue`, after the budget, before the system text is composed) it compacts when due: the
pending summary is swapped in, else one update runs while the turn waits, and the status line says
so (`ProgressKind::Summary`, "updating the summary first", shown at once; the e item names
`wait:summary` and `change:compaction`). Inside a turn, when a request does not fit its body cap or
the provider answers "too long" (`Urgency::Now`), compaction comes before every rung of the
prioritized trim; on "too long" that is one compaction and one retry, then the honest error. Only
when compaction cannot run or is not enough does the ladder act (stubs, this turn's older bulk,
the oldest turns as one named line, the size guard).

The summarizer's request carries the summary so far (with its ids) in the system text, ahead of its
prompt (lane E2-FIX9: the prompt ends with its "nothing to change" answer, `=`, and a summary right
after it was answered as `=Facts and standing preferences:`), and one message: the day digests a chat may still hold, then the turns, owner and
assistant text verbatim with the local time and one bracketed line per tool result that names the
tool and nothing else (`[file change]`, `[file work]`, `[outside content read]`, `[<tool> done]`), and one for a limit the device met
(`[limit reached (rounds)]`, `[No reply: the answer was longer than this device can take; ...]`);
never a call's arguments, a result's bytes or any other device note. A turn that read outside content has
its assistant text inside the `<data>` frame. The rungs come from the binding: the head host's
small model twice, then each other keyed provider in the owner's order, waiting 10 min, 30 min,
2 h, then 6 h after each failure for the idle steps (a turn that opens over the due mark, or a
request that does not fit, tries again at once, inside its 90 s, at every turn until one succeeds:
lane E2-FIX9, past the daily count too, with a log line); at most 48 attempts start a day on the device
(`/data/compact_ctl.txt`, written before the request), each capped at 4,096 output tokens and 45 s;
a cut answer is asked once more in the same attempt with 8,192 tokens of room, and a cut is never
stored. There is no pause state.

The swap keeps RB-C1's order: the day digests the summary took in are archived first, the s item is
stored (a refused store leaves thru where it was), then thru moves and the arena drops what the
summary covers, then `settleDigests` and `writeHead` (the chatsum mirror only where a host binds one). A cut at any write leaves
every item either after thru or under exactly one stored summary. `/compact` (`requestManual`)
skips the quiet wait, the backoff and the cap (it is counted), takes at most eight requests and is
answered once. The device binding is `src/agent/plain_fold_device.cpp` (engine-2 images only); the
hosted one is `hostedTextIO` in `nimbusd/src/hosted_fold.h`.

### The owner's settings of engine 2 (rulings 105 and 106)

`tx::EngineSettings` (`tx/budget.h`): the recent part (default 10,000 tokens, 2,000 to 80,000), the
summary budget (4,000 tokens, 1,000 to 8,000), max rounds (64, 8 to 64) and the hard time limit
(1,200 s, 120 to 1,200) of an attended turn. They are stored under the NVS keys `e2RecentTok`,
`e2SummaryTok`, `e2MaxRounds`, `e2HardTimeS` (web and hosted fields `e2_recent_tokens`,
`e2_summary_tokens`, `e2_max_rounds`, `e2_hard_time_s`). The chat binding reads them each turn
through `ChatBindingDeps::e2Settings` and `tx::clampSettings` and passes them to compaction
(`CompactDeps::settings`) and to `tx::budgetFor(head, profile, settings, out)` for /budget; with no
hook it uses the defaults. The device store (`store::e2Settings`, `setE2Setting`) and the web fields are
wired by lane E2-Z8: on an engine-2 image the Tool use panel draws one input each under Tool rounds
(`/api/orch` field `e2`), and marks engine 1's tool loop switch, time limit and compact-after as not used,
each naming its replacement. The hosted settings are lane E2-Z9's. Lane E2-CCH1 adds the cache lifetime
(`cacheMin`, NVS `e2CacheMin`, field `e2_cache_min`): 5 minutes by default (unset, and any value but 60, reads 5)
or 60. The binding sets `TurnSetup::longCache`, read once at each turn open of a person's chat: it
sets both the stable marks' `"ttl":"1h"` (`RenderInput::longCache`) and the frozen prefix's expiry
(`PrefixNow::lifetimeS`, 300 s or 3,600 s; 1,800 s on OpenAI's gpt-5.6 and later), so the two never disagree; a change between turns moves the next
request's marks without rendering the frozen blocks afresh. Routine fires never set it (all their marks are 5
minutes). Its page row is a choice list (`e2SettingRows` adds the labels of its min and max and a hint as a sixth and
seventh element; a five-element row stays a number input). The assistant reads it in `device.status` `cfg.cacheMin`
and sets it through `device.control` config `cacheMin` (`device.config.cacheMin`, owner writing now, engine-2
images only); the hosted daemon has the web field and the same default, no knob. Lane E2-PHO1 adds the photo
budget (`photosInView`, NVS `e2PhotosView`, field `e2_photos_in_view`, 2 to 6, default 6): the earlier photos an
inline head gets as images (`ChatBinding::viewCapNow` sets `ViewCapacity::earlierCount` and `earlierBytes` at each
turn); the assistant reads `cfg.photosInView` and sets `device.control` config `photosInView`
(`device.config.photosInView`, owner writing now). The hosted daemon keeps its own photo caps and shows no row. Lane E2-DRM1 adds the daily
check's suggestion of the lifetime that pays off (see "The daily check" below) and its switch (`suggest`, NVS
`e2SugOff`, field `e2_suggest`, on by default; the last row on the device's page only, `e2SettingRows(..., daily)`). The engine-1 round limit of 1 to 8 does not lower this ceiling (ruling 130
item 5). A head whose due mark is too small for both keeps the
summary and the recent part to half of what its due mark leaves beside the fixed part, the summary
yielding first. Max rounds and the hard time reach an attended turn as `TurnSetup::ceiling =
plain::ownerCeiling(settings)` (it only lowers RB-X3's limits; at the defaults nothing changes);
unattended turns keep their own ceilings. `plain::budgetView` gives /budget and the web page the
system prompt, the tools, the summary and the recent part in tokens beside the settings.

### Migration into the transcript and the re-entry rule

`lib/core/include/nimbus/orch/tx/migrate.h` (body `orch_tx_migrate.cpp`, lane RB-MG1a) moves
one chat's conversation from the old engine's store into `/mem/tx/<chatKey>/` when engine 2
starts, and brings it up to date at every later start. The old store (the day streams and
`/data/chatsum.txt`) is only read: the binding hands in a `RowSource` over the chat's rows and
the chat's FoldStore record (`OldFold`: the summary and its two pointers).

- Under the old summary's pointer (thru): one anchor note, then digest 0 covering it. Digest 0
  is one small-model call through the compaction driver (`plain::digest0Asker`: the old summary
  as one closed turn; a day digest that the first compaction then takes into the cumulative
  summary, its input built by `planSlice`, the summarizer text, the driver's own
  acceptance). It is kept only when it holds no path-like token, no figure that a tool row of
  those rows holds and no owner row does, and at most 768 B per day covered. Otherwise (no
  summarizer bound, two failed asks, or an answer refused) the old summary itself is digest 0
  (ruling 84 item 6, lane RB-H81): verbatim, at most 6,144 B (v5.1.2's summary cap), fenced and
  dated as the earlier engine's summary whose file paths and totals may be out of date, in digest
  parts of its day that fit the full digest block (what does not fit is named with the export
  file's path). It is also exported to `export-pre-v2/summary-<day>-<chatKey>.md`, an extra and
  never a replacement. Digest 0 is asked at most twice in all. The migration writes the head's
  default profile slug (`full`) to head.json when none is there.
- After the pointer: one import batch. Owner and assistant rows become text items (u with the
  row id in m, a), one turn per owner message, closed by an e item; tool, trace and log rows
  are not replayed. The newest rows that fit the import budget are imported (per head,
  `tx::importBudgetFor`: the head's full due mark H, clamped only by three quarters of the arena
  the restart fill reads it into; never a fixed figure, owner ruling 81; a migration with neither
  a head nor a budget is refused) and the older ones are named in the batch's note. The rows between the two old
  pointers are the oldest after thru, so the compaction driver folds them first.
- The re-entry rule: `migrated.json` records the newest row accounted for. A later start
  imports only the rows after it that engine 2 did not write (its own day-stream rows carry
  the tag `e2`), as one more batch behind one note: "[device] N turns between t1 and t2 were
  answered by the earlier engine; their tool work is not shown." A start with nothing new
  writes nothing.
- Whose a row is (lane E2-ALB1): every conversation row an engine-2 build stores says so, at the
  store's one door (`tx::engine2RowTags`). `e2`: nothing to import. `e2h`: held for the import, once: a
  person's message that a device line answered, or one the assistant sent to this chat from another
  conversation. The note counts the earlier engine's turns alone; a batch with nothing to tell has no
  note. A photo, a file or a Telegram voice row is decided by the message's own row after it. The
  microphone's row counts as engine 2's only when a later message of the person holds its words: the
  device stores the row when he speaks and the turn waits in memory, so a restart in between leaves the
  row alone, and it comes in once. The import runs in a chat's first conversation only: after the chat's first /clear, a
  held message (his, or one sent there from another conversation) is not brought in; `search` finds it,
  under the label "before /clear". Rows stored by
  v6.1.0 or before have no `e2h`: those since the last start are imported once more under the old
  line at the first start after the update, and the lines already in a conversation stay in it until a
  compaction folds them.
- Resumable at every step: each step is planned into `migrated.json` (temp and rename, crc)
  before it acts, and its items are regenerated from the plan and compared line for line with
  what the segments hold, so a reset at any write goes on after the last stored line and never
  stores a row twice. A refused write or allocation stops the step with a status; the next
  call goes on. The binding runs the migration before the chat's engine opens its log and lets
  the engine store only after it answered Done.
- `dryRun` reports counts and anomaly classes only (rows, conversation and tool rows, days,
  rows under the pointer and between the pointers, rows to import and to name), and writes
  and asks nothing.
- The device binding (lane E2-MIG): `plain::ChatBinding::boot` runs `migrate` at every boot of
  a chat through its `oldEngine` hook, before the engine opens the log. The rows come from the
  episodic store's forward query (`tx::EpisodicRowSource`, `tx/old_engine.h`, pages of 64 rows
  under the card lock), the old summary from `/data/chatsum.txt`, read only. A chat's first
  start waits until the episodic index is complete (at most 10 minutes after the boot). A
  message that arrives meanwhile is kept, not turned away (lane E2-FIX13, `plain/waiting.h`): it
  goes into the chat's list on the card (`/mem/tx/<chat>.wait.json`, written before the person
  is told anything) and the person gets one line per chat saying it is answered when the reading
  is done. When the wait ends, the poll task answers the kept messages in arrival order, each
  once: a restart keeps the list, and a message the transcript already holds is not answered
  again. A later message to that chat joins the end of the list. Nothing is stored for the chat until the import
  answered Done: until then it runs from RAM (the person is told each turn) and the import is
  tried again before each turn; the RAM turns follow the imported history once, in order. A
  transcript an earlier build stored with no marker gets the whole first import after its items
  (lane E2-FIX2B, P3). A fold pointer at a row engine 2 wrote (an earlier build's mirror) is not
  taken as the old engine's, and that record is put back once from the copy at
  `/mem/tx-pre-e2/chatsum.txt`, made once from the record as the old engine left it. The old engine's active standing rules
  become pinned rule notes (`rule-p<id>`), recorded in `/data/notes/rules_import.txt` and kept in step with the
  rules file at each start and each save of a rule. A copy that was changed or removed on engine 2 stays as it is
  while its rule does; a rule that is gone takes its copy along (below, "A rule's copy in the notes").

### Request composition and the text catalog

Every model-facing string of engine 2 lives in `lib/harness/include/nimbus/harness/plain/texts.h`,
in one namespace per class (core, device notes, stubs, tool results, probe, summarizer, tool
descriptions). `tools/release_gate/gen_model_text_catalog.py` extracts them into
`test/golden/model_text_catalog.txt` with a byte ceiling per class (PRD section 4), and the
no-prompt-patch gate fails any change to a class without a ledger entry. A plain engine file
holds no prose of its own.

`lib/harness/src/plain_request.cpp` composes a request from `plain::RequestFacts`:

- `composeSystem` writes the three system blocks. The core (at most 3,072 B) is identity
  and channel, time zone, how to work, what you see, outside content, the recall line, the
  model line and the tools index (at most 512 B). No paragraph names a use case: what a
  person tracks and how is their own note or skill (ruling 41). The notes block is the skills index (at most 1,024 B, whole lines, with a
  true count of the rest) and the pinned notes (at most 4,096 B, whole lines, so core and
  notes stay within 8,192 B), then the skills marked to ride every message in their own room of
  4,096 B (whole skills; one that does not fit is listed), so the system part stays within 12,288 B. The digests block is the digest block and the recent-files
  list. There is no clock in it: every message carries its own send time.
- `toolManifest` lists the always-on tools in one fixed order for every device and person:
  read_file, write_file, append_file, edit_file, list_files, note, search, web_search, view,
  send, schedule, calc, agent_start, then `more` (13 plus more). A tool is listed only when it
  is registered, always on in the class table and callable by the caller, at most 14 tools in
  10,240 B. delete_file is declared in `texts.h` too (`kBehindMore`) and listed behind more. write_file's schema states its host's content cap
  (12,000 B, or 4,096 B on a 60 s host).
- A sentence that names a tool appears only when that caller can call the tool
  (`uncallableNames`), so a guest is never told to schedule.
- The same facts give the same bytes: nothing else is read (no turn number, round, clock or
  taint, nor what caused the turn), and each fact moves only its own block, so the provider's cache keeps hitting.
- A refused allocation fails the call with `TooLarge` and every output empty, so no partial
  system text or tools array is ever sent (ruling 30).

#### Every turn of a chat starts with the same bytes (lane E2-CCH2)

A provider charges little for what it has read a few minutes ago, but only up to the first byte that differs. The order
is effort and tools, system text, then the messages. So what stands ahead of the messages follows the person, never what
caused the turn:

- **Tools, core, notes and effort.** A sub-agent's report, a wake-up and a reminder answered in the chat are offered
  what the owner's own message is offered: `ToolRegistry::offeredTo` asks the caller's own row
  (`setListingRule`, installed by `installActionRules` and by the hosted `installAccess`), and the connector line, the
  connector tools and the open questions stand in every turn of his chat. What is closed to such a turn is refused at
  the call by the access rules, which read the turn in flight. `more` lists what the turn may call now. One device note
  behind the turn's own text says what is closed (`kClosedHere`, `ChatMessage::closed`: both hosts set it for a turn with
  a class of the unattended policy; a hosted report has none). `search` and the recall pass that sentence by
  (`SearchDeps::unsearched`): its words are common ones, and it stands behind every such turn.
- **A refused try is no news for the person** (`TurnCtx::closed`, `plain_truth.cpp` `effect`). A list counts as a read, in
  every turn: it earns no line, and the reply check sees it. In a turn that is closed, and in a report on the hosted twin
  too, a change that did not go through is named without the device's reason: "Note: the file change in this reply did not
  go through". That line comes when the reply check says the reply claims it, and always where the check cannot be
  asked: in a report, after outside content, and on a head without one (every head but a direct Claude). In a closed turn
  a text the head tried to send to this chat is left out when the reply has words; a hosted report may send, so there it
  is named. A stub's text is never a reason, in any turn.
- **A wake-up or a reminder in the chat thinks at the chat's effort**, not at low. It may think more, which is billed as
  output; a routine's or a wake-up's own run (`fireSetup`) shares nothing with the chat and stays at low.
- **A file that changed outside the conversation** (the web page, another chat, a routine) is told once, with the turn's
  own ones when both changed in it, and with every file when the clock moved by an hour, in one device
  note behind the message that first sees it: "[device] Recent files, new or changed: ..." (`outsideFiles`,
  `tellFiles`). The list ahead of the conversation stays as it was sent. It is made anew when the provider's cache is
  gone anyway, when a listed file was deleted there, at a compaction, at `/clear`, and when the note would pass 512 B.
- **What still makes the provider read the whole conversation anew:** a compaction, `/clear`, another model, a listed file
  deleted or a rule, a pinned note or a skill changed outside the conversation, a pinned note the assistant itself removed
  or edited, an open question that was asked, a changed setting (voice, time
  zone, a connector), a tool that opens or closes.
- **A connector that the provider itself runs** (mail or a calendar on a Claude or an OpenAI head: `mcp_toolset`, `mcp`)
  is left out of a report's turn, because the provider would use it without asking the device. The tools of such a turn
  are then other ones, so an owner with such a connector on his head still pays for the whole conversation at every
  report; only his next message can read what his last one stored. A wake-up or a reminder in the chat carries it as his
  own message there does, whatever his routine switch says, except one whose entry was set for another person's chat
  after outside content: that one carries nothing the provider runs (`ChatBinding::connectorRide`). One that is left out
  because its server is down (`kConnOut`) is named in every turn alike, so with that one alone a report costs nothing more.

A binding registers each always-on tool with the declared bytes,
`reg.add(d->name, d->description, handler, plain::declSchema(*d, shortHost))` with
`d = plain::toolDecl(name)`; the class table decides what is always on, so the tools index
never lists a tool that is also in the array. `test/test_plain_request` proves the ceilings
for every role and host on a synthetic Lumi-shaped state, that no use-case word reaches any
text a model sees, and
writes the measured figures to `test/golden/plain_prompt_core.txt`, which
`tools/release_gate/check_plain_ceilings.py` gates.

### Plain file tools and reserved paths

`read_file`, `write_file`, `append_file`, `edit_file` and `list_files` are a library
(`lib/core/include/nimbus/orch/file_tools.h`, `path_rules.h`); a binding supplies the card
through `FileToolsIo` and registers the tools with the manifest's descriptions and schemas.
Each does what its name says:

- `read_file(path, offset, limit)` returns `<path> size=<B> lines=<n> sha8=<8 hex> bytes <a>-<b>`,
  a line break, exactly bytes `a` to `b`, and `next_offset=<b>` on its own line when more
  remains. A `limit` under 2,048 B (`kFileReadFloor`) reads as 2,048 B, filtered or plain,
  and the head says so (`(limit 2048 B here)`); a limit over the read cap is held to the cap
  the same way. Following `next_offset` rebuilds the file byte for byte at every read cap; a cut
  falls after a line end when one sits in the page's second half, else on a UTF-8 boundary.
- `write_file(path, content, if_exists)` creates a file; an existing one is replaced only with
  `if_exists=replace`. `append_file(path, text)` only appends. `edit_file(path, old, new, all)`
  replaces exact text; zero matches, or several without `all=true`, are errors. Every write
  states what changed (size, `sha8`, the bytes replaced or added).
- `list_files(prefix, after)` lists newest first, 40 at a time, and ends with `more: N`.
- An argument the tool does not take is an error naming the ones it does; nothing is written.

A path is exactly the store's two segments, `project/name`. A leading `/`, an empty segment,
`.`, `..` or a third segment is an error; inside a segment each character the store or FAT
refuses is replaced one for one (a Latin-1 letter folds to ASCII), and an over-long name
keeps its extension and gains an 8-hex hash. Results state the stored path. Reserved paths
(matched without letter case): `skills/<id>.md` reads the approved skill and `skill_save`
writes it; `export-pre-v2/*` is the read-only export the migration wrote; `inbox/*` and
`agents/*` are written by the device and agent jobs. A write there names the tool that owns
it. A path is reserved only because something other than the file tools writes it: a log or
table the person keeps, in any project, is an ordinary file. Ownership, shared files and the
per-person byte quota hold for every tool (`test/test_file_tools`).

Card time: every raw card op runs inside one `FileToolsIo::locked()` hold, holding at most
one op: reads take 8 KB per hold, part-file writes 4 KB, an append one op of at most the
content cap (12,000 B), the swap shares the commit hold with the index entry update, and
the index rewrite has a hold of its own. No hold carries the room check, the write, the
rename and the index rewrite together, which is what took `files::saveText` to 162 ms.

### General file aids (library)

Tracking of any kind lives in ordinary CSV files the owner keeps. Three general aids make
that reliable on small models; they are one library for both engines and nimbusd
(`lib/core/include/nimbus/orch/file_aids.h`), and the bindings only move bytes, so every host
gives the same result text for the same file:

- A CSV scan behind `read_file` `column`/`from`/`to`. A row matches when its field is in
  the range (numbers compare as exact decimals; otherwise by prefix, so `2026-11-19` is a day,
  `2026-11` a month, and a key of another form is "not compared", never quietly out of range).
  It totals nothing: ruling 95 removed `sum` (a figure over part of the rows was read as the
  whole total), so the model adds the rows with `calc`. The result is a plain read of the
  selected rows (ruling 97): the same head as a plain read of the file (its bytes a-b), the
  header in the part that holds it and the rows as stored, in file order, and `next_offset`
  (a file byte) when a selected row follows; nothing is said about the other rows. A row is
  left out only when its key reads and is out of range on one line; a row that does not parse
  (a wrong field count, a key of another form or blank, a record over 8 KB, shown as its first
  8,192 B) is kept, since dropping it silently was the old trap. Comment and empty lines are
  never rows.
- A line pick behind `edit_file` `line`: the match that starts at that line and covers whole
  lines is the one replaced, so a stale number fails with the current match lines and never
  touches another row. Every result names the lines it changed, the lines that moved and where
  `old` still occurs. A removal (`new` empty) takes its line end.
- The facts an append states: a newline is written first when the file does not end in one,
  and an appended line identical to one of the file's last 64 lines is named (`; identical to
  line 41`); it is still appended.

No size cap: the scan and the edit read 4 KB per card call (one lock hold each) in bounded
working memory from `workingAlloc`; a refused block ends the call with a plain error and
changes nothing, and an edit swaps its part file in only when the second pass saw the file the
first pass planned on (`test/test_file_tools_csv`, `test_file_edit_line`,
`test_file_append_facts`).

The old engine's `files.read` and `files.edit` (device and nimbusd) run the same scan and
edit (`file_aids_e1.h`): `files.read` keeps `tail` and gains `column`, `from`, `to` (no
`sum`, no day total; a call that still sends `sum` is told it was not read); `files.edit` keeps its first-match
default, `count` and `all`, and gains `line` and the current line numbers. On the device the
scan gives the tool call's card lock up and takes it per 4 KB read
(`memory::withCardReleased`); the shared fixtures give `test/golden/file_aids_e1_results.txt`
on both hosts (`test_file_aids_e1`, `test_hosted_file_aids`).

## Extension points

- **New provider backend**: subclass `ManagedAgentAdapter` + one
  `adapter_factory` line + config entry. The head-turn side registers a
  `ProviderTurnFn`.
- **New tool**: `memory::registry().add(...)` - it surfaces automatically to
  the model (tool loop), the LAN MCP server (`POST /mcp`), and `/api/tools`.
  Give it a row in the class table (`lib/core/src/orch_tool_groups.cpp`: group and
  effect class), a taint row (`orch_tool_taint.cpp`) and an access rule
  (`orch_action_rules.cpp`); `test_tool_groups`, `test_tool_taint` and
  `test_action_rules` fail a registered name without them.
  A tool whose handler waits on the network must be listed in
  `nimbus::sys::toolWaitsOnNetwork` (`lib/core/include/nimbus/sys/web_guard.h`; a
  connected tool server's `mcp.*` tools are covered by their prefix): the dispatcher
  then runs it outside its card lock and the LAN endpoint refuses it.
  `test_web_guard` fails a registration that calls a network seam without the entry.
- **Hooks**: fill a slot in the `Hooks` struct at `begin()` - observers only;
  they must never block or mutate the turn.
- **Skills**: `skill.list`/`skill.get` capsules; SD-stored dynamic skills under
  `/mem/skills/<id>/SKILL.md` inject at spawn via `Directive.skill`. Since
  v4.0.0 the model can also WRITE them (`skill.save`/`skill.delete`): the device
  stamps origin and approval itself, an agent-written capsule stays inert until
  the owner approves it (web or Telegram `/skill approve <id>`), and built-in
  ids cannot be shadowed. Approval is asynchronous by design - a skill saved
  during a run is an investment in future runs, never a step in the current one.
  Since v4.1 every capsule may carry a one-line `desc:` in its front matter, and
  the assistant sees an ambient `[SKILLS]` index (id + description) in every
  turn - it reads the matching playbook with `skill.get` before starting a task
  the index covers, so recipes live in editable skills instead of prompt text.
  Built-ins ship a default description; an SD capsule with the same id
  overrides it (recipe fixes never need a firmware update).

## Invariants that must never regress

1. Turn contract (`orch_schema.h`) and `/api/*` are additive-only - the schema
   golden (`test/test_harness_goldens`) enforces this for the turn contract.
2. No retry/failover after any tool executed in a turn (side-effect replay).
3. Recall, synthesis, and the tool loop are fail-open - a memory/provider
   failure degrades the turn, never crashes or restarts the device.
4. `takeFreshResults` is the single reset point of the synthesis clock.
5. Steady-state internal-SRAM footprint does not grow: big buffers go
   through `Platform::allocLarge` (PSRAM) or stay on the device side.

## The daily check (engine 2, lane E2-DRM1)

Engine 2 has no nightly dream (the 03:30 memory dream and `/data/dream.json` are engine 1's; an inherited `dream`
record fires into `fireEntry` and does nothing). Its daily check of the cache lifetime runs in daytime from
`pollJobs` on tg_poll (`src/agent/cache_tips_device.cpp` over the pure `lib/core` `nimbus/orch/cache_tips.h`, test
`test_cache_tips`). It makes no model call and never writes a setting: the owner applies a suggestion himself, on the
page or by asking the assistant (the existing `cacheMin` knob).

- The records: after every `turnFor` turn on an Anthropic-dialect binding that its own head answered (at least one
  request answered, `TurnOutcome::rounds`, and no switch: a stand-in turn, a fail-over or router-ladder answer and a
  turn whose every request failed refreshed nothing and leave no record), one 20 B record:
  start, duration, a 32-bit chat hash, a 16-bit hash of the head's provider and model, the first request's cached
  prefix and read part (`plain::TurnOutcome::first`, set by `PlainEngine::noteFirst` when `cleanFirstRequest`:
  the turn's first exchange, sent once, no ladder rung, no photo or file reference left out, no fail-over, no switch,
  stable marks), the lifetime in force (latched for every record, clean or not) and whether it counts. Only a person's
  message (`Trigger::Owner`) with a clean first request counts; every other turn that used the chat's cache (routine and wake-up
  fires in the chat through `chatFireTurn`, sub-agent reports through `deliverReports`, resumes, a resent first
  request) is a touch: the next counted turn's gap is measured from it. Between two counted turns of a chat only the
  newest touch is kept. A RAM ring of 512 (about 10 KB in `/data/cache_use.bin`), written whole at most once an hour
  and at the check: a power cut loses at most an hour. No text and no chat id are kept. With the switch off nothing is
  recorded or written and the file is deleted.
- The analysis: the last 14 days, the current head model's records only; a counted turn's gap is from the end of the
  same chat's and model's previous request. Warm edges keep the engine's 30 s margin (`tx::kColdGapS` 270 for 300;
  3,570 for 3,600). Both lifetimes write the turn's own new blocks under the moving mark at the 5-minute price; at a
  warm gap the rest is read under both; after a longer gap 5 minutes writes it all at the 5-minute price; 1 hour, up
  to 3,570 s, reads the prefix up to the previous turn's stable mark and writes the rest at the 1-hour price, beyond
  that writes it all at the 1-hour price. The own blocks are known only from a warm read (the part written past it);
  otherwise they are charged with the rest. A request carries at most 20 blocks back to a mark (Anthropic's lookback);
  a turn with more tool blocks after the stable mark reads less than the model says, under both lifetimes. A counted
  turn that read under a tenth of its prefix on a gap warm under the lifetime it ran, with no setting change since the
  previous request, had its prefix rewritten for another reason (a compaction) and is left out. Every day is priced
  at the head's current price (`orch::priceOf`); a head with no cache price says nothing.
- Approximations: the 1-hour mid-gap credit reads the previous turn's prefix including its own user message, a slight
  bias toward the 1-hour tip of about one message per turn; a compaction or /clear just before a counted turn after a
  long gap cannot be told from a plain cold start (both write the whole prefix under both lifetimes).
- Enough data: 30 counted turns spanning at least 2 days over at least 3 local days; the monthly figures are
  extrapolated by that span. A suggestion saves at least 1.00 USD a month AND 10.0 percent of the cache cost under the
  setting in force, never names the setting in force, and is followed by 30 days of quiet, also after the owner
  changed the lifetime himself (`/data/cache_tips.txt`: `cool`, `seen`).
- When: once a calendar day, 09:00 to 21:00 local, not in a turn, 10 minutes after the last turn ended (a start counts
  as activity), with the clock set. The line goes through `notice::toOwner` first; the cool-off is saved only once it
  went (a refused send uses nothing up; a restart between the two sends it once more, and since "checked today" is
  RAM only, that repeat comes the same day about 10 minutes after the restart, at the next quiet minute). A day with no
  quiet minute, no owner chat or the switch off sends nothing and uses nothing up.
- `device.status` carries `dailyCheck` (the last check of this boot: day number, enough data, counted turns, days
  covered, both monthly figures in micro-USD, the tip, whether it went out; `{"off":true}` with the switch off);
  `cfg.suggest` is the switch. Test builds: `CACHETIPS DRILL <turns> <gap seconds>` records that many person turns of
  the owner chat through the product recorder and runs one check (the hours and quiet gate skipped).
