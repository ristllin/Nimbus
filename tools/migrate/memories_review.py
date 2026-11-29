#!/usr/bin/env python3
"""Propose pinned-note candidates from the earlier engine's long-term memories (PRD line 240).

Engine 2 keeps /mem/vectors.bin untouched and reads it only behind search(scope=memories). This
tool is the offline, read-only review the PRD names: it reads a copy of vectors.bin, lists the
memories that could become notes, and writes nothing anywhere. Nothing moves without the owner's
approval: he adds the notes he wants with the note tool or on the Notes page.

Rules:
  - read only: the input file is opened for reading and never written;
  - dream-written memories (their source names the nightly dream) are left out unless
    --include-dream is given;
  - each candidate is one "key: value" note line (key a-z0-9-, up to 32; value up to 300 B),
    the pinned memories first, then by importance, newest first among equals;
  - the namespace filter (--ns, default the owner's: legacy entries with no namespace count as his).

Usage:
  python3 tools/migrate/memories_review.py PATH/TO/vectors.bin [--ns owner] [--include-dream]
         [--limit 40] [--json]
Exit 0 with the candidates on stdout; 2 when the file is not a VM1 store.
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys

MAGIC = b"VM1"
KEY_MAX = 32
VALUE_MAX = 300
OWNER_NS = ("", "owner")


class NotAStore(ValueError):
    pass


def _take(blob: bytes, at: int, n: int) -> tuple[bytes, int]:
    if at + n > len(blob):
        raise NotAStore("the store ends inside an entry")
    return blob[at : at + n], at + n


def _u16(blob: bytes, at: int) -> tuple[int, int]:
    b, at = _take(blob, at, 2)
    return struct.unpack("<H", b)[0], at


def _u32(blob: bytes, at: int) -> tuple[int, int]:
    b, at = _take(blob, at, 4)
    return struct.unpack("<I", b)[0], at


def _str(blob: bytes, at: int) -> tuple[str, int]:
    n, at = _u16(blob, at)
    b, at = _take(blob, at, n)
    return b.decode("utf-8", "replace"), at


def read_store(blob: bytes) -> list[dict]:
    """The entries of a VM1 blob (lib/core/src/orch_vector_memory.cpp serialize), vectors left out."""
    if blob[:3] != MAGIC:
        raise NotAStore("not a VM1 store")
    at = 3
    dims, at = _u16(blob, at)
    count, at = _u32(blob, at)
    out = []
    for _ in range(count):
        raw, at = _take(blob, at, 4)
        importance = struct.unpack("<f", raw)[0]
        ttl, at = _u32(blob, at)
        created, at = _u32(blob, at)
        flags, at = _take(blob, at, 1)
        ident, at = _str(blob, at)
        content, at = _str(blob, at)
        source, at = _str(blob, at)
        ns = ""
        if "\x1f" in source:
            source, ns = source.split("\x1f", 1)
        vn, at = _u16(blob, at)
        if vn != dims:
            raise NotAStore("an entry's vector width differs from the store's")
        _, at = _take(blob, at, vn)
        out.append(
            {
                "id": ident,
                "content": content,
                "importance": round(importance, 3),
                "ttl_hours": struct.unpack("<i", struct.pack("<I", ttl))[0],
                "created_hours": created,
                "creator": bool(flags[0] & 1),
                "permanent": bool(flags[0] & 2),
                "source": source,
                "ns": ns,
            }
        )
    return out


def dream_written(e: dict) -> bool:
    return "dream" in e["source"].lower()


def note_key(content: str) -> str:
    words = re.findall(r"[a-z0-9]+", content.lower())
    key = ""
    for w in words:
        nxt = w if not key else key + "-" + w
        if len(nxt) > KEY_MAX:
            break
        key = nxt
        if key.count("-") >= 3:
            break
    return key or "memory"


def one_line(text: str, cap: int) -> str:
    s = " ".join(text.split())
    b = s.encode("utf-8")
    if len(b) <= cap:
        return s
    return b[:cap].decode("utf-8", "ignore").rstrip()


def candidates(entries: list[dict], ns: str, include_dream: bool, limit: int) -> list[dict]:
    want = OWNER_NS if ns in OWNER_NS else (ns,)
    keep = [
        e
        for e in entries
        if e["ns"] in want and e["content"].strip() and (include_dream or not dream_written(e))
    ]
    keep.sort(key=lambda e: (not e["permanent"], -e["importance"], -e["created_hours"]))
    out, seen = [], set()
    for e in keep[:limit]:
        key = note_key(e["content"])
        base, n = key, 2
        while key in seen:
            suffix = f"-{n}"
            key = base[: KEY_MAX - len(suffix)] + suffix
            n += 1
        seen.add(key)
        out.append({"memory": e["id"], "key": key, "value": one_line(e["content"], VALUE_MAX), "pinned": e["permanent"]})
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("store")
    ap.add_argument("--ns", default="owner")
    ap.add_argument("--include-dream", action="store_true")
    ap.add_argument("--limit", type=int, default=40)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    with open(a.store, "rb") as f:
        blob = f.read()
    try:
        rows = candidates(read_store(blob), a.ns, a.include_dream, a.limit)
    except NotAStore as e:
        print(f"memories_review: {e}", file=sys.stderr)
        return 2
    if a.json:
        print(json.dumps(rows, indent=2, ensure_ascii=False))
        return 0
    print(f"# {len(rows)} note candidates (nothing was changed; add the ones you want as notes)")
    for r in rows:
        print(f"{r['key']}: {r['value']}    [memory {r['memory']}{', pinned' if r['pinned'] else ''}]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
