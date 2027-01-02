"""What an instance holds: its conversation on the volume, on the page and in a request, and its files."""

from __future__ import annotations

import hashlib
import json
import math
import re
import time
import urllib.parse
from datetime import datetime, timedelta, timezone, tzinfo
from pathlib import Path
from zoneinfo import ZoneInfo

from daemons import Daemon

WEB = "owner"
# A turn's time mark. Between midnight and the hour a person's day starts, it names the day that still runs.
STAMP = re.compile(r"^\[(\d{4}-\d\d-\d\d \w{3} \d\d:\d\d)(?: \(day \d{4}-\d\d-\d\d until \d\d:\d\d\))?\] ")
SEEN = re.compile(r"\((?:seen in its turn;|attached:|kept;)[^)]*\)")
Turn = tuple[str, str]  # role, words


class Failed(Exception):
    pass


def need(ok: bool, what: str) -> None:
    if not ok:
        raise Failed(what)


def mark(text: str) -> str:
    return hashlib.sha256(text.encode()).hexdigest()[:12]


def list_mark(turns: list[Turn]) -> str:
    """One hash over every (role, text), in order."""
    return mark("\n".join(f"{r}:{mark(t)}" for r, t in turns))


def first_difference(was: list, now: list) -> str:
    for i, (a, b) in enumerate(zip(was, now, strict=False)):
        if a != b:
            return f"at {i}: {a[0]} {a[1][:60]!r} / {b[0]} {b[1][:60]!r}"
    return f"{len(was)} and {len(now)} rows"


# ---- the old release's rows -----------------------------------------------------------------------------------
def history(data: Path, chats: tuple[str, ...], kinds: tuple[str, ...] = ("message", "image")) -> list[dict]:
    """The conversation's rows on the volume, in file order: the order every release reads them in; `number`: the one this
    release's first start gives each."""
    days = sorted((data / "mem" / "episodic").glob("[0-9]*.jsonl"))
    rows = [json.loads(line) for p in days for line in p.read_text(encoding="utf-8").splitlines()]
    for row, number in zip(rows, numbers([r.get("id", "") for r in rows]), strict=True):
        row["number"] = number
    return [r for r in rows if r["sid"] in chats and r["kind"] in kinds]


def numbers(ids: list[str]) -> list[int]:
    """The numbers after a first start of this release (nimbusd/src/move_in.h): up to the first row without one each keeps its
    own; from there on each gets the next, or keeps its own where that is higher."""
    out, last, given = [], 0, False
    for id_ in ids:
        own = int(id_[1:], 16) if id_ else 0
        given = given or not id_
        last = max(last + 1 if given else last, own)
        out.append(last if given else own)
    return out


def answered(rows: list[dict], text: str) -> bool:
    """The day files hold the message, and in the same chat right after it the answer to it."""
    at = next((i for i, r in enumerate(rows) if r["role"] == "user" and r["text"] == text), len(rows))
    then = [r for r in rows[at + 1 :] if r["sid"] == rows[at]["sid"]]
    return bool(then) and then[0]["role"] == "assistant" and "Understood" in then[0]["text"]


def words(text: str) -> str:
    """A photo's row says how it is seen again, and each engine has its own way."""
    return SEEN.sub("(a photo)", text)


def turns(rows: list[dict]) -> list[Turn]:
    return [(r["role"], words(r["text"])) for r in rows]


def is_clear(row: dict) -> bool:
    return "ev:clear" in row.get("tags", "").split(",")


def open_rows(data: Path, chats: tuple[str, ...]) -> tuple[list[dict], int]:
    """The rows the import has to take or to name, and how many the old release's summary holds. A chat's own /clear
    ends what was said in it before. The summary is the page's: only the page's rows up to its last one are in it."""
    rows, out, covered = history(data, chats), [], 0
    cleared = {r["sid"]: i for i, r in enumerate(rows) if is_clear(r)}
    last = summary_end(data)
    for i, r in enumerate(rows):
        if r["role"] not in ("user", "assistant") or i < cleared.get(r["sid"], -1):
            continue
        if last and r["sid"] == WEB and r["id"] <= last:
            covered += 1
        else:
            out.append(r)
    return out, covered


def summary_end(data: Path) -> str:
    """The last row of the page's summary. v5.2.1's record names it beside the time of the summary, the fourth field. The
    number in the fifth is only where its own requests began."""
    fold = data / "mem" / "chatsum.txt"
    records = fold.read_text(encoding="utf-8").split("\x1e") if fold.exists() else []
    fields = next((r.split("\x1f") for r in records if r.startswith(WEB + "\x1f")), [])
    return fields[3].partition(";")[2] if len(fields) > 3 else ""


# The most this release takes along word for word, in bytes of its own store, by the model that answers next: the size at
# which that model's conversation is summarized (nimbus::orch::tx::importBudgetFor). It changes with a model's limits,
# and then these figures have to.
IMPORT_BUDGET = {
    "claude-haiku-5-5": 224000,
    "claude-sonnet-4-5": 254000,
    "claude-sonnet-5-5": 254000,
    "mistral-large-latest": 320000,
    "mistral-large-4-0": 320000,
    "gpt-5.6": 320000,
    "gpt-5.6-luna": 320000,
    "router gpt-5.6": 49152,
}


def line_bytes(row: dict, zone: int = 0) -> int:
    """The size of a row as a line of this release's store, as the import measures it (its numbers count as one digit).
    `zone`: the instance's minutes from UTC, which stand in a person's line."""
    text = json.dumps(row["text"], ensure_ascii=False)
    if row["role"] == "assistant":
        return len(f'{{"k":"a","q":1,"turn":1,"t":1797606000,"x":{text},"fin":true,"z":"00000000"}}\n'.encode())
    number = row["number"]
    named = (f',"tz":{zone}' if zone else "") + (f',"m":{number}' if number else "")
    return len(f'{{"k":"u","q":1,"turn":1,"t":1797606000,"x":{text}{named},"z":"00000000"}}\n'.encode())


PLATFORM_ZONE = "Europe/London"  # what the platform gives an instance (vn_move.platform_env)


def zone(data: Path) -> ZoneInfo:
    """The time zone in an instance's settings, and the platform's where it has none."""
    settings = data / "mem" / "settings.json"
    name = json.loads(settings.read_text(encoding="utf-8")).get("devTz") if settings.exists() else ""
    return ZoneInfo(name or PLATFORM_ZONE)


def zone_minutes(data: Path) -> int:
    """Its minutes from UTC, now."""
    away = datetime.now(zone(data)).utcoffset()
    return int(away.total_seconds() // 60) if away else 0


def offset(data: Path) -> timezone:
    """The same, as a zone without a clock change: this release dates every row by today's distance from UTC, so after a
    change of the clocks the turns before it are an hour off."""
    return timezone(timedelta(minutes=zone_minutes(data)))


def hour(row: dict, where: tzinfo) -> str:
    """The time of a row of the old release as this one says it: the old ones kept the hour."""
    return datetime.fromtimestamp(row["ts"] * 3600, where).strftime("%Y-%m-%d %a %H:%M")


def expected_import(rows: list[dict], budget: int, zone: int = 0) -> int:
    """How many of the newest rows have to come along word for word: all that fit, from a person's message on."""
    size = fit = 0
    for i, row in enumerate(reversed(rows), 1):
        size += line_bytes(row, zone)
        if size > budget:
            break
        if row["role"] == "user" or i == len(rows):
            fit = i
    return fit


# ---- the page and the requests --------------------------------------------------------------------------------
def shown(d: Daemon, chats: tuple[str, ...]) -> list[Turn]:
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


def settled(d: Daemon, chats: tuple[str, ...], seconds: float = 60) -> list[Turn]:
    """The same once the page has stopped growing: a release reads the older rows in the background after a start."""
    end, page, still = time.monotonic() + seconds, shown(d, chats), 0
    while still < 6:
        need(time.monotonic() < end, "the page never stopped growing")
        time.sleep(0.5)
        now = shown(d, chats)
        page, still = now, still + 1 if now == page else 0
    return page


def told(request: dict) -> list[Turn]:
    """The turns one request of this release holds, without its own lines and time marks."""
    return [(role, text) for role, text, _ in dated(request)]


def dated(request: dict) -> list[tuple[str, str, str]]:
    """The same, each with its time ("": it has none)."""
    out = []
    for m in request["messages"]:
        for c in m["content"] if isinstance(m["content"], list) else [{"type": "text", "text": m["content"]}]:
            text = c.get("text", "")
            if c.get("type") == "text" and not text.startswith("[device]"):
                mark_ = STAMP.match(text)
                out.append((m["role"], words(STAMP.sub("", text)), mark_[1] if mark_ else ""))
    return out


def wrong_times(request: dict, rows: list[dict], where: tzinfo) -> list[str]:
    """The messages of a person in the request (its last one is the new one) whose time is not their row's: `rows` are the
    conversation's, and the request holds the end of them."""
    said = dated(request)[:-1]
    pairs = zip(said, rows[len(rows) - len(said) :], strict=True)
    return [f"{text[:40]!r} is dated {at!r} and not {hour(row, where)!r}" for (role, text, at), row in pairs
            if role == "user" and at != hour(row, where)]  # fmt: skip


def segments(data: Path, chat: str = WEB) -> tuple[list[dict], int]:
    """The lines of this release's own store, and how many it drops itself because a kill cut them short. It ends such a
    line with "~" when it goes on (kTornBreak in orch_tx_log.cpp); the last one of a file has no line end yet, and is
    dropped even when only that is missing. No other line may be unreadable."""
    lines, cut = [], 0
    for segment in sorted((data / "mem" / "tx" / chat).glob("seg-*.jsonl")):
        *ended, last = segment.read_bytes().split(b"\n")
        whole = [line for line in ended if not line.endswith(b"~")]
        cut += len(ended) - len(whole) + bool(last)
        for line in whole:
            try:
                lines.append(json.loads(line))
            except ValueError:
                raise Failed(
                    f"{segment.name}: a line that cannot be read, and the store has not marked it: {line[:60]!r}"
                ) from None
    return lines, cut


def items(data: Path, chat: str = WEB) -> list[dict]:
    """The lines of this release's own store that count."""
    return segments(data, chat)[0]


def stored(data: Path, chat: str = WEB, thru: float = math.inf) -> list[Turn]:
    """The turns in this release's own store, up to line `thru` of it."""
    return [
        ("user" if i["k"] == "u" else "assistant", words(i["x"]))
        for i in items(data, chat)
        if i.get("k") in ("u", "a") and i.get("x") and i["q"] <= thru
    ]


def summed_thru(request: dict) -> int:
    """The last line of this release's store that the summary in the request covers (0: there is none)."""
    return max((int(n) for n in re.findall(r"Covers r1 to r(\d+)", json.dumps(request))), default=0)


def not_shown(text: str) -> int:
    """How many older messages `text` says are not shown and are found by search."""
    said = re.search(r"The (\d+) earlier messages? before .{1,60}? (?:is|are) not shown: search finds", text)
    return int(said[1]) if said else 0


# ---- its files ------------------------------------------------------------------------------------------------
def files(data: Path) -> dict[str, str]:
    """Every file the person or the assistant made, the volume's settings and keys, and the services with their tokens, by
    content."""
    names = [data / "config.env", data / "mem" / "connectors.json", *(data / "mem" / "files").rglob("*"), *(data / "mem" / "photos").glob("*"),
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


def day_rows(data: Path, first: int) -> list[str]:
    """The first lines of the day streams, as bytes: what the numbering wrote."""
    out: list[str] = []
    for p in sorted((data / "mem" / "episodic").glob("[0-9]*.jsonl")):
        out += p.read_text(encoding="utf-8").splitlines()
    return out[:first]
