#!/usr/bin/env python3
"""Release gate: nothing that logs, touches a file, blocks or makes a memory block runs inside a spinlock.

A portMUX critical section runs with the CPU's interrupt level raised. Newlib's recursive
FILE lock aborts at a raised level, so one durable log line under a spinlock restarts the
device. The 29 Oct 2026 crash (fingerprint 2419bf4a) aborted in that lock. Decoded against the
matching v4.6.1 build (CI artifact firmware-elf-v4.6.1; program 2026-10-18 evidence
crash-2419bf4a/DECODE.md), its 16 frames confirm the cause: orchDeviceSink's "devsink: lights"
line, written under net::ConfigLockGuard (src/main.cpp:826 at v4.6.1), reaches fwrite and abort().

The scan reads src/ and lib/ for the three critical-section shapes:
    portENTER_CRITICAL(&m) ... portEXIT_CRITICAL(&m)    (any _ISR or _SAFE spelling, same mux)
    lockConfig() ... unlockConfig()
    net::ConfigLockGuard lk;   to the end of its scope
and fails on a forbidden call written inside one, and on one that makes or grows a memory block (a
container's push_back, a String or std::string built or added to): the allocator takes its own lock and
can walk a long free list while interrupts are off. Build the block before the section and swap or splice
it in, or copy into a fixed buffer and build the text after it. The scan reads the region's own text: it
does not follow calls, and it knows a text only by a declaration in the same file, so a helper that logs
or a header's String member is a reviewer's catch, not this gate's.

Usage:
    python3 tools/release_gate/check_critical_sections.py [paths...]
Exit 0 = clean; exit 1 = a forbidden call inside a critical section.
"""

from __future__ import annotations

import os
import re
import sys
from typing import Iterator, List, NamedTuple, Optional

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_ROOTS = ("src", "lib")
EXTENSIONS = (".cpp", ".cc", ".c", ".h", ".hpp")

# What must never run with interrupts masked: a log line's durable write, stdio, the card and
# flash file systems, NVS, the blocking primitives, and the subsystems that do those inside.
# hlog::log and hlog::logf are the harness's one logging seam; the device's sink sends them to
# alog, the same durable path, so they are as fatal here as alogf.
FORBIDDEN = re.compile(
    r"\b("
    r"alog\w*|logPersist|logSerial|emitRedacted|log_[evwid]|ESP_LOG[EWIDV]|printf|fprintf|fwrite|fread|fopen|fclose|fflush|"
    r"captureEvent|xSemaphoreTake\w*|xQueueSend\w*|xQueueReceive\w*|vTaskDelay\w*|delay"
    r")\s*\("
    r"|\b(Serial|SD|LittleFS|Preferences)\s*\."
    r"|\b(errlog|store|memory|telegram|sfx|nvs)\s*::\s*\w+\s*\("
    r"|\bhlog\s*::\s*\w+\s*\("
    r"|\bnvs_\w+\s*\("
)

# What makes or grows a memory block, by its own words.
TEXT_TYPES = ("String", "std::string", "string")
ALLOCATES = re.compile(
    r"(?:\.|->)\s*(?:push_back|push_front|emplace\w*|insert|resize|reserve|append|assign|concat|substring)\s*\("
    r"|\b(?:new|malloc|calloc|realloc|strdup|ps_\w*alloc|heap_caps_\w*alloc\w*)\b"
    r"|\bto_string\s*\(|\bmake_(?:unique|shared)\b"
    r"|\b(?:String|std\s*::\s*string)(?:\s*[({]|\s+\w+\s*[=({])"
)
# A text added to, or given a plain value (`s += x`, `reply = g_reply;`): only when `name` is a text. A value
# a call returns, or a std::move, is moved in and copies nothing.
ADDS_TO = re.compile(r"(?<![\w.>])(\w+)\s*\+=")
COPIES_TO = re.compile(r"(?:(?<=[;{})])|(?<=\belse))\s*(\w+)\s*=(?!=)\s*(?:\w|::|\.|->)*\s*;")
# The earlier engine is not changed any more (owner, 17 Dec 2026), so what it still does is named here, one
# line a place: drainUpdateNotice copies one notice of at most 512 B. The list only shrinks.
KNOWN_ALLOCATIONS = {("src/agent/orchestrator_e1.cpp", "text = s_noticeText;")}

ENTER = re.compile(r"\b(?:portENTER_CRITICAL|taskENTER_CRITICAL)(?:_ISR|_SAFE)?\s*\(\s*&?\s*([\w:.>-]+)\s*\)")
EXIT = re.compile(r"\b(?:portEXIT_CRITICAL|taskEXIT_CRITICAL)(?:_ISR|_SAFE)?\s*\(\s*&?\s*([\w:.>-]+)\s*\)")
LOCK_CALL = re.compile(r"(?<![\w:])(?:net::)?lockConfig\s*\(\s*\)\s*;")
UNLOCK_CALL = re.compile(r"(?<![\w:])(?:net::)?unlockConfig\s*\(\s*\)\s*;")
GUARD = re.compile(r"\bConfigLockGuard\s+\w+\s*;")


class Finding(NamedTuple):
    path: str
    line: int
    text: str


def blank_comments_and_strings(src: str) -> str:
    """The source with comments, strings and char literals blanked, line numbers kept."""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        two = src[i : i + 2]
        if two == "//":
            while i < n and src[i] != "\n":
                i += 1
        elif two == "/*":
            end = src.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append("".join(ch if ch == "\n" else " " for ch in src[i:end]))
            i = end
        elif c in "\"'":
            quote = c
            out.append(" ")
            i += 1
            while i < n and src[i] != quote and src[i] != "\n":
                i += 2 if src[i] == "\\" else 1
            i += 1
            out.append(" ")
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _scope_end(text: str, start: int) -> int:
    """Where the scope around `start` closes (or the end of the text)."""
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth < 0:
                return i
    return len(text)


def _pair_end(text: str, start: int, closes) -> int:
    """The closing call at the brace depth of the opening one: an early `{ exit; return; }` in a
    nested block is not the end of the section. The end of the text when it never closes."""
    depth = 0
    i = start
    while i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth < 0:
                return i
        elif depth == 0:
            m = closes(i)
            if m:
                return i
        i += 1
    return len(text)


def regions(text: str) -> Iterator["tuple[int, int]"]:
    """(start, end) of every critical section in comment-free source."""
    for m in ENTER.finditer(text):
        mux = m.group(1)

        def closes(i: int, mux: str = mux) -> Optional[re.Match]:
            e = EXIT.match(text, i)
            return e if e and e.group(1) == mux else None

        yield m.end(), _pair_end(text, m.end(), closes)
    for m in LOCK_CALL.finditer(text):
        yield m.end(), _pair_end(text, m.end(), lambda i: UNLOCK_CALL.match(text, i))
    for m in GUARD.finditer(text):
        yield m.end(), _scope_end(text, m.end())


def _is_text(text: str, name: str, pos: int) -> bool:
    """Whether the nearest declaration of `name` above `pos` is a String or a std::string."""
    declared = re.compile(r"([\w:>]+)(?:\s+|\s*[&*]\s*)" + re.escape(name) + r"\s*[;=,()\[{]")
    kind = ""
    for m in declared.finditer(text, 0, pos):
        if m.group(1) not in ("return", "else", "case"):
            kind = m.group(1)
    return kind in TEXT_TYPES


def _bad_spots(text: str, start: int, end: int) -> Iterator[int]:
    """Where a section logs, blocks, or makes or grows a memory block."""
    for words in (FORBIDDEN, ALLOCATES):
        for m in words.finditer(text, start, end):
            yield m.start()
    for words in (ADDS_TO, COPIES_TO):
        for m in words.finditer(text, start, end):
            if _is_text(text, m.group(1), m.start(1)):
                yield m.start(1)


def scan_source(path: str, src: str) -> List[Finding]:
    text = blank_comments_and_strings(src)
    lines = src.split("\n")
    bad = {text.count("\n", 0, at) + 1 for start, end in regions(text) for at in _bad_spots(text, start, end)}
    return [Finding(path, line, lines[line - 1].strip()) for line in sorted(bad)]


def is_known(found: Finding) -> bool:
    return (found.path, found.text) in KNOWN_ALLOCATIONS


def source_files(roots: "tuple[str, ...]") -> Iterator[str]:
    for root in roots:
        path = root if os.path.isabs(root) else os.path.join(REPO, root)
        if os.path.isfile(path):
            yield path
            continue
        for dirpath, _dirs, names in os.walk(path):
            for name in sorted(names):
                if name.endswith(EXTENSIONS):
                    yield os.path.join(dirpath, name)


def main(argv: "list[str] | None" = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    roots = tuple(args) if args else DEFAULT_ROOTS
    found: List[Finding] = []
    files = sections = 0
    for path in source_files(roots):
        files += 1
        with open(path, encoding="utf-8", errors="replace") as f:
            src = f.read()
        sections += sum(1 for _ in regions(blank_comments_and_strings(src)))
        found.extend(fd for fd in scan_source(os.path.relpath(path, REPO), src) if not is_known(fd))
    for fd in found:
        print(f"FAIL {fd.path}:{fd.line}: inside a critical section: {fd.text}")
    if files == 0:
        print("FAIL critical sections: no source read")
        return 1
    if found:
        print(f"FAIL critical sections: {len(found)} call(s) that can abort, block or allocate with interrupts masked")
        return 1
    print(
        f"PASS critical sections: {files} files, {sections} sections, nothing logs, blocks or allocates inside a spinlock"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
