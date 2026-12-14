#!/usr/bin/env python3
"""check_task_ends.py - no worker task deletes itself, and no task function simply returns (lane E2-M1).

A FreeRTOS task that deletes itself (vTaskDelete(NULL)) is cleaned up later by the idle task, on the idle task's own
1 KB stack: its thread-local deletion callbacks run there (pthread's key destructors, lwIP's per-thread semaphore for
any task that used a socket). That overflowed IDLE0 on the bench (crash c1efeadf, 14 Dec 2026). A worker now ends with
nimbus::sysreap::endThisTask() (src/sys/task_reaper.cpp): it parks, and the main loop deletes it on its own stack.

Rules, over src/ and lib/ (C and C++ sources):
  A. No vTaskDelete(nullptr), vTaskDelete(NULL) or vTaskDelete(0) outside src/sys/task_reaper.cpp.
  B. Every function a task is created with (the first argument of xTaskCreate, xTaskCreatePinnedToCore,
     xTaskCreateStatic, or the OTA spawner routeOtaJob) is defined in the same file and either calls endThisTask()
     or runs an endless loop (for (;;), while (true), while (1)) with no return in its body: a task function that
     returns aborts the device (IDF's task wrapper).
Exit 0 and one line per task function checked; 1 with the offenders.
"""

from __future__ import annotations

import os
import re
import sys

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
REAPER = "src/sys/task_reaper.cpp"
SELF_DELETE = re.compile(r"vTaskDelete\s*\(\s*(?:nullptr|NULL|0)\s*\)")
CREATE = re.compile(r"\b(?:xTaskCreate(?:PinnedToCore|Static)?|routeOtaJob)\s*\(\s*([A-Za-z_]\w*)\s*,")
ENDLESS = re.compile(r"for\s*\(\s*;\s*;\s*\)|while\s*\(\s*(?:true|1)\s*\)")
SOURCE_EXT = (".c", ".cc", ".cpp", ".h", ".hpp")


def strip_comments(code: str) -> str:
    """The code without its comments (string and character literals kept: a "/*" inside one is no comment)."""
    out, i, n = [], 0, len(code)
    while i < n:
        c = code[i]
        if c in "\"'":
            j = i + 1
            while j < n and code[j] != c and code[j] != "\n":
                j += 2 if code[j] == "\\" else 1
            out.append(code[i : j + 1])
            i = j + 1
        elif code.startswith("//", i):
            j = code.find("\n", i)
            i = n if j < 0 else j
        elif code.startswith("/*", i):
            j = code.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * code.count("\n", i, j))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def body_of(code: str, name: str) -> "str | None":
    m = re.search(r"\bvoid\s+" + re.escape(name) + r"\s*\(\s*void\s*\*[^)]*\)\s*\{", code)
    if not m:
        return None
    depth, i = 1, m.end()
    while i < len(code) and depth:
        depth += {"{": 1, "}": -1}.get(code[i], 0)
        i += 1
    return code[m.end() : i - 1]


def task_end_ok(body: str) -> bool:
    if "endThisTask(" in body:
        return True
    return bool(ENDLESS.search(body)) and not re.search(r"\breturn\b", body)


def check_source(path: str, code: str) -> "tuple":
    """(offender lines, the task functions checked) for one file."""
    code = strip_comments(code)
    bad, checked = [], []
    if path != REAPER:
        for m in SELF_DELETE.finditer(code):
            bad.append(f"{path}:{code.count(chr(10), 0, m.start()) + 1}: deletes itself ({m.group(0)})")
    for name in sorted(set(CREATE.findall(code))):
        body = body_of(code, name)
        if body is None:
            bad.append(f"{path}: task function {name} is not defined in this file")
        elif not task_end_ok(body):
            bad.append(f"{path}: task function {name} neither ends with endThisTask() nor loops for ever")
        else:
            checked.append(f"{path}:{name}")
    return bad, checked


def sources(root: str):
    for top in ("src", "lib"):
        for d, _, files in os.walk(os.path.join(root, top)):
            for f in files:
                if f.endswith(SOURCE_EXT) and "docs_pack" not in f:
                    p = os.path.join(d, f)
                    yield os.path.relpath(p, root), p


def main(root: str = REPO) -> int:
    bad, checked = [], []
    for rel, p in sources(root):
        with open(p, encoding="utf-8", errors="replace") as fh:
            b, c = check_source(rel, fh.read())
        bad += b
        checked += c
    for c in checked:
        print(f"[gate:task-ends] ok {c}")
    for b in bad:
        print(f"[gate:task-ends] FAIL {b}")
    print(f"[gate:task-ends] {'GREEN' if not bad else 'RED'}: {len(checked)} task functions checked")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
