"""What once went wrong, or nearly did, each as a small life of its own: a cleared conversation, a start that was refused,
a move that was cut, a summary made on the way back, messages that wait at a stop, a wake-up that was due meanwhile, what
waits for the owner's yes, and photos sent on this release and seen after the way back."""

from __future__ import annotations

import json
import re
import shutil
import time
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from datetime import datetime, timedelta
from pathlib import Path
from zoneinfo import ZoneInfo

import answers
import holds
import talk
from daemons import NEW, Daemon
from holds import WEB, need
from provider import CHANGES, MARKER
from talk import MEMBER_TG, OWNER_TG

PAGE, PHONE, MEMBER = WEB, str(OWNER_TG), str(MEMBER_TG)


class Instance:
    """One volume, and what is said to the releases that run on it."""

    def __init__(self, runner, name: str) -> None:
        self.runner, self.p = runner, runner.provider
        self.dir = runner.work / "runs" / name
        shutil.rmtree(self.dir, ignore_errors=True)
        self.data = self.dir / "data"
        self.data.mkdir(parents=True)
        (self.data / "config.env").write_text(f"NIMBUSD_TG_CHAT_ID={OWNER_TG}\n")

    @contextmanager
    def on(self, version: str, days_ago: int = 0) -> Iterator[Daemon]:
        d = self.runner.start(version, self.data, days_ago)
        yield d
        d.stop()

    def tell(self, d: Daemon, chat: str, text: str) -> str:
        """A message in a chat; the request it became, as text."""
        first = len(self.p.requests)
        if chat == PAGE:
            answer = d.say(text)
            need("Understood" in answer, f"no answer to {text!r}: {answer!r}")
        else:
            talk.telegram(self.p, d, int(chat), text)
        asked = [r for r in self.p.requests[first:] if r.get("tools")]
        return json.dumps(asked[0], ensure_ascii=False)

    def clear(self, d: Daemon, chat: str) -> bool:
        """/clear in a chat; False: the release does not let that person."""
        if chat == PAGE:
            d.say("/clear yes")
        else:
            sent = len(self.p.sent)
            self.p.telegram(int(chat), "/clear yes")
            # The word about new abilities comes before the first answer.
            talk.wait_for(
                lambda: any(c == chat and not t.startswith(talk.NEWS) for c, t in talk.told(self.p, sent)),
                "the answer to /clear",
            )
        return any(holds.is_clear(r) for r in holds.history(self.data, (chat,), ("message", "log")))

    def search(self, d: Daemon, chat: str, query: str) -> str:
        """The assistant's search, run in that chat."""
        if chat == PAGE:
            return talk.do(self.p, d, "search", query=query)
        self.p.results.clear()
        sent = len(self.p.sent)
        self.p.telegram(int(chat), talk.order("search", query=query))
        # Its answer too: a late one would look like an answer to the next chat's question.
        talk.wait_for(
            lambda: self.p.results and talk.answered(self.p, sent, int(chat), query), f"a search in chat {chat}"
        )
        return self.p.results[-1]

    def turns(self) -> list[holds.Turn]:
        """The owner's conversation on this release's store."""
        return holds.stored(self.data)


# ---- /clear ---------------------------------------------------------------------------------------------------
SAID = {
    PAGE: ("The surprise party for Ines is on the ninth.", "surprise party Ines"),
    PHONE: ("My doctor used the word sarcoid on Monday.", "doctor word sarcoid"),
    MEMBER: ("My sister marries in Lisbon in October.", "sister marries Lisbon"),
}


def cleared(runner) -> str:
    """A chat that was cleared on an old release stays cleared, in the conversation and in search, and the others lose
    nothing. The owner's page and Telegram chat are one conversation on this release; the member's is another."""
    for path in (("v4.5.13",), ("v5.2.1",), ("v4.5.13", "v5.2.1")):
        for where in SAID:
            one, gone = Instance(runner, f"cleared-{'-'.join(path)}-{where}"), where
            for i, version in enumerate(path):
                with one.on(version, len(path) - i) as d:
                    if i == 0:
                        talk.chats(d)
                        for chat, (text, _) in SAID.items():
                            one.tell(d, chat, text)
                        if not one.clear(d, where):
                            need(where == MEMBER, f"{version} did not clear {where}")
                            gone = "no chat"  # there only the owner may clear
                    for chat in SAID:
                        one.tell(d, chat, f"Fresh words on {version}.")
            with one.on(NEW) as d:
                for chat in SAID:
                    _look(one, d, chat, gone, " then ".join(path))
                if where == PAGE:
                    _clear_here(one, d)
    for version in ("v4.5.13", "v5.2.1"):
        for where in (PAGE, PHONE):
            _clear_here_then_back(runner, version, where)
    return (
        "what was cleared stays away and nothing else does: 3 chats on v4.5.13, on v5.2.1 and on both one after the other; "
        "and cleared on this release, after the way back"
    )


def _clear_here_then_back(runner, version: str, where: str) -> None:
    """A /clear on this release ends the owner's page and Telegram chat, which are one conversation here. The old release
    has to leave out the words of both, its summary and its active task, as after a /clear of its own."""
    one = Instance(runner, f"cleared-here-{version}-{where}")
    with one.on(version, 1) as d:
        talk.chats(d)
        talk.do(one.p, d, "memory_scratchpad", action="set_active", text=talk.NOTES)
        for chat, (text, _) in SAID.items():
            one.tell(d, chat, text)
        if version == "v5.2.1":
            for n in range(20):
                one.tell(d, PAGE, talk.long_message(n))
            talk.summarize(d)
    with one.on(NEW) as d:
        need(one.clear(d, where), f"this release did not clear {where}")
    with one.on(version) as d:
        for chat, (text, _) in SAID.items():
            request = one.tell(d, chat, "What do you know now?")
            what = f"cleared here in {where}, back on {version}, asked in {chat}"
            need((text in request) == (chat == MEMBER), f"{what}: the words are in the request: {text in request}")
            if chat != MEMBER:
                left = [x for x in (MARKER, talk.NOTES) if x in request]
                need(not left, f"{what}: still in the request: {left}")


def _look(one: Instance, d: Daemon, chat: str, where: str, path: str) -> None:
    request = one.tell(d, chat, "What do you know now?")
    for other, (text, query) in SAID.items():
        mine = other != where and (other == chat or MEMBER not in (other, chat))
        what = f"cleared on {path} in {where}: {other}'s words, asked in {chat}"
        need((text in request) == mine, f"{what}: in the request: {text in request}")
        found = one.search(d, chat, query)
        need((text in found) == mine, f"{what}: search says {found!r}")


def _clear_here(one: Instance, d: Daemon) -> None:
    """The same on this release, by the page's button and by the command."""
    for how in ("button", "command"):
        one.tell(d, PAGE, f"The {how} is green.")
        if how == "button":
            talk.post(d, "/api/orch", clearConv=1)
        else:
            one.clear(d, PAGE)
        request = one.tell(d, PAGE, "And now?")
        need(f"The {how} is green." not in request, f"the {how} did not clear the conversation")


# ---- a start that was refused, and one that was cut --------------------------------------------------------------
def refused(runner) -> str:
    """Something is in the way of the move: the instance answers on the earlier engine and says why. When the way is free
    it moves, and has what was said in between, once."""
    one = Instance(runner, "refused")
    with one.on("b6f9802", 1) as d:
        one.tell(d, PAGE, "The tent is in the attic.")
        one.tell(d, PHONE, "It has six poles.")
    day = next((one.data / "mem" / "episodic").glob("[0-9]*.jsonl")).name
    block = one.data / "before-v6.part" / "episodic" / f"{day}.tmp"
    block.mkdir(parents=True)
    (block / "x").write_text("in the way")
    with one.on(NEW) as d:
        state = d.get("/api/state")
        need(state["engine"] == 1 and bool(state.get("engine2Refused")), "the start was not refused")
        why = state["engine2Refused"]
        one.tell(d, PAGE, "The gate code is 9921.")
    shutil.rmtree(one.data / "before-v6.part")
    with one.on(NEW) as d:
        state = d.get("/api/state")
        need(state["engine"] == 2 and not state.get("engine2Refused"), f"still refused: {state.get('engine2Refused')}")
        _in_order(one.tell(d, PAGE, "What is where?"), "the tent is in the attic", "six poles", "gate code is 9921")
    return f"refused ({why}), answered, and moved at the next start"


def _in_order(request: str, *parts: str) -> None:
    low = request.lower()
    places = [low.find(p) for p in parts]
    need(-1 not in places and places == sorted(places), f"{parts} stand at {places} in the request")
    need(all(low.count(p) == 1 for p in parts), f"twice in the request: {[p for p in parts if low.count(p) != 1]}")


def cut(runner) -> str:
    """The first start is killed in the middle of its import, the old release runs again and somebody writes to it: the next
    start has that too, at its place."""
    for version in ("b6f9802", "v4.5.13", "v5.2.1"):
        one = Instance(runner, f"cut-{version}")
        with one.on(version, 1) as d:
            for n in range(45):
                one.tell(d, PAGE, talk.long_message(n))
        shutil.copytree(one.data, one.dir / "made")
        _kill_in_the_import(one)
        with one.on(version) as d:
            one.tell(d, PAGE, "The gate code is 9921.")
        with one.on(NEW) as d:
            request = one.tell(d, PAGE, "What is the gate code?")
        places = [
            request.find(w) for w in ("Entry 0043", "Entry 0044", "The gate code is 9921.", "What is the gate code?")
        ]
        need(-1 not in places and places == sorted(places), f"{version}: the turns stand at {places} in the request")
        said = one.turns()
        with one.on(NEW) as d:
            one.tell(d, PAGE, "And now?")
        need(one.turns()[: len(said)] == said, f"{version}: another start changed the conversation")
        need(sum(t == ("user", "The gate code is 9921.") for t in said) == 1, f"{version}: that turn is not there once")
    return "killed in the import, one turn on the old release, and all of it is there in its order: the three releases"


def summary_on_the_way_back(runner) -> str:
    """The old release runs again, talks, and makes a summary there: at the page's button, or by itself when the
    conversation is long. The next start here has every message of that time, and search finds it."""
    said = ("The gate code is 9921.", "My flight leaves on Friday at noon.")
    for how in ("button", "by itself"):
        one = Instance(runner, f"summary-{how.replace(' ', '-')}")
        with one.on("v5.2.1", 1) as d:
            one.tell(d, PAGE, "The tent is in the attic.")
            for n in range(4):
                one.tell(d, PAGE, talk.long_message(n))
        with one.on(NEW) as d:
            one.tell(d, PAGE, "The new lamp is brass.")
        with one.on("v5.2.1") as d:
            for text in said:
                one.tell(d, PAGE, text)
            talk.summarize(d) if how == "button" else _until_it_summarizes(one, d)
            one.tell(d, PAGE, "What is the gate code?")
        with one.on(NEW) as d:
            request = one.tell(d, PAGE, "And now?")
            for text in ("The new lamp is brass.", *said, "What is the gate code?"):
                need(request.count(text) == 1, f"{how}: {text!r} is {request.count(text)} times in the request")
            found = one.search(d, PAGE, "flight Friday noon")
            need(said[1] in found, f"{how}: search does not find what was said on the way back: {found!r}")
    return "back to v5.2.1, a summary made there by the button and by itself, and forward again: every message is there once"


def _until_it_summarizes(one: Instance, d: Daemon) -> None:
    for n in range(10, 150):  # it did after 72, with 200 kB
        one.tell(d, PAGE, talk.long_message(n))
        if MARKER in talk.read(d, "mem/chatsum.txt"):
            return
    talk.wait_for(lambda: MARKER in talk.read(d, "mem/chatsum.txt"), "v5.2.1's own summary")


def _again_as_made(one: Instance) -> None:
    shutil.rmtree(one.data)
    shutil.copytree(one.dir / "made", one.data)


def _kill_in_the_import(one: Instance) -> None:
    for _ in range(60):
        _again_as_made(one)
        if _killed_in_the_import(one):
            return
    raise holds.Failed("no kill came in the middle of the import")


def _killed_in_the_import(one: Instance) -> bool:
    """`b` says that a batch is open."""
    record, first = one.data / "mem" / "tx" / WEB / "migrated.json", one.data / "mem" / "tx" / WEB / "seg-000001.jsonl"
    d = one.runner.start(NEW, one.data, ready=False)
    end = time.monotonic() + 30
    while time.monotonic() < end and not (first.exists() and first.stat().st_size > 20000):
        pass
    d.kill()
    try:
        return json.loads(record.read_text(encoding="utf-8")).get("b") == 1
    except (OSError, ValueError):
        return False


# ---- a half line ----------------------------------------------------------------------------------------------
def _killed_after(one: Instance) -> tuple[Path, list[bytes]]:
    """Killed in the import: the store's file, and its whole lines (the kill itself can have cut the last one)."""
    _kill_in_the_import(one)
    segment = one.data / "mem" / "tx" / WEB / "seg-000001.jsonl"
    return segment, [line for line in segment.read_bytes().splitlines(keepends=True) if line.endswith(b"\n")]


def _cut_store(kind: str, keep: Callable[[int], int]) -> Callable[[Instance], None]:
    """Killed in the import, in the middle of a line of `kind`; `keep`: how much of its bytes was written."""

    def cut_it(one: Instance) -> None:
        segment, lines = _killed_after(one)
        at = [i for i, line in enumerate(lines) if json.loads(line)["k"] == kind][3]
        segment.write_bytes(b"".join(lines[:at]) + lines[at][: keep(len(lines[at]))])

    return cut_it


def _cut_record(one: Instance) -> None:
    segment, lines = _killed_after(one)
    segment.write_bytes(b"".join(lines))
    record = one.data / "mem" / "tx" / WEB / "migrated.json"
    record.write_bytes(record.read_bytes()[: record.stat().st_size // 2])


def _cut_numbering(one: Instance) -> None:
    """The newest day is numbered, of the one before it half is written."""
    _again_as_made(one)
    shutil.copytree(one.dir / "moved" / "before-v6", one.data / "before-v6")
    days, numbered = one.data / "mem" / "episodic", one.dir / "moved" / "mem" / "episodic"
    before, newest = sorted(p.name for p in days.glob("[0-9]*.jsonl"))[-2:]
    shutil.copy(numbered / newest, days / newest)
    half = (numbered / before).read_bytes()
    (days / f"{before}.tmp").write_bytes(half[: len(half) // 2])


def _cut_day(one: Instance) -> None:
    """The old release itself was killed while it wrote its last answer down."""
    _again_as_made(one)
    newest = max((one.data / "mem" / "episodic").glob("[0-9]*.jsonl"))
    lines = newest.read_bytes().splitlines(keepends=True)
    newest.write_bytes(b"".join(lines[:-1]) + lines[-1][: len(lines[-1]) // 2])


HALVES: dict[str, tuple[Callable[[Instance], None], int, int]] = {  # lines the store has to drop, rows that are lost
    "a person's line": (_cut_store("u", lambda n: n // 2), 1, 0),
    "an answer's line": (_cut_store("a", lambda n: n // 2), 1, 0),
    "a line without its end": (_cut_store("u", lambda n: n - 1), 1, 0),
    "the first byte of a line": (_cut_store("u", lambda n: 1), 1, 0),
    "the import's record": (_cut_record, 0, 0),
    "a day that is being numbered": (_cut_numbering, 0, 0),
    "the old release's last line": (_cut_day, 0, 1),
}


def half(runner) -> str:
    """On Linux a kill can end a write in the middle of a line, where a page of the file is full. The first start is cut
    so at each place it writes to, on purpose: the next one ends in the conversation of a start nobody killed."""
    one = Instance(runner, "half")
    for days_ago in (2, 1):
        with one.on("b6f9802", days_ago) as d:
            for n in range(20):
                one.tell(d, PAGE, talk.long_message(100 * days_ago + n))
    shutil.copytree(one.data, one.dir / "made")
    was = holds.turns(holds.history(one.data, (PAGE,)))
    for what, (cut_it, dropped, lost) in {"nothing": (_again_as_made, 0, 0), **HALVES}.items():
        cut_it(one)
        with one.on(NEW) as d:
            page = holds.settled(d, (PAGE,))
            request = json.loads(one.tell(d, PAGE, "And now?"))
        want = was[: len(was) - lost]
        lines, cut_short = holds.segments(one.data)
        need(cut_short == dropped, f"{what} is cut: {cut_short} half lines in the store, not {dropped}")
        numbers = [i["q"] for i in lines]
        need(numbers == sorted(set(numbers)), f"{what} is cut: a line of the store is there twice, or at another place")
        for where, have in (("store", one.turns()), ("request", holds.told(request)), ("page", page)):
            need(have[: len(want)] == want, f"{what} is cut: the {where}: {holds.first_difference(want, have)}")
        if what == "nothing":
            shutil.copytree(one.data, one.dir / "moved")
    return f"cut in half: {', '.join(HALVES)}; the same {len(was)} turns each time, and without the row that is lost"


# ---- messages that wait -------------------------------------------------------------------------------------------
def waits(runner) -> str:
    """A stop or a kill while one message is answered and three wait: each is answered, once."""
    for how in ("stop", "kill"):
        one = Instance(runner, f"waits-{how}")
        with one.on("v5.2.1", 1) as d:
            one.tell(d, PAGE, "The tent is in the attic.")
            one.tell(d, PHONE, "It has six poles.")
        d = runner.start(NEW, one.data)
        sent = len(one.p.sent)
        one.p.slow = 5.0
        try:
            one.p.telegram(OWNER_TG, "RUNNING message.")
            talk.wait_for(lambda: "RUNNING" in json.dumps(one.p.requests[-1]["messages"][-1]), "the running turn")
            one.p.telegram(OWNER_TG, "WAITING message.")
            one.p.telegram(OWNER_TG, "WAITING picture.", photo=True)
            d.call("/api/chat", {"text": "WAITING on the page."})
            talk.wait_for(lambda: len(list((one.data / "waiting").glob("*.json"))) == 4, "the four on the volume")
            getattr(d, how)()
        finally:
            one.p.slow = 0.0
        texts = ("RUNNING message.", "WAITING message.", "WAITING picture.", "WAITING on the page.")
        with one.on(NEW) as d:
            talk.wait_for(lambda: all(any(t in x for _, x in one.turns()) for t in texts), f"the turns after a {how}")
            talk.wait_for(lambda: not list((one.data / "waiting").glob("*")), "the last answer")
            page = holds.settled(d, (PAGE, PHONE))
        said = one.turns()
        for text in texts:
            at = [i for i, (role, x) in enumerate(said) if role == "user" and text in x]
            need(len(at) == 1 and said[at[0] + 1][0] == "assistant", f"{how}: {text!r} stands at {at} of {len(said)}")
            if "picture" not in text:  # the words of a photo on the page: photos()
                need(sum(text in x for _, x in page) == 1, f"{how}: {text!r} is not on the page once")
        phone = [chat for chat, text in talk.told(one.p, sent) if "Understood" in text]
        need(phone == [PHONE] * 3, f"{how}: the answers on Telegram for three messages of the owner went to {phone}")
        asked = len(one.p.requests)
        with one.on(NEW):
            time.sleep(2)
        need(len(one.p.requests) == asked, f"{how}: something was asked again at the start after that")
    return "one turn cut and three messages waiting, by a stop and by a kill: each answered once, on the page and on Telegram"


def clear_waits(runner) -> str:
    """ "/clear yes" and a question after it wait while a message is answered, and the instance is stopped or killed. Or the
    /clear has run already, and the question is the turn that is cut. What was asked after the /clear is answered, once, and
    without the words from before it."""
    for how, ran in (("stop", False), ("kill", False), ("kill", True)):
        what = f"a {how}{' after the /clear' if ran else ''}"
        one = Instance(runner, f"clear-waits-{how}{'-ran' if ran else ''}")
        d = runner.start(NEW, one.data)
        one.tell(d, PHONE, "The tent is in the attic.")
        one.p.slow = 6.0
        try:
            _say_and_wait(one, "RUNNING message.", "/clear yes", "What is the capital of France?", "And of Spain?")
            if ran:
                talk.wait_for(
                    lambda: "France" in json.dumps(one.p.requests[-1]["messages"][-1]), "the turn after the /clear"
                )
            getattr(d, how)()
        finally:
            one.p.slow = 0.0
        first, sent = len(one.p.requests), len(one.p.sent)
        with one.on(NEW) as d:
            _nothing_waits(one, d)
        asked = [r for r in one.p.requests[first:] if r.get("tools")]
        for text in ("What is the capital of France?", "And of Spain?"):
            mine = [r for r in asked if text in json.dumps(r["messages"][-2:])]
            need(len(mine) == 1, f"{what}: {text!r} was asked {len(mine)} times at the next start")
            need("tent is in the attic" not in json.dumps(mine), f"{what}: {text!r} was asked with what was cleared")
        chats = [chat for chat, text in talk.told(one.p, sent) if "Understood" in text]
        need(chats.count(PHONE) >= 2 and set(chats) == {PHONE}, f"{what}: the answers went to {chats}")
    return (
        "a /clear that waits, and one that has run: the questions after it are answered once, by a stop and by a kill"
    )


def _say_and_wait(one: Instance, running: str, *waiting: str) -> None:
    """One message of the owner that is being answered, and more that wait, each on the volume before the next is sent."""
    one.p.telegram(OWNER_TG, running)
    talk.wait_for(lambda: running in json.dumps(one.p.requests[-1]["messages"][-1]), "the running turn")
    for n, text in enumerate(waiting, 2):
        one.p.telegram(OWNER_TG, text)
        talk.wait_for(lambda n=n: len(list((one.data / "waiting").glob("*.json"))) == n, f"{text!r} on the volume")


def _nothing_waits(one: Instance, d: Daemon) -> None:
    """The start has worked through what was left, and is quiet."""
    talk.wait_for(lambda: not list((one.data / "waiting").glob("*")), "the last of the waiting messages")
    still = 0
    while still < 10:
        still = 0 if d.get("/api/state")["turnInFlight"] else still + 1
        time.sleep(0.2)


def guest_cut(runner) -> str:
    """The turn of a guest is cut by a kill. The next start answers it, in the guest's chat, without waiting for another
    message, and once."""
    one = Instance(runner, "guest-cut")
    d = runner.start(NEW, one.data)
    talk.chats(d)
    talk.telegram(one.p, d, OWNER_TG, "The tent is in the attic.")
    talk.telegram(one.p, d, MEMBER_TG, "My locker is 42.")
    first, sent = len(one.p.requests), len(one.p.sent)
    one.p.slow = 8.0
    try:
        one.p.telegram(MEMBER_TG, "Which locker is mine?")
        talk.wait_for(lambda: len(one.p.requests) > first, "the guest's turn")
        d.kill()
    finally:
        one.p.slow = 0.0
    with one.on(NEW) as d:
        _nothing_waits(one, d)
        talk.wait_for(lambda: talk.answered(one.p, sent, MEMBER_TG, "Which locker is mine?"), "the guest's answer", 30)
        _nothing_waits(one, d)
        talk.telegram(one.p, d, MEMBER_TG, "Thank you.")
    answers = [chat for chat, text in talk.told(one.p, sent) if "Understood" in text]
    need(answers == [MEMBER] * 2, f"two messages of the guest, and the answers went to {answers}")
    return "a guest's turn cut by a kill is answered at the next start, once, in the guest's own chat"


# ---- the clock --------------------------------------------------------------------------------------------------
def due(runner) -> str:
    """A wake-up whose time came while the instance was stopped has its turn after the first start here, once. A routine
    that was due meanwhile waits for its next time."""
    one = Instance(runner, "due")
    hour_ago = datetime.now(ZoneInfo("Europe/London")) - timedelta(hours=1)  # the instance's zone (platform_env)
    with one.on("v5.2.1", 1) as d:
        one.tell(d, PAGE, "The tent is in the attic.")
        talk.do(one.p, d, "wakeup_set", minutes=24 * 60 - 5, note="Ring the plumber")
        daily = json.dumps({"kind": "daily", "at": hour_ago.strftime("%H:%M")})
        talk.post(d, "/api/loops", action="create", name="bins", prompt="Put the bins out", schedule=daily)
    first = len(one.p.requests)

    def turns_of(text: str) -> int:
        return sum(text in json.dumps(r["messages"][-2:]) for r in one.p.requests[first:] if r.get("tools"))

    with one.on(NEW) as d:
        talk.wait_for(lambda: turns_of("Ring the plumber") > 0, "the wake-up's turn")
        _nothing_waits(one, d)
        left = [w["note"] for w in d.get("/api/wakeups")["wakeups"]]
        need(not left, f"the wake-up had its turn, and is still set: {left}")
        late = answers.late_routines(d.get("/api/loops"), time.time())
        need(not late, f"after the start: {late}")
    with one.on(NEW) as d:
        time.sleep(3)
        _nothing_waits(one, d)
    need(turns_of("Ring the plumber") == 1, f"the wake-up had {turns_of('Ring the plumber')} turns")
    need(turns_of("Put the bins out") == 0, "a routine that was due while the instance was stopped ran at the start")
    return (
        "a wake-up that was due while it was stopped has one turn at the first start; a routine waits for its next time"
    )


# ---- photos -------------------------------------------------------------------------------------------------------
def photos(runner) -> str:
    """Photos sent on this release. After the way back their words are on the old release's page and in its next request."""
    for version in ("b6f9802", "v4.5.13", "v5.2.1"):
        one = Instance(runner, f"photos-{version}")
        with one.on(version, 1) as d:
            one.tell(d, PAGE, "The tent is in the attic.")
            one.tell(d, PHONE, "It has six poles.")
        with one.on(NEW) as d:
            _photo(
                one, ""
            )  # first: a request of b6f9802 holds the newest 12 rows of a chat, and a photo takes 4 of them
            _photo(one, "Both sides of the bill.", "")
            _photo(one, "The red valve is open.")
        with one.on(version) as d:
            page = " ".join(x for _, x in holds.settled(d, (PAGE, PHONE)))
            request = one.tell(d, PHONE, "Which pictures did I send?")
        for text in ("The red valve is open.", "Both sides of the bill."):
            need(text in page, f"{version}: its page does not show {text!r}")
            need(text in request, f"{version}: its next request does not hold {text!r}")
        need(page.count("[image ") >= 4, f"{version}: its page names {page.count('[image ')} of four photos")
    return "a photo with words, two in one message and one without words, then back to the three releases"


def _photo(one: Instance, *words: str) -> None:
    """One message with a photo for each of `words`; and its answer."""
    sent, album = len(one.p.sent), f"album{time.time_ns()}" if len(words) > 1 else ""
    for text in words:
        one.p.telegram(OWNER_TG, text, photo=True, album=album)
    talk.wait_for(lambda: talk.answered(one.p, sent, OWNER_TG, "a photo"), "a word on the photo")


# ---- what waits for the owner's yes ------------------------------------------------------------------------------
def asks(runner) -> str:
    """A skill and a routine that waited for the owner on v5.2.1 are answered here by their number. Then a tool of his
    service, called after words of somebody else, waits too; so do a reminder and a file made here. Some days on v5.2.1 and a
    kill later all of it is still there: the routine is approved, and the kept call runs, once, with the service's token."""
    one = Instance(runner, "asks")
    with one.on("v5.2.1", 1) as d:
        talk.chats(d)
        card = {"name": talk.SERVICE, "type": talk.SERVICE, "prov": "anthropic", "kind": "mcp", "en": 1}
        token = talk.SECRET_WORDS["bearer"]
        talk.post(d, "/api/connectors", patch=json.dumps(card | {"url": talk.CONNECTOR, "tok": token}))
        md = "---\ntitle: tidy\ndesc: read this before you tidy\n---\n\nTop to bottom.\n"
        talk.do(one.p, d, "skill_save", id="tidy", md=md)
        daily = {"kind": "daily", "at": "09:00"}
        talk.do(one.p, d, "loop_create", name="plants", prompt="Remind me to water the plants", schedule=daily)
        need(_approved(d) == (False, False), f"v5.2.1: {_approved(d)}")
    d = runner.start(NEW, one.data)
    need(_approved(d) == (False, False), f"the move itself approved something: {_approved(d)}")
    one.tell(d, PHONE, "Good morning.")  # what is new is told with the first message
    _answer(one, _number(_answer(one, "/skill list"), "tidy"))
    need(_approved(d) == (True, False), f"the skill was approved, and the skill and the routine are {_approved(d)}")
    then = (datetime.now(ZoneInfo("Europe/London")) + timedelta(days=2)).strftime("%Y-%m-%d %H:%M")
    talk.do(one.p, d, "schedule", op="create", kind="reminder", when=then, text="Ring the plumber")
    talk.do(one.p, d, "write_file", path="notes/offer.txt", content="Two sheds, one price.")
    first = len(one.p.sent)
    one.p.telegram(OWNER_TG, talk.order("more", name=CALL, args={"number": 7}), forwarded=True)
    talk.wait_for(lambda: CARD.search(_told(one, first)), "the card of the kept call")
    kept = _number(_told(one, first), "")
    need(not one.p.app_calls, "a call written after somebody else's words ran without a yes")
    d.kill()
    with one.on("v5.2.1") as d:
        need(_approved(d) == (True, False), f"back on v5.2.1 the skill and the routine are {_approved(d)}")
        need("Ring the plumber" in json.dumps(d.get("/api/wakeups")), "the reminder made here is not in v5.2.1's list")
        one.tell(d, PHONE, "Still here?")
    with one.on(NEW) as d:
        _answer(one, _number(_answer(one, "/loops"), "plants"))
        need(
            _approved(d) == (True, True), f"the routine was approved, and the skill and the routine are {_approved(d)}"
        )
        need("Ring the plumber" in json.dumps(d.get("/api/wakeups")), "the reminder is gone")
        words = talk.do(one.p, d, "read_file", path="notes/offer.txt")
        need("Two sheds, one price." in words, f"the file is gone: {words!r}")
        for _ in range(2):
            _answer(one, kept)
            _nothing_waits(one, d)
        calls = one.p.app_calls
        need(calls == [{"name": CHANGES, "arguments": {"number": 7}}], f"the kept call ran so: {calls}")
    return "what waited on v5.2.1 is answered here by its number, and a call, a reminder and a file made here outlast the way back"


CALL = f"mcp.{talk.SERVICE}.{CHANGES}"
CARD = re.compile(r"(?:/ok|approve) (\d+)")  # how a list and a card name the number


def _told(one: Instance, first: int) -> str:
    return "\n".join(text for _, text in talk.told(one.p, first))


def _number(text: str, name: str) -> str:
    """The answer that says yes to what the line with `name` is about."""
    found = [m for line in text.splitlines() if name in line for m in CARD.findall(line)]
    need(bool(found), f"no number for {name!r} in {text!r}")
    return f"/ok {found[0]}"


def _approved(d: Daemon) -> tuple[bool, bool]:
    """Whether the skill and the routine are approved, as the page says it."""
    skill = next(s for s in d.get("/api/skills/list")["skills"] if s["id"] == "tidy")
    routine = next(r for r in d.get("/api/loops") if r["name"] == "plants")
    return not skill.get("pending"), bool(routine["approved"])


def _answer(one: Instance, text: str) -> str:
    """The owner writes a command on Telegram; what comes back."""
    sent = len(one.p.sent)
    one.p.telegram(OWNER_TG, text)
    talk.wait_for(lambda: talk.told(one.p, sent), f"an answer to {text!r}")
    return talk.told(one.p, sent)[0][1]


CASES: dict[str, tuple[Callable[..., str], tuple[str, ...]]] = {  # each with the old releases it needs
    "cleared conversations": (cleared, ("v4.5.13", "v5.2.1")),
    "a refused start": (refused, ("b6f9802",)),
    "a cut import": (cut, ("b6f9802", "v4.5.13", "v5.2.1")),
    "a half line": (half, ("b6f9802",)),
    "a summary made on the way back": (summary_on_the_way_back, ("v5.2.1",)),
    "messages that wait": (waits, ("v5.2.1",)),
    "a /clear that waits": (clear_waits, ()),
    "a guest's message that was cut": (guest_cut, ()),
    "a wake-up that was due": (due, ("v5.2.1",)),
    "what waits for a yes": (asks, ("v5.2.1",)),
    "photos and the way back": (photos, ("b6f9802", "v4.5.13", "v5.2.1")),
}
