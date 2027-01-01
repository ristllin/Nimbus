"""Every answer the page can ask for, before and after a move, compared field by field.

What may differ is written down here, each with its reason. Anything else that was there and is not the same is a loss.
A field that is new is none. An address of an old release that is in none of the two lists fails test_vn_move.py.
"""

from __future__ import annotations

import json
import re
from collections.abc import Callable
from dataclasses import dataclass

from daemons import Daemon

ROUTES = (
    "/api/state",
    "/api/health",
    "/api/orch",
    "/api/config",
    "/api/connect",
    "/api/telegram",
    "/api/tenant",
    "/api/connectors",
    "/api/connectors/oauth/status",
    "/api/loops",
    "/api/wakeups",
    "/api/skills/list",
    "/api/files/list",
    "/api/mem/vector?limit=200",
    "/api/mem/config",
    "/api/mem/stats",
    "/api/mem/nsusage",
    "/api/mem/scratchpad",
    "/api/mem/embedcfg",
    "/api/themes",
    "/api/voices",
    "/api/usage/history",
    "/api/usage/models",
    "/api/models",
    "/api/errlog/recent",
    "/api/fold/status",
    "/api/fetchq",
)
NOT_ASKED = {
    "/api/chat": "the answers of the page's own messages; the proof speaks through it",
    "/api/message": "the same, by the cloud's connection",
    "/api/replies": "the same, by the cloud's connection",
    "/api/mem/episodic": "the conversation: compared as a list of turns (holds.shown)",
    "/api/tools": "the assistant's tools are this release's own",
    "/api/trace": "a view of the newest turn, kept in memory only",
    "/api/lastturn": "a view of the newest turn, kept in memory only",
    "/api/log": "the log of this start",
    "/api/docs/search": "the release's own help pages",
    "/api/connectors/catalog": "the connectors this release knows, as a text for its assistant",
    "/api/qr": "draws the text it is given",
    "/api/preview": "draws the text it is given",
    "/api/files": "b6f9802's empty stand-in for a list it did not have",
    "/api/files/": "the files themselves: compared by content (holds.files)",
    "/api/files/dl": "the files themselves: compared by content (holds.files)",
    "/api/skills": "the same as /api/skills/list",
    "/api/skills/": "the skills' texts: asked for by name (skill_texts)",
    "/api/connectors/": "a family of addresses, each listed by itself",
    "/api/telegram/": "a family of addresses, each listed by itself",
    "/api/mem/blob": "a hosted instance has none",
    "/api/paas/v4": "an address of a provider",
    "/api/paas/v4/models": "an address of a provider",
} | dict.fromkeys(
    ("/api/fold/run", "/api/connectors/oauth/cancel", "/api/connectors/oauth/start", "/api/files/rm",
     "/api/files/rmproject", "/api/files/upload", "/api/mem/embedverify", "/api/verify", "/api/onboard/complete",
     "/api/onboard/restart", "/api/token/regen", "/api/factory-reset", "/api/ota/apply"),
    "only does something, holds nothing",
) | dict.fromkeys(
    ("/api/audio/beep", "/api/audio/loopback", "/api/audio/mic", "/api/audio/sfx", "/api/battcal", "/api/ble/forget",
     "/api/cloud", "/api/ota/check", "/api/poweroff", "/api/sdformat", "/api/sdprobe", "/api/sdreset", "/api/wifi",
     "/api/wifi/handoff"),
    "a device's own hardware: a hosted instance says that it has none",
)  # fmt: skip


DAY = 86400


def grows(was, now) -> bool:
    return isinstance(now, (int, float)) and now >= was


def time_grows(was, now) -> bool:
    """v5.2.1 writes the time as a number with a point, and the JSON writer gives each second that 128 divides only seven
    figures (1.798823e9): such a one is up to 500 s off."""
    off = sum(500 for t in (was, now) if isinstance(t, (int, float)) and t % 1000 == 0)
    return isinstance(now, (int, float)) and now + off >= was


def all_grow(was, now) -> bool:
    """A sentence with figures in it: none is smaller."""
    a, b = (re.findall(r"\d+", str(x)) for x in (was, now))
    return len(a) == len(b) and all(int(x) <= int(y) for x, y in zip(a, b, strict=True))


def as_many_memories(was, now) -> bool:
    """ "2 memories, 392 messages": the first figure is not smaller."""
    a, b = (re.match(r"(\d+) memor", str(x)) for x in (was, now))
    return bool(a and b) and int(a[1]) <= int(b[1])


def some_days_later(was, now) -> bool:
    """The same time of the day. How many days on: late_routines."""
    return isinstance(now, (int, float)) and now >= was and (now - was) % DAY in (0, 3600, DAY - 3600)


def late_routines(loops: list[dict], clock: float) -> list[str]:
    """The routines whose next time is past, or further away than one period of their own (and the hour of a clock change)."""
    period = {"daily": DAY, "weekly": 7 * DAY}
    out = []
    for r in loops:
        longest = period.get(r["kind"], r.get("everySec", 0)) + 3600
        if r["kind"] != "once" and not clock - 60 <= r["nextRun"] <= clock + longest:
            out.append(f"{r['name']} ({r['kind']}) comes in {(r['nextRun'] - clock) / DAY:.1f} days")
    return out


# What the old releases ran, for the assistant and its sub-agents, while nobody had chosen a model.
UNCHOSEN = {
    "anthropic": ("claude-sonnet-4-6", "claude-haiku-5-5"),  # of v4.5.13 and b6f9802, and of v5.2.1
    "openai": ("gpt-5.5", "gpt-5.6"),
    "mistral": ("mistral-large-latest",),
    "zai": ("glm-5.3",),
    "cumulo": ("gpt-5.6",),
}
# What a device runs without a choice, and with ruling 691 this release too (kRoleDefaults, model_defaults.h).
SMALL = {
    "anthropic": "claude-haiku-5-5",
    "openai": "gpt-6-luna",
    "mistral": "mistral-small-latest",
    "zai": "glm-5.3-flash",
    "cumulo": "gpt-5.6-luna",
}
SIZES = ("luna", "haiku", "flash", "small", "medium", "sonnet", "large", "opus")


def size_and_age(model: str) -> tuple[int, list[int]]:
    """How large a model of its provider is (a name without a size is the provider's large one), and its version."""
    size = next((i for i, s in enumerate(SIZES) if s in model), len(SIZES))
    return size, [int(n) for n in re.findall(r"\d+", model)]


def no_worse(was, now) -> bool:
    """A model of the same size or a larger one, and not an older one ("latest" is of no age)."""
    (a, old), (b, new) = size_and_age(str(was)), size_and_age(str(now))
    return b >= a and new >= old


@dataclass(frozen=True)
class Allowed:
    """One difference that is no loss: where, which fields (the whole name has to match), why, and how far it may go."""

    route: str
    fields: str
    why: str
    how: Callable[[object, object], bool] | None = None


THIS_START = "counted from this start on"
ALLOWED: tuple[Allowed, ...] = (
    Allowed("/api/state", r"\.(fw|build)", "the release itself"),
    Allowed("/api/state", r"\.setupDefaults", "a sentence about the limit, in this release's words"),
    Allowed("/api/state", r"\.clock\.(epoch|local)", "the time of the day", None),
    Allowed("/api/state", r"\.(turnCount|heap|jobs|bootId|uptime)", THIS_START),
    Allowed("/api/health", r"\.components\[Memory\]\.detail", "the rows this start added", all_grow),
    Allowed("/api/orch", r"\.providers\.\w+\.(keyField|choices)", "this release's names of the fields, and the models it offers"),
    Allowed("/api/orch", r"\.providers\.\w+\.verify", "b6f9802 and v4.5.13 did not check a key at the start", lambda was, now: now == 1),
    Allowed("/api/connectors", r"\.known\[.*", "the connectors this release knows, in its words"),
    Allowed("/api/config", r"\.ok", "b6f9802 had no answer to this but 'ok'"),
    Allowed("/api/wakeups", r"\.policy", "b6f9802's empty stand-in: it had no wake-ups"),
    Allowed("/api/orch", r"\.usage\.(sessIn|sessOut|turns|lastIn|lastOut)", THIS_START),
    Allowed("/api/orch", r"\.providers\.\w+\.vts", "when a key was last checked: at each start", grows),
    Allowed("/api/telegram", r"\.pending.*", "who waits for the owner's yes is forgotten at every stop (runbook, step Stop)"),
    Allowed("/api/loops", r".*\.nextRun", "a routine's next time, counted from now", some_days_later),
    Allowed("/api/loops", r".*\.why", "'Waiting for your approval.' is 'Waiting for your OK.' now"),
    Allowed("/api/wakeups", r".*\.inSec", "the seconds until then", lambda was, now: now <= was),
    Allowed("/api/files/list", r"\.(count|bytes|shown|listCount|nextOffset)", "the old notes became files (project export-pre-v2)",
            grows),
    Allowed("/api/usage/history", r"\.today", "the number of the day", grows),
    Allowed("/api/usage/models", r"\.(asOf|provRate\..*)", "this release's list of prices, and its date"),
    Allowed("/api/models", r"\.generatedAt", "the time of the answer", time_grows),
    Allowed("/api/errlog/recent", r"", "the errors of this start: every stop forgets them"),
    Allowed("/api/fold/status", r".*", "this release's own summary: the old one is proven by the first request"),
)  # fmt: skip
EARLY = Allowed(
    "/api/orch", r"\.(orchTrace|compactKB)", "two defaults of v5.x, which v4.5.13 and b6f9802 had no control for"
)


def of_a_life(version: str, chosen: str) -> tuple[Allowed, ...]:
    """What may differ beside ALLOWED on the data of `version`; `chosen`: the provider whose models the person chose ("":
    none). There every model has to stay, also one that was the old release's own."""
    out = [] if version == "v5.2.1" else [EARLY]
    for p, names in UNCHOSEN.items():
        if p != chosen:
            out += [
                Allowed("/api/orch", rf"\.providers\.{p}\.orchModel", "nobody chose a model: the same class or a better one",
                        lambda was, now, names=names: was in names and no_worse(was, now)),
                Allowed("/api/orch", rf"\.providers\.{p}\.subModel", "nobody chose a model: sub-agents run on a device's own default",
                        lambda was, now, p=p: was in UNCHOSEN[p] and now == SMALL[p]),
            ]  # fmt: skip
    return tuple(out)


# And once somebody has used this release: on the way back, and when it starts again.
USED: tuple[Allowed, ...] = (
    Allowed("/api/state", r"\.spend\.spentCents", "what was asked on this release costs, too", grows),
    Allowed("/api/orch", r"\.usage\.ceiling\.spentCents", "the same amount", grows),
    Allowed("/api/mem/vector?limit=200", r".*\.lastRecallHours", "a search found this memory", grows),
)
RESTARTED: tuple[Allowed, ...] = (
    Allowed("/api/health", r"\.components\[Memory\]\.detail", "the older engine counts the messages it has in memory: after a start "
            "the newest part, also for an old release on its own data, and more once somebody pages back", as_many_memories),
)  # fmt: skip
BACK: tuple[Allowed, ...] = (*USED, *RESTARTED)


def snapshot(d: Daemon) -> dict[str, object]:
    """Every answer; None where the release has no such page."""
    out: dict[str, object] = {route: d.get(route) for route in ROUTES}
    for skill in (out["/api/skills/list"] or {}).get("skills", []):
        if skill.get("source") != "builtin":
            route = f"/api/skills/get?id={skill['id']}"
            out[route] = d.get(route)
    return out


def flat(x: object, at: str = "") -> dict[str, object]:
    """One value per field. A row of a list goes by its name, so that another order or a new row moves nothing."""
    if isinstance(x, dict):
        parts = [(f"{at}.{k}", v) for k, v in x.items()]
    elif isinstance(x, list):
        parts = [(f"{at}[{name_of(v, i)}]", v) for i, v in enumerate(x)]
    else:
        return {at: x}
    out: dict[str, object] = {}
    for name, v in parts:
        while name in out:  # two rows of one name: both count
            name += "'"
        inner = flat(v, name)
        out |= inner if inner else {name: v}
    return out


def name_of(row: object, i: int) -> str:
    if isinstance(row, dict):
        for key in ("id", "content", "name", "label"):
            if row.get(key):
                return str(row[key])
    return str(row) if isinstance(row, str) else str(i)


def assistant(orch: dict) -> str:
    """The provider the assistant runs on: the one that was chosen, else the first in the order with a key."""
    keyed = [p for p, v in orch["providers"].items() if v.get("hasKey")]
    wanted = [orch.get("orchHost") or "", *(orch.get("provPrio") or "").split(","), *keyed]
    return next((p for p in wanted if p in keyed), "")


def not_in_use(route: str, before: dict, name: str, value: object) -> bool:
    """What named something that did not run: the model nobody chose of a provider the assistant is not on, and the
    provider of the memories where the old release could keep none with the keys it had."""
    if route == "/api/mem/stats":
        return name.startswith(".embed") and before.get("embedAvailable") is False
    m = re.fullmatch(r"\.providers\.(\w+)\.orchModel", name) if route == "/api/orch" else None
    return bool(m) and m[1] != assistant(before) and value in UNCHOSEN.get(m[1], ())


def differences(was: dict, now: dict, also: tuple[Allowed, ...] = ()) -> list[str]:
    """What was there and is not the same, without the allowed ones. What was empty held nothing that can be lost."""
    out = []
    for route, before in was.items():
        if before is None:
            continue
        rules = [a for a in (*ALLOWED, *also) if a.route == route]
        after = flat(now.get(route))
        for name, value in flat(before).items():
            is_now = after.get(name, "<gone>")
            if (
                value not in (None, "", [], {})
                and is_now != value
                and not not_in_use(route, before, name, value)
                and not any(re.fullmatch(a.fields, name) and (a.how is None or a.how(value, is_now)) for a in rules)
            ):
                out.append(f"{route} {name}: was {value!r}, is {is_now!r}")
    return out


def holds(answers: dict, route: str, text: str) -> bool:
    return text in json.dumps(answers.get(route), ensure_ascii=False)
