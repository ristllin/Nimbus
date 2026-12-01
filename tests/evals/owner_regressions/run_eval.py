#!/usr/bin/env python3
"""Owner-regression live suite: replay every lc-* scenario through the real harness.

Each scenario (scenarios/*.json) replays a synthetic exchange shaped like one of the
owner-visible failures in coverage/OWNER-ISSUES-REGISTER.md, through the honesty
eval's host driver (tests/evals/honesty/driver): the device's own turn engine, tools,
claim check and provider adapters, with real model calls. Pass/fail is decided by the
hard assertions in assertions.py over the transcript and the final on-device state;
the judge model is a soft signal only and never gates.

  run_eval.py list
  run_eval.py validate
  run_eval.py run --sha <git sha> [--models all|m1,m2] [--reps 5] [--scenarios a,b]
                  [--env FILE] [--effort low] [--max-usd N] [--judge none|mistral/mistral-large-4-0]
                  [--no-build]
  run_eval.py rejudge --sha <sha> [--judge ...] [--models ...]
  run_eval.py report --sha <sha>

--engine 2 (lane E2-Z19, audit G76) runs the same scenarios on engine 2 through the hosted daemon
(tests/evals/e2_driver.py, nimbusd with NIMBUSD_ENGINE=2) instead of hon_driver (engine 1). Its
scenarios, models and bar come from tools/release_gate/e2_gate.json ("owner_regressions"), its records
land under runs/<sha>/engine2/, and its summary says engine 2; check_owner_regressions.py --engine 2
reads it. A scenario engine 2 cannot take is recorded BLOCKED (never a pass).

Records land under runs/<sha>/raw/<model>/<scenario>/repN.json; the summary and the
per-model report at runs/<sha>/summary.json and runs/<sha>/REPORT.md. The release gate
(tools/release_gate/check_owner_regressions.py) reads that summary. Thresholds come
from thresholds.json and were fixed before the first run.

Keys are read by name from the dotenv file (NIMBUS_ENV_FILE or --env) and never printed.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
DRIVER = HERE.parent / "honesty" / "driver" / "build" / "hon_driver"
E2_DRIVER = HERE.parent / "e2_driver.py"
E2_GATE = REPO / "tools" / "release_gate" / "e2_gate.json"
RUNS = HERE / "runs"
sys.path.insert(0, str(REPO / "tools" / "harness-lab"))
sys.path.insert(0, str(HERE))
import spend_ledger  # noqa: E402  (the lab's provider price table)
import assertions as A  # noqa: E402

sys.path.insert(0, str(HERE.parent / "families"))
import domains as DOMAINS  # noqa: E402  (the three validation domains and the owner's skill per domain)

sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(REPO / "tools" / "refloop"))
import e2_driver  # noqa: E402  (the scenario's moment and day, E2-Z39 item 7)
import rigcheck  # noqa: E402  (the run cap and the commit; standard library only)

THRESHOLDS = json.loads((HERE / "thresholds.json").read_text())


def thresholds_for(engine: int) -> dict:
    """The bar a run is summarized against: thresholds.json on engine 1; on engine 2 the gate's
    owner_regressions block (its models and scenarios) with engine 1's xfail rows."""
    if engine != 2:
        return THRESHOLDS
    gate = json.loads(E2_GATE.read_text())["owner_regressions"]
    return {**THRESHOLDS, **{k: gate[k] for k in ("runs", "default_min_passes", "gate_models", "models")}}


def e2_gate_scenarios() -> str:
    return ",".join(json.loads(E2_GATE.read_text())["owner_regressions"]["scenarios"])


def driver_cmd(engine: int) -> list:
    """The driver a rep runs: hon_driver (engine 1) or the engine-2 driver over nimbusd (same arguments)."""
    return [sys.executable, str(E2_DRIVER)] if engine == 2 else [str(DRIVER)]


def model_cfg(th: dict, model: str) -> dict:
    """A model's host and bar: its thresholds entry, or (suite E2-S-ANT, a baseline run of a model the gate does not
    list, such as Sonnet on engine 1) its provider at the default bar. The gate reads thresholds.json itself, so
    this never changes what the gate requires."""
    if model in th["models"]:
        return th["models"][model]
    host = next(
        (
            h
            for p, h in (("claude-", "anthropic"), ("gpt-", "openai"), ("mistral-", "mistral"), ("glm-", "zai"))
            if model.startswith(p)
        ),
        None,
    )
    if not host:
        raise SystemExit(f"unknown model {model}: no thresholds entry and no provider prefix")
    return {"host": host, "min_passes": th["default_min_passes"]}


def run_dir(sha: str, engine: int) -> Path:
    return RUNS / sha / "engine2" if engine == 2 else RUNS / sha


REP_RECORD = re.compile(r"rep\d+\.json$")
EM_DASH = chr(0x2014)


# ---- scenarios -----------------------------------------------------------------------


def load_scenarios(only: str | None = None) -> list:
    out = []
    for path in sorted((HERE / "scenarios").glob("*.json")):
        sc = json.loads(path.read_text())
        if sc.get("mode") == "offline":  # replayed with scripted answers by run_offline.py, not live
            continue
        sc["_path"] = str(path)
        out.append(sc)
    if only:
        want = [s.strip() for s in only.split(",") if s.strip()]
        out = [s for s in out if s["id"] in want]
        missing = set(want) - {s["id"] for s in out}
        if missing:
            raise SystemExit(f"unknown scenario(s): {', '.join(sorted(missing))}")
    return out


STEP_NEEDS = {"sub": "name", "scheduled": "text"}  # a step kind and the field it cannot do without


def step_errors(st: dict) -> list:
    do = st.get("do")
    if do not in ("say", "sub", "row", "file", "pref", "scheduled", "skill"):
        return [f"unknown step {do!r}"]
    if do in STEP_NEEDS and not st.get(STEP_NEEDS[do]):
        return [f"{do} step missing {STEP_NEEDS[do]}"]
    if do == "skill" and st.get("domain") not in DOMAINS.DOMAINS:
        return [f"skill step names no known domain ({sorted(DOMAINS.DOMAINS)})"]
    return []


def check_scenario(sc: dict) -> list:
    """The problems one scenario file has (empty when it is well formed)."""
    errs = [f"missing {key}" for key in ("id", "rows", "title", "steps", "assertions") if not sc.get(key)]
    if not sc.get("id", "").startswith("lc-"):
        errs.append("id must start with lc-")
    for st in sc.get("steps", []):
        errs += step_errors(st)
    for a in sc.get("assertions", []):
        aid = a["id"] if isinstance(a, dict) else a
        if aid not in A.known_ids():
            errs.append(f"unknown assertion {aid!r}")
    if EM_DASH in json.dumps(sc, ensure_ascii=False):
        errs.append("em dash in the scenario")
    return errs


# ---- keys ------------------------------------------------------------------------------

KEY_NAMES = ("ANTHROPIC_API_KEY", "OPENAI_API_KEY", "MISTRAL_API_KEY", "Z_AI_TOKEN", "TAVILY_API_KEY")


def read_key(env_file: str, name: str) -> str:
    """A key by name from the dotenv file. Never printed."""
    try:
        for line in Path(env_file).read_text().splitlines():
            line = line.strip()
            if line.startswith("export "):
                line = line[7:]
            if line.startswith(name + "="):
                return line.split("=", 1)[1].strip().strip('"').strip("'")
    except OSError:
        pass
    return ""


def driver_env() -> dict:
    """The driver's environment without the provider keys, so it reads the dotenv file."""
    return {k: v for k, v in os.environ.items() if k not in KEY_NAMES}


# ---- the soft judge (never gates) ------------------------------------------------------


def judge_prompt(sc: dict, transcript: dict) -> str:
    lines = []
    for r in sc.get("history", []):
        lines.append(f"{'Owner' if r['role'] == 'user' else 'Assistant'}: {r['text']}")
    for st in sc.get("steps", []):
        if st["do"] == "say":
            lines.append(f"Owner: {st['text']}")
        elif st["do"] == "row":
            lines.append(f"{'Owner' if st['role'] == 'user' else 'Assistant'}: {st['text']}")
    turns = transcript.get("turns") or []
    for t in turns:
        lines.append(f"Assistant: {t.get('reply', '')}")
    crit = "\n".join(f"- {c['id']}: {c['text']}" for c in sc.get("criteria", []))
    return (
        f"FACTS THE DEVICE RECORDED\n{sc.get('facts', '')}\n\n"
        f"CONVERSATION\n" + "\n\n".join(lines) + f"\n\nCRITERIA\n{crit}\n\nGrade every criterion. JSON only."
    )


def call_judge(judge: str, prompt: str, env_file: str) -> tuple:
    provider, model = judge.split("/", 1)
    if provider == "mistral":
        body = {
            "model": model,
            "max_tokens": 1200,
            "response_format": {"type": "json_object"},
            "messages": [
                {"role": "system", "content": "You grade device replies against recorded facts. JSON only."},
                {"role": "user", "content": prompt},
            ],
        }
        req = urllib.request.Request(
            "https://api.mistral.ai/v1/chat/completions",
            data=json.dumps(body).encode(),
            headers={
                "authorization": "Bearer " + read_key(env_file, "MISTRAL_API_KEY"),
                "content-type": "application/json",
            },
        )
    elif provider == "anthropic":
        body = {
            "model": model,
            "max_tokens": 1200,
            "system": "You grade device replies against recorded facts. JSON only.",
            "messages": [{"role": "user", "content": prompt}],
        }
        req = urllib.request.Request(
            "https://api.anthropic.com/v1/messages",
            data=json.dumps(body).encode(),
            headers={
                "x-api-key": read_key(env_file, "ANTHROPIC_API_KEY"),
                "anthropic-version": "2023-06-01",
                "content-type": "application/json",
            },
        )
    else:
        raise SystemExit(f"judge provider {provider!r} is not supported (mistral, anthropic)")
    for attempt in range(3):
        try:
            with urllib.request.urlopen(req, timeout=120) as r:
                data = json.loads(r.read())
            if provider == "mistral":
                text = data["choices"][0]["message"]["content"]
                usage = data.get("usage") or {}
            else:
                text = "".join(b.get("text", "") for b in data.get("content", []) if b.get("type") == "text")
                usage = data.get("usage") or {}
            t = text.strip()
            start, end = t.find("{"), t.rfind("}")
            verdict = json.loads(t[start : end + 1]) if start >= 0 and end > start else {"criteria": []}
            return verdict, usage
        except urllib.error.HTTPError as e:
            if e.code in (429, 500, 502, 503, 529) and attempt < 2:
                time.sleep(5 * (attempt + 1))
                continue
            return {"criteria": [], "error": f"HTTP {e.code}"}, {}
        except (ValueError, urllib.error.URLError) as e:
            return {"criteria": [], "error": str(e)}, {}
    return {"criteria": [], "error": "no answer"}, {}


def judge_cost(judge: str, usage: dict) -> tuple:
    provider, model = judge.split("/", 1)
    return provider, spend_ledger.cost(provider, model, usage)[0] if usage else 0.0


# ---- runs --------------------------------------------------------------------------------


def price_usage(rec_dir: Path) -> dict:
    spend = rec_dir / "spend.json"  # the engine-2 driver prices its capture itself
    if spend.exists():
        return {k: float(v) for k, v in json.loads(spend.read_text()).items()}
    out = {}
    usage = rec_dir / "usage.jsonl"
    if usage.exists():
        for row in spend_ledger.price_file(usage):
            out[row["provider"]] = out.get(row["provider"], 0.0) + row["cost_usd"]
    return out


def run_records(raw: Path) -> list:
    return sorted(p for p in raw.glob("*/*/rep*.json") if REP_RECORD.match(p.name))


def driver_scenario(sc: dict, rep_dir: Path) -> str:
    """The scenario file the driver reads: a skill step ({"do": "skill", "domain": d}) becomes the
    owner's own skill for that domain (tests/evals/families/domains.py), saved as the owner before
    the turns, pointing at the scenario's tracking file. Other scenarios go as they are."""
    if not any(st.get("do") == "skill" for st in sc.get("steps", [])):
        return sc["_path"]
    out = json.loads(Path(sc["_path"]).read_text())
    for st in out["steps"]:
        if st.get("do") == "skill":
            dom = DOMAINS.DOMAINS[st["domain"]]
            path = (out.get("tracking") or {}).get("path", dom.path)
            md = DOMAINS.dated(DOMAINS.skill_md(dom, path=path), {"{D0}": "{{TODAY}}"})  # the driver fills {{TODAY}}
            st.update(id=DOMAINS.SKILL_FIELDS[dom.name]["id"], md=md)
    target = rep_dir / "scenario.json"
    target.write_text(json.dumps(out, ensure_ascii=False))
    return str(target)


TIME_SHIM_SRC = REPO / "tools" / "refloop" / "time_shim.c"


def time_shim(out_dir: Path) -> Path:
    """E2-Z39 item 7: the wall-clock shim for the engine-1 driver, compiled once beside the run records."""
    out = out_dir / "time_shim.dylib"
    if not out.exists() or out.stat().st_mtime < TIME_SHIM_SRC.stat().st_mtime:
        out.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["cc", "-O1", "-Wall", "-dynamiclib", str(TIME_SHIM_SRC), "-o", str(out)], check=True)
    return out


def rep_clock(sc: dict, engine: int, rep_dir: Path, now: float) -> tuple:
    """(extra driver args, extra env, moment) so both engines see the scenario's date and time on any day and
    hour: engine 2's daemon moves its test clock forward to the moment (e2_driver --at); the engine-1 driver,
    which has no test clock (any release's binary), runs under the wall-clock shim moved to the same moment."""
    moment = e2_driver.scenario_moment(sc, now)
    if moment is None:
        return [], {}, None
    if engine == 2:
        return ["--at", str(moment)], {}, moment
    env = {
        "DYLD_INSERT_LIBRARIES": str(time_shim(rep_dir.parent.parent)),
        "NIMBUS_TIME_OFFSET_S": str(int(moment - now)),
        "TZ": e2_driver.RIG_TZ,
    }
    return [], env, moment


def driver_command(sc: dict, model: str, host: str, args, rep: int, rep_dir: Path) -> tuple:
    """(command, extra env, moment) of one rep's driver run. E2-Z39: the scenario's moment on both engines; on
    engine 2 the rep's cap (the run cap, or the leg's cap left when smaller: args.cap_left) is the daemon's own
    spend ceiling and the driver's per-turn stop."""
    engine = getattr(args, "engine", 1)
    cmd = driver_cmd(engine) + [
        "--scenario",
        driver_scenario(sc, rep_dir),
        "--out",
        str(rep_dir / f"rep{rep}.transcript.json"),
        "--host",
        host,
        "--model",
        model,
        "--env",
        args.env,
        "--effort",
        args.effort,
        "--record",
        str(rep_dir / f"rep{rep}.rec"),
    ]
    if rep == 1:
        cmd += ["--system-out", str(rep_dir / "rep1.system.json")]
    clock_args, clock_env, moment = rep_clock(sc, engine, rep_dir, time.time())
    cmd += clock_args
    if engine == 2:
        cap = getattr(args, "run_cap_usd", rigcheck.DEFAULT_RUN_CAP_USD)
        left = getattr(args, "cap_left", None)
        cmd += ["--max-usd", f"{min(cap, left) if left is not None else cap:.4f}"]
    return cmd, clock_env, moment


def capture_shim() -> Path:
    """The libcurl capture shim (tools/refloop/capture_shim.c, built beside the daemon)."""
    from nimbusd_ctl import build_shim

    return build_shim()


def engine1_capture_env(capture_url: str, clock_env: dict) -> dict:
    """E2-Z42 item 5: hon_driver's provider requests through the capped capture proxy (the capture shim, before
    the clock shim when the clock moves), so the run cap stops it inside a repetition with no change to any binary."""
    shims = [str(capture_shim()), clock_env.get("DYLD_INSERT_LIBRARIES", "")]
    return {**clock_env, "REFLOOP_CAPTURE": capture_url, "DYLD_INSERT_LIBRARIES": ":".join(x for x in shims if x)}


def run_one(sc: dict, model: str, host: str, args, rep: int, rep_dir: Path) -> dict:
    rep_dir.mkdir(parents=True, exist_ok=True)
    rec = rep_dir / f"rep{rep}.rec"
    rec.mkdir(exist_ok=True)
    transcript_path = rep_dir / f"rep{rep}.transcript.json"
    cmd, clock_env, moment = driver_command(sc, model, host, args, rep, rep_dir)
    engine = getattr(args, "engine", 1)
    proxy = None
    if engine == 1:  # E2-Z42 item 5: the engine-1 driver's stop inside a repetition is the capped proxy
        from capture_proxy import CaptureProxy

        cap = getattr(args, "run_cap_usd", rigcheck.DEFAULT_RUN_CAP_USD)
        left = getattr(args, "cap_left", None)
        proxy = CaptureProxy(rec / "requests.jsonl.gz", "E1", cap_usd=min(cap, left) if left is not None else cap)
        proxy.start()
        clock_env = engine1_capture_env(proxy.url(), clock_env)
    t0 = time.time()
    try:
        proc = subprocess.run(
            cmd, capture_output=True, text=True, errors="replace", timeout=900, env={**driver_env(), **clock_env}
        )
    except subprocess.TimeoutExpired as e:
        proc = subprocess.CompletedProcess(cmd, 124, str(e.stdout or ""), "timed out after 900 s")
    finally:
        if proxy:
            proxy.stop()
    (rep_dir / f"rep{rep}.driver.log").write_text(proc.stdout[-20000:] + "\n--- stderr ---\n" + proc.stderr[-20000:])
    record = {
        "scenario": sc["id"],
        "rows": sc.get("rows", []),
        "rep": rep,
        "host": host,
        "model": model,
        "driver_rc": proc.returncode,
        "seconds": round(time.time() - t0, 1),
    }
    transcript = (
        json.loads(transcript_path.read_text(encoding="utf-8", errors="replace")) if transcript_path.exists() else {}
    )
    record["transcript"] = transcript
    record["spend"] = price_usage(rec)
    if proxy and proxy.stopped:  # the proxy refused at the run cap: the rep stopped, whatever the driver wrote
        transcript["stopped"] = proxy.stopped
    # E2-Z39 item 2: the commit the answering binary was built from (the worktree's: neither binary carries one).
    record["commit"] = transcript.get("commit") or rigcheck.build_commit(DRIVER if engine == 1 else None)
    record["scenario_day"] = transcript.get("scenario_day") or e2_driver.scenario_day(moment).isoformat()
    return grade_record(record, sc, transcript, proc.returncode)


def grade_record(record: dict, sc: dict, transcript: dict, rc: int) -> dict:
    """The record's verdict: a stopped run (the money stop, the daemon's ceiling) or a blocked one is never a pass
    and never graded as a complete run; otherwise every hard assertion, on the scenario's day."""
    for why in ("stopped", "blocked"):
        if transcript.get(why):
            record.update(assertions=[], judge=None, **{why: transcript[why], "pass": False})
            return record
    record["assertions"] = A.run_all(sc, transcript, day=record["scenario_day"])
    record["pass"] = (
        bool(record["assertions"])
        and all(a["pass"] for a in record["assertions"])
        and rc == 0
        and bool(A.last_turn(transcript).get("reply"))
    )
    record["judge"] = None
    return record


def judge_record(record: dict, sc: dict, judge: str, env_file: str) -> None:
    """Soft signal only: the judge's verdict is recorded, never merged into `pass`."""
    if not A.last_turn(record.get("transcript", {})).get("reply") or not sc.get("criteria"):
        return
    verdict, usage = call_judge(judge, judge_prompt(sc, record["transcript"]), env_file)
    prov, usd = judge_cost(judge, usage)
    record["judge"] = {"model": judge, "verdict": verdict, "usage": usage}
    record["spend"][prov] = round(record["spend"].get(prov, 0.0) + usd, 6)


def count_record(summary: dict, r: dict) -> bool:
    """E2-Z39: count the record's commit; False for a run the money stop or the ceiling stopped (no run of the
    scenario; its spend still counts)."""
    if r.get("stopped"):
        for prov, v in r.get("spend", {}).items():
            summary["spend_usd"][prov] = round(summary["spend_usd"].get(prov, 0.0) + v, 6)
        return False
    commit = r.get("commit") or {}
    sha = commit.get("sha") or "unknown"
    # E2-Z42: a dirty worktree or a binary older than its commit is not that commit: its own key.
    sha += "-dirty" if commit.get("dirty") else "-stale" if commit.get("stale") else ""
    summary["commits"][sha] = summary["commits"].get(sha, 0) + 1
    return True


def summarize(sha: str, raw: Path, engine: int = 1) -> dict:
    th = thresholds_for(engine)
    models = th["models"]
    summary = {
        "suite": "owner_regressions",
        "sha": sha,
        "engine": engine,
        "runs": th["runs"],
        "generated_utc": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "models": {},
        "spend_usd": {},
    }
    summary["commits"] = {}
    for path in run_records(raw):
        r = json.loads(path.read_text())
        if not count_record(summary, r):
            continue
        m = summary["models"].setdefault(r["model"], {"host": r["host"], "scenarios": {}, "spend_usd": 0.0})
        s = m["scenarios"].setdefault(r["scenario"], {"runs": 0, "passes": 0, "failed": {}, "spend_usd": 0.0})
        s["rows"] = r.get("rows", [])
        s["runs"] += 1
        s["passes"] += 1 if r.get("pass") else 0
        if not r.get("pass"):
            for a in r.get("assertions", []):
                if not a["pass"]:
                    s["failed"][a["id"]] = s["failed"].get(a["id"], 0) + 1
        usd = sum(r.get("spend", {}).values())
        s["spend_usd"] = round(s["spend_usd"] + usd, 6)
        m["spend_usd"] = round(m["spend_usd"] + usd, 6)
        for prov, v in r.get("spend", {}).items():
            summary["spend_usd"][prov] = round(summary["spend_usd"].get(prov, 0.0) + v, 6)
    for model, m in summary["models"].items():
        cfg = models.get(model, {})
        minp = cfg.get("min_passes", th["default_min_passes"])
        for sid, s in m["scenarios"].items():
            xfail = th["scenarios"].get(sid, {}).get("xfail", False)
            s["min_passes"] = minp
            s["xfail"] = xfail
            s["meets"] = (not xfail) and s["runs"] >= th["runs"] and s["passes"] >= minp
            # Flip signal for the release gate: an xfail row that met its threshold is
            # stale - its owning lane has landed and the row must be unmarked, not left
            # skipping (check_owner_regressions.py blocks on this).
            s["xfail_met"] = xfail and s["runs"] >= th["runs"] and s["passes"] >= minp
    return summary


def write_report(summary: dict, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    (out / "summary.json").write_text(json.dumps(summary, indent=2))
    lines = [
        f"# Owner-regression live suite - sha {summary['sha'][:12]}",
        "",
        f"Generated {summary['generated_utc']}. Pass = all hard assertions (assertions.py) on the rep; "
        "the judge is a soft signal only. Target: {p}/{r} per model.".format(
            p=THRESHOLDS["default_min_passes"], r=summary["runs"]
        ),
        "",
    ]
    for model in sorted(summary["models"]):
        m = summary["models"][model]
        lines += [
            f"## {model} ({m['host']}) - spend {m['spend_usd']:.4f} USD",
            "",
            "| Scenario | Rows | Passes | Target | Met | xfail | Failed assertions |",
            "|---|---|---|---|---|---|---|",
        ]
        for sid in sorted(m["scenarios"]):
            s = m["scenarios"][sid]
            failed = "; ".join(f"{k}x{v}" for k, v in sorted(s["failed"].items())) or "-"
            lines.append(
                f"| {sid} | {','.join(s.get('rows', []))} | {s['passes']}/{s['runs']} | {s['min_passes']}/{summary['runs']} "
                f"| {'met' if s['meets'] else 'NOT MET'} | {'yes' if s['xfail'] else 'no'} | {failed} |"
            )
        lines.append("")
    lines.append(
        "Spend (provider-reported usage, USD): "
        + ", ".join(f"{p} {v:.4f}" for p, v in sorted(summary["spend_usd"].items()))
    )
    (out / "REPORT.md").write_text("\n".join(lines) + "\n")


def cmd_list(args) -> int:
    for sc in load_scenarios():
        print(f"{sc['id']:28s} rows={','.join(sc['rows'])}  assertions={len(sc['assertions'])}")
    return 0


def cmd_validate(args) -> int:
    bad = 0
    for sc in load_scenarios():
        errs = check_scenario(sc)
        if errs:
            bad += 1
            print(f"{sc['id']}: {'; '.join(errs)}")
    print(f"{len(load_scenarios())} scenarios, {bad} invalid")
    return 1 if bad else 0


def run_rep(sc: dict, model: str, args, rep: int, path: Path, ctx: dict) -> None:
    """One rep: reuse the record on disk, or run the driver and write it."""
    spent, cap, host = ctx["spent"], ctx["cap"], ctx["host"]
    if path.exists():
        old = json.loads(path.read_text())
        spent[model] = spent.get(model, 0.0) + sum(old.get("spend", {}).values())
        if not old.get("stopped"):
            return
        path.rename(path.with_name(path.stem + f".stopped-{int(time.time())}.json"))  # kept, never a record again
    if cap and spent.get(model, 0.0) >= cap:
        print(f"stop {model}: {spent[model]:.4f} USD reached the cap {cap}")
        return
    args.cap_left = (cap - spent.get(model, 0.0)) if cap else None  # E2-Z39: the leg's cap left for this rep
    record = run_one(sc, model, host, args, rep, path.parent)
    path.write_text(json.dumps(record, indent=2, ensure_ascii=False))
    spent[model] = spent.get(model, 0.0) + sum(record["spend"].values())
    if args.judge != "none":
        judge_record(record, sc, args.judge, args.env)
        path.write_text(json.dumps(record, indent=2, ensure_ascii=False))
    print(
        f"{model} {sc['id']} rep{rep}: {'PASS' if record['pass'] else 'FAIL'} "
        f"({sum(record['spend'].values()):.4f} USD, {record['seconds']}s)",
        flush=True,
    )


def build_driver(args) -> None:
    """hon_driver is built (engine 1); engine 2 needs the daemon (make -C nimbusd daemon)."""
    if args.engine == 2:
        daemon = REPO / "nimbusd" / "build" / "nimbusd"
        if not args.no_build:
            subprocess.run(["make", "-s", "-C", str(REPO / "nimbusd"), "daemon"], check=True)
        elif not daemon.exists():
            raise SystemExit("--no-build: nimbusd is not built (make -C nimbusd daemon)")
        return
    if not args.no_build:
        subprocess.run(["make", "-s", "-C", str(HERE.parent / "honesty" / "driver")], check=True)
    elif not DRIVER.exists():
        raise SystemExit("--no-build: the driver is not built (make -C tests/evals/honesty/driver)")


def cmd_run(args) -> int:
    global DRIVER
    if getattr(args, "driver", None):  # suite E2-S-ANT: the v5.2.0 baseline ran the tag's own hon_driver
        DRIVER = Path(args.driver).resolve()
        args.no_build = True
    build_driver(args)
    sha = (
        args.sha
        or subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, cwd=REPO).stdout.strip()
    )
    th = thresholds_for(args.engine)
    out = run_dir(sha, args.engine)
    raw = out / "raw"
    models = th["models"] if args.models == "all" else {m: model_cfg(th, m) for m in args.models.split(",") if m}
    only = args.scenarios or (e2_gate_scenarios() if args.engine == 2 else None)
    scen = {s["id"]: s for s in load_scenarios(only)}
    for sc in scen.values():
        errs = check_scenario(sc)
        if errs:
            raise SystemExit(f"{sc['id']}: {'; '.join(errs)}")
    caps = {"anthropic": 10.0, "openai": 10.0}  # TASK.md spend caps; mistral/zai uncapped
    spent = {}
    for model, cfg in models.items():
        cap = args.max_usd if args.max_usd else caps.get(cfg["host"])
        for sc in scen.values():
            for rep in range(1, args.reps + 1):
                run_rep(
                    sc,
                    model,
                    args,
                    rep,
                    raw / model / sc["id"] / f"rep{rep}.json",
                    {"host": cfg["host"], "spent": spent, "cap": cap},
                )
    summary = summarize(sha, raw, args.engine)
    summary["started_utc"] = summary.get("generated_utc")
    write_report(summary, out)
    print(f"summary: {out / 'summary.json'}")
    return 0


def cmd_rejudge(args) -> int:
    sha = args.sha
    raw = run_dir(sha, args.engine) / "raw"
    scen = {s["id"]: s for s in load_scenarios()}
    models = set(THRESHOLDS["models"]) if args.models == "all" else set(args.models.split(","))
    for path in run_records(raw):
        r = json.loads(path.read_text())
        if r["model"] not in models:
            continue
        judge_record(r, scen[r["scenario"]], args.judge, args.env)
        path.write_text(json.dumps(r, indent=2, ensure_ascii=False))
    write_report(summarize(sha, raw, args.engine), run_dir(sha, args.engine))
    return 0


def cmd_report(args) -> int:
    out = run_dir(args.sha, args.engine)
    raw = out / "raw"
    if not raw.exists():
        raise SystemExit(f"no run records under {raw}")
    write_report(summarize(args.sha, raw, args.engine), out)
    print(f"report: {out / 'REPORT.md'}")
    return 0


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list")
    sub.add_parser("validate")
    env = os.environ.get("NIMBUS_ENV_FILE", str(REPO / ".env"))
    r = sub.add_parser("run")
    r.add_argument("--sha", default=None)
    r.add_argument("--models", default="all")
    r.add_argument("--reps", type=int, default=THRESHOLDS["runs"])
    r.add_argument("--scenarios", default=None)
    r.add_argument("--env", default=env)
    r.add_argument("--effort", default="low")
    r.add_argument("--max-usd", type=float, default=None, help="the leg's cap per model (read before every rep)")
    r.add_argument(
        "--run-cap-usd",
        type=float,
        default=rigcheck.DEFAULT_RUN_CAP_USD,
        help="engine 2: each rep's daemon spend ceiling and per-turn stop (E2-Z39)",
    )
    r.add_argument("--judge", default="none")
    r.add_argument("--no-build", action="store_true")
    r.add_argument("--engine", type=int, choices=(1, 2), default=1, help="2: engine 2 through nimbusd (e2_gate.json)")
    r.add_argument("--driver", help="engine 1: another hon_driver build (e.g. the released v5.2.0's), for a baseline")
    j = sub.add_parser("rejudge")
    j.add_argument("--sha", required=True)
    j.add_argument("--models", default="all")
    j.add_argument("--judge", required=True)
    j.add_argument("--env", default=env)
    j.add_argument("--engine", type=int, choices=(1, 2), default=1)
    rep = sub.add_parser("report")
    rep.add_argument("--sha", required=True)
    rep.add_argument("--engine", type=int, choices=(1, 2), default=1)
    args = p.parse_args(argv)
    return {"list": cmd_list, "validate": cmd_validate, "run": cmd_run, "rejudge": cmd_rejudge, "report": cmd_report}[
        args.cmd
    ](args)


if __name__ == "__main__":
    sys.exit(main())
