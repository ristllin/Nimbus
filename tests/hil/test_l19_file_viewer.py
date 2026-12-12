"""§L19 - the file explorer's preview, and the reason it is narrow.

Files reach this device from anyone it talks to: a Telegram member, a web
upload, the assistant itself. The web UI keeps the device access token in
localStorage. So an uploaded ``.html`` or ``.svg`` rendered inline would execute
on the device's own origin with that token in reach - stored XSS straight to
full device control.

The viewer therefore renders only what cannot execute. These tests assert the
server enforces that regardless of what the request asks for, and that the
client's "view" link list has not drifted away from the server's allowlist -
drift is precisely how a preview link would one day point at something that runs.

Markers: ``hil`` + ``net`` - pure LAN.
"""

from __future__ import annotations

import re
import uuid

import pytest

from e2_kit import post_past_busy, write_file_call, wrote
from webrig import ip_tok_or_skip, make_session, require_orchestrator

pytestmark = [pytest.mark.hil, pytest.mark.net]

PROJECT = "l19"

# The shared header-authed session for this tier, built by the ``rig`` fixture.
_S = None
# The image's engine ("1" or "2"), set by the ``rig`` fixture: it picks how a file is staged.
_ENGINE = "1"

# (filename, may it render inline?)
CASES = [
    ("shot.png", True),
    ("photo.jpg", True),
    ("photo.jpeg", True),
    ("anim.gif", True),
    ("pic.webp", True),
    ("notes.txt", True),
    ("rows.csv", True),
    ("page.html", False),  # executes on this origin
    ("vec.svg", False),  # SVG carries <script> too
    ("doc.pdf", False),  # the browser's PDF viewer is a scriptable surface
    ("blob.bin", False),
]


def _u(rig, path):
    # rig is the (ip, tok) handle; the token rides the X-Nimbus-Token header on
    # _S, never a ?t= query, so this keeps `path`'s own query intact and adds none.
    ip, _tok = rig
    return f"http://{ip}{path}"


def _files_list_after_boot(handle, wait_s: float = 90.0):
    """GET /api/files/list, waited out while the board is still starting (lane E2-Z67d: the session's device
    fixture restarts the board just before, and the first read timed out at 10 s while the file index loaded)."""
    import time

    end = time.time() + wait_s
    while True:
        try:
            # its own project only: the whole-store listing hangs on this board (PRODUCT row in lane E2-Z67d)
            lst = _S.get(_u(handle, "/api/files/list?project=" + PROJECT), timeout=10)
            if lst.status_code != 503 or time.time() > end:
                return lst
        except Exception:  # noqa: BLE001 - still starting
            if time.time() > end:
                raise
        time.sleep(3)


@pytest.fixture(scope="module")
def rig(engine):
    global _S, _ENGINE
    _ENGINE = engine
    ip, tok = ip_tok_or_skip("L19")
    _S = make_session(tok)
    handle = (ip, tok)
    require_orchestrator(_S, ip, "L19")
    lst = _files_list_after_boot(handle)
    if lst.status_code != 200:
        pytest.skip("file routes unavailable")
    if not lst.json().get("present"):
        pytest.skip("no SD card - the artifact store is unavailable on this board")
    yield handle
    for name, _ in CASES:
        try:
            _S.post(_u(handle, "/api/files/rm"), data={"project": PROJECT, "name": name}, timeout=10)
        except Exception:  # noqa: BLE001 - best effort cleanup
            pass


def _save(rig, name, text):
    """Stage one file as the web chat. Engine 1: artifact.save. Engine 2 (lane E2-Z67b): write_file, the file tool
    a turn writes with (src/agent/file_tools_device.cpp:43), through the same /api/test/astool seam (engine-2
    branch src/net/webui.cpp:4291-4301); it has no artifact.save (the alias table, lib/core/src/orch_mcp_alias.cpp)."""
    import json

    if _ENGINE == "2":
        r = post_past_busy(
            _S.post,
            _u(rig, "/api/test/astool"),
            {"chat": "web", "body": write_file_call(PROJECT, name, text)},
            timeout=20,
        )
        assert r.status_code == 200, r.text
        return wrote(r.json())
    body = json.dumps(
        {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "tools/call",
            "params": {"name": "artifact.save", "arguments": {"project": PROJECT, "name": name, "text": text}},
        }
    )
    r = post_past_busy(_S.post, _u(rig, "/api/test/astool"), {"chat": "web", "body": body}, timeout=20)
    assert r.status_code == 200, r.text
    return "saved" in r.text


@pytest.mark.parametrize("name,viewable", CASES)
def test_only_non_executing_types_render_inline(rig, name, viewable):
    """?inline=1 is a REQUEST, not a decision - the server decides."""
    marker = f"L19-{uuid.uuid4().hex[:8]}"
    if not _save(rig, name, f"content {marker}"):
        pytest.skip(f"could not stage {name}")

    r = _S.get(_u(rig, f"/api/files/dl?inline=1&project={PROJECT}&name={name}"), timeout=15)
    assert r.status_code == 200, r.text
    disp = r.headers.get("Content-Disposition", "")
    if viewable:
        assert disp.startswith("inline"), f"{name} should preview inline, got {disp!r}"
    else:
        assert disp.startswith("attachment"), f"SECURITY: {name} rendered inline on the device's own origin ({disp!r})"

    # Never let the browser second-guess the declared type - a .txt sniffed as
    # HTML would defeat the allowlist entirely.
    assert r.headers.get("X-Content-Type-Options") == "nosniff", name


def test_a_plain_download_is_never_inline(rig):
    """Without ?inline=1 everything keeps the download disposition."""
    if not _save(rig, "notes.txt", "hello"):
        pytest.skip("could not stage the file")
    r = _S.get(_u(rig, f"/api/files/dl?project={PROJECT}&name=notes.txt"), timeout=15)
    assert r.headers.get("Content-Disposition", "").startswith("attachment")


def test_preview_response_carries_a_locked_down_csp(rig):
    """Defence in depth: whatever renders gets none of the page's privileges."""
    if not _save(rig, "notes.txt", "hello"):
        pytest.skip("could not stage the file")
    r = _S.get(_u(rig, f"/api/files/dl?inline=1&project={PROJECT}&name=notes.txt"), timeout=15)
    csp = r.headers.get("Content-Security-Policy", "")
    assert "sandbox" in csp, f"no sandbox in the preview CSP: {csp!r}"
    assert "default-src 'none'" in csp, csp


def test_client_view_links_match_the_server_allowlist(rig):
    """The UI must not offer "view" for anything the server refuses to inline.

    Both lists exist for the same reason and live in different files. If they
    drift, a preview link eventually points at something that executes. So this
    reads the SERVED page, evaluates its real matching rules, and compares them
    against what the device actually does for each extension - rather than
    trusting that whoever edits one list remembers the other.

    (This caught a real one: the UI offered a preview for .json, which the
    server sends as application/json and refuses to render inline.)
    """
    ip, _tok = rig
    page = _S.get(f"http://{ip}/", timeout=30).text  # token via the _S header
    # The page's script rides a separate file (<script src="app.js">, measured on the classic by lane E2-Z67c): read
    # every script the page loads as well, so the function is found where the browser finds it.
    for src in re.findall(r'<script[^>]*\bsrc="([^"]+)"', page):
        if "://" not in src:
            page += "\n" + _S.get(f"http://{ip}/{src.lstrip('/')}", timeout=30).text
    m = re.search(r"function _fviewable\(name\)\{(.*?)\n\}", page, re.S)
    assert m, "the file explorer's _fviewable() is not in the served page"

    # Pull the literal regexes out of the shipped function and evaluate them the
    # way the browser would, so an alternation like (jpe?g) is honoured exactly.
    patterns = re.findall(r"/(\\\.\([^/]+?\)\$)/", m.group(1))
    assert patterns, f"could not read the client's match rules from: {m.group(1)!r}"

    def client_offers(name: str) -> bool:
        n = name.lower()
        return any(re.search(p, n) for p in patterns)

    for name, server_inlines in CASES:
        assert client_offers(name) == server_inlines, (
            f"DRIFT on {name}: the UI "
            f"{'offers' if client_offers(name) else 'hides'} a preview link but the "
            f"device {'renders it inline' if server_inlines else 'refuses to'}"
        )
