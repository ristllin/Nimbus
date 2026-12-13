"""Host tier for the engine-2 forms of the hardware legs (lane E2-Z67b): the kit logic a fake makes testable."""

from __future__ import annotations

import json
import re
import signal
import time
from types import SimpleNamespace

import pytest

import e2_kit as k
from mock_llm import NOTE_CALL_MODEL, NOTE_FINAL, note_call_answer, offered_tools
from nsn import notifier_first

pytestmark = pytest.mark.host


def _result(text, error=False):
    return {"jsonrpc": "2.0", "id": 1, "result": {"content": [{"type": "text", "text": text}], "isError": error}}


def test_write_file_call_is_engine_twos_write_file():
    body = json.loads(k.write_file_call("l19", "shot.png", "content x"))
    assert body["method"] == "tools/call" and body["params"]["name"] == "write_file"
    assert body["params"]["arguments"] == {"path": "l19/shot.png", "content": "content x", "if_exists": "replace"}
    assert "if_exists" not in json.loads(k.write_file_call("a", "b", "c", replace=False))["params"]["arguments"]


def test_wrote_reads_only_a_stored_file_as_written():
    assert k.wrote(_result("wrote l19/shot.png size=9 sha8=0a1b2c3d; new file"))
    assert not k.wrote(_result("no file store (no memory card is answering)", error=True))
    assert not k.wrote(_result("unknown tool: artifact.save. Callable tools: note, read_file", error=True))
    assert not k.wrote({"jsonrpc": "2.0", "id": 1, "error": {"code": -32001, "message": "wrote nothing"}})
    assert k.tool_result({"error": {"message": "m"}}) == (True, "m")


@pytest.mark.parametrize("host", ["anthropic", "openai"])
def test_head_fake_on_engine_two_is_the_heads_own_terminal_answer(host):
    api, body = k.head_fake("2", host, 3_000_000)
    doc = json.loads(body)
    assert api == k.HEAD_HOSTS[host]
    if host == "openai":  # the Responses codec's checks (plain_wire_openai.cpp parseBody, stopOf)
        assert doc["object"] == "response" and doc["status"] == "completed"
        assert doc["output"][0]["type"] == "message" and doc["output"][0]["content"][0]["type"] == "output_text"
    else:  # the Messages codec's checks (plain_wire_anthropic.cpp parseBody)
        assert doc["type"] == "message" and doc["role"] == "assistant" and doc["stop_reason"] == "end_turn"
        assert all(b["type"] != "tool_use" for b in doc["content"])
    assert doc["usage"]["input_tokens"] == 3_000_000
    assert " " not in body  # one console argument after the status


def test_head_fake_on_engine_one_is_the_old_orch_turn_and_anthropic_only():
    api, body = k.head_fake("1", "anthropic", 200000)
    assert api == "api.anthropic.com" and json.loads(body)["content"][0]["name"] == "orch_turn"
    assert k.head_fake("1", "openai", 1) is None
    assert k.head_fake("2", "mistral", 1) is None
    assert k.head_fake("2", "custom", 1) is None


def test_held_note_ids_are_one_persons_pending_rows():
    page = {
        "items": [
            {"id": "note-918001/p1", "state": "pending"},
            {"id": "note-918001/p12", "state": "pending"},
            {"id": "note-9180011/p1", "state": "pending"},
            {"id": "note-918002/p1", "state": "pending"},
            {"id": "note-p3", "state": "pending"},
            {"id": "pin-x", "state": "active"},
            "not a row",
        ]
    }
    assert k.held_note_ids(page, "918001") == ["note-918001/p1", "note-918001/p12"]
    assert k.held_note_ids({}, "918001") == []


def test_turn_log_calls_reads_the_call_lines_by_name():
    log = "\n".join(
        [
            "Engine 2 turn log, turn 7.",
            "q10 u message via serial: CALL the device.log tool now",
            'q11 c device_log {"scan_kb":64,"lines":60} [c1]',
            "q12 r ok rcpt [c1] 900 B: device log 64 KB scanned",
            'q13 c note {"op":"set"} [c2]',
            "q14 a round 2 (final): it says device_log ran",
        ]
    )
    assert k.turn_log_calls(log, ("device.log", "device_log")) == ['q11 c device_log {"scan_kb":64,"lines":60} [c1]']
    assert k.turn_log_calls(log, ("web_search",)) == []


@pytest.mark.skipif(not hasattr(signal, "setitimer"), reason="no interval timer on this host")
def test_leg_alarm_cuts_a_hung_leg_and_puts_the_handler_back():
    before = signal.getsignal(signal.SIGALRM)
    with pytest.raises(k.LegBoundExceeded, match="its own bound"):
        with k.leg_alarm(0.2, "leg"):
            time.sleep(5.0)
    assert signal.getsignal(signal.SIGALRM) == before
    with k.leg_alarm(5.0, "quick leg"):
        pass
    assert signal.getitimer(signal.ITIMER_REAL)[0] == 0.0


class _FakeConsole:
    """STATUS and MODE as the device answers them."""

    def __init__(self, mode, lan_only=False):
        self.mode, self.lan_only, self.switches = mode, lan_only, []

    def status(self):
        return re.match(r"STATUS mode=(?P<mode>\d)", f"STATUS mode={self.mode}")

    def ensure_mode(self, m):
        self.switches.append(m)
        self.mode = m


def test_notifier_first_switches_an_orchestrator_board_and_says_what_to_put_back():
    dev = _FakeConsole(1)
    assert notifier_first(dev, env={}) == 1 and dev.mode == 0 and dev.switches == [0]
    dev = _FakeConsole(0)
    assert notifier_first(dev, env={}) is None and dev.switches == []
    for dev, env in ((_FakeConsole(1, lan_only=True), {}), (_FakeConsole(1), {"NIMBUS_HIL_NO_BLE": "1"})):
        assert notifier_first(dev, env=env) is None and dev.switches == []


def test_the_mock_calls_note_once_then_answers():
    args = {"op": "set", "key": "l18-x", "value": "v", "pin": True}
    content, calls = note_call_answer({"messages": [{"role": "user", "content": "remember"}]}, args)
    assert content == "" and calls[0]["function"]["name"] == "note"
    assert json.loads(calls[0]["function"]["arguments"]) == args
    after = {"messages": [{"role": "user"}, {"role": "assistant"}, {"role": "tool", "content": "saved"}]}
    assert note_call_answer(after, args) == (NOTE_FINAL, None)
    assert note_call_answer({"messages": []}, None) == (NOTE_FINAL, None)
    assert offered_tools({"tools": [{"function": {"name": "note"}}, {"type": "function"}]}) == ["note", ""]
    assert NOTE_CALL_MODEL.startswith("mock-")


def test_post_past_busy_retries_only_the_busy_answer_and_stops_at_its_budget():
    from e2_kit import post_past_busy

    class R:
        def __init__(self, code):
            self.status_code = code

    now = [0.0]
    codes = [503, 503, 200]
    calls = []

    def post(url, data, timeout):
        calls.append((url, data, timeout))
        return R(codes.pop(0))

    tick = (lambda: now[0], lambda s: now.__setitem__(0, now[0] + s))
    r = post_past_busy(post, "u", {"a": 1}, timer=tick)
    assert r.status_code == 200 and len(calls) == 3
    # Another error is returned at once, never retried.
    calls.clear()
    codes[:] = [400, 200]
    assert post_past_busy(post, "u", {}, timer=(lambda: now[0], lambda s: None)).status_code == 400
    assert len(calls) == 1
    # Busy past the budget: the last busy answer comes back after about budget / pause tries.
    now[0] = 0.0
    calls.clear()
    codes[:] = [503] * 100
    r = post_past_busy(post, "u", {}, budget=2.0, timer=tick)
    assert r.status_code == 503 and len(calls) == 5


def test_the_mock_answers_the_custom_verify_probe_and_serves_a_window():
    from mock_llm import MOCK_WINDOW, tool_probe_answer

    probe = {
        "model": "mock-note-call",
        "tool_choice": "required",
        "tools": [{"type": "function", "function": {"name": "probe_fn", "parameters": {"type": "object"}}}],
    }
    calls = tool_probe_answer(probe)
    assert calls and calls[0]["function"]["name"] == "probe_fn"
    # A turn's request (tools offered, no required choice) is never taken for the probe.
    assert tool_probe_answer({"tools": probe["tools"] * 3}) is None
    assert tool_probe_answer({"tool_choice": "required", "tools": probe["tools"] * 2}) is None
    assert MOCK_WINDOW >= 12000  # kCustomToolsMinWindow (lib/harness/include/nimbus/harness/plain/head_slot.h)


def test_the_mock_counts_only_this_turns_tool_results():
    from mock_llm import answered_this_turn, note_call_answer, scripted_call_answer

    history = [
        {"role": "user", "content": "earlier"},
        {"role": "assistant", "content": None},
        {"role": "tool", "content": "saved, pinned"},
        {"role": "assistant", "content": "Noted."},
    ]
    round1 = {"messages": history + [{"role": "user", "content": "please remember"}]}
    round2 = {
        "messages": round1["messages"] + [{"role": "assistant", "content": None}, {"role": "tool", "content": "saved"}]
    }
    assert not answered_this_turn(round1) and answered_this_turn(round2)
    assert note_call_answer(round1, {"op": "set", "key": "k"})[1]  # an earlier turn's result: call again
    assert note_call_answer(round2, {"op": "set", "key": "k"})[1] is None  # this turn's result: the final reply
    assert (
        scripted_call_answer(round1, ("device_control", {"action": {}}))[1][0]["function"]["name"] == "device_control"
    )
    assert scripted_call_answer(round2, ("device_control", {}))[1] is None


def test_turn_log_calls_reads_a_call_made_through_more():
    from e2_kit import turn_log_calls

    log = (
        'q76 c more {"name":"device_log","args":{"scan_kb":64,"lines":60}} [call_b3]\n'
        'q77 r ok bulk [call_b3] 4073 B\n'
        'q80 c more {"group":"device"} [call_c1]\n'
    )
    got = turn_log_calls(log, ("device.log", "device_log"))
    assert len(got) == 1 and got[0].startswith("q76 c more")
    assert turn_log_calls(log, ("view",)) == []


def test_get_past_busy_asks_again_while_the_page_is_prepared():
    from e2_kit import get_past_busy

    class R:
        def __init__(self, code, retry=None, headers=True):
            self.status_code = code
            if headers:
                self.headers = {"Retry-After": retry} if retry else {}

    now = [0.0]
    tick = (lambda: now[0], lambda s: now.__setitem__(0, now[0] + s))
    answers = [R(503, "1"), R(503, "1"), R(200)]
    assert get_past_busy(lambda *a, **k: answers.pop(0), "/api/lastturn", timer=tick).status_code == 200
    # A 503 with no Retry-After (another page, a turn running) is returned at once.
    answers[:] = [R(503), R(200)]
    assert get_past_busy(lambda *a, **k: answers.pop(0), "/api/trace", timer=tick).status_code == 503

    # bench_driver's Reply has no headers: asked again on a 503 within the budget, then returned.
    class Reply:
        def __init__(self, code):
            self.code = code

    answers2 = [Reply(503)] * 100
    now[0] = 0.0
    assert get_past_busy(lambda *a, **k: answers2.pop(0), "/api/lastturn", budget=3.0, timer=tick).code == 503


def test_a_summary_request_is_not_the_turns_request():
    """Lane E2-Z67d: after a /clear the summarizer's request (tx::kFacts frame, no tools) reaches the head first; the
    legs that judge a turn's request leave it out."""
    import mock_llm as m

    summary = SimpleNamespace(json={"messages": [{"role": "user", "content": m.SUMMARY_FRAME + "\nF1 ..."}]})
    turn = SimpleNamespace(
        json={"messages": [{"role": "system", "content": "You are"}], "tools": [{"type": "function"}]}
    )
    assert m.is_summary_request(summary.json) and not m.is_summary_request(turn.json)
    assert m.turn_requests([summary, turn]) == [turn]


def test_txdrop_answer_is_read_as_numbers_and_a_refusal_raises():
    """Lane E2-Z77: the TXDROP line as the console prints it; a refusal is never read as a drop."""
    import e2_kit

    d = e2_kit.parse_txdrop(
        "TXDROP web card folders=3 files=12 bytes=81920 failed=0 flash folders=0 files=0 bytes=0 failed=1 restart needed"
    )
    assert (d["chat"], d["cfold"], d["cfiles"], d["cbytes"], d["failed"]) == ("web", 3, 12, 81920, 1)
    for bad in ("TXDROP ERR a turn is running", "TXDROP ERR bad chat key", ""):
        with pytest.raises(ValueError):
            e2_kit.parse_txdrop(bad)
