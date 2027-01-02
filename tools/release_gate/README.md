# The release gate

A firmware release candidate does not ship until this gate is green. It exists
because of the 2026-08-24 incident day, when a single release put a white screen,
a universal tunnel 502, a rotated touch surface, and reconnect flapping in front
of customers at once. Every one of those failure classes now has a test that
fails on the pre-fix build and passes on the fixed one, so the gate catches the
bug before the release, not the customer after it.

Cost is not a reason to skip a leg. Real flashes, real relay traffic, and a human
looking at the glass are all in scope.

## What each leg catches

| Failure class (2026-08-24) | Gate leg | Where |
|---|---|---|
| White screen, pixels never reach the glass (CUM-167) | driver-pin check + ELF e-paper check + on-hardware render-to-glass with a human glance | `check_driver_pin.py`, `check_elf_symbols.py`, `tests/hil/test_l29_release_gate.py::TestRenderToGlass` |
| Device tunnel serves a 502 for every request (CUM-173) | CLOUDLOOP serves the local page, plus the cloud connected-device-5xx interstitial | `tests/hil/test_l29_release_gate.py::TestTunnelLoopback`, cumulo `e2e/release-gate-tunnel-502.e2e.test.ts` |
| Touch rotated 180 (CUM-160) | injected tap mapping + physical tap under an adversarial flip | `tests/hil/test_l29_release_gate.py::TestTouchCorrectness` |
| Watchdog starvation / tunnel-slot reset (N15) | HANG must trip the task watchdog and reboot | `tests/hil/test_l29_release_gate.py::TestCrashLoopResilience` |
| Reconnect flapping under relay restarts | reconnect-storm resilience | cumulo `e2e/release-gate-reconnect-storm.e2e.test.ts` |
| Bad OTA image boot-loops | OTASIM bad image rolls back within the boot-guard budget | `tests/hil/test_l29_release_gate.py::TestOtaRollback` |
| Panel-heal stops re-arming a slept panel (CUM-231) | past the trust window the panel is re-armed unconditionally; `healthy()` never gates it | `test/test_panel_heal`, `test/test_panel_health` |
| Settings lost across an update (CUM-237) | the OTA flow writes only its own bookkeeping keys, never an owner's Wi-Fi / provider key / touch cal / theme | `check_ota_preserves_nvs.py`, plus the provision -> OTA -> power-cycle -> read-NVS bench leg |
| N7 internal-SRAM win regressed (CUM-24) | the Telegram `tg_poll` TLS staging buffers stay PSRAM pointer handles, not inline internal `.bss` (the ~6.7 KB win merged as 2598499) | `check_sram_staging.py`, `test_sram_staging.py` |
| Static internal RAM grows silently release to release (v4.5.14 grew it 4.5 KB, found only by a bench A/B) | `.dram0.bss` + `.dram0.data` of each of the four release images at or under its recorded ceiling (the v4.5.15 image plus 1 KB; the baseline in the report is the last measured tree); raising a ceiling needs a bench heap A/B | `check_static_dram.py`, `static_dram_ceilings.json`, `test_static_dram.py`; engine-2 rows: baseline plus 2,048 B of room, and a lane's growth must be declared as `static_dram_bytes` in its `image_budget.d/<lane>.json` (ruling 121) or it fails under the ceiling too |
| The Telegram poll task (`tg_poll`, which runs the whole turn) runs out of stack: Lumi logged 936 B of 24576 left after a voice note that made a routine (8 Nov 2026), and the 29 Oct crash 2419bf4a aborted on that task | the worst case of every chain from the task entry, read from the built image (every function's `entry` frame, direct and long calls, std::function, virtual and configured indirect calls, declared recursion depths, the stack's fixed costs), and of each named path (turn start, head round, the 64-level reply parse, each tool, STT, media, OTA, archive): each must leave at least 4096 B of 24576 free. Every resolution, recursion bound and pruned call says why in `tg_poll_stack.json` or a lane's fragment in `tg_poll_stack.d/` (a fragment only adds rows); an undeclared cycle or a VLA fails. Method and tables: `coverage/STACK-2026-11.md`; what an engine-2 image's reader does not follow, and what hangs behind each: `coverage/STACK-2026-12-CALLBACKS.md` | `check_tg_poll_stack.py`, `tg_poll_stack.json`, `test_tg_poll_stack.py` (runs the gate on a built esp32s3-cyd image); on an engine-2 image a path under the PRD's 6,000 B target passes with a WARN line, and a warning or failure prints the deepest chain and its largest frames even with `--quiet` |
| A new `thread_local` grows the thread-local block, which FreeRTOS takes off every task's stack rounded up to 16 B, the framework's 1 KB tasks included: lane E2-M1's one 4-byte count grew it 0x10 to 0x14 (32 B after rounding) and Notifier mode crash-looped at boot on the ipc0 stack canary (15 Dec 2026) | the source half (`--sources`, CI's gate-logic job and run_gate): the thread_local, __thread and _Thread_local declarations in src/, lib/ and include/ define each known name exactly once (t_grant and t_turnRole, 1-byte enums; t_cardReads and t_pin, 4 B: 10 B of data padded to 16 B; an extern declaration beside one is allowed) and nothing else; the image half: `_thread_local_end - _thread_local_start` (the toolchain's nm) at or under 16 B on each ELF just built by checks.yml's build job, release.yml's per-variant loop and tools/build_all.sh (every row, flag rows included), and in run_gate on the images its gates require (`REQUIRED_IMAGES`), each built from HEAD (the image gate's rule); missing symbols, a missing or stale image fail | `check_tls_block.py`, `test_tls_block.py` |
| A log line, a file touch or a blocking call inside a spinlock: newlib aborts at a raised interrupt level, so one such line restarts the device (the abort of the 29 Oct 2026 crash: the `devsink: lights` line under the config lock, confirmed by decoding its frames against the matching v4.6.1 build, `evidence/crash-2419bf4a/DECODE.md`) | every critical section in `src/` and `lib/` is read, and a forbidden call written inside one fails, as does one that makes or grows a memory block (a `push_back`, a `String` built or added to: the allocator has its own lock). It reads the section's own text and does not follow calls, and it misses a text set from an expression or a getter (`g_text = a + b;`, `g_text = b.c_str();`), an `auto` copy, a copied `std::vector` and a text that is a member | `check_critical_sections.py`, `test_critical_sections.py` |
| A worker task that deletes itself: the idle task cleans it up on its 1 KB stack, where a socket user's thread-local clean-up and an interrupt overflowed IDLE0 (crash c1efeadf, 14 Dec 2026) | any vTaskDelete outside `src/sys/task_reaper.cpp` and any pthread or std::thread task fail; best effort (text): a task function (every xTaskCreate form, routeOtaJob) that is not a plain name defined in its file, has a return of its own, or neither ends with `endThisTask();` nor loops for ever; a returning task function also aborts at run time by the port's own check (vPortTaskWrapper) | `check_task_ends.py`, `test_check_task_ends.py` |
| A TLS connection that goes out without its host's name: no SNI and a certificate checked against an address, so every CDN-fronted provider refuses the handshake (main from lane CRASH2 to lane SNI, Nov 2026: every provider exchange of the K01 soak failed at connect, and the soak still graded its turns ok) | every dial in `src/` and `lib/` is read: a TLS client is dialed only by `nimbus::net::connectSecure` (`connect(ip, port, host, nullptr, nullptr, nullptr)`) through `connectHost` in `src/sys/net_util.h`, whose `Client&` overloads are deleted, whose overloads and every `connectHost` argument use the WiFi type names (`WiFiClientSecure` / `WiFiClient`) and never the Network base names (`NetworkClient` / `NetworkClientSecure` are typedefs of the same classes and a `NetworkClient&` can hold a secure client), and whose `connectPlain` refuses any client that can carry TLS at compile time; the soak and HIL graders fail a turn whose reply is the device's failure notice | `check_tls_sni.py`, `test_tls_sni.py`, `test/test_tls_connect`, `tests/hil/test_soak_24h_host.py` |
| A storm the device feeds itself: the same message taken in again and again, a refusing provider asked again and again, a notice per attempt (the 19 and 21 Oct 2026 storms) | the storm-suite step: every storm leg passed on the candidate after its commit, and has a v4.5.13 control run | `check_storm_evidence.py`, `tests/hil/storm/`, `test_release_gate.py` |
| A release publishes a price file that is not the firmware's own price table (lane E2-PRC2), or a table row the generator cannot read is silently dropped | `tools/release/prices.txt` is byte for byte what `tools/release/gen_price_file.py` builds from `model_price_defaults.h`; a row it cannot read stops it | `check_price_file.py`, `test_check_price_file.py` |
| A release ships with no word to its owners, or a line the device would cut (owner decision D5) | one line per OTA release in `docs/release-notes/<tag>.txt`: present, one line, at most 95 bytes (the device's notes field), printable ASCII, no ticket numbers; release.yml checks it in its first job (tag-shape, before any build or publish; vn- image tags need none, -rcN tags may go without) and writes it into the manifest's `notes` (not covered by the signature); the tests check the current version.h on every push | `check_release_notes.py`, `test_release_notes.py` |
| New engine code costs bytes in every device image before it runs there: lib/core and lib/harness objects are loaded by the device link, and `--gc-sections` keeps the unwind tables (`.eh_frame`) of an unreferenced object (RB-B0a's first tip was 280 B larger for two stub objects; an engine-2 image drops those tables too since lane E2-SIZ2, `tools/unwind_tables.py`) | every device env runs `tools/engine_filter.py`, which drops each file in `tools/engine/engine2_only.txt` from an engine-1 build; the gate fails on a lib/core `orch_tx_*`, lib/harness `plain_*` or `providers/plain_wire_*` source that is not on the list, a stale entry, an env without the hook, or a built device `firmware.map` that names an object of the other engine (engine-2 envs are checked against `engine1_only.txt`) | `check_engine_filter.py`, `test_check_engine_filter.py`, `tools/test_engine_filter.py` |
| Engine-1 code in an engine-2 image (PRD section 10: never both engines in an image), or an old-engine tool registered on engine 2 (lane RB-I0) | `check_elf_symbols.py --engine1-absent` reads each built `*-e2` ELF and fails on any symbol of `tools/engine/e1_symbols.txt` (generated by `tools/engine/gen_e1_symbols.py`: the strong globals of the `engine1_only.txt` objects, less the seam interface both seams define); `tools/engine/list_tool_registrations.py --check` fails on a tool registration in a neutral device file outside the engine-1 guard; run_gate requires `esp32s3-cyd-e2` built | `check_elf_symbols.py`, `tools/engine/list_tool_registrations.py`, `test_engine2_build.py` |
| A test build's crash switch ships in a release image | the ELF scan for the test console's crash switches runs on all four release images (even with `--identity-only`), behind the source guard that keeps every use inside `#ifdef NIMBUS_TEST` | `check_elf_symbols.py`, `test_panic_guard.py`, `test_release_gate.py` (workflow wiring) |
| An owner-visible failure from the 28 Oct - 4 Nov window ships again (v5.0.0 launch gate, LAUNCH-5.0.0 ruling 4 Nov 20:20Z) | the owner-issues register (`coverage/OWNER-ISSUES-REGISTER.md`) must name only guards that exist (every `oir_*` id a RUN_TEST in `test/test_owner_regressions`, every suite id a real suite, the EXPECTED-FAIL roster equal to the suite's skipping tests), and a full live run of `tests/evals/owner_regressions` on the exact candidate sha must exist on disk with every hard row at its threshold on the gate models and no row regressed vs the previous candidate; a stale EXPECTED-FAIL (an xfail row that passed, or a skip in the candidate's native log) blocks too | `check_owner_regressions.py`, `test_owner_regressions.py`, `test/test_owner_regressions`, `tests/evals/owner_regressions` |
| The conversation summary switches itself off and stays off (Lumi, 2 to 15 Nov 2026: three failed folds paused it for 13 days) | the fold sources never set a pause, never return a thrash pause and carry no "summaries are paused" copy; the daily cap, the alert day and the queued manual requests live in one device-wide file (`/data/fold_ctl.txt`, the hosted sibling) with `paidDay`, `paidCount`, `lastAlertDay`, `manualPendingChat`, `fwAtLastFail`; every fold-blob fixture reads under the v5.1.1 parser with pause and failures 0 for a candidate blob (a rollback never starts paused) and fits 64 KB. The candidate blobs include the files the offline fold replays left (`tests/evals/owner_regressions/run_offline.py blob`) | `check_fold_health.py`, `test_fold_health.py`, `test/support/fixtures/fold_blob_*.txt` |
| A head's request budget leaves its bounds, a round or an output cap no longer fits its read window, or a budget field drops under v5.1.1 (the 15 Nov 2026 history fix raised every budget from one formula) | every table of the generated `docs/reference/request-budgets.md` against `test/support/fixtures/budgets_v5_1_1.json`: coverage of every recorded model, the 100,000 token clamp, the window and floor bounds, the worst round and each cap's round inside the read window (no upload or pacing on a Virtual Nimbus; the cap columns are the wire's fittedCap, and a floor head's cap raised to minFinal is v5.1.1's and exempt), no field below v5.1.1, the protocol's derived fields, the fold trigger (never under 24 KB), every routed head on the 85,000 B floor while `kRoutedBudgetLift` is false, and every head with the tool loop off (one prompt string: Mistral, Z.ai, custom, routed Mistral or Z.ai) sized from `kFlatPromptBytes` with v5.1.1's history window, fold slice, rows and 48 KB trigger exactly and the Bytes of its row above. A table under an unknown heading or a renamed column fails | `check_budget_table.py`, `test_budget_table.py` |

## At merge time

`merge_static_dram.py` runs the static DRAM check on the images a battery just built, so growth
fails at the merge instead of on the release tag. A required image that is missing, or that another
commit built (the build id inside it says which), fails. Run it after the device builds, in the
same tree. Its last line is `STATIC DRAM GREEN` or `STATIC DRAM RED`.

## Rebuild merge gates

Three standalone checks for the harness rebuild's merges (PRD section 10). Each ends in a
GREEN or RED marker line and exits 0 or 1; each has counter-tests in its `test_*.py`.

```
python3 tools/release_gate/check_image_size.py --lane RB-X          # image allowance: IMAGE ALLOWANCE GREEN|RED
python3 tools/release_gate/check_pending_roster.py --native-log LOG  # pending roster: PENDING ROSTER GREEN|RED
python3 tools/release_gate/check_lane_files.py [--declared PR_BODY.md]   # lane files: LANE FILES GREEN|RED
```

- Image allowance: the lane's code-byte growth against `image_baseline.json` stays inside
  `image_budget.d/<lane>.json` (see its README; no file: 0 B on engine 1, 8,192 B on an
  engine-2 env); the docs pack (its packed bodies and tables) is measured from the ELF and counted apart. After each merge,
  `--record-baseline` on the merged build. Without `--lane` the lane is read from a
  `lane/<LANE>` branch. Every run also holds the release floor: a product image (esp32s3,
  esp32s3-cyd, -35, -40 and their -e2 twins) fails under 300,000 B free in its slot (150,000 B on an engine-1 image) and
  warns under 400,000 B, and prints one table (env, image, free, change against the
  baseline, the allowance that explains it).
- Image projection (lane E2-GATE): `image_projection.py A.map B.map [--bin B.bin]` prints
  the flash bytes per object, per folder and per feature group (`parity_groups.json`) of two
  linker maps, the engine-1 feature code not yet in the engine-2 image, and the engine-2
  image with every returning group at engine-1 size. A parity lane runs it before it starts
  (`--group <name>`: what its feature weighs) and after it lands (before and after engine-2
  maps: what it added). `tools/build_all.sh` prints it for the Freenove pair.
- Pending roster: the tests a native run ignores are exactly `test/pending_roster.txt`, each
  reporting `PENDING RB-<lane>`, and the roster only shrinks against the merge base.
- Lane files: the branch changes only files of its entry in `tools/engine/owners.json`.
  `--overlaps` lists paths two lanes own; `--check-plan PLAN.json` checks the table covers the plan.

## The no-prompt-patch rule (RB-B5)

A fix may not add prompt text, a guard, or an instruction inside a tool result (PRD section 11).
Two host checks enforce it over every model-facing string; both run in `run_gate.py`'s host checks
and, through their tests, in `pytest tools/release_gate`.

```
python3 tools/release_gate/gen_model_text_catalog.py [--write | --summary]   # MODEL TEXT CATALOG GREEN|RED
python3 tools/release_gate/check_no_prompt_patch.py [--base REF]             # NO PROMPT PATCH GREEN|RED
python3 tools/release_gate/check_tool_result_imperatives.py [--base REF]     # TOOL RESULT IMPERATIVES GREEN|RED
```

- The generator extracts the text into `test/golden/model_text_catalog_e1.txt` (engine 1: the prose
  literals of the files it lists, by class) and, once `plain/texts.h` exists,
  `test/golden/model_text_catalog.txt` (engine 2: by namespace), each class with a byte ceiling.
  A literal inside a `ToolResult::ok`/`fail` call is a tool result and a registration's
  description or schema a tool description, in any listed file. A file that builds a tool result
  or registers a tool must be listed, and a listed file that is gone fails until the list drops it.
- The gate fails a stale golden, a class over its ceiling, and any change to a class's text without
  its entry in `coverage/PROMPT-CHANGES.md` (the ledger: growth fails, a byte-neutral swap needs a
  red scenario id, the commit where it was red and the parity rates). With a git base (the merge
  base with rb-main or main, or `--base`) it also fails an edited merged entry, a remove entry
  that hides added text, a swap whose `red_at` is not a commit, a file dropped from the list while
  it exists, and a new file under `lib/`, `src/` or `nimbusd/src/` with prose literals that is in
  no catalog (or in `NON_MODEL_FILES` with its reason). In a checkout with no history (GitHub's
  shallow clone) those history checks are skipped; elsewhere a missing base fails.
- Planned work (ruling 18): a ledger entry of kind `spec` names a lane of the live plan and a PRD
  section, and may grow one class for one change. `check_no_prompt_patch.py --release`
  (`release_total_problems(root)`, for RB-R1) fails unless engine 1's total model-facing bytes are
  lower than the baseline total (`PROMPT TOTAL GREEN|RED`).
- When a release line is taken into the integration branch, the orchestrator re-measures the
  baseline with `gen_model_text_catalog.py --rebaseline "<why>"` (golden, `E1_BASELINE`, the
  ledger's baseline table and a re-baseline record); see `coverage/PROMPT-CHANGES.md`.
- The lint fails a tool result or error template that gives the model an order; engine 1's existing
  ones are listed in the ledger's imperative baseline, which only shrinks.

## Running it

The tg_poll stack budget, on a built image (needs the PlatformIO Xtensa toolchain and ROM ELF,
which `pio run` installs; about 80 s per image):

```
python3 tools/release_gate/check_tg_poll_stack.py                        # .pio/build/esp32s3-cyd (+ esp32s3 if built)
python3 tools/release_gate/check_tg_poll_stack.py --elf <firmware.elf> --report out.md
python3 tools/release_gate/check_tg_poll_stack.py --elf <older.elf> --sources <checkout of its commit>
```

An image built from another commit needs `--sources`: virtual calls are resolved from the
source line the compiler saw, so reading today's files for an older image resolves them
wrongly. Where `.debug_aranges` misleads addr2line, inline chains come from GDB
(tool-xtensa-esp-elf-gdb, which the platform installs with the toolchain); if such a chain
is needed and GDB is missing, the gate fails instead of resolving calls from a wrong chain.

Host checks (run in CI, fast):

```
python3 tools/release_gate/run_gate.py --host-only     # exit 1 blocks the release
python3 -m pytest tools/release_gate                   # tests the gate logic itself
python3 tests/release_gate/run_host_legs.py            # one verdict across every host leg
```

`tests/release_gate/run_host_legs.py` aggregates the host unit legs (white-screen,
touch, boot-loop) and the source-guard checks into a single PASS/FAIL, and
`tests/release_gate/MANIFEST.md` maps every failure class to its host or bench leg
with the exact bench procedure.

Storm-suite step (the storm legs' evidence for this release candidate; no network):

```
python3 tools/release_gate/run_gate.py --storm-evidence <dir> --candidate <sha>
python3 tools/release_gate/check_storm_evidence.py --evidence <dir> --candidate <sha>   # the step alone
```

It fails the gate when any of the eight legs has no run on the candidate, only runs older
than the candidate's commit, a newest run that did not pass, or no run on the v4.5.13
control image. The legs, how to run one and where the evidence goes are in
`docs/testing-tiers.md` ("Storm tier").

Owner-regression step (v5.0.0 launch gate; the live suite needs provider keys, so it is
not part of the host checks - run it on the candidate and pass the sha):

```
python3 tests/evals/owner_regressions/run_eval.py run --sha <candidate sha>   # full live run, records under runs/<sha>/
python3 tools/release_gate/run_gate.py --candidate <sha> --native-log <battery log>   # blocks the tag unless the run is green
python3 tools/release_gate/check_owner_regressions.py --candidate <sha> [--previous <sha>] [--native-log <log>]   # the step alone
```

The static half (register/suite/gate-wiring consistency) runs with the host checks and in
`pytest tools/release_gate` on every push.

The owner-regression rows a live model cannot replay (the summary's own behavior: a planted
pause, a provider answering empty) run offline on a hosted instance with scripted answers, no
network and no keys; each waits the two-minute quiet bound in real time:

```
python3 tests/evals/owner_regressions/run_offline.py run          # PASS or FAIL per row, records under runs/offline/<sha>/
python3 tools/release_gate/check_fold_health.py                   # the fold health step alone
python3 tools/release_gate/check_budget_table.py                  # the budget table step alone
```

Full battery (prints the exact hardware and cloud commands to run and paste):

```
python3 tools/release_gate/run_gate.py
```

The hardware legs need the bench and `--allow-hardware`; the render-to-glass and
physical-tap legs end in a recorded human confirmation. The cloud legs run in the
cumulo repo (`pnpm test`, `pnpm e2e`, the browser suite, and the post-deploy
staging smoke).

## Block condition (CUM-174 #6)

Do not cut a release tag or flash client devices until every section printed by
`run_gate.py` is green and pasted into the release record. The host checks fail
the build automatically; the hardware and cloud legs are an explicit checklist so
they cannot be silently skipped.

The driver-pin check passes once the firmware pins a driver off the white-screen
denylist (the tree pins v0.7.2). If a release candidate ever regresses the pin
back onto a denylisted version, the check fails the build - that is the gate doing
its job.
