"""Every short reference a person can read is on the support page, once (lane E2-COPYB, the owner's copy pass of
15 Dec 2026).

An error line the device shows may end with a reference, "(ref S07)" or "(ref A03-503)": a letter for the area,
two digits for the cause, an optional suffix after a dash. docs/troubleshooting.md is the one page support reads:
one table row per reference with what the person saw, what it means, what to do and the log lines to look for.

This test fails when a reference in the source (src/, lib/, include/, nimbusd/src/) has no row on the page, when a
reference has two rows (two meanings), when a row leaves a column empty, or when a retired number (A13, M03) is used
anywhere. The page may list a reference no line uses yet (a cause reserved by the scheme).
"""

import os
import re

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PAGE = "docs/troubleshooting.md"
SOURCE_DIRS = ("src", "lib", "include", "nimbusd/src")
SOURCE_EXT = (".h", ".hpp", ".c", ".cc", ".cpp", ".ino")
RETIRED = ("A13", "M03")
REF_IN_TEXT = re.compile(r"\(ref ([A-Z]\d{2})(?:-[^)\s]*)?\)")
ROW = re.compile(r"^\|\s*([A-Z]\d{2})\s*\|(.*)\|\s*$")


def page_rows(text: str) -> "dict[str, list[list[str]]]":
    """Every table row of the page by its reference, each row as its cells after the reference."""
    rows: "dict[str, list[list[str]]]" = {}
    for line in text.splitlines():
        m = ROW.match(line)
        if m:
            cells = [c.strip() for c in re.split(r"(?<!\\)\|", m.group(2))]
            rows.setdefault(m.group(1), []).append(cells)
    return rows


def source_refs(root: str) -> "dict[str, set[str]]":
    """Every "(ref X00)" written in a source file, with the files that write it."""
    found: "dict[str, set[str]]" = {}
    for top in SOURCE_DIRS:
        for d, _dirs, files in os.walk(os.path.join(root, top)):
            for name in files:
                if not name.endswith(SOURCE_EXT):
                    continue
                path = os.path.join(d, name)
                with open(path, encoding="utf-8", errors="replace") as f:
                    text = f.read()
                for m in REF_IN_TEXT.finditer(text):
                    found.setdefault(m.group(1), set()).add(os.path.relpath(path, root))
    return found


def problems(page_text: str, refs: "dict[str, set[str]]") -> "list[str]":
    rows = page_rows(page_text)
    out = []
    for ref, cells in sorted(rows.items()):
        if len(cells) > 1:
            out.append(f"{ref} has {len(cells)} rows on {PAGE}: one reference, one meaning")
        for c in cells:
            if len(c) != 4 or any(not x for x in c):
                out.append(f"{ref}: a row needs what was seen, what it means, what to do and the log to look for")
        if ref in RETIRED:
            out.append(f"{ref} is retired and is never listed")
    for ref, files in sorted(refs.items()):
        if ref in RETIRED:
            out.append(f"{ref} is retired and never reused ({', '.join(sorted(files))})")
        elif ref not in rows:
            out.append(f"(ref {ref}) in {', '.join(sorted(files))} has no row on {PAGE}")
    return out


def test_every_reference_in_the_source_is_on_the_page_once():
    with open(os.path.join(REPO, PAGE), encoding="utf-8") as f:
        page = f.read()
    errs = problems(page, source_refs(REPO))
    assert not errs, "\n".join(errs)


def test_the_page_lists_every_reference_of_the_scheme_once():
    with open(os.path.join(REPO, PAGE), encoding="utf-8") as f:
        rows = page_rows(f.read())
    # The scheme's areas (the copy table's final.reference_scheme): at least one row each, every row unique.
    assert {r[0] for r in rows} >= set("AMSEURLNBTWVDKC")
    assert all(len(v) == 1 for v in rows.values())
    assert len(rows) >= 88


def test_the_check_fails_a_missing_a_doubled_and_a_retired_reference():
    page = (
        "| Reference | Seen | Means | Do | Log |\n|---|---|---|---|---|\n"
        "| B01 | Couldn't save. (ref B01) | Limit change not saved. | Retry. | `budget:` |\n"
        "| B01 | Something else. (ref B01) | Another cause. | Retry. | `budget:` |\n"
        "| S07 | Card stopped. (ref S07) | Card stopped mid-run. | Reseat. | |\n"
    )
    errs = problems(page, {"B01": {"a.cpp"}, "L03": {"b.h"}, "A13": {"c.cpp"}})
    assert any("B01 has 2 rows" in e for e in errs)
    assert any("S07: a row needs" in e for e in errs)
    assert any("(ref L03) in b.h has no row" in e for e in errs)
    assert any("A13 is retired" in e for e in errs)
    assert not problems(
        "| L03 | Couldn't save that reminder. (ref L03) | Reminder not saved. | Retry. | `remind:` |\n",
        {"L03": {"b.h"}},
    )


def test_a_suffix_belongs_to_its_reference():
    refs = {}
    for m in REF_IN_TEXT.finditer('"(ref A03-503)" "(ref R02-2419)" "(ref S07)" "(ref A06-%d)"'):
        refs.setdefault(m.group(1), 0)
    assert sorted(refs) == ["A03", "A06", "R02", "S07"]
