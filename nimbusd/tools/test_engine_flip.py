#!/usr/bin/env python3
"""engine_flip.py against a local stand-in of the instance's /api/engine and /api/state (no network)."""

import http.server
import json
import os
import pathlib
import sys
import threading
import unittest
import urllib.parse
from unittest import mock

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import engine_flip as ef  # noqa: E402


class Instance(http.server.BaseHTTPRequestHandler):
    engine, next_engine, refused, posts, tokens = 1, 1, "", [], []

    def log_message(self, *a):
        pass

    def _send(self, body):
        data = json.dumps(body).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        Instance.tokens.append(self.headers.get("X-Nimbus-Token"))
        form = urllib.parse.parse_qs(self.rfile.read(int(self.headers["Content-Length"])).decode())
        Instance.next_engine = int(form["engine"][0])
        Instance.posts.append(Instance.next_engine)
        self._send({"engine": Instance.engine, "engineNext": Instance.next_engine})

    def do_GET(self):
        state = {"engine": Instance.engine, "fw": "v5.9.0" if Instance.engine == 2 else "v5.2.0"}
        if Instance.refused:
            state["engine2Refused"] = Instance.refused
        self._send(state)


class EngineFlipTests(unittest.TestCase):
    def setUp(self):
        Instance.engine, Instance.next_engine, Instance.refused = 1, 1, ""
        Instance.posts, Instance.tokens = [], []
        self.srv = http.server.HTTPServer(("127.0.0.1", 0), Instance)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.srv.server_port}"

    def tearDown(self):
        self.srv.shutdown()

    def restart(self, refused=""):
        def run(cmd, check=False):
            Instance.engine = 1 if refused else Instance.next_engine
            Instance.refused = refused
            return mock.Mock(returncode=0)

        return run

    def test_it_stores_the_engine_restarts_and_waits_for_it(self):
        with (
            mock.patch.dict(os.environ, {"NIMBUSD_WEB_TOKEN": "t-flip"}),
            mock.patch.object(ef.subprocess, "run", side_effect=self.restart()) as run,
        ):
            rc = ef.main(["--url", self.url, "--engine", "2", "--restart", "true restart", "--wait", "5"])
        self.assertEqual(rc, 0)
        self.assertEqual(Instance.posts, [2])
        self.assertEqual(Instance.tokens, ["t-flip"])
        run.assert_called_once_with(["true", "restart"], check=False)

    def test_a_refused_engine_2_start_fails_with_its_reason(self):
        with (
            mock.patch.dict(os.environ, {"NIMBUSD_WEB_TOKEN": "t-flip"}),
            mock.patch.object(ef.subprocess, "run", side_effect=self.restart("no head engine 2 can run")),
        ):
            rc = ef.main(["--url", self.url, "--engine", "2", "--restart", "true", "--wait", "5"])
        self.assertEqual(rc, 1)

    def test_no_token_does_nothing(self):
        with mock.patch.dict(os.environ, {"NIMBUSD_WEB_TOKEN": ""}):
            self.assertEqual(ef.main(["--url", self.url, "--engine", "2"]), 2)
        self.assertEqual(Instance.posts, [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
