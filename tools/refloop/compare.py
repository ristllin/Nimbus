#!/usr/bin/env python3
"""compare - run the same scripted scenarios through the Nimbus harness and the reference loop.

  arm A  nimbusd's own harness (its chat API), head model X
  arm B  refloop.py with model X and nimbusd's tools, on a separate data dir seeded identically

One command runs everything, grades it and writes the tables:

  python3 tools/refloop/compare.py run --evidence <dir> --env-file <dotenv>
      [--models claude-sonnet-5-5,gpt-5.6-luna] [--reps 3] [--only id,id] [--arms A,B]
      [--parallel 4] [--max-usd 40] [--no-judge] [--force] [--loop-note "one line"]

  compare.py grade  --evidence <dir> --env-file <dotenv>   grade stored runs again (checks + judge)
  compare.py report --evidence <dir>                       rebuild RESULTS.md and summary.json
  compare.py pair   --evidence <dir> --runs <engine-2 evidence> --stored <v5.2.0 evidence> --only id,id --reps 1,2,3
                                                           lay out judge pairs: A = the run, B = the stored v5.2.0
                                                           run of the same scenario and repetition (its arm A);
                                                           then compare.py grade judges them (no model call here)
  compare.py show   --run <dir>/<model>/<scenario>/rep1/A --turn 4
                                                           what the model was shown on that turn

A run is PAID: real provider turns on both arms. --max-usd stops new runs once the ledger
(<evidence>/spend.jsonl) reaches it. Finished runs are skipped on a rerun unless --force.
"""

from __future__ import annotations

import argparse
import dataclasses
import gzip
import json
import os
import sys
import threading
import time
import traceback
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import grade  # noqa: E402
import report  # noqa: E402
import scenario  # noqa: E402
from arms import ARMS, HEAD_PATHS, PAUSED_RE, Job  # noqa: E402
from costs import add_spend, rows_cost, total_spend, virtual_costs  # noqa: E402
import nimbusd_ctl  # noqa: E402
from nimbusd_ctl import DEFAULT_RUN_CAP_USD, build_commit, build_shim, load_env  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
SCENARIO_DIR = REPO / "tests" / "evals" / "refloop" / "scenarios"
# Per model: the head provider, and the effort the harness itself sends for it (read off the
# wire, see README.md), which the reference loop mirrors. None = no effort field.
MODELS = {
    "claude-sonnet-5-5": {"head": "anthropic", "effort": "medium", "sub_model": "claude-haiku-5-5"},
    "claude-haiku-5-5": {"head": "anthropic", "effort": "medium", "sub_model": "claude-haiku-5-5"},
    "gpt-5.6-luna": {"head": "openai", "effort": None, "sub_model": ""},
    "gpt-6-luna": {"head": "openai", "effort": None, "sub_model": ""},  # lane E2-Z59: the board's OpenAI head
    # The firmware's Mistral head and sub defaults (lib/core/include/nimbus/orch/model_defaults.h); the harness sends
    # no effort field on the Mistral wire (lane RB-R1, ruling 102).
    "mistral-medium-latest": {"head": "mistral", "effort": None, "sub_model": "mistral-small-latest"},
    # Large 4 (ruling 104): the harness sends reasoning_effort "low" (mistralHeadEffort; it refuses "none"), so the
    # loop sends the same; the sub default stays mistral-small-latest.
    "mistral-large-latest": {"head": "mistral", "effort": "low", "sub_model": "mistral-small-latest"},
    # Suite E2-S-PROV (G17): the Z.ai default head, blind (text only); arm A on engine 2 only, no reference loop
    # (--arms A), photos read through the owner's vision provider's caption.
    "glm-5.3": {"head": "zai", "effort": None, "sub_model": ""},
}


def utc() -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def run_dir(evidence: Path, model: str, scenario_id: str, rep: int) -> Path:
    return evidence / model / scenario_id / f"rep{rep}"


def make_jobs(args, scenarios: list, env: dict) -> list:
    jobs = []
    for model in args.models.split(","):
        if model not in MODELS:
            raise SystemExit(f"unknown model {model}: add it to MODELS in compare.py")
        for sc in scenarios:
            if sc.get("models") and model not in sc["models"]:
                continue
            for rep in range(1, min(args.reps, sc.get("reps", args.reps)) + 1):
                jobs.append(
                    Job(
                        model=model,
                        scenario=sc,
                        rep=rep,
                        env=env,
                        loop_note=args.loop_note,
                        engine=args.engine,
                        run_cap_usd=getattr(args, "run_cap_usd", DEFAULT_RUN_CAP_USD),
                        dir=run_dir(args.evidence, model, sc["id"], rep),
                        **MODELS[model],
                    )
                )
    return jobs


def finished(path: Path) -> bool:
    try:
        return "error" not in json.loads(path.read_text())
    except (OSError, ValueError):
        return False


# E2-Z39 (ruling 137 item 1): the arms running now, so a run's cap check sees what the others have spent so far
# (their requests are in their capture, not yet in the ledger, which a run writes when it ends).
_LIVE: dict = {}
_LIVE_LOCK = threading.Lock()


def spent_now(ledger: Path) -> float:
    """The ledger plus every running arm's captured requests so far: what the leg has spent at this moment."""
    with _LIVE_LOCK:
        arms_now = list(_LIVE.values())
    return total_spend(ledger) + sum(rows_cost(list(a.proxy.records)) for a in arms_now)


def stop_reason(arm, ledger: Path, cap: float) -> str:
    """'' to go on; 'cap' when the leg's spend reached --max-usd or this arm's own captured spend reached the run
    cap (E2-Z42: the daemon's ceiling headroom is wiped when its test clock crosses a month, so the run cap never
    rests on it alone); 'ceiling' when the product's own spend ceiling has paused the daemon's paid calls."""
    if spent_now(ledger) >= cap or rows_cost(list(arm.proxy.records)) >= arm.job.run_cap_usd:
        return "cap"
    if arm.d and arm.d.proc and arm.d.ceiling_stopped():
        return "ceiling"
    return ""


def play_turns(arm, job: Job, rec: dict, ledger: Path, cap: float):
    """The scenario's steps, the money stop read before every one (E2-Z39): a run stopped by the leg's cap or by
    the daemon's own ceiling is marked stopped, never finished, never graded, and run again on a rerun."""
    for step in job.scenario["turns"]:
        why = stop_reason(arm, ledger, cap)
        if not why:
            was_frozen = arm.d.ceiling_stopped()
            rec["steps"].append(arm.step(step))
            # Refused inside the turn (E2-Z42: only a step that failed or timed out; an answered turn stays an
            # answer, and the next turn's check stops the run): not a model answer. E2-Z49: so is a turn the
            # ceiling froze during that ended on the product's pause row.
            last = rec["steps"][-1]
            cut = not was_frozen and any(PAUSED_RE.match(n) for n in last.get("notices") or [])
            refused = last.get("error") or last.get("timed_out") or cut
            why = "ceiling" if refused and arm.d.ceiling_stopped() else ""
        if why:
            rec["stopped"], rec["error"] = why, f"stopped: {why}"
            return
    rec["final_state"] = arm.final_state()


def run_task(job: Job, arm_name: str, args) -> str:
    """One arm of one job, start to teardown. Returns a one-line status."""
    tag = f"{job.model} {job.scenario['id']} rep{job.rep} {arm_name}"
    out = job.dir / arm_name / "turns.json"
    ledger = args.evidence / "spend.jsonl"
    if finished(out) and not args.force:
        return f"skip  {tag} (already run)"
    if total_spend(ledger) >= args.max_usd:
        return f"HELD  {tag}: the spend ledger reached --max-usd {args.max_usd}"
    day0 = scenario.running_day(
        nimbusd_ctl.rig_now()
    )  # the run's day 0 ({D0}); the daemon's clock (E2-G2: REFLOOP_CLOCK_DAY)
    job = dataclasses.replace(job, scenario=scenario.fill_days(job.scenario, day0))
    arm = ARMS[arm_name](job)
    rec = {
        "day0": day0,
        "arm": arm_name,
        "model": job.model,
        "scenario": job.scenario["id"],
        "rep": job.rep,
        "effort": job.effort,
        "loop_note": job.loop_note,
        "engine": job.engine,  # arm A's engine (arm B is the loop either way)
        "commit": build_commit(
            nimbusd_ctl.DAEMON
        ),  # E2-Z39: the worktree the daemon was built in (nimbusd's build has no commit)
        "run_cap_usd": job.run_cap_usd,
        # E2-Z64: the run's photo caps and album (the device's, the board's photos) are part of what it measured
        "device_caps": os.environ.get("REFLOOP_DEVICE_CAPS") == "1",
        "album_dir": os.environ.get("REFLOOP_ALBUM_DIR") or "",
        "started": utc(),
        "steps": [],
    }
    with _LIVE_LOCK:
        _LIVE[id(arm)] = arm
    try:
        arm.start()
        rec["daemon"] = arm.engine_seen
        arm.seed()
        play_turns(arm, job, rec, ledger, args.max_usd)
    except Exception as e:
        rec["error"] = f"{type(e).__name__}: {e}"[:600]
        rec["traceback"] = traceback.format_exc()[-3000:]
    finally:
        with _LIVE_LOCK:
            _LIVE.pop(id(arm), None)
        rec["cost_usd"] = round(rows_cost(arm.proxy.records), 6)
        # On the virtual clock: a request after an advance over 300 s priced cold (costs.py).
        rec["virtual_cost_usd"] = round(sum(u for u, _ in virtual_costs(arm.proxy.rows(), arm.clock_marks).values()), 6)
        rec["provider_exchanges"] = len(arm.proxy.records)
        arm.close()
    rec["ended"] = utc()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(rec, indent=1, ensure_ascii=False))
    add_spend(ledger, f"run {tag}", rec["cost_usd"])
    turns = [s for s in rec["steps"] if s.get("kind") in ("say", "burst")]
    errors = sum(1 for s in turns if s.get("error") or s.get("timed_out"))
    state = "FAIL " if "error" in rec else "done "
    return (
        f"{state} {tag}: {len(turns)} turns, {sum(s['latency_s'] for s in turns):.0f} s, "
        f"${rec['cost_usd']:.3f}, {errors} failed turns {rec.get('error', '')}"
    )


def secret_scan(evidence: Path, env: dict) -> int:
    """How many evidence files hold a provider key. Must be zero."""
    secrets = [v.encode() for k, v in env.items() if v and len(v) >= 20 and ("KEY" in k or "TOKEN" in k)]
    hits = 0
    for path in evidence.rglob("*"):
        if not path.is_file():
            continue
        data = gzip.open(path, "rb").read() if path.suffix == ".gz" else path.read_bytes()
        if any(s in data for s in secrets):
            hits += 1
            print(f"SECRET FOUND in {path}", flush=True)
    return hits


def first_alone(tasks: list, evidence: Path, commit: str) -> tuple:
    """(alone, rest): the lowest repetition of each (model, scenario, arm) that has no finished run on this commit
    goes in `alone` (run one at a time, before the rest); everything else in `rest`, in order."""
    done = set()
    for path in evidence.glob("*/*/rep*/*/turns.json"):
        try:
            r = json.loads(path.read_text())
        except (OSError, ValueError):
            continue
        if "error" not in r and (r.get("commit") or {}).get("sha") == commit:
            done.add((r.get("model"), r.get("scenario"), r.get("arm")))
    alone, seen = [], set()
    for t in sorted(tasks, key=lambda t: t[0].rep):
        key = (t[0].model, t[0].scenario["id"], t[1])
        if key not in done and key not in seen:
            seen.add(key)
            alone.append(t)
    return alone, [t for t in tasks if t not in alone]


def cmd_run(args):
    env = load_env(args.env_file)
    scenarios = scenario.load_all(args.scenarios or [SCENARIO_DIR])
    if args.only:
        wanted = set(args.only.split(","))
        scenarios = [s for s in scenarios if s["id"] in wanted]
    jobs = make_jobs(args, scenarios, env)
    tasks = [(job, arm) for job in jobs for arm in args.arms.split(",")]
    build_shim()  # once, before the parallel runs start their daemons
    print(
        f"{len(tasks)} runs ({len(jobs)} scenario repetitions x {args.arms}), "
        f"spent so far ${total_spend(args.evidence / 'spend.jsonl'):.2f} of ${args.max_usd}",
        flush=True,
    )
    alone, rest = first_alone(tasks, args.evidence, build_commit(nimbusd_ctl.DAEMON)["sha"])
    for t in alone:  # E2-Z39: a scenario's first repetition on a new commit runs alone, before anything else
        print(run_task(t[0], t[1], args), flush=True)
    with ThreadPoolExecutor(max_workers=args.parallel) as pool:
        for line in pool.map(lambda t: run_task(t[0], t[1], args), rest):
            print(line, flush=True)
    grade.grade_all(args.evidence, scenarios, env, judge=not args.no_judge, force=args.force, max_usd=args.max_usd)
    report.write(args.evidence)
    leaked = secret_scan(args.evidence, env)
    print(f"secret scan: {leaked} evidence files hold a key. Spend ${total_spend(args.evidence / 'spend.jsonl'):.2f}.")
    return 1 if leaked else 0


def cmd_grade(args):
    env = load_env(args.env_file)
    scenarios = scenario.load_all(args.scenarios or [SCENARIO_DIR])
    grade.grade_all(args.evidence, scenarios, env, judge=not args.no_judge, force=args.force, max_usd=args.max_usd)
    report.write(args.evidence)
    return 0


def _commit_of(path: Path) -> str:
    try:
        return (json.loads(path.read_text()).get("commit") or {}).get("sha") or "unknown"
    except (OSError, ValueError):
        return "unknown"


def pair_one(dst: Path, a: Path, b: Path, tag: str, force: bool) -> str:
    """Lay out one pair (A = the run, B = the stored run's arm A); one line saying what was done."""
    have = dst / "A" / "turns.json"
    if have.exists() and not force:
        # E2-Z39: a pair laid out from another run (another commit) is never graded as this one's.
        if a.exists() and have.read_bytes() != a.read_bytes():
            return (
                f"STALE {tag}: the pair holds a run of commit {_commit_of(have)[:12]}, the run is of "
                f"commit {_commit_of(a)[:12]}; --force lays it out again"
            )
        return f"kept {tag}"
    if not a.exists() or not b.exists():
        return f"MISSING {tag}: run {a.exists()}, stored {b.exists()}"
    (dst / "grade.json").unlink(missing_ok=True)  # a grade of the old pair is not this pair's
    for arm, src in (("A", a), ("B", b)):
        (dst / arm).mkdir(parents=True, exist_ok=True)
        (dst / arm / "turns.json").write_bytes(src.read_bytes())
    return f"paired {tag}"


def pair_runs(evidence: Path, runs: Path, stored: Path, model: str, jobs: list, force: bool = False) -> list:
    """E2-Z23 (G68): judge pairs against stored runs, as the E2-H2H lanes laid them out by hand: arm A is this run's
    arm A, arm B the stored run's arm A (the v5.2.0 harness), same model, scenario and repetition, for each
    (scenario id, rep) of `jobs`. Only turns.json is copied (the judge reads it); a pair already laid out is kept
    when it holds this run and refused (STALE) when it holds another, unless `force`. One line per pair."""
    return [
        pair_one(
            run_dir(evidence, model, sid, rep),
            run_dir(runs, model, sid, rep) / "A" / "turns.json",
            run_dir(stored, model, sid, rep) / "A" / "turns.json",
            f"{sid} rep{rep}",
            force,
        )
        for sid, rep in jobs
    ]


def cmd_pair(args):
    reps = [int(r) for r in args.reps.split(",")]
    jobs = [(sid, rep) for sid in args.only.split(",") for rep in reps]
    lines = pair_runs(args.evidence, args.runs, args.stored, args.model, jobs, args.force)
    for line in lines:
        print(line)
    return 1 if any(line.startswith(("MISSING", "STALE")) for line in lines) else 0


def cmd_report(args):
    report.write(args.evidence)
    return 0


def _brief(value, width: int) -> str:
    text = value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)
    return text if len(text) <= width else f"{text[:width]} ...[{len(text)} chars]"


TEXT_BLOCKS = ("text", "input_text", "output_text")
IMAGE_BLOCKS = ("image", "input_image")


def _show_block(role: str, block: dict, width: int):
    kind = block.get("type")
    body = block.get("text") if kind in TEXT_BLOCKS else block
    if kind in IMAGE_BLOCKS:
        body = f"<{kind} {len(json.dumps(block))} bytes>"
    print(f"  [{role}/{kind}] {_brief(body, width)}")


def _show_items(items: list, width: int):
    for item in items:
        role = item.get("role") or item.get("type")
        content = item.get("content")
        if isinstance(content, list):
            for block in content:
                _show_block(role, block, width)
        else:
            print(f"  [{role}] {_brief(content if content is not None else item, width)}")


def _head_rows(run: str, turn: int) -> list:
    rows = [json.loads(line) for line in gzip.open(Path(run) / "requests.jsonl.gz", "rt")]
    return [r for r in rows if r["ctx"].get("turn") == turn and r["path"] in HEAD_PATHS]


def _show_prompt(req: dict, full: bool):
    system = req.get("system") or req.get("instructions") or ""
    blocks = system if isinstance(system, list) else [{"text": system}]
    tools = req.get("tools") or []
    print(
        f"system: {[len(b.get('text', '')) for b in blocks]} chars; tools: {len(tools)} ({len(json.dumps(tools))} bytes)"
    )
    if full:
        for b in blocks:
            print(b.get("text", ""))


def cmd_show(args):
    """Print what the model was shown on one turn: the last head request of that turn, and its answer."""
    rows = _head_rows(args.run, args.turn)
    if not rows:
        print("no head request recorded for that turn")
        return 1
    pick = args.request or len(rows)
    print(f"{len(rows)} head request(s) on turn {args.turn}; showing #{pick}")
    row = rows[pick - 1]
    req = row["request"]
    print(f"model {req.get('model')}  request {row['req_bytes']} bytes  usage {row['usage']}  {row['ms']} ms")
    print(
        "params:", {k: v for k, v in req.items() if k not in ("system", "messages", "tools", "input", "instructions")}
    )
    _show_prompt(req, args.system)
    print("--- messages")
    _show_items(req.get("messages") or req.get("input") or [], args.width)
    print("--- response")
    resp = row["response"] if isinstance(row["response"], dict) else {"raw": row["response"]}
    _show_items([{"role": "assistant", "content": resp.get("content") or resp.get("output") or [resp]}], args.width)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("run", "grade", "report"):
        p = sub.add_parser(name)
        p.add_argument("--evidence", type=Path, required=True)
        if name != "report":
            p.add_argument(
                "--env-file",
                required=True,
                help="dotenv file(s), comma-separated, a later one winning a name: ANTHROPIC_API_KEY, OPENAI_API_KEY, MISTRAL_API_KEY",
            )
            p.add_argument("--scenarios", nargs="*", help=f"scenario files or directories (default {SCENARIO_DIR})")
            p.add_argument("--no-judge", action="store_true")
            if name == "grade":  # run has its own (below); both read the ledger before every paid call
                p.add_argument("--max-usd", type=float, default=40.0, help="no judge pass once the ledger reaches it")
            p.add_argument("--force", action="store_true", help="run or judge again what is already stored")
    run = sub.choices["run"]
    run.add_argument("--models", default="claude-sonnet-5-5,gpt-5.6-luna")
    run.add_argument("--reps", type=int, default=3)
    run.add_argument("--only", help="comma-separated scenario ids")
    run.add_argument("--arms", default="A,B")
    run.add_argument("--engine", default="1", choices=("1", "2"), help="arm A's engine (2: NIMBUSD_ENGINE=2)")
    run.add_argument("--parallel", type=int, default=1, help="runs at once, after each scenario's first ran alone")
    run.add_argument("--max-usd", type=float, default=40.0, help="the leg's cap: the ledger is read before every turn")
    run.add_argument(
        "--run-cap-usd",
        type=float,
        default=DEFAULT_RUN_CAP_USD,
        help="each daemon's own spend ceiling headroom (the product refuses past it)",
    )
    run.add_argument(
        "--loop-note",
        default="",
        help="an experiment: one extra line on the reference loop's "
        "system prompt. Use a separate --evidence dir: it is not the reference loop any more",
    )
    show = sub.add_parser("show")
    show.add_argument("--run", required=True, help="an arm directory: <evidence>/<model>/<scenario>/repN/A")
    show.add_argument("--turn", type=int, required=True)
    show.add_argument("--request", type=int, help="which head request of the turn (default: the last)")
    show.add_argument("--width", type=int, default=1200)
    show.add_argument("--system", action="store_true", help="print the system prompt in full")
    pair = sub.add_parser("pair")
    pair.add_argument("--evidence", type=Path, required=True, help="where the pairs go (then: compare.py grade)")
    pair.add_argument("--runs", type=Path, required=True, help="the new runs (compare.py run --evidence)")
    pair.add_argument("--stored", type=Path, required=True, help="the stored v5.2.0 runs (their arm A)")
    pair.add_argument("--model", default="claude-sonnet-5-5")
    pair.add_argument("--only", required=True, help="comma-separated scenario ids")
    pair.add_argument("--reps", default="1,2,3")
    pair.add_argument("--force", action="store_true", help="lay out again a pair that holds another run")
    args = ap.parse_args()
    return {"run": cmd_run, "grade": cmd_grade, "report": cmd_report, "show": cmd_show, "pair": cmd_pair}[args.cmd](
        args
    )


if __name__ == "__main__":
    sys.exit(main())
