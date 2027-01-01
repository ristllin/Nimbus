#!/usr/bin/env python3
"""Nimbus docs pack generator - curated docs/ -> lib/core/include/nimbus/docs_pack_gz.h

Gives the Orchestrator MODEL access to the device's own documentation on-board
(the docs.list / docs.search / docs.read tools). The pack is a table of
sections embedded as flash rodata, so it rides firmware.bin (an OTA update ships
MATCHING docs - no version skew, no SD sync, no LittleFS image).

Each pack is written twice from the same sections:
  - docs_pack_gz.h, the one an image links: ids and titles plain, the bodies back
    to back in gzip blocks of up to BLOCK_MAX bytes (lane E2-SIZE1), so a read
    unpacks one block into about 17 KB of PSRAM (lib/core/src/docs_pack.cpp);
  - docs_pack_data.h, the same sections as readable text. No image links it: it is
    what a reviewer, the word lints and test_docs_pack read, and the test compares
    every section the reader returns with it.

Sections are split at BUILD time on `##` headings; anything larger than
MAX_BODY (~3.5 KB) is further split at `###` sub-headings, then at paragraph
boundaries, so every body fits comfortably under the head-loop's per-tool-result
clamp (4 KB floor). Section id = `<file-slug>#<heading-slug>`.
A `<!-- pack: exclude -->` line directly under a `##` heading keeps that section
on the published site but out of the pack (maintainer-only sections are not
about the shipped device, and the pack is flash). A `<!-- pack: new engine -->`
line there keeps it out of the earlier engine's pack only.

Deterministic + idempotent: running it twice produces byte-identical headers (no
time stamp, and a block that already holds its text keeps its bytes: tools/gz_embed.py). The output is COMMITTED (like
include/web/ui_logo.h and src/sfx/sfx_basic_data.h) so CI builds without python.

Run from the repo root:  python3 tools/gen_docs_pack.py
With --check: exit 1 when a committed header differs from the curated docs/
(pre-commit hook docs-pack-fresh runs this, so a docs/ edit cannot ship a
stale pack).
"""

from __future__ import annotations

import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import gz_embed  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "lib" / "core" / "include" / "nimbus" / "docs_pack_data.h"
OUT_GZ = ROOT / "lib" / "core" / "include" / "nimbus" / "docs_pack_gz.h"
# The engine-2 pack (lane E2-Z3, gap G78): an engine-2 image (-DNIMBUS_ENGINE=2) links this one
# instead (lib/core/src/docs_pack.cpp), so its model reads engine 2's tools and commands only.
OUT_E2 = ROOT / "lib" / "core" / "include" / "nimbus" / "docs_pack_e2_data.h"
OUT_E2_GZ = ROOT / "lib" / "core" / "include" / "nimbus" / "docs_pack_e2_gz.h"

# Curated: capability-relevant docs the model should consult before claiming
# what it can or cannot do. Maintainer-only notes, hardware/build-* fab guides,
# and prompt samples are excluded on purpose (not about the shipped device).
CURATED = [
    "docs/orchestrator-world.md",
    "docs/reference/tool-catalog.md",
    "docs/tools-and-commands.md",
    "docs/hardware.md",
    "docs/reference/turn-contract.md",
    "docs/sub-sessions.md",
    "docs/connectors.md",
    "docs/reference/connector-details.md",
    "docs/modes-and-signals.md",
    "docs/led-ux.md",
    "docs/memory.md",
    "docs/turn-anatomy.md",
    "docs/people-and-privacy.md",
    "docs/spend-ceiling.md",
    "docs/notifier-status-language.md",
]

# The engine-2 pack: engine 2's own pages (docs/plain/) and the pages that hold for both engines
# (the board, updates and the way back, the device's signals and settings, the spend ceiling).
# The engine-1 pages (its tool catalog, turn contract, memory, world, sub-sessions, connectors on
# its loop) stay out: an engine-2 model would read tools it cannot call.
CURATED_E2 = [
    # Lane E2-KNOW1: what a new person asks about comes first (ties in a search keep table order), the board's last.
    "docs/plain/help.md",
    "docs/connectors.md",
    "docs/plain/connect/which-key.md",
    "docs/plain/connect/mistral-accounts.md",
    "docs/plain/connect/browser-sign-in.md",
    "docs/plain/connect/gmail.md",
    "docs/plain/connect/google-calendar.md",
    "docs/plain/connect/google-drive.md",
    "docs/plain/connect/outlook.md",
    "docs/plain/connect/slack.md",
    "docs/plain/connect/notion.md",
    "docs/plain/connect/linear.md",
    "docs/plain/connect/atlassian.md",
    "docs/plain/connect/todoist.md",
    "docs/plain/connect/calendly.md",
    "docs/plain/connect/fastmail.md",
    "docs/plain/connect/sentry.md",
    "docs/plain/connect/github.md",
    "docs/plain/connect/stripe.md",
    "docs/plain/connect/airtable.md",
    "docs/plain/connect/zapier.md",
    "docs/plain/connect/hubspot.md",
    "docs/plain/connect/asana.md",
    "docs/plain/connect/custom-server.md",
    "docs/quick-start/provider-keys.md",
    "docs/cloud/cumulo-key.md",
    "docs/cloud/virtual-nimbus-telegram.md",
    "docs/plain/engine2.md",
    # E2-Z15 item 14: engine 2's own names (e2-*), so no slug of the engine-1 pages is in this pack.
    "docs/plain/e2-tools-and-commands.md",
    "docs/plain/e2-tool-catalog.md",
    "docs/plain/e2-memory.md",
    "docs/plain/e2-world.md",
    "docs/plain/guides.md",
    "docs/plain/tables.md",
    "docs/spend-ceiling.md",
    "docs/modes-and-signals.md",
    "docs/ota.md",
    "docs/led-ux.md",
    "docs/notifier-status-language.md",
    "docs/hardware.md",
]

MAX_BODY = 3500  # target ceiling per section body (bytes, UTF-8)
BLOCK_MAX = 16 * 1024  # the most text one gzip block unpacks to (kDocsBlockMax, nimbus/docs_pack.h)
RAW_DELIM = "NIMBUSDOC"  # raw-string delimiter - must not occur in any doc
PACK_EXCLUDE = "<!-- pack: exclude -->"  # under a `##` heading: site-only section, not packed
PACK_NEW_ENGINE = "<!-- pack: new engine -->"  # under a `##` heading: in the engine-2 pack only (lane E2-SPD1)


def slugify(text: str) -> str:
    """Heading text -> id slug: lowercase ascii, runs of non-alnum -> '-'."""
    s = text.lower()
    s = re.sub(r"[^a-z0-9]+", "-", s)
    return s.strip("-") or "section"


def is_fence(line: str) -> bool:
    ls = line.lstrip()
    return ls.startswith("```") or ls.startswith("~~~")


def split_top(lines: list[str], marker: str) -> list[tuple[str | None, list[str]]]:
    """Split lines at headings of the given marker (e.g. '## ') OUTSIDE code
    fences. Returns [(heading_text_or_None, body_lines), ...]; the first tuple
    is the preamble (heading None), possibly empty."""
    chunks: list[tuple[str | None, list[str]]] = [(None, [])]
    fenced = False
    for line in lines:
        if is_fence(line):
            fenced = not fenced
            chunks[-1][1].append(line)
            continue
        if not fenced and line.startswith(marker):
            chunks.append((line[len(marker) :].strip(), []))
        else:
            chunks[-1][1].append(line)
    return chunks


def strip_blank(lines: list[str]) -> list[str]:
    a, b = 0, len(lines)
    while a < b and not lines[a].strip():
        a += 1
    while b > a and not lines[b - 1].strip():
        b -= 1
    return lines[a:b]


def paragraphs(lines: list[str]) -> list[list[str]]:
    """Split at blank lines OUTSIDE code fences; a fenced block stays atomic."""
    out: list[list[str]] = []
    cur: list[str] = []
    fenced = False
    for line in lines:
        if is_fence(line):
            fenced = not fenced
            cur.append(line)
            continue
        if not fenced and not line.strip():
            if cur:
                out.append(cur)
                cur = []
        else:
            cur.append(line)
    if cur:
        out.append(cur)
    return out


def is_table_separator(line: str) -> bool:
    """A markdown table's `|---|---|` alignment row: only pipes, dashes, colons
    and spaces. It carries no content (the header row implies the columns), so
    the pack drops it; the website renders from docs/ and keeps it."""
    s = line.strip()
    return "|" in s and "-" in s and set(s) <= set("|-: ")


def trim_pack_body(lines: list[str]) -> list[str]:
    """Drop what never renders: HTML comment lines, table alignment rows and
    runs of blank lines, all only outside code fences (fences keep every byte).
    The on-device pack is flash, and the rendered page is unchanged."""
    out: list[str] = []
    fenced = False
    blanks = 0
    for line in lines:
        if is_fence(line):
            fenced = not fenced
            out.append(line)
            continue
        if fenced:
            out.append(line)
            continue
        stripped = line.strip()
        if stripped.startswith("<!--") and stripped.endswith("-->"):
            continue
        if is_table_separator(line):
            continue
        if not stripped:
            blanks += 1
            if blanks > 1:
                continue
            out.append(line)
            continue
        blanks = 0
        out.append(line)
    return out


def body_bytes(lines: list[str]) -> int:
    return len("\n".join(lines).encode("utf-8"))


def hard_split(lines: list[str]) -> list[list[str]]:
    """Last resort: pack LINES greedily up to MAX_BODY (a single paragraph /
    fenced block / table bigger than the cap). Never splits mid-line, so a
    multi-byte codepoint can never be cut."""
    parts: list[list[str]] = []
    cur: list[str] = []
    for line in lines:
        if cur and body_bytes(cur + [line]) > MAX_BODY:
            parts.append(cur)
            cur = []
        cur.append(line)
    if cur:
        parts.append(cur)
    return parts


def pack_paragraphs(lines: list[str]) -> list[list[str]]:
    """Split an oversized body at paragraph boundaries, packing greedily."""
    parts: list[list[str]] = []
    cur: list[str] = []
    for para in paragraphs(lines):
        if body_bytes(para) > MAX_BODY:
            if cur:
                parts.append(cur)
                cur = []
            parts.extend(hard_split(para))
            continue
        cand = cur + ([""] if cur else []) + para
        if cur and body_bytes(cand) > MAX_BODY:
            parts.append(cur)
            cur = list(para)
        else:
            cur = cand
    if cur:
        parts.append(cur)
    return parts


class Section:
    def __init__(self, sid: str, title: str, body: str):
        self.id = sid
        self.title = title
        self.body = body


def unique(slug: str, seen: set[str]) -> str:
    out = slug
    n = 2
    while out in seen:
        out = f"{slug}-{n}"
        n += 1
    seen.add(out)
    return out


def packed(h2_lines: list[str], engine2: bool) -> bool:
    """False for a section marked out of this pack: `<!-- pack: exclude -->` (any pack) or
    `<!-- pack: new engine -->` (the earlier engine's pack: its device has none of it)."""
    mark = h2_lines[0].strip() if h2_lines else ""
    return not (mark == PACK_EXCLUDE or (mark == PACK_NEW_ENGINE and not engine2))


def sections_for_file(path: pathlib.Path, fslug: str, engine2: bool = False) -> tuple[str, list[Section]]:
    text = path.read_text(encoding="utf-8")
    lines = text.split("\n")

    # File title: the first H1 outside a fence; the line is consumed.
    ftitle = fslug
    fenced = False
    for i, line in enumerate(lines):
        if is_fence(line):
            fenced = not fenced
            continue
        if not fenced and line.startswith("# "):
            ftitle = line[2:].strip()
            lines = lines[:i] + lines[i + 1 :]
            break

    seen: set[str] = set()
    secs: list[Section] = []

    def emit(slug_base: str, title: str, body_lines: list[str]) -> None:
        body_lines = strip_blank(trim_pack_body(body_lines))
        if not body_lines:
            return
        if body_bytes(body_lines) <= MAX_BODY:
            sid = f"{fslug}#{unique(slug_base, seen)}"
            secs.append(Section(sid, title, "\n".join(body_lines)))
            return
        parts = pack_paragraphs(body_lines)
        n = len(parts)
        for k, part in enumerate(parts, start=1):
            slug = slug_base if k == 1 else f"{slug_base}-{k}"
            sid = f"{fslug}#{unique(slug, seen)}"
            secs.append(Section(sid, f"{title} ({k}/{n})", "\n".join(part)))

    for h2, h2_lines in split_top(lines, "## "):
        if h2 is None:
            emit("intro", ftitle, h2_lines)
            continue
        # A `<!-- pack: exclude -->` line right under the `##` heading keeps the
        # section on the published site (HTML comments render as nothing) but out
        # of the flash pack: maintainer-only sections are not about the shipped
        # device, and the pack is flash.
        if not packed(h2_lines, engine2):
            continue
        h2_slug = slugify(h2)
        if body_bytes(strip_blank(h2_lines)) <= MAX_BODY:
            emit(h2_slug, h2, h2_lines)
            continue
        # Oversized H2: split at ### sub-headings first (each gets its own id).
        subs = split_top(h2_lines, "### ")
        if len(subs) == 1:
            emit(h2_slug, h2, h2_lines)  # no sub-headings -> paragraph packing
            continue
        for h3, h3_lines in subs:
            if h3 is None:
                emit(h2_slug, h2, h3_lines)
            else:
                emit(f"{h2_slug}-{slugify(h3)}", f"{h2} - {h3}", h3_lines)

    return ftitle, secs


def cstr(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def load(curated: "list[str] | None", engine2: bool) -> "list[tuple[str, str, list[Section]]] | int":
    """[(slug, title, sections)] of every curated file, or 1 after saying what is wrong."""
    files: list[tuple[str, str, list[Section], str]] = []
    for rel in CURATED if curated is None else curated:
        p = ROOT / rel
        if not p.is_file():
            print(f"missing curated doc: {rel}", file=sys.stderr)
            return 1
        fslug = p.stem
        if any(f[0] == fslug for f in files):
            print(f"file-slug collision: {fslug}", file=sys.stderr)
            return 1
        ftitle, secs = sections_for_file(p, fslug, engine2)
        for s in secs:
            if RAW_DELIM in s.body:
                print(f"raw-string delimiter {RAW_DELIM} appears in {s.id}", file=sys.stderr)
                return 1
        files.append((fslug, ftitle, secs, rel))
    return files


def top(engine2: bool, lines: "list[str]") -> "list[str]":
    """The lines every generated header starts with."""
    w = ["// GENERATED by tools/gen_docs_pack.py - edit docs/, re-run. DO NOT EDIT."]
    if engine2:
        w.append("// The ENGINE-2 pack (CURATED_E2), for an image built with -DNIMBUS_ENGINE=2.")
    return (
        w + lines + ["#pragma once", '#include "nimbus/docs_pack.h"', "", "namespace nimbus {", "namespace docs {", ""]
    )


END = ["", "}  // namespace docs", "}  // namespace nimbus", ""]


def render(curated: "list[str] | None" = None, engine2: bool = False) -> "str | int":
    """The readable header (docs_pack_data.h)."""
    files = load(curated, engine2)
    if isinstance(files, int):
        return files
    nsec = sum(len(f[2]) for f in files)
    pack_bytes = sum(
        len(s.body.encode("utf-8")) + len(s.id) + len(s.title.encode("utf-8")) for f in files for s in f[2]
    )
    raw = sum((ROOT / rel).stat().st_size for rel in (CURATED if curated is None else curated))
    w = top(
        engine2,
        [
            "// The device's own documentation as readable text: for reviewers, the word lints and",
            f"// test_docs_pack. No image links this file: {'docs_pack_e2_gz.h' if engine2 else 'docs_pack_gz.h'} is the pack that rides firmware.bin.",
            f"// {len(files)} files, {nsec} sections, ~{pack_bytes / 1024:.0f} KB (from {raw / 1024:.0f} KB of markdown).",
        ],
    )
    w.append("inline constexpr DocText kDocsTexts[] = {")
    for fslug, _ftitle, secs, _rel in files:
        w.append(f"  // ---- {fslug} ----")
        for s in secs:
            w.append(f"  {{{cstr(s.id)}, {cstr(s.title)},")
            w.append(f'   R"{RAW_DELIM}({s.body}){RAW_DELIM}"}},')
    w.append("};")
    w.append(f"inline constexpr size_t kDocsTextCount = {nsec};")
    return "\n".join(w + END)


def blocks_of(secs: "list[Section]") -> "tuple[list[bytes], list[tuple[int, int, int]]]":
    """The bodies back to back in blocks of up to BLOCK_MAX bytes, a section never split, and
    each section's (block, at, length)."""
    blocks, places = [b""], []
    for s in secs:
        body = s.body.encode("utf-8")
        if len(blocks[-1]) + len(body) > BLOCK_MAX:
            blocks.append(b"")
        places.append((len(blocks) - 1, len(blocks[-1]), len(body)))
        blocks[-1] += body
    return blocks, places


def render_gz(old: str, curated: "list[str] | None" = None, engine2: bool = False) -> "str | int":
    """The packed header (docs_pack_gz.h). `old` is the current one: a block that already holds its text is kept."""
    files = load(curated, engine2)
    if isinstance(files, int):
        return files
    secs = [s for f in files for s in f[2]]
    blocks, places = blocks_of(secs)
    try:
        had = gz_embed.split(b"".join(b for _name, b in gz_embed.arrays(old)))
    except ValueError:
        had = []
    kept = had if len(had) == len(blocks) else [None] * len(blocks)
    packed = [gz_embed.packed_as(prev, text) for prev, text in zip(kept, blocks)]
    blob = b"".join(packed)
    w = top(
        engine2,
        [
            "// The device's own documentation as it rides firmware.bin (OTA updates it for free; it can",
            "// never version-skew): the bodies as gzip blocks, ids and titles plain. Readable text:",
            f"// {'docs_pack_e2_data.h' if engine2 else 'docs_pack_data.h'}. {len(files)} files, {len(secs)} sections, {sum(map(len, blocks))} B of text in {len(blob)} B.",
        ],
    )
    w.append(gz_embed.c_array("kDocsGz", blob, storage="inline"))
    w.append(f"static_assert(kDocsBlockMax == {BLOCK_MAX}, \"the generator's BLOCK_MAX\");")
    w.append("inline constexpr DocBlock kDocsBlocks[] = {")
    at = 0
    for b in packed:
        w.append(f"  {{kDocsGz + {at}, {len(b)}}},")
        at += len(b)
    w += ["};", "", "inline constexpr DocSection kDocsSections[] = {"]
    for s, (block, start, size) in zip(secs, places):
        w.append(f"  {{{cstr(s.id)}, {cstr(s.title)}, &kDocsBlocks[{block}], {start}, {size}}},")
    w += [
        "};",
        f"inline constexpr size_t kDocsSectionCount = {len(secs)};",
        "",
        "inline constexpr DocFile kDocsFiles[] = {",
    ]
    first = 0
    for fslug, ftitle, fsecs, rel in files:
        w.append(f"  {{{cstr(fslug)}, {cstr(ftitle)}, {first}, {len(fsecs)}, {cstr(rel)}}},")
        first += len(fsecs)
    w += ["};", f"inline constexpr size_t kDocsFileCount = {len(files)};"]
    return "\n".join(w + END)


def main() -> int:
    def now(path: pathlib.Path) -> str:
        return path.read_text(encoding="utf-8") if path.is_file() else ""

    packs = [
        (OUT, render()),
        (OUT_GZ, render_gz(now(OUT_GZ))),
        (OUT_E2, render(CURATED_E2, engine2=True)),
        (OUT_E2_GZ, render_gz(now(OUT_E2_GZ), CURATED_E2, engine2=True)),
    ]
    for _out, want in packs:
        if not isinstance(want, str):
            return want  # a missing doc, a slug collision or the delimiter in a body: said above
    if "--check" in sys.argv:
        for out, want in packs:
            if now(out) != want:
                sys.exit(
                    f"{out.relative_to(ROOT)} is stale or was edited by hand: run "
                    "'python3 tools/gen_docs_pack.py' from the repo root and commit the result"
                )
        print("docs pack fresh: the readable and the packed headers of both engines match the curated docs/")
        return 0
    for out, want in packs:
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(want, encoding="utf-8")
        print(f"wrote {out.relative_to(ROOT)} ({out.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
