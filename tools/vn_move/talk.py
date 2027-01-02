"""A made-up person on an old hosted release: some days of messages, files, notes, keys and settings.

Every fact here is invented. What a release cannot do (b6f9802 has no routines, no members, no photos) is left out for
it, so the same life can be lived on each.
"""

from __future__ import annotations

import json
import time
from dataclasses import dataclass, replace
from datetime import datetime
from zoneinfo import ZoneInfo

from daemons import Daemon
from provider import APP, APP_TOKEN, MARKER, OLD_APP, OWN_APP, PAGE_KEY, Provider

OWNER_TG = 555
MEMBER_TG = 777
OLDEST = "My sister Ines keeps the walnut clock in Porto."
SECRET_WORDS = {"key": PAGE_KEY, "bearer": APP_TOKEN}
# Two services of the person, each with the token: one whose tool server this instance can read, and one of the older kind,
# which only the provider could.
SERVICE, UNREAD = "github", "wiki"
OWN = "garage"  # a server he approved for the instance itself; the old releases kept it and could not use it
CONNECTOR = APP
TOWN = "Europe/Paris"  # chosen on the page


@dataclass
class Stage:
    """One start of one release: how many days ago, how many long messages, and whether the extras are set up."""

    version: str
    days_ago: int
    turns: int
    extras: bool = False


@dataclass(frozen=True)
class Head:
    """Who answers: the providers' keys the platform gives the instance, and what the person chose on the page (b6f9802 has
    no page for it): the order of providers, the first one's name, a model for the answers and one for the rest, or none."""

    keys: tuple[str, ...]
    order: str
    slug: str
    model: str
    sub: str
    news: tuple[
        str, ...
    ] = ()  # words of this release's message about new abilities and prices: what opens, and who is paid
    page_key: bool = True  # an OpenAI key that the person saved himself

    def can_remember(self, version: str) -> bool:
        """Before v5.x a memory needed Mistral's embeddings, with its own key or over Cumulo."""
        return version == "v5.2.1" or bool({"MISTRAL_API_KEY", "CUMULO_API_KEY"} & {*self.keys})


NEWS = "Your assistant can now "
UNREAD_LINE = (
    f"Your assistant can't use {UNREAD} right now, because this Virtual Nimbus could not read the list of its tools: "
)
ONLY_READS = f"Your routines can now only read with {SERVICE}, not change anything there: "
_PICTURES, _WITH_OPENAI = "make pictures", "with your OpenAI key"
_BY_OPENAI = ("search the web", _PICTURES, "listen to voice notes", _WITH_OPENAI, "A search costs about $")
_RUNS = ("run code in a sandbox", "A run costs about 5 credits with your Cumulo key.")
CLAUDE = Head(
    ("ANTHROPIC_API_KEY", "MISTRAL_API_KEY"), "anthropic,mistral", "anthropic", "claude-sonnet-4-5", "claude-haiku-4-5",
    (f"{_PICTURES} {_WITH_OPENAI}", "listen to voice notes", "with your Mistral key", "A picture costs about $"),
)  # fmt: skip
OPENAI = Head(
    ("OPENAI_API_KEY",), "openai", "openai", "gpt-5.6-luna", "gpt-5.6", _BY_OPENAI
)  # the second is what v5.2.1 runs by itself
NO_CHOICE = replace(CLAUDE, model="", sub="")
# Mistral searches, as it did on the old release: that is not news, as with Claude's keys.
NO_CHOICE_OPENAI = Head(("OPENAI_API_KEY", "MISTRAL_API_KEY"), "openai,mistral", "openai", "", "", CLAUDE.news)
CUMULO = Head(("CUMULO_API_KEY",), "cumulo", "cumulo", "gpt-5.6", "gpt-5.6-luna", _BY_OPENAI + _RUNS)
# A Virtual Nimbus that was given away: Cumulo's key is the only one.
GIFT = replace(CUMULO, page_key=False, news=(
    "search the web", _PICTURES, "listen to voice notes", "answer with voice notes", "with your Cumulo key",
    "A search costs about 2 credits", *_RUNS))  # fmt: skip


@dataclass
class Life:
    """What one person did, and whether this instance can move."""

    stages: list[Stage]
    moves: bool = True
    # The stage from which on config.env has the line NIMBUSD_TG_CHAT_ID=<the owner's chat>; None: never. b6f9802 has no
    # list of chats: without the line everybody can talk to it, and the move takes no Telegram chat along. The number after
    # the last stage: the operator adds the line while the instance is stopped, before this release starts.
    line_from: int | None = 0
    head: Head = CLAUDE


def lives(turns: int, today: int = 0) -> dict[str, Life]:
    """`today`: the day of the month, 0 for the real one."""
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
    out = {
        "b6f9802": Life(alone("b6f9802")),
        "b6f9802 with the chat line added before the move": Life(alone("b6f9802"), line_from=2),
        "b6f9802 with the chat line added after its stop": Life(alone("b6f9802")[:2], line_from=2),
        "b6f9802 without the chat line": Life(alone("b6f9802")[:2], line_from=None),
        "v4.5.13": Life(alone("v4.5.13")),
        "v5.2.1": Life(alone("v5.2.1")),
        "v4.5.13 with a Cumulo key": Life(alone("v4.5.13")[:2], head=CUMULO),
        "v5.2.1 with a Cumulo key": Life(alone("v5.2.1")[:2], head=GIFT),
        "v5.2.1 with an OpenAI key": Life(alone("v5.2.1")[:2], head=OPENAI),
        "b6f9802 with an OpenAI key": Life(alone("b6f9802")[:2], head=OPENAI),  # nobody could choose a model there
        "v4.5.13 with an OpenAI key and no choice": Life(alone("v4.5.13")[:2], head=NO_CHOICE_OPENAI),
        "b6f9802+v4.5.13": Life(both, head=NO_CHOICE),
        # The portal tells the owner of a v4.5.13 instance to pause and start it, and that starts the pinned v5.2.1.
        "v4.5.13+v5.2.1": Life([*alone("v4.5.13")[:2], Stage("v5.2.1", 2, 2)]),
        "b6f9802+v4.5.13+v5.2.1": Life([*both[:3], Stage("v5.2.1", 1, few, True)], moves=False),
    }
    # What v5.2.1 says it has spent is a month's: a life that ends on it ends in this month, or the move would rightly show 0.
    today = today or datetime.now(ZoneInfo(TOWN)).day
    for end in (life.stages[-1] for life in out.values()):
        if end.version == "v5.2.1":
            end.days_ago = min(end.days_ago, today - 1)
    return out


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
    wait_for(lambda: answered(p, sent, chat, text), f"the answer to {text!r}")


def told(p: Provider, since: int) -> list[tuple[str, str]]:
    """Every text that went to Telegram since then: the chat, and the words. b6f9802 and v4.5.13 send the page's answers to a
    chat they call "owner", which Telegram does not have."""
    out = [
        (str(s["body"].get("chat_id")), s["body"].get("text", ""))
        for s in p.sent[since:]
        if s["method"] == "sendMessage"
    ]
    return [(chat, text) for chat, text in out if chat != "owner"]


def answered(p: Provider, since: int, chat: int, text: str) -> bool:
    """The answer came into the chat that asked, and into no other one."""
    chats = {to for to, words in told(p, since) if "Understood" in words}
    if chats - {str(chat)}:
        raise RuntimeError(f"{text!r} was said in chat {chat}, and the answer went to {sorted(chats)}")
    return bool(chats)


# ---- the calls of a life: each one's answer is looked at -------------------------------------------------------
def post(d: Daemon, path: str, **form) -> dict:
    """One change on the page, which the release has to take."""
    status, body = d.call(path, form)
    try:
        answer = json.loads(body)
    except ValueError:
        answer = {}
    if status != 200 or not isinstance(answer, dict) or not answer.get("ok"):
        raise RuntimeError(f"the release did not take {path} {sorted(form)}: {status} {body[:200]}")
    return answer


def do(p: Provider, d: Daemon, tool: str, seconds: float = 20.0, **args) -> str:
    """One tool of the assistant, which has to run; what it answered. An old release can show a word about the tool's work
    before the turn goes on (a new skill waits for a yes): the result comes a moment after it."""
    p.results.clear()
    said = d.say(order(tool, **args))
    end = time.monotonic() + seconds
    while not p.results and time.monotonic() < end:
        time.sleep(0.05)
    if not p.results:
        raise RuntimeError(
            f"the tool {tool} did not run: {said!r}, asked: {json.dumps(p.requests[-1]['messages'][-2:])[:600]}"
        )
    return p.results[-1]


NOTES, PLAN = "pack the kitchen", "# Plan\n\n1. Paint the hall.\n2. Fix the gate.\n"
DIRECTIVE, RULE, QUESTION = "Speak like a gardener.", "Always give prices in euros", "which van to rent"
SKILL, APPROVED, UNAPPROVED = "read this before you {0}", "tidy", "sweep"
WAITING_TG, GONE_TG = 99, 888  # somebody who waits for the owner's yes, and somebody the owner put out again
Shown = tuple[str, str]  # an answer of the page (answers.ROUTES), and words that have to stand in it


def set_up(p: Provider, d: Daemon, version: str, head: Head) -> list[Shown]:
    """The settings, notes and files of this life, as far as the release has them; and where its page shows them."""
    if version != "b6f9802":
        settings(d, version, head)
    out = memories(p, d) if head.can_remember(version) else []
    do(p, d, "memory_scratchpad", action="set_active", text=NOTES)
    do(p, d, "memory_scratchpad", action="add", tier="mid", text="ask for moving boxes")
    do(p, d, "artifact_save", project="house", name="plan.md", text=PLAN)
    out += [("/api/mem/scratchpad", NOTES), ("/api/mem/scratchpad", "moving boxes")]
    if version == "b6f9802":
        post(d, "/api/orch", openaiKey=SECRET_WORDS["key"])
        return out
    if head.page_key:
        post(d, "/api/orch", oaiKey=SECRET_WORDS["key"])
    chats(d)
    # As the page's own card writes it (saveConnCard): without "en" and "prov" it is switched off, and nobody's.
    for name, url in ((UNREAD, OLD_APP), (SERVICE, CONNECTOR)):  # the one that can be read is not the first one asked
        card = {"name": name, "type": name, "prov": head.slug, "kind": "mcp", "en": 1}
        post(d, "/api/connectors", patch=json.dumps(card | {"url": url, "tok": SECRET_WORDS["bearer"]}))
    own = {"name": OWN, "type": OWN, "prov": "any", "kind": "mcp", "en": 1, "dev": 1, "appr": 1, "url": OWN_APP}
    post(d, "/api/connectors", patch=json.dumps(own | {"tok": SECRET_WORDS["bearer"]}))
    out += [("/api/files/list", "plan.md"), ("/api/telegram", "Pat"), ("/api/telegram", "Sam"), ("/api/tenant", "777"),
            ("/api/tenant", "888"), ("/api/connectors", CONNECTOR), ("/api/connectors", OLD_APP), ("/api/connectors", OWN_APP), ("/api/config", "Attic Nimbus"),
            ("/api/config", TOWN), ("/api/orch", DIRECTIVE), ("/api/orch", head.model or head.slug)]  # fmt: skip
    return out + (set_up_521(p, d) if version == "v5.2.1" else [])


def memories(p: Provider, d: Daemon) -> list[Shown]:
    do(p, d, "memory_write", content="The owner is allergic to walnuts", permanent=True)
    do(p, d, "memory_write", content="The boiler was serviced in May", ttl="months")
    route = "/api/mem/vector?limit=200"
    return [(route, "allergic to walnuts"), (route, "boiler was serviced")]


def settings(d: Daemon, version: str, head: Head) -> None:
    post(d, "/api/config", devName="Attic Nimbus")
    post(d, "/api/config", devTz=TOWN)
    if version == "v5.2.1":
        post(d, "/api/config", day_starts="05:30")
    post(d, "/api/orch", sysPrompt=DIRECTIVE)
    post(d, "/api/orch", provPrio=head.order)
    if head.model:
        post(d, "/api/orch", **{f"orchM_{head.slug}": head.model})
        post(d, "/api/orch", **{f"subM_{head.slug}": head.sub})


def chats(d: Daemon) -> None:
    """The owner's own chat, a member with limits, and one who was put out again."""
    post(d, "/api/telegram/add", id=OWNER_TG, name="Pat")
    post(d, "/api/telegram/role", id=OWNER_TG, owner=1)
    post(d, "/api/telegram/add", id=MEMBER_TG, name="Sam")
    post(d, "/api/tenant", id=MEMBER_TG, role="user", vectors=3, ttl=5)
    post(d, "/api/telegram/add", id=GONE_TG, name="Rex")
    post(d, "/api/tenant", id=GONE_TG, role="unknown")


def set_up_521(p: Provider, d: Daemon) -> list[Shown]:
    """What only v5.2.1 has: skills, routines, wake-ups, rules, open questions and a spending limit. Of the skills and the
    routines one is approved, one waits for the owner, and one routine is paused."""
    skill = "---\ntitle: {0}\ndesc: " + SKILL + "\n---\n\nTop to bottom.\n"
    for name in (APPROVED, UNAPPROVED):
        do(p, d, "skill_save", id=name, md=skill.format(name))
    post(d, "/api/skills/approve", id=APPROVED)
    daily = {"kind": "daily", "at": "09:00"}
    do(p, d, "loop_create", name="plants", prompt="Remind me to water the plants", schedule=daily)
    post(d, "/api/loops", action="create", name="bins", prompt="Put the bins out", schedule=json.dumps(daily))
    weekly = json.dumps({"kind": "weekly", "days": ["mon"], "at": "08:15"})
    tea = post(d, "/api/loops", action="create", name="tea", prompt="Make tea", schedule=weekly)
    post(d, "/api/loops", action="pause", id=tea["id"])
    d.say("/loop grants on")  # his routines may use his services
    do(p, d, "prefs_edit", action="add", text=RULE)
    do(p, d, "openq_edit", action="add", text=QUESTION)
    post(d, "/api/orch", spendCeil=1234)
    p.tokens = 40000  # so that the month's amount is not nothing
    d.say("A question with a price.")
    p.tokens = 100
    return [("/api/skills/list", APPROVED), ("/api/skills/list", UNAPPROVED), ("/api/loops", "water the plants"),
            ("/api/loops", "bins out"), ("/api/loops", "Make tea"), ("/api/state", "1234"), ("/api/config", "05:30")]  # fmt: skip


def choose(d: Daemon, head: Head) -> list[Shown]:
    """The switches of v5.2.1, each away from what it is by itself. The last thing in a life: without its tool loop v5.2.1
    runs no order any more. (On OpenAI's wire a request then has no tool at all, by which the proof knows a turn: there the
    loop stays on.)"""
    post(d, "/api/orch", orchTrace=0)
    post(d, "/api/orch", orchHost=head.slug)
    post(d, "/api/wakeups", action="mode", value="ask")
    out = [
        ("/api/orch", '"orchTrace": false'),
        ("/api/orch", f'"orchHost": "{head.slug}"'),
        ("/api/wakeups", '"approvalMode": "ask"'),
    ]
    if head.slug != "anthropic":
        return out
    post(d, "/api/orch", orchLoop=0)
    return [*out, ("/api/orch", '"orchLoop": false')]


def live(p: Provider, d: Daemon, stage: Stage, first: int, head: Head, open_to_all: bool = False) -> list[Shown]:
    """One start of a release: messages on the page and on Telegram, `first` the number of the first long one.
    `open_to_all`: b6f9802 without a chat's line answers every chat; with it, only that one."""
    made: list[Shown] = []
    if first == 0:
        d.say(OLDEST)
    if stage.extras:
        made = set_up(p, d, stage.version, head)
        telegram(p, d, OWNER_TG, f"The cellar key of day {stage.days_ago} is the blue one.")  # older than the summary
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
            summarize(d)
        if stage.days_ago < 5:
            do(p, d, "wakeup_set", minutes=60 * 24 * 6, note="Ask about the lease")  # still to come today
            made.append(("/api/wakeups", "Ask about the lease"))
    d.say(f"Last words of day {stage.days_ago} on {stage.version}.")
    return made


def summarize(d: Daemon) -> None:
    """The page's button of v5.2.1 for a summary of the conversation so far."""
    d.call("/api/fold/run", {"chat": "owner"})
    wait_for(lambda: MARKER in read(d, "mem/chatsum.txt"), "the summary")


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
