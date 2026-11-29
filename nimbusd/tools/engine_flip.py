#!/usr/bin/env python3
"""Flip one hosted instance between engine 1 and engine 2 (lane E2-Z7, audit G29).

  NIMBUSD_WEB_TOKEN=... python3 nimbusd/tools/engine_flip.py --url https://<instance> --engine 2 \
      [--restart "kubectl -n <ns> rollout restart deploy/<name>"] [--wait 180]

1. POST /api/engine engine=<n> with the instance's web token: the daemon stores the choice in mem/engine.json
   for its next start (the running engine stays until then).
2. With --restart, run that command (split into words, no shell) to restart the pod; the platform owns it.
3. Wait until GET /api/state of a NEW process (its "bootId" differs from the one read before the restart) says
   "engine": <n>. A start engine 2 turns down runs engine 1 and names the reason in
   "engine2Refused": the tool prints it and exits 1.

The token is read from NIMBUSD_WEB_TOKEN and never printed. Exit 0 when the instance runs the engine asked for.
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import subprocess
import sys
import time
import urllib.parse
import urllib.request


def call(url: str, token: str, method: str, path: str, form: dict | None = None, timeout: float = 15.0) -> dict:
    data = urllib.parse.urlencode(form).encode() if form is not None else None
    req = urllib.request.Request(url.rstrip("/") + path, data=data, method=method)
    req.add_header("X-Nimbus-Token", token)
    if data is not None:
        req.add_header("Content-Type", "application/x-www-form-urlencoded")
    with urllib.request.urlopen(req, timeout=timeout) as r:  # noqa: S310 - the operator's own instance URL
        return json.loads(r.read().decode("utf-8") or "{}")


def wait_for(url: str, token: str, engine: int, wait_s: float, poll_s: float = 3.0, old_boot: str = "") -> tuple[bool, dict]:
    """Lane E2-Z9: only an answer from a new process counts (its bootId differs from `old_boot`, the one read
    before the restart); the old process may keep answering while the platform starts the new one."""
    deadline = time.monotonic() + wait_s
    state: dict = {}
    while True:
        try:
            state = call(url, token, "GET", "/api/state")
            new = bool(state.get("bootId")) and state.get("bootId") != old_boot
            if new and (state.get("engine") == engine or state.get("engine2Refused")):
                return state.get("engine") == engine, state
        except (OSError, ValueError):
            pass  # restarting
        if time.monotonic() >= deadline:
            return False, state
        time.sleep(poll_s)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Flip a hosted instance's engine.")
    ap.add_argument("--url", required=True, help="the instance's base URL")
    ap.add_argument("--engine", type=int, choices=(1, 2), required=True)
    ap.add_argument("--restart", default="", help="the platform's restart command (run without a shell)")
    ap.add_argument("--wait", type=float, default=180.0, help="seconds to wait for /api/state (default 180)")
    args = ap.parse_args(argv)
    token = os.environ.get("NIMBUSD_WEB_TOKEN", "")
    if not token:
        print("engine_flip: set NIMBUSD_WEB_TOKEN to the instance's web token")
        return 2
    try:
        got = call(args.url, token, "POST", "/api/engine", {"engine": str(args.engine)})
    except (OSError, ValueError) as e:
        print(f"engine_flip: POST /api/engine failed: {e}")
        return 1
    print(f"engine_flip: stored engine {got.get('engineNext')} for the next start (running {got.get('engine')})")
    if got.get("engineNext") != args.engine:
        return 1
    if not args.restart:
        print("engine_flip: no --restart given; the choice applies at the next restart")
        return 0
    try:
        old_boot = str(call(args.url, token, "GET", "/api/state").get("bootId") or "")
    except (OSError, ValueError) as e:
        print(f"engine_flip: GET /api/state failed before the restart: {e}")
        return 1
    rc = subprocess.run(shlex.split(args.restart), check=False).returncode  # noqa: S603 - the operator's command
    if rc != 0:
        print(f"engine_flip: the restart command exited {rc}")
        return 1
    ok, state = wait_for(args.url, token, args.engine, args.wait, old_boot=old_boot)
    if ok:
        print(f"engine_flip: the instance runs engine {args.engine} (fw {state.get('fw')})")
        return 0
    why = state.get("engine2Refused") or "no answer in time"
    print(f"engine_flip: the instance runs engine {state.get('engine')}: {why}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
