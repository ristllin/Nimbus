#!/usr/bin/env python3
"""Price file gate (lane E2-PRC2): the committed tools/release/prices.txt is exactly what
tools/release/gen_price_file.py builds from lib/core/include/nimbus/orch/model_price_defaults.h.

A release publishes that file beside manifest.json (docs/ota.md, "The price file"); a stale one would
ship prices the firmware's own table does not hold. Row by row: the first row that differs is named.
No key and no network: the signature is the release step's (make_manifest.py --prices).

Usage: python3 tools/release_gate/check_price_file.py
Exit 0 = the file is the table; 1 = stale or missing (says which row).
"""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
GEN = ROOT / "tools" / "release" / "gen_price_file.py"


def _gen():
    spec = importlib.util.spec_from_file_location("gen_price_file", GEN)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def problem(committed: Path, header: Path | None = None) -> str:
    """Empty when `committed` is byte for byte the generator's output for `header`, else the first difference
    (a row, a line ending, a missing final newline). A table row the generator cannot read stops it (SystemExit)."""
    g = _gen()
    want = g.build(header or g.HEADER).encode()
    if not committed.is_file():
        return f"{committed} is missing"
    got = committed.read_bytes()
    if got == want:
        return ""
    for i, (w, h) in enumerate(zip(want.split(b"\n"), got.split(b"\n")), 1):
        if w != h:
            return f"line {i}: committed {h!r}, the table gives {w!r}"
    return f"{len(got)} bytes committed, the table gives {len(want)} (the line count or the final newline)"


def main(argv=None) -> int:
    try:
        why = problem(_gen().OUT)
    except SystemExit as e:  # a table row the generator cannot read: the gate fails, never passes silently
        why = str(e.code)
    if why:
        print(f"::error::price file is stale ({why}): run tools/release/gen_price_file.py")
        return 1
    print("PRICE FILE GREEN: tools/release/prices.txt is the built-in table")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
