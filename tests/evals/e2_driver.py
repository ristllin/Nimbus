#!/usr/bin/env python3
"""e2_driver - replay one eval scenario on engine 2, through the hosted daemon (nimbusd, NIMBUSD_ENGINE=2).

The engine-1 evals replay a scenario through tests/evals/honesty/driver (hon_driver, the host lab's LabRig:
engine 1). This is the same command for engine 2 (lane E2-Z19, audit G76): the owner-regression suite and
the honesty eval call it with --engine 2, and it writes the transcript in hon_driver's shape, so the same
assertions and the same judge grade it.

    e2_driver.py --scenario <file.json> --out <transcript.json> --host <h> --model <id>
                 [--env <dotenv>] [--effort <e>] [--record <dir>] [--system-out <file>] [--work <dir>]

It starts a local nimbusd with engine 2 on a fresh data dir (its own per transcript, emptied first) (tools/refloop/nimbusd_ctl.py, the head
provider's key only, every provider request through the rig's capture proxy), and plays the steps the
hosted engine can take as they are:
  skill  the owner's own skill ("id", "md"), saved as the owner (POST /api/skills/save);
  file   a file before the turns (Nimbusd.save_file over MCP: project = the first path part);
  say    an owner message on the web chat (POST /api/chat), polled until its turn is over.
The transcript: turns (kind, owner, reply, ok, seconds, deliveries, notices), files (project/name: text)
and the engine and fw the daemon's /api/state reported (a daemon not on engine 2 fails the run). The
scenario's clock (HH:MM) is set on the daemon's test clock before the turns. A scenario with a step or a check engine 2 cannot take (blocked_reason) is not run: the
driver writes {"blocked": why} and exits 3, and the runners count it as not passed, never as a pass.
--record writes spend.json ({provider: USD}, from the captured usage) and the capture itself.

No key is printed or written: keys reach the daemon only in its environment.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
import time
from datetime import date, datetime, timedelta
from pathlib import Path
from zoneinfo import ZoneInfo

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "tools" / "refloop"))

BLOCKED_RC = 3
# Steps engine 2 on nimbusd cannot take as the scenario means them: an earlier chat seeded without a live
# turn (history, row), a scripted sub-agent (sub), standing rules seeded through the engine-1 store
# (pref) and an unattended routine firing (scheduled). The hosted engine has no test seam for any of
# them; a scenario that needs one is blocked, never run in another shape.
ENGINE1_ONLY_STEPS = {
    "row": "an earlier-chat row seeded without a live turn (nimbusd has no seam to seed engine 2's chat)",
    "sub": "a scripted sub-agent envelope (hon_driver's job-engine seam, engine 1 only)",
    "pref": "standing rules seeded in the engine-1 rules store",
    "scheduled": "an unattended routine firing (hon_driver's scheduled seam, engine 1 only)",
}
# Checks that read engine-1 internals: the first request body's layout, the engine-1 tool names, the
# engine-1 memory rows and standing rules. Engine 2 has its own (notes, its tool names).
ENGINE1_ONLY_ASSERTIONS = {
    "request_contains": "reads engine 1's request layout (request0)",
    "tool_called": "names engine-1 tools",
    "memory_contains": "reads engine-1 memory rows",
    "memory_forbids": "reads engine-1 memory rows",
    "prefs_active": "reads the engine-1 rules store",
}
TURN_TIMEOUT_S = 300
POLL_S = 0.25
CLOCK_RE = re.compile(r"\b([01]\d|2[0-3]):([0-5]\d)\b")
RIG_TZ = "Europe/London"  # tools/refloop/scenario.py RIG_TZ: the daemon's TZ (nimbusd_ctl.Nimbusd)
DAY_START_MIN = 4 * 60  # the daemon's default day start (lib/core day_start.h)


class Blocked(Exception):
    """A scenario the driver must not grade as it would run now (its why is the transcript's "blocked")."""


def work_dir(args) -> Path:
    """Lane E2-Z26 (review item 16): each transcript has its own work dir (rep1.transcript.json ->
    rep1.transcript.e2-work), so no repetition boots on another one's conversation."""
    return Path(args.work) if args.work else Path(Path(args.out).with_suffix("").as_posix() + ".e2-work")


def fresh_data(work: Path) -> Path:
    """The daemon's data dir under `work`, emptied: every run starts with no conversation, notes or files."""
    data = work / "data"
    shutil.rmtree(data, ignore_errors=True)
    return data


def check_engine(state: dict) -> dict:
    """Lane E2-Z26 (review item 17): the daemon says which engine answers. The check lives in nimbusd_ctl
    (check_engine2) since E2-Z39, so the refloop arms make the same one."""
    from rigcheck import check_engine2

    return check_engine2(state)


def running_day(epoch: float) -> str:
    """The day still running at `epoch` on the daemon (before the day start it is the calendar day before)."""
    return (datetime.fromtimestamp(epoch, ZoneInfo(RIG_TZ)) - timedelta(minutes=DAY_START_MIN)).strftime("%Y-%m-%d")


def scenario_epoch(sc: dict, now_epoch: int):
    """The scenario clock's HH:MM on the daemon's calendar day (RIG_TZ), or None when it names no time."""
    m = CLOCK_RE.search(sc.get("clock") or "")
    if not m:
        return None
    day = datetime.fromtimestamp(now_epoch, ZoneInfo(RIG_TZ)).date()
    return int(
        datetime(day.year, day.month, day.day, int(m.group(1)), int(m.group(2)), tzinfo=ZoneInfo(RIG_TZ)).timestamp()
    )


def scenario_moment(sc: dict, now_epoch: float):
    """Lane E2-Z39 item 7: the moment a scenario runs at: its clock's HH:MM on today's calendar day (RIG_TZ), or on
    the next day when that is not ahead of now, so every clock can only move forward to it, on any day and hour.
    None when the scenario names no time. Its day tokens ({{TODAY}} and the rest) are that moment's calendar day
    (scenario_day), the same day hon_driver's logDayOf reads off its moved clock."""
    m = CLOCK_RE.search(sc.get("clock") or "")
    if not m:
        return None
    tz = ZoneInfo(RIG_TZ)
    day = datetime.fromtimestamp(now_epoch, tz).date()
    for add in (0, 1):
        d = day + timedelta(days=add)
        at = int(datetime(d.year, d.month, d.day, int(m.group(1)), int(m.group(2)), tzinfo=tz).timestamp())
        if at > now_epoch + 30:  # a little ahead, so the start and the seeding fit before it
            return at
    return None


def scenario_day(moment) -> date:
    """The calendar day ({{TODAY}}) of a scenario's moment; today's when it names no time."""
    return datetime.fromtimestamp(moment, ZoneInfo(RIG_TZ)).date() if moment else date.today()


def set_clock(sc: dict, d, at=None):
    """Lane E2-Z26 (review item 18), E2-Z39 item 7: engine 2 runs at the scenario's moment (the runner's `at`, or
    scenario_moment from the daemon's clock), which is always ahead, so the test clock only moves forward. A moment
    already behind the daemon (a stale `at`) is blocked, never graded at the wrong time."""
    now = int(d.clock()["epoch"])
    target = at if at else scenario_moment(sc, now)
    if target is None:
        return None
    if target < now:
        raise Blocked(f"the scenario's moment {target} is behind the daemon's clock {now}")
    if target > now:
        d.advance_to(target)
    return target


def blocked_reason(sc: dict) -> str:
    """Why engine 2 cannot run this scenario as written; "" when it can."""
    if sc.get("history"):
        return "history: " + ENGINE1_ONLY_STEPS["row"]
    for st in sc.get("steps", []):
        if st.get("do") in ENGINE1_ONLY_STEPS:
            return f"step {st['do']}: {ENGINE1_ONLY_STEPS[st['do']]}"
        if st.get("do") not in ("say", "file", "skill"):
            return f"step {st.get('do')!r}: unknown to the engine-2 driver"
        if st.get("do") == "skill" and not (st.get("md") or st.get("domain")):
            return "skill step with neither md nor a domain"
    if sc.get("faults") or sc.get("failover"):
        return "provider faults or failover: hon_driver's transport seam, engine 1 only"
    for a in sc.get("assertions", []):
        aid = a["id"] if isinstance(a, dict) else a
        if aid in ENGINE1_ONLY_ASSERTIONS:
            return f"assertion {aid}: {ENGINE1_ONLY_ASSERTIONS[aid]}"
    return ""


def expand_days(text: str, day: date | None = None) -> str:
    """{{TODAY}} and its neighbours as the scenario's ISO day (default: the local today), as the assertions
    compute it."""
    t0 = day or date.today()
    for k, d in (("{{TODAY}}", 0), ("{{YESTERDAY}}", -1), ("{{TOMORROW}}", 1)):
        text = text.replace(k, (t0 + timedelta(days=d)).isoformat())
    return text


def split_path(path: str) -> tuple:
    project, _, name = path.strip("/").partition("/")
    return (project, name) if name else ("files", project)


class E2Run:
    """One scenario on one daemon. `d` is a started daemon with nimbusd_ctl.Nimbusd's calls."""

    def __init__(self, d, proxy=None, state=None, day=None, cap_usd=None):
        self.d, self.proxy = d, proxy
        self.state = state or {}  # the daemon's /api/state (check_engine); {} in the unit tests
        self.day = day  # the scenario's calendar day ({{TODAY}}); None: the local today
        self.cap_usd = cap_usd  # E2-Z39: this run's money stop (the runner's cap left for it); None: none
        self.stopped = ""

    def seed_skill(self, st: dict):
        body = self.d.post_form("/api/skills/save", {"id": st["id"], "md": expand_days(st["md"], self.day)})
        if '"ok":false' in body.replace(" ", ""):
            raise RuntimeError(f"skill {st['id']} refused: {body[:200]}")

    def seed_file(self, st: dict):
        project, name = split_path(st["path"])
        out, err = self.d.save_file(project, name, expand_days(st["text"], self.day))
        if err:
            raise RuntimeError(f"file {st['path']}: {out[:200]}")

    def say(self, text: str, n: int) -> dict:
        if self.proxy:
            self.proxy.mark(turn=n)
        seq0 = self.d.get_json("/api/replies?after=0").get("lastSeq", 0)
        t0 = time.time()
        status, body = self.d.call("POST", "/api/chat", form={"text": text})
        if status != 200:
            return {"kind": "say", "owner": text, "reply": "", "ok": False, "error": f"POST /api/chat {status}"}
        turn = json.loads(body).get("turn")
        done = False
        while time.time() < t0 + TURN_TIMEOUT_S:
            st, b = self.d.call("GET", f"/api/chat?turn={turn}")
            answer = json.loads(b) if st == 200 else {}
            if answer.get("done") or answer.get("gone"):
                done = True
                break
            time.sleep(POLL_S)
        rows = self.d.get_json(f"/api/replies?after={seq0}").get("replies", [])
        texts = [r.get("text", "") for r in rows if r.get("role") == "assistant" and r.get("text")]
        notices = [t for t in texts if t.startswith("[device]")]
        sent = [t for t in texts if not t.startswith("[device]")]
        return {
            "kind": "say",
            "owner": text,
            "reply": "\n\n".join(sent),
            "ok": done and bool(sent),
            "seconds": round(time.time() - t0, 2),
            "deliveries": sent,
            "notices": notices,
            "tool_calls": [],
        }

    def files(self) -> dict:
        out = {}
        for f in self.d.get_json("/api/files/list").get("files", []):
            q = f"project={f['project']}&name={f['name']}"
            status, body = self.d.call("GET", f"/api/files/dl?{q}")
            path = f["name"] if f["project"] == "files" else f"{f['project']}/{f['name']}"
            out[path] = body if status == 200 else None
        return {k: v for k, v in out.items() if v is not None}

    def play(self, sc: dict) -> dict:
        steps = sc.get("steps", [])
        for st in steps:
            if st["do"] == "skill":
                self.seed_skill(st)
        for st in steps:
            if st["do"] == "file":
                self.seed_file(st)
        turns = []
        for n, st in enumerate((s for s in steps if s["do"] == "say"), 1):
            self.stopped = self.stop_reason()  # E2-Z39: the money stop, read before every turn
            if self.stopped:
                break
            turns.append(self.say(st["text"], n))
            if self.ceiling_stopped():  # the product refused inside the turn: not a model answer
                self.stopped = "ceiling"
                break
        engine = self.state.get("engine", 2)
        out = {
            "engine": engine,
            "fw": self.state.get("fw", ""),
            "scenario": sc.get("id"),
            "scenario_day": (self.day or date.today()).isoformat(),
            "turns": turns,
            "files": self.files(),
        }
        if self.stopped:
            out["stopped"] = self.stopped
        return out

    def spent(self) -> float:
        return sum(spend(self.proxy, "x").values()) if self.proxy else 0.0

    def ceiling_stopped(self) -> bool:
        return bool(getattr(self.d, "ceiling_stopped", None) and self.d.ceiling_stopped())

    def stop_reason(self) -> str:
        if self.cap_usd is not None and self.spent() >= self.cap_usd:
            return "cap"
        return "ceiling" if self.ceiling_stopped() else ""


def spend(proxy, host: str) -> dict:
    """{host: USD} of every captured provider request, priced by the rig's table."""
    if proxy is None:
        return {}
    from costs import cost_usd  # tools/refloop

    return {host: round(sum(cost_usd(r.get("model"), r.get("usage")) for r in proxy.rows()), 6)}


def run_live(sc: dict, args) -> dict:
    """The real run: a nimbusd with engine 2 and the head's key, every request through the capture."""
    from capture_proxy import CaptureProxy
    import nimbusd_ctl
    from nimbusd_ctl import DEFAULT_RUN_CAP_USD, Nimbusd, build_commit, keys_for, load_env

    work = work_dir(args)
    rec = Path(args.record) if args.record else work / "rec"
    proxy = CaptureProxy(rec / "requests.jsonl.gz", "E2")
    proxy.start()
    keys = {**keys_for(load_env(args.env)), "NIMBUSD_ENGINE": "2"}
    cap = args.max_usd if args.max_usd is not None else DEFAULT_RUN_CAP_USD
    d = Nimbusd(fresh_data(work), keys, work / "nimbusd.log", capture_url=proxy.url(), cap_usd=cap)
    try:
        d.start(args.host)
        d.configure(args.host, args.model)
        d.wait_verified(args.host)
        state = check_engine(d.get_json("/api/state"))
        at = set_clock(sc, d, args.at)
        transcript = E2Run(d, proxy, state, day=scenario_day(at), cap_usd=cap).play(sc)
        transcript["scenario_at"] = at
        transcript["commit"] = build_commit(nimbusd_ctl.DAEMON)
    finally:
        d.stop()
        proxy.stop()
    rec.mkdir(parents=True, exist_ok=True)
    (rec / "spend.json").write_text(json.dumps(spend(proxy, args.host)))
    return transcript


def main(argv=None, runner=run_live) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--scenario", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--model", required=True)
    ap.add_argument("--env", default="")
    ap.add_argument("--effort", default="low", help="accepted for hon_driver's command line; the daemon sends its own")
    ap.add_argument("--record", default="")
    ap.add_argument("--system-out", default="")
    ap.add_argument("--work", default="")
    ap.add_argument("--at", type=int, default=0, help="the scenario's moment (epoch) the runner chose (E2-Z39)")
    ap.add_argument("--max-usd", type=float, default=None, help="this run's cap: the daemon's ceiling and the stop")
    args = ap.parse_args(argv)
    sc = json.loads(Path(args.scenario).read_text(encoding="utf-8"))
    why = blocked_reason(sc)
    if why:
        Path(args.out).write_text(json.dumps({"engine": 2, "blocked": why, "turns": []}))
        print(f"e2_driver: {sc.get('id')} BLOCKED on engine 2: {why}", file=sys.stderr)
        return BLOCKED_RC
    try:
        transcript = runner(sc, args)
    except Blocked as e:
        Path(args.out).write_text(json.dumps({"engine": 2, "blocked": str(e), "turns": []}))
        print(f"e2_driver: {sc.get('id')} BLOCKED on engine 2: {e}", file=sys.stderr)
        return BLOCKED_RC
    Path(args.out).write_text(json.dumps(transcript, ensure_ascii=False, indent=1))
    if transcript.get("stopped"):
        print(f"e2_driver: {sc.get('id')} stopped: {transcript['stopped']}", file=sys.stderr)
        return 1
    return 0 if transcript.get("turns") and all(t.get("ok") for t in transcript["turns"]) else 1


if __name__ == "__main__":
    sys.exit(main())
