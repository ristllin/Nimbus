"""Host tier for L71's history reader (no board).

Since v4.6.1 /api/mem/episodic answers 503 busy when the card lock is held for more
than 150 ms, and the admission check answers a text/plain busy under the ballast. The
leg read either as an empty history, which lowered its id floor to nothing (every
earlier reply counted as this turn's) or emptied the re-read of a reply that had
landed. The reader now treats every busy answer as "retry".
"""

from __future__ import annotations

import json

import pytest

import test_l71_combined_starvation as l71

pytestmark = pytest.mark.host

ROWS = {
    "messages": [
        {"id": "m00000012", "role": "assistant", "kind": "message", "text": "the reply"},
        {"id": "m00000011", "role": "user", "kind": "message", "text": "the question"},
    ]
}


def _json(body: str):
    return lambda: json.loads(body)


def test_a_history_page_is_read():
    page = l71.history_page(200, _json(json.dumps(ROWS)))
    assert l71.assistant_rows(page) == {"m00000012": "the reply"}


def test_an_empty_history_is_a_page():
    assert l71.history_page(200, _json('{"messages":[]}')) == {"messages": []}


@pytest.mark.parametrize(
    "status,body",
    [
        (503, '{"error":"busy","message":"The device is busy right now. Try again in a few seconds."}'),
        (503, "busy"),  # the admission check's text/plain answer
        (200, "busy"),
        (200, '{"error":"busy"}'),  # no messages list: not a history page
        (401, '{"error":"auth"}'),
    ],
)
def test_a_busy_or_foreign_answer_is_never_an_empty_history(status, body):
    assert l71.history_page(status, _json(body)) is None


class _Net:
    """Answers each GET from a script of (status, body)."""

    def __init__(self, script):
        self.script, self.calls = list(script), 0

    def get(self, path, timeout=5.0):
        self.calls += 1
        status, body = self.script.pop(0) if len(self.script) > 1 else self.script[0]

        class R:
            status_code = status
            text = body

            @staticmethod
            def json():
                return json.loads(body)

        return R()


def test_replies_retry_a_busy_card_until_the_page_comes(monkeypatch):
    monkeypatch.setattr(l71.time, "sleep", lambda _s: None)
    net = _Net([(503, '{"error":"busy"}'), (503, "busy"), (200, json.dumps(ROWS))])
    assert l71._replies(net) == {"m00000012": "the reply"}
    assert net.calls == 3


def test_replies_fail_loudly_when_the_card_stays_busy(monkeypatch):
    clock = {"t": 0.0}
    monkeypatch.setattr(l71.time, "time", lambda: clock["t"])
    monkeypatch.setattr(l71.time, "sleep", lambda s: clock.__setitem__("t", clock["t"] + s))
    with pytest.raises(AssertionError, match="stayed busy"):
        l71._replies(_Net([(503, '{"error":"busy"}')]), budget_s=5.0)


# The 28 Oct RED, ruled on 1 Nov: an admitted turn squeezed during its request ends in an
# honest memory reply, and the leg accepts that. Loosening an exact match needs the
# counter-test: what it still catches.
@pytest.mark.parametrize(
    "reply,kind",
    [
        (l71.SHORT_REPLY, "refused"),
        (
            "That didn't finish - the device ran out of working memory for this request. "
            "Already done this turn: device_log. Nothing is still running; try a shorter question or wait a minute.",
            "memory",
        ),
        (
            "That didn't finish - the device could not finish sending its request (memory is tight). "
            "Your message was not answered.",
            "memory",
        ),
        ("The oldest line in this read is seq 89.", "served"),
        # Lane SNI: the bf40a3ed run's replies, read as served then. A failure notice for
        # any cause but memory is a failed turn.
        (
            "That didn't finish - anthropic could not be reached; openai and mistral also failed. "
            "Your message was not answered. Nothing is still running; ask again to retry.",
            "failed",
        ),
        ("That didn't finish - mistral did not write an answer.", "failed"),
        ("", "bad"),
        ("   \n", "bad"),
        ('{"reply": "placeholder", "session_ops": []}', "bad"),
        ("placeholder", "bad"),
        ('The turn said {"reply":"hello"} and more', "bad"),
    ],
)
def test_a_squeezed_turn_is_classified(reply, kind):
    assert l71.classify_end(reply) == kind


def test_only_the_refusal_passes_the_under_the_floor_leg():
    # That leg compares exactly: the other honest endings mean the floor let the turn through.
    for other in l71.MEMORY_ENDINGS:
        assert other != l71.SHORT_REPLY
        assert l71.classify_end(other + " for this request.") != "refused"


# ---- lane E2-M1: the engine-2 leg's squeeze (bench H2, 14 Dec) ----------------------------------------------
# The leg held the squeeze through its whole poll, so the starved web server answered no poll and a slow turn read as
# silence. Now it goes back to the recipe, the last squeeze run keeps it until the console shows the turn's end, and
# (round 2, finding D) every squeezed run is judged by its console end: the memory cause with the memory line, or an
# answer from the head's own model. The old defect's real endings must fail.
NO_MEMORY = l71._e2_no_memory()
HEAD = "claude-sonnet-5-5"
MEM_LINE = "[agent] e2: req failed: memory=1 af=7->8 tied=1 free=6352->6352 floor=12000 status=0"


def _end_line(model, cause, ms=5400):
    return f"[agent] e2: turn chat=web model={model} ok@ cause={cause} ms={ms} rounds=0 tools=0 req=1"


class _E2Device:
    """The console: FAULT answers, and the lines the device prints after the squeeze (into _transcript)."""

    def __init__(self, after_squeeze=()):
        self.ballast, self._transcript, self.after = [], [], list(after_squeeze)

    def cmd(self, line, expect, timeout=8.0):
        hold = int(line.split()[-1])
        self.ballast.append(hold)
        out = f"FAULT sram_ballast={hold} held={hold} intFree=6500 intLargest=4000"
        self._transcript.append(out)
        if len(self.ballast) == 1:
            self._transcript.extend(self.after)
        return out

    def expect_re(self, pattern, timeout=5.0):
        import re

        from device import ExpectTimeout

        for line in self._transcript:
            m = re.search(pattern, line)
            if m:
                return m
        raise ExpectTimeout(pattern, [])


class _E2Net:
    def __init__(self, polls):
        self.polls = list(polls)

    def post(self, path, body, timeout=10.0):
        class R:
            status_code = 200

            @staticmethod
            def json():
                return {"turn": "w00000001"}

        return R()

    def get_json(self, path, timeout=10.0):
        return self.polls.pop(0) if len(self.polls) > 1 else self.polls[0]


@pytest.fixture
def no_sleep(monkeypatch):
    monkeypatch.setattr(l71.time, "sleep", lambda _s: None)


def test_e2_squeeze_goes_back_to_the_recipe_before_the_poll(no_sleep):
    dev = _E2Device([_end_line(HEAD, "reply", 19000)])
    net = _E2Net([{"pending": True}, {"done": True, "reply": "The oldest line is boot 145."}])
    reply, (end, memory) = l71._e2_turn(net, "q", 9000, dev, hold=5000)
    assert reply == "The oldest line is boot 145." and end["cause"] == "reply"
    assert dev.ballast == [9000, 5000]
    assert l71.e2_check_squeezed(end, reply, HEAD, NO_MEMORY) == "answer"


def test_e2_a_lasting_squeeze_ends_on_the_memory_line(no_sleep):
    dev = _E2Device([MEM_LINE, _end_line(HEAD, "memory")])
    net = _E2Net([{"done": True, "reply": NO_MEMORY}])
    reply, (end, memory) = l71._e2_turn(net, "q", 9000, dev, hold=5000, lasting=True)
    assert reply == NO_MEMORY and memory == MEM_LINE
    assert l71.e2_check_squeezed(end, reply, HEAD, NO_MEMORY) == "memory"
    assert dev.ballast == [9000, 5000]


def test_e2_a_turn_with_no_end_within_the_lasting_bound_fails(no_sleep):
    # The pre-lane cascade: no end on the console while the squeeze holds.
    net = _E2Net([{"pending": True, "done": False}])
    with pytest.raises(AssertionError, match="did not end within"):
        l71._e2_turn(net, "q", 9000, _E2Device([]), hold=5000, lasting=True)


@pytest.mark.parametrize(
    "end,reply",
    [
        # The old engine's real endings of bench H2 and the check's (finding F4): each must fail the leg.
        (_end_line(HEAD, "provider:transport"), "No reply: Mistral could not be reached. Send the message again."),
        (_end_line(HEAD, "provider:timeout"), "No reply: Mistral did not answer in time. Send the message again."),
        (_end_line(HEAD, "provider:other"), "No reply: Anthropic refused the request."),
        # A fail-over that answered after the lift: an answer, but from another model (a switch).
        (_end_line("mistral-large-latest", "reply"), "The oldest lines are from boot 1."),
        # The memory cause with another line.
        (_end_line(HEAD, "memory"), "No reply: Mistral could not be reached. Send the message again."),
    ],
)
def test_e2_the_old_defects_endings_fail_the_leg(no_sleep, end, reply):
    dev = _E2Device([end])
    reply_got, (end_got, _) = l71._e2_turn(_E2Net([{"done": True, "reply": reply}]), "q", 9000, dev, hold=5000)
    with pytest.raises(AssertionError):
        l71.e2_check_squeezed(end_got, reply_got, HEAD, NO_MEMORY)


def test_e2_a_squeezed_run_with_no_console_end_fails():
    with pytest.raises(AssertionError, match="no turn end"):
        l71.e2_check_squeezed(None, "The oldest lines are from boot 1.", HEAD, NO_MEMORY)


def test_e2_only_lines_after_the_squeeze_count():
    lines = [_end_line(HEAD, "memory"), MEM_LINE, "FAULT sram_ballast=9000 held=9000", _end_line(HEAD, "reply")]
    end, memory = l71.e2_console_end(lines, 9000)
    assert end["cause"] == "reply" and memory is None


# Lane E2-M1 (lane E2-H3's third squeezed run): the admission refusal, the gate before a turn, is a true end read
# from the console, its log line and then its reply; the web chat is never polled for it (it cannot answer under the
# leg's own ballast).
ADMIT_LINE = "[agent] e2: no turn for web: free heap 6708 B (floor 12000), largest internal block 3444 B (floor 5000)"


class _NoPoll(_E2Net):
    def get_json(self, path, timeout=10.0):
        raise AssertionError("the web chat was polled for a turn that was never taken in")


@pytest.mark.parametrize("lasting", [False, True])
def test_e2_the_admission_refusal_is_an_end_read_from_the_console(no_sleep, lasting):
    dev = _E2Device([ADMIT_LINE, "ORCH REPLY [web]: " + l71.E2_ADMIT_REPLY, "ORCH alive sta=1 heap=6696"])
    reply, (end, memory) = l71._e2_turn(_NoPoll([{}]), "q", 9000, dev, hold=5000, lasting=lasting)
    assert reply == l71.E2_ADMIT_REPLY and end["cause"] == "admission" and memory is None
    assert l71.e2_check_squeezed(end, reply, HEAD, NO_MEMORY) == "admission"
    assert l71._e2_judge_run(reply, end, memory, True, lasting, NO_MEMORY) == 0  # not a memory-cause run
    assert dev.ballast == [9000, 5000]


def test_e2_an_admission_line_without_its_reply_is_no_end(no_sleep):
    with pytest.raises(AssertionError, match="did not end within"):
        l71._e2_turn(_NoPoll([{}]), "q", 9000, _E2Device([ADMIT_LINE]), hold=5000, lasting=True)


@pytest.mark.parametrize(
    "line,reply",
    [
        (ADMIT_LINE, "No reply: Mistral could not be reached. Send the message again."),  # another line
        (ADMIT_LINE.replace("6708 B", "13000 B").replace("3444 B", "6000 B"), l71.E2_ADMIT_REPLY),  # above both floors
    ],
)
def test_e2_a_false_admission_end_fails(no_sleep, line, reply):
    dev = _E2Device([line, "ORCH REPLY [web]: " + reply])
    got, (end, _) = l71._e2_turn(_NoPoll([{}]), "q", 9000, dev, hold=5000)
    with pytest.raises(AssertionError):
        l71.e2_check_squeezed(end, got, HEAD, NO_MEMORY)


def test_e2_an_admission_before_the_squeeze_never_counts():
    lines = [ADMIT_LINE, "ORCH REPLY [web]: " + l71.ADMIT_REPLY, "FAULT sram_ballast=9000 held=9000"]
    assert l71.e2_console_end(lines, 9000) == (None, None)


def test_e2_a_web_reply_before_the_turn_end_waits_for_the_end(no_sleep):
    # An answered turn prints its web reply before its end line: the reply alone is no end.
    dev = _E2Device(["ORCH REPLY [web]: The oldest line is boot 145.", _end_line(HEAD, "reply", 19000)])
    net = _E2Net([{"done": True, "reply": "The oldest line is boot 145."}])
    reply, (end, _) = l71._e2_turn(net, "q", 9000, dev, hold=5000)
    assert end["cause"] == "reply" and l71.e2_check_squeezed(end, reply, HEAD, NO_MEMORY) == "answer"
