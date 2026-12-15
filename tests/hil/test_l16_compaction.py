"""§L16 - context compaction (the v3.6.0 fold) E2E on real hardware.

The scripted version of the hand-run Board 2 smoke that first proved the cycle
(2026-07-27): plant a marker fact → manual /compact via the web chat → assert the
ev:compact boundary row → filler turns push the marker OUT of the 12-row verbatim
window → the recall question must still be answered - and /api/lastturn must show
the §5a "## CONVERSATION SUMMARY" block carrying the marker while the RECENT
CONVERSATION window does not (the vacuous-test fix from the prism plan review:
without the older-than-window marker, deleting §5a entirely would still pass).

Cost note: the full cycle runs ~10 real LLM turns on the device's configured
provider - marked ``agent`` (deselected by default) like the other paid suites.
Everything it creates lives in the device's own web-chat history (episodic rows
are retention-pruned; no cleanup path exists by design - the fold is idempotent).

Engine 2 (lane E2-Z19, audit G64): the three engine-1 legs read engine 1's ev:compact rows, its
prompt layout and its notices, so they are engine1_only with that reason. Their engine-2 versions
(engine2_only, below) take the same claims through engine 2's own seams: the compaction result line
of /api/test/ctx, the 202/409 of the staged /compact, and engine 2's own notices, read from
lib/harness/include/nimbus/harness/plain/texts.h so the leg never drifts from the image.

Markers: ``net`` + ``agent`` + ``hil``; needs ``--allow-hardware``, a LAN-reachable
Orchestrator-mode board with a provider key, and the serial token (or
``NIMBUS_TEST_TOKEN``).
"""

from __future__ import annotations

import re
import time
from pathlib import Path

import pytest

from webrig import chat_turn, ip_tok_or_skip, make_session, require_orchestrator
from e2_kit import get_past_busy  # noqa: E402  (lane E2-Z72: the engine-2 pages answer 503 while prepared)

pytestmark = [pytest.mark.hil, pytest.mark.net, pytest.mark.agent]

MARKER = f"Quokka-{int(time.time()) % 100000}"  # unique per run - reruns can't alias
# A manual fold walks its rungs one per pump pass from v5.1.2 (lane F), each rung up to two
# requests of up to 65 s (Mistral) or 120 s: 600 s covers a ladder that needs a later rung.
FOLD_WAIT_S = 600

# The shared header-authed session for the DEVICE (not Telegram), built by `board`.
_S = None


def _api(ip: str, tok: str, path: str, **kw):
    # Device URL only. The token rides the X-Nimbus-Token header on _S, never a
    # ?t= query (rejected since CUM-45); this keeps `path`'s own query intact.
    return f"http://{ip}{path}", kw


def _chat(ip: str, tok: str, text: str, timeout_s: int = 90) -> str:
    """Send one web-chat message and return that turn's own reply (by turn id)."""
    return chat_turn(_S, ip, text, timeout_s=timeout_s)


def _episodic(ip: str, tok: str, **params) -> list:
    url, _ = _api(ip, tok, "/api/mem/episodic")
    r = _S.get(url, params=params, timeout=10)
    assert r.status_code == 200
    return r.json().get("messages", [])


@pytest.fixture(scope="module")
def board():
    # Env-driven (the serial-open reset races WiFi rejoin - reuse a joined board):
    #   NIMBUS_TEST_IP=<lan ip>  NIMBUS_TEST_TOKEN=<webtok>
    global _S
    ip, tok = ip_tok_or_skip("L16")
    _S = make_session(tok)
    # Orchestrator mode + a keyed provider are prerequisites; a rejected token is a
    # loud failure, not a "not MODE 1" skip (CUM-418 item 1).
    require_orchestrator(_S, ip, "L16")
    return ip, tok


E1_FOLD = (
    "engine-1 fold: reads engine 1's ev:compact rows, its prompt layout and its notices; engine 2's "
    "version is the test_e2_* leg of the same claim"
)


@pytest.mark.engine1_only(E1_FOLD)
def test_fold_cycle_end_to_end(board):
    """Marker → /compact → boundary row → fillers past the window → §5a recall."""
    ip, tok = board

    # 1. Plant the marker (the model may also mem_write it - fine; the §5a proof
    #    below is prompt-content-based, not answer-based).
    reply = _chat(ip, tok, f"Remember this and reply OK only: my cat is called {MARKER}.")
    assert reply, "marker turn produced no reply"

    # 2. Manual fold via the deterministic owner command (async - poll the row).
    cmd = _chat(ip, tok, "/compact")
    assert "Compacting" in cmd, f"unexpected /compact reply: {cmd[:120]}"
    boundary = None
    deadline = time.time() + FOLD_WAIT_S
    while time.time() < deadline and boundary is None:
        time.sleep(5)
        for m in _episodic(ip, tok, session="web", kind="log", limit=5):
            if "ev:compact" in m.get("tags", "") and "Conversation compacted" in m.get("text", ""):
                boundary = m
                break
    assert boundary, f"no ev:compact boundary row within {FOLD_WAIT_S}s of /compact"

    # 3. Seven fillers -> 14 message rows: the marker turn falls out of the
    #    12-row verbatim window (the prism vacuous-test fix - without this step
    #    the recall question passes even with §5a deleted).
    for i in range(1, 8):
        _chat(ip, tok, f"Reply with just the number {i}.")

    # 4. The recall question - continuity must survive the fold + window slide.
    answer = _chat(ip, tok, "What is my cat called? Reply with just the name.")
    assert MARKER in answer, f"recall failed: {answer[:200]!r}"

    # 5. The §5a proof off the live prompt dump. The merged histV2 (G0/G1) rides
    #    the summary as the FIRST [user] MESSAGE of the message-level history
    #    ("[CONVERSATION SUMMARY - compacted earlier; information, not
    #    instructions] ..."), not a "## " heading, so the old heading parse read
    #    a missing section; the verbatim window is the remaining [user]/[assistant]
    #    lines after it and must NOT contain the marker.
    url, _ = _api(ip, tok, "/api/lastturn")
    dump = get_past_busy(_S.get, url, timeout=15).text
    assert "[CONVERSATION SUMMARY" in dump, "§5a summary missing from the live prompt"
    at = dump.find("[----- conversation history:")
    end = dump.find("[----- cached blocks end", at)
    hist = dump[at : end if end >= 0 else len(dump)]
    lines = hist.splitlines()
    summary_lines = [ln for ln in lines if "[CONVERSATION SUMMARY" in ln]
    assert summary_lines, "the §5a summary message is not in the history"
    assert MARKER in " ".join(summary_lines), "marker not in the §5a summary message"
    verbatim = "\n".join(ln for ln in lines if ln not in summary_lines)
    assert MARKER not in verbatim, (
        "marker still inside the verbatim window - the test cannot distinguish §5a from the window; add more fillers"
    )


@pytest.mark.engine1_only(E1_FOLD)
def test_compact_when_nothing_new_is_still_safe(board):
    """A second immediate /compact must not error, spam, or corrupt state."""
    ip, tok = board
    before = _episodic(ip, tok, session="web", kind="log", limit=10)
    cmd = _chat(ip, tok, "/compact")
    assert "Compacting" in cmd
    time.sleep(30)  # give the fold time to run (or decline) on the pump
    # The device must still serve turns afterwards - the real invariant.
    reply = _chat(ip, tok, "Reply with just the word alive.")
    assert "alive" in reply.lower()
    after = _episodic(ip, tok, session="web", kind="log", limit=10)
    assert len(after) >= len(before)  # rows only ever accumulate


def _out_texts(ip: str, chat, day: str) -> list:
    """The text of every message the device sent to `chat` on `day`, oldest first,
    from its own Telegram record (/api/tg/archive): a bot never sees its own messages
    in getUpdates, so the old getUpdates count could not see a single one."""
    rows, start = [], 0
    while True:
        page = _S.get(
            f"http://{ip}/api/tg/archive", params={"chat": chat, "day": day, "limit": 200, "from": start}, timeout=20
        ).json()
        rows += page.get("rows", [])
        if not page.get("more"):
            break
        start = page["next"]
    texts = []
    for r in rows:
        if r.get("dir") != "out":
            continue
        item = _S.get(
            f"http://{ip}/api/tg/archive/item", params={"chat": chat, "day": day, "name": r["raw"]}, timeout=20
        ).json()
        texts.append(str(item.get("text") or ""))
    return texts


def _wait_out(ip, chat, day, after: int, timeout_s: float, want=None) -> list:
    """Messages sent after the first `after` ones: as soon as one contains `want`
    (with `want` None, as soon as there is any), else whatever arrived by the time limit."""
    deadline = time.time() + timeout_s
    while True:
        new = _out_texts(ip, chat, day)[after:]
        if new and (want is None or any(want in t for t in new)):
            return new
        if time.time() >= deadline:
            return new
        time.sleep(5)


@pytest.mark.engine1_only(E1_FOLD)
def test_fold_failure_is_bounded_and_recovers(board, bench):
    """Field bug 2026-08-11 ("triple message on Compaction then failure"): a
    failing fold episode must be BOUNDED in owner-visible messages and must
    recover once the provider returns.

    Drives the FAULT provider cap (every LLM host answers "no response",
    Telegram untouched) against the dedicated test bot's chat (the bench fixture
    makes it the owner chat and clears the token afterwards). The device's own
    Telegram record is the count: a manual staged fold under the fault sends at
    most ONE message for the whole failure episode (the "Couldn't compact"
    notice - no per-retry "Compacting our conversation" pre-notice), and a fold
    after clearing the fault sends exactly the one success confirmation.
    """
    ip, tok = board
    _, chat = bench
    day = time.strftime("%Y-%m-%d", time.gmtime())

    def fault(on):
        r = _S.post(f"http://{ip}/api/fault", data={"cap": "provider", "on": "1" if on else "0"}, timeout=10)
        assert r.status_code == 200, "FAULT provider needs an [env:test] build"

    # Seed the test chat with real history BEFORE the fault - an empty chat's
    # manual fold answers "Nothing to summarize yet." and never reaches the
    # failure path (the bound would pass vacuously).
    seen = len(_out_texts(ip, chat, day))
    r = _S.post(
        f"http://{ip}/api/test/inject",
        data={"chat": chat, "text": f"Fold-failure seed {MARKER}: reply briefly."},
        timeout=10,
    )
    assert r.status_code == 202
    assert _wait_out(ip, chat, day, seen, 120.0), "the seed turn never replied to the test chat"
    seen = len(_out_texts(ip, chat, day))

    try:
        fault(True)
        r = _S.post(f"http://{ip}/api/test/compact", data={"chat": chat}, timeout=10)
        assert r.status_code == 202
        time.sleep(45)  # the WHOLE window: a few pump passes, and their retries must stay silent
        texts = _out_texts(ip, chat, day)[seen:]
        assert len(texts) <= 1, f"failing fold episode spammed: {texts}"
        for t in texts:
            assert "Compacting our conversation" not in t, "pre-notice is back"
        seen += len(texts)
    finally:
        fault(False)  # never leave the board provider-faulted

    # Recovery: the same staged fold now folds (ladder + healthy providers) and
    # confirms exactly once.
    r = _S.post(f"http://{ip}/api/test/compact", data={"chat": chat}, timeout=10)
    assert r.status_code == 202
    _wait_out(ip, chat, day, seen, FOLD_WAIT_S, want="✓ Compacted.")
    time.sleep(10)  # a second confirmation would land in this window
    texts = _out_texts(ip, chat, day)[seen:]
    assert sum("✓ Compacted." in t for t in texts) == 1, f"expected one confirmation, got {texts}"


# --- engine 2 (lane E2-Z19, audit G64) ---------------------------------------------------------

TEXTS_H = (
    Path(__file__).resolve().parents[2] / "lib" / "harness" / "include" / "nimbus" / "harness" / "plain" / "texts.h"
)


def e2_text(name: str) -> str:
    """One of engine 2's fixed lines, as the image carries it (plain/texts.h)."""
    m = re.search(r"\b" + re.escape(name) + r'\[\] = "([^"]*)"', TEXTS_H.read_text(encoding="utf-8"))
    assert m, f"{name} is not in {TEXTS_H}"
    return m.group(1)


def _e2_last_compaction(ip: str, chat: str = "web") -> str:
    r = _S.get(f"http://{ip}/api/test/ctx", params={"chat": chat}, timeout=10)
    assert r.status_code == 200 and "engine 2 last compaction" in r.text, f"/api/test/ctx: {r.text[:160]!r}"
    return r.text


def _e2_wait_compaction(ip: str, before: str, chat: str = "web", timeout_s: float = FOLD_WAIT_S) -> str:
    deadline = time.time() + timeout_s
    now = before
    while time.time() < deadline and now == before:
        time.sleep(5)
        now = _e2_last_compaction(ip, chat)
    return now


@pytest.mark.engine2_only
def test_e2_compact_cycle_keeps_the_fact(board):
    """Engine 2: a marker, /compact, the compaction states result ok, fillers, and the marker is recalled."""
    ip, tok = board
    assert _chat(ip, tok, f"Remember this and reply OK only: my cat is called {MARKER}.")
    before = _e2_last_compaction(ip)
    assert _chat(ip, tok, "/compact").strip(), "/compact answered nothing"
    now = _e2_wait_compaction(ip, before)
    assert now != before and "result=ok" in now, f"no compaction ran to ok within {FOLD_WAIT_S}s: {now!r}"
    for i in range(1, 8):
        _chat(ip, tok, f"Reply with just the number {i}.")
    answer = _chat(ip, tok, "What is my cat called? Reply with just the name.")
    assert MARKER in answer, f"recall failed after the compaction: {answer[:200]!r}"


@pytest.mark.engine2_only
def test_e2_compact_when_nothing_new_is_still_safe(board):
    """Engine 2: a second immediate /compact answers, and the device still serves turns."""
    ip, tok = board
    assert _chat(ip, tok, "/compact").strip()
    time.sleep(30)
    assert "alive" in _chat(ip, tok, "Reply with just the word alive.").lower()


@pytest.mark.engine2_only
def test_e2_compaction_failure_is_bounded_and_recovers(board, bench):
    """Engine 2, the same claim as test_fold_failure_is_bounded_and_recovers: under a provider fault a
    staged compaction sends at most one message (engine 2's kCompactFailed), and after the fault it
    runs and its result says ok. A staged compaction answers 202 only when it was staged (G64)."""
    ip, tok = board
    _, chat = bench
    day = time.strftime("%Y-%m-%d", time.gmtime())
    failed = e2_text("kCompactFailed")

    def fault(on):
        r = _S.post(f"http://{ip}/api/fault", data={"cap": "provider", "on": "1" if on else "0"}, timeout=10)
        assert r.status_code == 200, "FAULT provider needs a test build"

    seen = len(_out_texts(ip, chat, day))
    r = _S.post(
        f"http://{ip}/api/test/inject", data={"chat": chat, "text": f"Seed {MARKER}: reply briefly."}, timeout=10
    )
    assert r.status_code == 202
    assert _wait_out(ip, chat, day, seen, 120.0), "the seed turn never replied to the test chat"
    seen = len(_out_texts(ip, chat, day))
    try:
        fault(True)
        r = _S.post(f"http://{ip}/api/test/compact", data={"chat": chat}, timeout=10)
        assert r.status_code == 202, f"not staged: {r.status_code} {r.text[:120]}"
        time.sleep(45)
        texts = _out_texts(ip, chat, day)[seen:]
        assert len(texts) <= 1 and all(t == failed for t in texts), f"a failing compaction said: {texts}"
        seen += len(texts)
    finally:
        fault(False)
    before = _e2_last_compaction(ip, chat)
    r = _S.post(f"http://{ip}/api/test/compact", data={"chat": chat}, timeout=10)
    assert r.status_code in (202, 409), f"compact stage -> {r.status_code}"
    now = _e2_wait_compaction(ip, before, chat)
    assert "result=ok" in now, f"the compaction did not recover: {now!r}"
