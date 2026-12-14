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
# lock held: no byte for 6 to 60 s, every other page stalled, and with a 600-entry day the board restarted by the
# task watchdog (lane E2-Z67d changed this rig to read its own project, so the defect went unseen here). This leg
# seeds its own synthetic chat with one big day through the restore tool's import route, reads the WHOLE listing
# the way the Files page does (the store pages by offset, the archive's pages by cursor) with /api/state asked
# meanwhile, and drops the chat with the test console's TGARCDROP afterwards, failed or not.
# FIRST_BYTE_S: the brief's rule is 1 s; the leg allows 1.5 s for Wi-Fi jitter (lane notes give the measured
# median and maximum against 1 s). Seeding: each import's index line drains on the archive's poll cycle, so a
# refused import (429/503) is asked again until a deadline; 300 files took about 3 to 4 minutes on the classic.
FIRST_BYTE_S = 1.5
STATE_S = 2.0
# A chat id Telegram can never issue (20 digits, above its 52-bit range; never "0" or "restored").
SEED_CHAT, SEED_DAY = "99999999999999999999", "2026-12-13"
SEED_FILES = int(__import__("os").environ.get("NIMBUS_L19_SEED_FILES", "300"))
IMPORT_DEADLINE_S = 90.0
SEED_DEADLINE_S = 1200.0  # the whole seeding (300 files took 156 to 166 s on the classic)
WALK_DEADLINE_S = 900.0  # the whole listing walk (about 5 s on the classic)


def _seed_names():
    return [f"r{0xE2078100 + i:016x}.jpg" for i in range(SEED_FILES)]


def _import_one(rig, i, name):
    import time

    body = bytes((i * 7 + k) & 0xFF for k in range(200))
    params = {"chat": SEED_CHAT, "day": SEED_DAY, "name": name, "kind": "photo", "role": "in", "date": "1797120000"}
    deadline = time.time() + IMPORT_DEADLINE_S
    while True:
        r = _S.post(_u(rig, "/api/tg/archive/import"), params=params, data=body, timeout=30)
        if r.status_code == 200:
            return
        assert r.status_code in (429, 503), f"the import refused {name}: {r.status_code} {r.text[:120]}"
        assert time.time() < deadline, f"the import stayed busy for {name} past {IMPORT_DEADLINE_S:.0f} s"
        time.sleep(1)


def _queue_empty(rig, wait_s=40.0):
    """Waits (bounded) until the archive's queue is empty, so the drop meets no write in flight. Only a 200 answer
    with stats counts; a busy answer is waited out to the deadline."""
    import time

    end = time.time() + wait_s
    while time.time() < end:
        r = _S.get(_u(rig, "/api/tg/archive"), timeout=15)
        st = r.json().get("stats") if r.status_code == 200 else None
        if st is not None and not st.get("queued"):
            return True
        time.sleep(2)
    return False


def _absent(rig, wait_s=60.0):
    """True when the synthetic chat holds nothing: a 200 answer whose archive part (if any) was listed to "done".
    None when no such answer came in time."""
    import time

    end = time.time() + wait_s
    while time.time() < end:
        r = _S.get(_u(rig, f"/api/files/list?project=telegram-{SEED_CHAT}"), timeout=30)
        if r.status_code == 200:
            d = r.json()
            if (d.get("archive") or {"state": "done"}).get("state") == "done":
                return not (d.get("files") or [])
        time.sleep(2)
    return None


def _drop(device):
    m = device.cmd_re(
        f"TGARCDROP {SEED_CHAT}", r"TGARCDROP \S+ (removed|failed)|TGARCDROP ERR|ERR unknown", timeout=240
    )
    return m.group(1) or m.group(0)


@pytest.fixture
def seeded_archive(rig, device):
    """The synthetic chat, seeded for the leg and dropped after it whatever the leg's result; only a chat the leg
    itself seeded is dropped."""
    import time

    if getattr(device, "lan_only", False):
        pytest.skip("TGARCDROP needs the console: the leg seeds only a chat it can drop")
    absent = _absent(rig)
    if absent is None:
        pytest.skip(f"could not read whether the synthetic chat {SEED_CHAT} is empty: not seeded, not dropped")
    if not absent:
        pytest.skip(f"the synthetic chat {SEED_CHAT} already holds files: not this leg's to seed or drop")
    seeded = False
    try:
        t0 = time.time()
        for i, name in enumerate(_seed_names()):
            assert time.time() - t0 < SEED_DEADLINE_S, f"seeding passed {SEED_DEADLINE_S:.0f} s at file {i}"
            _import_one(rig, i, name)
            seeded = True
        print(f"L19 seeded {SEED_FILES} files in {time.time() - t0:.0f} s")
        yield {f"telegram-{SEED_CHAT}/{SEED_DAY}/{n}" for n in _seed_names()}
    finally:
        if seeded:
            emptied = _queue_empty(rig)
            said = _drop(device)
            if said == "failed":
                emptied = _queue_empty(rig) and emptied
                said = _drop(device)
            assert said == "removed", f"the synthetic chat {SEED_CHAT} was not dropped: {said}"
            assert emptied, "the archive's queue never emptied before the drop"


def _timed_get(rig, path):
    import time

    t = time.time()
    r = _S.get(_u(rig, path), timeout=30, stream=True)
    first = time.time() - t
    body = r.content
    return r, first, body


def _next_page(d, arc):
    """The page's next ask after the listing page `d` (the archive state `arc` kept from the first page or the last
    ?arc= page), or None at the end: the store by offset, then the archive."""
    if d.get("more"):
        return f"/api/files/list?limit=1000&offset={d['nextOffset']}"
    if arc.get("state") in ("more", "busy"):
        return "/api/files/list?arc=" + arc.get("cursor", "")
    assert arc.get("state") == "done", f"the archive could not be listed to its end: {arc}"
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

    pages, seen, store_rows, path, arc = [], {}, 0, "/api/files/list", {}
    t0 = time.time()
    for _ in range(600):
        assert time.time() - t0 < WALK_DEADLINE_S, (
            f"the listing walk passed {WALK_DEADLINE_S:.0f} s ({len(pages)} pages)"
        )
        r, first, body = _timed_get(rig, path)
        if r.status_code == 503:  # a turn's tool holds the card: asked again, as the page does
            time.sleep(1)
            continue
        assert r.status_code == 200, body[:200]
        d = json.loads(body)
        if "offset=" not in path:  # the first page and every ?arc= page carry the archive's state
            assert "archive" in d, f"a listing answer without its archive state: {path}"
            arc = d["archive"]
        pages.append((path, round(first, 3)))
        for f in d.get("files") or []:
            k = f["project"] + "/" + f["name"]
            if f.get("readOnly"):
                seen[k] = seen.get(k, 0) + 1
            store_rows += not f.get("readOnly")
        path = _next_page(d, arc)
        if path is None:
            return pages, seen, store_rows
    pytest.fail("the listing never ended in 600 pages")


def test_the_whole_listing_answers_in_bounded_pages(rig, seeded_archive):
    import statistics
    import threading

    for _ in range(5):  # a busy card answers 503 before the cursor is read: asked again
        bad = _S.get(_u(rig, "/api/files/list?arc=not-a-cursor"), timeout=30)
        if bad.status_code != 503:
            break
        __import__("time").sleep(1)
    assert bad.status_code == 400, f"a malformed archive cursor: {bad.status_code} {bad.text[:120]}"
    stop, state_times = threading.Event(), []
    th = threading.Thread(target=_state_probe, args=(rig, stop, state_times), daemon=True)
    th.start()
    try:
        pages, seen, store_rows = _walk_listing(rig)
    finally:
        stop.set()
        th.join(25)
    firsts = [p[1] for p in pages]
    print(
        f"L19 whole listing: {len(pages)} pages, {store_rows} store rows, {len(seen)} archive rows, first byte "
        f"median {statistics.median(firsts):.2f} s max {max(firsts):.2f} s, /api/state max {max(state_times):.2f} s"
    )
    assert any("arc=" in p[0] for p in pages), "no archive cursor was followed"
    slow = [p for p in pages if p[1] > FIRST_BYTE_S]
    assert not slow, f"pages whose first byte took over {FIRST_BYTE_S} s: {slow[:5]} (of {len(pages)})"
    assert state_times and max(state_times) < STATE_S, f"/api/state during the listing: max {max(state_times):.2f} s"
    missing = sorted(seeded_archive - set(seen))
    assert not missing, f"{len(missing)} seeded rows never listed, e.g. {missing[:3]}"
    twice = [k for k in seeded_archive if seen.get(k, 0) > 1]
    assert not twice, f"seeded rows listed twice: {twice[:5]}"
