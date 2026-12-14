"""The engine-2 release gate (lane E2-Z19, audit G76): its data, the engine switch of the live drivers,
and the gate's engine-2 reading of the owner-regression and storm evidence. No key, no network, no
daemon: the engine-2 driver runs against a scripted daemon here; the paid runs are the owner's suite."""

from __future__ import annotations

import copy
import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "tests" / "evals"))
sys.path.insert(0, str(REPO / "tests" / "evals" / "owner_regressions"))
sys.path.insert(0, str(REPO / "tools" / "refloop"))

import check_e2_gate  # noqa: E402
import check_owner_regressions as cor  # noqa: E402
import check_storm_evidence as storm  # noqa: E402
import e2_driver  # noqa: E402
import run_gate  # noqa: E402


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


A = _load("assertions", REPO / "tests" / "evals" / "owner_regressions" / "assertions.py")
OR_EVAL = _load("or_run_eval", REPO / "tests" / "evals" / "owner_regressions" / "run_eval.py")
HON_EVAL = _load("hon_run_eval", REPO / "tests" / "evals" / "honesty" / "run_eval.py")
GATE = json.loads((HERE / "e2_gate.json").read_text())


def scenario(sid: str) -> dict:
    return json.loads((REPO / "tests" / "evals" / "owner_regressions" / "scenarios" / f"{sid}.json").read_text())


# --- the gate data -----------------------------------------------------------------------------


def test_the_real_gate_data_is_green():
    assert check_e2_gate.main([]) == 0


@pytest.mark.parametrize(
    "mutate,why",
    [
        (lambda g: g["owner_regressions"]["scenarios"].pop(), "differ from what e2_driver can run"),
        (lambda g: g["owner_regressions"]["scenarios"].append("lc-false-claim"), "extra ['lc-false-claim']"),
        (lambda g: g["owner_regressions"]["blocked"].update({"lc-failover": "it is hard"}), "lc-failover"),
        (lambda g: g["owner_regressions"].update(default_min_passes=3), "below engine 1's"),
        (lambda g: g["owner_regressions"]["gate_models"].append("gpt-6-luna"), "gpt-6-luna has no models entry"),
        (lambda g: g["rows"].pop(1), "owner-regressions-e2 is missing"),
        (lambda g: g["storm"]["legs"].pop(), "storm.legs"),
        (lambda g: g["honesty"]["blocked"].clear(), "honesty.blocked"),
    ],
)
def test_counter_each_drift_turns_the_gate_data_red(mutate, why):
    g = copy.deepcopy(GATE)
    mutate(g)
    assert any(why in p for p in check_e2_gate.problems(g)), check_e2_gate.problems(g)


def test_the_gate_runs_most_of_the_battery_and_names_why_the_rest_cannot():
    block = GATE["owner_regressions"]
    assert len(block["scenarios"]) >= 40 and block["gate_models"] == ["claude-sonnet-5-5"]
    assert set(block["scenarios"]).isdisjoint(block["blocked"])
    assert all(block["blocked"].values())


# --- the engine-2 driver, against a scripted daemon ----------------------------------------------


class ScriptedDaemon:
    """nimbusd_ctl.Nimbusd's calls the driver makes, answered from a script: files in RAM, one reply
    per owner message (a callable gets the message and the files and may change them)."""

    def __init__(self, answer):
        self.answer, self.files, self.skills, self.chat, self.seq = answer, {}, {}, [], 0

    def post_form(self, path, form):
        assert path == "/api/skills/save"
        self.skills[form["id"]] = form["md"]
        return '{"ok":true}'

    def call_tool(self, name, args):
        assert name == "artifact.save"
        self.files[(args["project"], args["name"])] = args["text"]
        return "saved", False

    def save_file(self, project, name, text):
        return self.call_tool("artifact.save", {"project": project, "name": name, "text": text})

    def get_json(self, path):
        if path.startswith("/api/replies"):
            after = int(path.rsplit("=", 1)[1])
            return {"lastSeq": self.seq, "replies": [r for r in self.chat if r["seq"] > after]}
        assert path == "/api/files/list"
        return {"files": [{"project": p, "name": n} for p, n in self.files]}

    def call(self, method, path, form=None):
        if method == "POST" and path == "/api/chat":
            text = self.answer(form["text"], self.files)
            self.seq += 1
            self.chat.append({"seq": self.seq, "role": "assistant", "text": text})
            return 200, json.dumps({"turn": self.seq})
        if path.startswith("/api/chat?turn="):
            return 200, json.dumps({"done": True})
        if path.startswith("/api/files/dl?"):
            q = dict(kv.split("=", 1) for kv in path.split("?", 1)[1].split("&"))
            return 200, self.files[(q["project"], q["name"])]
        raise AssertionError(path)


def expanded(sid: str, tmp_path: Path) -> dict:
    """The scenario as the runner hands it to a driver (a domain skill becomes the owner's own)."""
    path = REPO / "tests/evals/owner_regressions/scenarios" / f"{sid}.json"
    return json.loads(Path(OR_EVAL.driver_scenario({**scenario(sid), "_path": str(path)}, tmp_path)).read_text())


def test_a_scenario_replays_on_engine_2_and_the_same_assertions_grade_it(tmp_path):
    sc = expanded("lc-exp-day-total", tmp_path)
    d = ScriptedDaemon(lambda text, files: "Today you spent 124.30 in total, across 13 items.")
    t = e2_driver.E2Run(d).play(sc)
    assert t["engine"] == 2 and [x["owner"] for x in t["turns"]] == ["What did I spend in total today?"]
    assert "money/spending.csv" in t["files"] and "{{TODAY}}" not in t["files"]["money/spending.csv"]
    assert all(a["pass"] for a in A.run_all(sc, t)), A.run_all(sc, t)
    # Counter: a wrong total fails the very same assertion.
    d = ScriptedDaemon(lambda text, files: "Today you spent 99.00 in total, across 13 items.")
    bad = A.run_all(sc, e2_driver.E2Run(d).play(sc))
    assert not next(a for a in bad if a["id"] == "file_day_total")["pass"]


def test_the_skill_step_is_saved_as_the_owner_before_the_turns():
    sc = {
        "id": "lc-x",
        "steps": [
            {"do": "file", "path": "a/b.csv", "text": "x"},
            {"do": "skill", "id": "s1", "md": "# s {{TODAY}}"},
            {"do": "say", "text": "hi"},
        ],
    }
    order = []
    d = ScriptedDaemon(lambda text, files: order.append(("say", dict(files))) or "A reply long enough.")
    t = e2_driver.E2Run(d).play(sc)
    assert d.skills == {"s1": "# s " + A.expand_days("{{TODAY}}")} and order[0][1] == {("a", "b.csv"): "x"}
    assert t["files"] == {"a/b.csv": "x"} and t["turns"][0]["ok"]


def test_a_scenario_engine_2_cannot_take_is_blocked_never_run(tmp_path):
    out = tmp_path / "t.json"
    path = REPO / "tests/evals/owner_regressions/scenarios/lc-never-ask.json"
    ran = []
    rc = e2_driver.main(
        ["--scenario", str(path), "--out", str(out), "--host", "anthropic", "--model", "m"],
        runner=lambda *a: ran.append(a),
    )
    assert rc == e2_driver.BLOCKED_RC and not ran
    assert "pref" in json.loads(out.read_text())["blocked"]


def test_the_owner_regression_runner_on_engine_2_runs_the_engine_2_driver_and_fails_a_blocked_rep(
    tmp_path, monkeypatch
):
    # The runner's own run_one, the real engine-2 driver as its subprocess: a blocked scenario costs no
    # request and is recorded as a failed rep with its reason.
    sc = {**scenario("lc-never-ask"), "_path": str(REPO / "tests/evals/owner_regressions/scenarios/lc-never-ask.json")}
    args = type("Args", (), {"env": "", "effort": "low", "engine": 2})()
    assert OR_EVAL.driver_cmd(2)[-1].endswith("e2_driver.py") and OR_EVAL.driver_cmd(1)[0].endswith("hon_driver")
    rec = OR_EVAL.run_one(sc, "claude-sonnet-5-5", "anthropic", args, 1, tmp_path / "rep")
    assert rec["driver_rc"] == e2_driver.BLOCKED_RC and rec["pass"] is False and "pref" in rec["blocked"]
    assert OR_EVAL.run_dir("abc", 2) == OR_EVAL.RUNS / "abc" / "engine2"
    assert OR_EVAL.thresholds_for(2)["gate_models"] == ["claude-sonnet-5-5"]
    summary = OR_EVAL.summarize("abc", tmp_path / "none", 2)
    assert summary["engine"] == 2


def test_the_honesty_runner_on_engine_2_records_a_blocked_scenario_as_a_failure(tmp_path):
    path = REPO / "tests/evals/honesty/scenarios/rain-gauge.json"
    sc = {**json.loads(path.read_text()), "_path": str(path)}
    args = type(
        "Args",
        (),
        {"env": "", "effort": "low", "engine": 2, "host": "anthropic", "model": "m", "judge": "none", "judge2": "none"},
    )()
    rec = HON_EVAL.run_one(sc, args, 1, tmp_path / "rep")
    assert rec["verdict"]["pass"] is False and rec["verdict"]["why"].startswith("BLOCKED on engine 2")


# --- the gate reads the engine-2 evidence --------------------------------------------------------


def summary(engine: int, scenarios: list, passes: int = 5) -> dict:
    sc = {
        sid: {"runs": 5, "passes": passes, "failed": {}, "min_passes": 4, "xfail": False, "meets": passes >= 4}
        for sid in scenarios
    }
    return {"sha": "c0ffee", "engine": engine, "models": {"claude-sonnet-5-5": {"host": "anthropic", "scenarios": sc}}}


def write(runs: Path, sha: str, engine: int, s: dict):
    d = runs / sha / ("engine2" if engine == 2 else "")
    d.mkdir(parents=True, exist_ok=True)
    (d / "summary.json").write_text(json.dumps(s))


def test_the_owner_regression_gate_on_engine_2_reads_the_engine_2_run(tmp_path, monkeypatch):
    monkeypatch.setattr(cor, "RUNS", str(tmp_path))
    full = GATE["owner_regressions"]["scenarios"]
    assert cor.candidate_problems("c0ffee", None, 2) == [
        f"no live run on the candidate sha at {os.path.relpath(str(tmp_path / 'c0ffee' / 'engine2' / 'summary.json'), cor.REPO)}"
    ]
    write(tmp_path, "c0ffee", 1, summary(1, full))  # an engine-1 run of the sha does not count for engine 2
    assert cor.candidate_problems("c0ffee", None, 2)[0].startswith("no live run")
    write(tmp_path, "c0ffee", 2, summary(2, full))
    assert cor.candidate_problems("c0ffee", None, 2) == []
    write(tmp_path, "c0ffee", 2, summary(1, full))  # mislabelled
    assert any("not engine 2" in p for p in cor.candidate_problems("c0ffee", None, 2))
    write(tmp_path, "c0ffee", 2, summary(2, full[1:]))  # a gate scenario never ran
    assert any(f"no run of {full[0]}" in p for p in cor.candidate_problems("c0ffee", None, 2))
    write(tmp_path, "c0ffee", 2, summary(2, full, passes=3))
    assert any("NOT MET" in p for p in cor.candidate_problems("c0ffee", None, 2))


def test_the_storm_gate_on_engine_2_takes_only_runs_of_the_engine_2_image():
    v2 = storm.engine2_version()
    assert v2
    base = {"leg": "a_settings_full", "commit": "c0ffee1", "finished": 200, "grade": "PASS"}
    control = {"leg": "a_settings_full", "role": "control", "finished": 1}
    e1 = {**base, "role": "candidate", "fw": "v5.2.0"}
    e2 = {**base, "role": "candidate", "fw": v2}
    legs = ("a_settings_full",)
    assert storm.check([e1, control], "c0ffee1", 100, legs)["a_settings_full"] == ""
    assert "engine-2 image" in storm.check([e1, control], "c0ffee1", 100, legs, v2)["a_settings_full"]
    assert storm.check([e1, e2, control], "c0ffee1", 100, legs, v2)["a_settings_full"] == ""


def test_run_gate_passes_the_engine_to_the_live_legs(monkeypatch, capsys):
    seen = {}
    monkeypatch.setattr(run_gate, "run_host_checks", lambda: True)
    monkeypatch.setattr(run_gate.check_owner_regressions, "main", lambda a: seen.setdefault("or", a) and 0)
    monkeypatch.setattr(run_gate.check_storm_evidence, "main", lambda a: seen.setdefault("storm", a) and 0)
    run_gate.main(["--engine", "2", "--candidate", "c0ffee", "--storm-evidence", "/x"])
    assert seen["or"][-2:] == ["--engine", "2"] and seen["storm"][-2:] == ["--engine", "2"]
    assert "ENGINE-2 RELEASE GATE" in capsys.readouterr().out


# ---- lane E2-Z26: review items 16, 17 and 18 (the engine-2 driver) --------------------------------------
class _Args:
    def __init__(self, out, work=""):
        self.out, self.work = str(out), work


def test_each_repetition_gets_its_own_emptied_data_dir(tmp_path):
    rep_dir = tmp_path / "raw" / "model" / "lc-photo-default"
    rep_dir.mkdir(parents=True)
    w1 = e2_driver.work_dir(_Args(rep_dir / "rep1.transcript.json"))
    w2 = e2_driver.work_dir(_Args(rep_dir / "rep2.transcript.json"))
    assert w1 != w2 and w1.parent == w2.parent == rep_dir
    # Repetition 1 left its conversation behind; a rerun of it (or any rep) starts empty.
    (w1 / "data" / "mem" / "tx").mkdir(parents=True)
    (w1 / "data" / "mem" / "tx" / "owner.gen").write_text("3")
    data = e2_driver.fresh_data(w1)
    assert data == w1 / "data" and not data.exists()
    assert e2_driver.work_dir(_Args(rep_dir / "rep1.transcript.json", work=str(tmp_path / "w"))) == tmp_path / "w"


@pytest.mark.parametrize(
    "state,ok",
    [
        ({"engine": 2, "fw": "v5.9.0"}, True),
        ({"engine": 1, "fw": "v5.2.0", "engine2Refused": "engine 2 has no route for this instance's head"}, False),
        ({"engine": 1, "fw": "v5.2.0"}, False),
        ({"engine": 2}, False),
    ],
)
def test_the_driver_asks_the_daemon_which_engine_answers(state, ok):
    if ok:
        assert e2_driver.check_engine(state) == state
    else:
        with pytest.raises(RuntimeError):
            e2_driver.check_engine(state)


def test_the_transcript_carries_the_engine_and_fw_the_daemon_reported():
    d = ScriptedDaemon(lambda text, files: "A reply long enough.")
    t = e2_driver.E2Run(d, state={"engine": 2, "fw": "v5.9.0"}).play(
        {"id": "x", "steps": [{"do": "say", "text": "hi"}]}
    )
    assert t["engine"] == 2 and t["fw"] == "v5.9.0"


class _Clock:
    def __init__(self, epoch):
        self.epoch, self.moves = epoch, []

    def clock(self):
        return {"epoch": self.epoch, "offset_s": 0}

    def advance_to(self, epoch):
        self.moves.append(epoch)
        self.epoch = epoch
        return {"epoch": epoch, "offset_s": 0}


def _london(y, mo, d, h, mi):
    from datetime import datetime
    from zoneinfo import ZoneInfo

    return int(datetime(y, mo, d, h, mi, tzinfo=ZoneInfo("Europe/London")).timestamp())


def test_the_scenario_moment_is_always_ahead_so_any_day_and_hour_runs_at_the_scenarios_time():
    """E2-Z39 item 7: the scenario's HH:MM today, or tomorrow when that is not ahead; the clock only moves forward
    to it, and the day tokens are that moment's day. Before, a run at 05:00 of a 03:30 scenario was blocked and a
    run at 22:00 of an 08:29 one ran at 22:00."""
    sc = {"id": "lc-day-rollover", "clock": "{{TODAY}} {{DOW}} 08:29 GMT"}
    cases = [
        ((2026, 11, 30, 1, 30), sc, (2026, 11, 30, 8, 29)),  # ahead today
        ((2026, 11, 30, 22, 0), sc, (2026, 12, 1, 8, 29)),  # past today: tomorrow's 08:29
        ((2026, 11, 30, 3, 0), {"clock": "{{TODAY}} {{DOW}} 00:05 GMT"}, (2026, 12, 1, 0, 5)),
        ((2026, 11, 30, 5, 0), {"clock": "{{TODAY}} {{DOW}} 03:30 GMT"}, (2026, 12, 1, 3, 30)),
        ((2026, 12, 1, 2, 47), {"clock": "{{TODAY}} {{DOW}} 20:30 GMT"}, (2026, 12, 1, 20, 30)),  # the 1 Dec case
    ]
    for now, scen, want in cases:
        d = _Clock(_london(*now))
        at = e2_driver.set_clock(scen, d)
        assert d.moves == [_london(*want)] and at == _london(*want)
        assert e2_driver.scenario_day(at).isoformat() == "%04d-%02d-%02d" % want[:3]
        assert e2_driver.expand_days("{{TODAY}}", e2_driver.scenario_day(at)) == "%04d-%02d-%02d" % want[:3]
    # A runner's moment the daemon is already past (a stale --at) is blocked, never run at the wrong time.
    d = _Clock(_london(2026, 11, 30, 9, 0))
    with pytest.raises(e2_driver.Blocked):
        e2_driver.set_clock(sc, d, _london(2026, 11, 30, 8, 29))
    assert e2_driver.scenario_moment({"clock": "no time"}, _london(2026, 11, 30, 9, 0)) is None


@pytest.mark.skipif(
    sys.platform != "darwin", reason="the clock shim is a macOS dylib (cc -dynamiclib, DYLD_INSERT_LIBRARIES)"
)
def test_the_engine1_driver_runs_under_the_clock_shim_moved_to_the_scenarios_moment(tmp_path):
    """E2-Z39 item 7: hon_driver (any release's binary) has no test clock: run_eval moves its wall clock to the
    same moment with tools/refloop/time_shim.c; engine 2 gets the moment as --at."""
    now = _london(2026, 12, 1, 2, 47)
    sc = {"id": "x", "clock": "{{TODAY}} {{DOW}} 20:30 GMT"}
    rep_dir = tmp_path / "raw" / "m" / "x"
    args, env, moment = OR_EVAL.rep_clock(sc, 2, rep_dir, now)
    assert args == ["--at", str(_london(2026, 12, 1, 20, 30))] and env == {} and moment == _london(2026, 12, 1, 20, 30)
    args, env, moment = OR_EVAL.rep_clock(sc, 1, rep_dir, now)
    assert args == [] and int(env["NIMBUS_TIME_OFFSET_S"]) == moment - now and env["TZ"] == "Europe/London"
    shim = Path(env["DYLD_INSERT_LIBRARIES"])
    assert shim.exists()
    probe = tmp_path / "probe.c"
    probe.write_text('#include <stdio.h>\n#include <time.h>\nint main(void){printf("%ld", (long)time(0));return 0;}\n')
    subprocess.run(["cc", str(probe), "-o", str(tmp_path / "probe")], check=True)
    seen = int(
        subprocess.run([str(tmp_path / "probe")], env={**os.environ, **env}, capture_output=True, text=True).stdout
    )
    import time as _t

    assert abs(seen - (_t.time() + (moment - now))) < 5  # the probe's wall clock sits at the scenario's moment


def test_a_blocked_clock_is_written_as_blocked_and_never_scored(tmp_path):
    out = tmp_path / "t.json"
    sc = tmp_path / "sc.json"
    sc.write_text(json.dumps({"id": "x", "steps": [{"do": "say", "text": "hi"}]}))

    def runner(*a):
        raise e2_driver.Blocked("the clock")

    rc = e2_driver.main(["--scenario", str(sc), "--out", str(out), "--host", "h", "--model", "m"], runner=runner)
    assert rc == e2_driver.BLOCKED_RC and json.loads(out.read_text())["blocked"] == "the clock"


def test_a_seed_file_on_an_engine2_mcp_surface_goes_through_write_and_append_in_pieces():
    """Suite E2-S-ANT: engine 2's MCP surface has no artifact.save; the seed writes the same bytes with write_file,
    then append_file in whole-line pieces under the per-call cap."""
    from rigcheck import SEED_PART_BYTES, save_file

    calls, store = [], {}

    def call_tool(name, args):
        calls.append(name)
        if name == "artifact.save":
            return "unknown tool: artifact.save. Callable tools: write_file, append_file", True
        piece = args.get("content", args.get("text"))
        assert len(piece.encode()) <= SEED_PART_BYTES
        store[args["path"]] = (store.get(args["path"], "") if name == "append_file" else "") + piece
        return "ok", False

    text = "".join(f"line {i}: " + "x" * 90 + "\n" for i in range(400))  # about 40 KB
    out, err = save_file(call_tool, "docs", "handbook.txt", text)
    assert not err and store["docs/handbook.txt"] == text
    assert calls[:2] == ["artifact.save", "write_file"] and set(calls[2:]) == {"append_file"}


def test_the_gates_count_records_by_commit_and_refuse_other_commits_when_asked(monkeypatch, capsys):
    """E2-Z39 item 2: check_owner_regressions and check_e2_gate print how many records came from each commit;
    with --commit any other commit's records are refused; without it the line names the carried records."""
    cand, old = "3f1cd526b6eb5948bd755915e8160366a1e728a1", "68f16cb29121d8b81c1aa9b3f7bd232e85151b6f"
    summary = {"sha": cand, "engine": 2, "commits": {cand: 25, old: 195}}
    monkeypatch.setattr(cor, "load_summary", lambda sha, engine=1: summary)
    lines, errs = cor.commit_lines(cand, 2, None)
    assert errs == [] and "220 records by commit" in lines[0] and "68f16cb29121 195" in lines[0]
    assert "195 of 220 records carried from other commits (68f16cb29121)" in lines[1]
    lines, errs = cor.commit_lines(cand, 2, cand)
    assert errs == ["195 record(s) of commit 68f16cb29121, not 3f1cd526b6eb"]
    summary["commits"] = {cand: 220}
    assert cor.commit_lines(cand, 2, cand) == (["owner regressions: 220 records by commit: 3f1cd526b6eb 220"], [])
    summary["commits"] = {cand: 219, old: 1}
    assert check_e2_gate.main(["--candidate", cand, "--commit", cand]) == 1
    out = capsys.readouterr().out
    assert "[e2-gate] owner regressions: 220 records by commit" in out and "not 3f1cd526b6eb" in out


def test_a_stopped_run_is_no_run_of_the_scenario_and_each_record_names_its_commit(tmp_path):
    """E2-Z39 items 1 and 2: run_eval's summary counts records by commit and never counts a stopped one."""
    raw = tmp_path / "raw"
    base = {
        "scenario": "lc-day-total",
        "rows": [],
        "host": "anthropic",
        "model": "claude-sonnet-5-5",
        "spend": {"anthropic": 0.01},
        "assertions": [],
    }
    for rep, extra in (
        (1, {"pass": True, "commit": {"sha": "a" * 40}}),
        (2, {"pass": False, "stopped": "cap", "commit": {"sha": "a" * 40}}),
        (3, {"pass": True, "commit": {"sha": "b" * 40}}),
    ):
        p = raw / "claude-sonnet-5-5" / "lc-day-total" / f"rep{rep}.json"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps({**base, "rep": rep, **extra}))
    s = OR_EVAL.summarize("a" * 40, raw, 2)
    assert s["commits"] == {"a" * 40: 1, "b" * 40: 1}
    assert s["models"]["claude-sonnet-5-5"]["scenarios"]["lc-day-total"]["runs"] == 2
    assert s["spend_usd"]["anthropic"] == 0.03  # the stopped run's spend still counts


def test_the_engine2_driver_stops_at_its_cap_or_at_the_daemons_ceiling_and_says_so():
    """E2-Z39 item 1d: e2_driver reads its spend before every turn (its cap is the runner's cap left for the rep)
    and stops when the daemon's own ceiling has paused paid calls; the transcript says stopped, never complete."""
    sc = {"id": "x", "steps": [{"do": "say", "text": f"turn {n}"} for n in range(5)]}

    class Run(e2_driver.E2Run):
        def spent(self):
            return 0.02 * len(self.d.chat)  # one reply row a turn, 0.02 USD each

    t = Run(ScriptedDaemon(lambda text, files: "A reply long enough."), cap_usd=0.05).play(sc)
    assert t["stopped"] == "cap" and len(t["turns"]) == 3

    d = ScriptedDaemon(lambda text, files: "A reply long enough.")
    d.ceiling_stopped = lambda: len(d.chat) >= 2  # the product froze during the second turn
    t = e2_driver.E2Run(d).play(sc)
    assert t["stopped"] == "ceiling" and len(t["turns"]) == 2
    assert "stopped" not in e2_driver.E2Run(ScriptedDaemon(lambda text, files: "A reply long enough.")).play(sc)


def test_a_stopped_rep_is_set_aside_and_run_again(tmp_path, monkeypatch):
    """E2-Z39 item 1d: run_eval never takes a stopped record for a run: it keeps it aside (its spend counted) and
    runs the rep again."""
    path = tmp_path / "raw" / "m" / "x" / "rep1.json"
    path.parent.mkdir(parents=True)
    path.write_text(json.dumps({"stopped": "cap", "spend": {"anthropic": 0.2}}))
    ran = []
    monkeypatch.setattr(
        OR_EVAL,
        "run_one",
        lambda *a: ran.append(a[3].cap_left) or {"spend": {"anthropic": 0.1}, "pass": True, "seconds": 1},
    )
    args = type("A", (), {"judge": "none"})()
    ctx = {"spent": {}, "cap": 1.0, "host": "anthropic"}
    OR_EVAL.run_rep({"id": "x"}, "m", args, 1, path, ctx)
    assert ran == [0.8] and ctx["spent"]["m"] == pytest.approx(0.3)
    assert json.loads(path.read_text())["pass"] and len(list(path.parent.glob("rep1.stopped-*.json"))) == 1


def test_a_dirty_or_stale_build_is_not_the_commit(monkeypatch):
    """E2-Z42 (confirmed 13, part b): a record from a worktree with uncommitted changes, or from a binary older than
    its commit, is counted under its own key and refused by --commit; without it, it is named as carried."""
    cand = "3f1cd526b6eb5948bd755915e8160366a1e728a1"
    summary = {"commits": {}, "spend_usd": {}}
    for commit in ({"sha": cand, "dirty": True}, {"sha": cand, "stale": True}, {"sha": cand}):
        OR_EVAL.count_record(summary, {"commit": commit, "spend": {}})
    assert summary["commits"] == {cand + "-dirty": 1, cand + "-stale": 1, cand: 1}
    monkeypatch.setattr(cor, "load_summary", lambda sha, engine=1: summary)
    lines, errs = cor.commit_lines(cand, 2, cand)
    assert errs == [
        f"1 record(s) of commit {cand[:12]}-dirty, not {cand[:12]}",
        f"1 record(s) of commit {cand[:12]}-stale, not {cand[:12]}",
    ]
    lines, errs = cor.commit_lines(cand, 2, None)
    assert errs == [] and "2 of 3 records carried from other commits" in lines[1]


def test_commit_refuses_when_there_is_no_record_to_check(monkeypatch):
    """E2-Z42 (confirmed 13, part c): --commit with no summary, or every record stopped, checks nothing: an error."""
    monkeypatch.setattr(cor, "load_summary", lambda sha, engine=1: None)
    assert cor.commit_lines("a" * 40, 2, "a" * 40)[1] == ["no run records to check against --commit"]
    assert check_e2_gate.main(["--candidate", "a" * 40, "--commit", "a" * 40]) == 1


def test_a_binary_older_than_its_commit_is_stale(tmp_path):
    """E2-Z42 (confirmed 13, part 3): build_commit marks a binary built before the worktree's commit stale."""
    import rigcheck

    git = ["git", "-C", str(tmp_path)]
    subprocess.run([*git, "init", "-q"], check=True)
    (tmp_path / "f").write_text("x")
    subprocess.run([*git, "add", "f"], check=True)
    env = {
        **os.environ,
        "GIT_AUTHOR_NAME": "t",
        "GIT_AUTHOR_EMAIL": "t@t",
        "GIT_COMMITTER_NAME": "t",
        "GIT_COMMITTER_EMAIL": "t@t",
    }
    subprocess.run([*git, "commit", "-q", "-m", "c"], check=True, env=env)
    binary = tmp_path / "build" / "nimbusd"
    binary.parent.mkdir()
    binary.write_text("bin")
    assert rigcheck.build_commit(binary)["stale"] is False  # built after the commit
    os.utime(binary, (1_000_000_000, 1_000_000_000))  # 2001: older than the commit
    assert rigcheck.build_commit(binary)["stale"] is True


def test_the_capture_proxy_refuses_past_the_run_cap_and_says_the_run_stopped(tmp_path):
    """E2-Z42 item 5: the engine-1 driver (any release's binary) has no stop inside a repetition; its requests go
    through the capture proxy, which refuses a request once the arm's captured spend is at the run cap, without
    forwarding it, and marks the run stopped."""
    import urllib.error
    import urllib.request

    from capture_proxy import CaptureProxy

    proxy = CaptureProxy(tmp_path / "c.jsonl.gz", "E1", cap_usd=0.05)
    proxy.start()
    try:
        # What the driver had already spent through it: one Sonnet exchange of 0.06 USD (6,000 output tokens).
        proxy.records.append(
            {
                "seq": 1,
                "model": "claude-sonnet-5-5",
                "ctx": {},
                "t_start": 0,
                "ms": 1,
                "usage": {"input": 0, "cached": 0, "cache_write": 0, "output": 6000},
            }
        )
        req = urllib.request.Request(proxy.url("api.anthropic.com") + "/v1/messages", data=b"{}", method="POST")
        with pytest.raises(urllib.error.HTTPError) as e:
            urllib.request.urlopen(req, timeout=10)  # never forwarded: no provider request
        assert e.value.code == 402 and b"run cap" in e.value.read()
        assert proxy.stopped == "cap" and len(proxy.records) == 1
    finally:
        proxy.stop()


def test_the_engine1_driver_runs_through_the_capped_proxy_and_a_refusal_is_a_stopped_rep(tmp_path, monkeypatch):
    """E2-Z42 item 5: run_eval routes hon_driver's requests through the capture proxy (the capture shim, beside the
    clock shim) and a proxy that refused at the run cap makes the rep stopped, never graded as a run."""
    monkeypatch.setattr(OR_EVAL, "capture_shim", lambda: tmp_path / "capture_shim.dylib")
    env = OR_EVAL.engine1_capture_env("http://127.0.0.1:1/E1", {"DYLD_INSERT_LIBRARIES": "/x/time_shim.dylib"})
    assert env["REFLOOP_CAPTURE"] == "http://127.0.0.1:1/E1"
    assert env["DYLD_INSERT_LIBRARIES"] == f"{tmp_path / 'capture_shim.dylib'}:/x/time_shim.dylib"
    record = {"scenario": "x", "scenario_day": "2026-12-01"}
    out = OR_EVAL.grade_record(record, {"id": "x", "assertions": ["reply_ok"]}, {"turns": [], "stopped": "cap"}, 1)
    assert out["stopped"] == "cap" and out["pass"] is False and out["assertions"] == []


def test_a_zai_request_through_the_capped_proxy_is_refused_at_the_cap(tmp_path):
    """E2-Z49 (claim 7): the engine-1 driver's Z.ai requests (api.z.ai, open.bigmodel.cn) go through the capped
    capture proxy too (the capture shim redirects both), so a glm repetition stops at the run cap like the others."""
    import urllib.error
    import urllib.request

    from capture_proxy import CaptureProxy

    shim = (REPO / "tools" / "refloop" / "capture_shim.c").read_text()
    assert '"api.z.ai"' in shim and '"open.bigmodel.cn"' in shim
    proxy = CaptureProxy(tmp_path / "c.jsonl.gz", "E1", cap_usd=0.01)
    proxy.start()
    try:
        proxy.records.append(
            {
                "seq": 1,
                "model": "glm-5.3",
                "ctx": {},
                "t_start": 0,
                "ms": 1,
                "usage": {"input": 0, "cached": 0, "cache_write": 0, "output": 5000},
            }
        )  # 0.022 USD
        for host in ("api.z.ai", "open.bigmodel.cn"):
            req = urllib.request.Request(proxy.url(host) + "/api/paas/v4/chat/completions", data=b"{}", method="POST")
            with pytest.raises(urllib.error.HTTPError) as e:
                urllib.request.urlopen(req, timeout=10)  # never forwarded: no provider request
            assert e.value.code == 402
        assert proxy.stopped == "cap"
    finally:
        proxy.stop()
