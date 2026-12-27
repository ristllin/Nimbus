"""A made-up person on an old hosted release: some days of messages, files, notes, keys and settings.

Every fact here is invented. What a release cannot do (b6f9802 has no routines, no members, no photos) is left out for
it, so the same life can be lived on each.
"""

from __future__ import annotations

import json
import time
from dataclasses import dataclass

from daemons import Daemon
from provider import MARKER, Provider

OWNER_TG = 555
MEMBER_TG = 777
OLDEST = "My sister Ines keeps the walnut clock in Porto."
SECRET_WORDS = {"key": "sk-move-made-up-openai-2222222222", "bearer": "made-up-connector-token-3333"}


@dataclass
class Stage:
    """One start of one release: how many days ago, how many long messages, and whether the extras are set up."""

    version: str
    days_ago: int
    turns: int
    extras: bool = False


@dataclass
class Life:
    """What one person did, and whether this instance can move."""

    stages: list[Stage]
    moves: bool = True
    # The stage from which on config.env has the line NIMBUSD_TG_CHAT_ID=<the owner's chat>; None: never. b6f9802 has no
    # list of chats: without the line everybody can talk to it, and the move takes no Telegram chat along.
    line_from: int | None = 0


def lives(turns: int) -> dict[str, Life]:
    third = max(turns // 3, 2)
    few = min(third, 12)

    def alone(v: str) -> list[Stage]:
        return [Stage(v, 9, third, True), Stage(v, 6, third), Stage(v, 2, third)]

    both = [
        Stage("b6f9802", 9, third, True),
        Stage("b6f9802", 6, third),
        Stage("v4.5.13", 6, few, True),
        Stage("v4.5.13", 2, third),
    ]
    return {
        "b6f9802": Life(alone("b6f9802")),
        "b6f9802 with the chat line added before the move": Life(alone("b6f9802"), line_from=2),
        "b6f9802 without the chat line": Life(alone("b6f9802")[:2], line_from=None),
        "v4.5.13": Life(alone("v4.5.13")),
        "v5.2.1": Life(alone("v5.2.1")),
        "b6f9802+v4.5.13": Life(both),
        # The portal tells the owner of a v4.5.13 instance to pause and start it, and that starts the pinned v5.2.1.
        "v4.5.13+v5.2.1": Life([*alone("v4.5.13")[:2], Stage("v5.2.1", 2, 2)]),
        "b6f9802+v4.5.13+v5.2.1": Life([*both[:3], Stage("v5.2.1", 1, few, True)], moves=False),
    }


def order(tool: str, **args) -> str:
    return "Please do this: @@" + json.dumps({"name": tool, "input": args}) + "@@"


def long_message(n: int) -> str:
    """About 2.4 kB, no two alike."""
    words = ("kettle", "ladder", "harbour", "violin", "lantern", "meadow", "copper", "biscuit", "anchor", "thimble")
    body = " ".join(
        f"{words[(n * 7 + i * 3) % 10]} {words[(n + i) % 10]} {(n * 131 + i * 17) % 9973}" for i in range(140)
    )
    return f"Entry {n:04d}: {body}."


def telegram(p: Provider, d: Daemon, chat: int, text: str, photo: bool = False) -> None:
    """One Telegram message and its answer."""
    asked, sent = len(p.requests), len(p.sent)
    p.telegram(chat, text, photo)
    wait_for(
        lambda: any(text in json.dumps(r["messages"][-1:], ensure_ascii=False) for r in p.requests[asked:]),
        f"a turn for {text!r}",
    )
    wait_for(lambda: any("Understood" in s["body"].get("text", "") for s in p.sent[sent:]), f"the answer to {text!r}")


def set_up(p: Provider, d: Daemon, version: str) -> None:
    """The settings, notes and files of this life, as far as the release has them."""
    d.say(order("memory_write", content="The owner is allergic to walnuts", permanent=True))
    d.say(order("memory_write", content="The boiler was serviced in May", ttl="months"))
    d.say(order("memory_scratchpad", action="set_active", text="pack the kitchen"))
    d.say(order("memory_scratchpad", action="add", tier="mid", text="ask for moving boxes"))
    d.say(
        order("artifact_save", project="house", name="plan.md", text="# Plan\n\n1. Paint the hall.\n2. Fix the gate.\n")
    )
    d.call("/api/orch", {"openaiKey": SECRET_WORDS["key"]})  # b6f9802's name for the field
    d.call("/api/orch", {"oaiKey": SECRET_WORDS["key"]})  # its name from v4.5.13 on
    if version == "b6f9802":
        return
    d.call("/api/telegram/add", {"id": OWNER_TG, "name": "Pat"})
    d.call("/api/telegram/role", {"id": OWNER_TG, "owner": 1})
    d.call("/api/telegram/add", {"id": MEMBER_TG, "name": "Sam"})
    d.call(
        "/api/connectors",
        {
            "patch": json.dumps(
                {"name": "notes", "url": "https://mcp.example.test/sse", "tok": SECRET_WORDS["bearer"], "on": True}
            )
        },
    )
    if version == "v4.5.13":
        return
    d.say(
        order(
            "skill_save",
            id="tidy",
            md="---\ntitle: Tidy\ndesc: read this before you tidy a shelf\n---\n\nTop to bottom.\n",
        )
    )
    d.say(
        order(
            "loop_create",
            name="plants",
            prompt="Remind me to water the plants",
            schedule={"kind": "daily", "at": "09:00"},
        )
    )
    d.say(order("prefs_edit", action="add", text="Always give prices in euros"))
    d.say(order("openq_edit", action="add", text="which van to rent"))
    d.call("/api/orch", {"spendCeil": 1234})


def live(p: Provider, d: Daemon, stage: Stage, first: int, open_to_all: bool = False) -> None:
    """One start of a release: messages on the page and on Telegram, `first` the number of the first long one.
    `open_to_all`: b6f9802 without a chat's line answers every chat; with it, only that one."""
    if first == 0:
        d.say(OLDEST)
    if stage.extras:
        set_up(p, d, stage.version)
    for n in range(first, first + stage.turns):
        d.say(long_message(n))
    telegram(p, d, OWNER_TG, f"The spare key of day {stage.days_ago} is under the pot.")
    sam = f"Sam here, day {stage.days_ago}: my own locker is 42."
    if stage.version != "b6f9802" or open_to_all:
        telegram(p, d, MEMBER_TG, sam)
    else:
        p.telegram(MEMBER_TG, sam)
        time.sleep(1.5)
        if any("my own locker" in json.dumps(r["messages"][-1:]) for r in p.requests[-3:]):
            raise RuntimeError("b6f9802 with the chat's line answered another chat")
    if stage.version == "v5.2.1":
        telegram(p, d, OWNER_TG, "This is the meter.", photo=True)
        if stage.extras:
            d.call("/api/fold/run", {"chat": "owner"})
            wait_for(lambda: MARKER in read(d, "mem/chatsum.txt"), "the summary")
        if stage.days_ago < 5:
            d.say(order("wakeup_set", minutes=60 * 24 * 6, note="Ask about the lease"))  # still to come today
    d.say(f"Last words of day {stage.days_ago} on {stage.version}.")


def read(d: Daemon, name: str) -> str:
    path = d.data / name
    return path.read_text(encoding="utf-8", errors="replace") if path.exists() else ""


def wait_for(ready, what: str, seconds: float = 60.0) -> None:
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if ready():
            return
        time.sleep(0.1)
    raise RuntimeError(f"waited in vain for {what}")


__all__ = ["Life", "Stage", "lives", "live", "order", "telegram", "wait_for"]
