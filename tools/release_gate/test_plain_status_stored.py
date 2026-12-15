#!/usr/bin/env python3
"""Every status line engine 2 sets carries its stored form (lane E2-COPYA, second read C2).

The person's words live in plain/deliver.h, which no catalog scans: a status set with a person's line and no
stored form would put uncatalogued person-voice text in the chat's history row a model reads. So every
setStatus call in lib/harness/src/plain_engine.cpp passes a third argument (the stored form), except the
lines listed below, each with its reason.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / "lib/harness/src/plain_engine.cpp"

# setStatus calls allowed with no stored form: the first argument's text, and why.
ALLOWED = {
    "limitTurnLine(": "head_gate.h's pause line (NON_MODEL_FILES): the owner-facing line, stored as before the pass",
}


def set_status_calls(text: str) -> "list[str]":
    """Each setStatus( ... ) call's argument text, by balanced parentheses (the declaration left out)."""
    calls = []
    for m in re.finditer(r"\bsetStatus\(", text):
        if text[max(0, m.start() - 5) : m.start()].endswith("void "):
            continue
        depth, i = 1, m.end()
        while depth and i < len(text):
            depth += {"(": 1, ")": -1}.get(text[i], 0)
            i += 1
        calls.append(text[m.end() : i - 1])
    return calls


def top_level_args(args: str) -> "list[str]":
    out, depth, cur = [], 0, ""
    for ch in args:
        if ch in "(<{":
            depth += 1
        elif ch in ")>}":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


class StatusStoredTest(unittest.TestCase):
    def test_every_status_passes_its_stored_form(self):
        text = ENGINE.read_text(encoding="utf-8")
        calls = set_status_calls(text)
        self.assertGreater(len(calls), 8, "the scan found the engine's setStatus calls")
        missing = []
        for args in calls:
            parts = top_level_args(args)
            if len(parts) >= 3:
                continue
            if any(parts[-1].startswith(k) for k in ALLOWED):
                continue
            missing.append(" ".join(args.split()))
        self.assertEqual(missing, [], "setStatus with a person's line and no stored form")

    def test_the_scan_catches_a_missing_stored_form(self):
        planted = "void f() { setStatus(StatusLine::ProviderError, exchangeLine(err, slug, 0)); }"
        parts = top_level_args(set_status_calls(planted)[0])
        self.assertEqual(len(parts), 2)


if __name__ == "__main__":
    unittest.main()
