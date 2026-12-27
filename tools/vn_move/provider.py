"""The stand-in for every service a hosted Nimbus calls: Anthropic, Mistral embeddings and Telegram, on loopback.

A daemon under test sends https://<host><path> to http://127.0.0.1:<port>/<host><path>. Nothing here ever connects
anywhere, and every key it sees is made up. The words "do it @@{"name": ..., "input": {...}}@@" in a message make the
model call that tool, so a test can drive any tool of any release without knowing its prompt.
"""

from __future__ import annotations

import hashlib
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DIMS = 1024
ANSWER = "Understood."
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


def words_vector(text: str) -> list[float]:
    """The same text gives the same vector, and texts that share words lie close together."""
    v = [0.0] * DIMS
    for w in "".join(c.lower() if c.isalnum() else " " for c in text).split():
        h = hashlib.sha256(w.encode()).digest()
        for i in range(0, 16, 2):
            v[int.from_bytes(h[i : i + 2], "big") % DIMS] += 1.0
    norm = sum(x * x for x in v) ** 0.5 or 1.0
    return [round(x / norm, 6) for x in v]


def text_of(content) -> str:
    if isinstance(content, str):
        return content
    return " ".join(str(c.get("text", "")) for c in content or [] if isinstance(c, dict))


def tool_order(messages: list) -> dict | None:
    """The tool call the newest message orders, None when it is a tool's result or orders none."""
    last = messages[-1] if messages else {}
    if isinstance(last.get("content"), list) and any(
        isinstance(c, dict) and c.get("type") == "tool_result" for c in last["content"]
    ):
        return None
    text = text_of(last.get("content"))
    end = text.rfind("@@")
    start = text.rfind("@@", 0, max(end, 0))
    if start < 0:
        return None
    try:
        return json.loads(text[start + 2 : end])
    except ValueError:
        return None


class Provider:
    """One server; `requests` holds every model request, `sent` every Telegram call, `results` every tool result."""

    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.clear()
        self.count = 0
        self.tokens = 100  # what each answer says it read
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

    def clear(self) -> None:
        """For the next data set: nothing said, nothing asked."""
        with self.lock:
            self.updates: list[dict] = []
            self.requests: list[dict] = []
            self.sent: list[dict] = []
            self.results: list[str] = []
            self.unknown: list[str] = []

    # ---- Telegram's side of the person ----
    def telegram(self, chat: int, text: str, photo: bool = False) -> int:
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
            msg["caption"] = text
            msg["photo"] = [
                {"file_id": f"photo{n}", "file_unique_id": f"u{n}", "width": 1, "height": 1, "file_size": len(PNG)}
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
            return self._send(h, PNG, kind="image/png")
        if path.startswith("/api.telegram.org"):
            return self._json(h, self._telegram(path, j))
        if path.endswith("/embeddings"):
            return self._json(h, self._embeddings(j))
        if path.endswith("/v1/messages"):
            return self._json(h, self._messages(j))
        if "/models" in path:
            return self._json(h, {"data": [], "has_more": False})
        with self.lock:
            self.unknown.append(path.split("?")[0])
        return self._json(h, {"error": {"type": "not_found_error", "message": "stand-in"}}, 404)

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
            return {"ok": True, "result": {"file_id": "x", "file_path": "photos/a.png", "file_size": len(PNG)}}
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
        data = [{"object": "embedding", "index": i, "embedding": words_vector(str(t))} for i, t in enumerate(texts)]
        return {
            "object": "list",
            "model": j.get("model"),
            "data": data,
            "usage": {"prompt_tokens": 1, "total_tokens": 1},
        }

    def _messages(self, j: dict) -> dict:
        messages = j.get("messages") or []
        whole = json.dumps(j)
        with self.lock:
            self.requests.append(j)
            for c in (messages[-1].get("content") if messages else None) or []:
                if isinstance(c, dict) and c.get("type") == "tool_result":
                    self.results.append(text_of(c.get("content")))
        summarizes = "compacting a long-running conversation" in whole
        obeys = bool(j.get("tools")) and not summarizes  # a summary and a check only quote the order
        words = SUMMARY if summarizes else ANSWER
        if "You keep a conversation's running summary" in whole:  # engine 2's own summary: a fact it was shown
            words = f"+F The summary marker is {MARKER}." if MARKER in whole else "="
        elif "claims_unbacked_action" in whole:
            words = '{"claims_unbacked_action": false}'
        content, stop = self._reply(j, tool_order(messages) if obeys else None, words)
        usage = {
            "input_tokens": self.tokens,
            "output_tokens": 10,
            "cache_read_input_tokens": 0,
            "cache_creation_input_tokens": 0,
        }
        return {"id": "msg_1", "type": "message", "role": "assistant", "model": j.get("model"), "content": content,
                "stop_reason": stop, "stop_sequence": None, "usage": usage}  # fmt: skip

    @staticmethod
    def _reply(j: dict, order: dict | None, words: str) -> tuple[list, str]:
        if order:
            call = {"type": "tool_use", "id": f"toolu_{time.time_ns() % 10**9}"}
            return [dict(call, name=order["name"], input=order["input"])], "tool_use"
        turn = {"reply": words, "memory": "", "ask": ""}
        for t in j.get("tools") or []:  # the earlier engine ends a turn with a tool that carries the reply
            if "reply" in ((t.get("input_schema") or {}).get("properties") or {}):
                return [{"type": "tool_use", "id": "toolu_1", "name": t["name"], "input": turn}], "tool_use"
        if j.get("output_format") or (j.get("output_config") or {}).get("format"):
            words = json.dumps(turn)
        return [{"type": "text", "text": words}], "end_turn"
