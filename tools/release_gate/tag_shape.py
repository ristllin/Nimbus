#!/usr/bin/env python3
"""Release tag shape gate: which release channel does a pushed tag drive?

.github/workflows/release.yml serves two release channels, each started by its own tag:

  ota      vX.Y.Z or vX.Y.Z-rc...     the firmware OTA release AND the nimbusd:<tag> image
  virtual  vn-vX.Y.Z or vn-vX.Y.Z-N   ONLY the nimbusd:<tag> Virtual Nimbus image: no
                                      firmware build, no OTA manifest, no web-flash

Both live in release.yml because the registry credential (keyless workload identity) is
issued only to that workflow on a pushed refs/tags/v* tag, and "vn-..." starts with "v".
The registry never moves an existing tag, so a repeat virtual release for the same
firmware version takes the next -N (vn-v4.5.7, vn-v4.5.7-1, vn-v4.5.7-2, ...).

Either shape must name the CURRENT version of the engine it ships (the image reports it as
`fw`), and the tag becomes the image tag, so it must be a valid image tag. Anything else is
refused, so no job runs on a tag it was not meant for.

Which version (lane E2-Z4, audit G20): include/version.h has two lines, the quoted
NIMBUS_FW_VERSION (engine 1) and NIMBUS_FW_VERSION_ENGINE2 (what an engine-2 image reports).
A firmware tag names the version of the engine its release builds: the rows of
tools/release/variants.json it ships (candidate.variants when candidate.tag equals the tag,
else the stable variants), each resolved through platformio.ini (check_engine_filter.PioIni,
so the stable rows follow [engine_default]). Rows of two engines are refused. So before
RB-FLIP a v5.9.0 tag passes only with a candidate entry of engine-2 envs, and after it the
stable tag names the engine-2 line. A virtual tag always names the quoted line: nimbusd
builds engine 1 (nimbusd/Makefile sets no NIMBUS_ENGINE).

Usage:
    python3 tools/release_gate/tag_shape.py --tag "$GITHUB_REF_NAME"
Prints and appends to $GITHUB_OUTPUT (when set) `channel=<ota|virtual>`, `fw=<the version the
tag names>` and `nimbusd=<true|false>`: true when the nimbusd image would report that fw
(the smoke compares against fw); false on an engine-2 firmware tag, where release.yml skips
the nimbusd image (an engine-1 image tagged with an engine-2 version would be misleading).
Exit 0 = accepted, 1 = refused (a ::error:: line says why).
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
VERSION_H = REPO / "include" / "version.h"

OTA = "ota"
VIRTUAL = "virtual"
CHANNELS = (OTA, VIRTUAL)
VIRTUAL_PREFIX = "vn-"

_VERSION_RE = re.compile(r'^\s*#define\s+NIMBUS_FW_VERSION\s+"([^"]*)"', re.MULTILINE)
_ENGINE2_RE = re.compile(r'^\s*#define\s+NIMBUS_FW_VERSION_ENGINE2\s+"([^"]*)"', re.MULTILINE)
# What a container registry accepts as a tag (the git tag is pushed as nimbusd:<tag>).
# Both patterns are used with fullmatch: a `$` anchor would also admit a trailing newline.
_IMAGE_TAG_RE = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}")
# The -N of a repeat virtual release: a positive integer, no leading zero.
_SEQ_RE = re.compile(r"[1-9][0-9]*")


def read_version(text: str) -> str | None:
    """NIMBUS_FW_VERSION from the text of include/version.h, or None if absent/empty."""
    m = _VERSION_RE.search(text)
    return m.group(1) if m and m.group(1) else None


def read_engine2_version(text: str) -> str | None:
    """NIMBUS_FW_VERSION_ENGINE2 from the text of include/version.h, or None if absent/empty."""
    m = _ENGINE2_RE.search(text)
    return m.group(1) if m and m.group(1) else None


def release_engine(tag: str, root: Path = REPO) -> tuple[int | None, str]:
    """(engine, reason): the engine every firmware row this tag would ship builds; None = refused.

    The rows are tools/release/variants.json's candidate.variants when candidate.tag equals the tag
    (publish_candidate.make_plan's rule), else its stable variants; each env resolves through
    root/platformio.ini (so the stable rows follow [engine_default])."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import check_engine_filter  # noqa: E402  (pure python: the gate job has no PlatformIO)

    try:
        table = json.loads((root / "tools" / "release" / "variants.json").read_text(encoding="utf-8"))
        cand = table.get("candidate") or {}
        rows = cand.get("variants") if cand.get("tag") and cand.get("tag") == tag else table.get("variants")
        ini = check_engine_filter.PioIni(str(root / "platformio.ini"))
        engines = {ini.engine(r["env"]) for r in rows}
    except Exception as e:  # noqa: BLE001 - an unreadable table or ini refuses, never guesses
        return None, f"cannot tell the engine of this release: {type(e).__name__}: {e}"
    if len(engines) != 1:
        return (
            None,
            f"the release rows of {tag} build {len(engines)} engines ({sorted(engines)}): one release, one engine",
        )
    return engines.pop(), ""


def classify(
    tag: str, version: str | None, engine2_version: str | None = None, engine: int = 1
) -> tuple[str | None, str]:
    """(channel, reason) for `tag` against NIMBUS_FW_VERSION `version`; channel None = refused.

    A firmware tag of an engine-2 release (`engine` 2) names `engine2_version` instead."""
    if not version:
        return None, "include/version.h has no NIMBUS_FW_VERSION"
    if not _IMAGE_TAG_RE.fullmatch(tag):
        return None, f"tag {tag!r} is not a valid image tag (letters, digits, '_', '.', '-'; at most 128)"
    if tag.startswith(VIRTUAL_PREFIX):
        return _classify_virtual(tag, version)
    name = "NIMBUS_FW_VERSION"
    if engine == 2:
        if not engine2_version:
            return None, "an engine-2 release, but include/version.h has no NIMBUS_FW_VERSION_ENGINE2"
        version, name = engine2_version, "NIMBUS_FW_VERSION_ENGINE2 (the rows build engine 2)"
    # Firmware tags: exactly the pre-existing gate, "$VER" or "$VER"-rc* (anything after -rc).
    if tag == version or tag.startswith(version + "-rc"):
        return OTA, f"firmware release {tag} of {version}"
    return None, (
        f"tag {tag} != {name} {version} (firmware: {version} or {version}-rcN; "
        f"virtual: {VIRTUAL_PREFIX}{version} or {VIRTUAL_PREFIX}{version}-N)"
    )


def _classify_virtual(tag: str, version: str) -> tuple[str | None, str]:
    rest = tag.removeprefix(VIRTUAL_PREFIX)
    if rest == version:
        return VIRTUAL, f"virtual release {tag} of {version}"
    if rest.startswith(version + "-"):
        seq = rest.removeprefix(version + "-")
        if _SEQ_RE.fullmatch(seq):
            return VIRTUAL, f"virtual release {tag} of {version}"
        return None, f"virtual tag {tag}: -{seq} is not a release number (use -1, -2, ...)"
    return None, (
        f"virtual tag {tag} does not name NIMBUS_FW_VERSION {version} "
        f"(expected {VIRTUAL_PREFIX}{version} or {VIRTUAL_PREFIX}{version}-N)"
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Decide the release channel of a pushed tag.")
    ap.add_argument("--tag", default=os.environ.get("GITHUB_REF_NAME", ""), help="default: $GITHUB_REF_NAME")
    ap.add_argument("--version-h", type=Path, default=VERSION_H, help="default: include/version.h")
    ap.add_argument("--root", type=Path, default=REPO, help="repo root: variants.json and platformio.ini")
    args = ap.parse_args(argv)

    try:
        text = args.version_h.read_text(encoding="utf-8")
    except OSError as e:
        print(f"::error::cannot read {args.version_h}: {e}")
        return 1
    version, engine2_version = read_version(text), read_engine2_version(text)
    print(f"tag={args.tag} version.h={version} engine2={engine2_version}")
    engine = 1
    if version and not args.tag.startswith(VIRTUAL_PREFIX):
        engine, why = release_engine(args.tag, args.root)
        if engine is None:
            print(f"::error::{why}")
            return 1
    elif version and engine2_version and release_engine(engine2_version, args.root)[0] == 2:
        # Lane E2-FLIP: nimbusd builds engine 1; on a tree whose stable release builds engine 2 its quoted
        # line (v5.1.99 on main) is no release, so a hosted image is cut from the released engine's branch.
        print(
            f"::error::tag {args.tag}: this tree's stable release builds engine 2, so its engine-1 line {version} "
            "is no release; cut a hosted (nimbusd) image from the released engine's branch (release/v5.2.x)"
        )
        return 1
    channel, reason = classify(args.tag, version, engine2_version, engine)
    if channel is None:
        print(f"::error::{reason}")
        return 1
    fw = engine2_version if channel == OTA and engine == 2 else version
    nimbusd = "true" if fw == version else "false"  # nimbusd builds engine 1 and reports the quoted line
    # fw_e2: the engine-2 line, which the image's engine-2 smoke compares against (lane E2-Z7, G29).
    lines = f"channel={channel}\nfw={fw}\nnimbusd={nimbusd}\nfw_e2={engine2_version or ''}\n"

    out = os.environ.get("GITHUB_OUTPUT")
    if out:
        with open(out, "a", encoding="utf-8") as f:
            f.write(lines)
    elif os.environ.get("GITHUB_ACTIONS") == "true":
        # In a workflow the jobs gate on this output; without it every job would skip
        # and the run would read green having shipped nothing. Fail closed instead.
        print("::error::GITHUB_OUTPUT is not set, so the channel cannot reach the jobs")
        return 1
    print(lines, end="")
    print(reason)
    return 0


if __name__ == "__main__":
    sys.exit(main())
