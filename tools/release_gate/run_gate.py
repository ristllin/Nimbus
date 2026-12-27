#!/usr/bin/env python3
"""THE RELEASE GATE runner (firmware side).

Runs the host-checkable gates and prints the full release battery with the exact
commands a releaser must run and paste green. No firmware release tag is cut until
every section here is green (CUM-174 #6). The hardware and cloud sections cannot
run in CI, so they are printed as an explicit, non-skippable checklist rather than
silently omitted.

Usage:
    python3 tools/release_gate/run_gate.py            # host checks + print the battery
    python3 tools/release_gate/run_gate.py --host-only
    python3 tools/release_gate/run_gate.py --storm-evidence DIR --candidate SHA   # + the storm suite
    python3 tools/release_gate/run_gate.py --engine 2 --candidate SHA ...         # the engine-2 live legs
--engine 2 (lane E2-Z19, audit G76): the live legs read the engine-2 runs (owner regressions from
runs/<sha>/engine2, storm runs of the engine-2 image) and the gate prints the engine-2 rows of
tools/release_gate/e2_gate.json.
Exit 0 = host-checkable gates passed; exit 1 = a host gate failed (release blocked).
"""

from __future__ import annotations

import argparse
import os
import sys

# model_id_lint lives one level up in tools/.
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import check_budget_table
import check_card_recovery_wrap
import check_config_mapping
import check_critical_sections
import check_driver_pin
import check_e2_gate
import check_elf_symbols
import check_engine_filter
import check_fold_health
import check_image_size
import check_lwip_core_lock
import check_account_words
import check_notice_route
import check_task_ends
import check_no_domain_words  # tools/, on the path above
import check_no_harness_lines
import check_no_prompt_patch
import check_ota_preserves_nvs
import check_owner_regressions
import check_page_script
import check_plain_ceilings
import check_price_file
import check_prompt_ceiling
import check_release_notes
import check_router_release
import check_sram_staging
import check_static_dram
import check_storm_evidence
import check_test_console_guard
import check_tls_block
import check_tls_sni
import check_tg_poll_stack
import check_tool_result_imperatives
import model_id_lint

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "engine"))
import list_tool_registrations  # noqa: E402  (tools/engine)

# The engine-2 images every gate run requires (lane RB-I0): the Freenove CYD product image on engine 2,
# and (lane E2-Z4, audit G65) the classic board's product and test-console images on engine 2. Build
# them with the engine-1 images: pio run -e esp32s3-cyd-e2 -e esp32s3-e2 -e test-e2 (the other e2 envs
# are checked when built).
E2_REQUIRED = ("esp32s3-cyd-e2", "esp32s3-e2", "test-e2")
# The images this run's image gates require built (the engine filter's maps; lane E2-M1: the thread-local block is read
# on exactly these, each built from HEAD; every other env is read where it is built: checks.yml, release.yml,
# tools/build_all.sh).
REQUIRED_IMAGES = ("esp32s3", "esp32s3-cyd", *E2_REQUIRED)
E2_ENVS = ("esp32s3-e2", "esp32s3-cyd-e2", "esp32s3-cyd-35-e2", "esp32s3-cyd-40-e2", "test-e2", "test-cyd-e2")


def engine1_absent(argv: "list[str]") -> int:
    """check_elf_symbols --engine1-absent on every built engine-2 image; the required ones must be built."""
    rc = 0
    for env in E2_ENVS:
        elf = os.path.join(check_elf_symbols.REPO, ".pio", "build", env, "firmware.elf")
        if env not in E2_REQUIRED and not os.path.exists(elf):
            print(f"[gate:elf-symbols] {env}: not built here")
            continue
        rc |= check_elf_symbols.main(["--engine1-absent", "--elf", elf])
    return rc


HARDWARE_BATTERY = """\
HARDWARE (bench, --allow-hardware; paste the real output):
  # solide_s3 and freenove_s3 (Freenove CYD), per board family. The legs below drive the test console, which only
  # the test images carry; the production images are flashed by the onboarding gate and the final OTA. Check the
  # board by MAC first (tools/bench_guard.py list) and always name the port:
  pio run -e test     -t upload --upload-port <port>   # flash the release candidate (solide)
  pio run -e test-cyd -t upload --upload-port <port>   # flash the release candidate (freenove)
  # Render reaches the glass (CUM-167) - INCLUDES a mandatory human glance:
  pytest tests/hil/test_l29_release_gate.py -m hil --allow-hardware   # RenderToGlass, TouchCorrectness, CrashLoop, OTA
  # Device tunnel serves its own page, not a 502 (CUM-173):
  pytest tests/hil/test_l29_release_gate.py -m net --allow-hardware   # TunnelLoopback (CLOUDLOOP)
  # Full HIL battery on each board (the destructive fresh-device legs are DESELECTED here -
  # they factory-reset the board, so they carry the `destructive` marker, not `hil`):
  pytest tests/hil -m "hil and not manual and not destructive"  --allow-hardware
  pytest tests/hil -m "net and not manual"  --allow-hardware
  # The human-glance + physical-tap steps (recorded):
  pytest tests/hil -m manual --allow-hardware
  # Destructive fresh-device legs (L33): factory-reset the board, run DELIBERATELY and alone.
  # The fixture re-provisions Wi-Fi and clears the adversarial cal/flip, but the board is left
  # factory-fresh (re-onboard after):
  pytest tests/hil -m destructive --allow-hardware
  # It does not erase the SD card: the Format card legs carry their own marker, card_erase, which no line here
  # selects. Run them only on a bench board whose card may be erased (one leg leaves the card unopenable until the
  # recovery sketch runs), with the board's MAC named:
  #   NIMBUS_HIL_FORMAT_CARD=<board MAC> pytest tests/hil -m card_erase --allow-hardware
  # ENGINE 2 (lane E2-Z4, audit G14): the same battery on the engine-2 test consoles, on the classic
  # (solide_s3) board and on the Freenove, sounds on and voice on. Since RB-FLIP (v6.0.0) the plain
  # test and test-cyd above build engine 2 too, so this block repeats them under the -e2 names;
  # NIMBUS_HIL_ENGINE=2 makes the legs that name an env (test_ota.py, test_ota_freenove.py) read the
  # -e2 build. The earlier engine builds as test-e1 and test-cyd-e1.
  pio run -e test-e2     -t upload --upload-port <port>   # engine 2, classic board
  pio run -e test-cyd-e2 -t upload --upload-port <port>   # engine 2, freenove
  export NIMBUS_HIL_ENGINE=2
  pytest tests/hil/test_l29_release_gate.py -m hil --allow-hardware   # render to glass, touch, crash loop, OTA
  pytest tests/hil/test_l36_voice_release.py -m hil --allow-hardware  # voice release (speaker volume above 0)
  pytest tests/hil/test_l57_audio_inject.py -m "hil and agent" --allow-hardware   # hold-to-talk, spoken reply
  pytest tests/hil/test_l31_ring_lights_out.py -m agent --allow-hardware   # the LED ring (a real turn)
  pytest tests/hil/test_l34_sleep_wake.py -m hil --allow-hardware     # sleep and wake
  pytest tests/hil/test_l70_sd_low_memory.py -m hil --allow-hardware  # SD low memory and no card
  pytest tests/hil -m "hil and not manual and not destructive" --allow-hardware
  pytest tests/hil -m "net and not manual" --allow-hardware          # test_ota*.py on the -e2 image
  # Engine-2 bench holds on the classic board (record in the release record): import of the
  # engine-1 state, a text turn, a tool turn, hold-to-talk with a spoken reply, LED states,
  # sounds on, and /update back to the stable v5.2.x (the way back). OTA rehearsal on the
  # classic board: tests/hil/ota_rehearsal.py --variants test,nimbus-tft ...
"""

# program-2026-10-18 (v4.5.14) legs: each lands as a skeleton with lane N's
# console verbs (PANIC / TGINJECT / AUDIOINJECT / NVSFILL) and is completed by its
# owner lane; the leg SKIPS with a reason until its owner's fix is in the image, so
# the gate never reads a stale pass. The wave-1 gate runs these on both units.
PROGRAM_2026_10_18_BATTERY = """\
PROGRAM 2026-10-18 (v4.5.14) HIL legs (bench, --allow-hardware; paste the real output):
  # Crash forensics, one merged panic + forensics suite (lane N verb + lane O1 fix):
  pytest tests/hil/test_l39_crash_forensics.py -m hil --allow-hardware
  # Full inbound Telegram path with no phone, driven by TGINJECT (lane N verb + lane R hook):
  #   albums (media_group_id), commands, photo PhotoSize array, voice, document, video, sticker,
  #   location, edited message, a reply from another chat - acked only after processing.
  pytest tests/hil/test_l56_tg_inject.py -m hil --allow-hardware
  # Online hold-to-talk, driven by AUDIOINJECT on a recorded 16 kHz mono WAV (lane N; TTS off):
  pytest tests/hil/test_l57_audio_inject.py -m "hil and agent" --allow-hardware
  # T7 end-to-end spawn (lane N skeleton + lane L normalizer): fresh device, full NVS (NVSFILL),
  #   router-only key, reboot mid-run, a malformed session_ops shape -> spawned equals claimed,
  #   no phantom jobs, an honest refusal when a spawn cannot run.
  pytest tests/hil/test_l55_spawn_e2e.py -m "hil and agent" --allow-hardware
  # The turn-structured history (lane G0; the message-level caching lane extends it): a
  #   200-copy storm is one (x200) row and at most one fold, twelve turns render all twelve,
  #   a restart keeps the history bytes, HISTV2 0 restores the old window. A unit with an SD card.
  pytest tests/hil/test_l52_history_cache.py -m "hil and agent" --allow-hardware
  # Monthly spend ceiling (lane DEF): a fake provider (PROVFAULT 200 with a canned usage) or
  #   SPENDSET drives the device to the ceiling; head turn, spawn, photo, voice note, routine
  #   and DREAM each refuse with zero requests; one notice on Telegram and one on the web
  #   chat; frozen across a restart and a full settings store; raising the ceiling over
  #   /api/orch lets the next turn run; CLOCK across the month boundary clears it quietly.
  pytest tests/hil/test_l65_spend_ceiling.py -m hil --allow-hardware
  # The model store (lane F; lane H extends it): OTA from v4.5.14 merges the NVS short
  #   lists into /data/models_<slug>.txt on the trial boot and erases them on the boot after
  #   mark-valid; a verify writes the store with no NVS write; a rollback still reads the old
  #   catalog; the Cumulo list is whole or says "more" (a unit with an SD card); a keyless pinned head runs on
  #   a keyed host (LAN mock). Phases run in order around the flashes (see the module doc).
  pytest tests/hil/test_l50_model_refresh.py -m net --allow-hardware
  # Models on demand (lane H): two dropdown refreshes inside the hour start one refresh per
  #   provider and fetchedAt moves; a refresh asked mid-turn starts after the turn; one
  #   web-chat turn "Switch to Sonnet 5.5." on claude-haiku-5-5 applies; after a flash the
  #   passive refresh runs once per provider (MODELS passive, run first).
  pytest tests/hil/test_l50_model_refresh_h.py -m "hil or net" --allow-hardware
  #   ...and the page shows "Updated <time>" after opening a model dropdown:
  #   (cd tools/webui_harness && TARGET=device BASE_URL=http://<ip> NIMBUS_TOKEN=<tok> \
  #    npx playwright test tests/74_model_picker.spec.mjs -g "cached list first")
"""

# The storm suite (STORM-E2E): eight storm legs on the bench units, each first on the
# v4.5.13 control image, then on the release candidate. The gate step below reads the
# legs' evidence and blocks the tag unless every leg passed on this candidate after its
# commit; run_gate.py --storm-evidence DIR --candidate SHA runs it with the host checks.
STORM_BATTERY = """\
STORM SUITE (bench, every unit, SD tier; docs/testing-tiers.md "Storm tier"; paste the real output):
  # Each leg runs on the v4.5.13 control image, then on the candidate, and writes evidence. NIMBUS_STORM_UNIT is
  # the unit's label in the evidence (F1 and so on), never a forbidden board (tools/bench_guard.py):
  NIMBUS_STORM_EVIDENCE=<dir> NIMBUS_STORM_UNIT=<label> pytest tests/hil/storm -m "hil or net" --allow-hardware \\
      --port <port>
  # The gate step (fails unless every leg passed on this candidate after its commit):
  python3 tools/release_gate/run_gate.py --storm-evidence <dir> --candidate <sha>
"""

CLOUD_BATTERY = """\
CLOUD (in the cumulo repo; paste the real output):
  pnpm test                                        # unit + integration
  pnpm e2e                                         # relay/tunnel e2e incl. the release-gate legs:
                                                   #   release-gate-tunnel-502, release-gate-reconnect-storm
  cd e2e-browser && npx playwright test            # portal/admin browser e2e
  # Post-deploy, against the live stack (read-only, gated):
  node tools/release_gate/staging_smoke.mjs        # portal login + tunnel probe + admin loads
"""


def run_host_checks() -> bool:
    print("=" * 72)
    print("RELEASE GATE - host checks")
    print("=" * 72)
    results = []
    for name, fn in (
        ("driver-pin (CUM-167)", check_driver_pin.main),
        ("elf-symbols (CUM-167)", check_elf_symbols.main),
        ("image-size vs app partition (lane TESTFIT)", check_image_size.main),
        (
            "engine filter: no engine-2 object in a device image (RB-I0a)",
            lambda argv: check_engine_filter.main(["--require-maps", *REQUIRED_IMAGES]),
        ),
        ("engine 2 links no engine-1 symbol (RB-I0)", engine1_absent),
        ("card-recovery wrap (E2-Z57)", check_card_recovery_wrap.main),
        ("no old-engine tool registers on engine 2 (RB-I0)", lambda argv: list_tool_registrations.main(["--check"])),
        ("sram-staging (CUM-24)", check_sram_staging.main),
        ("ota-nvs (CUM-237)", check_ota_preserves_nvs.main),
        ("config-mapping (CUM-388)", check_config_mapping.main),
        ("test-console guard (p18-N)", check_test_console_guard.main),
        ("model-id lint (p18-N)", model_id_lint.main),
        ("static-dram ceiling (p18-DEF)", check_static_dram.main),
        ("no new thread-local in device code (E2-M1)", lambda argv: check_tls_block.main(["--sources"])),
        (
            "thread-local block at its 16 B baseline in the required images, built from HEAD (E2-M1)",
            lambda argv: check_tls_block.main(["--envs", ",".join(REQUIRED_IMAGES)]),
        ),
        ("tg_poll stack budget (lane STACK)", lambda argv: check_tg_poll_stack.main(["--quiet"])),
        ("nothing logs under a spinlock", check_critical_sections.main),
        ("no worker task deletes itself (E2-M1)", check_task_ends.main),
        ("the web page's script names only what exists and drops no error unseen (E2-PAGE1)", check_page_script.main),
        ("lwip core lock (CRASH2 A03)", check_lwip_core_lock.main),
        ("every device message to a person goes through the notice route (E2-NTC1)", check_notice_route.main),
        ("the owner's account state is marked where its words are made (E2-SML2)", check_account_words.main),
        ("tls names the host (SNI)", check_tls_sni.main),
        ("release notes line (D5)", check_release_notes.main),
        ("price file is the built-in table (E2-PRC2)", check_price_file.main),
        ("owner regressions (p18-REGR)", check_owner_regressions.main),
        ("no prompt patch: model-text catalog, ceilings, ledger (RB-B5)", check_no_prompt_patch.main),
        ("no reply-check line in a device image (RB-Q1b)", check_no_harness_lines.main),
        ("tool results state facts, not orders (RB-B5)", check_tool_result_imperatives.main),
        ("plain engine request ceilings: system, core, tools, catalog (RB-E2)", check_plain_ceilings.main),
        ("old engine request ceilings: prompt and tools on the real build (RB-Q3b)", check_prompt_ceiling.main),
        ("fold health: the summary never pauses for good (v5.1.2)", check_fold_health.main),
        ("request budget table: bounds, rounds, no field below v5.1.2", check_budget_table.main),
        ("no use case named in the core: the domain-words lint (RB-REC1)", lambda argv: check_no_domain_words.main([])),
        ("the engine-2 release gate's data is whole and in step with its drivers (E2-Z19)", check_e2_gate.main),
        (
            "router release: no releasable provider on synthetic fixtures or unrecorded shapes (E2-R3b)",
            check_router_release.main,
        ),
    ):
        rc = fn([])
        results.append((name, rc == 0))
        print()
    print("-" * 72)
    for name, ok in results:
        print(f"  {'PASS' if ok else 'FAIL'}  {name}")
    all_ok = all(ok for _, ok in results)
    print("-" * 72)
    return all_ok


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description="Firmware release gate runner (CUM-174)")
    ap.add_argument("--host-only", action="store_true", help="run only the host checks")
    ap.add_argument("--storm-evidence", help="the storm suite's evidence directory for this candidate")
    ap.add_argument("--candidate", help="the release candidate's commit (with --storm-evidence)")
    ap.add_argument("--native-log", help="the candidate's native test log for the owner-regression gate")
    ap.add_argument("--engine", type=int, choices=(1, 2), default=1, help="2: the engine-2 live legs (e2_gate.json)")
    args = ap.parse_args(argv)

    host_ok = run_host_checks()
    if args.candidate:
        print()
        print("OWNER REGRESSIONS - live run on the candidate sha (p18-REGR, LAUNCH-5.0.0 ruling 4 Nov 20:20Z)")
        oargs = ["--candidate", args.candidate, "--engine", str(args.engine)]
        if args.native_log:
            oargs += ["--native-log", args.native_log]
        rc = check_owner_regressions.main(oargs)
        host_ok = host_ok and rc == 0
    if args.storm_evidence or args.candidate:
        print()
        if not (args.storm_evidence and args.candidate):
            print("storm suite: FAIL - pass both --storm-evidence and --candidate")
            host_ok = False
        else:
            print("STORM SUITE - evidence for every leg on the candidate")
            rc = check_storm_evidence.main(
                ["--evidence", args.storm_evidence, "--candidate", args.candidate, "--engine", str(args.engine)]
            )
            host_ok = host_ok and rc == 0

    if not args.host_only:
        print()
        if args.engine == 2:
            print(check_e2_gate.battery_text())
        print(HARDWARE_BATTERY)
        print(PROGRAM_2026_10_18_BATTERY)
        print(STORM_BATTERY)
        print(CLOUD_BATTERY)
        print(
            "BLOCK CONDITION: do not cut a release tag or flash clients until every\n"
            "section above is green and pasted into the release record (CUM-174 #6)."
        )

    if not host_ok:
        print("\nRELEASE BLOCKED: a host gate failed (see above).")
        return 1
    print("\nHost gates passed. Complete the hardware + cloud batteries before releasing.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
