#!/usr/bin/env python3
"""The proof that a hosted Nimbus of an old release moves to this one without losing anything, and back.

For each data set a made-up person lives some days on the old release itself (talk.py). Then:
  forward  this release starts on that data. Every turn is there in the order the old release shows, every file, memory,
           key, chat, connector, skill, routine, wake-up, rule and limit too, and engine 2 runs.
  killed   the first start is killed at many moments; the next one ends in the same conversation.
  back     the old release starts again; its next request holds what was said on this release.
  again    this release again; what was said in between is there, once.
A data set whose rows cannot be numbered safely must be refused: "does not move". Then nothing is changed, and the
instance still answers, keeps its spending limit and says why.

  python3 tools/vn_move/vn_move.py --work DIR --drivers ../solide-drivers            native daemons
  python3 tools/vn_move/vn_move.py --work DIR --runner docker       containers of the real Dockerfiles, built here
  python3 tools/vn_move/vn_move.py --work DIR --runner taken-out    the programs of those images as plain processes
  python3 tools/vn_move/vn_move.py --work DIR --build v5.2.1        only builds one image, into DIR/images
  ... --runner docker --images DIR/images --only v5.2.1             one data set with images that were built before
.github/workflows/vn-move.yml does the last two, one machine for each image and for each data set.

No network, no key, no real data: every service is provider.py on loopback. Exit code 0: every data set passed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import signal
import sys
import time
import urllib.parse
from collections.abc import Callable
from pathlib import Path

import daemons
import talk
from daemons import FAKE_KEYS, NEW, TOKEN, ContainerDaemon, Daemon, NativeDaemon, Start, free_port
from provider import MARKER, Provider

WEB = "owner"
STAMP = re.compile(r"^\[\d{4}-\d\d-\d\d \w{3} \d\d:\d\d\] ")
SEEN = re.compile(r"\((?:seen in its turn;|attached:|kept;)[^)]*\)")
LIMIT_KB = 256 * 1024  # the memory limit of a hosted instance


class Failed(Exception):
    pass


def need(ok: bool, what: str) -> None:
    if not ok:
        raise Failed(what)


def mark(text: str) -> str:
    return hashlib.sha256(text.encode()).hexdigest()[:12]


def list_mark(turns: list[tuple[str, str]]) -> str:
    """One hash over every (role, text), in order."""
    return mark("\n".join(f"{r}:{mark(t)}" for r, t in turns))


# ---- starting a release ---------------------------------------------------------------------------------------
class Runner:
    """Starts the old releases and this one, natively or in containers, on made-up keys and the stand-in."""

    def __init__(self, a: argparse.Namespace, provider: Provider, old: set[str]) -> None:
        """`old`: the old releases the chosen data sets need."""
        self.docker, self.provider, self.work = a.runner == "docker", provider, a.work
        self.native = a.runner == "native"
        self.shim = daemons.build_shim(a.work)
        self.programs = {v: self.program(a, v) for v in (NEW, *sorted(old))}

    def program(self, a: argparse.Namespace, version: str) -> str:
        """What starts a release: a program, or an image."""
        if self.native and version == NEW:
            return str(a.new)
        if self.native:
            return str(daemons.build_native(version, a.work, a.drivers, a.json_lib))
        image = daemons.load_image(version, a.images) if a.images else daemons.build_image(version, a.work)
        return image if self.docker else str(daemons.take_out(image, version, a.work))

    def start(
        self, version: str, data: Path, days_ago: int = 0, ready: bool = True, without: tuple[str, ...] = ()
    ) -> Daemon:
        port = free_port()
        env = {
            **FAKE_KEYS, "TELEGRAM_BOT_TOKEN": "7001:MOVE-MADE-UP", "NIMBUSD_WEB_TOKEN": TOKEN, "TZ": "Europe/London",
            "NIMBUSD_CONTROL_ADDR": "127.0.0.1", "NIMBUSD_CONTROL_PORT": str(port), "NIMBUSD_PRIORITY": "anthropic",
        }  # fmt: skip
        if version == NEW:
            env |= {"NIMBUSD_TEST_CLOCK": "1", "NIMBUSD_TEST_PROVIDER": self.provider.base}
            if not self.docker:
                env["NIMBUSD_ENGINE"] = "2"  # as the image sets it; a container proves the image's own setting
        else:
            env["VNMOVE_PROVIDER"] = self.provider.base
        if days_ago:
            env["VNMOVE_SHIFT"] = str(-86400 * days_ago)
        env = {k: v for k, v in env.items() if k not in without}
        log = data.parent / f"{data.name}.log"
        how = Start(data, port, log, env, self.shim, held=not ready)
        d: Daemon = (
            ContainerDaemon(self.programs[version], how)
            if self.docker
            else NativeDaemon(Path(self.programs[version]), how)
        )
        if ready:
            d.wait_ready()
        return d


# ---- what an instance holds -----------------------------------------------------------------------------------
def history(data: Path, chats: tuple[str, ...]) -> list[dict]:
    """The conversation's rows on the volume, in file order: the order every release reads them in."""
    out = []
    for p in sorted((data / "mem" / "episodic").glob("[0-9]*.jsonl")):
        for line in p.read_text(encoding="utf-8").splitlines():
            row = json.loads(line)
            if row["sid"] in chats and row["kind"] in ("message", "image"):
                out.append(row)
    return out


def turns(rows: list[dict]) -> list[tuple[str, str]]:
    return [(r["role"], words(r["text"])) for r in rows]


def shown(d: Daemon, chats: tuple[str, ...]) -> list[tuple[str, str]]:
    """The conversation as the release's own page shows it, oldest first: all of it where the page can go back (v5.2.1
    and later), else its newest part."""
    out: list[dict] = []
    before, asked = "", None
    while before != asked:
        asked = before
        answer = d.get(f"/api/mem/episodic?limit=1000&before={urllib.parse.quote(asked)}") or {}
        page = [dict(m, sid=m["session"]) for m in answer.get("messages", [])]
        out += page
        if answer.get("olderExists"):  # a page can be empty and still name the place to go on from
            before = answer.get("nextBefore") or (page[-1]["id"] if page else asked)
    return turns([m for m in out if m["sid"] in chats and m["kind"] in ("message", "image")][::-1])


def settled(d: Daemon, chats: tuple[str, ...], seconds: float = 60) -> list[tuple[str, str]]:
    """The same once the page has stopped growing: a release reads the older rows in the background after a start."""
    end, page, still = time.monotonic() + seconds, shown(d, chats), 0
    while still < 6:
        need(time.monotonic() < end, "the page never stopped growing")
        time.sleep(0.5)
        now = shown(d, chats)
        page, still = now, still + 1 if now == page else 0
    return page


def summarized(data: Path, chats: tuple[str, ...]) -> int:
    """How many rows of the owner's conversation the old release's summary covers. v5.2.1's record names the last one
    beside the time of the summary, the fourth field. The number in the fifth is only where its own requests began."""
    fold = data / "mem" / "chatsum.txt"
    records = fold.read_text(encoding="utf-8").split("\x1e") if fold.exists() else []
    fields = next((r.split("\x1f") for r in records if r.startswith(WEB + "\x1f")), [])
    last = fields[3].partition(";")[2] if len(fields) > 3 else ""
    return sum(r["id"] <= last for r in history(data, chats)) if last else 0


def model_requests(p: Provider) -> list[dict]:
    """The requests of turns: a check or a summary has no tools."""
    return [r for r in p.requests if r.get("tools")]


def words(text: str) -> str:
    """A photo's row says how it is seen again, and each engine has its own way."""
    return SEEN.sub("(a photo)", text)


def told(request: dict) -> list[tuple[str, str]]:
    """The turns one request of this release holds, without its own lines and time marks."""
    out = []
    for m in request["messages"]:
        for c in m["content"] if isinstance(m["content"], list) else [{"type": "text", "text": m["content"]}]:
            text = c.get("text", "")
            if c.get("type") == "text" and not text.startswith("[device]"):
                out.append((m["role"], words(STAMP.sub("", text))))
    return out


def stored(data: Path, chat: str = WEB) -> list[tuple[str, str]]:
    """The turns in this release's own store."""
    out = []
    for seg in sorted((data / "mem" / "tx" / chat).glob("seg-*.jsonl")):
        for line in seg.read_text(encoding="utf-8").splitlines():
            item = json.loads(line)
            if item.get("k") in ("u", "a") and item.get("x"):
                out.append(("user" if item["k"] == "u" else "assistant", words(item["x"])))
    return out


def part(d: Daemon, path: str, key: str) -> list | dict:
    """One list of an answer; [] where the release has no such page."""
    answer = d.get(path)
    return (answer.get(key) if isinstance(answer, dict) else None) or []


def rows_of(d: Daemon, path: str, key: str, *fields: str) -> list[tuple]:
    return sorted(tuple(row[f] for f in fields) for row in part(d, path, key))


def kept(d: Daemon) -> dict[str, object]:
    """Everything beside the conversation that the page of this release shows, in one form for every release."""
    out = {
        "memories": rows_of(d, "/api/mem/vector?limit=200", "entries", "content", "permanent"),
        "scratchpad": [part(d, "/api/mem/scratchpad", tier) for tier in ("active", "short", "mid", "long")],
        "keys": sorted(k for k, v in dict(part(d, "/api/orch", "providers")).items() if v.get("hasKey")),
        "chats": rows_of(d, "/api/telegram", "allow", "id", "name", "owner"),
        "connectors": rows_of(d, "/api/connectors", "configured", "name", "url", "hasTok"),
        "routines": sorted((r["name"], r["kind"], r["at"]) for r in d.get("/api/loops") or [] if r["kind"] != "once"),
        "skills": [row for row in rows_of(d, "/api/skills/list", "skills", "id", "source") if row[1] != "builtin"],
        "rules and questions": [lines_of(d.data / "mem" / n) for n in ("prefs.txt", "openq.txt")],
        "wake-ups": rows_of(d, "/api/wakeups", "wakeups", "note"),
        "limit": limit_of(d),
    }
    return {k: v for k, v in out.items() if v}


def limit_of(d: Daemon) -> int | None:
    """The monthly limit the owner set, in cents; a default one is not theirs."""
    spend = dict(part(d, "/api/state", "spend"))
    return spend.get("limitCents") if spend.get("ownerSet") else None


def lines_of(path: Path) -> list[str]:
    """The words of a small store, without its header and the marks beside them."""
    if not path.exists():
        return []
    return [ln.split("\t")[-1] for ln in path.read_text(encoding="utf-8").splitlines() if ln and not ln.startswith("#")]


def files(data: Path) -> dict[str, str]:
    """Every file the person or the assistant made, and the volume's settings and keys, by content."""
    names = [data / "config.env", *(data / "mem" / "files").rglob("*"), *(data / "mem" / "photos").glob("*"),
             *(p for p in data.rglob("*secret*"))]  # fmt: skip
    return {str(p.relative_to(data)): mark(p.read_bytes().hex()) for p in names if p.is_file() and p.name != ".index"}


def named_rows(data: Path) -> list[str]:
    """Every place outside the day streams that holds the number of a row (ruling 8: v4.5.13 must have none)."""
    ids = set()
    for p in (data / "mem" / "episodic").glob("*.jsonl"):
        ids |= set(re.findall(r'^\{"id":"(m[0-9a-f]{8})"', p.read_text(encoding="utf-8"), re.M))
    found = [f"{p.name}: tag" for p in (data / "mem" / "episodic").glob("*.jsonl") if '"turn:m' in p.read_text(encoding="utf-8")
             or ",turn:m" in p.read_text(encoding="utf-8")]  # fmt: skip
    for p in data.rglob("*"):
        if p.is_file() and p.parent.name != "episodic":
            hits = {h.decode() for h in re.findall(rb"m[0-9a-f]{8}", p.read_bytes())} & ids
            found += [f"{p.relative_to(data)}: {h}" for h in sorted(hits)]
    return found


# ---- the proof of one data set --------------------------------------------------------------------------------
class Proof:
    def __init__(self, name: str, life: talk.Life, runner: Runner, kills: int) -> None:
        self.name, self.life, self.runner, self.p, self.kills = name, life, runner, runner.provider, kills
        self.dir = runner.work / "runs" / name
        shutil.rmtree(self.dir, ignore_errors=True)
        self.dir.mkdir(parents=True)
        self.old = life.stages[-1].version
        self.chats = (WEB,) if life.line_from is None else (WEB, str(talk.OWNER_TG))
        self.table: dict[str, str] = {}
        self.peak = 0

    def note(self, column: str, text: str) -> None:
        self.table[column] = text
        print(f"  {column}: {text}", flush=True)

    def copy(self, source: Path, name: str) -> Path:
        shutil.copytree(source, self.dir / name)
        return self.dir / name

    def say(self, d: Daemon, text: str) -> dict:
        """One message on the page; the first request it made."""
        before = len(self.p.requests)
        answer = d.say(text)
        need("Understood" in answer, f"no answer to {text!r}: {answer!r}")
        return model_requests_from(self.p, before)[0]

    def run(self) -> str:
        self.make()
        if self.life.moves and self.life.line_from is None:
            self.forward()
        elif self.life.moves:
            self.forward()
            self.killed()
            self.back()
            self.again()
        else:
            self.stays()
        need(self.peak < LIMIT_KB, f"the memory peak is {self.peak} kB")
        self.note("memory peak", f"{self.peak // 1024} MB of 256 MB")
        if self.life.line_from is None:
            left = len(history(self.data, (str(talk.OWNER_TG),)))
            return f"moves, but {left} Telegram turns of the owner stay out of the conversation: the line was missing"
        return "moves" if self.life.moves else "does not move, as it must"

    # The old release makes its data, and shows it.
    def make(self) -> None:
        self.data = self.dir / "old"
        self.data.mkdir()
        settings = self.data / "config.env"
        settings.write_text("")
        n = 0
        for i, stage in enumerate(self.life.stages):
            if i == self.life.line_from:
                settings.write_text(f"NIMBUSD_TG_CHAT_ID={talk.OWNER_TG}\n")
            d = self.runner.start(stage.version, self.data, stage.days_ago)
            talk.live(self.p, d, stage, n, open_to_all=stage.version == "b6f9802" and not settings.read_text())
            n += stage.turns
            if i == len(self.life.stages) - 1:
                page, self.was_kept = settled(d, self.chats), kept(d)
            d.stop()
        days = len(list((self.data / "mem" / "episodic").glob("[0-9]*.jsonl")))
        need(
            days == len({s.days_ago for s in self.life.stages}),
            f"the old releases wrote {days} days: their clock did not move",
        )
        self.was = turns(history(self.data, self.chats))
        self.member_was = turns(history(self.data, (str(talk.MEMBER_TG),)))
        same = page == self.was[-len(page) :]  # beside rows with a number v5.2.1 cannot page through those without one
        need(
            len(page) > 10 and (same or not self.life.moves),
            f"{self.old} shows its rows in another order than the files",
        )
        self.was_files = files(self.data)
        self.covered = summarized(self.data, self.chats)
        size = sum(p.stat().st_size for p in (self.data / "mem" / "episodic").glob("*.jsonl"))
        self.names = named_rows(self.data)
        self.lines = len(day_rows(self.data, 10**9))
        empty = sum(
            p.read_text(encoding="utf-8").count('{"id":""') for p in (self.data / "mem" / "episodic").glob("*.jsonl")
        )
        self.note("made", f"{len(self.was)} rows ({len(page)} shown by {self.old} itself, {'same' if same else 'another'} order), {size // 1024} kB, "
                          f"{empty} rows without a number, {len(self.names)} places name a row, list {list_mark(self.was)}")  # fmt: skip
        if self.old == "v4.5.13":
            need(not self.names, f"v4.5.13 names rows by number: {self.names[:5]}")

    def check_kept(self, d: Daemon, what: str) -> None:
        now = kept(d)
        for k, v in self.was_kept.items():
            need(now.get(k) == v, f"{what}: {k} was {v!r}, is {now.get(k)!r}")
        now_files = files(d.data)
        gone = [k for k, v in self.was_files.items() if now_files.get(k) != v]
        need(not gone, f"{what}: files lost or changed: {gone}")

    def on_engine2(self, d: Daemon) -> dict:
        state = d.get("/api/state")
        need(
            state.get("engine") == 2 and not state.get("engine2Refused"),
            f"engine 2 does not run: {state.get('engine2Refused')}",
        )
        return state

    def check_turns(
        self, data: Path, request: dict, asked: str, was: list[tuple[str, str]], what: str
    ) -> tuple[int, int]:
        """This release's store holds the newest part of the old list, in its order, and so does the request. What lies
        before it is in the summary the old release had made, or it is only searched: the request says so."""
        have = stored(data)
        have = have[: next((i for i, t in enumerate(have) if t == ("user", asked)), len(have))]
        need(
            bool(have) and have == was[-len(have) :],
            f"{what}: the stored turns differ: {first_difference(was[-len(have) :], have)}",
        )
        said = told(request)
        need(said and said[-1] == ("user", asked), f"{what}: the request does not end with the message")
        said = said[:-1]
        need(
            bool(said) and said == was[-len(said) :],
            f"{what}: the request's turns differ: {first_difference(was[-len(said) :], said)}",
        )
        need(not self.covered or MARKER in json.dumps(request), f"{what}: the summary is not in the request")
        if len(said) < len(have):  # this release has summarized since: its summary says from where to where
            need(
                "Covers r1 to r" in json.dumps(request),
                f"{what}: {len(have) - len(said)} stored rows are in no summary",
            )
            return len(have), len(said)
        left = len(was) - len(have) - self.covered
        said_left = re.search(
            r"The (\d+) earlier messages? before .{1,60}? (?:is|are) not shown: search finds", json.dumps(request)
        )
        need(
            left == (int(said_left[1]) if said_left else 0),
            f"{what}: {left} older rows, and the request says {said_left and said_left[0]}",
        )
        return len(have), len(said)

    def forward(self) -> None:
        self.new = self.copy(self.data, "moved")
        before = len(self.p.requests)
        d = self.runner.start(NEW, self.new)
        self.on_engine2(d)
        found = re.search(r"import ok\S* .*imported=(\d+)", d.log_text())
        need(bool(found) and int(found[1]) > 0, "the import took nothing")
        paid = [len(json.dumps(r)) for r in self.p.requests[before:]]
        need(len(paid) == (1 if self.covered else 0), f"the start itself made {len(paid)} model requests")
        if paid:
            self.note("the start's own request", f"one, for the old summary, {paid[0]} bytes")
        asked = "What do you know about me?"
        request = self.say(d, asked)
        have, said = self.check_turns(self.new, request, asked, self.was, "forward")
        self.older = len(self.was) - have
        page = shown(d, self.chats)
        need(
            page[: len(self.was)] == self.was,
            f"forward: the page's history is not the old list: {first_difference(self.was, page)}",
        )
        self.check_kept(d, "forward")
        self.find_older(d, self.older)
        self.member(d)
        d.stop()
        self.peak = max(self.peak, d.peak_kb)
        self.table |= {"rows before": str(len(self.was)), "rows after": str(len(page[: len(self.was)])), "order equal": "yes",
                       "in the first request": f"yes, the newest {said}" + (f" and the summary of {self.covered}" if self.covered
                       else "") + (f"; it says that search finds the other {self.older - self.covered}"
                                   if self.older > self.covered else "")}  # fmt: skip
        self.note("forward", f"engine 2, {found[1]} rows imported, {have} stored and {said} in the first request"
                             f"{f', {self.covered} in the summary' if self.covered else ''}, "
                             f"all {len(self.was)} on the page, list {list_mark(page[: len(self.was)])}")  # fmt: skip

    def find_older(self, d: Daemon, older: int) -> None:
        """Search finds the very first message, and up to 20 of the long ones that are not in the store."""
        ask = {"walnut clock": "walnut clock in Porto"}
        entries = [t[:10] for r, t in self.was[:older] if r == "user" and t.startswith("Entry ")]
        ask |= {f"{e}": e for e in entries[:: max(len(entries) // 20, 1)]}
        for query, text in ask.items():
            self.p.results.clear()
            d.say(talk.order("search", query=query))
            need(any(text in r for r in self.p.results), f"search does not find {query!r}: {self.p.results[-1:]}")

    def member(self, d: Daemon) -> None:
        """Another person's chat: its own words come along, nobody else's; a stranger gets no turn. b6f9802 had no list
        of chats: whoever wrote to it is a stranger now, and without the line so is the owner."""
        strangers = [99]
        if self.old == "b6f9802":
            strangers += [talk.MEMBER_TG] + ([talk.OWNER_TG] if self.life.line_from is None else [])
        elif self.member_was:
            before = len(self.p.requests)
            talk.telegram(self.p, d, talk.MEMBER_TG, "Which locker is mine?")
            said = told(model_requests_from(self.p, before)[0])[:-1]
            need(said == self.member_was, f"the member's turns differ: {first_difference(self.member_was, said)}")
        before = len(self.p.requests)
        for chat in strangers:
            self.p.telegram(chat, "Hello, who is this?")
        time.sleep(1.5)
        need(not model_requests_from(self.p, before), "a stranger's message became a turn")

    def killed(self) -> None:
        """The first start on this release, killed at many moments from its first write on; the next start ends in the
        same conversation. `middle`: the kill came after the first write and before the import's record was done."""
        data = self.copy(self.data, "timed")
        d = self.runner.start(NEW, data, ready=False)
        begun_at = watch(lambda: begun(data))
        whole = watch(lambda: finished(data)) - begun_at
        d.kill()
        middle = 0
        for i in range(self.kills):
            data = self.copy(self.data, "killed")
            d = self.runner.start(NEW, data, ready=False)
            at = watch(lambda: begun(data)) + whole * i / self.kills
            while time.monotonic() < at:
                pass
            d.kill()
            middle += not finished(data)
            half = len(list((data / "mem" / "episodic").glob("*.tmp"))) + len(list(data.glob("before-v6.part")))
            d = self.runner.start(NEW, data)
            self.on_engine2(d)
            asked = "What do you know about me?"
            self.check_turns(data, self.say(d, asked), asked, self.was, f"kill {i} ({half} half files)")
            self.check_kept(d, "killed")
            d.stop()
            need(day_rows(data, self.lines) == day_rows(self.new, self.lines), "killed: the numbered rows differ")
            shutil.rmtree(data)
        need(middle > 0, "no kill came in the middle of the move")
        self.note("killed", f"{self.kills} kills within {whole * 1000:.0f} ms of the first write, {middle} before the import was done: "
                            "the same conversation each time")  # fmt: skip

    def back(self) -> None:
        d = self.runner.start(NEW, self.new)
        self.say(d, "The new lamp is brass.")
        talk.telegram(self.p, d, talk.OWNER_TG, "The cellar light is broken.")
        d.stop()
        self.now = stored(self.new)  # it begins where the import began
        d = self.runner.start(self.old, self.new)
        page = self.say(d, "What did we say last?")
        before = len(self.p.requests)
        talk.telegram(self.p, d, talk.OWNER_TG, "The gate code is 9921.")
        phone = model_requests_from(self.p, before)[0]
        # An old release shows each chat its own turns.
        need(
            "The new lamp is brass." in json.dumps(page),
            "back: the page's request does not hold what was said there on v6",
        )
        need(
            "The cellar light is broken." in json.dumps(phone),
            "back: the Telegram request does not hold what was said there on v6",
        )
        self.check_kept(d, "back")
        d.stop()
        self.note("back", f"{self.old} starts, its requests hold the v6 turns, the rest is unchanged")

    def again(self) -> None:
        d = self.runner.start(NEW, self.new)
        self.on_engine2(d)
        found = re.search(r"import ok\S* .*imported=(\d+)", d.log_text())
        between = [("user", "What did we say last?"), ("assistant", "Understood."), ("user", "The gate code is 9921."),
                   ("assistant", "Understood.")]  # fmt: skip
        asked = "And now?"
        was = self.was[: self.older] + self.now + between
        have, said = self.check_turns(self.new, self.say(d, asked), asked, was, "again")
        self.check_kept(d, "again")
        d.stop()
        self.peak = max(self.peak, d.peak_kb)
        self.note(
            "again", f"engine 2, {found[1] if found else 0} rows imported, {have} stored and {said} in the request"
        )

    # A data set that does not move: nothing changes, and the person keeps a working Nimbus.
    def stays(self) -> None:
        data = self.copy(self.data, "stays")
        d = self.runner.start(NEW, data)
        state = d.get("/api/state")
        why = state.get("engine2Refused") or ""
        need(state.get("engine") == 1 and bool(why), "it should have been refused")
        page, page_was = settled(d, self.chats), self.page_after_restart()
        need(page == page_was, f"the conversation is not shown as before: {first_difference(page_was, page)}")
        for p in (self.data / "mem" / "episodic").glob("*.jsonl"):
            need(
                (data / "mem" / "episodic" / p.name).read_bytes().startswith(p.read_bytes()),
                f"a refused start changed {p.name}",
            )
        need(not list(data.glob("before-v6*")), "a refused start made a copy")
        request = self.say(d, "Are you still there?")
        need(
            f"Last words of day {self.life.stages[-1].days_ago}" in json.dumps(request),
            "the request lost the conversation",
        )
        self.check_kept(d, "stays")
        self.spending(d)
        d.stop()
        self.peak = max(self.peak, d.peak_kb)
        self.note(
            "does not move",
            f"answers on engine 1, its page shows the same {len(page)} turns as {self.life.stages[-1].version}, "
            f"no file changed, limit kept, says: {why}",
        )

    def page_after_restart(self) -> list[tuple[str, str]]:
        """What the old release shows on the same volume. Beside numbered rows it cannot page through rows without a
        number, so this need not be the list of the files: the person must see what they saw before."""
        d = self.runner.start(self.life.stages[-1].version, self.copy(self.data, "restarted"))
        page = settled(d, self.chats)
        d.stop()
        return page

    def spending(self, d: Daemon) -> None:
        """The limit still stops paid requests: at 1 USD, with answers that say they read 400,000 tokens."""
        d.call("/api/orch", {"spendCeil": 100})
        self.p.tokens = 400000
        try:
            for i in range(10):
                before = len(self.p.requests)
                try:
                    d.say(f"Counting {i}.")
                except daemons.Refused as e:
                    need(i > 0 and len(self.p.requests) == before, f"the limit stopped too early or too late: {e}")
                    need(bool(d.get("/api/state")["spend"]["frozen"]), f"not the limit refused it: {e}")
                    return
            raise Failed("the spending limit never stopped a request")
        finally:
            self.p.tokens = 100


def model_requests_from(p: Provider, before: int) -> list[dict]:
    return [r for r in p.requests[before:] if r.get("tools")]


def first_difference(was: list, now: list) -> str:
    for i, (a, b) in enumerate(zip(was, now, strict=False)):
        if a != b:
            return f"at {i}: {a[0]} {a[1][:60]!r} / {b[0]} {b[1][:60]!r}"
    return f"{len(was)} and {len(now)} rows"


def watch(happens: Callable[[], bool], seconds: float = 60.0) -> float:
    """The moment something is first seen on the disk."""
    end = time.monotonic() + seconds
    while not happens():
        if time.monotonic() > end:
            raise Failed("the start wrote nothing")
    return time.monotonic()


def begun(data: Path) -> bool:
    """The start has written something of the move."""
    return any((data / n).exists() for n in ("before-v6.part", "before-v6", "mem/tx"))


def finished(data: Path) -> bool:
    """The import's record says it is done."""
    try:
        return json.loads((data / "mem" / "tx" / WEB / "migrated.json").read_text(encoding="utf-8"))["st"] == 3
    except (OSError, ValueError, KeyError):
        return False


def day_rows(data: Path, first: int) -> list[str]:
    """The first lines of the day streams, as bytes: what the numbering wrote."""
    out: list[str] = []
    for p in sorted((data / "mem" / "episodic").glob("[0-9]*.jsonl")):
        out += p.read_text(encoding="utf-8").splitlines()
    return out[:first]


# ---- an instance nobody lived in yet --------------------------------------------------------------------------
def new_instance(runner: Runner) -> str:
    """It starts without any key, as a new hosted instance does: engine 2 runs at once, and answers in the same start
    as soon as the page has saved a key. And without the test clock's flag the stand-in's switch is refused."""
    base = runner.work / "runs" / "new"
    shutil.rmtree(base, ignore_errors=True)
    (base / "data").mkdir(parents=True)
    d = runner.start(NEW, base / "data", without=(*FAKE_KEYS, "NIMBUSD_PRIORITY"))
    state = d.get("/api/state")
    need(state.get("engine") == 2 and not state.get("engine2Refused"), f"without a key: {state.get('engine2Refused')}")
    status, body = d.call("/api/orch", {"antKey": FAKE_KEYS["ANTHROPIC_API_KEY"]})
    need(status == 200, f"the page's key was not saved: {status} {body}")
    need("Understood" in d.say("Hello"), "no answer after the key was saved")
    need(d.get("/api/state").get("bootId") == state.get("bootId"), "it needed another start")
    d.stop()
    (base / "locked").mkdir()
    quiet = (*FAKE_KEYS, "TELEGRAM_BOT_TOKEN", "NIMBUSD_TEST_CLOCK")  # nothing to send anywhere
    d = runner.start(NEW, base / "locked", without=quiet)
    d.stop()
    said = [line for line in d.log_text().splitlines() if "NIMBUSD_TEST_PROVIDER" in line or "TEST PROVIDER ON" in line]
    need(
        len(said) == 1 and "NIMBUSD_TEST_PROVIDER ignored" in said[0],
        f"the stand-in's switch without the test clock: {said}",
    )
    return "engine 2 without a key, an answer once the page has saved one; the stand-in's switch is refused without the test clock"


# ---- the command ----------------------------------------------------------------------------------------------
def options(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Proves that hosted instances of old releases move to this one, and back.")
    ap.add_argument("--work", type=Path, required=True, help="an empty folder outside the repository")
    ap.add_argument("--runner", choices=("native", "docker", "taken-out"), default="native")
    ap.add_argument(
        "--new", type=Path, default=daemons.REPO / "nimbusd" / "build" / "nimbusd", help="this release, native"
    )
    ap.add_argument(
        "--build", choices=(*daemons.OLD, NEW), help="build this one image into WORK/images, and nothing else"
    )
    ap.add_argument("--images", type=Path, help="a folder of images that --build made")
    ap.add_argument(
        "--drivers", type=Path, default=daemons.REPO.parent / "solide-drivers", help="a clone with its tags"
    )
    ap.add_argument("--json-lib", type=Path, default=daemons.REPO / ".pio" / "libdeps" / "native" / "ArduinoJson")
    ap.add_argument("--only", action="append", help="one data set by name (again for more)")
    ap.add_argument("--turns", type=int, default=300, help="long messages per data set")
    ap.add_argument("--kills", type=int, default=20)
    a = ap.parse_args(argv)
    a.work = a.work.resolve()
    a.work.mkdir(parents=True, exist_ok=True)
    return a


def main(argv: list[str]) -> int:
    a = options(argv)
    if a.build:
        print(daemons.save_image(a.build, a.work))
        return 0
    lives = {name: life for name, life in talk.lives(a.turns).items() if not a.only or name in a.only}
    provider = Provider()
    runner = Runner(a, provider, {stage.version for life in lives.values() for stage in life.stages})
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))  # so that no daemon is left
    results: dict[str, dict[str, str]] = {}

    def prove(name: str, table: dict[str, str], proof: Callable[[], str]) -> None:
        print(f"== {name}", flush=True)
        provider.clear()
        try:
            table["result"] = proof()
        except (Failed, RuntimeError, OSError, LookupError, TypeError, ValueError) as e:
            table["result"] = f"FAILED: {type(e).__name__}: {e}"
            daemons.end_all()
        print(f"  result: {table['result']}", flush=True)
        results[name] = table

    if not a.only or "new instance" in a.only:
        prove("new instance", {}, lambda: new_instance(runner))
    for name, life in lives.items():
        data_set = Proof(name, life, runner, a.kills)
        prove(name, data_set.table, data_set.run)
    failed = sum(t["result"].startswith("FAILED") for t in results.values())
    out = a.work / f"result-{a.runner}.json"
    out.write_text(json.dumps(results, indent=1), encoding="utf-8")
    columns = ("rows before", "rows after", "order equal", "in the first request", "killed", "back", "again", "result")
    print("\n| data set | " + " | ".join(columns) + " |\n" + "|---" * (len(columns) + 1) + "|")
    for name, row in results.items():
        print(f"| {name} | " + " | ".join(row.get(c, "-") for c in columns) + " |")
    print(f"\n{len(results) - failed} of {len(results)} data sets passed ({a.runner}); every answer is in {out}")
    return 1 if failed or not results else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
