#!/usr/bin/env python3
"""Build the UNSIGNED price file (lane E2-PRC2, v6.1.0 item P2) from the firmware's own price table.

The one source is lib/core/include/nimbus/orch/model_price_defaults.h: its kBuiltinPrices rows and its
kBuiltinPricesAsOf date. The file carries every model row (provider defaults "*" stay the firmware's) in the
table's unit, micro-USD per 1M tokens, and the table's date, so a file built from a tree and the firmware built
from the same tree can never disagree (tools/release_gate/check_price_file.py fails a stale committed file;
test/test_price_file reads the committed file with the device's own parser, row for row against the table).

Signing is a separate step the owner's release flow runs with the real key: tools/make_manifest.py --prices
(docs/ota.md, "The price file"). Nothing here signs or needs a key, and no network.

Usage:
  gen_price_file.py                 # write tools/release/prices.txt
  gen_price_file.py --out PATH      # write elsewhere
  gen_price_file.py --check         # exit 1 when the committed file differs from the table
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
HEADER = ROOT / "lib" / "core" / "include" / "nimbus" / "orch" / "model_price_defaults.h"
OUT = Path(__file__).resolve().parent / "prices.txt"

MAX_BYTES = 16 * 1024  # price_file.h kPriceFileMaxBytes
MAX_ROWS = 96  # price_file.h kPriceFileMaxRows
# BuiltinPrice's numeric fields in declaration order, and the file's key for each.
FIELDS = ("in", "out", "kc", "cr", "cw", "cw1h", "long")

_ROW = re.compile(r'^\{\s*"([a-z_]+)"\s*,\s*"([^"]+)"\s*,([^}]*)\}\s*,$')
_AS_OF = re.compile(r'kBuiltinPricesAsOf\s*=\s*"(\d{4}-\d{2}-\d{2})"')


def table_text(header: Path = HEADER) -> str:
    """The kBuiltinPrices initializer, from its declaration to the closing brace."""
    text = header.read_text()
    start = text.index("kBuiltinPrices[] = {")
    return text[start : text.index("\n};", start)]


def parse_row(line: str):
    """(slot, family, {field: value}) for one initializer line, None for a line that is no row. A row line this
    cannot read in full (a suffix such as 1000000u, an expression, a field after the note) stops the tool: a
    silently dropped or shortened row would ship a file that disagrees with the firmware."""
    code = line.split("//", 1)[0].strip()
    if not code.startswith("{"):
        return None
    m = _ROW.match(code)
    toks = [t.strip() for t in m.group(3).split(",")] if m else []
    toks = [t for t in toks if t]
    note = toks[-1] if toks and re.fullmatch(r"[A-Za-z_]\w*", toks[-1]) else None
    nums = toks[:-1] if note else toks
    if not m or not all(re.fullmatch(r"\d+", t) for t in nums) or not 3 <= len(nums) <= len(FIELDS):
        sys.exit(f"price row not understood: {line.strip()}")
    return m.group(1), m.group(2), dict(zip(FIELDS, map(int, nums)))


def builtin_rows(header: Path = HEADER) -> list:
    """Every kBuiltinPrices row as (slot, family, fields), in table order."""
    rows = [r for r in (parse_row(ln) for ln in table_text(header).splitlines()) if r]
    if not rows:
        sys.exit(f"no kBuiltinPrices rows in {header}")
    return rows


def table_date(header: Path = HEADER) -> str:
    m = _AS_OF.search(header.read_text())
    if not m:
        sys.exit("kBuiltinPricesAsOf is not a YYYY-MM-DD date")
    return m.group(1)


def file_row(slot: str, family: str, fields: dict) -> str:
    """One "row" line: provider, model, then every price the table sets (in and out always)."""
    if not (re.fullmatch(r"[a-z_]+", slot) and re.fullmatch(r"[!-~]+", family)):
        sys.exit(f"price row {slot}/{family} cannot be written as a line")
    if fields["in"] <= 0:
        sys.exit(f"{slot}/{family} has no input price; the device refuses the whole file")
    vals = " ".join(f"{k}={v}" for k, v in fields.items() if v or k in ("in", "out"))
    return f"row p={slot} m={family} {vals}"


def build(header: Path = HEADER) -> str:
    """The document's text (price_file.h): the header, the date, one row per line."""
    rows = [file_row(s, f, v) for s, f, v in builtin_rows(header) if f != "*"]
    if len(rows) > MAX_ROWS:
        sys.exit(f"{len(rows)} rows; the device keeps {MAX_ROWS}")
    text = f"nimbus-prices 1\ndate {table_date(header)}\n" + "".join(r + "\n" for r in rows)
    if len(text.encode()) > MAX_BYTES:
        sys.exit(f"the file is {len(text.encode())} bytes; the device keeps {MAX_BYTES}")
    return text


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--check", action="store_true", help="fail when --out differs from the table")
    a = ap.parse_args(argv)
    text = build()
    if a.check:
        if not a.out.is_file() or a.out.read_bytes() != text.encode():  # bytes: CRLF fails, as in the gate
            print(f"{a.out} is stale: run tools/release/gen_price_file.py", file=sys.stderr)
            return 1
        print(f"{a.out} matches the built-in table")
        return 0
    a.out.write_bytes(text.encode())
    print(f"wrote {a.out} ({len(text.encode())} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
