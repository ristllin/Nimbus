"""tools/lan_provider.py against a provider made up here: nothing leaves this computer and no real key is read.

Run: python3 -m pytest tools/release_gate/test_lan_provider.py
"""

import http.client
import http.server
import json
import os
import shutil
import ssl
import sys
import threading

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import lan_provider as lp  # noqa: E402

KEY, PLACEHOLDER = "real-key-made-up-for-the-test", "sk-bench-placeholder"
HAIKU, LUNA = "claude-haiku-5-5", "gpt-5.6-luna"
USAGE = {
    "input_tokens": 1000,
    "output_tokens": 100,
    "cache_read_input_tokens": 2000,
    "cache_creation_input_tokens": 400,
    "cache_creation": {"ephemeral_1h_input_tokens": 100},
}
CALL = {"anthropic": "/v1/messages", "openai": "/v1/responses"}
MODEL = {"anthropic": HAIKU, "openai": LUNA}

pytestmark = pytest.mark.skipif(shutil.which("openssl") is None, reason="needs openssl for the bench certificate")


def serve(server):
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def provider_stand_in(seen, usage):
    class StandIn(http.server.BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def go(self):
            body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
            seen.append((self.command, self.path, dict(self.headers), body))
            answer = {"content": [], "usage": usage}
            if self.path == "/v1/files":
                answer = {"id": "file_made_here_1", "size_bytes": len(body)}
            data = json.dumps(answer).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("anthropic-organization-id", "org-of-the-key")
            self.send_header("openai-organization", "org-of-the-key")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        do_POST = do_GET = do_DELETE = go

    return serve(http.server.ThreadingHTTPServer(("127.0.0.1", 0), StandIn))


class World:
    """One relay on this computer, a stand-in for the provider behind it, and a board in front of it."""

    def __init__(self, name, folder, make_relay):
        self.name, self.folder, self.seen, self.usage = name, folder, [], dict(USAGE)
        self.up = provider_stand_in(self.seen, self.usage)
        self.relay = make_relay(name, upstream=self.up.server_address)
        self.server = serve(lp.Server(("127.0.0.1", 0), self.relay, lp.tls_context(str(folder))))

    def ask(self, method, path, body=b""):
        tls = ssl._create_unverified_context()  # as the board with certificate checks off
        conn = http.client.HTTPSConnection(*self.server.server_address, timeout=10, context=tls)
        headers = {
            "x-api-key": PLACEHOLDER,
            "Authorization": "Bearer " + PLACEHOLDER,
            "anthropic-version": "2023-06-01",
        }
        conn.request(method, path, body, headers)
        answer = conn.getresponse()
        return answer.status, answer.read(), dict(answer.getheaders())

    def message(self, model=None):
        return json.dumps({"model": model or MODEL[self.name], "messages": []}).encode()

    def rows(self):
        return [json.loads(x) for x in (self.folder / f"{self.name}.jsonl").read_text().splitlines()]


@pytest.fixture
def make_relay(tmp_path):
    def make(name, cap=0.60, **more):
        return lp.Relay(name, KEY, lp.Limits(("127.0.0.1",), (MODEL[name],), cap), str(tmp_path), **more)

    return make


@pytest.fixture(params=["anthropic", "openai"])
def world(request, tmp_path, make_relay):
    w = World(request.param, tmp_path, make_relay)
    yield w
    w.server.shutdown()
    w.up.shutdown()


def test_the_real_key_replaces_the_boards_and_stays_here(world):
    status, body, headers = world.ask("POST", CALL[world.name], world.message())
    how, path, sent, passed = world.seen[0]
    name, value = lp.PROVIDERS[world.name].auth(KEY)
    assert (status, how, path, passed) == (200, "POST", CALL[world.name], world.message())
    assert {k.lower(): v for k, v in sent.items()}[name] == value
    assert sent["anthropic-version"] == "2023-06-01"
    assert PLACEHOLDER not in str(sent) and "org-of-the-key" not in str(headers)
    kept = "".join(p.read_text() for p in world.folder.iterdir() if p.suffix in (".json", ".jsonl"))
    assert KEY not in kept + body.decode() + str(headers) and PLACEHOLDER not in kept
    assert world.rows()[0]["board"] == "127.0.0.1" and world.rows()[0]["usage"] == world.usage


@pytest.mark.parametrize(
    "method,path,want",
    [
        ("GET", "/v1/models/one", 404),
        ("POST", "/v1/models", 404),
        ("POST", "/v1/messages/batches", 404),
        ("POST", "/v1/embeddings", 404),
        ("POST", "/v1/messages?x=1", 404),
        ("GET", "/v1/files", 404),
        ("GET", "/v1/files/file_of_another", 404),
        ("DELETE", "/v1/files/file_of_another", 404),
        ("GET", "/v1/files/file_of_another/content", 404),
        ("PUT", "/v1/files", 501),
    ],
)
def test_nothing_else_reaches_the_provider(world, method, path, want):
    assert world.ask(method, path)[0] == want and world.seen == []


def test_only_the_models_named_are_served(world):
    for body in (world.message("claude-opus-5-5"), b"not json", b"[]"):
        assert world.ask("POST", CALL[world.name], body)[0] == 400
    assert world.seen == []


def test_the_model_list_is_served_with_its_query(world):
    for path in ("/v1/models", "/v1/models?limit=1000&after_id=claude-x"):
        assert world.ask("GET", path)[0] == 200 and world.seen[-1][:2] == ("GET", path)


@pytest.mark.parametrize("field", ["expires_in_seconds", "expires_after[seconds]"])
def test_only_files_made_here_are_read_or_deleted(world, field):
    form = f'--b\r\nContent-Disposition: form-data; name="{field}"\r\n\r\n2592000\r\n--b\r\n'.encode()
    assert world.ask("POST", "/v1/files", form)[0] == 200 and world.seen[-1][3] == form
    assert world.rows()[-1]["asked_expiry_s"] == 2592000 and "file_made_here_1" not in str(world.rows())
    for method in ("GET", "DELETE"):
        assert world.ask(method, "/v1/files/file_made_here_1")[0] == 200
        assert world.seen[-1][:2] == (method, "/v1/files/file_made_here_1")


def test_the_money_stop_ends_everything_also_after_a_restart(world, make_relay):
    assert world.ask("POST", "/v1/files", b"x")[0] == 200
    world.usage.clear()
    world.usage.update(input_tokens=9_000_000, output_tokens=0)
    assert world.ask("POST", CALL[world.name], world.message())[0] == 200
    passed = len(world.seen)
    again = make_relay(world.name)
    for how, path in (("POST", CALL[world.name]), ("POST", "/v1/files"), ("GET", "/v1/files/file_made_here_1")):
        assert world.ask(how, path, world.message())[0] == 402
        assert again.refusal(how, path, world.message()).status == 402
    assert len(world.seen) == passed
    assert world.ask("DELETE", "/v1/files/file_made_here_1")[0] == 200  # what was put there can always be taken away


def test_an_answer_with_no_usage_is_booked_high(world):
    world.usage.clear()
    world.ask("POST", CALL[world.name], world.message())
    assert world.relay.state["usd"] == lp.UNPRICED_USD


def test_uploads_can_be_refused_as_by_a_key_without_files(world):
    world.relay.files_status = 401
    assert world.ask("POST", "/v1/files", b"x")[0] == 401 and world.seen == []
    assert world.ask("POST", CALL[world.name], world.message())[0] == 200


def test_no_other_address_is_served(world):
    assert world.server.verify_request(None, ("127.0.0.1", 1))
    for other in ("192.168.1.20", "10.0.0.1", "127.0.0.2"):
        assert not world.server.verify_request(None, (other, 1))


def test_a_provider_that_does_not_answer_is_told_without_its_reason(world):
    world.relay.upstream = ("127.0.0.1", 1)
    status, body, _ = world.ask("POST", CALL[world.name], world.message())
    assert status == 502 and KEY not in body.decode() + str(world.rows())


def test_the_prices_are_the_devices():
    rows = {
        ("anthropic", HAIKU): {"in": 100000, "out": 500000, "cr": 10000, "cw": 125000, "cw1h": 200000, "long": 100000}
    }
    rows[("anthropic", HAIKU + ":long")] = {"in": 500000, "out": 2500000, "cr": 50000, "cw": 625000, "cw1h": 1000000}
    rows[("openai", LUNA)] = {"in": 200000, "out": 1200000}
    want = (1000 * 0.1 + 100 * 0.5 + 2000 * 0.01 + 300 * 0.125 + 100 * 0.2) / 1e6
    assert lp.usd("anthropic", HAIKU, USAGE, rows) == pytest.approx(want)
    assert lp.usd("anthropic", HAIKU, {"input_tokens": 200000, "output_tokens": 0}, rows) == pytest.approx(0.10)
    cached = {"input_tokens": 1000, "output_tokens": 100, "input_tokens_details": {"cached_tokens": 400}}
    assert lp.usd("openai", LUNA, cached, rows) == pytest.approx((1000 * 0.2 + 100 * 1.2) / 1e6)
    table = lp.price_rows()
    assert table[("anthropic", HAIKU)]["in"] > 0 and table[("openai", LUNA)]["out"] > 0


def test_a_model_without_a_price_is_not_served(tmp_path):
    with pytest.raises(SystemExit, match="no price for no-such-model"):
        lp.Relay("openai", KEY, lp.Limits(("127.0.0.1",), (LUNA, "no-such-model"), 1.0), str(tmp_path))


def test_the_key_comes_by_its_exact_name(tmp_path, monkeypatch):
    env = tmp_path / "keys"
    env.write_text("# OPENAI_API_KEY=commented\nMY_OPENAI_API_KEY=other\nexport OPENAI_API_KEY='right'\n")
    assert lp.read_key("OPENAI_API_KEY", str(env)) == "right" and lp.read_key("ANTHROPIC_API_KEY", str(env)) == ""
    monkeypatch.setenv("OPENAI_API_KEY", "from the environment")
    assert lp.read_key("OPENAI_API_KEY", "") == "from the environment"
