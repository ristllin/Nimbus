"""Host tests for tools/migrate/memories_review.py (synthetic stores only)."""

from __future__ import annotations

import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import memories_review as mr  # noqa: E402


def _s(text: str) -> bytes:
    b = text.encode()
    return struct.pack("<H", len(b)) + b


def store(entries: list[tuple], dims: int = 4) -> bytes:
    out = b"VM1" + struct.pack("<HI", dims, len(entries))
    for ident, content, imp, permanent, source, ns, created in entries:
        out += struct.pack("<fiI", imp, 720, created) + bytes([2 if permanent else 0])
        out += _s(ident) + _s(content) + _s(source + ("\x1f" + ns if ns else ""))
        out += struct.pack("<H", dims) + bytes(dims)
    return out + b"LR1" + bytes(4 * len(entries))


def test_candidates_leave_dream_facts_out_and_put_pins_first(tmp_path):
    blob = store(
        [
            ("m1", "The bench owner likes tea in the morning", 0.4, False, "self", "", 10),
            ("m2", "Dream summary: a pattern was seen", 0.9, False, "loop:dream", "", 11),
            ("m3", "Parking is on level two", 0.6, True, "self", "owner", 12),
            ("m4", "A member's own fact", 0.9, False, "self", "chat:2002", 13),
        ]
    )
    path = tmp_path / "vectors.bin"
    path.write_bytes(blob)
    before = path.read_bytes()
    rows = mr.candidates(mr.read_store(blob), "owner", False, 40)
    assert [r["memory"] for r in rows] == ["m3", "m1"]
    assert rows[0]["key"] == "parking-is-on-level" and rows[0]["pinned"]
    assert [r["memory"] for r in mr.candidates(mr.read_store(blob), "owner", True, 40)] == ["m3", "m2", "m1"]
    assert mr.main([str(path), "--json"]) == 0
    assert path.read_bytes() == before


def test_a_file_that_is_not_a_store_is_refused(tmp_path):
    path = tmp_path / "vectors.bin"
    path.write_bytes(b"XX1" + bytes(10))
    assert mr.main([str(path)]) == 2
    with pytest.raises(mr.NotAStore):
        mr.read_store(store([("m1", "x", 0.5, False, "self", "", 1)])[:-12])
