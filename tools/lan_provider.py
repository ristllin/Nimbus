#!/usr/bin/env python3
"""A provider's API served on the local network, so a bench board can use a real model and hold no real key.

The board's test build dials this server in place of the provider (console: HOSTVIA <host> <address>:<port>, with
certificate checks off) and stores a placeholder key. This process holds the real one, sets it on each request it
passes on, and is the only place that has it.

Who and what it serves: only the board addresses given, only the paths in PROVIDERS, only the models given, and only
file ids it made itself. Its own money stop: every answer's usage is priced with tools/release/prices.txt and added up
in the state file, which outlives a restart; once --cap-usd is reached every request is answered 402, but a model list and the
deletion of a file made here.

The key is read at the start, from the environment or by its exact name from a .env file. It is never printed, logged,
stored, or sent anywhere but to the provider over verified TLS. The log has one JSON line a request: time, board, method, path,
bytes, status, usage, USD, milliseconds. No header and no body. --bodies keeps the model requests as the board made
them (no header, so no key), for a look at what a model was asked.

  python3 tools/lan_provider.py --provider anthropic --listen 192.168.1.10:8444 --board 192.168.1.20 \\
      --model claude-haiku-5-5 --cap-usd 0.50 --dir /tmp/lan --env-file ~/keys/.env

--dir takes the certificate (made on the first run, with openssl), the state, the log and the process id. Standard
library only. Stop it when the step is over: kill $(cat <dir>/anthropic.pid)
"""

from __future__ import annotations

import argparse
import http.client
import http.server
import json
import os
import re
import ssl
import subprocess
import sys
import threading
import time
from typing import Any, Dict, NamedTuple, Optional, Tuple

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRICES = os.path.join(REPO, "tools", "release", "prices.txt")
FILES = (("POST", r"/v1/files"), ("GET", r"/v1/files/([\w-]+)"), ("DELETE", r"/v1/files/([\w-]+)"))
MODEL_LIST = ("GET", r"/v1/models(?:\?[\w=&%.-]*)?")
MODEL_CALLS = ("/v1/messages", "/v1/responses")
BODY_MAX = 12_000_000
UNPRICED_USD = 0.05  # an answer that names no usage is booked high, never free


class Provider(NamedTuple):
    host: str
    key_name: str
    auth: Any
    paths: Tuple[Tuple[str, str], ...]


PROVIDERS = {
    "anthropic": Provider(
        "api.anthropic.com",
        "ANTHROPIC_API_KEY",
        lambda key: ("x-api-key", key),
        (("POST", r"/v1/messages"), *FILES, MODEL_LIST),
    ),
    "openai": Provider(
        "api.openai.com",
        "OPENAI_API_KEY",
        lambda key: ("authorization", "Bearer " + key),
        (("POST", r"/v1/responses"), *FILES, MODEL_LIST),
    ),
}

# Never passed on: the board's own (placeholder) credentials and what belongs to one connection.
FROM_BOARD_DROPPED = {
    "host",
    "connection",
    "content-length",
    "x-api-key",
    "authorization",
    "proxy-authorization",
    "cookie",
    "accept-encoding",
    "transfer-encoding",
}
# All a board gets back: nothing that names the account behind the key.
TO_BOARD_KEPT = {"content-type", "retry-after", "date", "request-id", "x-request-id"}


def price_rows(path: str = PRICES) -> Dict[Tuple[str, str], Dict[str, int]]:
    """The device's own price table: micro-USD per million tokens."""
    rows = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("row "):
                part = dict(x.split("=", 1) for x in line.split()[1:])
                rows[(part["p"], part["m"])] = {k: int(v) for k, v in part.items() if v.isdigit()}
    return rows


def token_counts(provider: str, usage: Dict[str, Any]) -> Tuple[int, int, int, int, int]:
    """(input, output, cache read, 5-minute write, 1-hour write) of one answer's usage."""
    if provider == "anthropic":
        hour = (usage.get("cache_creation") or {}).get("ephemeral_1h_input_tokens") or 0
        written = usage.get("cache_creation_input_tokens") or 0
        read = usage.get("cache_read_input_tokens") or 0
        return usage.get("input_tokens") or 0, usage.get("output_tokens") or 0, read, written - hour, hour
    detail = usage.get("input_tokens_details") or {}
    read, written = detail.get("cached_tokens") or 0, detail.get("cache_write_tokens") or 0
    return (usage.get("input_tokens") or 0) - read - written, usage.get("output_tokens") or 0, read, written, 0


def usd(provider: str, model: str, usage: Dict[str, Any], rows: Dict[Tuple[str, str], Dict[str, int]]) -> float:
    fresh, out, read, five, hour = token_counts(provider, usage)
    row = rows[(provider, model)]
    if row.get("long") and fresh + read + five + hour > row["long"]:
        row = rows.get((provider, model + ":long"), row)
    dear = row["in"]
    micro = fresh * dear + out * row["out"] + read * row.get("cr", dear)
    micro += five * row.get("cw", dear) + hour * row.get("cw1h", dear)
    return micro / 1e12


class Refusal(NamedTuple):
    status: int
    why: str


class Limits(NamedTuple):
    boards: Tuple[str, ...]
    models: Tuple[str, ...]
    cap_usd: float


class Relay:
    """One provider for some boards: what is let through, the request itself, and the count of the money."""

    def __init__(self, provider: str, key: str, limits: Limits, folder: str, upstream=None):
        self.name, self.provider, self._key = provider, PROVIDERS[provider], key
        self.boards, self.models, self.cap = set(limits.boards), set(limits.models), limits.cap_usd
        self.rows = price_rows()
        unknown = [m for m in self.models if (provider, m) not in self.rows]
        if unknown:
            raise SystemExit(f"no price for {', '.join(sorted(unknown))} in tools/release/prices.txt: not served")
        self.state_path = os.path.join(folder, f"{provider}-state.json")
        self.log_path = os.path.join(folder, f"{provider}.jsonl")
        self.bodies = ""
        self.files_status = 0  # a key with no right to files, played here
        self.upstream = upstream  # (host, port) of a plain-HTTP stand-in: tests only
        self.lock = threading.Lock()
        self.state = {"usd": 0.0, "files": []}
        if os.path.exists(self.state_path):
            with open(self.state_path, encoding="utf-8") as f:
                self.state = json.load(f)

    def save(self) -> None:
        with open(self.state_path + ".new", "w", encoding="utf-8") as f:
            json.dump(self.state, f)
        os.replace(self.state_path + ".new", self.state_path)

    def log(self, **row: Any) -> None:
        stamp = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        with self.lock, open(self.log_path, "a", encoding="utf-8") as f:
            f.write(json.dumps({"t": stamp, **row}) + "\n")

    def refusal(self, method: str, path: str, body: bytes) -> Optional[Refusal]:
        """Why a request stops here, or None. A path that is not served is a 404: a board reads 403 as a refused key."""
        found = next((m for how, rx in self.provider.paths if how == method and (m := re.fullmatch(rx, path))), None)
        if not found:
            return Refusal(404, "path not served by the bench server")
        if found.groups() and found[1] not in self.state["files"]:
            return Refusal(404, "not a file of the bench server")
        if self.state["usd"] >= self.cap and method != "DELETE" and not re.fullmatch(MODEL_LIST[1], path):
            return Refusal(402, "the bench server's money stop is reached")
        if self.files_status and (method, path) == ("POST", "/v1/files"):
            return Refusal(self.files_status, "uploads are refused for this run (--files-status)")
        if path in MODEL_CALLS:
            try:
                model = json.loads(body).get("model")
            except (ValueError, AttributeError):
                return Refusal(400, "not a JSON object")
            if model not in self.models:
                return Refusal(400, "model not served by the bench server")
        return None

    def forward(self, method: str, path: str, headers, body: bytes) -> Tuple[int, Dict[str, str], bytes]:
        sent = {k: v for k, v in headers.items() if k.lower() not in FROM_BOARD_DROPPED}
        name, value = self.provider.auth(self._key)
        sent.update({name: value, "Accept-Encoding": "identity"})
        if self.upstream:
            conn = http.client.HTTPConnection(*self.upstream, timeout=150)
        else:
            conn = http.client.HTTPSConnection(self.provider.host, timeout=150, context=ssl.create_default_context())
        try:
            conn.request(method, path, body=body if method == "POST" else None, headers=sent)
            answer = conn.getresponse()
            data = answer.read()
            return answer.status, {k: v for k, v in answer.getheaders() if k.lower() in TO_BOARD_KEPT}, data
        finally:
            conn.close()

    def settle(self, method: str, path: str, body: bytes, status: int, data: bytes) -> Dict[str, Any]:
        """Book an answer's money and file id; what the log says of it."""
        try:
            answer = json.loads(data)
        except ValueError:
            answer = {}
        row: Dict[str, Any] = {}
        with self.lock:
            if path in MODEL_CALLS and status == 200:
                row = self._spent(json.loads(body)["model"], answer.get("usage"))
            elif (method, path) == ("POST", "/v1/files"):
                row = self._uploaded(body, status, answer)
            row["total_usd"] = round(self.state["usd"], 6)
        if status >= 400:
            row["error"] = str((answer.get("error") or {}).get("type") or "")[:60]
        return row

    def _spent(self, model: str, usage: Optional[Dict[str, Any]]) -> Dict[str, Any]:
        cost = usd(self.name, model, usage, self.rows) if usage else UNPRICED_USD
        self.state["usd"] += cost
        self.save()
        return {"model": model, "usage": usage, "usd": round(cost, 6)}

    def _uploaded(self, body: bytes, status: int, answer: Dict[str, Any]) -> Dict[str, Any]:
        asked = re.search(rb'name="(?:expires_in_seconds|expires_after\[seconds\])"\r\n\r\n(\d+)', body[:2000])
        row: Dict[str, Any] = {"asked_expiry_s": int(asked[1]) if asked else None}
        if status == 200 and answer.get("id"):
            self.state["files"].append(answer["id"])
            self.save()
            size = answer.get("size_bytes", answer.get("bytes"))
            row.update(file=answer["id"][-6:], size=size, expires_at=answer.get("expires_at"))
        return row


class Handler(http.server.BaseHTTPRequestHandler):
    server_version, sys_version = "bench", ""

    def log_message(self, *_: Any) -> None:
        """The request line of http.server is not printed: Relay.log keeps what may be kept."""

    def answer(self, status: int, headers: Dict[str, str], data: bytes) -> None:
        self.send_response_only(status)
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)

    def answer_here(self, status: int, why: str) -> None:
        kinds = {401: "authentication_error", 402: "billing_error", 403: "permission_error", 502: "api_error"}
        kind = kinds.get(status, "invalid_request_error")
        error = {"type": "error", "error": {"type": kind, "message": "Bench server: " + why}}
        self.answer(status, {"Content-Type": "application/json"}, json.dumps(error).encode())

    def serve(self) -> None:
        relay: Relay = self.server.relay
        began = time.time()
        size = min(int(self.headers.get("Content-Length") or 0), BODY_MAX)
        body = self.rfile.read(size) if size else b""
        got = time.time()
        shown = re.sub(r"(/v1/files/).*(.{6})$", r"\1..\2", self.path)
        row = {"board": self.client_address[0], "m": self.command, "path": shown, "in": len(body)}
        row["recv_ms"] = round((got - began) * 1000)
        no = relay.refusal(self.command, self.path, body)
        if no:
            relay.log(**row, status=no.status, here=no.why, total_usd=round(relay.state["usd"], 6))
            return self.answer_here(*no)
        if relay.bodies and self.path in MODEL_CALLS:
            with open(os.path.join(relay.bodies, f"{got:.3f}.json"), "wb") as f:
                f.write(body)
        try:
            status, headers, data = relay.forward(self.command, self.path, self.headers, body)
        except Exception as e:  # noqa: BLE001 - the kind only: the text of a failure could carry a header
            relay.log(**row, status=502, here=type(e).__name__, up_ms=round((time.time() - got) * 1000))
            return self.answer_here(502, "no answer from the provider")
        row["up_ms"] = round((time.time() - got) * 1000)
        booked = relay.settle(self.command, self.path, body, status, data)
        relay.log(**row, status=status, out=len(data), **booked)  # booked and logged before the board reads it
        self.answer(status, headers, data)

    do_POST = do_GET = do_DELETE = serve


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address: Tuple[str, int], relay: Relay, tls: ssl.SSLContext):
        self.relay, self.tls = relay, tls
        super().__init__(address, Handler)

    def verify_request(self, request, client_address) -> bool:
        return client_address[0] in self.relay.boards  # anyone else: closed without a byte

    def finish_request(self, request, client_address) -> None:
        request.settimeout(90)
        with self.tls.wrap_socket(request, server_side=True) as conn:
            self.RequestHandlerClass(conn, client_address, self)

    def handle_error(self, request, client_address) -> None:
        self.relay.log(board=client_address[0], status=0, here=getattr(sys.exc_info()[0], "__name__", "?"))


def read_key(name: str, env_file: str) -> str:
    """The key by its exact name: from the .env file when one is given, else from the environment."""
    if not env_file:
        return os.environ.get(name, "")
    with open(os.path.expanduser(env_file), encoding="utf-8") as f:
        for line in f:
            line = line.strip().removeprefix("export ")
            if line.startswith(name + "="):
                return line[len(name) + 1 :].strip().strip("\"'")
    return ""


def tls_context(folder: str) -> ssl.SSLContext:
    """A self-signed certificate for the bench (its board must have certificate checks off), made once."""
    cert, key = os.path.join(folder, "cert.pem"), os.path.join(folder, "cert-key.pem")
    if not os.path.exists(cert):
        make = ["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes"]
        make += ["-days", "30", "-subj", "/CN=nimbus-bench", "-keyout", key, "-out", cert]
        subprocess.run(make, check=True, capture_output=True)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(cert, key)
    return context


def arguments(argv=None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--provider", required=True, choices=sorted(PROVIDERS))
    ap.add_argument(
        "--listen", required=True, metavar="ADDRESS:PORT", help="this computer's address on the bench network"
    )
    ap.add_argument(
        "--board", required=True, action="append", metavar="ADDRESS", help="a board that is served (repeat)"
    )
    ap.add_argument("--model", required=True, action="append", help="a model that is served (repeat)")
    ap.add_argument("--cap-usd", required=True, type=float, help="the money stop, over every run with this --dir")
    ap.add_argument("--dir", required=True, help="folder for the certificate, the state, the log and the process id")
    ap.add_argument("--env-file", default="", help="read the key from this .env file (default: the environment)")
    ap.add_argument(
        "--files-status", type=int, default=0, help="answer every upload with this status, as a key without files"
    )
    ap.add_argument("--bodies", action="store_true", help="keep each model request in <dir>/bodies")
    return ap.parse_args(argv)


def main(argv=None) -> int:
    a = arguments(argv)
    os.umask(0o077)
    os.makedirs(a.dir, exist_ok=True)
    name = PROVIDERS[a.provider].key_name
    key = read_key(name, a.env_file)
    if not key:
        raise SystemExit(f"no {name} in {'the .env file' if a.env_file else 'the environment'}")
    relay = Relay(a.provider, key, Limits(a.board, a.model, a.cap_usd), a.dir)
    relay.files_status = a.files_status
    if a.bodies:
        relay.bodies = os.path.join(a.dir, "bodies")
        os.makedirs(relay.bodies, exist_ok=True)
    address, port = a.listen.rsplit(":", 1)
    server = Server((address, int(port)), relay, tls_context(a.dir))
    with open(os.path.join(a.dir, f"{a.provider}.pid"), "w", encoding="utf-8") as f:
        f.write(str(os.getpid()))
    host, spent = PROVIDERS[a.provider].host, relay.state["usd"]
    print(
        f"{host} for {', '.join(sorted(relay.boards))} on {a.listen}, spent {spent:.6f} of {a.cap_usd:.2f} USD",
        flush=True,
    )
    print(f"on the board's test console: HOSTVIA {host} {a.listen}", flush=True)
    server.serve_forever()
    return 0


if __name__ == "__main__":
    sys.exit(main())
