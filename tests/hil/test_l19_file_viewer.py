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


# ---- lane E2-Z78: the whole listing, page by page (row P2 of the hardware selection) ---------------------------
# GET /api/files/list without a project once walked every chat's archive day folders in one request with the card
# lock held: no byte for 6 to 60 s and every other page stalled (lane E2-Z67d changed this rig to read its own
# project, so the defect went unseen here). This leg reads the WHOLE listing the way the Files page does: the store
# pages by offset, the archive's pages by cursor, and /api/state is asked meanwhile.
FIRST_BYTE_S = 1.5  # the cure answers within about 0.7 s on the classic; 1.5 s leaves room for Wi-Fi
STATE_S = 2.0


def _timed_get(rig, path):
    import time

    t = time.time()
    r = _S.get(_u(rig, path), timeout=30, stream=True)
    first = time.time() - t
    body = r.content
    return r, first, body


def _next_page(d):
    """The page's next ask after the listing page `d`, or None at the end (the store by offset, then the archive)."""
    arc = d.get("archive") or {}
    if d.get("more"):
        return f"/api/files/list?limit=1000&offset={d['nextOffset']}"
    if arc.get("state") in ("more", "busy"):
        return "/api/files/list?arc=" + arc.get("cursor", "")
    assert arc.get("state", "done") == "done", f"the archive could not be listed to its end: {arc}"
    return None


def _state_probe(rig, stop, times):
    import time

    while not stop.is_set():
        t = time.time()
        try:
            _S.get(_u(rig, "/api/state"), timeout=20)
            times.append(time.time() - t)
        except Exception:  # noqa: BLE001 - a missed answer counts as the timeout
            times.append(20.0)
        stop.wait(0.5)


def _walk_listing(rig):
    """Every page of the whole listing: [(path, first byte s)], the archive rows seen (with counts), store rows."""
    import json
    import time

    pages, seen, store_rows, path = [], {}, 0, "/api/files/list"
    for _ in range(400):
        r, first, body = _timed_get(rig, path)
        if r.status_code == 503:  # a turn's tool holds the card: asked again, as the page does
            time.sleep(1)
            continue
        assert r.status_code == 200, body[:200]
        d = json.loads(body)
        pages.append((path, round(first, 2)))
        for f in d.get("files") or []:
            k = f["project"] + "/" + f["name"]
            if f.get("readOnly"):
                seen[k] = seen.get(k, 0) + 1
            store_rows += not f.get("readOnly")
        path = _next_page(d)
        if path is None:
            return pages, seen, store_rows
    pytest.fail("the listing never ended in 400 pages")


def test_the_whole_listing_answers_in_bounded_pages(rig):
    import threading

    stop, state_times = threading.Event(), []
    th = threading.Thread(target=_state_probe, args=(rig, stop, state_times), daemon=True)
    th.start()
    try:
        pages, seen, store_rows = _walk_listing(rig)
    finally:
        stop.set()
        th.join(25)
    slow = [p for p in pages if p[1] > FIRST_BYTE_S]
    assert not slow, f"pages whose first byte took over {FIRST_BYTE_S} s: {slow[:5]} (of {len(pages)})"
    assert state_times and max(state_times) < STATE_S, f"/api/state during the listing: max {max(state_times):.2f} s"
    dupes = [k for k, n in seen.items() if n > 1]
    assert not dupes, f"archive rows listed twice: {dupes[:5]}"
    print(
        f"L19 whole listing: {len(pages)} pages, {store_rows} store rows, {len(seen)} archive rows, "
        f"first byte max {max(p[1] for p in pages):.2f} s, /api/state max {max(state_times):.2f} s"
    )
