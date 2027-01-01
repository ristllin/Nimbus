# tools/ - maintenance contract

Short rules for changing anything under `tools/`. The human-facing index is
[`README.md`](README.md); the full catalog is
[`docs/tools-and-commands.md`](../docs/tools-and-commands.md).

## Adding a tool

1. **Pick the audience.** End-user device tool, generator, CI gate, build/release,
   or dev/contributor - the [`README.md`](README.md) table it belongs in tells you
   who it's for. A tool that names a specific bench board, needs bench WiFi/tokens,
   or burns real provider credits is **bench-only** and does **not** belong in the
   public tree - it lives in the private `ops/` tree.
2. **Add a catalog entry.** New user-visible tool → a row in
   [`docs/tools-and-commands.md`](../docs/tools-and-commands.md) *and* a one-liner
   in [`README.md`](README.md), in the same change. On-device docs are a generated
   pack - if you edited `docs/tools-and-commands.md`, re-run `gen_docs_pack.py`
   (below) and commit the regenerated header too.
3. **Does it need a test?** A tool with real logic (a parser, a guarded installer,
   a wizard) gets a `test_<name>.py` - see `test_setup_device.py`,
   `test_tcal_wizard.py`. A thin HTTP/serial wrapper usually doesn't.
4. **Ruff + lizard apply** to `tools/**/*.py` (see `.pre-commit-config.yaml`,
   `ruff.toml`). New code must clear CCN≤15 / len≤120 / args≤6 - do **not** add a
   `release/lizard_whitelist.txt` line for new code (the whitelist is a shrinking
   baseline of pre-existing offenders only).

## ⚠ Load-bearing tools - breaking these breaks CI/build/release

Enumerated with their consumer, so a rename is caught before it ships:

| Tool | Consumer | Breaks |
|---|---|---|
| `git_version.py` | `platformio.ini` `extra_scripts` | **every** build (injects `NIMBUS_FW_BUILD`) |
| `pio_fresh_check.py` | `platformio.ini` `[s3]` `extra_scripts` | every device build (it runs `gen_web_page.py --check` and `gen_docs_pack.py --check` first) |
| `engine_filter.py` | `platformio.ini` `[s3]` `extra_scripts` | every device image (it would compile both engines; `release_gate/check_engine_filter.py` fails) |
| `unwind_tables.py` | `platformio.ini` `[s3]` `extra_scripts` | every engine-2 image (without it each is about 337 KB larger; a new core version may need its two patterns brought in line) |
| `check_param_consumers.py` | `.github/workflows/checks.yml` | the checks CI job |
| `check_status_doc.py` | `.github/workflows/checks.yml` | the checks CI job |
| `webui_concat_check.py` | `.github/workflows/checks.yml`, `gen_web_page.py` | the checks CI job |
| `gen_web_page.py`, `gen_docs_pack.py`, `gz_embed.py` | `.github/workflows/checks.yml`, `release_gate/check_no_harness_lines.py` (gz_embed) | the checks CI job (packed page and docs), the gate that reads an image's packed text |
| `make_manifest.py` | `.github/workflows/release.yml`, `.github/workflows/prices.yml` (`--update-prices`) | OTA release signing (must stay byte-identical to `nimbus::ota::buildSigMessage()`) |
| `release/make_webflash_manifest.py` | `.github/workflows/release.yml` | web-flasher manifest |
| `release/variants.json` | `.github/workflows/release.yml` (through `publish_candidate.py plan`), `release_gate/check_config_mapping.py` | every OTA release: the envs built, the images, the gates, the manifest pairs, web-flash and the published assets |
| `release/publish_candidate.py` | `.github/workflows/release.yml` (plan, check-target, make), `release_gate/check_config_mapping.py` | every OTA release: no step names a variant itself; a candidate tag's manifest-candidate.json |
| `release/check_known_patterns.sh` | `.pre-commit-config.yaml` | the pre-commit leak gate |
| `vn_move/` | `.github/workflows/vn-move.yml`, which `.github/workflows/release.yml` calls (job vn-move) | every release: no hosted image is published; `test_vn_move.py` keeps the workflow's list of data sets equal to the tool's; its job broken runs `broken.py` over `faults.py`, whose places in the sources have to be there exactly once |
| `release_gate/tag_shape.py` | `.github/workflows/release.yml` (job tag-shape) | every release: the channel gate (a rename skips every job) |
| `release/gen_price_file.py`, `release/prices.txt` | `.github/workflows/release.yml` (manifest `--prices`), `.github/workflows/prices.yml` (between releases), `release/publish_candidate.py` (REL_ASSETS), `release_gate/check_price_file.py` | the price file every stable release publishes beside manifest.json (a missing or malformed one ships no price entry and never fails the release; a stale one would be signed and shipped, so CI's release-gate tests and run_gate's check_price_file.py refuse a stale one on every push) |
| `release_gate/check_release_notes.py` | `.github/workflows/release.yml` (gate step + manifest `--notes`) | every OTA release: the notes gate and the line written into the manifest |

Rename or move one of these and you must update its consumer in the same change.

## Generators: edit the generator, re-run, commit the output

A generated file has a generator that is its single source of truth - never
hand-edit the output. The generator→output contracts:

- `gen_docs_pack.py` → `lib/core/include/nimbus/docs_pack_gz.h` and
  `docs_pack_e2_gz.h` (ship in firmware; OTA updates them - a stale header ships
  stale on-device docs), and the same packs as readable text (`docs_pack_data.h`,
  `docs_pack_e2_data.h`).
- `gen_web_page.py` → `include/web/page_gz.h` (the web page as the device stores and
  sends it, from `include/web/ui_*.h`).
- `gen_nsn_vectors.py` → `tools/nsn_vectors.json` + embedded header.
- `gen_qr_vectors.py` → the QR known-answer vectors.
- `sounds/` → `dist/` (not committed), the manifest, `src/sfx/sfx_basic_data.h` (the built-in
  clips packed without loss, `embed_basic.py`; `test/test_sfx_clip` pins their samples),
  `docs/sfx-map.md`.
- `logo/gen_logo.py` → `assets/logo*.svg`, the website logo/favicon/social card,
  `include/web/ui_logo.h` (then `gen_web_page.py`, which packs it).

The root [`AGENTS.md`](../AGENTS.md) "Docs follow every commit" section is the
authoritative list - check it when in doubt.

## No bench/board-specific scripts in the public tree

Anything that names a bench board, needs device-identifying secrets (tokens,
MACs, bench WiFi), or spends real provider credits stays in the private `ops/`
tree. The Battery Lab is its own repo
([ristllin/nimbus-battery-lab](https://github.com/ristllin/nimbus-battery-lab)),
driving firmware commands that remain here.
