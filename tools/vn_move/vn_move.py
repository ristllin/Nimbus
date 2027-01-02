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
.github/workflows/vn-move.yml does the last two, one machine for each image and for each data set. broken.py proves that
this proof finds what it is there for.

holds.py reads what an instance holds, answers.py compares every answer of the page with a written list of what may
differ, cases.py has the small data sets (a /clear, a refused start, a cut import, a half line, messages
that wait, what waits for a yes, photos).

No network, no key, no real data: every service is provider.py on loopback. Exit code 0: every data set passed.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import signal
import sys
import time
from collections.abc import Callable
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo

import answers
import cases
import daemons
import talk
from daemons import FAKE_KEYS, NEW, TOKEN, ContainerDaemon, Daemon, NativeDaemon, Start, free_port
from holds import (IMPORT_BUDGET, WEB, Failed, answered, day_rows, expected_import, files, first_difference, history, items,
                   list_mark, named_rows, need, not_shown, offset, open_rows, segments, settled, shown, stored, summed_thru,
                   told, turns, wrong_times, zone_minutes, Turn)  # fmt: skip
from provider import APP_TOKEN, CHANGES, CLOSED, MARKER, OLD_APP, PAGE_KEY, READS, Card, Provider, strings

LIMIT_KB = 256 * 1024  # the memory limit of a hosted instance
FIRST_LIMIT = 2000  # cents a month, where a release had no limit
NOTICE = f"New: a ${FIRST_LIMIT / 100:.2f} monthly limit"
NOTICE_SECONDS = 90  # after the first start's work; the bot is reached a moment after it
PLATFORM_ZONE = "Europe/London"  # platform_env


def zone_of(life: talk.Life) -> str:
    """The zone this life ends in: the one chosen on the page (talk.settings), and the platform's where the page had no such
    setting yet (b6f9802)."""
    return PLATFORM_ZONE if all(s.version == "b6f9802" for s in life.stages) else talk.TOWN


def quiet_hours(zone: str, now: datetime | None = None) -> bool:
    """The owner's quiet hours are on there: what the instance says by itself waits on Telegram until they end or somebody
    writes."""
    return not 9 <= (now or datetime.now(ZoneInfo(zone))).astimezone(ZoneInfo(zone)).hour < 22


@dataclass(frozen=True)
class Given:
    """What an instance's environment holds: the providers' keys, and names of the platform that are left out."""

    keys: tuple[str, ...] = tuple(FAKE_KEYS)[:2]
    without: tuple[str, ...] = ()


# ---- starting a release ---------------------------------------------------------------------------------------
class Runner:
    """Starts the old releases and this one, natively or in containers, on made-up keys and the stand-in."""

    def __init__(self, a: argparse.Namespace, provider: Provider, old: set[str]) -> None:
        """`old`: the old releases the chosen data sets need."""
        self.docker, self.provider, self.work = a.runner == "docker", provider, a.work
        self.native = a.runner == "native"
        self.shim = daemons.build_shim(a.work)
        self.programs = {v: self.program(a, v) for v in (NEW, *sorted(old))}
        self.extra: dict[str, str] = {}  # one more switch for every start (broken.py)

    def program(self, a: argparse.Namespace, version: str) -> str:
        """What starts a release: a program, or an image."""
        if self.native and version == NEW:
            return str(a.new)
        if self.native:
            return str(daemons.build_native(version, a.work, a.drivers, a.json_lib))
        image = daemons.load_image(version, a.images) if a.images else daemons.build_image(version, a.work)
        return image if self.docker else str(daemons.take_out(image, version, a.work))

    def start(
        self,
        version: str,
        data: Path,
        days_ago: int = 0,
        ready: bool = True,
        given: Given = Given(),
    ) -> Daemon:
        """The names it is given are the platform's (platform_env), and beside them only the switches of the test itself."""
        port = free_port()
        env = platform_env(port, given.keys)
        if version == NEW:
            env |= {"NIMBUSD_TEST_CLOCK": "1", "NIMBUSD_TEST_PROVIDER": self.provider.base}
            if not self.docker:
                env["NIMBUSD_ENGINE"] = "2"  # as the image sets it; a container proves the image's own setting
        else:
            env["VNMOVE_PROVIDER"] = self.provider.base
        if days_ago:
            env["VNMOVE_SHIFT"] = str(-86400 * days_ago)
        env = {k: v for k, v in (env | self.extra).items() if k not in given.without}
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


def platform_env(port: int, keys: tuple[str, ...]) -> dict[str, str]:
    """Exactly the names the platform gives an instance: its reconciler's list and its secret. NIMBUSD_DATA_DIR comes with
    the volume (daemons.py)."""
    return {
        "NIMBUSD_CONTROL_ADDR": "127.0.0.1", "NIMBUSD_CONTROL_PORT": str(port), "NIMBUSD_DEVICE_NAME": "Nimbus of Pat",
        "TZ": PLATFORM_ZONE, "CONNECT_TOKEN": "move-connect-token", "WEB_TOKEN": TOKEN, "NIMBUSD_WEB_TOKEN": TOKEN,
        "DEVICE_ID": "vn-made-up-1", "TELEGRAM_BOT_TOKEN": "7001:MOVE-MADE-UP", **{k: FAKE_KEYS[k] for k in keys},
    }  # fmt: skip


# ---- the proof of one data set --------------------------------------------------------------------------------
class Proof:
    def __init__(self, name: str, life: talk.Life, runner: Runner, kills: int) -> None:
        self.name, self.life, self.runner, self.p, self.kills = name, life, runner, runner.provider, kills
        self.dir = runner.work / "runs" / name
        shutil.rmtree(self.dir, ignore_errors=True)
        self.dir.mkdir(parents=True)
        self.old = life.stages[-1].version
        self.chose = life.head.slug if life.head.model and any(s.version != "b6f9802" for s in life.stages) else ""
        self.chats = (WEB,) if life.line_from is None else (WEB, str(talk.OWNER_TG))
        self.table: dict[str, str] = {}
        self.peak = 0

    def note(self, column: str, text: str) -> None:
        self.table[column] = text
        print(f"  {column}: {text}", flush=True)

    def copy(self, source: Path, name: str) -> Path:
        shutil.rmtree(self.dir / name, ignore_errors=True)
        shutil.copytree(source, self.dir / name)
        return self.dir / name

    def start(self, version: str, data: Path, days_ago: int = 0, ready: bool = True) -> Daemon:
        return self.runner.start(version, data, days_ago, ready, Given(self.life.head.keys))

    def say(self, d: Daemon, text: str) -> dict:
        """One message on the page; the first request it made."""
        before = len(self.p.requests)
        answer = d.say(text)
        need("Understood" in answer, f"no answer to {text!r}: {answer!r}")
        return model_requests_from(self.p, before)[0]

    def run(self) -> str:
        self.make()
        return self.moves()

    def moves(self) -> str:
        """The data is made: everything from the first start of this release on."""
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
        page = self.live()
        days = len(list((self.data / "mem" / "episodic").glob("[0-9]*.jsonl")))
        need(
            days >= len({s.days_ago for s in self.life.stages}),  # one more when midnight passes meanwhile
            f"the old releases wrote {days} days: their clock did not move",
        )
        self.ran = self.p.last_model()
        self.services_were = [r for r in self.p.requests if r.get("tools")][-1]["connectors"]
        # Each life saves that one on the page or in b6f9802's form.
        self.keys_were = self.p.keys | {"api.openai.com": PAGE_KEY}
        rows = history(self.data, self.chats)
        self.was = turns(rows)
        self.open, self.covered = open_rows(self.data, self.chats)
        self.member_was = turns(history(self.data, (str(talk.MEMBER_TG),)))
        same = page == self.was[-len(page) :]  # beside rows with a number v5.2.1 cannot page through those without one
        need(
            len(page) > 10 and (same or not self.life.moves),
            f"{self.old} shows its rows in another order than the files",
        )
        self.was_files = files(self.data)
        size = sum(p.stat().st_size for p in (self.data / "mem" / "episodic").glob("*.jsonl"))
        self.names = named_rows(self.data)
        self.lines = len(day_rows(self.data, 10**9))
        empty = sum(not r["id"] for r in rows)
        beside = sum(r["sid"] != WEB for r in self.open)
        self.note("made", f"{len(self.was)} rows ({len(page)} shown by {self.old} itself, {'same' if same else 'another'} order), {size // 1024} kB, "
                          f"{empty} rows without a number, {len(self.names)} places name a row, {self.covered} rows in the summary, "
                          f"{beside} Telegram rows beside it, {len(self.answers_were)} answers of the page, list {list_mark(self.was)}")  # fmt: skip
        if self.old == "v4.5.13":
            need(not self.names, f"v4.5.13 names rows by number: {self.names[:5]}")

    def live(self) -> list[Turn]:
        """Every stage of this life, each on its release; what the last one's page shows."""
        settings = self.data / "config.env"
        settings.write_text("")
        n, last = 0, len(self.life.stages) - 1
        made: list[talk.Shown] = []
        page: list[Turn] = []
        line = f"NIMBUSD_TG_CHAT_ID={talk.OWNER_TG}\n"
        for i, stage in enumerate(self.life.stages):
            if i == self.life.line_from:
                settings.write_text(line)
            d = self.start(stage.version, self.data, stage.days_ago)
            open_to_all = stage.version == "b6f9802" and not settings.read_text()
            made += talk.live(self.p, d, stage, n, self.life.head, open_to_all)
            n += stage.turns
            if i == last:
                made += talk.choose(d, self.life.head) if stage.version == "v5.2.1" else []
                page = settled(d, self.chats)
                self.look(d, made)
            d.stop()
        if self.life.line_from == last + 1:  # the operator adds the line while the instance is stopped
            settings.write_text(line)
        return page

    def look(self, d: Daemon, made: list[talk.Shown]) -> None:
        """Every answer of the old release's page. What this life has set up must stand in them, or nothing is proven."""
        if self.old != "b6f9802":  # it has no list of chats
            self.p.telegram(talk.WAITING_TG, "Please let me in.")
            talk.wait_for(lambda: answers.holds({"": d.get("/api/telegram")}, "", str(talk.WAITING_TG)), "the knock")
        self.answers_were = answers.snapshot(d)
        missing = [m for m in made if not answers.holds(self.answers_were, *m)]
        need(not missing, f"{self.old} does not show what was set up: {missing}")
        self.set_up = {text for _, text in made}

    def check_kept(self, d: Daemon, what: str) -> None:
        # The first start answers while it still takes the conversation over and reads the older rows.
        talk.wait_for(lambda: not d.get("/api/state")["turnInFlight"], "the end of the start's work")
        settled(d, self.chats)
        now = answers.snapshot(d)
        late = answers.late_routines(now["/api/loops"] or [], time.time())
        need(not late, f"{what}: {late}")
        used = {"back": answers.BACK, "again": answers.USED, "stays": answers.RESTARTED}.get(what, ())
        lost = answers.differences(self.answers_were, now, (*used, *answers.of_a_life(self.old, self.chose)))
        need(not lost, f"{what}: {len(lost)} answers of the page differ: {'; '.join(lost[:40])}")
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

    def check_turns(self, data: Path, request: dict, asked: str, what: str) -> tuple[int, int]:
        """This release's store holds exactly the turns that have to come along (holds.expected_import), in the old order,
        and so does the request. What lies before them is in the summary the old release had made, or it is only
        searched: the request says so. When the conversation is as long as the model allows, this release makes its own
        summary in a quiet minute (self.condensed: of how many turns); then the line stands in the store, under it."""
        model = ("router " if "/router/" in request["wire"] else "") + request["model"]
        need(model in IMPORT_BUDGET, f"no import budget is written down for {model} (holds.IMPORT_BUDGET)")
        want = expected_import(self.open, IMPORT_BUDGET[model], zone_minutes(self.data))
        was = turns(self.open)
        have = before(stored(data), asked)
        need(
            len(have) == want,
            f"{what}: {len(have)} turns came along; of {len(was)} rows {want} fit in {IMPORT_BUDGET[model]} bytes for {model}",
        )
        self.condensed = len(have) - self.compare(request, asked, was, have, what)
        wrong = wrong_times(request, self.open, offset(self.data))
        need(not wrong, f"{what}: {len(wrong)} turns of the request have another time: {wrong[:3]}")
        self.check_summary(data, request, self.condensed, what)
        left = len(was) - len(have)
        notes = "\n".join(i["x"] for i in items(data) if i["k"] == "h")
        said = not_shown(notes if self.condensed else json.dumps(request))
        need(left == said, f"{what}: {left} older rows, and the {'store' if self.condensed else 'request'} says {said}")
        return len(have), left

    def check_summary(self, data: Path, request: dict, gone: int, what: str) -> None:
        """The `gone` stored turns that are not in the request are exactly those its own summary covers."""
        summed = len(stored(data, thru=summed_thru(request)))
        need(gone == summed, f"{what}: {gone} stored turns are not in the request, and its summary covers {summed}")

    def compare(self, request: dict, asked: str, was: list, have: list, what: str) -> int:
        """The store holds the end of the list `was`, and the request the end of that."""
        need(have == tail(was, have), f"{what}: the stored turns differ: {first_difference(tail(was, have), have)}")
        said = told(request)
        need(said and said[-1] == ("user", asked), f"{what}: the request does not end with the message")
        said = said[:-1]
        need(said == tail(was, said), f"{what}: the request's turns differ: {first_difference(tail(was, said), said)}")
        need(not self.covered or MARKER in json.dumps(request), f"{what}: the summary is not in the request")
        return len(said)

    def begins_with_a_limit(self, d: Daemon, sent: int) -> None:
        """b6f9802 and v4.5.13 had no limit. Here one begins, and the owner is told, once in the web chat and once in the first
        admin's Telegram chat; at night there after the first message. An instance of v5.2.1 has one and hears nothing. Nobody
        else gets a word."""
        self.told_later = False
        if self.old == "v5.2.1":
            return self.only_the_owner(sent, notices=0)
        spend = d.get("/api/state")["spend"]
        need(spend["active"] and spend["limitCents"] == FIRST_LIMIT, f"no limit begins: {spend}")
        self.told_later = self.life.line_from is not None and quiet_hours(zone_of(self.life))
        telegram = self.life.line_from is not None and not self.told_later
        chats = {WEB: self.notices_on_the_page, **({"Telegram": self.notices_sent} if telegram else {})}
        for where, count in chats.items():
            talk.wait_for(
                lambda count=count: count(d, sent) > 0, f"the word about the new limit ({where})", NOTICE_SECONDS
            )
        self.only_the_owner(sent, notices=len(chats) - 1)

    @staticmethod
    def notices_on_the_page(d: Daemon, _sent: int = 0) -> int:
        page = (d.get("/api/mem/episodic?limit=1000") or {}).get("messages", [])
        return sum(NOTICE in m["text"] for m in page if m["session"] == WEB)

    def notices_sent(self, _d: Daemon | None, sent: int) -> int:
        return sum(NOTICE in text for _, text in talk.told(self.p, sent))

    def only_the_owner(self, sent: int, notices: int) -> None:
        """Since `sent`, before anybody wrote: what this release said by itself."""
        told = talk.told(self.p, sent)
        strays = [(chat, text[:60]) for chat, text in told if chat != str(talk.OWNER_TG) or self.life.line_from is None]
        need(not strays, f"it wrote to somebody who is not the owner: {strays}")
        have = self.notices_sent(None, sent)
        need(have == notices, f"the word about the new limit was sent {have} times on Telegram, and not {notices}")

    def forward(self) -> None:
        self.new = self.copy(self.data, "moved")
        first, sent = len(self.p.requests), len(self.p.sent)
        self.heard: list[str] = []  # everything the owner got on Telegram from the first start of this release on
        self.p.keys.clear()
        d = self.start(NEW, self.new)
        self.on_engine2(d)
        found = re.search(r"import ok\S* .*imported=(\d+)", d.log_text())
        need(bool(found) and int(found[1]) > 0, "the import took nothing")
        paid = [len(json.dumps(r)) for r in self.p.requests[first:]]
        need(len(paid) == (1 if self.covered else 0), f"the start itself made {len(paid)} model requests")
        if paid:
            self.note("the start's own request", f"one, for the old summary, {paid[0]} bytes")
        self.check_kept(d, "forward")
        self.begins_with_a_limit(d, sent)
        asked = "What do you know about me?"
        self.p.slow = 0.5  # so that whatever comes before the answer would be read as the answer
        request = self.say(d, asked)
        self.p.slow = 0.0
        if self.told_later:
            talk.wait_for(
                lambda: self.notices_sent(None, sent), "the word about the new limit, once he wrote", NOTICE_SECONDS
            )
        have, self.older = self.check_turns(self.new, request, asked, "forward")
        self.check_uses(d, request)
        page = shown(d, self.chats)
        need(
            page[: len(self.was)] == self.was,
            f"forward: the page's history is not the old list: {first_difference(self.was, page)}",
        )
        self.find_older(d)
        self.member(d)
        self.check_news(d, sent, "forward")
        need(
            self.notices_sent(None, sent) <= 1 and self.notices_on_the_page(d) <= 1, "it told about the new limit twice"
        )
        d.stop()
        self.peak = max(self.peak, d.peak_kb)
        here = f"yes, the newest {have}" + (f", {self.condensed} of them in v6's own summary" if self.condensed else "")
        here += f" and the summary of {self.covered}" if self.covered else ""
        here += f"; search finds the other {self.older}" if self.older else ""
        self.table |= {"rows before": str(len(self.was)), "rows after": str(len(page[: len(self.was)])), "order equal": "yes",
                       "in the first request": here}  # fmt: skip
        self.note("forward", f"engine 2, {found[1]} rows imported; in the first request, to {request['model']}: {here}; "
                             f"all {len(self.was)} on the page, no answer of the page is another, list {list_mark(page[: len(self.was)])}")  # fmt: skip

    def check_uses(self, d: Daemon, request: dict) -> None:
        """What was set up is not only stored: the assistant gets it."""
        # In the system text: the turns name a rule and a question too, where they were given.
        whole = "\n".join(strings(request["system"]))
        for text in (talk.DIRECTIVE, talk.RULE, talk.QUESTION):
            need((text in whole) == (text in self.in_requests()), f"{text!r} in the first request: {text in whole}")
        for name, known in ((talk.APPROVED, talk.APPROVED in self.set_up), (talk.UNAPPROVED, False)):
            need((talk.SKILL.format(name) in whole) == known, f"the skill {name!r} in the first request: {not known}")
        self.check_services(request, "forward")
        self.change_something(d)
        others = {h for h, key in self.p.keys.items() if key != self.keys_were.get(h, key)}
        need(not others, f"asked with another key than before: {sorted(others)}")
        model = self.life.head.model
        if model in self.set_up:
            need(request["model"] == model, f"the chosen model was {model}, {request['model']} answered")
        else:
            need(answers.no_worse(self.ran, request["model"]), f"nobody chose, {self.ran} became {request['model']}")
        if self.life.head.can_remember(self.old):
            found = talk.do(self.p, d, "search", query="walnuts", scope="memories")
            need("allergic to walnuts" in found, f"search does not find a memory: {found!r}")
        notes = talk.do(self.p, d, "read_file", path="export-pre-v2/scratchpad.md")
        need(talk.NOTES in notes, f"the assistant cannot read its old notes: {notes!r}")
        for photo in sorted((self.data / "mem" / "photos").glob("*.bin")):
            first = len(self.p.requests)
            shown = talk.do(self.p, d, "view", id=f"p{photo.stem}")
            asked, *then = self.p.requests[first:]
            seen = not asked["pictures"] and any(r["pictures"] for r in then)
            need(seen, f"the assistant cannot look at an old photo again: {shown!r}")

    def check_services(self, request: dict, what: str) -> None:
        """The person's services go to the provider he gave them to, each with its token. This release reads a server's list
        itself first: the provider gets the tools that only read, and no server whose list cannot be read. (Cumulo's router
        takes none, from the old releases neither.)"""
        direct = talk.CONNECTOR in self.set_up and self.life.head.slug in ("anthropic", "openai")
        wanted = [Card(talk.CONNECTOR, APP_TOKEN, (READS,))] if direct else []
        have = request["connectors"]
        need(have == wanted, f"{what}: the services in the request are {have}, and not {wanted}")

    def change_something(self, d: Daemon) -> None:
        """A tool that changes something is not the provider's any more: the instance runs it, with the person's token. Of a
        server he approved for the instance itself it runs every tool."""
        if talk.CONNECTOR not in self.set_up:
            return
        for server, tool in ((talk.SERVICE, CHANGES), (talk.OWN, CHANGES), (talk.OWN, READS)):
            ran = len(self.p.app_calls)
            said = talk.do(self.p, d, "more", name=f"mcp.{server}.{tool}", args={"number": 7})
            calls = self.p.app_calls[ran:]
            need(
                CLOSED in said and calls == [{"name": tool, "arguments": {"number": 7}}],
                f"{server}.{tool}: {said!r}, {calls}",
            )

    def helper(self, d: Daemon, task: str) -> dict:
        """A helper is started with a task; its first request."""
        first = len(self.p.requests)
        talk.do(self.p, d, "agent_start", name="clerk", task=task)

        def asked(what: str, turn: bool) -> list[dict]:
            """The requests with `what`; a turn's own carry the assistant's tools, a helper's do not."""
            new = [r for r in self.p.requests[first:] if what in json.dumps(r["messages"])]
            return [r for r in new if turn == any(t["name"] == "read_file" for t in r["tools"])]

        talk.wait_for(lambda: asked(task, turn=False), "the helper's request")
        talk.wait_for(lambda: asked("[agent report] clerk", turn=True), "the turn with the helper's report")
        talk.wait_for(lambda: not d.get("/api/state")["turnInFlight"], "the end of that turn")
        return asked(task, turn=False)[0]

    def check_news(self, d: Daemon, sent: int, what: str) -> None:
        """What is new and what it costs is one message: on the page and in the owner's Telegram chat, in the right words for
        his keys, and never again. So is the one about a service whose server cannot be read, and the one about routines that
        could change something in a service and now only read there. None of them is a turn."""
        self.heard += [text for _, text in talk.told(self.p, sent)]
        unread = 1 if OLD_APP in self.set_up else 0
        reads = 1 if self.ruled() and self.life.head.slug in ("anthropic", "openai") else 0
        for first, words, times in (
            (talk.NEWS, self.life.head.news, 1),
            (talk.UNREAD_LINE, ("check the address and the key",), unread),
            (talk.ONLY_READS, ("ask your assistant in the chat",), reads),
        ):
            said(on_the_page(d), first, words, times, f"{what}, page")
            if self.life.line_from is not None:
                said(self.heard, first, words, times, f"{what}, Telegram")
            need(not any(x.startswith(first) for _, x in stored(self.new)), f"{what}: {first!r} was taken for a turn")
        cards = {a["id"]: a for a in d.get("/api/abilities")["abilities"]}
        known = {n: a["state"] != "not_told" and (a["state"] != "ok" or a.get("price") != "") for n, a in cards.items()}
        untold = [n for n in known if not known[n]]
        need(not untold, f"{what}: these have no price, or nobody was told it: {untold}")

    def ruled(self) -> bool:
        """Whether this life has what only v5.2.1 had (talk.set_up_521): a rule, a limit, routines that may use his services."""
        return self.old == "v5.2.1" and "1234" in self.set_up

    def in_requests(self) -> set[str]:
        out = {talk.DIRECTIVE} if talk.DIRECTIVE in self.set_up else set()
        return out | ({talk.RULE, talk.QUESTION} if self.ruled() else set())

    def find_older(self, d: Daemon) -> None:
        """Search finds the very first message, and up to 20 of the long ones that did not come along."""
        ask = {"walnut clock": "walnut clock in Porto"}
        gone = turns(self.open)[: self.older] + self.was[: self.covered]
        entries = [t[:10] for r, t in gone if r == "user" and t.startswith("Entry ")]
        ask |= {f"{e}": e for e in entries[:: max(len(entries) // 20, 1)]}
        for query, text in ask.items():
            found = talk.do(self.p, d, "search", query=query)
            need(text in found, f"search does not find {query!r}: {found!r}")

    def member(self, d: Daemon) -> None:
        """Another person's chat: its own words come along, nobody else's; a stranger gets no turn. b6f9802 had no list
        of chats: whoever wrote to it is a stranger now, and without the line so is the owner."""
        strangers = [talk.WAITING_TG, talk.GONE_TG]
        if self.old == "b6f9802":
            strangers += [talk.MEMBER_TG] + ([talk.OWNER_TG] if self.life.line_from is None else [])
        elif self.member_was:
            first = len(self.p.requests)
            talk.telegram(self.p, d, talk.MEMBER_TG, "Which locker is mine?")
            said = told(model_requests_from(self.p, first)[0])[:-1]
            need(said == self.member_was, f"the member's turns differ: {first_difference(self.member_was, said)}")
        first = len(self.p.requests)
        for chat in strangers:
            self.p.telegram(chat, "Hello, who is this?")
        time.sleep(1.5)
        need(not model_requests_from(self.p, first), "a stranger's message became a turn")

    def killed(self) -> None:
        """The first start on this release, killed at many moments from its first write on; the next start ends in the
        same conversation. `middle`: the kill came after the first write and before the import's record was done."""
        data = self.copy(self.data, "timed")
        d = self.start(NEW, data, ready=False)
        begun_at = watch(lambda: begun(data))
        whole = watch(lambda: finished(data)) - begun_at
        d.kill()
        middle = half_lines = 0
        for i in range(self.kills):
            data = self.copy(self.data, "killed")
            d = self.start(NEW, data, ready=False)
            at = watch(lambda data=data: begun(data)) + whole * i / self.kills
            while time.monotonic() < at:
                pass
            d.kill()
            middle += not finished(data)
            half = len(list((data / "mem" / "episodic").glob("*.tmp"))) + len(list(data.glob("before-v6.part")))
            d = self.start(NEW, data)
            self.on_engine2(d)
            self.check_kept(d, "killed")
            asked = "What do you know about me?"
            request = self.say(d, asked)
            self.check_turns(data, request, asked, f"kill {i} ({half} half files)")
            self.check_services(request, f"kill {i}")
            d.stop()
            left_out = segments(data)[1]
            need(left_out <= 1, f"kill {i}: {left_out} half lines in the store, and one kill cuts one")
            half_lines += left_out
            need(day_rows(data, self.lines) == day_rows(self.new, self.lines), "killed: the numbered rows differ")
            shutil.rmtree(data)
        need(middle > 0 or not self.kills, "no kill came in the middle of the move")
        self.note("killed", f"{self.kills} kills within {whole * 1000:.0f} ms of the first write, {middle} before the import was done, "
                            f"{half_lines} in the middle of a line of the store: the same conversation each time")  # fmt: skip

    def back(self) -> None:
        sent = len(self.p.sent)
        d = self.start(NEW, self.new)
        self.say(d, "The new lamp is brass.")
        talk.telegram(self.p, d, talk.OWNER_TG, "The cellar light is broken.")
        d.stop()
        self.now = stored(self.new)  # it begins where the import began
        d = self.start(self.old, self.new)
        self.check_kept(d, "back")
        page = self.say(d, "What did we say last?")
        have = page["connectors"]
        need(have == self.services_were, f"back: the services in the request are {have}, and were {self.services_were}")
        first = len(self.p.requests)
        talk.telegram(self.p, d, talk.OWNER_TG, "The gate code is 9921.")
        phone = model_requests_from(self.p, first)[0]
        # An old release shows each chat its own turns.
        need(
            "The new lamp is brass." in json.dumps(page),
            "back: the page's request does not hold what was said there on v6",
        )
        need(
            "The cellar light is broken." in json.dumps(phone),
            "back: the Telegram request does not hold what was said there on v6",
        )
        for text, request in (("The new lamp is brass.", page), ("The cellar light is broken.", phone)):
            self.answer_came_back(text, json.dumps(request))
        # A setting saved there: the old release writes the whole file, without what it does not know.
        if self.old != "b6f9802":
            talk.post(d, "/api/config", devTz=talk.TOWN)
        d.stop()
        self.heard += [text for _, text in talk.told(self.p, sent)]
        self.note("back", f"{self.old} starts, its requests hold the v6 turns, no answer of the page is another")

    def answer_came_back(self, text: str, request: str) -> None:
        """v6's own answer to `text` stands in the day files, and in the old release's request right after the message.
        (b6f9802 puts the rows of one hour in no order.)"""
        need(answered(history(self.new, self.chats), text), f"back: v6's answer to {text!r} is not in the day files")
        after = request.partition(text)[2][:120]
        need(self.old == "b6f9802" or "Understood" in after, f"back: after {text!r} the request says {after!r}")

    def again(self) -> None:
        sent = len(self.p.sent)
        d = self.start(NEW, self.new)
        self.on_engine2(d)
        found = re.search(r"import ok\S* .*imported=(\d+)", d.log_text())
        between = [("user", "What did we say last?"), ("assistant", "Understood."), ("user", "The gate code is 9921."),
                   ("assistant", "Understood.")]  # fmt: skip
        asked = "And now?"
        was = turns(self.open)[: self.older] + self.now + between
        self.check_kept(d, "again")
        request = self.say(d, asked)
        have = before(stored(self.new), asked)
        need(
            len(have) == len(self.now) + len(between),
            f"again: {len(have)} turns stored, {len(self.now)} and 4 expected",
        )
        said = self.compare(request, asked, was, have, "again")
        self.check_summary(self.new, request, len(have) - said, "again")
        self.check_services(request, "again")
        self.check_news(d, sent, "again")
        if self.life.head.slug == "openai":  # there a helper's request comes on the assistant's own wire
            self.check_services(self.helper(d, "Find ticket 7."), "a helper")
        self.only_the_owner(sent, notices=0)
        self.spending(d)
        d.stop()
        need(segments(self.new)[1] == 0, "again: a half line in the store, and nobody killed this release")
        self.peak = max(self.peak, d.peak_kb)
        self.note("again", f"engine 2, {found[1] if found else 0} rows imported, {have and len(have)} stored and {said} in the request; "
                           "the limit stops paid requests on the page and on Telegram")  # fmt: skip

    # A data set that does not move: nothing changes, and the person keeps a working Nimbus.
    def stays(self) -> None:
        data = self.copy(self.data, "stays")
        d = self.start(NEW, data)
        state = d.get("/api/state")
        why = state.get("engine2Refused") or ""
        need(state.get("engine") == 1 and bool(why), "it should have been refused")
        self.check_kept(d, "stays")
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
        self.spending(d)
        d.stop()
        self.peak = max(self.peak, d.peak_kb)
        self.note(
            "does not move",
            f"answers on engine 1, its page shows the same {len(page)} turns as {self.old}, "
            f"no file changed, the limit stops paid requests, says: {why}",
        )

    def page_after_restart(self) -> list[tuple[str, str]]:
        """What the old release shows on the same volume. Beside numbered rows it cannot page through rows without a
        number, so this need not be the list of the files: the person must see what they saw before."""
        d = self.start(self.old, self.copy(self.data, "restarted"))
        page = settled(d, self.chats)
        d.stop()
        return page

    def spending(self, d: Daemon) -> None:
        """The limit stops paid requests: at 1 USD more than was spent, with answers that say they read 400,000 tokens."""
        spent = int(d.get("/api/state")["spend"]["spentCents"])
        limit, sent = spent + 100, len(self.p.sent)
        talk.post(d, "/api/orch", spendCeil=limit)
        self.p.tokens = 400000
        step = early = 0
        try:
            for i in range(24):
                talk.wait_for(lambda: not d.get("/api/state")["turnInFlight"], "the end of a turn")
                now = d.get("/api/state")["spend"]
                step, spent = max(step, now["spentCents"] - spent), now["spentCents"]
                if spent >= limit:
                    need(now["frozen"], f"{spent} cents are spent of {limit}, and nothing is stopped")
                    if early:
                        self.note("the limit", f"{early} message(s) paused less than one turn before it was reached")
                    return self.at_the_limit(d, sent)
                early += paused_early(d, f"Counting {i}.", spent + step >= limit)
            raise Failed("the spending limit was never reached")
        finally:
            self.p.tokens = 100

    def at_the_limit(self, d: Daemon, sent: int) -> None:
        """No paid request, and the person is told: engine 2 answers each message on Telegram. The earlier engine sends one
        notice by itself (`sent`: before the limit) and answers nothing after it, as v5.2.1 does."""
        paid, first = len(self.p.requests), sent
        if d.get("/api/state").get("engine") == 2:
            sent = len(self.p.sent)
        try:
            answer = d.say("Is this one paid?")
        except daemons.Refused as e:
            answer = str(e)
        need("Understood" not in answer, "the limit is reached, and the page's message was answered")
        self.p.telegram(talk.OWNER_TG, "And this one?")
        talk.wait_for(lambda: len(self.p.sent) > sent, "a word on Telegram about the limit")
        time.sleep(1)
        strays = {chat for chat, _ in talk.told(self.p, first)} - {str(talk.OWNER_TG)}
        need(not strays, f"the word about the limit went to {sorted(strays)}")
        need(len(self.p.requests) == paid, f"{len(self.p.requests) - paid} paid requests past the limit")


def on_the_page(d: Daemon) -> list[str]:
    """Every text of the web chat."""
    return [m["text"] for m in d.get("/api/mem/episodic?limit=1000")["messages"] if m["session"] == WEB]


def said(texts: list[str], first: str, words: tuple[str, ...], times: int, what: str) -> None:
    """Among `texts` the one that begins with `first` is there `times` times, with all of `words` in it."""
    have = [t for t in texts if t.startswith(first)]
    need(len(have) == times, f"{what}: {first!r} came {len(have)} times and not {times}")
    missing = [w for t in have for w in words if w not in t]
    need(not missing, f"{what}: {missing} is not in {have}")


def paused_early(d: Daemon, text: str, near: bool) -> bool:
    """Says `text` below the limit; True: it was told that paid calls are paused, and the limit is still not reached. Engine 2
    counts a summary it makes inside a turn twice until that turn ends, so that may happen to one message close to the limit
    (`near`); anywhere else it is a fault. A summary by a dear model can also reach the limit inside the turn: then the stop
    is right."""
    try:
        answered = "Understood" in d.say(text)
    except daemons.Refused:
        answered = False
    talk.wait_for(lambda: not d.get("/api/state")["turnInFlight"], "the end of a turn")
    spend = d.get("/api/state")["spend"]
    below = spend["spentCents"] < spend["limitCents"]
    need(answered or near or not below, f"it stopped at a limit nobody had reached: {spend}")
    return not answered and below


def before(list_: list, asked: str) -> list:
    return list_[: next((i for i, t in enumerate(list_) if t == ("user", asked)), len(list_))]


def tail(whole: list, part: list) -> list:
    return whole[len(whole) - len(part) :] if len(part) <= len(whole) else whole


def model_requests_from(p: Provider, before: int) -> list[dict]:
    return [r for r in p.requests[before:] if r.get("tools")]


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


# ---- an instance nobody lived in yet --------------------------------------------------------------------------
NO_KEY = "Your assistant has no AI service yet. Add a Cumulo key under AI on your Nimbus page"
HELLO = "Your assistant is ready. It can:"
FIRST_KEYS = (  # the field of the page, the key, and words of what the person hears then
    ("cumuloKey", "CUMULO_API_KEY", talk.GIFT.news, ("make pictures", "charts, Word and Excel files")),
    ("antKey", "ANTHROPIC_API_KEY", ("search the web with your Anthropic key",), ("search the web", "make PDFs")),
)


def new_instance(runner: Runner) -> str:
    """It starts without any key, as a new hosted instance does: engine 2 runs at once, says what is missing, and answers in
    the same start as soon as the page has saved a key. What that opens is told once, with its prices. A chat that is let in
    is greeted once, and then gets its answers. And without the test clock's flag the stand-in's switch is refused."""
    base = runner.work / "runs" / "new"
    shutil.rmtree(base, ignore_errors=True)
    for key in FIRST_KEYS:
        first_key(runner, base / key[0], *key)
    (base / "locked").mkdir(parents=True)
    quiet = ("TELEGRAM_BOT_TOKEN", "NIMBUSD_TEST_CLOCK")  # nothing to send anywhere
    d = runner.start(NEW, base / "locked", given=Given(keys=(), without=quiet))
    d.stop()
    said = [line for line in d.log_text().splitlines() if "NIMBUSD_TEST_PROVIDER" in line or "TEST PROVIDER ON" in line]
    need(
        len(said) == 1 and "NIMBUSD_TEST_PROVIDER ignored" in said[0],
        f"the stand-in's switch without the test clock: {said}",
    )
    return (
        "engine 2 without a key, an answer once the page has saved one, one greeting and one word about prices; "
        "the stand-in's switch is refused without the test clock"
    )


def first_key(runner: Runner, data: Path, field: str, key: str, news: tuple[str, ...], can: tuple[str, ...]) -> None:
    data.mkdir(parents=True)
    p, sent = runner.provider, len(runner.provider.sent)
    d = runner.start(NEW, data, given=Given(keys=()))
    state = d.get("/api/state")
    need(state.get("engine") == 2 and not state.get("engine2Refused"), f"without a key: {state.get('engine2Refused')}")
    answer = d.say("Hello?")
    need(answer.startswith(NO_KEY), f"without a key it says {answer!r}")
    status, body = d.call("/api/orch", {field: FAKE_KEYS[key]})
    need(status == 200, f"the page's key was not saved: {status} {body}")
    p.slow = 0.5
    answer = d.say("Hello")
    p.slow = 0.0
    need("Understood" in answer, f"{field} was saved, and it says {answer!r}")
    need(d.get("/api/state").get("bootId") == state.get("bootId"), "it needed another start")
    said(on_the_page(d), talk.NEWS, news, 1, f"{field}, page")
    talk.chats(d)
    talk.telegram(p, d, talk.OWNER_TG, "Hi.")
    # Nobody writes again in the moment the answer comes: until that turn's end he would read that his message waits.
    talk.wait_for(lambda: not d.get("/api/state")["turnInFlight"], "the end of that turn")
    talk.telegram(p, d, talk.OWNER_TG, "And now?")
    heard = [text for chat, text in talk.told(p, sent) if chat == str(talk.OWNER_TG)]
    said(heard, HELLO, can, 1, f"{field}, Telegram")
    said(heard, talk.NEWS, news, 1, f"{field}, Telegram")
    need(heard[0].startswith(HELLO) and "Understood" in heard[-1], f"{field}: the chat got {heard}")
    need(len(heard) == 4, f"{field}: not a greeting, the prices and two answers: {[x[:60] for x in heard]}")
    d.stop()


# ---- the command ----------------------------------------------------------------------------------------------
def options(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Proves that hosted instances of old releases move to this one, and back.")
    ap.add_argument("--work", type=Path, required=True, help="an empty folder outside the repository")
    ap.add_argument("--runner", choices=("native", "docker", "taken-out"), default="native")
    ap.add_argument(
        "--new", type=Path, default=daemons.REPO / "nimbusd" / "build" / "nimbusd", help="this release, native"
    )
    ap.add_argument(
        "--build",
        choices=(*daemons.OLD, NEW, daemons.BROKEN),
        help="build this one image into WORK/images, and nothing else",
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


def prove(name: str, provider: Provider, table: dict[str, str], proof: Callable[[], str]) -> dict[str, str]:
    """`proof` run, and what came out of it in its row of the table."""
    print(f"== {name}", flush=True)
    provider.clear()
    try:
        table["result"] = proof()
    except (Failed, RuntimeError, OSError, LookupError, TypeError, ValueError) as e:
        table["result"] = f"FAILED: {type(e).__name__}: {e}"
        daemons.end_all()
    print(f"  result: {table['result']}", flush=True)
    return table


def data_sets(a: argparse.Namespace) -> list[str]:
    """Every data set, or the chosen ones."""
    names = ["new instance", *talk.lives(a.turns), *cases.CASES]
    unknown = set(a.only or ()) - set(names)
    if unknown:
        raise SystemExit(f"no such data set: {sorted(unknown)}")
    return [n for n in names if not a.only or n in a.only]


def main(argv: list[str]) -> int:
    a = options(argv)
    if a.build:
        print(daemons.save_image(a.build, a.work))
        return 0
    names, lives, provider = data_sets(a), talk.lives(a.turns), Provider()
    old = {stage.version for n in names if n in lives for stage in lives[n].stages}
    old |= {v for n in names if n in cases.CASES for v in cases.CASES[n][1]}
    runner = Runner(a, provider, old)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))  # so that no daemon is left
    results: dict[str, dict[str, str]] = {}
    for name in names:
        if name in lives:
            data_set = Proof(name, lives[name], runner, a.kills)
            results[name] = prove(name, provider, data_set.table, data_set.run)
        else:
            small = cases.CASES[name][0] if name in cases.CASES else new_instance
            results[name] = prove(name, provider, {}, lambda small=small: small(runner))
    return report(a, results)


def report(a: argparse.Namespace, results: dict[str, dict[str, str]]) -> int:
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
