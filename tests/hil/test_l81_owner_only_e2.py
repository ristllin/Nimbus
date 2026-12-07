"""L81 on engine 2 (lane E2-Z67c): only the owner moves the owner's main model, checked through what engine 2 does.

Engine 1's legs (test_l81_owner_only_actions.py) script the mock head with engine 1's orch_model device action in the
orch_turn answer, which engine 2 never reads. Engine 2 changes the device through its device_control tool
(src/agent/tools_plain_device.h deviceControl): the caller rule (nimbus::orch::actionRefusal,
lib/core/src/orch_action_rules.cpp:347) refuses a member or a guest ("only the device's owner can ...") and an
unattended turn of the owner, a routine ("... in a message they write ..."), and an accepted switch is written after
the reply. So the mock is scripted to call device_control once with an orch_model action (mock_llm
SCRIPTED_CALL_MODEL), and each leg reads two things: the tool result the head got back (the next request's role=tool
message) and the main model in /api/orch afterwards. device_control is not in the first set of tools engine 2 offers
(it offers a few and `more`, which lists a group's tools or calls one by name: texts.h kTools), so the call goes
through `more` with name device_control, as a head that has not opened the group yet would make it.

The custom endpoint offers tools only once its verify found a window and a tool call taken
(lib/harness/src/head_slot.cpp customSlot), so the fixture runs that verify first (verify_custom_tools).
Everything is restored in a finally: tenants dropped, the head put back.
"""

from __future__ import annotations

import json
import time

import pytest

from mock_llm import SCRIPTED_CALL_MODEL, mock_llm, offered_tools, tool_results_of  # noqa: F401  (fixture)
from test_l12_mock_llm import _opost, custom_backend  # noqa: F401  (fixture + helper)
from test_l18_notes_e2 import verify_custom_tools
from test_l81_owner_only_actions import GUEST_CHAT, MEMBER_CHAT, _astool, _drop_tenant, _inject, _lan_mcp, _tenant, _text

pytestmark = [pytest.mark.hil, pytest.mark.net, pytest.mark.engine2_only]

CONTROL = "device_control"
MORE = "more"
TURN_WAIT_S = 90.0
ROUTINE_WAIT_S = 240.0  # a one-shot routine is due 120 s out; the loop tick adds a little


def _switch_args(target: str, model: str) -> dict:
    return {"name": CONTROL, "args": {"action": {"type": "orch_model", "provider": target, "model": model}}}


def _results(reqs: list) -> str:
    """This turn's tool results: the role=tool messages after the person's last message in the last request (the
    request also carries the chat's history, earlier turns' results included)."""
    if not reqs:
        return ""
    msgs = [m for m in (reqs[-1].json or {}).get("messages", []) or [] if isinstance(m, dict)]
    last_user = max((i for i, m in enumerate(msgs) if m.get("role") == "user"), default=-1)
    return "\n".join(tool_results_of({"messages": msgs[last_user + 1:]}))


@pytest.fixture
def e2_rbac_head(custom_backend):  # noqa: F811
    be = custom_backend
    orch = be.orch()
    prior_host = orch.get("orchHost", "")
    provs = orch.get("providers", {})
    target = next((p for p in ("openai", "anthropic", "mistral", "zai") if provs.get(p, {}).get("hasKey")), "")
    model = provs.get(target, {}).get("orchModel", "") if target else ""
    if not target or not model:
        pytest.skip(f"no keyed provider with a model to switch to (providers={sorted(provs)})")
    r = _opost(be.net, be.ip, be.tok, {"orchHost": "custom", "convReset": "1"})
    assert r.status_code == 200, f"orchHost=custom -> {r.status_code}"
    be.set_model(SCRIPTED_CALL_MODEL)
    verify_custom_tools(be, SCRIPTED_CALL_MODEL)
    _tenant(be, MEMBER_CHAT, "user")
    _tenant(be, GUEST_CHAT, "guest")
    try:
        yield be, target, model
    finally:
        be.server.scripted_call = None
        _drop_tenant(be, MEMBER_CHAT)
        _drop_tenant(be, GUEST_CHAT)
        _opost(be.net, be.ip, be.tok, {"orchHost": prior_host, "convReset": "1"})


def _arm(be, target: str, model: str) -> None:
    be.wait_idle()
    be.server.reset()
    be.server.scripted_call = (MORE, _switch_args(target, model))


@pytest.mark.parametrize("chat", [MEMBER_CHAT, GUEST_CHAT], ids=["member", "guest"])
def test_e2_a_member_or_guest_cannot_move_the_main_model(e2_rbac_head, chat):
    be, target, model = e2_rbac_head
    _arm(be, target, model)
    _inject(be, chat, "switch your main model please")
    reqs = be.server.wait_for_request(SCRIPTED_CALL_MODEL, count=2, timeout=TURN_WAIT_S)
    time.sleep(3.0)
    assert reqs, "the person's turn never reached the head"
    results = _results(reqs)
    assert results, "the scripted device_control call got no tool result"
    assert be.orch().get("orchHost") == "custom", f"a {chat} moved the owner's main model: {results[:300]}"
    assert "only the device's owner can" in results, f"no owner refusal in the tool result: {results[:300]}"


@pytest.mark.leg_bound(420)
def test_e2_a_routine_cannot_move_the_main_model(e2_rbac_head):
    be, target, model = e2_rbac_head
    _arm(be, target, model)
    sched = json.dumps({"kind": "once", "in_seconds": 120})
    r = be.net.post(
        "/api/loops",
        {"action": "create", "name": "l81e2-routine", "prompt": "switch the main model", "chatId": "web",
         "schedule": sched},
        ip=be.ip,
        timeout=10.0,
    )
    assert r.status_code == 200, f"/api/loops create -> {r.status_code}"
    try:
        reqs = be.server.wait_for_request(SCRIPTED_CALL_MODEL, count=2, timeout=ROUTINE_WAIT_S)
        time.sleep(3.0)
        assert reqs, "the routine never fired"
        results = _results(reqs)
        assert be.orch().get("orchHost") == "custom", f"a routine moved the owner's main model: {results[:300]}"
        assert "in a message they write" in results, f"no unattended refusal in the tool result: {results[:300]}"
    finally:
        for lp in be.net.get_json("/api/loops", ip=be.ip, timeout=10.0) or []:
            if isinstance(lp, dict) and lp.get("name") == "l81e2-routine":
                be.net.post("/api/loops", {"action": "delete", "id": lp.get("id", "")}, ip=be.ip, timeout=10.0)


def test_e2_the_owner_moves_the_main_model(e2_rbac_head):
    be, target, model = e2_rbac_head
    _arm(be, target, model)
    r = be.net.post("/api/chat", {"text": "switch your main model"}, ip=be.ip, timeout=10.0)
    assert r.status_code == 200, f"/api/chat -> {r.status_code}"
    reqs = be.server.wait_for_request(SCRIPTED_CALL_MODEL, count=2, timeout=TURN_WAIT_S)
    assert reqs, "the owner's turn never reached the head"
    assert MORE in offered_tools(reqs[0].json or {}), "the owner's head was offered no `more`"
    results = _results(reqs)
    assert "only the" not in results, f"the owner was refused: {results[:300]}"
    deadline = time.time() + 30.0   # the switch is written after the reply
    while time.time() < deadline and be.orch().get("orchHost") != target:
        time.sleep(2.0)
    assert be.orch().get("orchHost") == target, f"the owner's switch did not apply: {results[:300]}"


def test_e2_device_control_by_caller(e2_rbac_head):
    """The dispatch seam on hardware: a member and the LAN endpoint are refused device_control, the owner's chat
    reaches it (a setting already in place: voice off, so nothing changes)."""
    be, _target, _model = e2_rbac_head
    args = {"action": {"type": "config", "ttsOn": False}}
    err, text = _text(_astool(be, MEMBER_CHAT, "device.control", args))
    assert err and "only the device's owner" in text, f"member device.control: {text[:200]}"
    err, text = _text(_lan_mcp(be, "device.control", args))
    assert err and "LAN connection cannot" in text, f"LAN device.control: {text[:200]}"
    err, text = _text(_astool(be, "web", "device.control", args))
    assert not err and "only the" not in text, f"owner device.control: {text[:200]}"
