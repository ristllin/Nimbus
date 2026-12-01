#!/usr/bin/env python3
"""rigcheck - what every rig run must prove and respect (lane E2-Z39, ruling 137 items 1 and 5): the run's money
cap as the product's own spend ceiling, the engine that answered, and the commit the answering binary was built
from. Standard library only, so the release gates' environment imports it too."""

from __future__ import annotations

import subprocess
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo

REPO = Path(__file__).resolve().parents[2]
DAEMON = REPO / "nimbusd" / "build" / "nimbusd"
RIG_TZ = "Europe/London"  # scenario.py RIG_TZ (the daemon's TZ)

# Lane E2-Z39 (ruling 137 item 1): every rig daemon runs under the product's own monthly spend ceiling
# (<data>/spend_ceiling.txt, the hosted SpendCeilingVn), so the product refuses when the rig is wrong. The ceiling
# cannot be set under its floor of 1 USD (spend_ceiling.h kMinLimitMicro), so a run cap under that is the
# headroom: the limit is the floor and the month's count starts at the limit less the cap.
DEFAULT_RUN_CAP_USD = 0.50
CEILING_FLOOR_MICRO = 1_000_000


def ceiling_state_line(cap_usd: float, now_epoch: float, tz: str = "") -> str:
    """The SpendCeiling state line (lib/core orch_spend_ceiling.cpp serialize: limit|ownerSet|month|spent|...)
    whose headroom this month is cap_usd: limit = max(floor, cap rounded up to a cent), spent = limit - cap."""
    cap_micro = max(int(round(cap_usd * 1_000_000)), 10_000)
    limit = max(CEILING_FLOOR_MICRO, -(-cap_micro // 10_000) * 10_000)
    month = int(datetime.fromtimestamp(now_epoch, ZoneInfo(tz or RIG_TZ)).strftime("%Y%m"))
    return f"!v|1;{limit}|1|{month}|{limit - cap_micro}|0|0|0|0|0\n"


def check_engine2(state: dict) -> dict:
    """The daemon says which engine answers (lane E2-Z26 item 17, moved here by E2-Z39 so the refloop arms use it
    too). A start engine 2 turned down runs engine 1 (main.cpp refuseEngine2); such a run is never graded as
    engine 2."""
    if state.get("engine2Refused"):
        raise RuntimeError(f"engine 2 refused to start: {state['engine2Refused']}")
    if state.get("engine") != 2 or not state.get("fw"):
        raise RuntimeError(f"the daemon runs engine {state.get('engine')!r} (fw {state.get('fw')!r}), not engine 2")
    return state


def build_commit(binary: Path | None = None) -> dict:
    """The commit a binary was built from. nimbusd's own build string carries no commit (its Makefile injects
    none: NIMBUS_FW_BUILD falls back to the version, include/version.h), so this is the worktree the binary lives
    in: {"sha", "dirty", "stale", "source": "worktree"}. A worktree with uncommitted changes is marked dirty, and
    a binary older than the worktree's commit (built before the checkout: E2-Z42) is marked stale."""
    exe = Path(binary or DAEMON)
    where = exe.resolve().parent
    while not where.exists() and where != where.parent:
        where = where.parent
    git = ["git", "-C", str(where)]
    sha = subprocess.run([*git, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    dirty = bool(
        subprocess.run(
            [*git, "status", "--porcelain", "--untracked-files=no"], capture_output=True, text=True
        ).stdout.strip()
    )
    when = subprocess.run([*git, "log", "-1", "--format=%ct"], capture_output=True, text=True).stdout.strip()
    stale = exe.exists() and when.isdigit() and exe.stat().st_mtime < int(when)
    return {"sha": sha or "unknown", "dirty": dirty, "stale": bool(stale), "source": "worktree"}


SEED_PART_BYTES = 12000  # the most one engine-2 write_file or append_file call takes


def save_file(call_tool, project: str, name: str, text: str) -> tuple:
    """(text, is_error) of seeding one file over a daemon's MCP tools (suite E2-S-ANT): artifact.save, or on an
    engine-2 daemon (whose MCP surface lists only engine 2's tools) write_file, then append_file in whole-line
    pieces under the per-call cap."""
    out, err = call_tool("artifact.save", {"project": project, "name": name, "text": text})
    if not (err and "unknown tool: artifact.save" in out):
        return out, err
    parts, cur = [], ""
    for line in text.splitlines(keepends=True):
        if cur and len((cur + line).encode()) > SEED_PART_BYTES:
            parts.append(cur)
            cur = ""
        cur += line
    parts.append(cur)
    path = f"{project}/{name}"
    out, err = call_tool("write_file", {"path": path, "content": parts[0]})
    for part in parts[1:]:
        if err:
            break
        out, err = call_tool("append_file", {"path": path, "text": part})
    return out, err
