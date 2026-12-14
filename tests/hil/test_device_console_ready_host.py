"""wait_console_ready() with a fake console (lane E2-Z34 item 3, board session eleven).

A stray console line that is not PONG hung the whole hardware battery: the line was pushed back,
read again at once from the pushback queue, pushed back again, for ever. The probe must skip such
lines until the full console's PONG or its deadline, and still hand every skipped line to the next
reader.
"""

from __future__ import annotations

import threading

import pytest

from device import Device

pytestmark = pytest.mark.host


class FakeSerial:
    """Each PING written makes the console answer with `replies` (consumed in order); an empty
    read returns b"" as pyserial does on its per-read timeout."""

    def __init__(self, before_pong):
        self.queue = [line.encode() + b"\n" for line in before_pong]
        self.pings = 0

    def write(self, data):
        if data.strip() == b"PING":
            self.pings += 1
            if self.pings >= 2:
                self.queue.append(b"PONG\n")

    def flush(self):
        pass

    def readline(self):
        return self.queue.pop(0) if self.queue else b""


def fake_device(ser):
    d = Device.__new__(Device)
    d._ser = ser
    d._pushback = []
    d._transcript = []
    d.lan_only = False
    return d


def run_with_watchdog(fn, seconds):
    out = {}
    t = threading.Thread(target=lambda: out.setdefault("v", fn()), daemon=True)
    t.start()
    t.join(seconds)
    return t.is_alive(), out.get("v")


def test_a_stray_line_is_skipped_and_kept_for_the_next_reader():
    ser = FakeSerial(["boot: stray line", "PONG (boot console)"])
    d = fake_device(ser)
    hung, ok = run_with_watchdog(lambda: d.wait_console_ready(timeout=8.0), 15)
    assert not hung, "wait_console_ready looped on a stray line"
    assert ok is True
    assert d._pushback == ["boot: stray line"]  # replayed once, in order, for the next reader


def test_no_pong_ends_at_the_deadline():
    ser = FakeSerial(["only noise"])
    ser.write = lambda data: None  # the console never answers
    d = fake_device(ser)
    hung, ok = run_with_watchdog(lambda: d.wait_console_ready(timeout=3.0), 12)
    assert not hung, "wait_console_ready did not stop at its deadline"
    assert ok is False
    assert d._pushback == ["only noise"]


def test_hil_tests_import_the_kit_as_the_conftest_puts_it_on_the_path():
    """Lane E2-Z58 item 4: `from tests.hil.device` stopped the collection of tests/hil when pytest ran from
    tests/hil; every test imports the kit as `device` (conftest.py puts tests/hil on sys.path)."""
    import pathlib

    here = pathlib.Path(__file__).resolve().parent
    bad = [
        p.name for p in here.glob("*.py") if "from tests.hil" in p.read_text() and p.name != pathlib.Path(__file__).name
    ]
    own = [line for line in pathlib.Path(__file__).read_text().splitlines() if line.startswith("from tests.hil")]
    assert bad == [] and own == []
