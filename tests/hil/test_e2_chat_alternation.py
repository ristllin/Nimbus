"""Engine 2: two chats taking turns, the cost of each chat-binding reload (lane E2-Z19, audit G94).

Engine 2 keeps one chat's conversation bound at a time; a message from another chat reloads the
binding, and orchestrator_plain.cpp logs each reload twice:

    e2: boot chat=<id> model=<m> <result>@<where> arena=<n> B psram free A -> B B, largest C -> D B, N ms
    e2: boot holdMs read=<ms> list=<ms> whole=<ms> rename=<ms> n=<reads> reads readTotalMs=<ms> readB=<bytes>

This leg alternates two allowlisted chats for SWITCHES turns: the web chat and the bench's Telegram
test chat (the bench fixture's dedicated test bot; the owner names it), a message on each in turn
(the web chat through /api/chat, the test chat through /api/test/inject). At every switch it reads
the two lines and records boot ms, PSRAM free before and after and the largest PSRAM block after.
It fails when a switch logs no reload of the chat it switched to, a reload does not end ok, a reload
takes more than BOOT_LIMIT_MS (NIMBUS_E2_BOOT_LIMIT_MS, default 3000 ms: the owner may set the agreed
limit), or the largest PSRAM block keeps falling across the switches (a leak or fragmentation:
falling in at least FALL_STEPS of the steps and ending more than LEAK_SLACK below where it began).
The table is printed and written to NIMBUS_E2_ALT_TABLE (a TSV) for the bench PROGRESS.md.

Markers: hil + net + agent (real turns on the unit's head, about 2 x SWITCHES short turns). Run on an
engine-2 test image (test-e2 on the Nimbus Classic) with --allow-hardware; the host half
(test_parse_* below) runs anywhere.
"""

from __future__ import annotations

import os
import re
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent / "storm"))

SWITCHES = int(os.environ.get("NIMBUS_E2_ALT_SWITCHES", "10"))
BOOT_LIMIT_MS = int(os.environ.get("NIMBUS_E2_BOOT_LIMIT_MS", "3000"))
LEAK_SLACK = 64 * 1024  # bytes the largest PSRAM block may end below its start without a fail
FALL_STEPS = 0.8  # the share of steps that must fall for "keeps falling"
LINE_WAIT_S = 120.0

BOOT_RE = re.compile(
    r"e2: boot chat=(?P<chat>\S+) model=\S* (?P<result>[a-z_]+)@\S* arena=(?P<arena>\d+) B "
    r"psram free (?P<free0>\d+) -> (?P<free1>\d+) B, largest (?P<big0>\d+) -> (?P<big1>\d+) B, (?P<ms>\d+) ms"
)
HOLD_RE = re.compile(
    r"e2: boot holdMs read=(?P<read>\d+) list=(?P<list>\d+) whole=(?P<whole>\d+) rename=(?P<rename>\d+) "
    r"n=(?P<n>\d+) reads readTotalMs=(?P<readTotal>\d+) readB=(?P<readB>\d+)"
)


@dataclass
class Reload:
    chat: str
    result: str
    ms: int
    free0: int
    free1: int
    big0: int
    big1: int
    hold_read_ms: int = -1
    hold_total_ms: int = -1


def parse_reloads(lines: List[str]) -> List[Reload]:
    """Every reload the lines log, each with the holdMs line that follows it (when there is one)."""
    out: List[Reload] = []
    for ln in lines:
        m = BOOT_RE.search(ln)
        if m:
            g = m.groupdict()
            out.append(
                Reload(
                    g["chat"],
                    g["result"],
                    int(g["ms"]),
                    int(g["free0"]),
                    int(g["free1"]),
                    int(g["big0"]),
                    int(g["big1"]),
                )
            )
            continue
        h = HOLD_RE.search(ln)
        if h and out and out[-1].hold_read_ms < 0:
            out[-1].hold_read_ms, out[-1].hold_total_ms = int(h["read"]), int(h["readTotal"])
    return out


def keeps_falling(largest: List[int], slack: int = LEAK_SLACK, share: float = FALL_STEPS) -> bool:
    """The largest PSRAM block falls in at least `share` of the steps and ends more than `slack` lower."""
    if len(largest) < 3:
        return False
    steps = list(zip(largest, largest[1:]))
    falls = sum(1 for a, b in steps if b < a)
    return falls >= share * len(steps) and largest[-1] < largest[0] - slack


def problems(reloads: List[Reload], wanted: List[str], limit_ms: int = BOOT_LIMIT_MS) -> List[str]:
    """Why a run of switches fails (empty: it passes). wanted: the chat each switch went to, in order."""
    errs = []
    if [r.chat for r in reloads] != wanted:
        errs.append(f"the reloads {[r.chat for r in reloads]} are not the switches {wanted}")
    for i, r in enumerate(reloads):
        if r.result != "ok":
            errs.append(f"switch {i + 1} ({r.chat}): the reload ended {r.result}")
        if r.ms > limit_ms:
            errs.append(f"switch {i + 1} ({r.chat}): the reload took {r.ms} ms, over {limit_ms} ms")
    if keeps_falling([r.big1 for r in reloads]):
        errs.append(f"the largest PSRAM block keeps falling: {[r.big1 for r in reloads]}")
    return errs


def table(reloads: List[Reload]) -> str:
    rows = [
        "switch\tchat\tresult\tboot_ms\tpsram_free_before\tpsram_free_after\tlargest_before\tlargest_after\thold_read_ms"
    ]
    for i, r in enumerate(reloads, 1):
        rows.append(f"{i}\t{r.chat}\t{r.result}\t{r.ms}\t{r.free0}\t{r.free1}\t{r.big0}\t{r.big1}\t{r.hold_read_ms}")
    return "\n".join(rows) + "\n"


# ---- host half: the parser and the rules, red before the leg can be trusted ---------------------

BOOT_LINE = (
    "e2: boot chat={chat} model=claude-sonnet-5-5 ok@ arena=262144 B psram free 7900000 -> 7600000 B, "
    "largest {b0} -> {b1} B, {ms} ms"
)
HOLD_LINE = "e2: boot holdMs read=40 list=3 whole=0 rename=0 n=12 reads readTotalMs=180 readB=90000"


@pytest.mark.host
def test_parse_reads_both_lines_of_each_reload():
    lines = ["noise", BOOT_LINE.format(chat="web", b0=4000000, b1=3900000, ms=850), HOLD_LINE, "more"]
    (r,) = parse_reloads(lines)
    assert (r.chat, r.result, r.ms, r.big1, r.hold_read_ms, r.hold_total_ms) == ("web", "ok", 850, 3900000, 40, 180)


@pytest.mark.host
def test_parse_rules_fail_a_leak_a_slow_boot_and_a_missing_reload():
    steady = [
        BOOT_LINE.format(chat=c, b0=4000000, b1=3900000 + (i % 2) * 1000, ms=900)
        for i, c in enumerate(["web", "tg"] * 5)
    ]
    wanted = ["web", "tg"] * 5
    assert problems(parse_reloads(steady), wanted) == []
    leak = [BOOT_LINE.format(chat=c, b0=4000000, b1=3900000 - i * 20000, ms=900) for i, c in enumerate(wanted)]
    assert any("keeps falling" in p for p in problems(parse_reloads(leak), wanted))
    slow = steady[:-1] + [BOOT_LINE.format(chat="tg", b0=4000000, b1=3900000, ms=BOOT_LIMIT_MS + 1)]
    assert any("over" in p for p in problems(parse_reloads(slow), wanted))
    assert any("are not the switches" in p for p in problems(parse_reloads(steady[:-1]), wanted))
    failed = steady[:-1] + [BOOT_LINE.format(chat="tg", b0=1, b1=1, ms=10).replace(" ok@", " sd_busy@")]
    assert any("ended sd_busy" in p for p in problems(parse_reloads(failed), wanted))


# ---- the board leg --------------------------------------------------------------------------------


def web_turn(net, text: str, timeout_s: float = 120.0) -> str:
    """One web-chat turn, read by its own turn id."""
    r = net.post("/api/chat", {"text": text}, timeout=10.0)
    assert r.status_code == 200, f"/api/chat -> {r.status_code}"
    turn = str(r.json().get("turn") or "")
    end = time.time() + timeout_s
    while time.time() < end:
        j = net.get_json(f"/api/chat?turn={turn}", timeout=10.0)
        assert not j.get("gone"), f"turn {turn} is gone before it was answered"
        if j.get("done"):
            return str(j.get("reply") or "")
        time.sleep(2.0)
    pytest.fail(f"web turn {turn} was not answered within {timeout_s:.0f}s")


def _wait_reload(tap, chat: str, seen: List[str], timeout_s: float = LINE_WAIT_S) -> Optional[Reload]:
    """Read the log until the reload of `chat` and its holdMs line are in; `seen` keeps every line."""
    end = time.time() + timeout_s
    while time.time() < end:
        seen += tap.poll()
        got = [r for r in parse_reloads(seen) if r.chat == chat]
        if got and got[-1].hold_read_ms >= 0:
            return got[-1]
        time.sleep(1.0)
    return None


@pytest.mark.hil
@pytest.mark.net
@pytest.mark.agent
@pytest.mark.engine2_only
def test_e2_two_chats_alternating_reload_cheaply(device, net, bench):
    import kit  # tests/hil/storm: the console and durable-log taps the storm legs use

    _, tg_chat = bench
    tap = kit.LogTap(net, console=kit.ConsoleTap(device))
    seen: List[str] = []
    seen += tap.poll()  # what came before the leg is not a switch
    seen.clear()
    reloads: List[Reload] = []
    wanted: List[str] = []
    for i in range(SWITCHES):
        on_web = i % 2 == 0
        chat = "web" if on_web else str(tg_chat)
        wanted.append(chat)
        if on_web:
            web_turn(net, f"Alternation turn {i + 1}: reply OK only.")
        else:
            r = net.post(
                "/api/test/inject", {"chat": chat, "text": f"Alternation turn {i + 1}: reply OK only."}, timeout=10.0
            )
            assert r.status_code == 202, f"/api/test/inject -> {r.status_code}"
        got = _wait_reload(tap, chat, seen)
        assert got is not None, f"switch {i + 1}: no reload of chat {chat} was logged within {LINE_WAIT_S:.0f}s"
        reloads.append(got)
        if not on_web:
            time.sleep(15.0)  # let the test chat's turn finish before the web chat takes the binding back
    text = table(reloads)
    print("\n" + text)
    out = os.environ.get("NIMBUS_E2_ALT_TABLE")
    if out:
        Path(out).write_text(text, encoding="utf-8")
    errs = problems(reloads, wanted)
    assert not errs, "; ".join(errs)
