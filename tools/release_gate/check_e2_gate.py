#!/usr/bin/env python3
"""Gate data check: the engine-2 release gate (tools/release_gate/e2_gate.json) stays whole (lane E2-Z19).

e2_gate.json names the live legs a release whose rows build engine 2 must pass (audit G76): the
owner-regression scenarios engine 2 runs through the hosted daemon, the ones it cannot take and why,
the honesty scenarios, the storm legs and the rows with their commands. This check fails when:
  * a required row is missing, a row lacks what or measure, or names a path the tree does not have;
  * the owner-regression scenario list is not exactly the live scenarios tests/evals/e2_driver.py can
    run, or a blocked entry's reason is not the driver's own (so a scenario never drops out silently,
    and one the driver learns to run joins the gate);
  * the honesty block does not hold every honesty scenario the driver blocks;
  * the storm legs are not the storm suite's (check_storm_evidence.LEGS);
  * a gate model has no models entry, or the bar is below engine 1's (thresholds.json).

    python3 tools/release_gate/check_e2_gate.py
Exit 0 with "E2 GATE GREEN", exit 1 with "E2 GATE RED".
"""

from __future__ import annotations

import glob
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
DATA = os.path.join(HERE, "e2_gate.json")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(REPO, "tests", "evals"))

import check_storm_evidence  # noqa: E402
import e2_driver  # noqa: E402

REQUIRED = (
    "host-gates",
    "owner-regressions-e2",
    "refloop-head-to-head",
    "storm-e2",
    "hardware-battery-e2",
    "migration-e2",
    "chat-alternation-e2",
    "tag-shape-e2",
    "release-notes-e2",
)


def scenarios(folder: str) -> dict:
    out = {}
    for path in sorted(glob.glob(os.path.join(REPO, "tests", "evals", folder, "scenarios", "*.json"))):
        with open(path, encoding="utf-8") as f:
            sc = json.load(f)
        if sc.get("mode") != "offline":
            out[sc["id"]] = sc
    return out


def row_problems(rows: list) -> list:
    ids = [r.get("id") for r in rows]
    out = [f"required row {r} is missing" for r in REQUIRED if r not in ids]
    out += [f"row {r.get('id')} has no what or no measure" for r in rows if not r.get("what") or not r.get("measure")]
    out += [
        f"row {r.get('id')} names {p}, which is not in the tree"
        for r in rows
        for p in r.get("paths", [])
        if not os.path.exists(os.path.join(REPO, p))
    ]
    return out


def owner_problems(block: dict) -> list:
    out = []
    live = scenarios("owner_regressions")
    runnable = [sid for sid, sc in live.items() if not e2_driver.blocked_reason(sc)]
    if sorted(block.get("scenarios", [])) != sorted(runnable):
        extra = sorted(set(block.get("scenarios", [])) - set(runnable))
        missing = sorted(set(runnable) - set(block.get("scenarios", [])))
        out.append(f"owner_regressions.scenarios differ from what e2_driver can run: extra {extra}, missing {missing}")
    for sid, sc in live.items():
        why = e2_driver.blocked_reason(sc)
        if why and block.get("blocked", {}).get(sid) != why:
            out.append(f"owner_regressions.blocked[{sid}] is not the driver's reason ({why!r})")
    for sid in sorted(set(block.get("blocked", {})) - set(live)):
        out.append(f"owner_regressions.blocked names {sid}, which is no live scenario")
    for gm in block.get("gate_models", []):
        if gm not in block.get("models", {}):
            out.append(f"gate model {gm} has no models entry")
    with open(os.path.join(REPO, "tests", "evals", "owner_regressions", "thresholds.json"), encoding="utf-8") as f:
        e1 = json.load(f)
    if block.get("runs", 0) < e1["runs"] or block.get("default_min_passes", 0) < e1["default_min_passes"]:
        out.append("the engine-2 bar is below engine 1's (runs, default_min_passes in thresholds.json)")
    return out


def honesty_problems(block: dict) -> list:
    out = []
    for sid, sc in scenarios("honesty").items():
        why = e2_driver.blocked_reason(sc)
        if why and block.get("blocked", {}).get(sid) != why:
            out.append(f"honesty.blocked[{sid}] is not the driver's reason ({why!r})")
    return out


def problems(data: dict) -> list:
    out = row_problems(data.get("rows", []))
    if data.get("engine") != 2:
        out.append("engine is not 2")
    out += owner_problems(data.get("owner_regressions", {}))
    out += honesty_problems(data.get("honesty", {}))
    if list(data.get("storm", {}).get("legs", [])) != list(check_storm_evidence.LEGS):
        out.append("storm.legs differ from the storm suite's legs (check_storm_evidence.LEGS)")
    return out


def battery_text(path: str = DATA) -> str:
    """The engine-2 gate's rows as the gate runner prints them."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    lines = ["ENGINE-2 RELEASE GATE (tools/release_gate/e2_gate.json; paste the real output of each):"]
    for r in data["rows"]:
        lines.append(f"  [{r['id']}] {r['what']}")
        lines.append(f"      {r['measure']}")
    return "\n".join(lines) + "\n"


def main(argv: "list[str] | None" = None) -> int:
    import argparse

    ap = argparse.ArgumentParser(description="engine-2 release gate data check")
    ap.add_argument("--candidate", help="also count the engine-2 owner-regression run's records by commit (E2-Z39)")
    ap.add_argument("--commit", help="with --candidate: refuse every record not built from this commit")
    args = ap.parse_args(argv)
    commit_errs = []
    if args.candidate:
        import check_owner_regressions as cor

        lines, commit_errs = cor.commit_lines(args.candidate, 2, args.commit)
        for line in lines:
            print(f"[e2-gate] {line}")
    try:
        with open(DATA, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        print(f"E2 GATE RED: cannot read {DATA}: {e}")
        return 1
    errs = problems(data) + commit_errs
    for e in errs:
        print(f"[e2-gate] FAIL: {e}")
    print("E2 GATE RED" if errs else "E2 GATE GREEN")
    return 1 if errs else 0


if __name__ == "__main__":
    sys.exit(main())
