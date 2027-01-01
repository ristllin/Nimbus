"""The START of a cable update (tools/push_firmware.py) against a scripted device: busy passes, every other refusal is final.

Board round of v6.5.1, 1 Jan 2027: opening the port restarted the board, the START met a device that was still reading its
stored price file, and the tool gave up on "err busy" after one try. No hardware here.
"""

import importlib.util
import os
import sys

import pytest

pytest.importorskip("serial")
TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools")


class Clock:
    def __init__(self):
        self.now = 0.0

    def time(self):
        return self.now

    def sleep(self, s):
        self.now += s


class Device:
    """Answers one line per START; an empty script stays silent and lets the time pass."""

    def __init__(self, clock, answers):
        self.clock, self.answers, self.starts, self.out, self.timeout = clock, list(answers), 0, [], 0

    def write(self, data):
        assert data.startswith(b"NIMBUSFW1")
        self.starts += 1
        if self.answers:
            self.out += [b"[net] an ordinary log line\n", b"NFWU " + self.answers.pop(0) + b"\n"]

    def flush(self):
        pass

    def readline(self):
        if self.out:
            return self.out.pop(0)
        self.clock.sleep(self.timeout)
        return b""


@pytest.fixture
def push(monkeypatch):
    sys.path.insert(0, TOOLS)
    spec = importlib.util.spec_from_file_location("push_firmware_under_test", os.path.join(TOOLS, "push_firmware.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    clock = Clock()
    monkeypatch.setattr(mod, "time", clock)
    mod.clock = clock
    return mod


@pytest.mark.parametrize("busy", [0, 1, 5])
def test_a_busy_device_is_asked_again(push, busy):
    dev = Device(push.clock, [b"err busy"] * busy + [b"ready"])
    push._send_start(dev, 10, b"\0" * 32)
    assert dev.starts == busy + 1


def test_a_device_that_stays_busy_ends_it_within_the_wait(push):
    dev = Device(push.clock, [b"err busy"] * 1000)
    with pytest.raises(SystemExit) as e:
        push._send_start(dev, 10, b"\0" * 32)
    assert "busy" in str(e.value)
    assert push.clock.now <= push.BUSY_WAIT_S and 2 <= dev.starts <= push.BUSY_WAIT_S / push.BUSY_PAUSE_S + 1


@pytest.mark.parametrize("why", [b"err confirm", b"err size", b"err slot", b"err", b"busy"])
def test_every_other_refusal_is_final(push, why):
    dev = Device(push.clock, [why, b"ready"])
    with pytest.raises(SystemExit):
        push._send_start(dev, 10, b"\0" * 32)
    assert dev.starts == 1


def test_a_silent_device_is_asked_once(push):
    dev = Device(push.clock, [])
    with pytest.raises(SystemExit) as e:
        push._send_start(dev, 10, b"\0" * 32)
    assert "no reply" in str(e.value) and dev.starts == 1
