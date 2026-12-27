#!/usr/bin/env python3
"""Release gate: every message the device itself sends a person goes through the one notice route (lane E2-NTC1).

The owner's 17 Dec 2026: he answered a device spend notice ("set it to 10") and the assistant had never seen it.
On engine 2 a device-authored message is recorded in the conversation of the chat it went to (src/agent/
device_notice.h: notice::toOwner, toChat, record, recordRow; sayInstead records what it sends), so a send that skips
the route is a message the model never knows was sent.

The scan is inverted: it reads src/ and lib/ and fails on ANY call that reaches the Telegram reply queue, a Telegram
upload, the web chat's book or the common reply sink, wherever it is written (one line or many), unless
  - the file is one of ROUTE_FILES (the route itself, the sinks it calls, the engine's own turn delivery, the job
    engine whose deliver hook the device records), or
  - the line, or the line above it, carries a marker with its reason:  // notice-route: <reason>
    (a reply sink, the model's own send tool, the progress line, a slash command's reply...). A bare marker fails.
Engine-1 code is skipped: the files tools/engine/engine1_only.txt lists, and the branches only engine 1 builds
(`#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2` ... `#else`, `#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE == 1`).
A declaration or definition of one of the names is not a call. The hosted daemon (nimbusd/) is not scanned: its
notices are a registered gap (coverage/ENGINE-PARITY-REGISTER.md).

Usage:
    python3 tools/release_gate/check_notice_route.py [paths...]
Exit 0 = clean; exit 1 = a send outside the route.
"""

from __future__ import annotations

import os
import re
import sys
from typing import Iterator, List, NamedTuple

from check_critical_sections import blank_comments_and_strings

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_ROOTS = ("src", "lib")
EXTENSIONS = (".cpp", ".cc", ".h", ".hpp")
ENGINE1_LIST = os.path.join(REPO, "tools", "engine", "engine1_only.txt")
MARKER = re.compile(r"//\s*notice-route:\s*(\S.*)?$")

# Files whose sends are the route or what the route stands on, each with why.
ROUTE_FILES = {
    os.path.join("src", "agent", "device_notice.cpp"): "the route: it sends, then records",
    os.path.join("src", "agent", "orchestrator_common.cpp"): "the common sink deliver() and the model's send tool",
    os.path.join("lib", "harness", "src", "web_chat.cpp"): "the web chat's book itself",
    os.path.join("lib", "harness", "include", "nimbus", "harness", "web_chat.h"): "the web chat's book itself",
    os.path.join("lib", "harness", "src", "jobs.cpp"): "JobEngine::deliver: the device's job hook records its lines",
    os.path.join("lib", "harness", "include", "nimbus", "harness", "jobs.h"): "JobEngine::deliver, as jobs.cpp",
    os.path.join("lib", "harness", "src", "jobs_helper.cpp"): "JobEngine::deliver, as jobs.cpp (lane E2-SUB1)",
}

# Every call that reaches a person: the Telegram client, the web book, the common sink, the model's send tool.
SENDS = (
    re.compile(r"\btelegram::(send|sendTurnAnswer|sendPart|sendMedia\w*|turnProgressLine)\s*\("),
    re.compile(r"\bdeliverToWebChat\s*\("),
    re.compile(r"\bg_webSlot\s*\.\s*deliver\s*\("),
    re.compile(r"sinks\s*(\.|->)\s*send\s*\("),
    re.compile(r"(\.|->)\s*deliver\s*\("),  # a member call: x.deliver(, p->deliver(
    re.compile(r"(\.|->)\s*sendPart\s*\("),  # a binding's or a sink's own send (d_.sendPart(, deps->sendPart(
    re.compile(r"(?<![\w.>])(\w+::)?deliver\s*\("),
    re.compile(r"\bsendToChat\s*\("),
    re.compile(r"\bchannel_?\s*(\.|->)\s*send\s*\("),  # a Channel's send (deps.channel->send(, d_.channel->send()
    re.compile(r"\bch\s*(\.|->)\s*send\s*\("),  # a local Channel (ch.send()
    re.compile(r"\bsendOnePart\s*\("),  # the device's one-part send (a binding's channel, the bare reminder sink)
)
# Inside the Telegram client its own direct sends (the reply queue's send(), the poll task's sendNow()).
TELEGRAM_FILE = os.path.join("src", "agent", "telegram.cpp")
TELEGRAM_SENDS = (re.compile(r"(?<![\w:.>])(send|sendNow)\s*\("),)  # sendNowRecorded records: the route
# A declaration or definition: a return type before the name (no call).
DECLARATION = re.compile(
    r"^\s*(static\s+|inline\s+|__attribute__\(\(\w+\)\)\s+)*(?!return\b|else\b|co_return\b)[\w:<>]+[\s*&]+(\w+::)*"
    r"(send|sendNow|sendNowRecorded|deliver|deliverToWebChat|sendToChat|sendOnePart)\s*\("
)

E2_IF = re.compile(r"^\s*#\s*if\s+defined\s*\(\s*NIMBUS_ENGINE\s*\)\s*&&\s*NIMBUS_ENGINE\s*==\s*2\b")
E1_IF = re.compile(r"^\s*#\s*if\s+!\s*defined\s*\(\s*NIMBUS_ENGINE\s*\)\s*\|\|\s*NIMBUS_ENGINE\s*==\s*1\b")
ANY_IF = re.compile(r"^\s*#\s*if")
ELSE = re.compile(r"^\s*#\s*el(se|if)\b")
ENDIF = re.compile(r"^\s*#\s*endif\b")


class Finding(NamedTuple):
    path: str
    line: int
    rule: str


def engine1_files() -> set:
    try:
        with open(ENGINE1_LIST, encoding="utf-8") as f:
            return {l.strip() for l in f if l.strip() and not l.startswith("#")}
    except OSError:
        return set()


def engine1_lines(lines: List[str]) -> set:
    """1-based numbers of the lines only engine 1 compiles."""
    out, stack = set(), []  # each frame: "e2", "e1" or "other", flipped by #else
    for i, line in enumerate(lines, 1):
        if E2_IF.match(line):
            stack.append("e2")
        elif E1_IF.match(line):
            stack.append("e1")
        elif ANY_IF.match(line):
            stack.append("other")
        elif ELSE.match(line) and stack:
            stack[-1] = {"e2": "e1", "e1": "e2"}.get(stack[-1], "other")
        elif ENDIF.match(line) and stack:
            stack.pop()
            continue
        if "e1" in stack:
            out.add(i)
    return out


def exempt(raw: List[str], n: int) -> "str | None":
    """The marker's reason on line n or the line above ("" when a marker has none), else None."""
    for k in (n - 1, n - 2):
        if 0 <= k < len(raw):
            m = MARKER.search(raw[k])
            if m:
                return (m.group(1) or "").strip()
    return None


def sends_on(path: str, line: str) -> bool:
    if DECLARATION.match(line):
        return False
    rules = SENDS + (TELEGRAM_SENDS if path == TELEGRAM_FILE else ())
    return any(rx.search(line) for rx in rules)


def scan_source(path: str, src: str) -> Iterator[Finding]:
    if path in ROUTE_FILES:
        return
    raw = src.split("\n")
    code = blank_comments_and_strings(src).split("\n")
    e1 = engine1_lines(raw)
    for n, line in enumerate(code, 1):
        if n in e1 or not sends_on(path, line):
            continue
        reason = exempt(raw, n)
        if reason is None:
            yield Finding(path, n, "a send to a person outside the notice route (device_notice.h)")
        elif not reason:
            yield Finding(path, n, "a notice-route marker with no reason")


def walk(roots) -> Iterator[str]:
    for root in roots:
        top = os.path.join(REPO, root)
        if os.path.isfile(top):
            yield top
            continue
        for d, _, files in os.walk(top):
            for f in sorted(files):
                if f.endswith(EXTENSIONS):
                    yield os.path.join(d, f)


def scan(roots=DEFAULT_ROOTS) -> List[Finding]:
    skip = engine1_files()
    out: List[Finding] = []
    for path in walk(roots):
        rel = os.path.relpath(path, REPO)
        if rel in skip or "/minimp3/" in rel:
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            out.extend(scan_source(rel, f.read()))
    return out


def main(argv=None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    found = scan(argv or DEFAULT_ROOTS)
    for f in found:
        print(f"{f.path}:{f.line}: {f.rule}")
    if found:
        print(f"notice route: {len(found)} send site(s) skip it (lane E2-NTC1)")
        return 1
    print("notice route: every device message to a person is recorded")
    return 0


if __name__ == "__main__":
    sys.exit(main())
