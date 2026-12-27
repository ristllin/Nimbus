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


def all_grow(was, now) -> bool:
    """A sentence with figures in it: none is smaller."""
    a, b = (re.findall(r"\d+", str(x)) for x in (was, now))
    return len(a) == len(b) and all(int(x) <= int(y) for x, y in zip(a, b, strict=True))


def some_days_later(was, now) -> bool:
    """The same time of the day, at most eight days on."""
    return isinstance(now, (int, float)) and 0 <= now - was <= 8 * DAY and (now - was) % DAY in (0, 3600, DAY - 3600)


DEFAULTS = (
    "claude-sonnet-4-6",
    "claude-haiku-5-5",
)  # of v4.5.13 and of v5.2.1; no life chooses one, so a choice has to stay
CLASSES = ("haiku", "sonnet", "opus")


def no_worse(was, now) -> bool:
    """A model of the same class or a higher one, and not an older one."""
    a, b = (re.fullmatch(rf"claude-({'|'.join(CLASSES)})-(\d+)-(\d+)", str(m)) for m in (was, now))
    return bool(a and b) and (
        CLASSES.index(b[1]) >= CLASSES.index(a[1]) and (int(b[2]), int(b[3])) >= (int(a[2]), int(a[3]))
    )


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
    Allowed("/api/orch", r"\.providers\.anthropic\.orchModel", "nobody chose a model: the same class or a better one",
            lambda was, now: was in DEFAULTS and no_worse(was, now)),
    Allowed("/api/orch", r"\.providers\.anthropic\.subModel", "nobody chose a model: sub-agents run on a device's own default",
            lambda was, now: was in DEFAULTS and now == "claude-haiku-5-5"),
    Allowed("/api/orch", r"\.(orchTrace|compactKB)", "two defaults of v5.x, which v4.5.13 had no control for", None),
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
    Allowed("/api/models", r"\.generatedAt", "the time of the answer", grows),
    Allowed("/api/errlog/recent", r"", "the errors of this start: every stop forgets them"),
    Allowed("/api/fold/status", r".*", "this release's own summary: the old one is proven by the first request"),
)  # fmt: skip
# And once somebody has used this release: on the way back, and when it starts again.
USED: tuple[Allowed, ...] = (
    Allowed("/api/state", r"\.spend\.spentCents", "what was asked on this release costs, too", grows),
    Allowed("/api/orch", r"\.usage\.ceiling\.spentCents", "the same amount", grows),
    Allowed("/api/mem/vector?limit=200", r".*\.lastRecallHours", "a search found this memory", grows),
)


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
                and not any(re.fullmatch(a.fields, name) and (a.how is None or a.how(value, is_now)) for a in rules)
            ):
                out.append(f"{route} {name}: was {value!r}, is {is_now!r}")
    return out


def holds(answers: dict, route: str, text: str) -> bool:
    return text in json.dumps(answers.get(route), ensure_ascii=False)
