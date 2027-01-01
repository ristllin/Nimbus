# OTA Firmware Updates

> This page describes how the device updates itself over the air, how a release is trusted, and what you see while an update runs. Read it before relying on OTA in the field or when an update check does not behave as expected. The release runbook (cutting a release, tokens, signing-key rotation) is maintainer-internal and not part of the public docs.

Nimbus updates itself over Wi-Fi from GitHub Releases. The flash layout is A/B
(stock `default_16MB.csv`: `otadata` plus two 6.5 MB app slots), so OTA needs no
partition change: the running slot downloads the new image into the inactive
slot, verifies it, flips the boot flag and restarts, and rolls back by itself if
the new firmware cannot boot. The test-console builds (`test`/`test-cyd`/`bttest`/`testuart`)
are the one exception: they are flashed to bench boards over USB only and use the
test-only `partitions_test_16MB.csv` (7 MB app slots), so their larger images still
boot. Production images always use the stock table above.

⚠ **Delivery is from the dedicated releases repo [`ristllin/nimbus-fw-releases`](https://github.com/ristllin/nimbus-fw-releases), not the source repo.** The device
downloads over unauthenticated HTTPS with no repo credentials in the firmware,
so release assets live in a public, assets-only repo (the same pattern as the
SFX assets). The signed binaries carry no secrets; the ECDSA signature is what
devices trust. To ship firmware to your own fork's devices, see
[`self-hosted-ota.md`](self-hosted-ota.md).

```mermaid
flowchart TD
  TAG["tag vX.Y.Z on Nimbus<br/>(source repo)"] --> CI["release.yml<br/>build nimbus-tft + freenove images<br/>sign typed manifest (ECDSA)<br/>publish images + per-variant web-flash"]
  CI --> REL["Release on nimbus-fw-releases<br/>(PUBLIC delivery repo)"]
  REL -->|"GET /releases/latest/download/manifest.json<br/>302 → objects.githubusercontent.com (followed)"| GET
  subgraph DEV["device (daily / button)"]
    GET["fetch manifest"] --> CMP["compare versions → notify / 1-click install"]
    CMP --> DL["stream .bin → INACTIVE slot (+SHA-256)"]
    DL --> VER["verify SHA + signature<br/>(anchors: include/ota_pubkey.h)"]
    VER --> FLIP["arm NVS guard → flip otadata → restart"]
    FLIP --> OK["healthy 120 s → mark valid ('ok vX')"]
    FLIP --> RB["3 failed boots → flip back ('rollback vX')"]
  end
```

## Trust model
<!-- pack: exclude -->

- **Signature** (the real gate): CI signs, per variant, the canonical message
  `nimbus-ota-v2\n<version>\n<type>\n<sha256-hex>\n` with ECDSA P-256. The
  device rebuilds that message from what it downloaded and verifies it against
  the public keys in [`include/ota_pubkey.h`](../include/ota_pubkey.h) before
  the boot flag flips. Binding version and type rules out mixed variants and
  cross-version replay. `release.yml` publishes only the typed schema-2 manifest
  and `parseManifest()` rejects anything else, so the legacy `nimbus-ota-v1`
  message is no longer signed (see Typed manifests).
- **TLS**: downloads ride `tlsSetup()` (CA-bundle validation, `tlsVerify`
  default ON), so the transport is also authenticated on default settings.
- **Residual**: a MITM against a `tlsVerify=0` device can only replay an old
  *genuinely signed* release; auto-install moves strictly forward in version,
  so the worst case is pinning a device at its current version. Manual
  downgrade needs the authenticated web UI + `force`.
- **Prices move strictly forward too** (the price file, below): a fetched file is taken only
  when its own signed date is the date the manifest announced and is newer than the file the
  device holds, so a replayed older file, even a genuinely signed one, never replaces a newer
  one. Residual: against a `tlsVerify=0` device, or with write access to the release assets,
  someone can withhold a price update (the device keeps the file it has) or, while the stored
  file cannot be read for three checks in a row, have an older signed file put in force once;
  never an unsigned price.
- **holdHeads is an availability control, not a security one.** It sits outside
  the signed message, so whoever can alter a manifest in transit can add a hold
  (the device waits for a manual install) or drop one (the device auto-installs an
  image the release key signed, which it would accept anyway). The signature still
  binds every image. See [Held back by model](#held-back-by-model).
- The `test` variant additionally trusts a COMMITTED test key
  (`test/ota_test_key.pem`, `#ifdef NIMBUS_TEST` only) so the HIL suite can
  sign fixtures. Never flash `env:test` on a production unit.

## Typed manifests (v2)
<!-- pack: exclude -->

The manifest is **typed**: `schema: 2`, and each entry in `variants` is keyed on
the device **type**, not the build tag. The four types are frozen:
`nimbus-tft` (the TFT + ring board), and `freenove-28` / `freenove-35` /
`freenove-40` (the all-in-one touchscreen, by panel size). A release publishes one
`manifest.json` holding every type that has an image; a device looks up only its
own type.

```
{ "schema": 2, "version": "v4.3.0", "notes": "...",
  "variants": {
    "nimbus-tft":  { "url": "...", "size": 3600000, "sha256": "...", "sig": "..." },
    "freenove-28": { "url": "...", "size": 3600000, "sha256": "...", "sig": "..." },
    "freenove-35": { ... }, "freenove-40": { ... } } }
```

- **Where the type comes from**: NVS key `otaType`, seeded by the flasher on a
  fresh install or written by the transition release on an existing device. If it
  is unset, the build falls back to its compile-time tag so dev/HIL builds
  (`test`/`test-cyd`) still resolve. A stored type from the wrong board family is
  refused (a Solide build only accepts `nimbus-tft`, a Freenove build only the
  `freenove-*` sizes), so a mis-seeded NVS can never pull a wrong-pinout image -
  the runtime twin of the compile-time board/variant bind in `ota_update.cpp`.
- **Untyped devices get no update**: a device whose type is empty (or absent from
  the manifest) matches no variant and reports "no update" - a settled state, not
  an error. **E-ink devices are frozen this way**: they carry no type, so after
  the transition release they never install again, and the final e-ink image reads
  "Updates have ended for this board."
- **The transition release** is a final **schema-1** manifest published under the
  tag existing firmware polls. Fielded firmware matches it by its build tag
  (`esp32s3`/`cyd`) and installs it; on first boot the new image derives its type
  from `scrModel` + board and persists `otaType`, then uses the schema-2 manifest
  thereafter. Generate it with `tools/make_manifest.py --schema 1`; the typed
  releases use the default `--schema 2`.
- **Derivation only guesses a single-type family.** A Solide + TFT board derives
  `nimbus-tft` (the Solide family has exactly one type). A board that never stored
  `scrModel` (flashed over USB, not with the web flasher) counts as TFT, as the
  firmware itself reads an absent screen model; only an explicit e-ink value stays
  untyped. A Freenove has three sizes
  (`freenove-28` / `-35` / `-40`) that board identity cannot tell apart, so an
  unseeded Freenove derives no type and is offered no update: reflash it with its
  explicit size. The flasher seeds the exact size on every real install, so this
  only affects a Freenove that reached the typed scheme with no seed.

The repo-layout decision (reuse `nimbus-fw-releases`, one manifest per release) is
recorded in [`adr/0001-ota-releases-repo.md`](adr/0001-ota-releases-repo.md).

## Cutting a release
<!-- pack: exclude -->

Publishing a signed release (version bump and tag, the CI signing step, CI
secrets, token and key rotation) is an operator task covered by the
maintainer-internal runbook. The sections below describe what a device does with
a release once it is published.

## Release notes line
<!-- pack: exclude -->

Every OTA release carries one plain line for the people who own the devices, in
`docs/release-notes/<tag>.txt` (a release candidate `vX.Y.Z-rcN` may use
`vX.Y.Z.txt`). The release workflow writes it into the manifest's `notes`. A device
shows it on **Device > Software update** ("What's new") next to an available update,
and for the version it runs once its next update check has run (a couple of minutes
after it starts); the assistant is told it in the turn that follows a verified update,
so it can mention what changed. The line is not covered by the release signature,
which signs the version, the device type and the image hash: the device treats it as
plain text from the release server.

The device keeps 95 bytes of it, so the release gate
(`tools/release_gate/check_release_notes.py`) refuses a release whose line is missing,
longer than 95 bytes, more than one line, not printable ASCII, or naming a ticket
number. It runs in the release workflow's first job, before anything is built or
published (a Virtual Nimbus image tag needs no line; a release candidate may go without
one), in `run_gate.py`, and in the `tools/release_gate` tests on every push, so a
version bump in `include/version.h` without its line fails CI before anyone tags it.
With no tag it checks the version the stable release builds (since v6.0.0 the engine-2
line). A release tag is also refused while the tag's entry in `docs/changelog.md` still
holds the marked place for figures to fill ("_to be filled" or "FINAL RUN FIGURES"); a
release candidate (`-rcN`) may go without them.

## The owner-regression gate
<!-- pack: exclude -->

Every owner-visible failure since 28 Oct 2026 is a row in
`coverage/OWNER-ISSUES-REGISTER.md` with a deterministic guard
(`test/test_owner_regressions`) and, where the failure is model-dependent, a live
quality case (`tests/evals/owner_regressions`). The release gate
(`tools/release_gate/check_owner_regressions.py`) refuses a release unless the
register names only guards that exist, and a full live run of the suite on the exact
candidate sha is on disk under `tests/evals/owner_regressions/runs/<sha>/` with every
hard row at its threshold on the gate models and no row regressed against the
previous candidate. It runs in `run_gate.py` (host checks plus the `--candidate`
step), and its self-test runs in the `tools/release_gate` tests on every push, so a
register row that names a test which does not exist fails CI the day it is written.

## Release tags: firmware and Virtual Nimbus image
<!-- pack: exclude -->

One release workflow serves two channels, and the tag that is pushed picks the channel.
They are controlled separately: a Virtual Nimbus image can ship without a firmware OTA
release, and no release moves running Virtual Nimbus instances by itself.

| Tag | Example | What it builds and publishes |
|---|---|---|
| OTA tag `vX.Y.Z` (a release candidate adds `-rc`, as in `v4.5.7-rc1`) | `v6.0.0` | the signed firmware OTA release and web-flash images, plus the Virtual Nimbus image `nimbusd:<tag>` (a release of the earlier engine ships none) |
| Virtual tag `vn-vX.Y.Z` or `vn-vX.Y.Z-N` | `vn-v4.5.7-1` | only the Virtual Nimbus image `nimbusd:vn-v4.5.7-1`. No firmware build, no OTA manifest, no web-flash, and no device is offered an update. |

- **Both tags name the current firmware version.** A firmware tag `vX.Y.Z` must equal the
  version of the engine its release builds, from `include/version.h`: `NIMBUS_FW_VERSION_ENGINE2`
  when the release's builds are engine 2 (since v6.0.0 the plain builds are, so a v6.0.0 tag
  names v6.0.0), else `NIMBUS_FW_VERSION`. A virtual tag names `NIMBUS_FW_VERSION_ENGINE2`:
  the Virtual Nimbus image sets `NIMBUSD_ENGINE=2`, so an instance runs engine 2 with no
  setting of its own and reports that version as `fw` in `/api/state`. An instance put back
  to an older image runs that image's own engine again. A tag that names another version, or
  has neither shape, is refused before anything builds.
- **`-N` numbers repeat virtual releases** of one firmware version (`vn-v4.5.7`,
  `vn-v4.5.7-1`, `vn-v4.5.7-2`, ...). The image registry never overwrites an existing
  tag, so every image release needs a new one. `N` is a positive whole number with no
  leading zero.
- **The image tag is the git tag.** The image reports it as `image` in `/api/state`
  (for example `nimbusd:vn-v4.5.7-1`). Before the image is pushed, the release smoke test
  starts it with no engine setting and checks that it runs engine 2 and reports that `fw`
  and `image`.
- **Old data must move first.** On every release tag `.github/workflows/vn-move.yml` moves
  made-up data of the hosted releases that instances were started on (b6f9802, v4.5.13,
  v5.2.1) to this release and back, with `tools/vn_move/vn_move.py`. When that fails, no
  Virtual Nimbus image is published; the firmware release does not wait for it. The same
  workflow runs on a pull request that touches `nimbusd/`, `lib/` or the tool, and by hand.
- **Publishing an image does not roll it out.** Which image Virtual Nimbus instances run
  is pinned by the cloud deploy (its `RECONCILER_NIMBUSD_TAG` setting) on either channel.
  Moving instances onto a new image is a separate, deliberate step: point that pin at the
  pushed tag (`v4.5.7` or `vn-v4.5.7-1`) and deploy.
- The tag gate is `tools/release_gate/tag_shape.py`. `python3 -m pytest
  tools/release_gate` tests it and checks that every release job runs only on its
  channel.
- **One table names what a release builds.** `tools/release/variants.json` lists each
  device type, the build that makes its image, the image's name and whether it gets a
  web-flash image, plus the releases repository. The release workflow reads every list
  from it (`tools/release/publish_candidate.py plan`) and names no variant itself; the
  config-to-image gate (`tools/release_gate/check_config_mapping.py`) fails a workflow
  that does. A run from any repository but the source repository is refused when the
  table still names the public releases repository, so a test run on a fork can never
  publish where devices download from.
- **A candidate tag.** When a firmware tag equals the table's `candidate.tag`, the
  release builds only the candidate's variants (each a device type and the build that
  makes it, for example the engine-2 build of one board) and runs every gate on them.
  It publishes them as a pre-release, which never becomes the latest release, with no
  `manifest.json` and no web-flash images, and attaches `manifest-candidate.json` to the
  current latest full release (below). Every other tag releases every variant of the
  table. The Virtual Nimbus image for the tag is still built and pushed.
- **Every OTA release keeps its ELF files.** A device's crash report can only be
  decoded against the exact ELF that built its image, so the release job stores each
  variant's `firmware.elf` (compressed, with an `elf-sha256.txt` record) as a CI
  artifact of the source repository named `firmware-elf-<tag>`, kept for 90 days (the
  longest GitHub keeps an artifact of a public repository), and never in the releases
  repository devices download from. The ELF holds symbols for the already-public
  source and no secret. A gate (`tools/release_gate/check_elf_symbols.py --bin`) first
  proves each ELF is the one its image was built from: the build embeds the ELF's
  SHA-256 in the image, and the crash report's `elf=` field carries its first digits.
  The same gate runs its symbol checks on all four images: only the color display
  driver linked, and none of the test build's crash switches (that scan runs even
  with `--identity-only`).
  `tools/crash_decode.py --elf <elf> <log>` checks that hash and prints each address
  of the crash's backtrace as a function and source line. For a dump older than 90
  days, rebuild the tag and check the hash the same way.

## Device behavior

- **Check**: about 2 minutes after boot, then daily; on demand from
  **Check for Updates** under Device > Software update on the web page, from the device's
  Settings > Software update > Check for updates row (Orchestrator mode only; in
  Notifier mode the row renders "(unavailable)"), or with `POST /api/ota/check`. State surfaces in `/api/state`
  (`ota`, `otaResult`, `otaLatest`, `otaNotes`, `otaPct`, `lastOta`, `autoUpd`)
  and `STATUS` (`ota=`, `lastOta=`).
- **A check always ends in a result.** `POST /api/ota/check` returns `202`
  (accepted) or `409` (busy or gated); the verdict then lands in `/api/state`
  as `otaResult`, which a poller can wait on without ever hanging on "checking".
  It settles to exactly one of: `up-to-date` (reached the feed, nothing newer),
  `new-version` (a newer release, with `otaLatest` + `otaNotes`), `unreachable`
  (the release feed could not be reached at all), or `failed` (reached the
  server but the manifest was rejected; `otaErr` carries the short reason).
  `pending` means a check is still running or none has run yet. A transport
  failure is never reported as up to date.
- **The check never blocks the web request.** `POST /api/ota/check` only starts
  the check: it claims the single-flight guard, runs a few cheap local gates
  (Wi-Fi up, heap headroom), hands the manifest fetch and signature verify to a
  short-lived worker (on a busy device, to the Telegram poll, see
  [On a busy device](#on-a-busy-device-the-update-runs-between-messages)), and
  answers `202 {"ok":true,"state":"checking"}` right away. The verdict is read
  afterwards from `/api/state` (above). A second check
  pressed while one is in flight is refused with `409 busy` rather than starting
  a second fetch. Because the slow HTTPS work runs off the web task, a check
  started through the encrypted relay also returns promptly instead of timing out
  at the edge.
- **On-screen feedback (device menu).** Settings > Software update shows a status
  band while a check or install runs and after it settles: a progress bar (the
  download percent while installing, an indeterminate bar while checking) plus a
  result line ("Checking for updates...", "Up to date - vX", "Update available:
  vX", "Check failed. It tries again later. (ref U04)" after a failed check, or "The update didn't install.
  (ref U07)" after a failed install; the reason is in the device log). The web page's Software update group
  shows the same states.
- **Install**: the web page's **Install Update** button, the device menu's
  Settings > Software update > "Install vX" row (confirm: Cancel / Install and
  restart), Telegram `/update` (owner only), or `POST /api/ota/apply` (`dry=1`
  downloads and verifies without flipping; `force=1` allows the same or an older
  version and bypasses the battery gate below). During install the ring is a
  theme-color progress bar, the screen says "do not power off", and voice capture
  is refused. The download normally runs alongside the live Telegram poller; on
  a busy device the poller runs it itself, between messages (see below).
- **Battery gate** (manual and auto path): an interrupted flash on a dying pack
  can leave a slot unbootable, so install is allowed only when the pack can finish
  the write. The rule: level at or above 40%, or the device is on external power,
  or battery monitoring is disabled (there is no pack to protect). Below that, the
  refusal asks you to connect power (`err` `need-power`). Because the board has no
  VBUS sense line to detect the charger, the stop offers **Install Anyway** ("I am
  charging"), which re-submits with `force=1` and skips the gate.
- **Battery health is an estimate and never blocks.** It is learned from discharge
  history, so a desk device that rarely runs down can read low and has no way to
  correct it. When it reads below 60% on battery, the install goes ahead and the
  accept carries a plain note (`note` in the `POST /api/ota/apply` answer, shown
  after the update starts): keep the device on power while it updates.
- **Auto-install** (`autoUpd`, default off): evaluated hourly in an idle window:
  no turn or voice in flight, battery at or above 50% or on external power, and
  heap headroom.

## Held back by model

A release can be held back from the devices whose model it was not measured on.
The manifest then carries `holdHeads`, a list of `host/model` entries (`*` matches
any; a leading `!` excepts; the last matching entry decides), and `holdLine`, the
engine line the hold guards against moving onto.

- **Which models count**: the one the device answers with, and the main model of
  every other provider that holds a key. Sub-agent models are not checked. An
  unknown model is held.
- **What a hold changes**: only the automatic install, which is off until the owner
  turns on **Automatic updates**. The owner gets one line in place of the usual
  "ready" message (v5.2.x names the model; from v6.0.0 the line says the version
  hasn't been checked with the AI service yet), and **Install Update**, `/update`
  and the device menu install it as before.
- **Only a move onto the line is held**: from v6.0.0 on, a device already running
  the hold's line is not held, so a device on the new engine takes later releases
  of it by itself whatever its model. A missing or malformed `holdLine` holds.
- **Every new-engine release (v6.0.0 and later)** holds every model but Claude Sonnet 5.5
  (`claude-sonnet-5-5` and its dated ids): a v5.2.x device installs it by itself only
  when every model that counts is Sonnet 5.5. Claude Sonnet 5 (used when no model was picked), Haiku,
  OpenAI, Mistral, Z.ai, a Cumulo router key or a custom endpoint holds it. The
  v5.9.0 candidate predates `holdLine` and is held the same way: install by hand.
- **Older firmware**: a device before v5.2.0 does not read the hold and installs
  the latest version by itself when automatic updates are on, whatever its model.

## How a hold is made
<!-- pack: exclude -->

`model` in a `holdHeads` entry is an exact id, a prefix ending in `*`, or `*`;
`host` is a provider slug or `*`. For example
`["*/*","!anthropic/claude-sonnet-5-5","!anthropic/claude-sonnet-5-5-*"]` holds every
model except Sonnet 5.5 and its dated ids.

- **Where it comes from**: `tools/make_manifest.py --hold-line e1|e2` renders
  `holdHeads` from the head qualification table (`lib/core/src/orch_head_qual.cpp`)
  and writes the same line as `holdLine`. The release table
  (`tools/release/variants.json`) names the line: `hold_line` at its top for the stable
  release's `manifest.json` (it must name the engine the stable builds are, or be empty
  for no hold), and `candidate.hold_line` for a candidate.
- **Fail closed**: a manifest with a malformed `holdHeads` is refused whole: no update,
  the current image keeps running. A malformed `holdLine` leaves the hold applying.
- **Outside the signature**: neither field is in the signed message. v5.2.x's parser
  drops `holdLine` and applies the hold as before; devices before v5.2.0 drop both and
  verify and install such a manifest as before. The automatic install re-checks the hold
  just before it downloads, so a hold published (or a model switched) after the check
  still stops it.
- **Not possible today**: a hold that also covers devices already on the release's own
  line. `make_manifest.py` always writes `holdLine` with `holdHeads`, so a device from
  v6.0.0 on never applies a hold of the line it runs.

## The price file

Model prices come with the firmware. Between releases the device can refresh them from a
signed price file published with the release: after an update check it fetches the file
only when a newer one is announced, checks its signature, and keeps the file it has on any
problem. Your own prices always win. A row from the file is used for a model the built-in
table lacks, or when the file is newer than the table; a row far from the table's price is
held back. The Software update panel and `device.status` show one line, for example
"Prices: built-in table of 2026-12-22, updated 2027-01-15 from the price file." with any
rows held back and why the last file was not used.

## The price file: format, checks and release steps
<!-- pack: exclude -->

Model prices are a table compiled into the firmware (`model_price_defaults.h`, dated by
`kBuiltinPricesAsOf`). Between releases the device refreshes them from a signed price
file, `prices.txt`, published beside `manifest.json` (no provider publishes a price list
the device could trust, so the project's own table is the source). The new engine only:
the earlier engine keeps its compiled-in table.

**The file.** Plain lines: `nimbus-prices 1`, `date YYYY-MM-DD`, then one
`row p=<provider> m=<model> in=.. out=..` line per model with the optional `cr`, `cw`,
`cw1h` (cache read, 5-minute write, 1-hour write) and `long`
(the request size over which `<model>:long` bills), in micro-USD per 1M tokens. An
unknown line or key (a `kc=` per-call price included) is ignored. At most 16 KB and 96 rows.
`tools/release/gen_price_file.py` writes it from the firmware's own table and date, so
the file and the built-in rows never disagree (`--check`, and the release gate's
"price file" check, fail when the committed `tools/release/prices.txt` differs by a
byte, and the generator stops on a table row it cannot read).

**The date.** Whoever changes a price in `model_price_defaults.h` sets
`kBuiltinPricesAsOf` to that day in the same commit and regenerates `prices.txt`. The date
is what a device compares: a file whose date is not newer than the one the device holds is
never fetched, so a price change without the bump never reaches a device.

**Signing.** The stable manifest carries an optional `prices` entry `{date, size,
sha256, sig}`; `sig` is ECDSA P-256 over `nimbus-prices-v1\n<date>\n<sha256>\n` with
the release key (the same anchors as the firmware). `make_manifest.py --prices
tools/release/prices.txt` adds it only when the file reads, has a date and at least one
row, every input price is above 0, it fits, and its signature verifies against the
device's production key (`include/ota_pubkey.h`); otherwise the manifest ships without
it and says why: a price problem never fails a release. The release uploads `prices.txt`
as a release asset beside `manifest.json`.

**A price update between releases.** First change the rows in `model_price_defaults.h`,
set `kBuiltinPricesAsOf` to today, run `python3 tools/release/gen_price_file.py` and
commit both. Then either way:

*With the workflow* (`.github/workflows/prices.yml`; it signs with the `OTA_SIGNING_KEY`
secret and uploads with `RELEASE_PAT`, the two the release uses): merge the commit to the
default branch, then `gh workflow run prices.yml -f date=<the file's date>`. That run signs
and checks and uploads nothing. Read it, then start it again with `-f dry_run=false`: it
replaces `prices.txt` and `manifest.json` of the latest full release, and stops if anything
but the price entry would change, if the date is not newer, or if the latest release moved
meanwhile. Not while a release or a candidate runs.

*By hand* (the owner, with the release key):
1. Be on that commit.
2. Download the published manifest first:
   `gh release download <latest tag> --repo ristllin/nimbus-fw-releases --pattern manifest.json`.
3. `python3 tools/make_manifest.py --update-prices manifest.json --prices
   tools/release/prices.txt --key <release key> --out manifest.json` rewrites only the
   `prices` entry; on any price problem it refuses and writes nothing.
4. Upload both, the price file named exactly `prices.txt`:
   `cp tools/release/prices.txt prices.txt && gh release upload <latest tag> prices.txt
   manifest.json --clobber --repo ristllin/nimbus-fw-releases`.

**On the device.** After each update check (2 minutes after boot, then daily, and the
owner's Check for updates) the device fetches `prices.txt` only when the announced date
is newer than the file it holds, at most once per date per day, inside the check (no
task of its own, never during a reply). It accepts the file only when its size fits and the signature verifies
over the document's own date and its computed sha256 and every price is a whole number with an input price above
0; otherwise it keeps the file it has and the update panel says why. Held back (the
built-in price stays) and listed by model on the panel: a row whose prices are not all
within 1/10x to 10x of the built-in row that prices that model (its own row, or the family
it extends by a version suffix; every column: input, output, cache read, both
writes and the size tier), or that sets a price that row has not or drops one it has; for a
new model, a row with no output price where the provider's default bills one; a second row
for the same model; a size tier (`long=`) without its `<model>:long` row (the model keeps
the table's tier, or has none); and a row the device cannot use. The accepted file is stored as
`/data/prices.txt` (the signature line, then the document; written to a temporary file and
renamed). At a start it is checked again in full, before the network is waited for and before
the first reply; a page opened in the first moments of a start may still show the built-in
prices once, and nothing is stored from it. (The first update check reads the file where the
start could not; until then this month's count is not raised to the usage ledger's estimate.)
After a complete read, a stored file whose signature does not verify, or that fails any other
check, is deleted and the built-in table applies; a file that would not open or read, or a
check that could not run (no memory), stays, the panel says "The last price file was not used:
the device could not read or check it now", and the next check tries again; after three such
checks in a row a verified file whose date is the announced one may replace it. The device
clock is never consulted.

**Which price wins**, per field: your own price for the model, then the Cumulo router's
price (Cumulo keys), then your default for the provider, then the price file's row, then
the built-in row, then (a model with no row) the provider's highest built-in price, then the
provider's default row. For a model a built-in row prices (its own row, or by the version
suffix rule, as for `claude-sonnet-5-20261001`), a file row replaces it only when the file
is newer than the built-in table; a model no built-in row prices takes the file's row
whatever its date. The provider default rows, the unknown-model price and the cache shares
stay the table's. The size tier a request is filed under (`<model>:long`) is the one the
request budget reads (a tier exists only with its own row); a `<model>:long` key with no
row is priced at the provider's highest price, never at 0. Your own price shadows a file row without a mark on the Prices table: it shows
"yours" as before. The update panel and `device.status` show one line: "Prices: built-in
table of <date>, updated <date> from the price file." (or only the table's date) The
hosted daemon (Virtual Nimbus) reads the built-in table only.

## The candidate channel

A device whose `/data/ota_channel.txt` holds `candidate` also reads
`manifest-candidate.json` beside the stable manifest (the same release folder) and
treats it as any signed manifest: same signature check, same install. It uses the
candidate only when it is newer than the stable release, or the stable manifest
could not be read; a candidate that is missing, malformed or fails its signature
is ignored and the stable manifest decides. A missing or unreadable channel file,
or any other text in it, means the stable channel. Firmware before this change
reads neither file, so only devices switched on take a candidate.

A candidate is published by a candidate tag (see "Release tags" above).
`manifest-candidate.json` is attached to the latest full release, next to its
`manifest.json`, which is left byte for byte as it was. Each variant URL in it points
at the candidate's own pre-release. The release refuses a candidate that is not newer
than that latest release by the device's version order (a difference only in a
suffix such as `-rc1` counts as the same version), a latest release without a
`manifest.json`, a device type the table does not ship, a build for another board, and
an image that does not fit the update slot. A candidate goes dark when the next
stable release becomes the latest: that release carries no candidate file until a new
candidate is attached to it.

### Switching the channel

The owner switches the channel without a cable, from Telegram or the web API.
Both answer with one plain line: the channel now in force and what it means.

- Telegram: `/ota candidate`, `/ota stable`, and `/ota` on its own to see the
  channel. Owner only: a member or guest gets the standard owner-only answer.
- Web API: `GET /api/ota/channel` shows the channel; `POST /api/ota/channel` with
  the form field `channel=candidate` or `channel=stable` sets it. Both need the
  device sign-in code in the `X-Nimbus-Token` header (or the `t` form field), like
  every other owner route; a `?t=` query never counts, and without the code the
  answer is 401 and nothing is read or changed. The value is read from the POST
  body only. Every answer is `{"ok":...,"channel":"...","line":"..."}` with the
  channel in force: GET 200; POST 200 when set, 400 for a missing or unknown value
  (nothing changes), 500 when the switch failed. Only GET and POST are bound.

Every failure leaves the device on the stable channel. A switch to candidate that
cannot be written and read back clears the file again. A switch to stable that
cannot clear the file (remove, then overwrite it with `stable`) holds the stable
channel in memory until the next successful switch. Either way the answer says the
channel could not be saved and that stable is in force for now. That last case
needs a file system that can neither delete nor write; after a restart such a
device reads whatever the file still says. The web page has no switch.

## On a busy device: the update runs between messages

The check and the install each run on one short-lived worker whose stack needs
one 16 KB block of internal memory. A device with Telegram on and the cloud link
online can sit just under that (measured: a largest free block of 16,372 bytes
against the 16,384 the worker needs), so such a device used to refuse every
check, its daily one included, with `409 low-heap`.

When the worker does not fit, the device hands the check or install to its
Telegram poll instead. That is the task that answers Telegram and also runs every
web, voice and console turn, so this works in Orchestrator mode with or without a
bot token. Nothing is paused or restarted: the poll runs the update itself,
between messages.

- **Between messages, never in the middle of one.** The update starts the next
  time the poll is between its own work: right away when it is idle, or as soon
  as the turn in progress ends. It never runs inside a turn.
- **A check only delays the next message.** A check takes a few seconds, a
  little longer while the device is busy with another download. Telegram and web
  chat messages that arrive meanwhile are answered right after it, Telegram
  first.
- **During an install, messages wait.** An install takes about two minutes.
  Telegram messages wait at Telegram, and web chat messages wait in the device's
  queue, which holds a few (when it is full the page says so). The web page and
  `/api/state` show the update in progress (`ota` reads `downloading`, then
  `verifying`, with `otaPct`), the screen says to keep the device powered on, and
  the ring shows progress. A successful install restarts the device, as any
  install does: the new firmware then answers the Telegram messages that waited,
  while web chat messages still queued on the device are lost with the restart.
  A failed install or a dry run hands the poll back to its messages at once.
- **One at a time.** A second check or install while one waits or runs is
  refused with `409 busy`, the same as while the worker runs it.

If the poll cannot take it either (Notifier mode, no poll task, or too little
free memory even for the download), the request is refused as before: `409` with
`err` `low-heap` and "The device is busy. Try again later. (ref U02)"

Telegram `/update` follows the same rule. It runs on the poll itself, so an
install it starts begins right after its reply is sent. When it first has to
check, it answers "Checking for updates. Send /update again in a minute to
install what it finds." instead of waiting for a check that can only start once
that reply is out.

The log shows where the work ran: `ota: otacheck handed to the Telegram poll
task`, then `ota: otacheck runs on the Telegram poll task`, and at the end
`ota: otacheck ran on the Telegram poll task, stack min free N B (M B before)`.
On its own worker the end line reads `ota: otacheck stack min free N B of 16384`.
The stack sizes stay as they are until bench runs show the real peaks.

## Notifier mode: OTA is heap-gated

OTA check and install refuse with `409` in Notifier mode and never run there. In
Notifier mode Bluetooth owns most of the internal SRAM, leaving less than the OTA
task-spawn floor (24 KB free internal plus a 16 KB largest block), and the gate
refuses rather than risk running out of memory during the TLS download and flash
write. To update a Notifier-mode device, reflash it over USB or switch it to
Orchestrator mode first.

## Going back to the earlier engine

Since v6.0.0 the new engine is the stable release, and v5.2.1 is the last over-the-air release
of the earlier engine. A device that stays on v5.2.x keeps working as it is and is offered the
latest version as its update.

**The way back after v6.0.0 is a cable.** Over the air a device installs only a newer release,
and no earlier-engine release is newer than v6.0.0. `/update back` first checks (send it again a
minute later), then answers "There's no earlier version to go back to over Wi-Fi (you're on
v6.5.1). (ref U08)", with the version it runs. The way back is a cable: turn automatic updates off (or
the device installs the latest version again by itself after the restart), then install the v5.2.1 image of the device's type over
USB ("The cable way back, step by step" below). The web flasher installs the latest version,
not v5.2.1, and starts the settings over.

v5.2.1 keeps two known defects that v6.0.0 cures, and no v5.2.x release follows to fix them: do
not use Format Card on it (format the card on a computer), and it can rarely restart by itself
just after a background task that used the network ends ([changelog](changelog.md)).

`/update back` installs over the air whenever the stable release is older than the running
firmware (if a later release goes back to the earlier engine). The device first moves to the
stable channel, checks it and names it; `/update back yes` installs it as a normal install does
(the battery check applies) and the device restarts on it in about two minutes.

When the stable release has no image for the device's release type (a test image, or a board
whose type is not known), `/update back` says "This device can't go back over Wi-Fi. (ref U05)"; the way back is the
cable (support's U05 row, "The cable way back, step by step" below), since the web flasher installs
the latest version; the type itself is in the device log. The Software update
panel says the same in place of "You are on the latest version." When no stable release is
published at all (a fork, or between releases), `/update back` says there is nothing to go back
to yet.

What stays: files, your rules and the conversation. The earlier engine shows the last 30 days of
messages and replies, the new engine's included, as plain text, without its tool results; its
summary is the one from before the update and catches up. For a few minutes after its restart it
re-reads the conversation in the background: until then its search and Memory page show older
messages as missing, oldest days first. They appear by themselves; a restart does not help.
Notes the new engine saved (`/data/notes`) stay on the device but are not read there; going
forward again finds them as they were.

## The cable way back, step by step
<!-- pack: exclude -->

1. Turn **Automatic updates** off on the device's web page (Device > Software update).
2. Download the v5.2.1 image of your board from the
   [v5.2.1 release](https://github.com/ristllin/nimbus-fw-releases/releases/tag/v5.2.1):
   `firmware-nimbus-tft.bin` for the Nimbus board (TFT and LED ring), `firmware-freenove.bin`
   for the Freenove 2.8 inch, `firmware-freenove-35.bin` for the 3.5 inch and
   `firmware-freenove-40.bin` for the 4.0 inch (the row you picked in the web flasher).
3. Get the update tool: clone the Nimbus source repository (`git clone`), then
   `pip install pyserial`. Find the board's serial port as in
   [Computer setup](quick-start/computer-setup.md).
4. If **Confirm USB updates** is on, arm **Allow USB update (60s)** in the device menu first.
5. Run `python3 tools/push_firmware.py --port <port> <image>` from the repository folder. It
   keeps the files, the settings and the conversation (see "Update over the USB cable" below).

## Rollback

Before the flip the device arms `otaPend/otaBoots/otaPrev` in NVS and reads them
back. If one did not land (a full settings storage), the install stops with
`storage_full` before the flip: an image that could never roll back is never
booted. The guard keys are critical, so the settings-storage reserve keeps room for
them (see the config and NVS reference). `otaupd::bootGuard()` (the first line of
`setup()`, raw NVS so it runs before every driver) counts boot attempts and flips
back to the untouched previous slot after 3 failures; an attempt it cannot store
counts as over budget, so a crash-looping image rolls back on a full storage too.
Healthy for 120 s (600 s if Wi-Fi never came up) marks the slot valid, once the
pending flag's clear has landed (it retries until it does). Power loss
mid-download touches only the inactive slot; power loss between guard-arm and flip
is disarmed as `aborted-preflip`.

## Update over the USB cable (local, unsigned, cable-gated)

Cloud OTA needs a published signed release, and a fresh ROM esptool flash needs
the physical BOOT button (unreachable over native USB on some units). The USB
serial update is a third path: the **running** firmware accepts a locally-built
`.bin` over the USB cable and installs it through the **same** esp_ota A/B engine,
rollback guard, and deferred restart as cloud OTA. Compared to cloud OTA it drops
everything that only makes sense for a remotely-fetched signed release: the HTTPS
fetch, the ECDSA signature check, the version-eligibility check, and the battery
install gate. The rollback guard read-back (`storage_full`) applies to it too. It keeps the streamed-sha256 integrity check. The
physical cable is the trust boundary (the same trust model esptool and the ROM
flash rely on), and the operator at the cable owns the power and version decision.
A peer on Wi-Fi cannot reach the serial stream, and a device that is never cabled
has the same trust surface as before.

```
python3 tools/push_firmware.py --port /dev/cu.usbmodemXXXX firmware.bin
```

The host tool opens the port, sends the image size and its sha256, streams the
image in 1 KB chunks each protected by a crc32 (with a per-chunk resend), then
sends the full-image sha256. The device verifies the streamed hash, arms the
rollback guard, flips the boot pointer, and restarts. A corrupt or interrupted
transfer leaves the spare slot untouched and the current firmware running, exactly
like cloud OTA. The device replies are single lines prefixed `NFWU ` so they are
easy to read amid ordinary log output. A device that answers `err busy` (it has just
started, or it is checking for an update) is asked again for 20 s.

- **No auth by default.** The cable is the trust boundary. A backend confirm gate
  exists for anyone who wants to close the "plugged into an untrusted host" case:
  the store flag `usbUpdateConfirm` (default OFF), when ON, makes the device refuse
  a USB update (`err confirm`) until a 60 s window is armed. The gate defaults OFF so
  it never affects the common path. It is controlled from both surfaces: a "Confirm
  USB updates" toggle in the device menu (Settings > Software update) and on the web
  page's Software update panel, plus an "Allow USB update (60s)" action row in that device menu
  (shown only when the toggle is on) that arms the window.
- **Reuse, not a second engine.** The listener calls the same single-flight guard
  as cloud OTA (a USB push refuses `busy` while a background check is running, and
  vice versa) and the same arm-before-flip commit order, so the rollback guarantee
  is identical.
- The listener is compiled into production builds only; the `test` and
  notifier-debug builds keep their own Serial readers.

## Testing
<!-- pack: exclude -->

- Host: `pio test -e native -f test_ota_logic` (version/manifest/policy core +
  the signed-message golden, cross-checked against `tools/make_manifest.py
  --print-message`; the battery `installGate` branches and the health advisory;
  the definitive `checkResult` mapping incl. reachable-vs-unreachable; and the async check-flow
  class in `test_check_async_lifecycle`: single-flight over every state, so a
  second check while one is in flight can never start a second fetch, and the
  polled verdict is `pending` only until the check settles).
- Host (USB path): `pio test -e native -f test_usbfw_proto` (crc32 vectors, the
  START-header and chunk framing round-trips, and the arm-before-flip commit-order
  sequence, incl. that a failed flip disarms the pending guard).
- HIL: `python3 -m pytest tests/hil/test_ota.py -m net --allow-hardware` -
  local self-signed TLS server (flips `tlsVerify` off/on), test-key-signed
  manifest, real dry-run E2E, sha-fail + sig-fail negatives, 302 redirect hop.
- HIL (release gate): `python3 -m pytest
  tests/hil/test_l29_release_gate.py::TestOtaCheckAnswersFast -m net
  --allow-hardware` times `POST /api/ota/check` over the LAN (must accept in
  under 2 s, off the web task) and polls `/api/state` until `otaResult` is
  definitive. Set `NIMBUS_OTA_MANIFEST_URL` to point the check at a test manifest of your own
  (else it runs against the real feed). The tunnel property follows from the fast
  LAN answer.
- Host (hold and candidate): `pio test -e native -f test_ota_logic -f test_head_qual`
  (holdHeads parsing, the last-match rule, an unknown model held, a malformed
  field refusing the manifest, the channel file, the candidate URL and pick, the
  truncated-download verdict, and the table's rendered hold against its own
  lookup) and `python3 tools/test_make_manifest.py` (the same holdHeads golden).
- Bench (hold and candidate): `python3 tests/hil/ota_rehearsal.py --leg
  hold-candidate --serve <test build firmware.bin> ...` on a unit running the test
  build: a held stable release, the candidate on the candidate channel with a dry
  install, a malformed and a missing candidate falling back, a truncated candidate
  download failing, and no slot flip. Console: `OTACHAN candidate|stable`, and
  `OTA?` reports `held=` and `chan=`.
- Host (the owner switch): `pio test -e native -f test_ota_channel -f
  test_orch_command_parse` (every combination of file faults ends on stable, the
  one line per state, `/ota` owner-only in the verb table, the route sets the
  channel only on an authenticated POST naming a channel, 401 reads nothing).
- HIL (the owner switch): `python3 -m pytest tests/hil/test_ota_channel.py -m net
  --allow-hardware` with `NIMBUS_TEST_IP` and `NIMBUS_TEST_TOKEN`: the route's
  auth, method and value checks, set and show both ways, `/ota` through the web
  chat, and the device left on stable.
- Rollback drill (console, `env:test`, both slots flashed): `OTASIM arm app0`
  (label from `OTA?` `slot=`) + `OTASIM crash` + `REBOOT` → three synthetic
  crash-boots → device returns on the previous slot with `lastOta=rollback`.
