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
# The leg held the squeeze through its whole poll (its comment said it was lifted after 20 s), so the starved web
# server answered no poll and a slow turn read as silence. Now it goes back to the recipe, and the last squeeze run
# keeps it until the console shows the turn's end, so a bounded end under a lasting squeeze is what passes.
class _E2Device:
    def __init__(self, end_line=None):
        self.ballast, self.end_line = [], end_line

    def cmd(self, line, expect, timeout=8.0):
        hold = int(line.split()[-1])
        self.ballast.append(hold)
        return f"FAULT sram_ballast={hold} held={hold} intFree=6500 intLargest=4000"

    def expect_re(self, pattern, timeout=5.0):
        import re

        from device import ExpectTimeout

        m = re.search(pattern, self.end_line or "")
        if not m:
            raise ExpectTimeout(pattern, [])
        return m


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
    dev = _E2Device()
    net = _E2Net([{"pending": True}, {"done": True, "reply": "The oldest line is boot 145."}])
    assert l71._e2_turn(net, "q", 9000, dev, hold=5000) == "The oldest line is boot 145."
    assert dev.ballast == [9000, 5000]


def test_e2_a_lasting_squeeze_ends_on_the_memory_line(no_sleep):
    line = "e2: turn chat=web model=claude-sonnet-5-5 ok@ cause=memory ms=2400 rounds=0"
    dev = _E2Device(line)
    net = _E2Net([{"done": True, "reply": l71._e2_no_memory()}])
    assert l71._e2_turn(net, "q", 9000, dev, hold=5000, lasting=True) == l71._e2_no_memory()
    assert dev.ballast == [9000, 5000]


def test_e2_a_memory_end_with_another_line_fails(no_sleep):
    dev = _E2Device("e2: turn chat=web model=m ok@ cause=memory ms=2400")
    net = _E2Net([{"done": True, "reply": "No reply: Mistral could not be reached. Send the message again."}])
    with pytest.raises(AssertionError, match="ended for memory with another line"):
        l71._e2_turn(net, "q", 9000, dev, hold=5000, lasting=True)


def test_e2_a_turn_still_running_after_the_lasting_bound_fails(no_sleep):
    # The pre-lane cascade: no end on the console within the bound, the turn still pending when the squeeze lifts.
    net = _E2Net([{"pending": True, "done": False}])
    with pytest.raises(AssertionError, match="still running"):
        l71._e2_turn(net, "q", 9000, _E2Device(None), hold=5000, lasting=True)
