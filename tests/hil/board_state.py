"""What a hardware leg may change on the board and how it is put back (lane E2-Z67 item 2).

Board session thirteen: one leg left the device clock in January 2027, one moved the head to Anthropic and removed
the OpenAI key, the mock-head legs left 453 cents on the spend counter. ``snapshot`` reads the state from the web
API's /api/orch and three console answers (CLOCK?, SPENDSET?, FAULT?); ``plan`` lists the calls that put a later
snapshot back to an earlier one. Pure: the conftest's autouse fixture does the IO and names the leg in the report.

What is put back: the head and its model, the provider order, the provider keys (a key that was there and went is
set again from the bench .env, RESTORE_KEY marks it; a key that was not there and came is cleared), sound and voice
replies, the Telegram token (one that came is cleared), the clock (off by more than two minutes or skewed), the
spend ceiling and a counter moved by more than SPENT_SLACK cents (a leg that seeds it; a real turn adds a cent or
less), and the console fault mask.
"""

from __future__ import annotations

import json
import re
from typing import Dict, List, NamedTuple, Optional, Tuple

RESTORE_KEY = "<the key from the bench .env>"
CLOCK_SLACK_S = 120
SPENT_SLACK = 25


class BoardState(NamedTuple):
    head: str
    head_model: str
    prio: str
    keys: Dict[str, Tuple[str, bool]]  # provider -> (key form field, has a key)
    sfx: Optional[int]
    tts: Optional[bool]
    has_tg: Optional[bool]
    epoch: Optional[int]
    skew: Optional[int]
    host_now: int
    spent: Optional[int]
    limit: Optional[int]
    fault: Optional[str]
    # Lane E2-Z67d: the Telegram allowlist as /api/orch reads it (tgAllow). A leg that cleared its token but left
    # the test chat on the allowlist went unnoticed: has_tg alone was false before and after.
    allow: Optional[str] = None


def _clock(line: str) -> Tuple[Optional[int], Optional[int]]:
    m = re.search(r"skew=(-?\d+)\s+epoch=(\d+)", line or "")
    return (int(m.group(2)), int(m.group(1))) if m else (None, None)


def _spend(text: str) -> dict:
    try:
        return json.loads(text) if text else {}
    except ValueError:
        return {}


def _fault(line: str) -> Optional[str]:
    f = re.search(r"mask=(0x[0-9a-fA-F]+)", line or "")
    return f.group(1).lower() if f else None


def snapshot(orch: dict, clock_line: str, spend_json: str, fault_line: str, host_now: int) -> BoardState:
    provs = orch.get("providers") or {}
    head = orch.get("orchHost") or ""
    keys = {p: (v.get("keyField") or "", bool(v.get("hasKey"))) for p, v in provs.items() if isinstance(v, dict)}
    epoch, skew = _clock(clock_line)
    spend = _spend(spend_json)
    return BoardState(
        head=head,
        head_model=(provs.get(head) or {}).get("orchModel") or "",
        prio=orch.get("provPrio") or "",
        keys=keys,
        sfx=orch.get("sfxVol"),
        tts=orch.get("ttsOn"),
        has_tg=orch.get("hasTg"),
        epoch=epoch,
        skew=skew,
        host_now=int(host_now),
        spent=spend.get("spentCents"),
        limit=spend.get("limitCents"),
        fault=_fault(fault_line),
        allow=orch.get("tgAllow"),
    )


def _key_steps(before: BoardState, after: BoardState) -> List[Tuple[str, object]]:
    steps: List[Tuple[str, object]] = []
    for prov, (field, had) in before.keys.items():
        now = after.keys.get(prov, (field, had))[1]
        if field and had and not now:
            steps.append(("web", {field: RESTORE_KEY}))
        elif field and now and not had:
            steps.append(("web", {"clr_" + field: "1"}))
    return steps


def _orch_steps(before: BoardState, after: BoardState) -> List[Tuple[str, object]]:
    steps: List[Tuple[str, object]] = []
    if before.head and (after.head, after.head_model) != (before.head, before.head_model):
        form = {"orchHost": before.head}
        if before.head_model:
            form["orchM_" + before.head] = before.head_model
        steps.append(("web", form))
    if before.prio and after.prio != before.prio:
        steps.append(("web", {"provPrio": before.prio}))
    if before.sfx is not None and (after.sfx, after.tts) != (before.sfx, before.tts):
        steps.append(("web", {"sfxVol": str(before.sfx), "ttsOn": "1" if before.tts else "0"}))
    if after.has_tg and not before.has_tg:
        steps.append(("web", {"clr_tgToken": "1", "tgAllow": before.allow or ""}))
    elif before.allow is not None and after.allow is not None and after.allow != before.allow:
        steps.append(("web", {"tgAllow": before.allow}))
    return steps


def _console_steps(before: BoardState, after: BoardState) -> List[Tuple[str, object]]:
    steps: List[Tuple[str, object]] = []
    if after.skew:
        steps.append(("console", "CLOCK off"))
    if after.epoch is not None and abs(after.epoch - after.host_now) > CLOCK_SLACK_S:
        steps.append(("console", f"CLOCK {after.host_now}"))
    if before.limit is not None and after.limit != before.limit:
        steps.append(("console", f"SPENDSET limit {before.limit}"))
    if None not in (before.spent, after.spent) and abs(after.spent - before.spent) > SPENT_SLACK:
        steps.append(("console", f"SPENDSET {before.spent}"))
    if after.fault not in (None, "0x00", before.fault or "0x00"):
        steps.append(("console", "FAULT clear"))
    return steps


def plan(before: BoardState, after: BoardState) -> List[Tuple[str, object]]:
    """("web", form) posts to /api/orch; ("console", line) is one console command."""
    return _key_steps(before, after) + _orch_steps(before, after) + _console_steps(before, after)
