"""The stand-in for every service a hosted Nimbus calls: the heads (Anthropic, Mistral, OpenAI and the Cumulo router, each on
its own wire: wires.py), Mistral embeddings and Telegram, on loopback.

A daemon under test sends https://<host><path> to http://127.0.0.1:<port>/<host><path>. Nothing here ever connects
anywhere, and every key it sees is made up. The words "do it @@{"name": ..., "input": {...}}@@" in a message make the
model call that tool, so a test can drive any tool of any release without knowing its prompt.
"""

from __future__ import annotations

import base64
import hashlib
import json
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import wires
from daemons import FAKE_KEYS
from wires import text_of

DIMS = 1024
ANSWER = "Understood."
PAGE_KEY = "sk-move-made-up-openai-2222222222"  # the one a person saves on the page
KEYS = {  # what each service takes; anything else is refused, as the real one does
    "api.anthropic.com": {FAKE_KEYS["ANTHROPIC_API_KEY"]},
    "api.mistral.ai": {FAKE_KEYS["MISTRAL_API_KEY"]},
    "api.openai.com": {FAKE_KEYS["OPENAI_API_KEY"], PAGE_KEY},
    "app.cumulo-nimbus.ai": {FAKE_KEYS["CUMULO_API_KEY"]},
}
# Five sections, as the earlier engine's summary prompt asks for them (engine_fold.cpp foldSectionsNamed).
SUMMARY = (
    "1. Decisions & preferences - the owner decided to keep the blue folder for the lease.\n"
    "2. Pending items & next steps - ask the landlord for the meter reading.\n"
    "3. Facts worth remembering long-term - the summary marker is quartz-lantern.\n"
    "4. Owner intent & active threads - moving house in spring.\n"
    "5. Device & task state - nothing was changed.\n"
) + "The owner talked about many small things that week and wants them kept. " * 14
MARKER = "quartz-lantern"
PNG = bytes.fromhex(  # one pixel
    "89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de"
    "0000000c4944415478da63504858000001c401215ca259510000000049454e44ae426082"
)

PICTURE = base64.b64encode(PNG).decode()  # its length is a multiple of three, so it begins every file of picture()


def picture(file_id: str) -> bytes:
    """No two photos are the same file."""
    return PNG + file_id.encode()


def words_vector(text: str, dims: int = DIMS) -> list[float]:
    """The same text gives the same vector, and texts that share words lie close together."""
    v = [0.0] * dims
    for w in "".join(c.lower() if c.isalnum() else " " for c in text).split():
        h = hashlib.sha256(w.encode()).digest()
        for i in range(0, 16, 2):
            v[int.from_bytes(h[i : i + 2], "big") % dims] += 1.0
    norm = sum(x * x for x in v) ** 0.5 or 1.0
    return [round(x / norm, 6) for x in v]


def strings(j) -> list[str]:
    """Every string of a request, wherever its wire puts it."""
    if isinstance(j, str):
        return [j]
    inside = j.values() if isinstance(j, dict) else j if isinstance(j, list) else []
    return [s for x in inside for s in strings(x)]


def new_results(messages: list) -> list[str]:
    """What the tools answered since the last answer: OpenAI's wire puts a picture's message after its result."""
    since = [i for i, m in enumerate(messages) if m.get("role") == "assistant"]
    parts = [
        c for m in messages[since[-1] + 1 if since else 0 :] for c in m.get("content") or [] if isinstance(c, dict)
    ]
    return [text_of(c.get("content")) for c in parts if c.get("type") == "tool_result"]


def key_of(headers) -> str:
    """The key a request carries, whichever header its service wants it in."""
    return headers.get("x-api-key") or (headers.get("Authorization") or "").removeprefix("Bearer ")


def connectors(raw: dict) -> list[str]:
    """The addresses of the connectors a model request hands on: Anthropic's own list, OpenAI's tools of the kind mcp."""
    cards = [*(raw.get("mcp_servers") or []), *(t for t in raw.get("tools") or [] if t.get("type") == "mcp")]
    return [str(c.get("url") or c.get("server_url")) for c in cards]


SUMMARIZES = "compacting a long-running conversation"


def words_for(request: str) -> str:
    """The words that answer a request, by what it asks for."""
    if SUMMARIZES in request:
        return SUMMARY
    if "You keep a conversation's running summary" in request:  # engine 2's own summary: a fact it was shown
        return f"+F The summary marker is {MARKER}." if MARKER in request else "="
    return '{"claims_unbacked_action": false}' if "claims_unbacked_action" in request else ANSWER


def tool_order(messages: list) -> dict | None:
    """The tool call the newest message orders, None when it orders none."""
    text = text_of(messages[-1].get("content")) if messages else ""
    end = text.rfind("@@")
    start = text.rfind("@@", 0, max(end, 0))
    if start < 0:
        return None
    try:
        return json.loads(text[start + 2 : end])
    except ValueError:
        return None


class Provider:
    """One server; `requests` holds every model request, `sent` every Telegram call, `results` every tool result, `keys`
    the last key each service was asked with."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.clear()
        self.count = 0
        self.tokens = 100  # what each answer says it read
        self.slow = 0.0  # seconds a turn's answer takes
        provider = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args) -> None:
                pass

            def do_GET(self) -> None:
                provider.answer(self, b"")

            def do_POST(self) -> None:
                provider.answer(self, self.rfile.read(int(self.headers.get("Content-Length") or 0)))

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        self.server.handle_error = lambda *args: None  # a killed daemon's open connection
        self.base = f"http://127.0.0.1:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()

    def last_model(self) -> str:
        """What the assistant's newest request asked for."""
        return [r for r in self.requests if r.get("tools")][-1]["model"]

    def clear(self) -> None:
        """For the next data set: nothing said, nothing asked."""
        with self.lock:
            self.updates: list[dict] = []
            self.requests: list[dict] = []
            self.sent: list[dict] = []
            self.results: list[str] = []
            self.unknown: set[str] = set()
            self.keys: dict[str, str] = {}

    # ---- Telegram's side of the person ----
    def telegram(self, chat: int, text: str, photo: bool = False, album: str = "") -> int:
        """One message; `album`: the photos that share this name are one."""
        self.count += 1  # never twice, over every data set
        n = 1000 + self.count
        who = {"id": chat, "first_name": f"P{chat}"}
        msg = {
            "message_id": n,
            "date": int(time.time()),
            "chat": dict(who, type="private"),
            "from": dict(who, is_bot=False),
        }
        if photo:
            msg |= ({"caption": text} if text else {}) | ({"media_group_id": album} if album else {})
            msg["photo"] = [
                {
                    "file_id": f"photo{n}",
                    "file_unique_id": f"u{n}",
                    "width": 1,
                    "height": 1,
                    "file_size": len(picture(f"photo{n}")),
                }
            ]
        else:
            msg["text"] = text
        with self.lock:
            self.updates.append({"update_id": n, "message": msg})
        return n

    # ---- the wire ----
    def answer(self, h: BaseHTTPRequestHandler, body: bytes) -> None:
        path = h.path
        try:
            j = json.loads(body or b"{}")
        except ValueError:
            j = {}
        if "/file/bot" in path:
            return self._send(h, picture(path.rsplit("/", 1)[-1]), kind="image/png")
        if path.startswith("/api.telegram.org"):
            return self._json(h, self._telegram(path, j))
        if not self._known(path.split("/")[1], key_of(h.headers)):
            return self._json(h, {"error": {"type": "authentication_error", "message": "invalid key"}}, 401)
        if path.endswith("/embeddings"):
            return self._json(h, self._embeddings(j))
        if wires.kind_of(path):
            return self._json(h, self._model(path, j))
        if "/models" in path:
            return self._json(h, {"data": [], "has_more": False})
        with self.lock:
            self.unknown.add(path.split("?")[0])
        return self._json(h, {"error": {"type": "not_found_error", "message": "stand-in"}}, 404)

    def _known(self, host: str, key: str) -> bool:
        with self.lock:
            self.keys[host] = key
        return host not in KEYS or key in KEYS[host]

    def _json(self, h: BaseHTTPRequestHandler, obj: dict, code: int = 200) -> None:
        self._send(h, json.dumps(obj, separators=(",", ":")).encode(), code)

    @staticmethod
    def _send(h: BaseHTTPRequestHandler, data: bytes, code: int = 200, kind: str = "application/json") -> None:
        try:
            h.send_response(code)
            h.send_header("Content-Type", kind)
            h.send_header("Content-Length", str(len(data)))
            h.end_headers()
            h.wfile.write(data)
        except OSError:
            pass  # the daemon was killed while it waited

    def _telegram(self, path: str, j: dict) -> dict:
        method = path.split("?")[0].rsplit("/", 1)[-1]
        if method == "getMe":
            return {"ok": True, "result": {"id": 7001, "is_bot": True, "first_name": "Move", "username": "move_bot"}}
        if method == "getFile":
            asked = urllib.parse.parse_qs(urllib.parse.urlsplit(path).query)
            name = str(j.get("file_id") or asked["file_id"][0])
            return {
                "ok": True,
                "result": {"file_id": name, "file_path": f"photos/{name}", "file_size": len(picture(name))},
            }
        if method == "getUpdates":
            offset = int(j.get("offset", 0) or 0)
            for kv in (path.split("?")[1] if "?" in path else "").split("&"):
                if kv.startswith("offset="):
                    offset = int(kv[7:] or 0)
            with self.lock:  # as Telegram does: an offset confirms what lies before it, for good
                self.updates = ups = [u for u in self.updates if u["update_id"] >= offset]
            if not ups:
                time.sleep(0.2)
            return {"ok": True, "result": ups}
        with self.lock:
            self.sent.append({"method": method, "body": j, "query": path.split("?")[1] if "?" in path else ""})
        return {"ok": True, "result": {"message_id": 1, "chat": {"id": j.get("chat_id", 0)}}}

    def _embeddings(self, j: dict) -> dict:
        inp = j.get("input")
        texts = inp if isinstance(inp, list) else [inp]
        dims = int(j.get("dimensions") or DIMS)
        data = [
            {"object": "embedding", "index": i, "embedding": words_vector(str(t), dims)} for i, t in enumerate(texts)
        ]
        return {
            "object": "list",
            "model": j.get("model"),
            "data": data,
            "usage": {"prompt_tokens": 1, "total_tokens": 1},
        }

    def _model(self, path: str, raw: dict) -> dict:
        kind = wires.kind_of(path) or ""
        j = wires.read(kind, raw)
        j["wire"] = path.split("?")[0]
        j["connectors"] = connectors(raw)
        j["pictures"] = [s for s in strings(raw) if PICTURE in s]
        messages = j.get("messages") or []
        whole = json.dumps(raw)
        results = new_results(messages)
        with self.lock:
            self.requests.append(j)
            self.results += results
        obeys = bool(j.get("tools")) and SUMMARIZES not in whole  # a summary and a check only quote the order
        if obeys and self.slow:
            time.sleep(self.slow)
        content = self._reply(j, tool_order(messages) if obeys and not results else None, words_for(whole))
        return wires.answer(kind, j.get("model"), content, self.tokens)

    @staticmethod
    def _reply(j: dict, order: dict | None, words: str) -> list[dict]:
        call = {"type": "tool_use", "id": f"toolu_{time.time_ns() % 10**9:09d}"}
        if order:
            return [dict(call, name=order["name"], input=order["input"])]
        turn = {"reply": words, "memory": "", "ask": ""}
        for t in j.get("tools") or []:  # the earlier engine ends a turn with a tool that carries the reply
            if "reply" in ((t.get("input_schema") or {}).get("properties") or {}):
                return [dict(call, name=t["name"], input=turn)]
        return [{"type": "text", "text": json.dumps(turn) if j["json"] and words in (ANSWER, SUMMARY) else words}]
