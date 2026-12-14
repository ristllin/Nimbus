"""Engine 2's first start on an engine-1 store, and the way back (lane E2-Z19, audit G73).

The leg runs in four phases around three flashes, on the Nimbus Classic (USB serial 44:1B:F6:8C:B7:94)
with a card that holds a copy of a real store (the owner's word: a copy of the Classic's own or of
Lumi's /mem and /data, never synthetic). One phase per run: NIMBUS_E2_MIG_PHASE, evidence in
NIMBUS_E2_MIG_DIR (the same directory for all four). The flashes are the owner's (rebuild/BENCH-OWED.md):

  1. seed         on v5.2.0 (pio run -e test-e1 -t upload --upload-port <port>, the engine-1 test image
                  of the release tag): the store has the member chat NIMBUS_E2_MIG_MEMBER and the
                  routine NIMBUS_E2_MIG_ROUTINE with its grants on; the phase records the episodic
                  listings, the rules and the routines (seed.json).
  2. first-start  after pio run -e test-e2 -t upload: engine 2's first start imports the store. The
                  phase reads the "e2: import chat=..." line (counts, verdict, ms), checks the import
                  ended ok and carried rows, waits for one wake-up of the routine and its report to
                  the owner and the fan-out to the member chat, and asks NIMBUS_E2_MIG_RECALL
                  ("question|expected") about a fact only the imported memory holds (memory search
                  below the import floor). Records first.json.
  3. back         after pio run -e test-e1 -t upload again (or /update back yes to the v5.2.x
                  release): the episodic rows of seed.json are all there unchanged, and the rules
                  and the routines are byte for byte the seed's (volatile run fields aside).
  4. forward      after pio run -e test-e2 -t upload again: engine 2 starts without a second import
                  (no import line, or one with reentry) and its routines are the first start's.

Markers: hil + net + agent (a few short turns on the unit's head). The host half (test_*_host below)
checks the comparisons on recorded snapshots and runs anywhere.
"""

from __future__ import annotations

import json
import os
import re
import sys
import time
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent / "storm"))

PHASE = os.environ.get("NIMBUS_E2_MIG_PHASE", "")
EVIDENCE = Path(os.environ.get("NIMBUS_E2_MIG_DIR", "e2-migration-evidence"))
MEMBER = os.environ.get("NIMBUS_E2_MIG_MEMBER", "")
ROUTINE = os.environ.get("NIMBUS_E2_MIG_ROUTINE", "")
RECALL = os.environ.get("NIMBUS_E2_MIG_RECALL", "")
WAKE_S = float(os.environ.get("NIMBUS_E2_MIG_WAKE_S", "900"))
IMPORT_WAIT_S = 600.0
ROUTINE_WAIT_S = 30.0  # the routine table is loaded a few seconds into a boot
ASK_CHAT = "web"  # the chat the phases ask on (_ask posts to /api/chat): its import line is the one judged
VOLATILE = ("lastRun", "nextRun", "firesToday", "tokensToday", "lastResult", "fail", "skipped")

IMPORT_RE = re.compile(
    r"e2: import chat=(?P<chat>\S+) (?P<result>[a-z_]+)@\S* step=(?P<step>\S+) reentry=(?P<reentry>-?\d+) "
    r"digest0=(?P<digest0>-?\d+) carried=(?P<carried>-?\d+) verdict=(?P<verdict>\S+) exported=(?P<exported>-?\d+) "
    r"asks=(?P<asks>\d+) turns=(?P<turns>\d+) imported=(?P<imported>\d+) named=(?P<named>\d+) items=(?P<items>\d+) "
    r"hi=\S+ ms=(?P<ms>\d+)"
)


def parse_import(lines, chat: "str | None" = None) -> "dict | None":
    """The last import line's fields (ints where they are numbers), or None. With `chat`, only that chat's line: a
    first start imports every chat that wakes (the web chat the leg asks on, and a routine's member chat with no
    history of its own), so the last line of all may be another chat's."""
    hits = [m for m in (IMPORT_RE.search(ln) for ln in lines) if m and (chat is None or m.group("chat") == chat)]
    if not hits:
        return None
    out = hits[-1].groupdict()
    return {k: (int(v) if re.fullmatch(r"-?\d+", v) else v) for k, v in out.items()}


def stable_routines(loops: dict) -> list:
    """The routines without the fields a run moves, sorted by id: what must survive byte for byte."""
    rows = loops.get("loops") if isinstance(loops, dict) else loops
    return sorted(
        ({k: v for k, v in r.items() if k not in VOLATILE} for r in rows or []), key=lambda r: str(r.get("id"))
    )


def missing_rows(seed_rows: list, back_rows: list) -> list:
    """The seed's episodic rows that are not in the back listing exactly as they were."""
    have = {json.dumps(r, sort_keys=True) for r in back_rows}
    return [r for r in seed_rows if json.dumps(r, sort_keys=True) not in have]


def import_problems(imp: "dict | None") -> list:
    if imp is None:
        return ["no 'e2: import' line: engine 2 did not import at its first start"]
    errs = []
    if imp["result"] != "ok":
        errs.append(f"the import ended {imp['result']} at step {imp['step']}")
    if imp["imported"] + imp["carried"] <= 0:
        errs.append(f"the import carried nothing (imported={imp['imported']} carried={imp['carried']})")
    return errs


# ---- host half --------------------------------------------------------------------------------------

LINE = (
    "e2: import chat=web ok@ step=done reentry=0 digest0=1 carried=40 verdict=kept exported=1 asks=2 turns=90 "
    "imported=88 named=3 items=12 hi=m0000abcd ms=4200 queries=6 stackFree=3000 intLargest=9000 psramFree=7000000"
)


@pytest.mark.host
def test_import_line_is_read_and_judged_host():
    imp = parse_import(["x", LINE])
    assert imp and imp["turns"] == 90 and imp["imported"] == 88 and imp["result"] == "ok"
    assert import_problems(imp) == []
    assert import_problems(None) and import_problems({**imp, "result": "sd_busy"})
    assert import_problems({**imp, "imported": 0, "carried": 0})


@pytest.mark.host
def test_the_asked_chats_import_line_is_judged_not_the_last_one_host():
    member = LINE.replace("chat=web", "chat=990077123", 1)
    member = re.sub(r"turns=\d+ imported=\d+", "turns=0 imported=0", member)
    imp = parse_import(["x", LINE, member], "web")
    assert imp and imp["chat"] == "web" and imp["imported"] == 88
    assert parse_import(["x", LINE, member])["imported"] == 0  # the last line of all is the member chat's empty one


@pytest.mark.host
def test_an_empty_routine_list_at_boot_is_read_again_host(monkeypatch):
    answers = [[], {"loops": [{"id": "lp1", "name": "mig check"}]}]

    class Net:
        def get_json(self, path, timeout=10.0):
            return answers.pop(0) if len(answers) > 1 else answers[0]

    monkeypatch.setattr(sys.modules[__name__], "ROUTINE", "lp1")
    monkeypatch.setattr(time, "sleep", lambda s: None)
    assert _routine_on_device(Net(), within_s=5.0)["id"] == "lp1"


@pytest.mark.host
def test_the_way_back_comparisons_host():
    a = {"loops": [{"id": 2, "name": "brief", "prompt": "p", "lastRun": 5}, {"id": 1, "name": "x", "nextRun": 9}]}
    b = {"loops": [{"id": 1, "name": "x", "nextRun": 99}, {"id": 2, "name": "brief", "prompt": "p", "lastRun": 7}]}
    assert stable_routines(a) == stable_routines(b)
    assert stable_routines(a) != stable_routines({"loops": [{"id": 2, "name": "brief", "prompt": "q"}]})
    rows = [{"id": "e1", "text": "hello"}, {"id": "e2", "text": "there"}]
    assert missing_rows(rows, rows + [{"id": "e3", "text": "new"}]) == []
    assert missing_rows(rows, [{"id": "e1", "text": "hello!"}, rows[1]]) == [rows[0]]


# ---- the board phases -------------------------------------------------------------------------------


def snapshot(net) -> dict:
    sessions = ["web", *([MEMBER] if MEMBER else [])]
    epi = {
        s: net.get_json(f"/api/mem/episodic?session={s}&limit=50", timeout=30.0).get("messages", []) for s in sessions
    }
    return {
        "state": {k: net.get_json("/api/state", timeout=10.0).get(k) for k in ("fw", "build")},
        "episodic": epi,
        "rules": net.get("/api/prefs", timeout=10.0).text,
        "routines": net.get_json("/api/loops", timeout=10.0),
        "tenants": net.get_json("/api/tenant", timeout=10.0),
    }


def _need(cond: bool, why: str):
    if not cond:
        pytest.skip(why)


def _read(name: str) -> dict:
    path = EVIDENCE / name
    _need(path.exists(), f"{path} is missing: run the earlier phase first")
    return json.loads(path.read_text(encoding="utf-8"))


def _write(name: str, data: dict):
    EVIDENCE.mkdir(parents=True, exist_ok=True)
    (EVIDENCE / name).write_text(json.dumps(data, indent=1, sort_keys=True), encoding="utf-8")


def _out_count(net, chat: str) -> int:
    day = time.strftime("%Y-%m-%d", time.gmtime())
    page = net.get_json(f"/api/tg/archive?chat={chat}&day={day}&limit=200", timeout=20.0)
    return sum(1 for r in page.get("rows", []) if r.get("dir") == "out")


def _routine(loops: dict) -> dict:
    rows = loops.get("loops") if isinstance(loops, dict) else loops
    hit = [r for r in rows or [] if str(r.get("id")) == ROUTINE]
    assert hit, f"routine {ROUTINE} is not on the device"
    return hit[0]


def _routine_on_device(net, within_s: float = ROUTINE_WAIT_S) -> dict:
    """The seeded routine as /api/loops lists it, read again for a bounded time: in the first seconds of a boot the
    list answers empty before the routine table is loaded (17:50:27Z on 14 Dec, lane E2-H2: one read at the restart
    gave [], the next, 6 s later, the routine)."""
    end = time.time() + within_s
    while True:
        loops = net.get_json("/api/loops", timeout=10.0)
        rows = loops.get("loops") if isinstance(loops, dict) else loops
        if any(str(r.get("id")) == ROUTINE for r in rows or []) or time.time() >= end:
            return _routine(loops)
        time.sleep(2.0)


def _ask(net, text: str, timeout_s: float = 150.0) -> str:
    r = net.post("/api/chat", {"text": text}, timeout=10.0)
    assert r.status_code == 200, f"/api/chat -> {r.status_code}"
    turn = str(r.json().get("turn") or "")
    end = time.time() + timeout_s
    while time.time() < end:
        j = net.get_json(f"/api/chat?turn={turn}", timeout=10.0)
        if j.get("done"):
            return str(j.get("reply") or "")
        time.sleep(2.0)
    pytest.fail(f"turn {turn} was not answered in {timeout_s:.0f}s")


@pytest.mark.hil
@pytest.mark.net
@pytest.mark.engine1_only("the seed and back phases run on the v5.2.0 engine-1 image")
def test_phase_seed_on_v520(net):
    _need(PHASE == "seed", "NIMBUS_E2_MIG_PHASE is not seed")
    _need(bool(MEMBER and ROUTINE), "name NIMBUS_E2_MIG_MEMBER and NIMBUS_E2_MIG_ROUTINE (the owner's store)")
    snap = snapshot(net)
    assert str(snap["state"]["fw"]).startswith("v5.2"), f"not the v5.2.x image: {snap['state']}"
    assert any(t.get("id") == MEMBER and t.get("role") != "owner" for t in snap["tenants"].get("tenants", [])), (
        f"member chat {MEMBER} is not a member on this store"
    )
    _routine(snap["routines"])
    _write("seed.json", snap)


@pytest.mark.hil
@pytest.mark.net
@pytest.mark.agent
@pytest.mark.engine2_only
def test_phase_first_start_on_engine2(device, net):
    import kit

    _need(PHASE == "first-start", "NIMBUS_E2_MIG_PHASE is not first-start")
    seed = _read("seed.json")
    tap = kit.LogTap(net, console=kit.ConsoleTap(device))
    lines: list = []
    _ask(net, "Reply OK only: first start on engine 2.")  # the owner chat's binding boots and imports
    end = time.time() + IMPORT_WAIT_S
    while time.time() < end and parse_import(lines, ASK_CHAT) is None:
        lines += tap.poll()
        time.sleep(2.0)
    imp = parse_import(lines, ASK_CHAT)
    errs = import_problems(imp)
    assert not errs, "; ".join(errs)
    before = _routine_on_device(net)
    member_out = _out_count(net, MEMBER)
    end = time.time() + WAKE_S
    woke = None
    while time.time() < end and woke is None:
        now = _routine(net.get_json("/api/loops", timeout=10.0))
        if now.get("lastRun") != before.get("lastRun"):
            woke = now
        time.sleep(10.0)
    assert woke, f"routine {ROUTINE} did not wake within {WAKE_S:.0f}s (set it to fire inside the window)"
    time.sleep(60.0)
    assert _out_count(net, MEMBER) > member_out, "the routine's report did not fan out to the member chat"
    if RECALL:
        question, expected = RECALL.split("|", 1)
        answer = _ask(net, question)
        assert expected.lower() in answer.lower(), f"memory search below the import floor missed: {answer[:200]!r}"
    _write("first.json", {**snapshot(net), "import": imp, "woke": woke, "seed_fw": seed["state"]["fw"]})


@pytest.mark.hil
@pytest.mark.net
@pytest.mark.engine1_only("the seed and back phases run on the v5.2.0 engine-1 image")
def test_phase_back_on_v520(net):
    _need(PHASE == "back", "NIMBUS_E2_MIG_PHASE is not back")
    seed, back = _read("seed.json"), snapshot(net)
    _write("back.json", back)
    assert str(back["state"]["fw"]).startswith("v5.2"), f"not back on v5.2.x: {back['state']}"
    for session, rows in seed["episodic"].items():
        lost = missing_rows(rows, back["episodic"].get(session, []))
        assert not lost, f"{session}: {len(lost)} seed rows changed or gone after the way back: {lost[:2]}"
    assert back["rules"] == seed["rules"], "the rules are not the seed's byte for byte"
    assert stable_routines(back["routines"]) == stable_routines(seed["routines"]), "the routines changed"


@pytest.mark.hil
@pytest.mark.net
@pytest.mark.agent
@pytest.mark.engine2_only
def test_phase_forward_on_engine2(device, net):
    import kit

    _need(PHASE == "forward", "NIMBUS_E2_MIG_PHASE is not forward")
    first = _read("first.json")
    tap = kit.LogTap(net, console=kit.ConsoleTap(device))
    _ask(net, "Reply OK only: forward again on engine 2.")
    time.sleep(30.0)
    imp = parse_import(tap.poll(), ASK_CHAT)
    assert imp is None or imp["reentry"] > 0, f"engine 2 imported the store a second time: {imp}"
    now = snapshot(net)
    _write("forward.json", now)
    assert stable_routines(now["routines"]) == stable_routines(first["routines"]), (
        "the routines moved on the way forward"
    )
