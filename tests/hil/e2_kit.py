"""The engine-2 forms of the hardware legs (lane E2-Z67b): the pure parts, host-tested in test_e2_kit_host.py.

Each helper names the engine-2 seam it stands on, so a leg that uses it checks the same behaviour as its engine-1
form through what engine 2 really has (never a guessed route):

- write_file_call / wrote: a file staged as a given chat through engine 2's write_file
  (src/agent/file_tools_device.cpp:43, dispatched by the test route /api/test/astool, src/net/webui.cpp:4278 and its
  engine-2 branch at 4291-4301: agent::memory::handleMcp as principalForRole(chat)). write_file is not held when no
  person's message started the call (only the note tool is: lib/core/src/orch_notes.cpp:523); its result starts
  "wrote " (lib/core/src/orch_file_tools.cpp kWrote).
- head_fake: the canned answer PROVFAULT arms for the head that is configured (the transport's seat,
  lib/harness/include/nimbus/harness/test_answer_transport.h). Engine 2 parses an OpenAI head with the Responses
  codec (lib/harness/src/head_slot.cpp:37, lib/harness/src/providers/plain_wire_openai.cpp parseBody) and an
  Anthropic head with the Messages codec (plain_wire_anthropic.cpp parseBody); engine 1 reads the orch_turn tool.
- held_note_ids: the held notes of one person as the Rules page lists them (GET /api/prefs rows "note-<chat>/p<n>",
  src/agent/tools_plain_skills.cpp:41-58; removed by POST /api/prefs action=remove, 64-86).
- turn_log_calls: the tool calls of engine 2's turn log (GET /api/trace, src/net/web_engine2.cpp:78; one line per
  item, lib/harness/src/plain_surface.cpp itemLine: "q<n> c <name> <args> [<id>]").
- leg_alarm: a leg's own time bound (the leg_bound marker in conftest.py).
- get_past_busy (lane E2-Z72): engine 2's turn log, last turn and summary status answer 503 with Retry-After while the
  turn task prepares them (src/net/web_engine2.cpp serve); a reader asks again as the page does.
- post_past_busy (lane E2-Z67c): the test routes /api/test/astool and /api/fault only TRY the card lock
  (src/net/webui.cpp:4280, admission::sendCardBusy) and answer 503 "busy" while a card step holds it, as the web
  page does (it retries); a leg posts again for a bounded time instead of failing on that answer.
"""

from __future__ import annotations

import contextlib
import json
import re
import signal
import time
from typing import Iterator, List, Optional, Tuple

# ---- file staging (write_file) -----------------------------------------------------------------------------------


def write_file_call(project: str, name: str, content: str, replace: bool = True) -> str:
    """The JSON-RPC body of one write_file call (engine 2's path is project/name)."""
    args = {"path": f"{project}/{name}", "content": content}
    if replace:
        args["if_exists"] = "replace"
    return json.dumps(
        {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "write_file", "arguments": args}}
    )


def tool_result(resp: dict) -> Tuple[bool, str]:
    """(isError, text) of one tools/call answer; a JSON-RPC error is an error with its message."""
    if "error" in resp:
        return True, str((resp.get("error") or {}).get("message", ""))
    res = resp.get("result") or {}
    text = "\n".join(str(c.get("text", "")) for c in res.get("content", []) or [])
    return bool(res.get("isError")), text


def wrote(resp: dict) -> bool:
    """Did write_file store the file?"""
    failed, text = tool_result(resp)
    return not failed and text.startswith("wrote ")


# ---- the head's fake answer (PROVFAULT) ---------------------------------------------------------------------------

HEAD_HOSTS = {"anthropic": "api.anthropic.com", "openai": "api.openai.com"}


def head_fake(engine: str, orch_host: str, input_tokens: int) -> Optional[Tuple[str, str]]:
    """(API host, body) of one terminal answer billed `input_tokens` for the configured head, or None when this kit
    has no fake for that head on that engine (the leg skips and says so)."""
    usage = {"input_tokens": int(input_tokens), "output_tokens": 10}
    host = HEAD_HOSTS.get(orch_host)
    if not host:
        return None
    if engine != "2":
        if orch_host != "anthropic":
            return None
        body = {
            "content": [{"type": "tool_use", "id": "tu_1", "name": "orch_turn", "input": {"reply": "ok"}}],
            "stop_reason": "tool_use",
            "usage": usage,
        }
    elif orch_host == "anthropic":
        body = {
            "type": "message",
            "role": "assistant",
            "content": [{"type": "text", "text": "ok"}],
            "stop_reason": "end_turn",
            "usage": usage,
        }
    else:
        body = {
            "object": "response",
            "status": "completed",
            "output": [{"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "ok"}]}],
            "usage": usage,
        }
    return host, json.dumps(body, separators=(",", ":"))


# ---- held notes on the Rules page ---------------------------------------------------------------------------------


def held_note_ids(prefs: dict, chat: str) -> List[str]:
    """The ids of `chat`'s held notes among the page's rows ("note-<chat>/p<n>", state pending)."""
    lead = f"note-{chat}/"
    rows = prefs.get("items") or prefs.get("rows") or prefs.get("prefs") or []
    return [
        str(r.get("id"))
        for r in rows
        if isinstance(r, dict) and str(r.get("id", "")).startswith(lead) and r.get("state") == "pending"
    ]


# ---- engine 2's turn log ------------------------------------------------------------------------------------------

_CALL_LINE = re.compile(r"^q\d+ c (\S+) ")


def turn_log_calls(text: str, names: Tuple[str, ...]) -> List[str]:
    """The call lines of a turn log whose tool is one of `names` (the registry spelling or the model's), a call made
    through `more` included: engine 2 offers a first set of tools and `more`, which calls any other by name
    (lib/harness/include/nimbus/harness/plain/texts.h kTools; the line reads 'c more {"name":"device_log",...}',
    measured on the classic by lane E2-Z67c)."""
    out = []
    for line in text.splitlines():
        m = _CALL_LINE.match(line)
        if not m:
            continue
        if m.group(1) in names or (m.group(1) == "more" and _more_target(line) in names):
            out.append(line)
    return out


def _more_target(line: str) -> str:
    """The tool a `more` call line names ("" for a listing or a line it cannot read)."""
    start = line.find("{")
    if start < 0:
        return ""
    try:
        args, _ = json.JSONDecoder().raw_decode(line[start:])
    except ValueError:
        return ""
    return str(args.get("name") or "") if isinstance(args, dict) else ""


# ---- a leg's own bound --------------------------------------------------------------------------------------------


class LegBoundExceeded(Exception):
    """The leg ran past its own bound: it fails here, and its fixtures still tear down."""


BUSY_PAUSE_S = 0.5


def post_past_busy(post, url: str, data: dict, timeout: float = 20.0, budget: float = 15.0, timer=None):
    """POST `data` to `url` through `post` (a requests-style session.post); while the answer is 503 (the card lock
    was busy) post again every BUSY_PAUSE_S seconds for up to `budget` seconds. Returns the last response. `timer` is
    (clock, sleep) for the host test; the real ones by default."""
    clock, sleep = timer or (time.monotonic, time.sleep)
    deadline = clock() + budget
    while True:
        r = post(url, data=data, timeout=timeout)
        if r.status_code != 503 or clock() >= deadline:
            return r
        sleep(BUSY_PAUSE_S)


def get_past_busy(get, *args, budget: float = 20.0, timer=None, **kwargs):
    """GET through `get` (requests, the net fixture or bench_driver's), asking again while the device answers 503 with
    Retry-After (lane E2-Z72: engine 2's turn log, last turn and summary status are prepared by the turn task and the
    first request is told to come back). A response with no headers (bench_driver's Reply) is asked again on any 503.
    Returns the last response."""
    clock, sleep = timer or (time.monotonic, time.sleep)
    deadline = clock() + budget
    while True:
        r = get(*args, **kwargs)
        code = getattr(r, "status_code", getattr(r, "code", 0))
        headers = getattr(r, "headers", None)
        wait = headers.get("Retry-After") if headers is not None else "1"
        if code != 503 or not wait or clock() >= deadline:
            return r
        sleep(min(max(float(wait), 0.5), 2.0))


@contextlib.contextmanager
def leg_alarm(seconds: float, what: str) -> Iterator[None]:
    """Raise LegBoundExceeded in the leg after `seconds` (SIGALRM on the main thread; a no-op where there is none)."""
    if seconds <= 0 or not hasattr(signal, "setitimer"):
        yield
        return

    def fire(_signum, _frame):
        raise LegBoundExceeded(f"{what}: past its own bound of {seconds:.0f} s (the leg is cut, its teardown runs)")

    old = signal.signal(signal.SIGALRM, fire)
    signal.setitimer(signal.ITIMER_REAL, seconds)
    try:
        yield
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, old)


# Lane E2-Z77: TXDROP <chat> (test images): one chat's stored engine-2 conversations erased on the card and the flash
# tier; the engine's RAM still describes them, so the board is restarted after.
TXDROP_RE = re.compile(
    r"TXDROP (?P<chat>\S+) card folders=(?P<cfold>\d+) files=(?P<cfiles>\d+) bytes=(?P<cbytes>\d+) failed=(?P<cfail>\d+)"
    r" flash folders=(?P<ffold>\d+) files=(?P<ffiles>\d+) bytes=(?P<fbytes>\d+) failed=(?P<ffail>\d+) restart needed"
)


def parse_txdrop(line: str) -> dict:
    """The TXDROP answer as numbers; raises ValueError on a refusal ("TXDROP ERR ...") or an unknown shape."""
    m = TXDROP_RE.search(line or "")
    if not m:
        raise ValueError(f"TXDROP did not run: {line!r}")
    d = {k: (v if k == "chat" else int(v)) for k, v in m.groupdict().items()}
    d["failed"] = d["cfail"] + d["ffail"]
    return d


def drop_chat(device, chat: str, timeout: float = 120.0) -> dict:
    """Erase `chat`'s stored conversations (TXDROP), then restart the board so its RAM forgets them."""
    line = device.cmd(f"TXDROP {chat}", "TXDROP ", timeout=timeout)
    got = parse_txdrop(line)
    device.reset()
    device.wait_console_ready()
    return got
