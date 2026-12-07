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


def snapshot(orch: dict, clock_line: str, spend_json: str, fault_line: str, host_now: int) -> BoardState:
    provs = orch.get("providers") or {}
    head = orch.get("orchHost") or ""
    keys = {p: (v.get("keyField") or "", bool(v.get("hasKey"))) for p, v in provs.items() if isinstance(v, dict)}
    m = re.search(r"skew=(-?\d+)\s+epoch=(\d+)", clock_line or "")
    try:
        spend = json.loads(spend_json) if spend_json else {}
    except ValueError:
        spend = {}
    f = re.search(r"mask=(0x[0-9a-fA-F]+)", fault_line or "")
    return BoardState(
        head=head,
        head_model=(provs.get(head) or {}).get("orchModel") or "",
        prio=orch.get("provPrio") or "",
        keys=keys,
        sfx=orch.get("sfxVol"),
        tts=orch.get("ttsOn"),
        has_tg=orch.get("hasTg"),
        epoch=int(m.group(2)) if m else None,
        skew=int(m.group(1)) if m else None,
        host_now=int(host_now),
        spent=spend.get("spentCents"),
        limit=spend.get("limitCents"),
        fault=f.group(1).lower() if f else None,
    )


def plan(before: BoardState, after: BoardState) -> List[Tuple[str, object]]:
    """("web", form) posts to /api/orch; ("console", line) is one console command."""
    steps: List[Tuple[str, object]] = []
    for prov, (field, had) in before.keys.items():
        now = after.keys.get(prov, (field, had))[1]
        if had and not now and field:
            steps.append(("web", {field: RESTORE_KEY}))
        elif now and not had and field:
            steps.append(("web", {"clr_" + field: "1"}))
    if (after.head, after.head_model) != (before.head, before.head_model) and before.head:
        form = {"orchHost": before.head}
        if before.head_model:
            form["orchM_" + before.head] = before.head_model
        steps.append(("web", form))
    if after.prio != before.prio and before.prio:
        steps.append(("web", {"provPrio": before.prio}))
    if (after.sfx, after.tts) != (before.sfx, before.tts) and before.sfx is not None:
        steps.append(("web", {"sfxVol": str(before.sfx), "ttsOn": "1" if before.tts else "0"}))
    if after.has_tg and not before.has_tg:
        steps.append(("web", {"clr_tgToken": "1", "tgAllow": ""}))
    if after.skew:
        steps.append(("console", "CLOCK off"))
    if after.epoch is not None and abs(after.epoch - after.host_now) > CLOCK_SLACK_S:
        steps.append(("console", f"CLOCK {after.host_now}"))
    if before.limit is not None and after.limit != before.limit:
        steps.append(("console", f"SPENDSET limit {before.limit}"))
    if before.spent is not None and after.spent is not None and abs(after.spent - before.spent) > SPENT_SLACK:
        steps.append(("console", f"SPENDSET {before.spent}"))
    if after.fault and after.fault != (before.fault or "0x00") and after.fault != "0x00":
        steps.append(("console", "FAULT clear"))
    return steps
