"""L18 on engine 2 (lane E2-Z67b): one tenant's notes never reach another tenant.

Engine 2 keeps memory as notes, per person (lib/core/src/orch_notes.cpp): a note runs only when a person's own
message started the turn (Origin::Attended, src/agent/tools_plain.cpp:87-91); the test route /api/test/astool
starts none, so test_l18_multitenant.py's memory legs are engine 1's (their skip names this file). Here each
tenant writes from its own message: TGINJECT from the tenant's chat (the L81 helper), the head on the LAN mock,
scripted to call the note tool once (mock_llm.NOTE_CALL_MODEL). The proof is read where it matters, in the
requests the head received: a pinned note rides every request of its owner (orch_notes.cpp kSavedPinned, the
pinned block, Notebook::pinnedBlock) and must never appear in another tenant's request.

  1. Alice's note is saved (the tool result says so), rides Alice's next request, and is in none of Bob's.
  2. Bob's turn asks to remove Alice's key: it reaches only Bob's own notes; Alice's next request still has it.
  3. Revoked, Alice gets no turn at all (noAccess, src/agent/orchestrator_plain.cpp:863); restored, her note is
     back in her request.

The module leaves nothing: Alice's note is removed by her own turn, and every held note of the three synthetic
chats on the Rules page (GET /api/prefs rows "note-<chat>/p<n>", src/agent/tools_plain_skills.cpp:41-86) is
removed, the synthetic entries earlier runs of test_l18_multitenant.py left on 918001 included.

Markers: ``hil`` + ``net`` (serial for TGINJECT and the mock fixture). The test build and the LAN mock.
"""

from __future__ import annotations

import json
import re
import time
import uuid

import pytest

from e2_kit import held_note_ids
from mock_llm import NOTE_CALL_MODEL, mock_llm, offered_tools, tool_probe_answer  # noqa: F401  (mock_llm is a fixture)
from test_l12_mock_llm import _opost, custom_backend  # noqa: F401  (fixture + helper)
from test_l81_owner_only_actions import _drop_tenant, _inject, _tenant

pytestmark = [pytest.mark.hil, pytest.mark.net, pytest.mark.engine2_only]

ALICE = "918001"  # the chats of test_l18_multitenant.py: their held entries are cleared here too
BOB = "918002"
CARLA = "918003"
TURN_WAIT_S = 90.0


def _clear_held(be, chat: str) -> int:
    """Remove every held note of `chat` from the Rules page; how many were sent."""
    ids = held_note_ids(be.net.get_json("/api/prefs", ip=be.ip, timeout=10.0), chat)
    for i in ids:
        be.net.post("/api/prefs", {"action": "remove", "id": i}, ip=be.ip, timeout=10.0)
    return len(ids)


def _turn(be, chat: str, text: str, note: "dict | None") -> list:
    """One message from `chat`; the requests the head received for it (the note call scripted, or none)."""
    be.wait_idle()
    be.server.reset()
    be.server.note_call = note
    _inject(be, chat, text)
    want = 2 if note else 1
    got = be.server.wait_for_turn_requests(NOTE_CALL_MODEL, count=want, timeout=TURN_WAIT_S)
    time.sleep(3.0)  # the turn closes before the next one starts
    return got


def _bodies(reqs: list) -> str:
    return "\n".join(r.body.decode("utf-8", "replace") for r in reqs)


def _system_text(reqs: list) -> str:
    return "\n".join(
        str(m.get("content")) for r in reqs[:1] for m in r.messages if isinstance(m, dict) and m.get("role") == "system"
    )


def _tool_results(reqs: list) -> str:
    return "\n".join(
        json.dumps(m.get("content"))
        for r in reqs
        for m in r.messages
        if isinstance(m, dict) and m.get("role") == "tool"
    )


def verify_custom_tools(be, model: str) -> None:
    """Engine 2 offers a custom endpoint tools only once its verify found a window and a tool call taken
    (lib/harness/src/head_slot.cpp customSlot, src/agent/provider_verify.cpp runCustomVerify); run it now
    (POST /api/verify provider=custom; 409 while another check runs) and wait for the mock to see its probe."""
    deadline = time.time() + 60.0
    while True:
        r = be.net.post("/api/verify", {"provider": "custom"}, ip=be.ip, timeout=10.0)
        if r.status_code == 200 or time.time() > deadline:
            break
        time.sleep(2.0)
    assert r.status_code == 200, f"verify custom -> {r.status_code}"
    probes = [q for q in be.server.wait_for_request(model, count=1, timeout=60.0) if tool_probe(q)]
    assert probes, "the custom endpoint's verify never sent its tool probe"
    time.sleep(3.0)  # the verdict is stored after the probe's answer


def _drop_stale_notes(be) -> None:
    """Remove pinned l18-* notes an earlier run left on Alice's shelf (her pinned notes ride her system text): a full
    shelf would turn this run's pin into an unpinned note and the first leg would fail for that."""
    for chat in (ALICE, BOB):
        stale = sorted(set(re.findall(r"\b(l18-[0-9a-f]{8}):", _system_text(_turn(be, chat, "hello", None)))))
        for k in stale:
            _turn(be, chat, "forget that note", {"op": "remove", "key": k})


def tool_probe(q) -> bool:
    return tool_probe_answer(q.json or {}) is not None


@pytest.fixture(scope="module")
def notes_head(custom_backend):  # noqa: F811
    be = custom_backend
    prior = be.orch().get("orchHost", "")
    r = _opost(be.net, be.ip, be.tok, {"orchHost": "custom", "convReset": "1"})
    assert r.status_code == 200, f"orchHost=custom -> {r.status_code}"
    be.set_model(NOTE_CALL_MODEL)
    verify_custom_tools(be, NOTE_CALL_MODEL)
    for chat in (ALICE, BOB, CARLA):
        _tenant(be, chat, "user")
    _drop_stale_notes(be)
    key = "l18-" + uuid.uuid4().hex[:8]
    secret = f"L18 locker code {uuid.uuid4().hex[:10].upper()}"
    try:
        yield be, key, secret
    finally:
        try:
            _tenant(be, ALICE, "user")
            _turn(be, ALICE, "forget the locker code", {"op": "remove", "key": key})
        finally:
            for chat in (ALICE, BOB, CARLA):
                _clear_held(be, chat)
                _drop_tenant(be, chat)
            be.server.note_call = None
            _opost(be.net, be.ip, be.tok, {"orchHost": prior, "convReset": "1"})


def test_e2_a_note_reaches_only_its_own_tenants_requests(notes_head, tmp_path):
    be, key, secret = notes_head
    reqs = _turn(be, ALICE, "please remember my locker code", {"op": "set", "key": key, "value": secret, "pin": True})
    (tmp_path / "note-turn.txt").write_text(_bodies(reqs))
    assert reqs, "Alice's message never reached the head"
    assert "note" in offered_tools(reqs[0].json or {}), (
        f"the head was offered no note tool: {offered_tools(reqs[0].json or {})}"
    )
    assert "saved" in _tool_results(reqs), f"Alice's note was not saved: {_tool_results(reqs)[:300]}"
    mine = _turn(be, ALICE, "hello again", None)
    (tmp_path / "next-turn.txt").write_text(_bodies(mine))
    assert secret in _bodies(mine), (
        f"Alice's pinned note is not in her own next request (the negatives would be vacuous); the note call "
        f"answered: {_tool_results(reqs)[:300]}; her next request's system text: {_system_text(mine)[:600]}"
    )
    theirs = _turn(be, BOB, "what do you know about lockers?", None)
    assert theirs, "Bob's message never reached the head"
    assert secret not in _bodies(theirs), "LEAK: Alice's note reached Bob's request"


def test_e2_another_tenant_cannot_remove_a_note(notes_head):
    be, key, secret = notes_head
    bob = _turn(be, BOB, "forget the locker code", {"op": "remove", "key": key})
    assert bob, "Bob's message never reached the head"
    assert secret not in _bodies(bob), "LEAK: Alice's note reached Bob's request"
    mine = _turn(be, ALICE, "hello", None)
    assert secret in _bodies(mine), "Bob's remove reached Alice's note"


def test_e2_a_revoked_tenant_gets_no_turn_and_keeps_its_notes(notes_head):
    be, _key, secret = notes_head
    _tenant(be, ALICE, "unknown")
    try:
        assert not _turn(be, ALICE, "are you there?", None), "a revoked tenant's message reached the head"
    finally:
        _tenant(be, ALICE, "user")
    back = _turn(be, ALICE, "hello", None)
    assert back, "the tenant's first message after its role came back never reached the head"
    assert secret in _bodies(back), "restoring the role lost the tenant's note"
