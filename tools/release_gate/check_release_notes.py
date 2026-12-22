#!/usr/bin/env python3
"""Release notes gate: every OTA release carries one short line for its owners.

The OTA release manifest has a `notes` field that the device already reads into a
96-byte field (95 characters and the terminator, lib/core ota_logic.h), shows on the
web page's Software update panel, and hands the assistant after the update so it can
tell the owner what changed. The release workflow fills it from
docs/release-notes/<tag>.txt; this gate refuses a release whose line is missing or
would not survive that field intact.

The line must be: one line (a single trailing newline is fine), 1 to 95 bytes,
printable ASCII (the device screen and serial are ASCII only, and a multi-byte
character could be cut in half at the 95-byte edge), and in plain words: no ticket
numbers.

Which tags need one (the channels tag_shape.py decides):
  vX.Y.Z           an OTA release: the line is required.
  vX.Y.Z-rcN       a release candidate: its own file, else vX.Y.Z.txt, else none; a
                   line it has is still checked.
  vn-...           a Virtual Nimbus image only (no OTA manifest): no line.
The release workflow runs this in its first job (tag-shape), which every build and
publish job needs, so a missing line stops the release before anything is built or
pushed. The tools/release_gate tests also check the current include/version.h on
every push, so a version bump without its line fails CI before anyone tags.

Usage:
    python3 tools/release_gate/check_release_notes.py --tag "$GITHUB_REF_NAME" [--print]
    python3 tools/release_gate/check_release_notes.py      # the include/version.h version
--print writes the line alone to stdout (what release.yml passes to make_manifest.py).
Exit 0 = the line is good; 1 = refused (a ::error:: line says why).
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tag_shape  # noqa: E402  (the channel prefixes: one source)

REPO = Path(__file__).resolve().parents[2]
NOTES_DIR = REPO / "docs" / "release-notes"
VERSION_H = REPO / "include" / "version.h"
CHANGELOG = REPO / "docs" / "changelog.md"
PLACEHOLDERS = ("_to be filled", "FINAL RUN FIGURES", "@@")  # the marked place for the final run's figures
_LANE_MARK_RE = re.compile(r"\[[A-Z]{2,}\d+\](?!\()")  # a draft's note of whose change a line is: "[LAT3]"
MAX_BYTES = 95  # the device's notes field is char[96] (ota_logic.h ManifestInfo::notes)

_VERSION_RE = re.compile(r'^\s*#define\s+NIMBUS_FW_VERSION\s+"([^"]*)"', re.MULTILINE)
_TICKET_RE = re.compile(r"\bCUM-\d+\b")  # the project tracker's issue ids


def current_version(text: str) -> str | None:
    m = _VERSION_RE.search(text)
    return m.group(1) if m and m.group(1) else None


def candidates(tag: str) -> list[Path]:
    """The files a tag may take its line from, in order: its own, then (for -rc) its version's."""
    out = [NOTES_DIR / f"{tag}.txt"]
    if "-rc" in tag:
        out.append(NOTES_DIR / f"{tag.split('-rc', 1)[0]}.txt")
    return out


def check_line(raw: bytes) -> tuple[str | None, str]:
    """(line, "") when `raw` is a good notes file, else (None, why)."""
    text = raw[:-1] if raw.endswith(b"\n") else raw
    if b"\n" in text or b"\r" in text:
        return None, "must be a single line"
    if not text.strip():
        return None, "is empty"
    if len(text) > MAX_BYTES:
        return None, f"is {len(text)} bytes; the device keeps {MAX_BYTES}"
    if any(b < 0x20 or b > 0x7E for b in text):
        return None, "must be printable ASCII (no tabs, accents, emoji or dashes outside ASCII)"
    line = text.decode("ascii")
    if line != line.strip():
        return None, "has spaces at an end"
    t = _TICKET_RE.search(line)
    if t:
        return None, f"names a ticket ({t.group(0)}); release notes are for owners, in plain words"
    return line, ""


def notes_for(tag: str) -> tuple[str | None, str]:
    """(line, "") for `tag`, else (None, why naming the file to write)."""
    for path in candidates(tag):
        if path.is_file():
            line, why = check_line(path.read_bytes())
            rel = path.relative_to(REPO)
            return (line, "") if line else (None, f"{rel} {why}")
    names = " or ".join(str(p.relative_to(REPO)) for p in candidates(tag))
    return None, f"no release notes for {tag}: write one line of at most {MAX_BYTES} bytes to {names}"


REQUIRED, OPTIONAL, NONE = "required", "optional", "none"


def policy(tag: str) -> str:
    """Whether `tag` needs a line: required (an OTA release), optional (a release
    candidate), none (a Virtual Nimbus image tag, which has no OTA manifest)."""
    if tag.startswith(tag_shape.VIRTUAL_PREFIX):
        return NONE
    if "-rc" in tag:
        return OPTIONAL
    return REQUIRED


def line_for(tag: str) -> tuple[str | None, str]:
    """The line `tag` carries ("" when it needs none and has none), else (None, why)."""
    pol = policy(tag)
    if pol == NONE:
        return "", f"{tag} is a Virtual Nimbus image tag: no release notes line"
    line, why = notes_for(tag)
    if line is None and pol == OPTIONAL and why.startswith("no release notes"):
        return "", f"{tag} is a release candidate with no line: none is sent"
    return line, why


def default_tag(text: str) -> str | None:
    """The version the stable release builds (lane E2-FLIP): the engine-2 line when the stable rows build
    engine 2 (tag_shape.release_engine, so it follows [engine_default]), else NIMBUS_FW_VERSION."""
    engine2 = tag_shape.read_engine2_version(text)
    if engine2:
        engine, _ = tag_shape.release_engine(engine2)
        if engine == 2:
            return engine2
    return current_version(text)


def placeholder_in_entry(tag: str) -> str:
    """The placeholder the changelog entry of `tag`'s version still holds, or "" (lane E2-FLIP).

    The entry runs from its "## vX.Y.Z" heading to the next "## " heading; a tag's -rc suffix is dropped."""
    version = re.sub(r"-rc.*$", "", tag)
    try:
        text = CHANGELOG.read_text(encoding="utf-8")
    except OSError:
        return ""
    m = re.search(rf"^## {re.escape(version)}\b.*?(?=^## |\Z)", text, re.M | re.S)
    if not m:
        return ""
    lane = _LANE_MARK_RE.search(m.group(0))
    return next((p for p in PLACEHOLDERS if p in m.group(0)), lane.group(0) if lane else "")


def main(argv: "list[str] | None" = None) -> int:
    ap = argparse.ArgumentParser(description="Release notes gate (one line per OTA release)")
    ap.add_argument("--tag", help="the release tag (default: the version the stable release builds)")
    ap.add_argument("--print", action="store_true", help="print only the line, for the workflow")
    args = ap.parse_args(argv)
    tag = args.tag or default_tag(VERSION_H.read_text())
    if not tag:
        print("::error::include/version.h has no NIMBUS_FW_VERSION")
        return 1
    line, why = line_for(tag)
    if line is None:
        print(f"::error::release notes: {why}")
        return 1
    # A release candidate (-rcN) may go without its figures, as it may without its line; the final tag may not.
    if args.tag and "-rc" not in tag and (held := placeholder_in_entry(tag)):
        print(f"::error::release notes: the changelog entry of {tag} still holds {held!r}: fill it before the tag")
        return 1
    if args.print:
        print(line)
    elif line:
        print(f"release notes for {tag}: OK ({len(line)} bytes): {line}")
    else:
        print(f"release notes: {why}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
